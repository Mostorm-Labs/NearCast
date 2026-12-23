#include "casting/UnifiedCastHost.h"
#include "webcast/LocalWebCastDiscovery.h"
#include "Log.h"
#include "control/WebCastBackendState.h"
#include "control/TouchbackControl.h"
#include "control/LegacyUnifiedProjection.h"
#include "media/gstreamer/GStreamerRuntime.h"
#include "sources/Na20TouchbackPolicy.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <ctime>
#include <map>
#include <mutex>
#include <set>
#include <deque>
#include <future>
#include <atomic>
#include <cmath>

namespace nearcast::casting {
namespace {
using Json=control::ControlJson;
using Status=axent::control::ControlStatus;
namespace gst=media::gstreamer::presentation;
constexpr std::uint32_t kFullscreenTouchbackMaxFps = 30;
constexpr char kTouchbackPlatformUnsupported[] = "INPUT_SOURCE_PLATFORM_UNSUPPORTED";
constexpr char kTouchbackPlatformUnknown[] = "INPUT_SOURCE_PLATFORM_UNKNOWN";
ui::PresentationTopBarOptions TopBarOptions(const Json& settings){
    const auto& trigger=settings.at("topBarTrigger");
    auto timing=ui::TopBarTrigger::CanvasClick;
    if(trigger=="always")timing=ui::TopBarTrigger::Always;
    if(trigger=="top-click")timing=ui::TopBarTrigger::TopClick;
    if(trigger=="none")timing=ui::TopBarTrigger::None;
    return {timing,settings.at("topBarShowLayout").get<bool>(),settings.at("topBarShowDebug").get<bool>(),
        settings.at("topBarShowMinimize").get<bool>(),settings.at("topBarShowMaximize").get<bool>(),
        settings.at("topBarShowCastCode").get<bool>(),settings.at("topBarShowBackground").get<bool>()};
}
Json TouchTarget(const Json& t){return {{"sessionId",t.at("session").at("id")},{"sessionGeneration",t.at("session").at("generation")},
    {"slotId",std::to_string(t.at("slotId").get<std::uint32_t>())},{"bindingGeneration",t.at("bindingGeneration")},{"lifecycleGeneration",t.at("lifecycleGeneration")}};}
std::optional<presentation::PresentationControlTarget> ParseTouchTarget(const Json& value){
    try{
        const auto decimal=[](const Json& v){auto n=axent::control::parse_decimal_uint64(v.get<std::string>());if(!n)throw std::invalid_argument("fence");return *n;};
        const auto slot=decimal(value.at("slotId"));if(slot>UINT32_MAX)return std::nullopt;
        return presentation::PresentationControlTarget{{value.at("sessionId").get<std::string>(),decimal(value.at("sessionGeneration"))},static_cast<std::uint32_t>(slot),decimal(value.at("bindingGeneration")),decimal(value.at("lifecycleGeneration"))};
    }catch(...){return std::nullopt;}
}
std::string ObservedAt() {
    const auto time=std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm utc{};gmtime_s(&utc,&time);char text[32]{};std::strftime(text,sizeof(text),"%Y-%m-%dT%H:%M:%SZ",&utc);return text;
}
class LocalObserver final:public airplay::ProtocolObserver {
public:
    airplay::ProtocolObserver* diagnostics=nullptr;
    std::mutex mutex;
    std::array<airplay::ProtocolPasswordChallenge,52> challenges{};
    std::deque<Json> authenticationEvents;
    struct CodeEvent { airplay::ProtocolPasswordChallenge challenge; bool available; };
    std::deque<CodeEvent> codeEvents;
    void queueCode(const airplay::ProtocolPasswordChallenge& value,bool available)noexcept {
        try{if(codeEvents.size()==256){codeEvents.pop_front();++droppedAuthenticationEvents;}codeEvents.push_back({value,available});}
        catch(...){++droppedAuthenticationEvents;}
    }
    std::uint64_t droppedAuthenticationEvents=0;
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
            queueCode(value,true);
        }
        if(diagnostics)diagnostics->passwordRequired(value);
    }
    void passwordDismissed(std::uint64_t candidate,std::uint64_t challenge)noexcept override {
        {std::lock_guard<std::mutex> lock(mutex);for(auto& slot:challenges)if(slot.candidateId==candidate && slot.challengeId==challenge){
            auto retired=slot;retired.code.fill(0);
            queueCode(retired,false);slot={};
        }}
        if(diagnostics)diagnostics->passwordDismissed(candidate,challenge);
    }
    void authenticationChanged(const airplay::ProtocolAuthenticationEvent& e)noexcept override {
        static const char* names[]={"incoming","waitingForPassword","authenticated","ended","failed","timedOut"};
        try{
            Json event={{"attemptId",std::to_string(e.attemptId)},{"challengeId",std::to_string(e.challengeId)},
                {"displayRequestId",std::to_string(e.displayRequestId)},{"state",names[static_cast<unsigned>(e.state)]},{"reason",e.reason?e.reason:""}};
            std::lock_guard<std::mutex> lock(mutex);
            if(authenticationEvents.size()==256){authenticationEvents.pop_front();++droppedAuthenticationEvents;}
            authenticationEvents.push_back(std::move(event));
        }catch(...){}
        if(diagnostics)diagnostics->authenticationChanged(e);
    }
};
}

