#include "casting/UnifiedCastHost.h"
#include "control/WebCastBackendState.h"
#include "media/gstreamer/GStreamerRuntime.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <ctime>
#include <map>
#include <mutex>
#include <set>

namespace nearcast::casting {
namespace {
using Json=control::ControlJson;
using Status=axent::control::ControlStatus;
namespace gst=media::gstreamer::presentation;
std::string ObservedAt() {
    const auto time=std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm utc{};gmtime_s(&utc,&time);char text[32]{};std::strftime(text,sizeof(text),"%Y-%m-%dT%H:%M:%SZ",&utc);return text;
}
class LocalObserver final:public airplay::ProtocolObserver {
public:
    airplay::ProtocolObserver* diagnostics=nullptr;
    std::mutex mutex;
    std::array<airplay::ProtocolPasswordChallenge,52> challenges{};
    bool admit(const airplay::ProtocolSession& session)noexcept override{return !diagnostics || diagnostics->admit(session);}
    void closed(const airplay::ProtocolSession& session)noexcept override{if(diagnostics)diagnostics->closed(session);}
    void discontinuity(const airplay::ProtocolSession& session,const char* kind,int reason)noexcept override{if(diagnostics)diagnostics->discontinuity(session,kind,reason);}
    void diagnostic(int level,const char* text)noexcept override{if(diagnostics)diagnostics->diagnostic(level,text);}
    void controlDiagnostic(const airplay::ProtocolControlDiagnostic& value)noexcept override{if(diagnostics)diagnostics->controlDiagnostic(value);}
    void passwordRequired(const airplay::ProtocolPasswordChallenge& value)noexcept override {
        {std::lock_guard<std::mutex> lock(mutex);
            auto slot=std::find_if(challenges.begin(),challenges.end(),[&](const auto& entry){return entry.challengeId&&entry.candidateId==value.candidateId;});
            if(slot==challenges.end())slot=std::find_if(challenges.begin(),challenges.end(),[](const auto& entry){return !entry.challengeId;});
            if(slot!=challenges.end())*slot=value;
        }
        if(diagnostics)diagnostics->passwordRequired(value);
    }
    void passwordDismissed(std::uint64_t candidate,std::uint64_t challenge)noexcept override {
        {std::lock_guard<std::mutex> lock(mutex);for(auto& slot:challenges)if(slot.candidateId==candidate && slot.challengeId==challenge)slot={};}
        if(diagnostics)diagnostics->passwordDismissed(candidate,challenge);
    }
};
}

struct UnifiedCastHost::Impl {
    UnifiedCastHostOptions options;
    std::shared_ptr<gst::HidConcurrentPresentationRuntime> runtime;
    std::unique_ptr<ui::PresentationControlsHost> ui;
    LocalObserver observer;
    std::unique_ptr<airplay::AirPlayReceiverProvider> air;
    std::unique_ptr<airplay::AirPlayProtocolService> service;
    std::unique_ptr<sources::UnifiedHidReceiverHost> hid;
    std::unique_ptr<webcast::WebCastUnifiedHost> web;
    std::unique_ptr<control::UnifiedRuntimeControl> adapter;
    std::unique_ptr<control::UnifiedControlService> control;
    control::ControlPlane endpoint;
    std::map<std::string,Json> receiverObservations;
    std::map<std::string,Json> uiOperations;
    std::string uiClient;
    std::set<std::string> failedProviders;
    bool started=false,stopped=true;
    Json startup;
    std::shared_ptr<control::IPresentationSettingsStore> store;