struct UnifiedCastHost::Impl {
    UnifiedCastHostOptions options;
    control::ReceiverControlEndpoint activeControlEndpoint;
    Json airplayPreferences;
    Json appliedWindowPreferences;
    std::string automaticAirPlayName;
    std::shared_ptr<gst::HidConcurrentPresentationRuntime> runtime;
    std::unique_ptr<ui::PresentationControlsHost> ui;
    LocalObserver observer;
    std::unique_ptr<airplay::AirPlayReceiverProvider> air;
    std::unique_ptr<airplay::AirPlayProtocolService> service;
    std::unique_ptr<sources::UnifiedHidReceiverHost> hid;
    std::unique_ptr<webcast::WebCastUnifiedHost> web;
    std::unique_ptr<control::UnifiedRuntimeControl> adapter;
    std::unique_ptr<control::UnifiedControlService> control;
    control::TouchbackControl touchback;
    bool touchbackMasterEnabled=false;
    std::uint64_t touchbackMasterRevision=0;
    struct ConsentRequest {std::string id;std::chrono::steady_clock::time_point started;bool accepted=false;};
    std::map<std::string,ConsentRequest> consentRequests;
    std::map<std::string,bool> touchbackRequests,touchbackOptIn,touchbackAttempted,touchbackCleanupAttempted;
    std::map<std::string,std::uint64_t> touchbackActivations;
    std::uint64_t nextTouchbackActivation=0;
    std::map<std::string,bool> touchbackRebinding;
    std::map<std::string,std::string> touchbackFailures;
    std::map<std::string,ui::TouchbackInputMode> inputModes;
    std::map<std::string,ui::TouchMouseSettings> gestureSettings;
    ui::TouchMouseSettings GestureSettings(const std::string& key)const{const auto it=gestureSettings.find(key);return it==gestureSettings.end()?ui::TouchMouseSettings{}:it->second;}
    std::set<std::string> inputModeSwitching,inputModeFailed;
    ui::TouchbackInputMode InputMode(const std::string& key)const{
        if(const auto it=inputModes.find(key);it!=inputModes.end())return it->second;
        if(web)if(const auto target=ParseTouchTarget(Json::parse(key,nullptr,false)))
            return ui::DefaultTouchbackInputModeForPlatform(web->SourceInfoFor(*target).value("platform",std::string("unknown")));
        return ui::DefaultTouchbackInputMode;
    }
    struct PendingStream {Json target;bool withdrawn=false;};
    std::map<std::string,PendingStream> pendingTouchbackStreams;
    // Only the request being prepared belongs to the selection. Once armed,
    // the normal per-route owner controls its lifetime, including manual Off.
    std::uint64_t consumedAutoTouchback=0;
    std::optional<std::string> openingAutoTouchback;
    std::uint64_t wheelSentSamples=0,wheelSendFailed=0;
    double wheelSentPositiveX=0,wheelSentNegativeX=0,wheelSentPositiveY=0,wheelSentNegativeY=0;
    std::string lastScrollDiagnostic;
    std::chrono::steady_clock::time_point nextScrollDiagnostic{};
    static Json NativeTouchTarget(const presentation::PresentationControlTarget& t){return {{"sessionId",t.session.id},{"sessionGeneration",std::to_string(t.session.generation)},{"slotId",std::to_string(t.slotId)},{"bindingGeneration",std::to_string(t.bindingGeneration)},{"lifecycleGeneration",std::to_string(t.lifecycleGeneration)}};}
    static bool IsCurrentPrimary(const gst::HidConcurrentPresentationSnapshot& state,const presentation::PresentationControlTarget& target){
        return state.primarySession==target.session&&
            state.lifecycleGeneration==target.lifecycleGeneration&&
            std::any_of(state.slots.begin(),state.slots.end(),[&](const auto& slot){
                return slot.occupant==target.session&&slot.slotId==target.slotId&&slot.bindingGeneration==target.bindingGeneration;
            });
    }
    static bool IsPreview(const gst::HidConcurrentPresentationSnapshot& state,const presentation::PresentationControlTarget& target){
        return state.presentationSelected&&state.primarySession&&target.session!=state.primarySession;
    }
    void ReleasePreviewTouchback(){
        if(std::none_of(touchbackOptIn.begin(),touchbackOptIn.end(),[](const auto& item){return item.second;}))return;
        const auto state=runtime->Snapshot();
        if(!state.presentationSelected||!state.primarySession)return;
        for(auto& [key,enabled]:touchbackOptIn){
            if(!enabled)continue;
            const auto target=Json::parse(key);
            const auto route=ParseTouchTarget(target);
            if(!route||!IsPreview(state,*route))continue;
            enabled=false;
            EnableTouchback(target,false);
            if(openingAutoTouchback==key)openingAutoTouchback.reset();
            touchback.Refresh(target);
        }
    }
    bool AutoTouchbackCurrent(const presentation::PresentationControlTarget& target)const{
        if(!touchbackMasterEnabled||!consumedAutoTouchback)return false;
        const auto protectedRoutes=TouchbackLayoutTargets();
        if(std::any_of(protectedRoutes.begin(),protectedRoutes.end(),[&](const auto& route){return !(route==target);}))return false;
        const auto snapshot=runtime->CaptureControlSnapshot();
        const auto& state=snapshot.presentation;
        return state.autoTouchbackRevision==consumedAutoTouchback&&IsCurrentPrimary(state,target)&&
            state.presentationSelected&&state.meeting.autoTouchback&&snapshot.HasRenderedVideo(target);
    }
    void CancelOpeningAutoTouchback(){
        const auto key=*openingAutoTouchback;
        const auto target=Json::parse(key);
        touchbackOptIn[key]=false;
        EnableTouchback(target,false);
        openingAutoTouchback.reset();
        touchback.Refresh(target);
    }
    bool ExplicitTouchback(const Json& target,bool enabled){
        // A manual decision also supersedes a selection waiting for capability.
        const auto parsed=ParseTouchTarget(target);
        const auto state=runtime->Snapshot();
        if(parsed&&IsCurrentPrimary(state,*parsed))consumedAutoTouchback=state.autoTouchbackRevision;
        const bool accepted=EnableTouchback(target,enabled);
        if(openingAutoTouchback==target.dump()&&(!enabled||accepted))openingAutoTouchback.reset();
        return accepted;
    }
    std::optional<presentation::PresentationControlTarget> AutoTouchbackTarget(
        const ui::ControlsFrame& frame,const gst::HidConcurrentControlSnapshot& snapshot){
        const auto revision=snapshot.presentation.autoTouchbackRevision;
        if(!revision||revision==consumedAutoTouchback||!touchbackMasterEnabled||!frame.presentationSelected||
           !frame.meeting.autoTouchback||!frame.primary)return {};
        const auto primary=std::find_if(frame.regions.begin(),frame.regions.end(),[&](const auto& row){
            return row.target.session==frame.primary&&row.geometry.visible;
        });
        if(primary==frame.regions.end())return {};
        // Do not queue a takeover for later when a protected route goes idle.
        if(!TouchbackLayoutTargets().empty()){
            consumedAutoTouchback=revision;
            return {};
        }
        // A gesture or a preference change queued by this very UI pass may
        // still change the primary or withdraw permission on the next poll.
        if(!uiOperations.empty())return {};
        // A committed slot can precede both the first rendered composite and
        // the typed channel. A visible preview already has its own evidence.
        // Wait without granting opt-in or pinning this primary in the layout.
        if(!snapshot.HasRenderedVideo(primary->target))return {};
        if(primary->protocol=="webcast"&&web){
            const auto source=web->SourceInfoFor(primary->target);
            if(source==webcast::UnknownWebCastSource()||
               (webcast::NativeWebCastClient(source)&&source.at("displaySurface")=="unknown"))return {};
            if(primary->desktopSource){
                const auto binding=web->TouchbackBindingFor(primary->target);
                if(!binding||!binding->desktopSource||!binding->transportReady)return {};
                if(binding->sourceReady&&primary->inputMode==ui::TouchbackInputMode::TouchToMouse&&
                   !binding->SupportsGestureControl())return {};
                if(!binding->sourceReady&&binding->sourceUnavailableReason!="LOCAL_INPUT_DISABLED"){
                    // Desktop TX first advertises a provisional source while
                    // receiving the target and probing native input.
                    const auto& reason=binding->sourceUnavailableReason;
                    if(SourceMayResume(*binding)||reason=="APP_NOT_READY"||reason=="TARGET_UNBOUND"||
                       reason=="TARGET_CHANGED"||reason=="SOURCE_PREPARING")return {};
                }else if(binding->state==webcast::TouchbackStreamState::Bound||
                         binding->state==webcast::TouchbackStreamState::Unavailable){
                    return primary->target;
                }
            }
        }else if(primary->protocol=="hid"&&hid){
            if(!primary->touchbackSupported||!hid->SupportsInputMode(primary->target,primary->inputMode))return {};
            const auto input=hid->InputSnapshot(primary->target);
            if(input&&(input->state==sources::UnifiedInputState::Preparing||input->state==sources::UnifiedInputState::Paused)){
                // Resolve a pending Tail query once, without blocking another
                // admission behind a source whose platform is still unknown.
                const auto platform=hid->ResolveNa20TouchbackPlatform(primary->target.session);
                if(!platform||platform->empty())return {};
                if(*platform!="ios")return primary->target;
            }
        }
        consumedAutoTouchback=revision;
        return {};
    }
    void StartAutoTouchback(const presentation::PresentationControlTarget& route,std::uint64_t revision){
        consumedAutoTouchback=revision;
        const auto target=NativeTouchTarget(route);
        const auto key=target.dump();
        // Reserve the exact binding before the potentially blocking HID open,
        // then recheck in case another admission won since the frame was built.
        if(!runtime->SetTouchbackLayoutProtection({route},revision))return;
        if(AutoTouchbackCurrent(route)){
            const bool previous=touchbackOptIn[key];
            touchbackOptIn[key]=true;
            openingAutoTouchback=key;
            if(!EnableTouchback(target,true)||!touchbackRequests[key]){
                touchbackOptIn[key]=previous;
                openingAutoTouchback.reset();
            }else if(ui->TouchbackArmed(route))openingAutoTouchback.reset();
            touchback.Refresh(target);
        }
        SyncTouchbackLayoutProtection();
    }
    void SetTouchbackRequest(const std::string& key, bool enabled)
    {
        auto& requested = touchbackRequests[key];
        if (enabled && !requested) touchbackActivations[key] = ++nextTouchbackActivation;
        requested = enabled;
    }
    std::vector<presentation::PresentationControlTarget> TouchbackLayoutTargets()const{
        std::vector<presentation::PresentationControlTarget> targets;
        if(touchbackMasterEnabled){
            for(const auto& [key,requested]:touchbackRequests){
                if(!requested||inputModeFailed.count(key))continue;
                const auto optIn=touchbackOptIn.find(key);
                if(optIn==touchbackOptIn.end()||!optIn->second)continue;
                if(const auto target=ParseTouchTarget(Json::parse(key)))targets.push_back(*target);
            }
        }
        return targets;
    }
    void SyncTouchbackLayoutProtection(const std::optional<presentation::PresentationControlTarget>& arming={}){
        auto targets=TouchbackLayoutTargets();
        if(touchbackMasterEnabled&&arming&&std::find(targets.begin(),targets.end(),*arming)==targets.end())targets.push_back(*arming);
        runtime->SetTouchbackLayoutProtection(std::move(targets));
    }
    Json MasterState()const{return {{"enabled",touchbackMasterEnabled},{"revision",std::to_string(touchbackMasterRevision)},{"runtimeInstanceId",options.webcast.runtimeInstanceId}};}
    void ApplyMaster(bool enabled){
        if(touchbackMasterEnabled==enabled)return;
        // Never replay a selection that happened with the master off, even
        // when no UI frame was delivered between admission and this change.
        consumedAutoTouchback=runtime->Snapshot().autoTouchbackRevision;
        touchbackMasterEnabled=enabled;++touchbackMasterRevision;
        runtime->SetTouchbackMasterEnabled(enabled);
        if(ui)ui->SetTouchbackMasterEnabled(enabled);
        if(!enabled){
            SyncTouchbackLayoutProtection();
            std::vector<Json> targets;for(const auto& entry:touchbackRequests)targets.push_back(Json::parse(entry.first));
            for(const auto& target:targets){touchbackOptIn[target.dump()]=false;EnableTouchback(target,false);touchback.Refresh(target);}
            openingAutoTouchback.reset();
        }
        endpoint.PublishUnifiedEvents({{"cast.touchbackMasterChanged",{{"state",MasterState()}}}});
    }
    axent::control::ControlResult SetMaster(bool enabled, bool persist)
    {
        // Withdrawal disarms input before waiting for the settings store.
        if (!enabled) ApplyMaster(false);
        if (persist && store) {
            const auto revision = control->StoredSettings().revision.value_or(0);
            auto saved = control->WriteReceiverSettings(
                {{control::kTouchbackMasterPreference, enabled}}, std::nullopt, revision);
            if (!saved.status.ok()) return saved;
        }
        if (enabled) ApplyMaster(true);
        return {Status::success(), Json::object()};
    }
    static const char* TouchbackPhase(webcast::TouchbackStreamState state){
        switch(state){case webcast::TouchbackStreamState::Opening:return "opening";case webcast::TouchbackStreamState::Active:return "active";
            case webcast::TouchbackStreamState::Closing:return "closing";case webcast::TouchbackStreamState::CleanupBlocked:return "cleanup_blocked";
            case webcast::TouchbackStreamState::Unavailable:return "faulted";default:return "inactive";}
    }
    static bool SourceMayResume(const webcast::TouchbackBinding& binding){
        if(!binding.transportReady)return false;
        const auto& reason=binding.sourceUnavailableReason;
        // Stop sharing/reselect keeps the paired transport. Release the old
        // context, but retain consent and intent while awaiting a new source.
        return reason.empty()||reason=="NATIVE_GEOMETRY_UNAVAILABLE"||reason=="CAPTURE_GEOMETRY_CHANGED"||
            reason=="CAPTURE_WINDOW_NOT_FOREGROUND"||reason=="CAPTURE_WINDOW_MINIMIZED"||reason=="CAPTURE_CHANGED"||reason=="CAPTURE_MUTED"||reason=="CAPTURE_UNAVAILABLE";
    }
    std::optional<Json> ObserveHidTouchback(const Json& target){
        const auto parsed=ParseTouchTarget(target);if(!parsed||!adapter||!hid)return {};
        const auto projection=adapter->Capture();
        const bool source=std::any_of(projection.at("sessions").begin(),projection.at("sessions").end(),[&](const auto& s){
            return s.at("protocol")=="hid"&&s.at("session").at("id")==parsed->session.id&&s.at("session").at("generation")==std::to_string(parsed->session.generation);});
        if(!source)return {};
        const bool current=std::any_of(projection.at("presentation").at("slots").begin(),projection.at("presentation").at("slots").end(),[&](const auto& slot){
            return slot.value("occupied",false)&&TouchTarget(slot.at("target"))==target;});
        if(!current)return {};
        const auto key=target.dump();const bool optIn=ui&&touchbackOptIn[key],requested=touchbackRequests[key];
        const auto input=hid->InputSnapshot(*parsed);
        const bool active=input&&input->state==sources::UnifiedInputState::Active;
        const bool effective=optIn&&requested&&active&&ui->TouchbackEnabled(*parsed);
        const bool paused=optIn&&requested&&active&&ui->TouchbackArmed(*parsed)&&!effective;
        std::string phase="inactive",reason=!input?"INPUT_SOURCE_BINDING_UNAVAILABLE":!optIn?"RECEIVER_OPT_IN_REQUIRED":!requested?"DISABLED":"WAITING_FOR_INPUT_CONTEXT";
        if(input){
            if(input->state==sources::UnifiedInputState::Blocked){phase="cleanup_blocked";reason=input->diagnosticReason;}
            else if(input->state==sources::UnifiedInputState::Faulted){phase="faulted";reason=input->diagnosticReason;}
            else if(input->state==sources::UnifiedInputState::Closing)phase="closing";
            else if(effective||paused){phase="active";reason=effective?"ACTIVE":"INPUT_WINDOW_INACTIVE";}
            else if(optIn&&requested)phase="opening";
        }
        const auto failure=touchbackFailures.find(key);
        if((phase=="inactive"||inputModeFailed.count(key))&&failure!=touchbackFailures.end()){phase="faulted";reason=failure->second;}
        if(!touchbackMasterEnabled&&phase!="cleanup_blocked"&&phase!="closing"){phase="inactive";reason="RECEIVER_INPUT_DISABLED";}
        Json state={{"target",target},{"receiverOptIn",optIn},{"controllerRequested",requested},{"effectiveEnabled",effective},
            {"acceptedInputTypes",effective||paused?Json(input->inputTypes):Json::array()},{"lifecycleState",phase},{"ownerDiagnosticReason",reason},
            {"resolutionPreference","inherit"},{"resolutionState","inherit"},{"canvasRevision",projection.at("presentation").at("lifecycleGeneration")},
            {"geometryRevision",target.at("bindingGeneration")},{"revision","0"},{"diagnosticReason",reason}};
        if(input&&input->streamId){state["streamId"]=input->streamId;state["format"]="input-sample-v1";}
        return control::TouchbackControl::ProjectState(state);
    }
    std::optional<Json> ObserveTouchback(const Json& target){
        if(auto state=ObserveHidTouchback(target))return state;
        const auto parsed=ParseTouchTarget(target);if(!parsed||!adapter||!web)return {};
        const auto projection=adapter->Capture();
        const bool source=std::any_of(projection.at("sessions").begin(),projection.at("sessions").end(),[&](const auto& s){return s.at("protocol")=="webcast"&&s.at("session").at("id")==parsed->session.id&&s.at("session").at("generation")==std::to_string(parsed->session.generation);});
        if(!source)return {};
        for(const auto& slot:projection.at("presentation").at("slots"))if(slot.value("occupied",false)&&TouchTarget(slot.at("target"))==target){
            const auto key=target.dump();const bool optIn=ui&&touchbackOptIn[key],requested=touchbackRequests[key];const auto b=web->TouchbackBindingFor(*parsed);
            const bool effective=optIn&&requested&&b&&b->transportReady&&b->sourceReady&&b->enabled&&b->state==webcast::TouchbackStreamState::Active&&ui->TouchbackEnabled(*parsed);
            const bool paused=optIn&&requested&&b&&b->transportReady&&b->sourceReady&&b->enabled&&b->state==webcast::TouchbackStreamState::Active&&ui->TouchbackArmed(*parsed)&&!effective;
            std::string phase=b?TouchbackPhase(b->state):"inactive";
            if(b&&b->diagnosticReason=="NATIVE_CLEANUP_PENDING")phase="cleanup_blocked";
            const auto failure=touchbackFailures.find(key);
            if((phase=="inactive"||inputModeFailed.count(key))&&failure!=touchbackFailures.end())phase="faulted";
            const auto ownerReason=failure!=touchbackFailures.end()&&(phase=="faulted"||!b)?failure->second:b?b->diagnosticReason:std::string{};
            std::string reason=effective?"ACTIVE":paused?"INPUT_WINDOW_INACTIVE":!optIn?"RECEIVER_OPT_IN_REQUIRED":!requested?"DISABLED":b&&!b->diagnosticReason.empty()?b->diagnosticReason:"WAITING_FOR_INPUT_CONTEXT";
            if(requested&&optIn&&!effective&&phase=="inactive")phase=b&&!b->sourceReady?"faulted":"opening";
            if(consentRequests.count(key)){phase="opening";reason="INPUT_PERMISSION_PENDING";}
            if(!touchbackMasterEnabled&&phase!="cleanup_blocked"&&phase!="closing"){phase="inactive";reason="RECEIVER_INPUT_DISABLED";}
            Json state={{"target",target},{"receiverOptIn",optIn},{"controllerRequested",requested},{"effectiveEnabled",effective},
                {"acceptedInputTypes",effective||paused?Json(b->inputTypes):Json::array()},{"lifecycleState",phase},{"ownerDiagnosticReason",ownerReason},
                {"resolutionPreference","inherit"},{"resolutionState","inherit"},
                {"canvasRevision",projection.at("presentation").at("lifecycleGeneration")},{"geometryRevision",target.at("bindingGeneration")},{"revision","0"},{"diagnosticReason",reason}};
            if(b&&b->streamId){state["streamId"]=b->streamId;state["format"]="input-sample-v1";}return control::TouchbackControl::ProjectState(state);
        }return {};
    }
    void CloseTouchback(const Json& target){
        const auto parsed=ParseTouchTarget(target);if(!parsed||!web)return;const auto b=web->TouchbackBindingFor(*parsed);if(!b)return;
        if(b->state==webcast::TouchbackStreamState::Opening){
            // Master or automatic withdrawal stops input immediately. Keep the
            // pending open addressable so a late native success can be closed
            // on the same authenticated channel, without reopening input.
            if(touchbackMasterEnabled&&openingAutoTouchback!=target.dump()&&!IsPreview(runtime->Snapshot(),*parsed))web->FenceTouchback(*parsed);
            else if(auto pending=pendingTouchbackStreams.find(b->pendingCommandId);pending!=pendingTouchbackStreams.end())
                pending->second.withdrawn=true;
            return;
        }
        if(b->streamId&&b->pendingCommandId.empty()&&!touchbackCleanupAttempted[target.dump()]){
            touchbackCleanupAttempted[target.dump()]=true;
            const auto command=control::NewControlUuid();pendingTouchbackStreams[command]={target};
            if(!web->CloseTouchback(*parsed,command,"requested"))pendingTouchbackStreams.erase(command);
        }
    }
    bool TryOpenTouchback(const Json& target){
        const auto parsed=ParseTouchTarget(target);if(!parsed||!ui||!web)return false;const auto key=target.dump();
        if(!touchbackMasterEnabled||!touchbackRequests[key]||!touchbackOptIn[key]||touchbackAttempted[key])return false;
        if(IsPreview(runtime->Snapshot(),*parsed))return false;
        const auto b=web->TouchbackBindingFor(*parsed);if(!b||!b->desktopSource||!b->transportReady)return false;
        if(const auto pending=consentRequests.find(key);pending!=consentRequests.end()){
            if(!pending->second.accepted||!b->sourceReady)return false;
            consentRequests.erase(pending);
        }
        if(!b->sourceReady){
            if(b->sourceUnavailableReason=="LOCAL_INPUT_DISABLED"&&!consentRequests.count(key)){
                const auto request=control::NewControlUuid();
                if(web->RequestTouchbackConsent(*parsed,request))consentRequests[key]={request,std::chrono::steady_clock::now()};
                else {touchbackRequests[key]=false;touchbackFailures[key]="INPUT_PERMISSION_REQUEST_FAILED";}
            }
            return false;
        }
        if(b->state==webcast::TouchbackStreamState::CleanupBlocked){CloseTouchback(target);return false;}
        if(b->state!=webcast::TouchbackStreamState::Bound&&b->state!=webcast::TouchbackStreamState::Unavailable)return false;
        touchbackAttempted[key]=true;const auto command=control::NewControlUuid();pendingTouchbackStreams[command]={target};
        if(web->OpenTouchback(*parsed,command,InputMode(key)==ui::TouchbackInputMode::TouchToMouse))return true;
        pendingTouchbackStreams.erase(command);touchbackFailures[key]=InputMode(key)==ui::TouchbackInputMode::TouchToMouse?"INPUT_MODE_UNSUPPORTED":"INPUT_OPEN_REJECTED";if(inputModeSwitching.erase(key))inputModeFailed.insert(key);else touchbackRequests[key]=false;return false;
    }
    bool EnableTouchback(const Json& target,bool enabled){
        if(enabled&&!touchbackMasterEnabled){touchbackFailures[target.dump()]="RECEIVER_INPUT_DISABLED";return false;}
        if(enabled){
            const auto route=ParseTouchTarget(target);
            if(!route||IsPreview(runtime->Snapshot(),*route))return false;
        }
        if(!enabled){const auto pending=consentRequests.find(target.dump());if(pending!=consentRequests.end()){
            if(web)if(const auto parsed=ParseTouchTarget(target))web->RequestTouchbackConsent(*parsed,pending->second.id,true);
            consentRequests.erase(pending);
        }}
        if(ObserveHidTouchback(target)){
            const auto parsed=ParseTouchTarget(target);if(!parsed||!ui||!hid)return false;
            const auto key=target.dump();
            if(enabled&&!hid->SupportsDesktopTouchback(*parsed)){touchbackFailures[key]="DESKTOP_INPUT_ONLY";return false;}
            if(enabled&&!touchbackOptIn[key])return false;
            if(!enabled){
                touchbackRequests[key]=false;ui->SetTouchbackEnabled(*parsed,false);
                SyncTouchbackLayoutProtection();
                touchbackFailures.erase(key);inputModeFailed.erase(key);inputModeSwitching.erase(key);
                return hid->SetTouchbackEnabled(*parsed,false);
            }
            const auto platform = hid->ResolveNa20TouchbackPlatform(parsed->session);
            if (!platform || !ObserveHidTouchback(target)) {
                touchbackFailures[key] = "INPUT_CONTEXT_CHANGED";
                return false;
            }
            if (platform->empty() || *platform == "ios") {
                touchbackFailures[key] = platform->empty() ? kTouchbackPlatformUnknown : kTouchbackPlatformUnsupported;
                return false;
            }
            if(!hid->SupportsInputMode(*parsed,InputMode(key))){touchbackFailures[key]="INPUT_MODE_UNSUPPORTED";return false;}
            if(!hid->SetTouchbackEnabled(*parsed,true,InputMode(key))){
                const auto failed=hid->InputSnapshot(*parsed);touchbackFailures[key]=failed&&!failed->diagnosticReason.empty()?failed->diagnosticReason:"INPUT_OPEN_REJECTED";
                Log::Write(Log::LogLevel::Error,Log::LogCategory::Hid,L"HID input enable failed: %hs",touchbackFailures[key].c_str());return false;
            }
            const auto input=hid->InputSnapshot(*parsed);
            if(input&&input->state==sources::UnifiedInputState::Active){
                // Publish protection before the native UI starts routing input.
                SyncTouchbackLayoutProtection(parsed);
                if(!IsPreview(runtime->Snapshot(),*parsed)&&(openingAutoTouchback!=key||AutoTouchbackCurrent(*parsed))&&
                   ui->SetTouchbackEnabled(*parsed,true,input->maxContacts,input->limits,InputMode(key),GestureSettings(key))){
                    touchbackFailures.erase(key);inputModeFailed.erase(key);inputModeSwitching.erase(key);
                    SetTouchbackRequest(key,true);return true;
                }
                SyncTouchbackLayoutProtection();
            }
            hid->SetTouchbackEnabled(*parsed,false);return false;
        }
        const auto parsed=ParseTouchTarget(target);if(!parsed||!ui||!web||!ObserveTouchback(target))return false;const auto key=target.dump();
        if(enabled&&!touchbackOptIn[key])return false;
        const auto current=web->TouchbackBindingFor(*parsed);
        if(enabled&&(!webcast::FullScreenWebCastInputSource(web->SourceInfoFor(*parsed))||(current&&!current->desktopSource))){touchbackFailures[key]="DESKTOP_INPUT_ONLY";return false;}
        if(enabled&&consentRequests.count(key))return true;
        if(enabled&&current&&(current->state==webcast::TouchbackStreamState::CleanupBlocked||current->state==webcast::TouchbackStreamState::Closing))return false;
        if(enabled){touchbackFailures.erase(key);inputModeFailed.erase(key);}
        SetTouchbackRequest(key,enabled);touchbackAttempted[key]=false;touchbackCleanupAttempted[key]=false;
        SyncTouchbackLayoutProtection();
        if(!enabled){touchbackRebinding.erase(key);inputModeSwitching.erase(key);inputModeFailed.erase(key);}
        if(!enabled){ui->SetTouchbackEnabled(*parsed,false);CloseTouchback(target);return true;}
        const auto b=web->TouchbackBindingFor(*parsed);
        if(!b||!b->transportReady)web->RetryTouchback(*parsed);
        TryOpenTouchback(target);return true;
    }
    static Json HidSourceInfo(const std::optional<sources::Na20CastSourceInfo>& info)
    {
        Json source={{"platform","unknown"},{"clientKind","hardware"},{"product","na20-nt10"},
                     {"displaySurface","monitor"},{"displayRole","unknown"}};
        if (!info) return source;
        if (!info->firmwareVersion.empty()) source["na20"] = {{"firmwareVersion", info->firmwareVersion}};
        if (!info->nt10) return source;
        const auto& nt10 = *info->nt10;
        if (auto platform = sources::NormalizeNa20UsbHostOs(nt10.usbHostOs); !platform.empty())
            source["platform"] = std::move(platform);
        source["nt10"]={{"firmwareVersion",nt10.firmwareVersion},{"model",nt10.model},{"usbHostOs",nt10.usbHostOs}};
        return source;
    }
    static sources::Na20TouchbackFirmwareStatus HidTouchbackFirmware(const std::optional<sources::Na20CastSourceInfo>& info)
    {
        if (!info) return {};
        const auto tailVersion = info->nt10 ? std::string_view{info->nt10->firmwareVersion} : std::string_view{};
        return sources::CheckNa20TouchbackFirmware(info->firmwareVersion, tailVersion);
    }
    static std::string HidTouchbackFirmwareNotice(const sources::Na20TouchbackFirmwareStatus& firmware, ui::UiLanguage language)
    {
        if (!firmware.na20Outdated && !firmware.tailOutdated) return {};
        const std::string device = firmware.na20Outdated
            ? (firmware.tailOutdated ? ui::ReceiverText(language, "touchbackFirmwareBoth") : "NA20")
            : "Tail";
        return ui::ReceiverText(language, "noticeTouchbackFirmwareOutdated", device);
    }
    static bool HidTouchbackPlatformUnknown(const std::optional<sources::Na20CastSourceInfo>& info, const Json& source)
    {
        return info && info->platformCheckedForTouchback && source.at("platform") == "unknown";
    }
    std::optional<Json> ObserveInputMode(const Json& target){
        const auto state=ObserveTouchback(target);if(!state)return {};
        const auto parsed=ParseTouchTarget(target);if(!parsed)return {};
        const bool hidTarget=ObserveHidTouchback(target).has_value();
        const bool hidSource=hidTarget&&hid&&hid->SupportsDesktopTouchback(*parsed);
        const auto info=hidSource?hid->Na20SourceFor(parsed->session):std::nullopt;
        const auto source=hidSource?HidSourceInfo(info):web?web->SourceInfoFor(*parsed):webcast::UnknownWebCastSource();
        const bool supported=hidTarget?(hidSource&&source.at("platform")!="ios"&&!HidTouchbackPlatformUnknown(info,source)):
            webcast::FullScreenWebCastInputSource(source);
        const auto key=target.dump();return Json{{"target",target},{"inputMode",ui::TouchbackInputModeName(InputMode(key))},
            {"gestureSettings",Json::parse(ui::TouchMouseSettingsJson(GestureSettings(key)))},{"switching",inputModeSwitching.count(key)!=0},
            {"supported",supported},{"source",source},{"gestureControlSupported",!hidTarget||(hid&&hid->SupportsInputMode(*parsed,ui::TouchbackInputMode::TouchToMouse))},{"state",touchback.Snapshot(Json::array({target})).at(0)}};
    }
    bool SetInputMode(const Json& target,const std::string& value,std::optional<ui::TouchMouseSettings> settings={},bool explicitSelection=true){
        const auto mode=ui::ParseTouchbackInputMode(value);const auto parsed=ParseTouchTarget(target);const auto state=ObserveTouchback(target);
        if(!mode||!parsed||!state||!ui)return false;const auto key=target.dump();
        if(*mode==ui::TouchbackInputMode::TouchToMouse&&ObserveHidTouchback(target)&&!hid->SupportsInputMode(*parsed,*mode))return false;
        const bool modeChange=*mode!=InputMode(key),settingsChange=settings&&!(*settings==GestureSettings(key));
        // An explicit selection pins this route even when it equals today's
        // default. Editing gesture settings alone must not pin the mode.
        if(!modeChange&&!settingsChange){if(explicitSelection)inputModes[key]=*mode;return true;}
        if(inputModeSwitching.count(key)||state->at("lifecycleState")=="opening"||state->at("lifecycleState")=="closing"||state->at("lifecycleState")=="cleanup_blocked")return false;
        if(settingsChange){
            if(!ui->SetGestureSettings(*parsed,*settings))return false;
            for(const auto& sample:ui->TakeTouchSamples())SendTouch(sample);
            gestureSettings[key]=*settings;
        }
        if(!modeChange){if(explicitSelection)inputModes[key]=*mode;touchback.ModeChanged(target);return true;}
        ui->SetTouchbackEnabled(*parsed,false);
        // All queued old-mode samples are retired before close/reopen. Other targets retain their ordering.
        for(const auto& sample:ui->TakeTouchSamples())if(!(sample.target==*parsed))SendTouch(sample);
        inputModes[key]=*mode;inputModeFailed.erase(key);touchbackFailures.erase(key);
        const bool wanted=touchbackRequests[key]&&touchbackOptIn[key];
        if(ObserveHidTouchback(target)){
            if(!hid->SetTouchbackEnabled(*parsed,false)){inputModeFailed.insert(key);touchbackFailures[key]="INPUT_CLEANUP_PENDING";touchback.ModeChanged(target);return true;}
            if(wanted&&!EnableTouchback(target,true)){touchbackRequests[key]=true;inputModeFailed.insert(key);touchbackFailures[key]="INPUT_MODE_UNSUPPORTED";}
        }else if(web){
            const auto binding=web->TouchbackBindingFor(*parsed);
            if(binding&&binding->streamId){inputModeSwitching.insert(key);touchbackCleanupAttempted[key]=false;CloseTouchback(target);}
            else if(wanted){touchbackAttempted[key]=false;touchbackCleanupAttempted[key]=false;inputModeSwitching.insert(key);TryOpenTouchback(target);}
        }
        touchback.ModeChanged(target);return true;
    }
    void HandleWebCastControl(const webcast::PeerKey& peer,const Json& message){
        if(!web||!message.is_object())return;
        if(message.value("localInputSourceChange",false)){
            const auto parsed=message.contains("target")?ParseTouchTarget(message.at("target")):std::nullopt;
            if(!parsed||!web->TouchbackTargetMatches(peer,*parsed))return;
            const auto b=web->TouchbackBindingFor(*parsed);const auto key=message.at("target").dump();
            if(message.value("sourceInfoChanged",false)){
                if(b&&!b->desktopSource&&!SourceMayResume(*b)){
                    EnableTouchback(message.at("target"),false);touchbackFailures[key]="DESKTOP_INPUT_ONLY";
                }
                // Also advances the private console's metadata cache while
                // input is off; the standard state schema remains unchanged.
                touchback.ModeChanged(message.at("target"));
            }
            if(const auto pending=consentRequests.find(key);pending!=consentRequests.end()){
                const auto consent=message.value("consent",Json::object());
                if(consent.is_object()&&consent.value("requestId",std::string{})==pending->second.id&&consent.value("status",std::string{})!="pending"){
                    const auto status=consent.value("status",std::string{});
                    if(status=="accepted")pending->second.accepted=true;
                    else consentRequests.erase(pending);
                    if(status!="accepted"){
                        touchbackRequests[key]=false;touchbackOptIn[key]=false;touchbackFailures[key]=status=="timeout"?"INPUT_PERMISSION_TIMEOUT":"INPUT_PERMISSION_DENIED";
                        if(ui)ui->SetTouchbackEnabled(*parsed,false);touchback.Refresh(message.at("target"));return;
                    }
                }
            }
            if(!consentRequests.count(key)&&b&&(b->sourceChanged||touchbackRebinding.count(key))&&!b->sourceUnavailableReason.empty()&&!SourceMayResume(*b)){
                touchbackRequests[key]=false;touchbackRebinding.erase(key);if(ui)ui->SetTouchbackEnabled(*parsed,false);
                if(b->streamId)CloseTouchback(message.at("target"));
            }
            return;
        }
        const auto id=message.value("id",std::string{}),method=message.value("method",std::string{});
        if(method=="stream.stateChanged")return; // Current binding is observed on the owner lane in UpdateUi.
        if(message.contains("params")){
            if(method=="cast.getControlCapabilities"){
                auto result=control->Call(method,Json::object());
                if(result.status.ok()){
                    result.body["methods"]={"cast.getControlCapabilities","cast.getTouchbackState","cast.setTouchbackEnabled"};
                    result.body["events"]=Json::array();
                }
                web->SendControlResponse(peer,id,method,result.body,result.status.ok()?Json::object():Json{{"code",result.status.code}});return;
            }
            if(method!="cast.getTouchbackState"&&method!="cast.setTouchbackEnabled"){
                web->SendControlResponse(peer,id,method,Json::object(),{{"code","NOT_SUPPORTED"}});return;
            }
            const auto& params=message.at("params");const auto parsed=params.contains("target")?ParseTouchTarget(params.at("target")):std::nullopt;
            if(!parsed||!web->TouchbackTargetMatches(peer,*parsed)){
                web->SendControlResponse(peer,id,method,Json::object(),{{"code","INVALID_STATE"}});return;
            }
            // This request is bound to the authenticated sender and exact
            // presented target. Sender initiation needs no per-route RX dialog;
            // the receiver master policy remains authoritative.
            const auto requestKey=params.at("target").dump();const bool previousOptIn=touchbackOptIn[requestKey];
            if(method=="cast.setTouchbackEnabled"&&axent::control::validate_payload(method,axent::control::PayloadRole::Request,params)&&(!params.value("enabled",false)||touchbackMasterEnabled))touchbackOptIn[requestKey]=params.at("enabled").get<bool>();
            const auto result=touchback.Call(method,params);
            if(!result.status.ok())touchbackOptIn[requestKey]=previousOptIn;
            web->SendControlResponse(peer,id,method,result.body,result.status.ok()?Json::object():Json{{"code",result.status.code}});return;
        }
        const auto pending=pendingTouchbackStreams.find(id);if(pending==pendingTouchbackStreams.end())return;
        const auto target=pending->second.target;const bool withdrawn=pending->second.withdrawn;
        pendingTouchbackStreams.erase(pending);const auto parsed=ParseTouchTarget(target);if(!parsed)return;
        const auto key=target.dump();const auto b=web->TouchbackBindingFor(*parsed);
        if(method=="input.openStream"&&!message.contains("error")&&b&&b->state==webcast::TouchbackStreamState::Active){
            if(withdrawn||IsPreview(runtime->Snapshot(),*parsed)){
                touchbackCleanupAttempted[key]=false;
                CloseTouchback(target);touchback.Refresh(target);return;
            }
            if(openingAutoTouchback==key){
                if(!AutoTouchbackCurrent(*parsed)){CancelOpeningAutoTouchback();return;}
                openingAutoTouchback.reset();
            }
            if(InputMode(key)==ui::TouchbackInputMode::TouchToMouse&&(!b->SupportsGestureControl()||b->limits.allow_touch)){
                inputModeSwitching.erase(key);inputModeFailed.insert(key);touchbackFailures[key]="INPUT_MODE_UNSUPPORTED";
                if(ui)ui->SetTouchbackEnabled(*parsed,false);CloseTouchback(target);touchback.Refresh(target);return;
            }
            touchbackRebinding.erase(key);inputModeSwitching.erase(key);inputModeFailed.erase(key);
            touchbackCleanupAttempted[key]=false;
            if(!touchbackMasterEnabled||!touchbackRequests[key]||!touchbackOptIn[key]||!ui||!ui->SetTouchbackEnabled(*parsed,true,b->maxContacts,b->limits,InputMode(key),GestureSettings(key))){
                touchbackRequests[key]=false;if(ui)ui->SetTouchbackEnabled(*parsed,false);CloseTouchback(target);
            }
        }else if(method=="input.openStream"&&b&&b->sourceChanged&&SourceMayResume(*b)&&touchbackRequests[key]&&touchbackOptIn[key]){
            touchbackRebinding[key]=true;if(ui)ui->SetTouchbackEnabled(*parsed,false);
            if(b->streamId)CloseTouchback(target);
            else if(b->state==webcast::TouchbackStreamState::Unavailable)touchbackAttempted[key]=false;
        }else if(method=="input.openStream"){
            touchbackFailures[key]=b&&!b->diagnosticReason.empty()?b->diagnosticReason:"REMOTE_INPUT_REJECTED";
            if(inputModeSwitching.erase(key))inputModeFailed.insert(key);else touchbackRequests[key]=false;if(ui)ui->SetTouchbackEnabled(*parsed,false);
        }
        if(method=="input.closeStream"&&inputModeSwitching.count(key)){
            if(!message.contains("error")){touchbackAttempted[key]=false;touchbackCleanupAttempted[key]=false;if(!touchbackRequests[key])inputModeSwitching.erase(key);}
            else{inputModeSwitching.erase(key);inputModeFailed.insert(key);}
        }
        if(method=="input.closeStream"&&!message.contains("error")&&touchbackRebinding.count(key)){
            if(b&&SourceMayResume(*b)&&touchbackRequests[key]&&touchbackOptIn[key]){
                touchbackAttempted[key]=false;touchbackCleanupAttempted[key]=false;touchbackFailures.erase(key);
            }else {touchbackRebinding.erase(key);touchbackRequests[key]=false;if(ui)ui->SetTouchbackEnabled(*parsed,false);}
        }
        touchback.Refresh(target);
    }
    void SendTouch(const ui::PresentationTouchSample& sample){
        if(!touchbackMasterEnabled||!ui||sample.target.session.id.empty())return;
        if(hid&&hid->InputSnapshot(sample.target)){
            const auto key=NativeTouchTarget(sample.target).dump();
            if(touchbackOptIn[key]&&touchbackRequests[key]&&ui->TouchbackArmed(sample.target)&&!hid->SendTouch(sample)){
                const auto input=hid->InputSnapshot(sample.target);
                touchbackFailures[key]=input&&!input->diagnosticReason.empty()?input->diagnosticReason:"INPUT_SAMPLE_REJECTED";
                ui->SetTouchbackEnabled(sample.target,false);touchbackRequests[key]=false;
                hid->SetTouchbackEnabled(sample.target,false);
            }
            return;
        }
        if(!web)return;
        const auto target=NativeTouchTarget(sample.target);const auto key=target.dump();
        const auto b=web->TouchbackBindingFor(sample.target);
        // Already captured samples include the terminal Cancel produced by a
        // temporary window pause. They still belong to this authorized context.
        if(!touchbackOptIn[key]||!touchbackRequests[key]||!ui->TouchbackArmed(sample.target)||!b||!b->enabled||b->state!=webcast::TouchbackStreamState::Active)return;
        webcast::TouchbackFrame frame;frame.cursor=sample.timeUs;frame.inputType=sample.inputType;frame.mouse=sample.mouse;
        for(const auto& touch:sample.contacts)frame.records.push_back({touch.contactId,
            touch.phase==ui::PresentationTouchPhase::Down?webcast::TouchbackPhase::Down:touch.phase==ui::PresentationTouchPhase::Up?webcast::TouchbackPhase::Up:
            touch.phase==ui::PresentationTouchPhase::Cancel?webcast::TouchbackPhase::Cancel:webcast::TouchbackPhase::Move,
            static_cast<std::uint16_t>(std::lround(std::clamp(touch.x,0.0,1.0)*65535.0)),static_cast<std::uint16_t>(std::lround(std::clamp(touch.y,0.0,1.0)*65535.0))});
        const bool sent=web->SendTouchback(sample.target,frame);
        if(sample.inputType==axent::input::Type::Mouse&&sample.mouse.kind==axent::input::MouseKind::Wheel){
            if(!sent)++wheelSendFailed;
            else{++wheelSentSamples;
                (sample.mouse.wheel_x>=0?wheelSentPositiveX:wheelSentNegativeX)+=std::abs(double(sample.mouse.wheel_x));
                (sample.mouse.wheel_y>=0?wheelSentPositiveY:wheelSentNegativeY)+=std::abs(double(sample.mouse.wheel_y));}
        }
        if(!sent){touchbackFailures[key]="INPUT_SAMPLE_REJECTED";touchbackRequests[key]=false;ui->SetTouchbackEnabled(sample.target,false);CloseTouchback(target);}
    }
    control::ControlPlane endpoint;
    std::map<std::string,Json> receiverObservations;
    struct UiOperation {Json params;std::optional<std::uint64_t> sidebarDoubleClickMasterRevision;};
    std::map<std::string,UiOperation> uiOperations;
    std::string uiClient;
    std::set<std::string> failedProviders;
    bool started=false,stopped=true;
    Json startup;
    std::shared_ptr<control::IPresentationSettingsStore> store;
    struct OwnerRequest {
        std::function<axent::control::ControlResult()> execute;
        std::promise<axent::control::ControlResult> result;
        std::atomic<unsigned> state{0}; // queued/running/cancelled
    };
    std::mutex requestsMutex;
    std::deque<std::shared_ptr<OwnerRequest>> requests;
    bool requestsClosed=false;
    std::map<std::string,Json> authentication;
    std::string legacySignature;
    Json previousWebCode;
    Json previousAccessCode;

    static Json Challenge(const airplay::ProtocolPasswordChallenge& value,bool secret) {
        Json result={{"attemptId",std::to_string(value.candidateId)},{"challengeId",std::to_string(value.challengeId)},
            {"displayRequestId",std::to_string(value.displayRequestId)},{"codeGeneration",std::to_string(value.codeGeneration)}};
        if(secret&&value.code[0])result["pinCode"]=value.code.data();return result;
    }
    Json AirPlayCode(const Json& challenges,bool secret,bool access=false) const {
        const auto prepared=access&&service?service->privateAccessCode():airplay::ProtocolAccessCode{};
        const bool available=access?prepared.generation!=0:!challenges.empty();
        Json result={{"enabled",Enabled("airplay")&&options.airplay.randomPassword},{"hasPinCode",available},
            {"protocol","airplay"},{"generatedBy","nearcast"},{"pinDisplay","both"},{"visibility","both"},
            {"redactionRequired",true},{"redacted",available&&!secret},{"challenges",challenges},{"scope",access?"access":"challenge"}};
        if(access){result["codeGeneration"]=std::to_string(prepared.generation);if(secret&&available)result["pinCode"]=prepared.code.data();}
        else if(challenges.size()==1){result["codeGeneration"]=challenges[0].at("codeGeneration");if(secret&&challenges[0].contains("pinCode"))result["pinCode"]=challenges[0].at("pinCode");}
        return result;
    }
    Json WebCastCodeConfig(const std::string& backend,const std::string& code,bool secret) const {
        Json result={{"enabled",Enabled("webcast")},{"hasPinCode",!code.empty()},{"protocol","webcast"},{"backend",backend},
            {"generatedBy",backend=="local"?"nearcast":"external"},{"pinDisplay","both"},{"visibility","both"},
            {"redactionRequired",true},{"redacted",!code.empty()&&!secret}};
        if(secret&&!code.empty())result["pinCode"]=code;
        return result;
    }
    Json CodeState(const std::string& protocol,bool secret,const std::string& attempt={}) {
        if(protocol=="airplay"){
            Json challenges=Json::array();
            {std::lock_guard<std::mutex> lock(observer.mutex);for(const auto& c:observer.challenges)
                if(c.challengeId&&(attempt.empty()||attempt==std::to_string(c.candidateId)))challenges.push_back(Challenge(c,secret));}
            return AirPlayCode(challenges,secret,attempt.empty());
        }
        const auto selected=web?web->BackendObservation().selected:webcast::WebCastBackendKind::None;
        const std::string backend=selected==webcast::WebCastBackendKind::Cloud?"cloud":selected==webcast::WebCastBackendKind::Local?"local":"none";
        const auto code=web&&backend!="none"?web->PrivatePairCode():std::string{};
        auto result=WebCastCodeConfig(backend,code,secret);
        const auto projectCode=[secret](const std::string& pin){
            Json entry={{"hasPinCode",!pin.empty()}};
            if(secret&&!pin.empty())entry["pinCode"]=pin;
            return entry;
        };
        result["backends"]={{"cloud",projectCode(web?web->PrivateCloudPairCode():std::string{})},
            {"local",projectCode(web?web->PrivateLocalPairCode():std::string{})}};
        return result;
    }
    axent::control::ControlResult ShowWebCastCode(const std::string& requestedBackend={},const std::string& requestId={}) {
        if(!ui||!web)return {Status::unavailable(),Json::object()};
        // Resolve the same code as the native prompt on the owner lane.
        const std::string backend=requestedBackend.empty()?(web->Snapshot().cloudReady?"cloud":"local"):requestedBackend;
        const auto code=backend=="cloud"?web->PrivateCloudPairCode():web->PrivateLocalPairCode();
        UpdateUi();
        if(code.empty()||!ui->ShowWebCastCode(requestedBackend))return {Status::unavailable(),Json::object()};
        Json event={{"pinCode",code},{"config",WebCastCodeConfig(backend,code,true)},
            {"visibility","both"},{"redactionRequired",true},{"requestedAt",ObservedAt()}};
        if(!requestId.empty())event["requestId"]=requestId;
        endpoint.QueueEvent(control::kCastPinCodeRequired,std::move(event));
        return {Status::success(),Json::object()};
    }
    void PublishCodeChanges(){
        std::deque<LocalObserver::CodeEvent> events;
        {std::lock_guard<std::mutex> lock(observer.mutex);events.swap(observer.codeEvents);}
        for(const auto& e:events){
            // Dedicated credential stream: retain exact occurrence identity even
            // if creation and consumption both happened between host polls.
            auto entry=Challenge(e.challenge,e.available);
            auto config=AirPlayCode(e.available?Json::array({entry}):Json::array(),true);
            endpoint.QueueEvent(control::kCastPinCodeChanged,{{"changedFields",Json::array({"hasPinCode","pinCode","challenges"})},
                {"config",config},{"challenge",entry},{"reason","generated"},{"updatedAt",ObservedAt()},{"redactionRequired",true}});
            if(e.available)endpoint.QueueEvent(control::kCastPinCodeRequired,{{"source",{{"protocol","airplay"}}},
                {"pinCode",e.challenge.code.data()},{"config",config},{"visibility","both"},{"redactionRequired",true},{"requestedAt",ObservedAt()}});
        }
        auto access=CodeState("airplay",true);access.erase("challenges");
        if(access!=previousAccessCode){
            endpoint.QueueEvent(control::kCastPinCodeChanged,{{"changedFields",Json::array({"pinCode","codeGeneration","hasPinCode"})},
                {"config",access},{"reason","generated"},{"updatedAt",ObservedAt()},{"redactionRequired",true}});
            previousAccessCode=std::move(access);
        }
        auto current=CodeState("webcast",true);
        if(current!=previousWebCode){
            if(!previousWebCode.is_null()){
                auto config=current;
                config.erase("backends");
                endpoint.QueueEvent(control::kCastPinCodeChanged,{{"changedFields",Json::array({"backend","hasPinCode","pinCode","backends"})},
                    {"config",std::move(config)},{"reason","backendChanged"},{"updatedAt",ObservedAt()},{"redactionRequired",true}});
            }
            previousWebCode=std::move(current);
        }
    }