    bool Enabled(const char* protocol)const {const auto& set=startup.at("enabledProtocols");return std::find(set.begin(),set.end(),protocol)!=set.end();}
    Json Receivers() {
        Json result=Json::array();
        for(const auto* protocol:{"hid","airplay","webcast"}) {
            std::string state="disabled";
            if(Enabled(protocol)) {
                if(std::string(protocol)=="hid")state=hid && hid->Snapshot().axentRunning?"ready":"failed";
                if(std::string(protocol)=="airplay")state=service && service->running()?"ready":"failed";
                if(std::string(protocol)=="webcast") {
                    const auto snapshot=web?web->Snapshot():webcast::WebCastHostSnapshot{};
                    state=!web?"failed":snapshot.signaling.state==webcast::SignalingState::Ready?"ready":
                        snapshot.signaling.state==webcast::SignalingState::Failed?"failed":"starting";
                }
            }
            auto& previous=receiverObservations[protocol];
            if(previous.is_null() || previous.at("state")!=state)previous={{"receiverId",protocol},{"protocol",protocol},{"state",state},{"observedAt",ObservedAt()}};
            result.push_back(previous);
        }
        return result;
    }
    Json Window()const {
        const auto state=ui?ui->WindowState():ui::PresentationWindowState{};
        return {{"hasWindow",state.exists},{"visible",state.visible},
            {"mode",state.fullscreen?"fullscreen":"normal"},
            {"fullscreen",state.fullscreen},{"alwaysOnTop",false}};
    }
    bool CanRetire(const presentation::SessionKey& key)const {
        if(air && air->OwnsPresentation(key))return true;
        if(web && web->OwnsPresentation(key))return true;
        if(hid)for(const auto& p:hid->Snapshot().provider.projections)if(p.presentationSession==key)return true;
        return false;
    }
    std::string Drain(const std::optional<presentation::SessionKey>& expected=std::nullopt) {
        std::string outcome="failed";
        for(const auto& request:runtime->TakeRetentionRequests()) {
            bool accepted=false;
            // Ownership is checked by exact shared session key; no protocol
            // name fallback and no protocol owner consumes another's queue.
            if(hid && hid->ApplyRetention(request))accepted=true;
            else if(air && service && airplay::ApplyAirPlayPresentationRetention(request,*air,*service))accepted=true;
            else if(web && web->ApplyRetention(request))accepted=true;
            if(expected && request.session==*expected)outcome=accepted?"pending":"failed";
        }
        return outcome;
    }
    control::ControlPlaneServices Bindings() {
        control::ControlPlaneServices bindings;
        const auto unsupported=[](const Json&){return axent::control::ControlResult{Status::not_supported(),Json::object()};};
        // Old global mutations have no exact multi-source target. Legacy App
        // keeps its handlers; Unified explicitly refuses ambiguous requests.
        bindings.stopSession=unsupported;bindings.setAudio=unsupported;bindings.setMuted=unsupported;
        bindings.setAirPlayName=unsupported;bindings.setPinCodeConfig=unsupported;bindings.setPinCode=unsupported;
        bindings.setWindowState=[this](const Json& params){
            if(!axent::control::validate_payload("cast.setWindowState",axent::control::PayloadRole::Request,params) ||
                !params.contains("alwaysOnTop") || !params["alwaysOnTop"].is_boolean())
                return axent::control::ControlResult{Status::invalid_argument(),Json::object()};
            if(params.contains("mode") || params.contains("fullscreen") || params.contains("bounds"))
                return axent::control::ControlResult{Status::not_supported(),Json::object()};
            if(!ui || (params["alwaysOnTop"].get<bool>() && !ui->RaiseWindow()))
                return axent::control::ControlResult{Status::unavailable(),Json::object()};
            const auto state=Window();
            if(params["alwaysOnTop"].get<bool>())endpoint.QueueEvent(control::kCastWindowChanged,{{"changedFields",Json::array({"raise"})},{"state",state}});
            return axent::control::ControlResult{Status::success(),state};
        };
        bindings.restartBackend=unsupported;bindings.setRenderFps=unsupported;
        bindings.setVideoStreamParams=unsupported;bindings.setFlowPolicy=unsupported;bindings.setAudioDelay=unsupported;
        bindings.getBackendStatus=unsupported;bindings.getFlowControlState=unsupported;bindings.getDevices=unsupported;bindings.selectDevice=unsupported;
        bindings.installationSourceEndpoint=[this]{return options.installationEndpoint;};
        bindings.unifiedControl=[this](const std::string& method,const Json& params){return control->Call(method,params);};
        bindings.getStatus=[this](const Json& params){return control->Call("cast.getStatus",params);};
        bindings.getSession=[this](const Json&){
            const auto r=control->Call("cast.getStatus",{{"controlVersion",1},{"include",Json::array({"unifiedControl"})}});
            if(!r.status.ok())return r;
            const auto& list=r.body.at("sessions");
            if(list.size()>1)return axent::control::ControlResult{Status::not_supported(),Json::object()};
            Json body={{"receiverState",r.body.at("receiver").at("state")},{"receiverPhase",r.body.at("receiver").at("receiverPhase")}};
            if(list.size()==1){body["sessionId"]=list[0].at("session").at("id");const auto p=list[0].at("protocol");body["protocol"]=p=="webcast"?Json("unknown"):p;}
            return axent::control::ControlResult{Status::success(),std::move(body)};
        };
        bindings.getAudio=[this](const Json&){
            const auto r=control->Call("cast.getStatus",{{"controlVersion",1},{"include",Json::array({"unifiedControl"})}});
            if(!r.status.ok())return r;
            if(r.body.at("sessions").size()>1)return axent::control::ControlResult{Status::not_supported(),Json::object()};
            const auto& audio=r.body.at("audioPolicy");const bool enabled=!audio.at("enabledSessions").empty();
            Json body={{"enabled",enabled},{"muted",!enabled},{"effectivePlayback",!audio.at("effectiveAudioSessions").empty()},{"source","unknown"}};
            return axent::control::ControlResult{Status::success(),std::move(body)};
        };
        bindings.getAirPlayName=[this](const Json&){return axent::control::ControlResult{Status::success(),{{"name",options.airplay.name}}};};
        bindings.getPinCodeConfig=unsupported;
        bindings.getLocalDeviceInfo=[this](const Json& params){
            if(!axent::control::validate_payload("device.getInfo",axent::control::PayloadRole::Request,params))return axent::control::ControlResult{Status::invalid_argument(),Json::object()};
            if(options.installationEndpoint.empty())return axent::control::ControlResult{Status::unavailable(),Json::object()};
            return axent::control::ControlResult{Status::success(),
            {{"identity",{{"deviceId",options.installationEndpoint}}},
             {"product",{{"productType","windowsDevice"},{"model","NearCast"}}},
             {"capability",{{"domains",Json::array({"cast","device"})},{"features",Json::array({"device.info","cast.presentation","cast.audioPolicy","cast.controlOperations","cast.presentationSettings","cast.meetingPresentation"})},
                 {"profiles",Json::array({"unified"})}}}}};};
        bindings.getWindowState=[this](const Json&){auto snapshot=control->Call("cast.getStatus",Json::object());
            return snapshot.status.ok()?axent::control::ControlResult{Status::success(),snapshot.body.at("window")}:snapshot;};
        bindings.axentHost=[this]{return hid?hid->ControlHost():nullptr;};
        return bindings;
    }
    void UpdateUi() {
        if(web&&options.initialWebCastCode){
            const auto code=web->PrivatePairCode();
            if(web->Snapshot().nativePeers){options.initialWebCastCode={};}
            else if(!code.empty()){
                auto deliver=std::move(options.initialWebCastCode);options.initialWebCastCode={};deliver(code);
            }
        }
        if(!ui)return;
        for(const auto& command:ui->TakeCommands()) {
            if(uiOperations.count(command.requestId))continue;
            Json params={{"controlVersion",1},{"runtimeInstanceId",control->RuntimeInstanceId()},
                {"clientInstanceId",uiClient},{"commandId",control::NewControlUuid()},
                {"target",{{"session",{{"id",command.target.session.id},{"generation",std::to_string(command.target.session.generation)}}},
                    {"slotId",command.target.slotId},{"bindingGeneration",std::to_string(command.target.bindingGeneration)},
                    {"lifecycleGeneration",std::to_string(command.target.lifecycleGeneration)}}}};
            const bool stop=command.action==presentation::PresentationControlAction::StopCasting;
            std::string method=stop?"cast.stopPresentation":"cast.setSessionAudioEnabled";
            if(!command.settingField.empty()){
                method="cast.setPresentationSettings";params.erase("target");
                params["expectedSettingsRevision"]=command.expectedSettingsRevision;
                params["patch"]={{command.settingField,Json::parse(command.settingValue)}};params["persist"]=static_cast<bool>(store);
            }else if(command.action==presentation::PresentationControlAction::SetPrimary||command.action==presentation::PresentationControlAction::EndPrimary||command.action==presentation::PresentationControlAction::SetFocusView){
                method="cast.setPresentationFocus";params["expectedMeetingRevision"]=std::to_string(command.expectedMeetingRevision.value_or(0));
                params["display"]=command.action==presentation::PresentationControlAction::SetPrimary?"primary":command.action==presentation::PresentationControlAction::SetFocusView?"focus":"split";
                if(command.sidebarPage)params["sidebarPage"]=*command.sidebarPage;
            }else if(!stop)params["enabled"]=command.enabled;
            const auto accepted=control->Call(method,params);
            if(!accepted.status.ok())ui->Acknowledge(command.requestId,false);
            else uiOperations[command.requestId]=std::move(params);
        }
        for(auto i=uiOperations.begin();i!=uiOperations.end();) {
            const auto& p=i->second;
            const auto result=control->Call("cast.getControlOperation",{{"controlVersion",1},{"runtimeInstanceId",p.at("runtimeInstanceId")},
                {"clientInstanceId",p.at("clientInstanceId")},{"commandId",p.at("commandId")}});
            if(!result.status.ok() || result.body.at("state")!="queued") {
                ui->Acknowledge(i->first,result.status.ok() && result.body.at("state")=="applied");i=uiOperations.erase(i);
            } else ++i;
        }
        const auto snapshot=runtime->CaptureControlSnapshot();const auto& state=snapshot.presentation;
        ui::ControlsFrame frame;
        frame.supportsMeeting=true;frame.meeting=state.meeting;frame.meetingView=state.meetingView;frame.primary=state.primarySession;frame.meetingRevision=state.meetingRevision;
        frame.preferredPrimary=state.preferredPrimarySession;frame.contentAdaptation=state.layoutMode;
        frame.sidebarPage=state.sidebarPage;frame.sidebarPageCount=state.sidebarPageCount;frame.canPersist=static_cast<bool>(store);
        const auto settings=control->Call("cast.getStatus",{{"controlVersion",1},{"include",Json::array({"presentationSettings"})}});
        if(settings.status.ok())frame.settingsRevision=settings.body.at("presentationSettings").at("settingsRevision").get<std::string>();
        for(const auto& slot:state.slots)if(slot.occupant) {
            const auto geometry=std::find_if(state.slotGeometry.begin(),state.slotGeometry.end(),[&](const auto& g){return g.slotId==slot.slotId;});
            if(geometry==state.slotGeometry.end())continue;
            frame.regions.push_back({{*slot.occupant,slot.slotId,slot.bindingGeneration,state.lifecycleGeneration},*geometry,
                std::find(state.enabledAudioSessions.begin(),state.enabledAudioSessions.end(),*slot.occupant)!=state.enabledAudioSessions.end(),
                std::find(state.audibleSessions.begin(),state.audibleSessions.end(),*slot.occupant)!=state.audibleSessions.end(),
                state.meeting.enabled&&state.meeting.audioFollow&&state.primarySession&&state.audioMixMode==presentation::AudioMixMode::Exclusive&&state.primarySession!=slot.occupant});
            const auto session=std::find_if(snapshot.sessions.begin(),snapshot.sessions.end(),[&](const auto& s){return s.session==*slot.occupant;});
            if(session!=snapshot.sessions.end())frame.regions.back().protocol=session->semantic.binding.protocol;
            frame.regions.back().admissionSequence=slot.admissionSequence;
        }
        if(Enabled("airplay")) {
            if(options.airplay.randomPassword) {
                {std::lock_guard<std::mutex> lock(observer.mutex);for(const auto& value:observer.challenges)if(value.challengeId){
                    frame.airplayPasswords.push_back({"AirPlay",value.code.data(),""});
                    frame.incomingRequests.push_back(std::to_string(value.candidateId)+":"+std::to_string(value.challengeId)+":"+std::to_string(value.displayRequestId));
                }}
            }
        }
        if(web){
            const auto state=web->Snapshot();const auto code=web->PrivatePairCode();
            frame.pairing.push_back({state.localReady&&!state.cloudReady?"WebCast (Local)":"WebCast",code,code.empty()?"Connecting...":""});
            for(const auto& peer:web->WaitingForSharePeers())
                frame.waitingShares.push_back(Json::array({peer.id,std::to_string(peer.generation)}).dump());
        }
        ui->Update(std::move(frame));
    }
};

UnifiedCastHost::UnifiedCastHost():impl_(std::make_unique<Impl>()){}
UnifiedCastHost::~UnifiedCastHost(){Stop();}
bool UnifiedCastHost::Start(UnifiedCastHostOptions options,std::string& error) {
    auto& s=*impl_;if(!s.stopped){error="host already started";return false;}
    s.options=std::move(options);s.stopped=false;s.receiverObservations.clear();s.uiOperations.clear();s.failedProviders.clear();error.clear();
    try {
        auto config=control::DefaultUnifiedControlOptions();
        s.store=s.options.settingsStore;
        // A store may be injected by isolated contract fixtures only. The
        // shipping host never opens settingsPath: Launcher owns persistence.
        auto observed=s.store?s.store->Read():control::SettingsStoreObservation{};
        if(!s.store)observed.state="unavailable"; // No receiver storage owner; do not invent saved defaults.
        s.startup=config.defaults;
        if(observed.state=="loaded" || observed.state=="saved")for(const auto& item:observed.overrides.items())s.startup[item.key()]=item.value();
        for(const auto& item:s.options.startupOverrides.items()) {
            if(!control::IsPresentationSettingValue(item.key(),item.value()))throw std::invalid_argument("invalid startup setting");
            s.startup[item.key()]=item.value();
        }
        // App selected this implementation before constructing us. There is no
        // implicit disk configuration; Launcher supplies startup preferences.
        s.startup["profileHint"]="unified";
        std::sort(s.startup["enabledProtocols"].begin(),s.startup["enabledProtocols"].end());
        media::gstreamer::RuntimeConfig bootstrap;
        const std::filesystem::path root=s.options.gstreamerRoot.empty()?std::filesystem::path(NEARCAST_UNIFIED_GST_ROOT):std::filesystem::path(s.options.gstreamerRoot);
        bootstrap.runtimeBinDirectory=(root/"bin").u8string();bootstrap.pluginPath=(root/"lib/gstreamer-1.0").u8string();
        bootstrap.pluginSystemPath=bootstrap.pluginPath;bootstrap.pluginScanner=(root/"libexec/gstreamer-1.0/gst-plugin-scanner.exe").u8string();
        if(!media::gstreamer::ConfigureGStreamerRuntime(bootstrap))throw std::runtime_error("GStreamer bootstrap failed");
        if(s.options.controls) {s.ui=std::make_unique<ui::PresentationControlsHost>();if(!s.ui->Start(s.options.visible))throw std::runtime_error(s.ui->Error());}
        s.runtime=std::make_shared<gst::HidConcurrentPresentationRuntime>();gst::HidUnifiedPresentationOptions output;
        output.outputMode=s.options.syntheticOutput?gst::PresentationOutputMode::SyntheticTest:gst::PresentationOutputMode::Product;
        output.mediaDiagnostics=s.options.mediaDiagnostics;
        output.presentationCapacity=s.startup.at("capacity").get<unsigned>();
        output.layoutMode=s.startup.at("layoutMode")=="fixed-ratio"?presentation::LayoutMode::FixedRatio:presentation::LayoutMode::AutoFitContent;
        output.audioControlMode=s.startup.at("audioControlMode")=="automatic"?presentation::AudioControlMode::Automatic:presentation::AudioControlMode::Manual;
        output.audioMixMode=s.startup.at("audioMixMode")=="exclusive"?presentation::AudioMixMode::Exclusive:presentation::AudioMixMode::Mix;
        output.meeting.enabled=s.startup.at("presentationEnabled").get<bool>();
        output.meeting.mode=s.startup.at("presentationMode")=="automatic"?presentation::MeetingMode::Automatic:presentation::MeetingMode::Manual;
        output.meeting.sidebar=s.startup.at("presentationSidebar")=="left"?presentation::MeetingSidebar::Left:presentation::MeetingSidebar::Right;
        output.meeting.audioFollow=s.startup.at("presentationAudioFollow").get<bool>();
        output.meeting.focusOnDoubleClick=s.startup.at("presentationFocusOnDoubleClick").get<bool>();
        output.meeting.splitOnDoubleClick=s.startup.at("presentationSplitOnDoubleClick").get<bool>();
        if(s.ui)output.videoWindowHandle=s.ui->VideoWindowHandle();
        if(!s.runtime->Start(output))throw std::runtime_error("shared presentation start failed");
        s.observer.diagnostics=s.options.diagnostics;
        s.air=std::make_unique<airplay::AirPlayReceiverProvider>(s.runtime,&s.observer);
        s.service=std::make_unique<airplay::AirPlayProtocolService>(*s.air);
        if(s.Enabled("airplay")) {
            s.options.airplay.capacityPreset=output.presentationCapacity;
            std::string startupError;
            if(!s.service->start(s.options.airplay,startupError))s.failedProviders.insert("airplay");
        }
        if(s.Enabled("hid")) {
            s.hid=std::make_unique<sources::UnifiedHidReceiverHost>(s.runtime,s.options.hid.value_or(sources::DefaultUnifiedHidReceiverOptions(s.options.syntheticOutput)));
            if(!s.hid->Start()){s.failedProviders.insert("hid");s.hid->Stop();s.hid.reset();}
        }
        if(s.Enabled("webcast")) {
            s.web=std::make_unique<webcast::WebCastUnifiedHost>(s.runtime,s.options.webcastTransport);
            s.options.webcast.capacity=output.presentationCapacity;
            if(!s.web->Start(s.options.webcast)){s.failedProviders.insert("webcast");s.web->Stop();s.web.reset();}
        }
        s.adapter=std::make_unique<control::UnifiedRuntimeControl>(s.runtime);
        s.adapter->receiverFacts=[&s]{return s.Receivers();};s.adapter->windowFacts=[&s]{return s.Window();};
        s.adapter->canRetire=[&s](const auto& key){return s.CanRetire(key);};
        s.adapter->cleanupCommitted=[&s](const auto& key){return s.Drain(key);};
        control::UnifiedControlOwner callbacks;
        callbacks.capture=[&s]{
            auto projection=s.adapter->Capture();
            webcast::WebCastBackendObservation backend;
            if(s.web)backend=s.web->BackendObservation();
            else if(s.Enabled("webcast")) {
                backend.enabled=true;backend.cloud.state=webcast::SignalingState::Failed;
                backend.fallbackEnabled=s.options.webcast.localFallback;
                backend.localService=backend.fallbackEnabled?webcast::LocalWebCastServiceState::Dormant:webcast::LocalWebCastServiceState::Disabled;
            }
            projection["webcastBackend"]=control::ProjectWebCastBackend(backend);return projection;
        };
        callbacks.mutatePresentation=[&s](const auto& target,bool stop,bool enabled){return s.adapter->Mutate(target,stop,enabled);};
        callbacks.mutateFocus=[&s](const auto& command){return s.adapter->MutateFocus(command);};
        callbacks.applySetting=[&s](const auto& field,const auto& value){return s.adapter->ApplySetting(field,value);};
        callbacks.publish=[&s](auto events){return s.endpoint.PublishUnifiedEvents(std::move(events));};
        config.webcastBackendCapability=control::WebCastBackendCapability();
        config.startup=s.startup;config.store=s.store;config.initialStore=std::move(observed);
        config.settingsCapability["supportsPersistence"]=static_cast<bool>(s.store);
        s.control=std::make_unique<control::UnifiedControlService>(std::move(config),std::move(callbacks));
        s.uiClient=control::NewControlUuid();s.control->Poll();
        if(FAILED(s.endpoint.Start(s.options.controlPort,s.options.controlBindAddress,s.Bindings())))throw std::runtime_error("control endpoint startup failed");
        s.started=true;return true;
    } catch(const std::exception& e) {if(error.empty())error=e.what();Stop();return false;}
}
bool UnifiedCastHost::Poll() {
    auto& s=*impl_;if(!s.started || s.stopped)return false;
    if(s.ui && (s.ui->CloseRequested() || !s.ui->Error().empty()))return false;
    if(s.service && s.Enabled("airplay")){if(s.service->running())s.service->poll();else s.failedProviders.insert("airplay");}
    if(s.hid)s.hid->Poll();if(s.web)s.web->Poll();
    s.control->Poll();s.Drain();s.UpdateUi();return true;
}
void UnifiedCastHost::Stop() {
    auto& s=*impl_;if(s.stopped)return;s.stopped=true;s.started=false;
    if(s.ui)s.ui->BeginShutdown();if(s.control)s.control->Shutdown();
    s.endpoint.Stop();
    if(s.service)s.service->stop();if(s.web)s.web->Stop();if(s.hid)s.hid->Stop();if(s.air)s.air->Stop();
    if(s.runtime)s.runtime->Stop();if(s.ui)s.ui->Stop();
    s.control.reset();s.adapter.reset();s.web.reset();s.hid.reset();s.service.reset();s.air.reset();s.runtime.reset();s.ui.reset();s.store.reset();
    {std::lock_guard<std::mutex> lock(s.observer.mutex);s.observer.challenges={};s.observer.diagnostics=nullptr;}
}
std::shared_ptr<control::UnifiedRuntimeControl::Runtime> UnifiedCastHost::Runtime()const{return impl_->runtime;}
control::UnifiedControlService* UnifiedCastHost::Control()const{return impl_->control.get();}
std::uint16_t UnifiedCastHost::ControlPort()const{return impl_->endpoint.LocalPort();}
sources::UnifiedHidReceiverHost* UnifiedCastHost::Hid()const{return impl_->hid.get();}
airplay::AirPlayReceiverProvider* UnifiedCastHost::AirPlayProvider()const{return impl_->air.get();}
airplay::AirPlayProtocolService* UnifiedCastHost::AirPlayService()const{return impl_->service.get();}
webcast::WebCastUnifiedHost* UnifiedCastHost::WebCast()const{return impl_->web.get();}
ui::PresentationControlsHost* UnifiedCastHost::Controls()const{return impl_->ui.get();}
} // namespace nearcast::casting