    axent::control::ControlResult OnOwner(std::function<axent::control::ControlResult()> execute){
        auto r=std::make_shared<OwnerRequest>();r->execute=std::move(execute);auto future=r->result.get_future();
        {std::lock_guard<std::mutex> lock(requestsMutex);if(requestsClosed)return {Status::unavailable(),Json::object()};
            if(requests.size()>=64)return {Status::busy(),Json::object()};requests.push_back(r);}
        if(future.wait_for(std::chrono::seconds(3))!=std::future_status::ready){unsigned queued=0;r->state.compare_exchange_strong(queued,2);return {Status::timeout(),{{"reason","UNKNOWN_OUTCOME"}}};}
        return future.get();
    }
    void DrainOwnerRequests(){
        std::deque<std::shared_ptr<OwnerRequest>> batch;
        {std::lock_guard<std::mutex> lock(requestsMutex);batch.swap(requests);}
        for(const auto& r:batch){unsigned queued=0;if(!r->state.compare_exchange_strong(queued,1))continue;
            axent::control::ControlResult result{Status::internal_error(),Json::object()};
            try{result=r->execute();}catch(const std::invalid_argument&){result.status=Status::invalid_argument();}catch(...){}
            // Apply, capture and publish on the same host lane before replying.
            control->Poll();r->result.set_value(std::move(result));
        }
    }
    void SealOwnerRequests(){
        std::lock_guard<std::mutex> lock(requestsMutex);requestsClosed=true;
        for(const auto& r:requests){unsigned queued=0;if(r->state.compare_exchange_strong(queued,2))r->result.set_value({Status::unavailable(),Json::object()});}
        requests.clear();
    }
    Json AirPlayState(){
        const auto published=service?service->discoveryState():airplay::ProtocolDiscoveryState{};
        Json attempts=Json::array();for(const auto& a:authentication)attempts.push_back(a.second);
        std::uint64_t drops=0;{std::lock_guard<std::mutex> lock(observer.mutex);drops=observer.droppedAuthenticationEvents;}
        return {{"enabled",Enabled("airplay")},{"displayName",published.name.empty()?options.airplay.name:published.name},
            {"publishState",Enabled("airplay")?published.publishState:"unpublished"},{"randomPasswordEnabled",options.airplay.randomPassword},
            {"attempts",std::move(attempts)},{"observationDrops",std::to_string(drops)}};
    }
    axent::control::ControlResult Snapshot()const {
        return control->Call("cast.getStatus",{{"controlVersion",1},{"include",Json::array({"unifiedControl"})}});
    }
    std::optional<Json> FindTarget(const Json& p,const std::string& id)const {
        std::optional<Json> found;
        for(const auto& slot:p.at("presentation").at("slots"))if(slot.value("occupied",false)&&slot.at("target").at("session").at("id")==id){
            if(found)return std::nullopt;found=slot.at("target");
        }
        return found;
    }
    axent::control::ControlResult LegacyAudioWrite(const Json& params,bool mute){
        const auto field=mute?"muted":"enabled";
        if(!axent::control::validate_payload(mute?"cast.setMuted":"cast.setAudio",axent::control::PayloadRole::Request,params)||!params.contains(field)||!params[field].is_boolean())return {Status::invalid_argument(),Json::object()};
        return OnOwner([this,params,mute,field]{
            const auto id=params.value("sessionId",std::string{});const bool enabled=mute?!params.at(field).get<bool>():params.at(field).get<bool>();
            if(id.empty()){
                if(!runtime->SetMasterMuted(!enabled))return axent::control::ControlResult{Status::unavailable(),Json::object()};
            }else{
                const auto p=adapter->Capture();const auto target=FindTarget(p,id);
                if(!target)return axent::control::ControlResult{Status::not_found(),Json::object()};
                const auto r=adapter->Mutate(*target,false,enabled);if(!r.accepted)return axent::control::ControlResult{r.status,{{"reason",r.reason}}};
            }
            return axent::control::ControlResult{Status::success(),control::LegacyUnifiedAudio(adapter->Capture(),id)};
        });
    }
    axent::control::ControlResult LegacyStop(const Json& params){
        if(!axent::control::validate_payload("cast.stopSession",axent::control::PayloadRole::Request,params))return {Status::invalid_argument(),Json::object()};
        return OnOwner([this,params]{
            const auto id=params.value("sessionId",std::string{});auto p=adapter->Capture();bool accepted=true;
            if(!id.empty()){
                const auto target=FindTarget(p,id);if(!target)return axent::control::ControlResult{Status::not_found(),Json::object()};
                const auto r=adapter->Mutate(*target,true,false);if(!r.accepted)return axent::control::ControlResult{r.status,{{"accepted",false},{"receiverPhase","stopping"},{"reason",r.reason}}};
            }else{
                // A finite source/transport boundary. Retire ingress before
                // owner cleanup; neither service is stopped or restarted.
                for(const auto& slot:p.at("presentation").at("slots"))if(slot.value("occupied",false)){
                    const auto r=adapter->Mutate(slot.at("target"),true,false);accepted=r.accepted&&accepted;
                }
                if(service)service->requestDisconnectAll();
                if(web)web->StopCurrentPeers();
                if(hid)accepted=hid->QuiesceCurrent()&&accepted;
                Drain();
                // Stop-all also cancels startup's pending Presentation intent
                // when only authentication/data-only connections existed.
                accepted=runtime->SetPresentationLayout(false)&&accepted;
            }
            return axent::control::ControlResult{accepted?Status::success():Status::internal_error(),{{"accepted",accepted},{"receiverPhase","stopping"}}};
        });
    }
    void PublishAuthentication(){
        std::deque<Json> events;{std::lock_guard<std::mutex> lock(observer.mutex);events.swap(observer.authenticationEvents);}
        for(const auto& e:events){
            authentication[e.at("attemptId").get<std::string>()]=e;
            while(authentication.size()>104){auto old=std::find_if(authentication.begin(),authentication.end(),[](const auto& x){return x.second.at("state")=="ended"||x.second.at("state")=="timedOut"||x.second.at("state")=="failed";});if(old==authentication.end())old=authentication.begin();authentication.erase(old);}
            control->Poll();
            const auto phase=e.at("state").get<std::string>();const auto reason=e.value("reason",std::string{});
            auto snapshot=Snapshot();
            if(phase=="incoming"&&snapshot.status.ok()&&control::LegacyUnifiedSession(snapshot.body).at("receiverPhase")!="rendering")endpoint.QueueEvent(control::kCastSessionIncoming,{{"receiverPhase","incoming"},{"protocol","airplay"},{"authRequired",options.airplay.randomPassword}});
            if(reason=="wrongPin"||phase=="timedOut")endpoint.QueueEvent(control::kCastPinCodeAuthFailed,{{"authFailureReason",phase=="timedOut"?"timeout":"wrongPin"},{"failedAt",ObservedAt()}});
        }
    }
    void PublishLegacyChanges(){
        auto p=Snapshot();if(!p.status.ok())return;auto legacy=control::LegacyUnifiedStatus(p.body);legacy.erase("sampledAt");
        const auto signature=legacy.dump();if(signature!=legacySignature){legacySignature=signature;endpoint.NotifyStatusChanged();}
    }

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
    bool AllowsWsPreferenceWrites()const {
        return !activeControlEndpoint.ListensOnLan();
    }
    Json ReceiverSettings() {
        const auto stored=control->StoredSettings();
        const auto airplay=AirPlayState();
        const auto nextEndpoint=control::ResolveReceiverControlEndpoint(stored);
        auto configured=airplayPreferences;
        configured["controlPort"]=nextEndpoint.port;
        configured["controlListenOnLan"]=nextEndpoint.ListensOnLan();
        const Json applied={{"airplayName",airplay.at("displayName")},
            {"airplayRandomPassword",options.airplay.randomPassword},
            {"controlPort",endpoint.LocalPort()},{"controlListenOnLan",activeControlEndpoint.ListensOnLan()}};
        auto pending=Json::array();
        for(const auto* field:{"airplayRandomPassword","controlPort","controlListenOnLan"})
            if(configured.at(field)!=applied.at(field))pending.push_back(field);
        return {{"runtimeInstanceId",control->RuntimeInstanceId()},
            {"storeRevision",std::to_string(stored.revision.value_or(0))},
            {"storageState",stored.state},{"backupAvailable",stored.backupAvailable},
            {"recoveredFromBackup",stored.recoveredFromBackup},
            {"supportsPersistence",stored.writable && AllowsWsPreferenceWrites()},
            {"restartOnlyFields",Json::array({"airplayRandomPassword","controlPort","controlListenOnLan"})},
            {"configured",configured},{"applied",applied},{"airplayEnabled",Enabled("airplay")},
            {"publishState",airplay.at("publishState")},{"pendingRestart",pending},
            {"persistedOverrides",stored.overrides}};
    }
    axent::control::ControlResult ReceiverSettingsCall(const std::string& method,const Json& params) {
        using Result=axent::control::ControlResult;
        if(method=="cast.getReceiverSettings")
            return params.empty()?Result{Status::success(),ReceiverSettings()}:Result{Status::invalid_argument(),Json::object()};
        if(!AllowsWsPreferenceWrites())
            return {Status::invalid_state(),{{"reason","SETTINGS_REQUIRE_LOCAL_CONTROL"}}};
        if(!params.contains("runtimeInstanceId") || !params.at("runtimeInstanceId").is_string() ||
           !params.contains("expectedStoreRevision") || !params.at("expectedStoreRevision").is_string())
            return {Status::invalid_argument(),Json::object()};
        const auto expected=axent::control::parse_decimal_uint64(params.at("expectedStoreRevision").get_ref<const std::string&>());
        if(!expected)return {Status::invalid_argument(),Json::object()};
        if(params.at("runtimeInstanceId")!=control->RuntimeInstanceId())
            return {Status::invalid_state(),{{"reason","RUNTIME_INSTANCE_CHANGED"}}};
        if(method=="cast.restoreReceiverSettings") {
            if(params.size()!=3 || !params.contains("source") || (params.at("source")!="backup" && params.at("source")!="defaults"))
                return {Status::invalid_argument(),Json::object()};
            const auto source=params.at("source")=="backup"?control::SettingsRestoreSource::Backup:control::SettingsRestoreSource::Defaults;
            auto saved=control->WriteReceiverSettings(Json::object(),source,*expected);
            if(!saved.status.ok())return saved;
            saved.body["settings"]=ReceiverSettings();
            saved.body["applicationStatus"]="pendingRestart";
            return saved;
        }
        if(params.size()!=4 || !params.contains("persist") || !params.at("persist").is_boolean() ||
           !params.contains("patch") || !params.at("patch").is_object() || params.at("patch").size()!=1)
            return {Status::invalid_argument(),Json::object()};
        const auto& patch=params.at("patch");
        const auto field=patch.begin().key();
        const auto& value=patch.begin().value();
        const bool controlPreference=control::IsReceiverControlPreferenceValue(field,value);
        if(!controlPreference && !control::IsAirPlayPreferenceValue(field,value))
            return {Status::invalid_argument(),Json::object()};
        if(controlPreference && !params.at("persist").get<bool>())
            return {Status::invalid_argument(),{{"reason","SETTINGS_REQUIRE_PERSISTENCE"}}};
        Result result{Status::success(),{{"persistenceStatus","notRequested"}}};
        if(params.at("persist").get<bool>()) {
            result=control->WriteReceiverSettings(patch,std::nullopt,*expected);
            if(!result.status.ok())return result;
        } else if(control->StoredSettings().revision.value_or(0)!=*expected) {
            return {Status::invalid_state(),{{"reason","SETTINGS_STORE_CHANGED"}}};
        }
        if(controlPreference) {
            result.body["settings"]=ReceiverSettings();
            result.body["applicationStatus"]=result.body.at("settings").at("applied").at(field)==value?"unchanged":"pendingRestart";
            return result;
        }
        airplayPreferences[field]=value;
        std::string application="pendingRestart";
        if(field=="airplayName" && Enabled("airplay") && service && service->running()) {
            const auto name=value==""?automaticAirPlayName:value.get<std::string>();
            if(!service->requestRename(name))application="failed";
            else application=service->discoveryState().publishState=="republishing"?"pending":"applied";
        } else if(field=="airplayRandomPassword" && value==options.airplay.randomPassword) {
            application="unchanged";
        }
        result.body["applicationStatus"]=application;
        result.body["settings"]=ReceiverSettings();
        return result;
    }
    control::ControlPlaneServices Bindings() {
        control::ControlPlaneServices bindings;
        bindings.ownsPinCodeEvents=true;
        const auto unsupported=[](const Json&){return axent::control::ControlResult{Status::not_supported(),Json::object()};};
        bindings.stopSession=[this](const Json& p){return LegacyStop(p);};
        bindings.setAudio=[this](const Json& p){return LegacyAudioWrite(p,false);};
        bindings.setMuted=[this](const Json& p){return LegacyAudioWrite(p,true);};
        bindings.setAirPlayName=[this](const Json& p){
            if(!axent::control::validate_payload("cast.setAirPlayName",axent::control::PayloadRole::Request,p)||!p.contains("displayName")||!p["displayName"].is_string())return axent::control::ControlResult{Status::invalid_argument(),Json::object()};
            const auto name=p.at("displayName").get<std::string>();
            if(name.empty()||name.size()>63||std::any_of(name.begin(),name.end(),[](unsigned char c){return c<32;}))return axent::control::ControlResult{Status::invalid_argument(),Json::object()};
            if(p.value("apply",std::string("immediate"))!="immediate")return axent::control::ControlResult{Status::not_supported(),{{"reason","RENAME_REQUIRES_IMMEDIATE"}}};
            return OnOwner([this,name]{
                if(!Enabled("airplay")||!service||!service->running())return axent::control::ControlResult{Status::unavailable(),Json::object()};
                if(!service->requestRename(name))return axent::control::ControlResult{Status::busy(),Json::object()};
                airplayPreferences["airplayName"]=name;
                const auto state=service->discoveryState();return axent::control::ControlResult{Status::success(),{{"displayName",state.name},{"apply","immediate"},{"publishState",state.publishState}}};
            });
        };
        bindings.setPinCodeConfig=[](const Json&){return axent::control::ControlResult{Status::not_supported(),{{"reason","STARTUP_CONFIGURATION_REQUIRED"}}};};
        bindings.setPinCode=[](const Json&){return axent::control::ControlResult{Status::not_supported(),{{"reason","FIXED_PIN_UNSUPPORTED"}}};};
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
        bindings.getBackendStatus=[this](const Json&){auto p=Snapshot();return p.status.ok()?axent::control::ControlResult{Status::success(),control::LegacyUnifiedStatus(p.body).at("backend")}:p;};
        bindings.getFlowControlState=unsupported;bindings.getDevices=unsupported;bindings.selectDevice=unsupported;
        bindings.installationSourceEndpoint=[this]{return options.installationEndpoint;};
        bindings.unifiedControl=[this](const std::string& method,const Json& params){
            if(method=="cast.getReceiverSettings" || method=="cast.setReceiverSettings" || method=="cast.restoreReceiverSettings")
                return OnOwner([this,method,params]{return ReceiverSettingsCall(method,params);});
            if(method=="cast.setPresentationSettings" && params.contains("persist") && params.at("persist")==true &&
               !AllowsWsPreferenceWrites())
                return axent::control::ControlResult{Status::invalid_state(),{{"reason","SETTINGS_REQUIRE_LOCAL_CONTROL"}}};
            auto result=control->Call(method,params);
            if(method=="cast.getControlCapabilities" && result.status.ok() && !AllowsWsPreferenceWrites())
                result.body["presentationSettings"]["supportsPersistence"]=false;
            return result;
        };
        bindings.getStatus=[this](const Json& params){
            if(params.contains("controlVersion"))return control->Call("cast.getStatus",params);
            if(params.contains("include"))for(const auto& section:params["include"])if(section=="unifiedControl"||section=="presentationSettings"||section=="webcastBackend"||section=="airplay")return control->Call("cast.getStatus",params);
            if(!axent::control::validate_payload("cast.getStatus",axent::control::PayloadRole::Request,params))return axent::control::ControlResult{Status::invalid_argument(),Json::object()};
            return OnOwner([this,params]{auto p=Snapshot();if(p.status.ok()){
                p.body=control::LegacyUnifiedStatus(p.body);p.body["pinCode"]=CodeState("airplay",params.value("includeSensitive",false));
                p.body["redacted"]=p.body["pinCode"].at("redacted");}return p;});
        };
        bindings.getSession=[this](const Json& params){
            if(!axent::control::validate_payload("cast.getSession",axent::control::PayloadRole::Request,params))return axent::control::ControlResult{Status::invalid_argument(),Json::object()};
            const auto r=Snapshot();
            if(!r.status.ok())return r;
            const auto id=params.value("sessionId",std::string{});
            if(!id.empty()&&std::none_of(r.body.at("sessions").begin(),r.body.at("sessions").end(),[&](const auto& s){return s.at("session").at("id")==id;}))return axent::control::ControlResult{Status::not_found(),Json::object()};
            return axent::control::ControlResult{Status::success(),control::LegacyUnifiedSession(r.body,id)};
        };
        bindings.getAudio=[this](const Json& params){
            if(!axent::control::validate_payload("cast.getAudio",axent::control::PayloadRole::Request,params))return axent::control::ControlResult{Status::invalid_argument(),Json::object()};
            const auto r=Snapshot();
            if(!r.status.ok())return r;
            const auto id=params.value("sessionId",std::string{});
            if(!id.empty()&&std::none_of(r.body.at("sessions").begin(),r.body.at("sessions").end(),[&](const auto& s){return s.at("session").at("id")==id;}))return axent::control::ControlResult{Status::not_found(),Json::object()};
            return axent::control::ControlResult{Status::success(),control::LegacyUnifiedAudio(r.body,id)};
        };
        bindings.getAirPlayName=[this](const Json&){auto r=Snapshot();if(!r.status.ok())return r;const auto& a=r.body.at("airplay");return axent::control::ControlResult{Status::success(),{{"displayName",a.at("displayName")},{"publishState",a.at("publishState")}}};};
        bindings.getPinCodeConfig=[this](const Json& p){
            if(!axent::control::validate_payload("cast.getPinCodeConfig",axent::control::PayloadRole::Request,p))return axent::control::ControlResult{Status::invalid_argument(),Json::object()};
            const auto protocol=p.value("protocol",std::string("airplay"));
            if(protocol=="webcast"&&p.contains("attemptId"))return axent::control::ControlResult{Status::invalid_argument(),Json::object()};
            return OnOwner([this,p,protocol]{return axent::control::ControlResult{Status::success(),CodeState(protocol,
                p.value("includeSecret",false)||p.value("includeSensitive",false),p.value("attemptId",std::string{}))};});
        };
        bindings.getLocalDeviceInfo=[this](const Json& params){
            if(!axent::control::validate_payload("device.getInfo",axent::control::PayloadRole::Request,params))return axent::control::ControlResult{Status::invalid_argument(),Json::object()};
            if(options.installationEndpoint.empty())return axent::control::ControlResult{Status::unavailable(),Json::object()};
            return axent::control::ControlResult{Status::success(),
            {{"identity",{{"deviceId",options.installationEndpoint}}},
             {"product",{{"productType","windowsDevice"},{"model","NearHub Cast"}}},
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
        const auto language = ui->Language();
        ReleasePreviewTouchback();
        if(openingAutoTouchback){
            const auto route=ParseTouchTarget(Json::parse(*openingAutoTouchback));
            // HID opens synchronously. Only WebCast may still be awaiting
            // consent or an open response on the original input channel.
            const auto binding=route&&web?web->TouchbackBindingFor(*route):std::nullopt;
            if(!route||!touchbackRequests[*openingAutoTouchback]){
                touchbackOptIn[*openingAutoTouchback]=false;
                openingAutoTouchback.reset();
            }else if(!binding||!binding->transportReady||!binding->desktopSource||!AutoTouchbackCurrent(*route)){
                CancelOpeningAutoTouchback();
            }
        }
        for(const auto& request:ui->TakeTouchbackRequests()){
            if(request.master){ui->Acknowledge(request.requestId,SetMaster(request.enabled,true).status.ok());continue;}
            const auto target=NativeTouchTarget(request.target);const auto key=target.dump();
            const bool current=ObserveTouchback(target).has_value();
            bool accepted=false;
            if(current&&(request.inputMode||request.gestureSettings)){accepted=SetInputMode(target,ui::TouchbackInputModeName(request.inputMode.value_or(InputMode(key))),request.gestureSettings,request.inputMode.has_value());}
            else if(current){const bool previous=touchbackOptIn[key];touchbackOptIn[key]=request.enabled;accepted=ExplicitTouchback(target,request.enabled);if(!accepted)touchbackOptIn[key]=previous;}
            const auto failure = touchbackFailures.find(key);
            std::string noticeText;
            if (current && request.enabled && !accepted && hid && failure != touchbackFailures.end() &&
                (failure->second == kTouchbackPlatformUnknown || failure->second == kTouchbackPlatformUnsupported)) {
                const auto firmware = HidTouchbackFirmware(hid->Na20SourceFor(request.target.session));
                noticeText = ui::TouchbackUnavailableText(language, HidTouchbackFirmwareNotice(firmware, language),
                    failure->second == kTouchbackPlatformUnknown && !firmware.versionKnown);
            }
            ui->Acknowledge(request.requestId, accepted, std::move(noticeText));
        }
        for(auto it=consentRequests.begin();it!=consentRequests.end();){
            if(std::chrono::steady_clock::now()-it->second.started<std::chrono::seconds(9)){++it;continue;}
            const auto key=it->first;it=consentRequests.erase(it);touchbackRequests[key]=false;touchbackOptIn[key]=false;touchbackFailures[key]="INPUT_PERMISSION_TIMEOUT";
        }
        for(auto& requested:touchbackRequests){
            const auto target=Json::parse(requested.first);const auto parsed=ParseTouchTarget(target);if(!parsed)continue;
            if(inputModeFailed.count(requested.first))continue;
            if(inputModeSwitching.count(requested.first)){
                const auto b=web?web->TouchbackBindingFor(*parsed):std::nullopt;
                if(!b||!b->transportReady||b->state==webcast::TouchbackStreamState::CleanupBlocked){
                    inputModeSwitching.erase(requested.first);inputModeFailed.insert(requested.first);
                    touchbackFailures[requested.first]=b&&b->state==webcast::TouchbackStreamState::CleanupBlocked?"INPUT_CLEANUP_PENDING":"INPUT_CONNECTION_LOST";
                    continue;
                }
                if(b->state==webcast::TouchbackStreamState::Closing||b->state==webcast::TouchbackStreamState::Opening)continue;
                if(!requested.second){inputModeSwitching.erase(requested.first);continue;}
                TryOpenTouchback(target);continue;
            }
            if(hid&&ObserveHidTouchback(target)){
                const auto input=hid->InputSnapshot(*parsed);
                if(requested.second&&(!input||input->state!=sources::UnifiedInputState::Active||!ui->TouchbackArmed(*parsed))){
                    touchbackFailures[requested.first]=input&&!input->diagnosticReason.empty()?input->diagnosticReason:"INPUT_CONTEXT_CHANGED";
                    requested.second=false;ui->SetTouchbackEnabled(*parsed,false);
                    hid->SetTouchbackEnabled(*parsed,false);
                }
                continue;
            }
            if(!web)continue;
            const auto b=web->TouchbackBindingFor(*parsed);
            if((!b||!b->transportReady)&&touchbackRebinding.count(requested.first)){
                requested.second=false;touchbackRebinding.erase(requested.first);ui->SetTouchbackEnabled(*parsed,false);
            }
            if(!consentRequests.count(requested.first)&&b&&(b->sourceChanged||touchbackRebinding.count(requested.first))&&!b->sourceUnavailableReason.empty()&&!SourceMayResume(*b)){
                requested.second=false;touchbackRebinding.erase(requested.first);ui->SetTouchbackEnabled(*parsed,false);
            }
            if(b&&b->sourceChanged){
                if(requested.second&&touchbackOptIn[requested.first]&&SourceMayResume(*b))touchbackRebinding[requested.first]=true;
                else touchbackRebinding.erase(requested.first);
            }
            if(b&&b->state==webcast::TouchbackStreamState::Active&&!ui->TouchbackArmed(*parsed)){
                requested.second=false;touchbackOptIn[requested.first]=false;CloseTouchback(target);
            }else if(b&&b->state==webcast::TouchbackStreamState::CleanupBlocked){
                if(!touchbackRebinding.count(requested.first))requested.second=false;
                ui->SetTouchbackEnabled(*parsed,false);CloseTouchback(target);
            }else if(!b||!b->transportReady){
                if(touchbackAttempted[requested.first]&&requested.second){touchbackFailures[requested.first]="INPUT_CONNECTION_LOST";requested.second=false;ui->SetTouchbackEnabled(*parsed,false);}
            }
            TryOpenTouchback(target);
        }
        for(const auto& sample:ui->TakeTouchSamples())SendTouch(sample);
        // Retire rejected, disconnected or locally disarmed routes. Pending
        // consent and geometry rebinds keep their protection while wanted.
        SyncTouchbackLayoutProtection();
        if(std::chrono::steady_clock::now()>=nextScrollDiagnostic){
            nextScrollDiagnostic=std::chrono::steady_clock::now()+std::chrono::seconds(1);
            auto scroll=Json::parse(ui->ScrollDiagnosticsJson());
            scroll["sentDetent120"]={{"samples",wheelSentSamples},{"positiveX",wheelSentPositiveX},{"negativeX",wheelSentNegativeX},{"positiveY",wheelSentPositiveY},{"negativeY",wheelSentNegativeY},{"failed",wheelSendFailed}};
            const auto diagnostic=scroll.dump();
            if(diagnostic!=lastScrollDiagnostic){lastScrollDiagnostic=diagnostic;Log::Write(Log::LogLevel::Info,Log::LogCategory::General,L"Scroll diagnostics: %hs",diagnostic.c_str());}
        }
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
                params["patch"]={{command.settingField,Json::parse(command.settingValue)}};
                params["persist"]=options.initialSettings.has_value() || static_cast<bool>(store);
            }else if(command.action==presentation::PresentationControlAction::SetPrimary||command.action==presentation::PresentationControlAction::EndPrimary||command.action==presentation::PresentationControlAction::SetFocusView){
                method="cast.setPresentationFocus";params["expectedMeetingRevision"]=std::to_string(command.expectedMeetingRevision.value_or(0));
                params["display"]=command.action==presentation::PresentationControlAction::SetPrimary?"sidebar":command.action==presentation::PresentationControlAction::SetFocusView?"focus":"grid";
                if(command.sidebarPage)params["sidebarPage"]=*command.sidebarPage;
            }else if(!stop)params["enabled"]=command.enabled;
            const auto accepted=control->Call(method,params);
            if(!accepted.status.ok())ui->Acknowledge(command.requestId,false);
            else uiOperations[command.requestId]={std::move(params),command.sidebarDoubleClickMasterRevision};
        }
        for(auto i=uiOperations.begin();i!=uiOperations.end();) {
            const auto& p=i->second.params;
            const auto result=control->Call("cast.getControlOperation",{{"controlVersion",1},{"runtimeInstanceId",p.at("runtimeInstanceId")},
                {"clientInstanceId",p.at("clientInstanceId")},{"commandId",p.at("commandId")}});
            if(!result.status.ok() || result.body.at("state")!="queued") {
                ui->Acknowledge(i->first,result.status.ok() && result.body.at("state")=="applied");i=uiOperations.erase(i);
            } else ++i;
        }
        const auto snapshot=runtime->CaptureControlSnapshot();const auto& state=snapshot.presentation;
        ui::ControlsFrame frame;
        frame.canvasWidth=state.presentationSurfaceWidth;
        frame.canvasHeight=state.presentationSurfaceHeight;
        frame.presentationCapacity=state.presentationCapacity;
        frame.supportsMeeting=true;frame.presentationSelected=state.presentationSelected;frame.meeting=state.meeting;frame.meetingView=state.meetingView;frame.primary=state.primarySession;frame.meetingRevision=state.meetingRevision;
        frame.preferredPrimary=state.preferredPrimarySession;frame.contentAdaptation=state.layoutMode;
        frame.sidebarPage=state.sidebarPage;frame.sidebarPageCount=state.sidebarPageCount;frame.canPersist=static_cast<bool>(store);frame.touchbackMasterEnabled=touchbackMasterEnabled;
        frame.touchbackMasterRevision=touchbackMasterRevision;
        const auto settings=control->Call("cast.getStatus",{{"controlVersion",1},{"include",Json::array({"presentationSettings"})}});
        if(settings.status.ok())frame.settingsRevision=settings.body.at("presentationSettings").at("settingsRevision").get<std::string>();
        for(const auto& slot:state.slots)if(slot.occupant) {
            const auto geometry=std::find_if(state.slotGeometry.begin(),state.slotGeometry.end(),[&](const auto& g){return g.slotId==slot.slotId;});
            if(geometry==state.slotGeometry.end())continue;
            const auto session=std::find_if(snapshot.sessions.begin(),snapshot.sessions.end(),[&](const auto& s){return s.session==*slot.occupant;});
            const auto sourceAspectRatio=session!=snapshot.sessions.end()&&(session->semantic.binding.protocol=="webcast"||session->semantic.binding.protocol=="hid")&&session->videoBranch&&
                session->videoBranch->decodedVideoDisplayAspectRatio>0.0
                ?session->videoBranch->decodedVideoDisplayAspectRatio:0.0;
            frame.regions.push_back({{*slot.occupant,slot.slotId,slot.bindingGeneration,state.lifecycleGeneration},*geometry,
                std::find(state.enabledAudioSessions.begin(),state.enabledAudioSessions.end(),*slot.occupant)!=state.enabledAudioSessions.end(),
                std::find(state.audibleSessions.begin(),state.audibleSessions.end(),*slot.occupant)!=state.audibleSessions.end(),
                state.meeting.enabled&&state.meeting.audioFollow&&state.primarySession&&state.audioMixMode==presentation::AudioMixMode::Exclusive&&state.primarySession!=slot.occupant});
            if(session!=snapshot.sessions.end())frame.regions.back().protocol=session->semantic.binding.protocol;
            frame.regions.back().sourceAspectRatio=sourceAspectRatio;
            frame.regions.back().admissionSequence=slot.admissionSequence;
            if(frame.regions.back().protocol=="hid"){
                auto& region=frame.regions.back();
                region.gestureControlSupported=hid&&hid->SupportsInputMode(region.target,ui::TouchbackInputMode::TouchToMouse);
                if(hid&&hid->SupportsDesktopTouchback(region.target)){
                    const auto info = hid->Na20SourceFor(region.target.session);
                    const auto source = HidSourceInfo(info);
                    region.sourceInfoJson=source.dump();
                    const bool platformUnknown = HidTouchbackPlatformUnknown(info, source);
                    region.touchbackSourceSupported = source.at("platform") != "ios" && !platformUnknown;
                    region.touchbackSupported = region.touchbackSourceSupported && hid->InputSnapshot(region.target).has_value();
                    if(info && info->nt10 && !info->nt10->usbHostOs.empty())
                        region.touchbackSourcePlatform=source.at("platform").get<std::string>();
                    const auto firmware = HidTouchbackFirmware(info);
                    region.touchbackFirmwareNotice = HidTouchbackFirmwareNotice(firmware, language);
                    region.touchbackFirmwareUnknown = platformUnknown && !firmware.versionKnown;
                }
            }
            if(frame.regions.back().protocol=="webcast"&&web){
                auto& region=frame.regions.back();const auto source=web->SourceInfoFor(region.target);
                region.sourceInfoJson=source.dump();region.desktopSource=webcast::FullScreenWebCastInputSource(source);
                region.nativeWebCastApp=webcast::NativeWebCastClient(source);
                region.touchbackSourcePlatform=source.value("platform",std::string{});
                if(const auto binding=web->TouchbackBindingFor(region.target))
                    region.touchbackSupported=binding->desktopSource&&binding->sourceReady&&binding->transportReady;
            }
            if(frame.regions.back().protocol=="webcast"||frame.regions.back().protocol=="hid"){
                const auto target=NativeTouchTarget(frame.regions.back().target);const auto key=target.dump();
                frame.regions.back().inputMode=InputMode(key);touchback.Refresh(target);
                const auto states=touchback.Snapshot(Json::array({target}));
                if(!states.empty()){
                    const auto& input=states.front();auto& region=frame.regions.back();region.touchbackOptIn=input.value("receiverOptIn",false);
                    region.touchbackRequested=input.value("controllerRequested",false);region.touchbackEffective=input.value("effectiveEnabled",false);
                    region.touchbackState=input.value("lifecycleState",std::string("inactive"));region.touchbackReason=input.value("diagnosticReason",std::string{});
                    if(input.contains("streamId"))region.touchbackStreamId=input.at("streamId").get<std::uint32_t>();
                    region.touchbackFormat=input.value("format",std::string{});region.touchbackRevision=input.value("revision",std::string("0"));
                    region.touchbackInputTypes=input.at("acceptedInputTypes").get<std::vector<std::string>>();region.gestureSettings=GestureSettings(key);
                    if (const auto activation=touchbackActivations.find(key);activation!=touchbackActivations.end())
                        region.touchbackActivation=activation->second;
                }
            }
        }
        // Retired presentation generations cannot retain consent or pending
        // commands. Protocol/native cleanup remains owned by each peer session.
        Json currentInputTargets=Json::array();std::set<std::string> currentInputKeys;
        for(const auto& region:frame.regions)if(region.protocol=="webcast"||region.protocol=="hid"){
            auto target=NativeTouchTarget(region.target);currentInputKeys.insert(target.dump());currentInputTargets.push_back(std::move(target));
        }
        const auto prune=[&](auto& entries){for(auto it=entries.begin();it!=entries.end();)if(!currentInputKeys.count(it->first))it=entries.erase(it);else ++it;};
        prune(touchbackRequests);prune(touchbackActivations);prune(touchbackOptIn);prune(touchbackAttempted);prune(touchbackCleanupAttempted);prune(touchbackFailures);prune(touchbackRebinding);prune(inputModes);prune(gestureSettings);
        prune(consentRequests);
        for(auto* entries:{&inputModeSwitching,&inputModeFailed})for(auto it=entries->begin();it!=entries->end();)if(!currentInputKeys.count(*it))it=entries->erase(it);else ++it;
        touchback.RetainTargets(currentInputTargets);
        for(auto it=pendingTouchbackStreams.begin();it!=pendingTouchbackStreams.end();){
            const auto target=ParseTouchTarget(it->second.target);const auto binding=target&&web?web->TouchbackBindingFor(*target):std::nullopt;
            if(!currentInputKeys.count(it->second.target.dump())||!binding||!binding->transportReady||binding->pendingCommandId!=it->first)it=pendingTouchbackStreams.erase(it);else ++it;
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
            frame.localWebCastCode=web->PrivateLocalPairCode();frame.cloudWebCastCode=web->PrivateCloudPairCode();
            for(const auto& peer:web->WaitingForSharePeers())
                frame.waitingShares.push_back(Json::array({peer.id,std::to_string(peer.generation)}).dump());
        }
        const bool touchbackActive = frame.touchbackMasterEnabled &&
            std::any_of(frame.regions.begin(), frame.regions.end(), [](const auto& region) {
                return region.geometry.visible && region.touchbackEffective;
            });
        const auto maxFps = touchbackActive && ui->WindowState().fullscreen
            ? kFullscreenTouchbackMaxFps : 0;
        if (state.videoPipeline.videoFrameRateLimit != maxFps) {
            runtime->SetVideoFrameRateLimit(maxFps);
        }
        const auto autoTarget=AutoTouchbackTarget(frame,snapshot);
        ui->Update(std::move(frame));
        if(autoTarget)StartAutoTouchback(*autoTarget,state.autoTouchbackRevision);
    }
};

UnifiedCastHost::UnifiedCastHost():impl_(std::make_unique<Impl>()){}
UnifiedCastHost::~UnifiedCastHost(){Stop();}
bool UnifiedCastHost::Start(UnifiedCastHostOptions options,std::string& error) {
    auto& s=*impl_;if(!s.stopped){error="host already started";return false;}
    s.options=std::move(options);s.stopped=false;s.receiverObservations.clear();s.uiOperations.clear();s.failedProviders.clear();error.clear();
    s.consumedAutoTouchback=0;s.openingAutoTouchback.reset();
    s.authentication.clear();s.legacySignature.clear();s.previousWebCode=nullptr;s.previousAccessCode=nullptr;s.touchbackRequests.clear();s.touchbackActivations.clear();s.nextTouchbackActivation=0;s.touchbackOptIn.clear();s.touchbackAttempted.clear();s.touchbackCleanupAttempted.clear();s.touchbackRebinding.clear();s.touchbackFailures.clear();s.inputModes.clear();s.gestureSettings.clear();s.inputModeSwitching.clear();s.inputModeFailed.clear();s.pendingTouchbackStreams.clear();s.consentRequests.clear();s.touchbackMasterEnabled=false;s.touchbackMasterRevision=0;s.touchback=control::TouchbackControl{};
    {std::lock_guard<std::mutex> lock(s.requestsMutex);s.requests.clear();s.requestsClosed=false;}
    try {
        auto config=control::DefaultUnifiedControlOptions();
        config.runtimeInstanceId = control::NewControlUuid();
        s.options.webcast.runtimeInstanceId = config.runtimeInstanceId;
        s.store=std::move(s.options.settingsStore);
        auto observed=s.options.initialSettings?*s.options.initialSettings:
            s.store?s.store->Read():control::SettingsStoreObservation{};
        const auto savedMaster=observed.overrides.find(control::kTouchbackMasterPreference);
        s.touchbackMasterEnabled=savedMaster!=observed.overrides.end() && *savedMaster==true;
        s.activeControlEndpoint=control::ResolveReceiverControlEndpoint(observed,s.options.controlPort,s.options.controlBindAddress);
        if(!s.store)observed.state="unavailable";
        if(s.options.initialSettings) {
            config.lockedFields.push_back("profileHint");
            observed.overrides.erase("profileHint");
        }
        s.startup=control::ResolvePresentationSettings(config.defaults,observed,s.options.startupOverrides,s.options.internalDebug);
        s.startup["profileHint"]="unified";
        s.automaticAirPlayName=s.options.airplay.name;
        s.airplayPreferences=control::ResolveAirPlayPreferences(observed,s.options.startupPreferences,s.options.airplay.randomPassword);
        if(s.airplayPreferences.at("airplayName")!="")
            s.options.airplay.name=s.airplayPreferences.at("airplayName").get<std::string>();
        s.options.airplay.randomPassword=s.airplayPreferences.at("airplayRandomPassword").get<bool>();
        if(s.options.initialSettings)s.options.webcast.name=s.options.airplay.name;
        media::gstreamer::RuntimeConfig bootstrap;
        const std::filesystem::path root=s.options.gstreamerRoot.empty()?std::filesystem::path(NEARCAST_UNIFIED_GST_ROOT):std::filesystem::path(s.options.gstreamerRoot);
        bootstrap.runtimeBinDirectory=(root/"bin").u8string();bootstrap.pluginPath=(root/"lib/gstreamer-1.0").u8string();
        bootstrap.pluginSystemPath=bootstrap.pluginPath;bootstrap.pluginScanner=(root/"libexec/gstreamer-1.0/gst-plugin-scanner.exe").u8string();
        if(!media::gstreamer::ConfigureGStreamerRuntime(bootstrap))throw std::runtime_error("GStreamer bootstrap failed");
        s.appliedWindowPreferences=Json::object();
        if(s.options.controls){
            s.ui=std::make_unique<ui::PresentationControlsHost>();
            s.ui->SetTouchbackMasterEnabled(s.touchbackMasterEnabled);
            if(!s.ui->Start(s.options.visible,TopBarOptions(s.startup),s.startup.at("startupWindowMode")=="fullscreen"))
                throw std::runtime_error(s.ui->Error());
            for(const auto* field:control::kTopBarVisibilityFields)
                s.appliedWindowPreferences[field]=s.startup.at(field);
            s.appliedWindowPreferences["topBarTrigger"]=s.startup.at("topBarTrigger");
            s.appliedWindowPreferences["startupWindowMode"]=s.ui->WindowState().fullscreen?"fullscreen":"windowed";
        }
        s.runtime=std::make_shared<gst::HidConcurrentPresentationRuntime>();gst::HidUnifiedPresentationOptions output;
        output.outputMode=s.options.syntheticOutput?gst::PresentationOutputMode::SyntheticTest:gst::PresentationOutputMode::Product;
        output.mediaDiagnostics=s.options.mediaDiagnostics;
        output.presentationCapacity=s.startup.at("capacity").get<unsigned>();
        output.layoutMode=s.startup.at("contentAdaptation")=="fixed"?presentation::LayoutMode::FixedRatio:presentation::LayoutMode::AutoFitContent;
        output.audioControlMode=s.startup.at("audioControlMode")=="automatic"?presentation::AudioControlMode::Automatic:presentation::AudioControlMode::Manual;
        output.audioMixMode=s.startup.at("audioMixMode")=="exclusive"?presentation::AudioMixMode::Exclusive:presentation::AudioMixMode::Mix;
        output.canvasMode=s.startup.at("canvasMode")=="fixed"?gst::PresentationCanvasMode::Fixed:gst::PresentationCanvasMode::Adaptive;
        output.canvasBaseWidth=s.startup.at("baseWidth").get<std::uint32_t>();output.canvasBaseHeight=s.startup.at("baseHeight").get<std::uint32_t>();
        output.canvasMaxWidth=s.startup.at("maxWidth").get<std::uint32_t>();output.canvasMaxHeight=s.startup.at("maxHeight").get<std::uint32_t>();
        output.presentationSurfaceWidth=output.canvasBaseWidth;output.presentationSurfaceHeight=output.canvasBaseHeight;
        output.startInPresentation=s.startup.at("layoutMode")=="presentation";
        output.meeting.enabled=true;
        output.meeting.touchbackMasterEnabled=s.touchbackMasterEnabled;
        output.meeting.autoEnter=s.startup.at("presentationAutoEnter").get<bool>();
        output.meeting.autoTouchback=s.startup.at("presentationAutoTouchback").get<bool>();
        output.meeting.mode=s.startup.at("presentationMode")=="automatic"?presentation::MeetingMode::Automatic:presentation::MeetingMode::Manual;
        output.meeting.sidebar=s.startup.at("presentationSidebar")=="left"?presentation::MeetingSidebar::Left:presentation::MeetingSidebar::Right;
        output.meeting.audioFollow=s.startup.at("presentationAudioFollow").get<bool>();
        output.meeting.focusOnDoubleClick=s.startup.at("presentationFocusOnDoubleClick").get<bool>();
        output.meeting.gridOnDoubleClick=s.startup.at("presentationGridOnDoubleClick").get<bool>();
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
            auto hidOptions=s.options.hid.value_or(sources::DefaultUnifiedHidReceiverOptions(s.options.syntheticOutput));
            hidOptions.runtimeInstanceId=config.runtimeInstanceId;
            s.hid=std::make_unique<sources::UnifiedHidReceiverHost>(s.runtime,std::move(hidOptions));
            if(!s.hid->Start()){s.failedProviders.insert("hid");s.hid->Stop();s.hid.reset();}
        }
        if(s.Enabled("webcast")) {
            s.web=std::make_unique<webcast::WebCastUnifiedHost>(s.runtime,s.options.webcastTransport);
            s.options.webcast.runtimeInstanceId=config.runtimeInstanceId;
            s.options.webcast.capacity=output.presentationCapacity;
            s.options.webcast.local.deviceId=s.options.installationEndpoint.empty()?config.runtimeInstanceId:s.options.installationEndpoint;
            s.options.webcast.local.displayName=s.options.webcast.name;
            s.options.webcast.local.advertiseCodeDisplay=static_cast<bool>(s.ui);
            s.options.webcast.local.showCode=[&s]{
                // The HTTPS worker cannot read the WebCast/UI owners directly.
                // Shutdown seals this queue before joining the listener.
                return s.OnOwner([&s]{return s.ShowWebCastCode();}).status.ok();
            };
            s.options.webcast.local.showBackendCode=[&s](const webcast::CodeDisplayRequest& request){
                const auto backend=request.backend,instance=request.runtimeInstanceId,requestId=request.requestId;
                return s.OnOwner([&s,backend,instance,requestId]{
                    if(instance!=s.control->RuntimeInstanceId())return axent::control::ControlResult{Status::unavailable(),Json::object()};
                    return s.ShowWebCastCode(backend,requestId);
                }).status.ok();
            };
            if(s.ui)s.options.webcast.local.showTrust=[&s](const std::string& fingerprint){
                const auto result=s.OnOwner([&s,fingerprint]{
                    const bool shown=s.ui&&s.ui->ShowWebCastTrustFingerprint(fingerprint);
                    return axent::control::ControlResult{shown?Status::success():Status::unavailable(),Json::object()};
                });return result.status.ok();
            };
            s.options.webcast.controlMessage=[&s](const webcast::PeerKey& peer,const webcast::Json& message){s.HandleWebCastControl(peer,message);};
            s.options.webcast.diagnostic=[](const std::string& reason){Log::Write(Log::LogLevel::Info,Log::LogCategory::Network,L"WebCast lifecycle: %hs",reason.c_str());};
            if(!s.web->Start(s.options.webcast)){s.failedProviders.insert("webcast");s.web->Stop();s.web.reset();}
        }
        s.adapter=std::make_unique<control::UnifiedRuntimeControl>(s.runtime);
        s.adapter->receiverFacts=[&s]{return s.Receivers();};s.adapter->windowFacts=[&s]{return s.Window();};
        s.adapter->canRetire=[&s](const auto& key){return s.CanRetire(key);};
        s.adapter->cleanupCommitted=[&s](const auto& key){return s.Drain(key);};
        control::UnifiedControlOwner callbacks;
        callbacks.capture=[&s]{
            auto projection=s.adapter->Capture();
            projection["windowPreferences"]=s.appliedWindowPreferences;
            projection["windowPreferences"]["autoTouchbackLocked"]=s.touchbackMasterEnabled&&
                projection.at("presentation").at("meeting").value("autoTouchback",false);
            webcast::WebCastBackendObservation backend;
            if(s.web)backend=s.web->BackendObservation();
            else if(s.Enabled("webcast")) {
                backend.enabled=true;backend.cloud.state=webcast::SignalingState::Failed;
                backend.fallbackEnabled=s.options.webcast.localFallback;
                backend.localService=backend.fallbackEnabled?webcast::LocalWebCastServiceState::Dormant:webcast::LocalWebCastServiceState::Disabled;
            }
            projection["webcastBackend"]=control::ProjectWebCastBackend(backend);projection["airplay"]=s.AirPlayState();
            if(s.Enabled("webcast")||s.Enabled("hid")){
                Json targets=Json::array();for(const auto& slot:projection.at("presentation").at("slots"))if(slot.value("occupied",false)){
                    const auto& t=slot.at("target");
                    const auto source=std::find_if(projection.at("sessions").begin(),projection.at("sessions").end(),[&](const auto& session){return session.at("session")==t.at("session")&&(session.at("protocol")=="webcast"||session.at("protocol")=="hid");});
                    if(source!=projection.at("sessions").end())targets.push_back(TouchTarget(t));
                }
                projection["touchback"]=s.touchback.Snapshot(targets);
            }
            return projection;
        };
        callbacks.mutatePresentation=[&s](const auto& target,bool stop,bool enabled){return s.adapter->Mutate(target,stop,enabled);};
        callbacks.mutateFocus=[&s](const auto& command){
            // Only native gestures have this provenance. A WS focus command,
            // a toolbar expand or a page change may carry the same display.
            const bool sidebarDoubleClick=s.touchbackMasterEnabled&&command.at("clientInstanceId")==s.uiClient&&
                std::any_of(s.uiOperations.begin(),s.uiOperations.end(),[&](const auto& op){
                    return op.second.sidebarDoubleClickMasterRevision==s.touchbackMasterRevision&&
                        op.second.params.at("commandId")==command.at("commandId");
                });
            return s.adapter->MutateFocus(command,sidebarDoubleClick);
        };
        callbacks.applySetting=[&s](const auto& field,const auto& value){
            if(field.rfind("topBar",0)!=0)return s.adapter->ApplySetting(field,value);
            auto next=s.appliedWindowPreferences;
            next[field]=value;
            if(!s.ui||!s.ui->SetTopBarOptions(TopBarOptions(next)))return control::UnifiedOwnerResult{};
            s.appliedWindowPreferences=std::move(next);
            return control::UnifiedOwnerResult{true,false,Status::success(),"WINDOW_POLICY_APPLIED","notApplicable"};
        };
        callbacks.publish=[&s](auto events){return s.endpoint.PublishUnifiedEvents(std::move(events));};
        s.touchback.observe=[&s](const Json& target){return s.ObserveTouchback(target);};
        s.touchback.observeMaster=[&s]{return s.MasterState();};
        s.touchback.setMasterEnabled=[&s](bool enabled){return s.SetMaster(enabled,s.AllowsWsPreferenceWrites());};
        s.touchback.setEnabled=[&s](const Json& target,bool enabled){return s.ExplicitTouchback(target,enabled);};
        s.touchback.observeMode=[&s](const Json& target){return s.ObserveInputMode(target);};
        s.touchback.setInputOptions=[&s](const Json& target,const Json& params){
            const auto settings=params.contains("gestureSettings")?ui::ParseTouchMouseSettings(params.at("gestureSettings").dump()):std::nullopt;
            return s.SetInputMode(target,params.value("inputMode",std::string(ui::TouchbackInputModeName(s.InputMode(target.dump())))),settings,params.contains("inputMode"));
        };
        s.touchback.runtimeInstanceId=config.runtimeInstanceId;
        s.touchback.typedInputReady=true;
        s.touchback.changed=[&s](const Json& event){s.endpoint.PublishUnifiedEvents({{"cast.touchbackChanged",event}});};
        callbacks.touchback=[&s](const std::string& method,const Json& params){return s.OnOwner([&s,method,params]{return method=="cast.getTouchbackMaster"||method=="cast.setTouchbackMaster"?s.touchback.MasterCall(method,params):(method=="cast.getInputMode"||method=="cast.setInputMode")?s.touchback.ModeCall(method,params):s.touchback.Call(method,params);});};
        Json inputProtocols=Json::array();if(s.Enabled("webcast"))inputProtocols.push_back("webcast");if(s.Enabled("hid"))inputProtocols.push_back("hid");
        if(!inputProtocols.empty())config.touchbackCapability={{"capability","cast.touchback"},{"protocols",inputProtocols},
            {"inputTypes",Json::array({"touch","mouse"})},{"formats",Json::array({"input-sample-v1"})},
            {"selectionHoldMs",ui::TouchMouseSelectionHoldMs},
            {"supportsPerTarget",true},{"supportsControlPlane",true}};
        config.webcastBackendCapability=control::WebCastBackendCapability();
        config.airplayCapability={{"supportsEvents",true},{"supportsLiveRename",true},{"passwordPolicy","startup-only"}};
        config.legacyMethods=Json::array({"cast.getSession","cast.stopSession","cast.getAudio","cast.setAudio","cast.setMuted",
            "cast.getAirPlayName","cast.setAirPlayName","cast.getPinCodeConfig","cast.getWindowState","cast.setWindowState","cast.getBackendStatus",
            "cast.getReceiverSettings","cast.setReceiverSettings","cast.restoreReceiverSettings"});
        const auto storeRevision=observed.revision.value_or(0);
        config.settingsCapability["supportsPersistence"]=static_cast<bool>(s.store) && observed.writable;
        config.startup=s.startup;config.store=s.store;config.initialStore=std::move(observed);
        s.control=std::make_unique<control::UnifiedControlService>(std::move(config),std::move(callbacks));
        s.uiClient=control::NewControlUuid();s.control->Poll();
        if(FAILED(s.endpoint.Start(s.activeControlEndpoint.port,s.activeControlEndpoint.bindAddress,s.Bindings())))
            throw std::runtime_error("control endpoint startup failed");
        if(!s.options.startupPreferences.empty())
            s.control->WriteReceiverSettings(s.options.startupPreferences,std::nullopt,storeRevision);
        s.started=true;return true;
    } catch(const std::exception& e) {if(error.empty())error=e.what();Stop();return false;}
}
bool UnifiedCastHost::Poll() {
    auto& s=*impl_;if(!s.started || s.stopped)return false;
    if(s.ui && (s.ui->CloseRequested() || !s.ui->Error().empty()))return false;
    if(s.service && s.Enabled("airplay")){
        if(s.service->running()){
            s.service->poll();
            // The AirPlay owner commits the name after republishing succeeds.
            const auto name=s.service->discoveryState().name;
            if(!name.empty()&&name!=s.options.airplay.name){
                s.options.airplay.name=name;
                if(s.web)s.web->SetDisplayName(name);
            }
        }else s.failedProviders.insert("airplay");
    }
    if(s.hid)s.hid->Poll();if(s.web)s.web->Poll();
    if(s.air&&s.service)for(const auto& source:s.air->PresentedSessions())s.service->presentationStarted(source.id,source.generation);
    s.PublishAuthentication();s.PublishCodeChanges();s.DrainOwnerRequests();s.control->Poll();s.Drain();s.UpdateUi();s.PublishLegacyChanges();return true;
}
void UnifiedCastHost::Stop() {
    auto& s=*impl_;if(s.stopped)return;s.stopped=true;s.started=false;
    s.SealOwnerRequests();
    if(s.ui)s.ui->BeginShutdown();if(s.control)s.control->Shutdown();
    s.endpoint.Stop();
    if(s.service)s.service->stop();if(s.web)s.web->Stop();if(s.hid)s.hid->Stop();if(s.air)s.air->Stop();
    if(s.runtime)s.runtime->Stop();if(s.ui)s.ui->Stop();
    s.control.reset();s.adapter.reset();s.web.reset();s.hid.reset();s.service.reset();s.air.reset();s.runtime.reset();s.ui.reset();s.store.reset();s.previousWebCode=nullptr;s.previousAccessCode=nullptr;
    {std::lock_guard<std::mutex> lock(s.observer.mutex);s.observer.challenges={};s.observer.authenticationEvents.clear();s.observer.codeEvents.clear();s.observer.droppedAuthenticationEvents=0;s.observer.diagnostics=nullptr;}
}
std::shared_ptr<control::UnifiedRuntimeControl::Runtime> UnifiedCastHost::Runtime()const{return impl_->runtime;}
control::UnifiedControlService* UnifiedCastHost::Control()const{return impl_->control.get();}
std::uint16_t UnifiedCastHost::ControlPort()const{return impl_->endpoint.LocalPort();}
const std::string& UnifiedCastHost::ControlBindAddress()const{return impl_->activeControlEndpoint.bindAddress;}
sources::UnifiedHidReceiverHost* UnifiedCastHost::Hid()const{return impl_->hid.get();}
airplay::AirPlayReceiverProvider* UnifiedCastHost::AirPlayProvider()const{return impl_->air.get();}
airplay::AirPlayProtocolService* UnifiedCastHost::AirPlayService()const{return impl_->service.get();}
webcast::WebCastUnifiedHost* UnifiedCastHost::WebCast()const{return impl_->web.get();}
ui::PresentationControlsHost* UnifiedCastHost::Controls()const{return impl_->ui.get();}
} // namespace nearcast::casting
