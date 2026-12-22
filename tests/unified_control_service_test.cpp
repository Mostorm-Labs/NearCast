#include "control/UnifiedControlService.h"
#include "control/WebCastBackendState.h"
#include "control/UnifiedControlMirror.h"
#include "control/LegacyUnifiedProjection.h"
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace nearcast::control;
using Json=nlohmann::json;
using Status=axent::control::ControlStatus;
namespace {
void Require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
Json Ref(const char* id){return {{"id",id},{"generation","1"}};}
Json Target(const char* id,unsigned slot){return {{"session",Ref(id)},{"slotId",slot},{"bindingGeneration","1"},{"lifecycleGeneration","1"}};}
Json Projection() {
    Json p={{"receiver",{{"role","receiver"},{"protocols",Json::array({"airplay","webcast"})},{"state","ready"},{"receiverPhase","rendering"}}},
        {"receivers",Json::array()},{"sessions",Json::array()},
        {"presentation",{{"started",true},{"lifecycleGeneration","1"},{"configuredCapacity",2},{"validationAvailable",false},
            {"effectiveCapacity",0},{"appliedCapacity",2},{"layoutMode","grid"},{"contentAdaptation","fixed"},
            {"canvasMode","adaptive"},{"baseWidth",1920},{"baseHeight",1080},{"maxWidth",1920},{"maxHeight",1080},
            {"layoutSettling",false},{"slots",Json::array()}}},
        {"audioPolicy",{{"controlMode","automatic"},{"mixMode","exclusive"},{"masterMuted",false},{"enabledSessions",Json::array({Ref("a")})},{"effectiveAudioSessions",Json::array({Ref("a")})}}},
        {"window",{{"hasWindow",true},{"visible",true},{"mode","normal"},{"fullscreen",false},{"alwaysOnTop",false}}}};
    p["presentation"]["meeting"]={{"enabled",true},{"mode","automatic"},{"sidebar","right"},{"audioFollow",true},{"focusOnDoubleClick",true},{"gridOnDoubleClick",false},
        {"revision","0"},{"suspended",false},{"sidebarPage",0},{"sidebarPageCount",1},{"mainSharePermille",840},{"audioFollowActive",false}};
    for(unsigned i=0;i<2;++i) {
        const auto* id=i==0?"a":"b";const auto* protocol=i==0?"airplay":"webcast";
        p["receivers"].push_back({{"receiverId",protocol},{"protocol",protocol},{"state","ready"},{"observedAt","2026-10-20T00:00:00Z"}});
        p["sessions"].push_back({{"session",Ref(id)},{"receiverId",protocol},{"protocol",protocol},{"receiverState","mediaActive"},
            {"presentationEligibility","presented"},{"videoTrackOpen",true},{"audioTrackOpen",true},{"audioReadiness","ready"}});
        p["presentation"]["slots"].push_back({{"slotId",i},{"bindingGeneration","1"},{"occupied",true},{"target",Target(id,i)}});
    }
    return p;
}
struct MemoryStore:IPresentationSettingsStore {
    std::mutex mutex;std::condition_variable changed;bool block=false,entered=false;
    bool fail=false,external=false;unsigned writes=0;
    SettingsStoreObservation observation;
    MemoryStore(){observation.identity="absent";observation.writable=true;}
    SettingsStoreObservation Read()override{std::lock_guard<std::mutex> lock(mutex);return observation;}
    SettingsSaveResult Save(const std::string& field,const Json& value,const std::string& identity)override {
        std::unique_lock<std::mutex> lock(mutex);entered=true;changed.notify_all();
        changed.wait(lock,[&]{return !block;});
        if(external){observation.identity="external";observation.overrides["capacity"]=4;observation.state="loaded";observation.revision=8;}
        if(observation.identity!=identity)return {SettingsSaveStatus::ExternalChanged,observation};
        if(fail)return {SettingsSaveStatus::Failed,observation};
        if(observation.overrides.contains(field) && observation.overrides[field]==value)return {SettingsSaveStatus::Unchanged,observation};
        observation.overrides[field]=value;observation.revision=observation.revision.value_or(0)+1;
        observation.identity=std::to_string(*observation.revision);observation.state="saved";++writes;
        return {SettingsSaveStatus::Stored,observation};
    }
    void Release(){std::lock_guard<std::mutex> lock(mutex);block=false;changed.notify_all();}
};
struct Fixture {
    Json state=Projection();std::vector<UnifiedControlEvent> events;
    std::shared_ptr<MemoryStore> store=std::make_shared<MemoryStore>();
    std::unique_ptr<UnifiedControlService> service;
    unsigned mutations=0,liveCalls=0;bool liveFail=false;
    std::function<std::optional<UnifiedOwnerResult>(const Json&)> mutationOverride;
    std::mutex liveMutex;std::condition_variable liveChanged;bool blockLive=false,liveEntered=false;
    std::chrono::steady_clock::time_point now=std::chrono::steady_clock::now();
    explicit Fixture(std::function<void(UnifiedControlOptions&)> configure={}) {
        auto options=DefaultUnifiedControlOptions();options.store=store;options.initialStore=store->Read();
        // These race/failure fixtures intentionally model an existing two-slot
        // automatic/fixed installation, independently of fresh defaults.
        options.startup["layoutMode"]="grid";options.defaults["layoutMode"]="grid";
        options.startup["capacity"]=2;options.startup["contentAdaptation"]="fixed";options.startup["audioControlMode"]="automatic";
        options.defaults["capacity"]=2;options.defaults["contentAdaptation"]="fixed";options.defaults["audioControlMode"]="automatic";
        options.monotonicNow=[this]{return now;};if(configure)configure(options);
        for(const auto* field:kTopBarVisibilityFields)
            if(options.startup.contains(field))state["windowPreferences"][field]=options.startup.at(field);
        for(const auto* field:{"topBarTrigger","startupWindowMode"})
            state["windowPreferences"][field]=options.startup.at(field);
        UnifiedControlOwner owner;
        owner.capture=[this]{return state;};
        owner.publish=[this](auto batch){for(auto& event:batch)events.push_back(std::move(event));return true;};
        owner.mutatePresentation=[this](const Json& target,bool stop,bool enabled) {
            ++mutations;
            if(mutationOverride)if(auto result=mutationOverride(target))return *result;
            auto& slots=state["presentation"]["slots"];
            auto slot=std::find_if(slots.begin(),slots.end(),[&](const auto& value){return value.value("target",Json())==target;});
            if(slot==slots.end())return UnifiedOwnerResult{false,false,Status::invalid_state(),"STALE_TARGET","notApplicable"};
            if(stop) {
                const auto ref=target.at("session");
                (*slot)["occupied"]=false;slot->erase("target");
                auto& sessions=state["sessions"];
                sessions.erase(std::remove_if(sessions.begin(),sessions.end(),[&](const auto& s){return s.at("session")==ref;}),sessions.end());
                for(auto* key:{"enabledSessions","effectiveAudioSessions"}) {
                    auto& set=state["audioPolicy"][key];set.erase(std::remove(set.begin(),set.end(),ref),set.end());
                }
            } else {
                state["audioPolicy"]["enabledSessions"]=enabled?Json::array({target.at("session")}):Json::array();
                state["audioPolicy"]["effectiveAudioSessions"]=state["audioPolicy"]["enabledSessions"];
            }
            return UnifiedOwnerResult{true,true,Status::success(),stop?"PRESENTATION_WITHDRAWN":"INTENT_APPLIED",stop?"pending":"notApplicable"};
        };
        owner.applySetting=[this](const std::string& field,const Json& value) {
            {std::unique_lock<std::mutex> lock(liveMutex);liveEntered=true;liveChanged.notify_all();liveChanged.wait(lock,[&]{return !blockLive;});}
            ++liveCalls;if(liveFail)return UnifiedOwnerResult{};
            if(field=="contentAdaptation")state["presentation"]["contentAdaptation"]=value;
            if(field=="layoutMode")state["presentation"]["layoutMode"]=value;
            if(field=="audioControlMode")state["audioPolicy"]["controlMode"]=value;
            if(field=="audioMixMode")state["audioPolicy"]["mixMode"]=value;
            if(state.contains("windowPreferences")&&state["windowPreferences"].contains(field))state["windowPreferences"][field]=value;
            const std::map<std::string,std::string> meetingFields={{"presentationAutoEnter","autoEnter"},{"presentationAutoTouchback","autoTouchback"},{"presentationEnabled","enabled"},{"presentationMode","mode"},{"presentationSidebar","sidebar"},{"presentationAudioFollow","audioFollow"},{"presentationFocusOnDoubleClick","focusOnDoubleClick"},{"presentationGridOnDoubleClick","gridOnDoubleClick"}};
            if(const auto key=meetingFields.find(field);key!=meetingFields.end())state["presentation"]["meeting"][key->second]=value;
            return UnifiedOwnerResult{true,true,Status::success(),"INTENT_APPLIED","notApplicable"};
        };
        owner.mutateFocus=[this](const Json& command){
            ++mutations;auto& m=state["presentation"]["meeting"];
            if(command.at("expectedMeetingRevision")!=m.at("revision"))return UnifiedOwnerResult{false,false,Status::invalid_state(),"STALE_TARGET","notApplicable"};
            const auto& slots=state["presentation"]["slots"];
            if(std::none_of(slots.begin(),slots.end(),[&](const auto& slot){return slot.value("target",Json())==command.at("target");}))return UnifiedOwnerResult{};
            if(command.at("display")=="sidebar"){m["primary"]=command.at("target").at("session");m["view"]="sidebar";state["presentation"]["layoutMode"]="presentation";}
            else if(command.at("display")=="focus"){if(!m.contains("primary")||m["primary"]!=command.at("target").at("session"))return UnifiedOwnerResult{};m["view"]="focus";}
            else {if(!m.contains("primary")||m["primary"]!=command.at("target").at("session"))return UnifiedOwnerResult{};m.erase("primary");m.erase("view");state["presentation"]["layoutMode"]="grid";}
            m["revision"]=std::to_string(std::stoull(m["revision"].get<std::string>())+1);
            return UnifiedOwnerResult{true,true,Status::success(),"INTENT_APPLIED","notApplicable"};
        };
        service=std::make_unique<UnifiedControlService>(std::move(options),std::move(owner));service->Poll();
    }
    ~Fixture(){store->Release();service->Shutdown();}
    Json Snapshot() {auto r=service->Call("cast.getStatus",{{"controlVersion",1},{"include",Json::array({"unifiedControl","presentationSettings"})}});Require(r.status.ok(),"combined snapshot");return r.body;}
    Json Params(){return {{"controlVersion",1},{"runtimeInstanceId",service->RuntimeInstanceId()},
        {"clientInstanceId","22222222-2222-4222-8222-222222222222"},{"commandId",NewControlUuid()}};}
    Json Settings(const std::string& field,Json value,bool persist=false) {
        auto p=Params();p["expectedSettingsRevision"]=Snapshot()["presentationSettings"]["settingsRevision"];
        p["patch"]={{field,std::move(value)}};p["persist"]=persist;return p;
    }
    Json Wait(const Json& params) {
        for(unsigned i=0;i<1000;++i) {
            service->Poll();auto result=service->Call("cast.getControlOperation",KnownQuery(params));
            Require(result.status.ok(),"operation remains queryable");
            if(result.body.at("state")!="queued")return result.body;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        throw std::runtime_error("operation completion timed out");
    }
    static Json KnownQuery(const Json& p) {return {{"controlVersion",p["controlVersion"]},{"runtimeInstanceId",p["runtimeInstanceId"]},{"clientInstanceId",p["clientInstanceId"]},{"commandId",p["commandId"]}};}
};
void P0() {
    {
        Fixture pending([](UnifiedControlOptions& options){
            options.touchbackCapability={{"capability","cast.touchback"},{"protocols",Json::array({"webcast"})},
                {"inputTypes",Json::array({"touch"})},{"formats",Json::array()},
                {"supportsPerTarget",true},{"supportsControlPlane",true}};
        });
        const auto caps=pending.service->Call("cast.getControlCapabilities",Json::object());
        Require(caps.status.ok()&&axent::control::validate_payload("cast.getControlCapabilities",axent::control::PayloadRole::Response,caps.body),"typed touchback capabilities follow generated contract");
        Require(std::find(caps.body.at("methods").begin(),caps.body.at("methods").end(),"cast.setTouchbackMode")==caps.body.at("methods").end(),"retired input mode method is not advertised");
        Require(!pending.service->Call("cast.setTouchbackMode",Json::object()).status.ok(),"retired input mode method is not dispatched");
        Require(std::find(caps.body.at("methods").begin(),caps.body.at("methods").end(),"cast.setTouchbackResolutionPreference")==caps.body.at("methods").end(),"unimplemented source-quality adjustment is not advertised");
        Require(pending.service->Call("cast.setTouchbackResolutionPreference",Json::object()).status==Status::not_supported(),"unsupported quality method cannot return a fake accepted preference");
    }
    Fixture f;auto caps=f.service->Call("cast.getControlCapabilities",Json::object());Require(caps.status.ok(),"C01 capabilities");
    Require(caps.body.at("presentation").at("layoutModes")==Json::array({"grid","presentation"}),
        "Layout contract must describe Grid/Presentation, not content adaptation");
    Require(axent::control::validate_payload("cast.getControlCapabilities",axent::control::PayloadRole::Response,caps.body),"generated capabilities shape");
    const auto initial=f.Snapshot();auto command=f.Params();command["target"]=Target("a",0);command["enabled"]=false;
    Require(f.service->Call("cast.setSessionAudioEnabled",command).status.ok(),"P0 queued");
    auto duplicate=command;duplicate["unknownOptional"]=true;
    Require(f.service->Call("cast.setSessionAudioEnabled",duplicate).status.ok(),"unknown optional does not change intent");
    duplicate["reason"]="unknown-for-this-method";
    Require(f.service->Call("cast.setSessionAudioEnabled",duplicate).status.ok(),"field defined on another method is still unknown optional here");
    duplicate["enabled"]=true;
    Require(f.service->Call("cast.setSessionAudioEnabled",duplicate).status==Status::invalid_argument(),"C06 conflicting key");
    Require(f.Wait(command).at("state")=="applied" && f.mutations==1,"C07 explicit idempotent enable");
    Require(f.Snapshot()["sessions"]==initial["sessions"],"audio intent does not stop sessions");
    auto stale=f.Params();stale["target"]=Target("a",0);
    Require(f.service->Call("cast.stopPresentation",stale).status.ok(),"C05 queued old fence");
    auto unknownStop=stale;unknownStop["enabled"]=true;
    Require(f.service->Call("cast.stopPresentation",unknownStop).status.ok(),"stop dedup ignores audio-only optional field");
    f.state["presentation"]["slots"][0]["bindingGeneration"]="2";
    f.state["presentation"]["slots"][0]["target"]["bindingGeneration"]="2";
    const auto rejected=f.Wait(stale);
    Require(rejected.at("state")=="rejected" && !rejected.contains("appliedRevision"),"C05 stale owner refuses");
    Require(f.Snapshot()["sessions"].size()==2,"C08 new binding intact");
    auto stop=f.Params();stop["target"]=Target("b",1);
    Require(f.service->Call("cast.stopPresentation",stop).status.ok(),"stop second session");
    Require(f.Wait(stop).at("state")=="applied","stop acknowledged");
    Require(f.Snapshot()["sessions"].size()==1 && f.Snapshot()["sessions"][0]["session"]["id"]=="a","C08 other owner isolated");
    auto epoch=f.Params();epoch["runtimeInstanceId"]=NewControlUuid();
    Require(f.service->Call("cast.getControlOperation",epoch).status==Status::invalid_state(),"C03 old epoch rejected");
    Require(f.service->Call("cast.getStatus",{{"include",Json::array({"sessions"})}}).status==Status::not_supported(),"versionless new selector rejected");
    auto broken=f.state;f.state["presentation"]["slots"][0]["target"]["session"]["id"]="missing";f.service->Poll();
    Require(f.service->Call("cast.getStatus",{{"controlVersion",1},{"include",Json::array({"unifiedControl"})}}).status==Status::unavailable(),"C02 incomplete capture refused");
    f.state=broken;f.service->Poll();
    for(const auto& event:f.events)Require(axent::control::validate_payload(event.name,axent::control::PayloadRole::Event,event.data),"C04 event shape");
}
void Settings() {
    Fixture f;auto p=f.Settings("capacity",4,true);Require(f.service->Call("cast.setPresentationSettings",p).status.ok(),"PS04 queued");
    auto done=f.Wait(p);Require(done.at("state")=="applied" && done["settingsResult"]["applicationStatus"]=="pendingRestart","restart-only result");
    auto state=f.Snapshot()["presentationSettings"];
    Require(state["configured"]["capacity"]==4 && state["applied"]["capacity"]==2 && state["activeStartup"]["capacity"]==2,"PS05 three capacity facts");
    Require(f.store->writes==1 && f.liveCalls==0,"restart-only no runtime mutation");
    Require(f.service->Call("cast.setPresentationSettings",p).body==done && f.store->writes==1,"PS02 dedup before revision");
    auto stale=f.Settings("capacity",9);stale["expectedSettingsRevision"]="0";
    Require(f.service->Call("cast.setPresentationSettings",stale).status.ok(),"queue then revision check");
    Require(f.Wait(stale).at("state")=="rejected","owner checks revision");
    auto temporary=f.Settings("audioControlMode","manual");Require(f.service->Call("cast.setPresentationSettings",temporary).status.ok(),"live mode queued");
    Require(f.Wait(temporary).at("state")=="applied","live mode applied");
    const auto calls=f.liveCalls;
    auto same=f.Settings("audioControlMode","manual");Require(f.service->Call("cast.setPresentationSettings",same).status.ok(),"same mode queued");
    Require(f.Wait(same).at("state")=="applied" && f.liveCalls==calls,"PS03 same mode no reset");
    auto save=f.Settings("capacity",9,true);Require(f.service->Call("cast.setPresentationSettings",save).status.ok(),"field-only save queued");f.Wait(save);
    Require(!f.store->Read().overrides.contains("audioControlMode"),"PS07 save does not include other temporary values");
    f.liveFail=true;auto partial=f.Settings("audioMixMode","mix",true);Require(f.service->Call("cast.setPresentationSettings",partial).status.ok(),"partial operation queued");
    done=f.Wait(partial);Require(done.at("state")=="failed" && done["settingsResult"]["persistenceStatus"]=="stored","PS07 truthful partial save");
    state=f.Snapshot()["presentationSettings"];Require(state["configured"]["audioMixMode"]=="mix" && state["applied"]["audioMixMode"]=="exclusive","partial adopted value truthful");
    f.liveFail=false;auto retry=f.Settings("audioMixMode","mix");Require(f.service->Call("cast.setPresentationSettings",retry).status.ok(),"explicit retry queued");
    Require(f.Wait(retry).at("state")=="applied","same desired but unapplied is retried");
    f.store->fail=true;const auto before=f.Snapshot()["presentationSettings"];
    auto failure=f.Settings("contentAdaptation","auto-fit",true);Require(f.service->Call("cast.setPresentationSettings",failure).status.ok(),"save failure queued");
    done=f.Wait(failure);state=f.Snapshot()["presentationSettings"];
    Require(done.at("state")=="failed" && state["configured"]==before["configured"] && state["applied"]==before["applied"],"PS06 save failure preserves policy");
    auto only=f.service->Call("cast.getStatus",{{"controlVersion",1},{"include",Json::array({"presentationSettings"})}});
    Require(only.status.ok() && only.body.contains("controlSync") && !only.body.contains("sessions"),"PS10 settings-only barrier");
    for(const auto& event:f.events) {
        if(event.name=="cast.controlOperationChanged")Require(event.data["operation"]["kind"]!="setPresentationSettings","P1 progress outside P0 stream");
        Require(axent::control::validate_payload(event.name,axent::control::PayloadRole::Event,event.data),"PS11 generated event structure");
    }
}
void CanvasLimits() {
    Fixture f;
    const auto capability = f.service->Call("cast.getControlCapabilities", Json::object()).body.at("presentationSettings");
    Require(capability.at("canvasMaxWidth") == 1920 && capability.at("canvasMaxHeight") == 1080,
        "RX advertises its 1920x1080 canvas limits");
    const auto defaults = DefaultUnifiedControlOptions().defaults;
    Require(defaults.at("maxWidth") == 1920 && defaults.at("maxHeight") == 1080 &&
        defaults.at("baseWidth") == 1920 && defaults.at("baseHeight") == 1080,
        "RX starts with a Full HD base canvas and Full HD maximum");
    const Json limits={{"baseWidth",1920},{"maxWidth",1920},{"baseHeight",1080},{"maxHeight",1080}};
    for (const auto& [field, limit] : limits.items()) {
        Require(IsPresentationSettingValue(field, limit), "axis endpoint is a valid setting");
        const auto result = f.service->Call("cast.setPresentationSettings", f.Settings(field, limit.get<unsigned>() + 1));
        Require(result.status == Status::from_protocol_code(0x000B) && result.body.at("reason") == "SETTINGS_OUT_OF_RANGE",
            "over-limit canvas writes are rejected at the control boundary");
    }
}
void Files() {
    const auto root=std::filesystem::temp_directory_path()/std::filesystem::path("nearcast-control-"+NewControlUuid());
    const auto path=root/"settings.json";auto store=OpenPresentationSettingsStore(path);
    auto initial=store->Read();Require(initial.state=="absent" && initial.writable,"real isolated empty store");
    auto result=store->Save("capacity",4,initial.identity);Require(result.status==SettingsSaveStatus::Stored,"real atomic replacement");
    const auto saved=store->Read();auto other=OpenPresentationSettingsStore(path);
    Require(other->Save("capacity",2,saved.identity).status==SettingsSaveStatus::Busy,"PS09 cross-instance writer lease");
    Require(store->Save("capacity",4,saved.identity).status==SettingsSaveStatus::Unchanged,"same durable override no rewrite");
    const auto oldCanvasPath = root / "old-canvas.json";
    {
        std::ofstream file(oldCanvasPath);
        file << R"({"settingsSchemaVersion":3,"storeRevision":"6","overrides":{"baseWidth":3840,"baseHeight":2160,"maxWidth":16384,"maxHeight":16384,"capacity":4,"airplayName":"Saved room"}})";
    }
    auto oldCanvas = OpenPresentationSettingsStore(oldCanvasPath);
    const auto migrated = oldCanvas->Read();
    Require(migrated.state == "loaded" && migrated.overrides.at("baseWidth") == 1920 &&
        migrated.overrides.at("baseHeight") == 1080 && migrated.overrides.at("maxWidth") == 1920 &&
        migrated.overrides.at("maxHeight") == 1080 && migrated.overrides.at("capacity") == 4 &&
        migrated.overrides.at("airplayName") == "Saved room",
        "legacy canvas values are capped while unrelated receiver settings survive");
    const auto rewritten = oldCanvas->Save("maxWidth",1920,migrated.identity);
    Require(rewritten.status == SettingsSaveStatus::Stored && rewritten.observation.revision == 7,
        "an explicit save writes normalized canvas dimensions");
    const auto cappedCanvasPath = root / "capped-canvas.json";
    {
        std::ofstream file(cappedCanvasPath);
        file << R"({"settingsSchemaVersion":5,"storeRevision":"6","overrides":{"maxWidth":1600,"capacity":4}})";
    }
    auto cappedCanvas = OpenPresentationSettingsStore(cappedCanvasPath);
    const auto capped = cappedCanvas->Read();
    Require(capped.state == "loaded" && capped.overrides.at("maxWidth") == 1600,
        "an existing maximum width remains valid when the base was inherited");
    const auto configured = ResolvePresentationSettings(DefaultUnifiedControlOptions().defaults, capped);
    Require(configured.at("baseWidth") == 1600 && configured.at("baseHeight") == 900 &&
        configured.at("maxWidth") == 1600 && configured.at("maxHeight") == 1080 && configured.at("capacity") == 4,
        "a smaller saved cap bounds the inherited Full HD canvas and preserves its aspect ratio");
    const auto savedCapped = cappedCanvas->Save("capacity",9,capped.identity);
    Require(savedCapped.status == SettingsSaveStatus::Stored && !savedCapped.observation.overrides.contains("baseWidth") &&
        savedCapped.observation.overrides.at("maxWidth") == 1600,
        "saving unrelated settings preserves the explicitly saved canvas cap");
    {std::ofstream file(path);file<<"{\"settingsSchemaVersion\":9,\"storeRevision\":\"2\",\"overrides\":{}}";}
    result=store->Save("capacity",2,saved.identity);
    Require(result.status==SettingsSaveStatus::ExternalChanged && result.observation.state=="invalid","PS08 external newer schema preserved");
    Require(store->Save("capacity",2,result.observation.identity).status==SettingsSaveStatus::Failed,"invalid store not silently overwritten");
    const auto failurePath=root/"failure.json";auto failureStore=OpenPresentationSettingsStore(failurePath);
    auto initialFailure=failureStore->Read();Require(failureStore->Save("capacity",4,initialFailure.identity).status==SettingsSaveStatus::Stored,"failure fixture baseline");
    const auto protectedState=failureStore->Read();
    {std::ofstream occupied(root/"failure.json.pending");occupied<<"interrupted private store transaction";}
    Require(failureStore->Save("capacity",9,protectedState.identity).status==SettingsSaveStatus::Failed && failureStore->Read().overrides.at("capacity")==4,"PS06 occupied replacement preserves previous file");
    const auto readonlyPath=root/"readonly.json";auto readonly=OpenPresentationSettingsStore(readonlyPath);auto readState=readonly->Read();
    Require(readonly->Save("capacity",4,readState.identity).status==SettingsSaveStatus::Stored,"permission fixture baseline");readState=readonly->Read();
    Require(SetFileAttributesW(readonlyPath.c_str(),FILE_ATTRIBUTE_READONLY)!=FALSE,"isolated readonly attribute");
    const auto failedReplace=readonly->Save("capacity",9,readState.identity);
    Require(failedReplace.status==SettingsSaveStatus::Failed && readonly->Read().overrides.at("capacity")==4,"PS06 Windows replacement permission failure keeps durable value");
    SetFileAttributesW(readonlyPath.c_str(),FILE_ATTRIBUTE_NORMAL);
    {std::ofstream file(root/"newer.json");file<<"{\"settingsSchemaVersion\":1.0,\"storeRevision\":\"0\",\"overrides\":{}}";}
    Require(OpenPresentationSettingsStore(root/"newer.json")->Read().state=="invalid","strict file schema version type");
    auto durable=OpenPresentationSettingsStore(root/"no-op.json");Fixture actualFile([&](auto& options){options.store=durable;options.initialStore=durable->Read();});
    auto p=actualFile.Settings("capacity",4,true);actualFile.service->Call("cast.setPresentationSettings",p);actualFile.Wait(p);
    const auto beforeNoop=actualFile.Snapshot()["presentationSettings"];
    p=actualFile.Settings("capacity",4,true);actualFile.service->Call("cast.setPresentationSettings",p);const auto unchanged=actualFile.Wait(p);
    const auto afterNoop=actualFile.Snapshot()["presentationSettings"];
    Require(unchanged["settingsResult"]["persistenceStatus"]=="unchanged" && afterNoop["storageState"]=="saved" && beforeNoop["settingsRevision"]==afterNoop["settingsRevision"] &&
        beforeNoop["storeRevision"]==afterNoop["storeRevision"],"PS07 real unchanged store observation does not fabricate a settings revision");
    const auto recoveryPath=root/"recovery.json";
    const auto recovery=OpenPresentationSettingsStore(recoveryPath);
    Require(recovery->Save("capacity",4,recovery->Read().identity).status==SettingsSaveStatus::Stored,"recovery fixture first save");
    Require(recovery->Save("capacity",9,recovery->Read().identity).status==SettingsSaveStatus::Stored,"recovery fixture second save");
    {std::ofstream file(recoveryPath);file<<"interrupted write";}
    auto recovered=recovery->Read();
    Require(recovered.state=="loaded" && recovered.overrides.at("capacity")==4,"corrupt primary loads the previous valid receiver settings");
    {std::ofstream file(recoveryPath);file<<R"({"settingsSchemaVersion":999,"storeRevision":"3","overrides":{}})";}
    Require(recovery->Read().state=="invalid","future schema must not activate the older backup");
    std::cout<<"Isolated settings evidence: "<<root.string()<<'\n';
}
void EncodingAndPrivacy() {
    Fixture f;auto command=f.Params();command["target"]=Target("a",0);command["target"]["bindingGeneration"]="9007199254740993";
    command["target"]["session"]["generation"]="18446744073709551615";
    command["reason"]="private-fixture-marker";command["futureOptional"]="private-fixture-marker";
    const auto accepted=f.service->Call("cast.stopPresentation",command);Require(accepted.status.ok(),"C09 exact decimal strings admitted without double coercion");
    const auto done=f.Wait(command);Require(done["target"]["bindingGeneration"]=="9007199254740993" && done["target"]["session"]["generation"]=="18446744073709551615","C09 fences retained losslessly");
    Require(done.dump().find("private-fixture-marker")==std::string::npos && f.Snapshot().dump().find("private-fixture-marker")==std::string::npos,"C11 free text is not echoed into status or operation");
    for(const auto& bad:std::vector<Json>{Json("01"),Json("18446744073709551616"),Json(9007199254740993ULL)}) {
        auto invalid=f.Params();invalid["target"]=Target("a",0);invalid["target"]["bindingGeneration"]=bad;
        Require(f.service->Call("cast.stopPresentation",invalid).status==Status::invalid_argument(),"C09 noncanonical fence rejected");
    }
    auto unsupported=f.Params();unsupported["controlVersion"]=2;unsupported["target"]=Target("a",0);
    Require(f.service->Call("cast.stopPresentation",unsupported).status==Status::not_supported(),"C01 unknown version refused");
    std::cout<<"C09/C11 decimal and privacy behavior passed\n";
}
void LimitsAndRaces() {
    Fixture f([](auto& o){o.limits.maxPendingOperations=2;o.limits.maxPendingPerClient=1;o.limits.maxRetainedResults=2;o.limits.replayWindowMs=100;});
    auto a=f.Params();a["target"]=Target("a",0);
    auto b=f.Params();b["target"]=Target("b",1);
    Require(f.service->Call("cast.stopPresentation",a).status.ok(),"C06 first admission");
    Require(f.service->Call("cast.stopPresentation",b).status==Status::busy(),"C06 per-client bound");
    b["clientInstanceId"]=NewControlUuid();Require(f.service->Call("cast.stopPresentation",b).status.ok(),"second client admission");
    auto c=f.Params();c["target"]=Target("a",0);c["clientInstanceId"]=NewControlUuid();
    Require(f.service->Call("cast.stopPresentation",c).status==Status::busy(),"C06 global bound");
    f.now+=std::chrono::seconds(1);
    Require(f.service->Call("cast.getControlOperation",Fixture::KnownQuery(a)).status.ok(),"pending result never expires");
    const auto terminal=f.Wait(a);f.Wait(b);
    Require(f.service->Call("cast.stopPresentation",a).body==terminal,"terminal result immutable, dedup precedes stale target");
    f.now+=std::chrono::seconds(1);
    Require(f.service->Call("cast.getControlOperation",Fixture::KnownQuery(a)).status==Status::not_found(),"C06 expired result is unknown, no replay");

    Fixture concurrent;concurrent.store->block=true;
    auto save=concurrent.Settings("capacity",4,true);Require(concurrent.service->Call("cast.setPresentationSettings",save).status.ok(),"PS09 writer queued");
    concurrent.service->Poll();
    {std::unique_lock<std::mutex> lock(concurrent.store->mutex);Require(concurrent.store->changed.wait_for(lock,std::chrono::seconds(2),[&]{return concurrent.store->entered;}),"store worker entered");}
    auto stop=concurrent.Params();stop["target"]=Target("b",1);
    Require(concurrent.service->Call("cast.stopPresentation",stop).status.ok(),"P0 admission while disk blocked");
    Require(concurrent.Wait(stop).at("state")=="applied","P0 continues while settings worker blocked");
    Require(concurrent.Snapshot()["presentationSettings"]["configured"]["capacity"]==2,"save-first, no early configured commit");
    concurrent.store->Release();Require(concurrent.Wait(save).at("state")=="applied","writer completes once");

    Fixture late;late.store->block=true;save=late.Settings("audioControlMode","manual",true);
    Require(late.service->Call("cast.setPresentationSettings",save).status.ok(),"late save admission");late.service->Poll();
    std::atomic<bool> shutdownReturned=false;
    std::thread shutdown([&]{late.service->Shutdown();shutdownReturned=true;});
    for(unsigned i=0;i<1000 && late.service->Call("cast.getControlCapabilities",Json::object()).status.ok();++i)std::this_thread::sleep_for(std::chrono::milliseconds(1));
    Require(!shutdownReturned,"exit joins outstanding store worker");late.store->Release();shutdown.join();late.service->Poll();
    Require(late.liveCalls==0 && late.service->Call("cast.getControlOperation",Fixture::KnownQuery(save)).status==Status::unavailable(),"PS09 late callback cannot apply after shutdown");
    std::cout<<"C06 bounded queues/results, PS09 worker/exit fencing passed\n";
}
void SettingsContracts() {
    Fixture f([](auto& o){o.lockedFields={"profileHint"};});
    const auto defaults=f.Snapshot()["presentationSettings"];
    Require(defaults["configured"]["profileHint"]=="unified" && defaults["activeStartup"]["profileHint"]=="unified" && defaults["persistedValues"]["profileHint"]=="unified" &&
        std::find(defaults["unsavedFields"].begin(),defaults["unsavedFields"].end(),"profileHint")==defaults["unsavedFields"].end(),"PS05 no-file default is Unified; generic store fixture baseline agrees");
    const std::vector<Json> invalid={Json::object(),Json{{"capacity",4},{"contentAdaptation","fixed"}},Json{{"unknown",1}},Json{{"capacity",nullptr}},Json{{"enabledProtocols",Json::array({"hid","hid"})}}};
    for(const auto& patch:invalid) {
        auto p=f.Settings("capacity",4);p["patch"]=patch;
        Require(!f.service->Call("cast.setPresentationSettings",p).status.ok(),"PS01 malformed single-field patch refused");
    }
    auto locked=f.Settings("profileHint","legacy");Require(f.service->Call("cast.setPresentationSettings",locked).status==Status::invalid_state(),"PS12 locked field");
    auto protocols=f.Settings("enabledProtocols",Json::array({"webcast","airplay"}));
    Require(f.service->Call("cast.setPresentationSettings",protocols).status.ok(),"PS04 protocol config queued");const auto done=f.Wait(protocols);
    auto reordered=protocols;reordered["patch"]["enabledProtocols"]=Json::array({"airplay","webcast"});
    Require(f.service->Call("cast.setPresentationSettings",reordered).body==done,"PS02 protocol set order canonicalized");
    auto state=f.Snapshot()["presentationSettings"];
    Require(state["configured"]["enabledProtocols"]==Json::array({"airplay","webcast"}) && state["applied"]["enabledProtocols"].size()==2 && f.liveCalls==0,"PS04 protocols restart-only");
    auto cancel=f.Settings("enabledProtocols",Json::array({"hid","airplay"}));
    Require(f.service->Call("cast.setPresentationSettings",cancel).status.ok(),"PS05 cancel restart intent queued");f.Wait(cancel);
    state=f.Snapshot()["presentationSettings"];Require(state["pendingRestart"].empty(),"PS05 restoring active startup cancels restart without touching sessions");
    const auto settingsBefore=state["settingsRevision"];
    f.state["sessions"][0]["receiverState"]="stopping";f.service->Poll();
    Require(f.Snapshot()["presentationSettings"]["settingsRevision"]==settingsBefore,"media/session observations do not churn settings version");
    auto p=f.Settings("capacity",9,true);f.store->external=true;
    Require(f.service->Call("cast.setPresentationSettings",p).status.ok(),"external change transaction admitted");
    const auto conflict=f.Wait(p);state=f.Snapshot()["presentationSettings"];
    Require(conflict.at("state")=="rejected" && conflict["outcomeReason"]=="SETTINGS_STORE_CHANGED" && state["configured"]["capacity"]==2 && state["persistedValues"]["capacity"]==4,"PS08 external file observation, no adoption");
    Fixture limited([](auto& o){o.startup["capacity"]=9;});
    limited.state["presentation"]["appliedCapacity"]=4;limited.state["presentation"]["configuredCapacity"]=9;limited.service->Poll();
    state=limited.Snapshot()["presentationSettings"];
    Require(state["pendingRestart"].empty() && !state["applicationIssues"].empty(),"PS05 effective capacity limitation is not pending restart");
    Fixture minimum([](auto& o){o.settingsCapability["minEnabledProtocols"]=1;});
    p=minimum.Settings("enabledProtocols",Json::array());Require(!minimum.service->Call("cast.setPresentationSettings",p).status.ok(),"PS12 explicit minimum enforced");
    Fixture noStore([](auto& o){o.store.reset();o.settingsCapability["supportsPersistence"]=false;});
    p=noStore.Settings("capacity",4,true);Require(noStore.service->Call("cast.setPresentationSettings",p).status==Status::not_supported(),"PS01 persistence capability enforced");
    Fixture profile;auto explicitProfile=profile.Settings("profileHint","unified",true);
    Require(profile.service->Call("cast.setPresentationSettings",explicitProfile).status.ok(),"explicit profile save queued");
    Require(profile.Wait(explicitProfile)["outcomeReason"]=="SETTINGS_SAVED","same active restart-only value does not falsely report pending restart");
    Require(profile.store->Read().overrides.at("profileHint")=="unified" && profile.Snapshot()["presentationSettings"]["persisted"]==true,"PS07 explicit same active profile is persisted for next App selection");
    std::cout<<"PS01/02/04/05/08/12 settings contracts passed\n";
}
void Synchronization() {
    Fixture f;UnifiedControlMirror mirror;auto snapshot=f.Snapshot();Require(mirror.InstallSnapshot(snapshot) && mirror.PoliciesAligned(),"C03 install combined snapshot");
    f.events.clear();auto stop=f.Params();stop["target"]=Target("a",0);
    Require(f.service->Call("cast.stopPresentation",stop).status.ok(),"C04 command admitted");f.Wait(stop);
    const auto old=mirror.Model();bool multi=false;
    for(const auto& e:f.events) {
        const auto& context=e.data.at("context");
        const auto before=mirror.Model();Require(mirror.Receive(e),"C04 receive actual product group");
        if(context.at("partCount").get<unsigned>()>1 && context.at("partIndex")==0) {
            multi=true;Require(mirror.Model()==before,"C04 no partial group displayed");
        }
    }
    Require(multi && mirror.Model()["sessions"]==f.Snapshot()["sessions"],"C04 full replacement equals atomic capture");
    mirror.BeginSync();for(const auto& event:f.events)Require(mirror.Receive(event),"C03 buffer while snapshot in flight");
    Require(mirror.InstallSnapshot(f.Snapshot()) && mirror.Model()["sessions"]==f.Snapshot()["sessions"],"C03 discard events covered by snapshot barrier");
    auto missing=f.events;auto part=std::find_if(missing.begin(),missing.end(),[](const auto& e){return e.data.at("context").at("partIndex")==1;});
    Require(part!=missing.end(),"group has second part");Require(mirror.InstallSnapshot(snapshot),"reset model to before group");
    Require(!mirror.Receive(*part) && mirror.NeedsSnapshot(),"C03 missing group part forces resync");
    Require(mirror.InstallSnapshot(f.Snapshot()),"resync after gap");
    f.events.clear();auto settings=f.Settings("audioControlMode","manual");f.service->Call("cast.setPresentationSettings",settings);f.Wait(settings);
    const UnifiedControlEvent* p1=nullptr;
    for(const auto& event:f.events)if(event.name=="cast.presentationSettingsChanged"){Require(mirror.Receive(event),"PS11 independent settings sequence");p1=&event;}
    Require(p1 && !mirror.PoliciesAligned(),"PS10 independent settings arrival waits for appliedControlRevision");
    for(const auto& e:f.events)if(e.name!="cast.presentationSettingsChanged")Require(mirror.Receive(e),"PS11 catch up P0");
    Require(mirror.PoliciesAligned(),"PS10 separate streams aligned by policy revision");
    auto epoch=*p1;epoch.data["settingsContext"]["runtimeInstanceId"]=NewControlUuid();
    Require(!mirror.Receive(epoch) && mirror.NeedsSnapshot(),"C03 changed runtime is unknown outcome, no write replay");
    UnifiedControlMirror tiny(1,4194304);Require(tiny.Receive(f.events.front()) && !tiny.Receive(f.events.front()) && tiny.NeedsSnapshot(),"C03 bounded reconnect buffer");
    std::cout<<"C03/C04/PS10/PS11 real service event barrier tests passed\n";
}
void WebCastBackendContracts() {
    using namespace nearcast::webcast;
    Fixture legacy;
    Require(!legacy.service->Call("cast.getWebCastBackendState",{{"controlVersion",1}}).status.ok(),"old service does not claim backend support");
    Fixture f([](auto& options){options.webcastBackendCapability=WebCastBackendCapability();});
    WebCastBackendObservation facts;facts.enabled=true;facts.fallbackEnabled=true;facts.localService=LocalWebCastServiceState::Dormant;
    f.state["webcastBackend"]=ProjectWebCastBackend(facts);f.service->Poll();
    auto query=[&]{auto result=f.service->Call("cast.getWebCastBackendState",{{"controlVersion",1}});Require(result.status.ok(),"backend query");return result.body;};
    const auto first=query();const auto p0=f.Snapshot();
    Require(ValidateWebCastBackendSnapshot(first)&&first["state"]["selectedBackend"]=="none","starting full safe state");
    auto caps=f.service->Call("cast.getControlCapabilities",Json::object()).body;
    Require(caps.contains("webcastBackend"),"backend explicit discovery");
    f.events.clear();f.service->Poll();Require(f.events.empty()&&query()==first,"no polling heartbeat events");
    facts.cloud.state=SignalingState::Ready;facts.cloud.transportConnected=true;facts.selected=WebCastBackendKind::Cloud;
    f.state["webcastBackend"]=ProjectWebCastBackend(facts);f.service->Poll();
    Require(f.events.size()==1&&f.events.back().name=="cast.webcastBackendChanged"&&f.events.back().data==query(),"query and independent full-state event share barrier");
    Require(f.Snapshot()["controlSync"]==p0["controlSync"]&&f.Snapshot()["presentationSettings"]==p0["presentationSettings"],"backend change never consumes P0 or P1 counters");
    Require(!f.Snapshot().contains("webcastBackend"),"backend section is explicit, not implied by unifiedControl");
    const auto joint=f.service->Call("cast.getStatus",{{"controlVersion",1},{"include",Json::array({"unifiedControl","presentationSettings","webcastBackend"})}});
    Require(joint.status.ok()&&joint.body["webcastBackend"]==query(),"joint atomic snapshot backend barrier");
    Require(!f.service->Call("cast.getStatus",{{"include",Json::array({"webcastBackend"})}}).status.ok(),"backend status requires version");
    Require(!f.service->Call("cast.getWebCastBackendState",Json::object()).status.ok()&&
        !f.service->Call("cast.getWebCastBackendState",{{"controlVersion",2}}).status.ok(),"backend request/version validation");
    facts.cloud.state=SignalingState::Offline;facts.cloud.transportConnected=false;facts.cloud.retainedPeers=1;facts.cloud.connectedPeers=1;
    facts.cloud.lastNetworkError=12002;facts.localService=LocalWebCastServiceState::Running;facts.localPort=51234;facts.localStartAttempts=1;
    facts.local.state=SignalingState::Ready;facts.local.transportConnected=true;facts.selected=WebCastBackendKind::Local;
    f.state["webcastBackend"]=ProjectWebCastBackend(facts);f.service->Poll();
    Require(query()["state"]["selectedBackend"]=="local"&&query()["state"]["cloud"]["connectedPeerCount"]==1,"cloud signaling loss does not fabricate media disconnection");
    facts.cloud.state=SignalingState::Ready;facts.cloud.transportConnected=true;facts.selected=WebCastBackendKind::Cloud;
    facts.local.retainedPeers=1;facts.local.connectedPeers=1;f.state["webcastBackend"]=ProjectWebCastBackend(facts);f.service->Poll();
    Require(query()["state"]["selectedBackend"]=="cloud"&&query()["state"]["local"]["signaling"]["connectedPeerCount"]==1,"recovery retains independent local ownership");
    auto invalid=query();invalid["state"]["local"]["servicePort"]=65536;Require(!ValidateWebCastBackendSnapshot(invalid),"port bound");
    invalid=query();invalid["backendContext"]["backendRevision"]=1;Require(!ValidateWebCastBackendSnapshot(invalid),"counter must remain a decimal string");
    const auto accepted=query();f.events.clear();f.state["webcastBackend"]["cloud"]["connectedPeerCount"]=2;f.service->Poll();
    Require(!f.service->Call("cast.getWebCastBackendState",{{"controlVersion",1}}).status.ok()&&f.events.empty(),"invalid owner facts unavailable, no invented backend event");
    f.state["webcastBackend"]=accepted["state"];f.service->Poll();Require(query()==accepted,"recapture cannot churn backend sequence");
    facts={};f.state["webcastBackend"]=ProjectWebCastBackend(facts);f.service->Poll();Require(query()["state"]["state"]=="disabled","disabled is explicit");
    f.service->Shutdown();Require(!f.service->Call("cast.getWebCastBackendState",{{"controlVersion",1}}).status.ok(),"shutdown query fenced");
    std::cout<<"WebCast backend query/event/compatibility/independent barriers passed\n";
}
void ConcurrentCommitBoundary() {
    Fixture f;f.blockLive=true;const auto before=f.Snapshot()["presentationSettings"];
    const auto p=f.Settings("contentAdaptation","auto-fit");Require(f.service->Call("cast.setPresentationSettings",p).status.ok(),"concurrent live setting admission");
    std::thread owner([&]{f.service->Poll();});
    bool entered=false;{std::unique_lock<std::mutex> lock(f.liveMutex);entered=f.liveChanged.wait_for(lock,std::chrono::seconds(2),[&]{return f.liveEntered;});}
    const auto middle=f.Snapshot()["presentationSettings"];
    {std::lock_guard<std::mutex> lock(f.liveMutex);f.blockLive=false;f.liveChanged.notify_all();}owner.join();
    Require(entered && middle["configured"]["contentAdaptation"]=="auto-fit" && middle["applied"]["contentAdaptation"]=="fixed" &&
        middle["settingsRevision"]!=before["settingsRevision"] && middle["unappliedFields"]==Json::array({"contentAdaptation"}),"PS10 configured commit advances barrier before unlocked owner execution");
    Require(f.Wait(p).at("state")=="applied" && f.Snapshot()["presentationSettings"]["unappliedFields"].empty(),"PS11 later applied policy commit is coherent");
    std::cout<<"PS10 concurrent host commit boundary passed\n";
}
void FailureObservations() {
    Fixture owner;auto stop=owner.Params();stop["target"]=Target("a",0);
    owner.mutationOverride=[](const Json&)->std::optional<UnifiedOwnerResult>{return UnifiedOwnerResult{};};
    Require(owner.service->Call("cast.stopPresentation",stop).status.ok(),"C08 unavailable owner command admitted");
    auto failed=owner.Wait(stop);Require(failed["state"]=="rejected" && !failed.contains("appliedRevision") && owner.Snapshot()["sessions"].size()==2,"C08 no mutation on unavailable owner");
    owner.mutationOverride=[&](const Json&)->std::optional<UnifiedOwnerResult>{owner.state["audioPolicy"]["enabledSessions"]=Json::array();owner.state["audioPolicy"]["effectiveAudioSessions"]=Json::array();return UnifiedOwnerResult{false,true,Status::internal_error(),"PARTIAL_EXECUTION","failed"};};
    stop=owner.Params();stop["target"]=Target("a",0);Require(owner.service->Call("cast.stopPresentation",stop).status.ok(),"C08 partial execution admitted");failed=owner.Wait(stop);
    Require(failed["state"]=="failed" && failed.contains("appliedRevision") && failed["ownerCleanup"]=="failed" && owner.Snapshot()["sessions"].size()==2,"C08 truthful partial commit, no fictitious rollback or other-session stop");
    owner.service->Poll();Require(owner.service->Call("cast.getControlOperation",Fixture::KnownQuery(stop)).body==failed,"partial terminal immutable after later observations");
    Fixture live;live.liveFail=true;auto p=live.Settings("contentAdaptation","auto-fit");live.service->Call("cast.setPresentationSettings",p);Require(live.Wait(p)["state"]=="failed","live apply failure fixture");
    const auto calls=live.liveCalls;p=live.Settings("contentAdaptation","fixed");live.service->Call("cast.setPresentationSettings",p);Require(live.Wait(p)["state"]=="applied","return desired to confirmed policy");
    const auto state=live.Snapshot()["presentationSettings"];
    Require(live.liveCalls==calls && state["applicationIssues"].empty() && state["unappliedFields"].empty(),"PS03 returning to confirmed policy clears resolved failure without an inverse setter");
}
void LegacySourceProjection(){
    auto p=Projection();const auto apple=p["sessions"][0];
    const Json idle={{"session",Ref("hid-control")},{"protocol","hid"},{"receiverState","open"},
        {"presentationEligibility","notEligible"},{"videoTrackOpen",false},{"audioTrackOpen",false}};
    p["presentation"]["configuredCapacity"]=1;p["presentation"]["appliedCapacity"]=1;
    p["presentation"]["slots"]=Json::array();p["sessions"]=Json::array({idle});
    const auto deviceOnly=p;auto summary=LegacyUnifiedSession(p);
    Require(summary["receiverPhase"]=="idle"&&!summary.contains("sessionId"),"idle NA20 control connection is not a legacy media session at capacity1");
    Require(p==deviceOnly,"legacy projection never changes the new raw connection snapshot");
    const auto explicitControl=LegacyUnifiedSession(p,"hid-control");
    Require(explicitControl["sessionId"]=="hid-control"&&explicitControl["protocol"]=="hid","explicit control connection query remains available");
    p["sessions"].push_back(apple);const auto connected=p;summary=LegacyUnifiedStatus(p);
    Require(summary["activeProtocol"]=="airplay"&&summary["session"]["sessionId"]=="a"&&summary["session"]["receiverPhase"]=="rendering","single AirPlay stays identifiable with idle HID control connection");
    Require(p==connected,"legacy status does not remove connections used by new APIs or stop-all");
    auto hid=apple;hid["session"]=Ref("hid-media");hid["protocol"]="hid";p["sessions"].push_back(hid);
    summary=LegacyUnifiedSession(p);Require(summary["protocol"]=="unknown"&&!summary.contains("sessionId"),"multiple presented sources never select an arbitrary legacy target");
    p["sessions"]=Json::array({idle,hid});Require(LegacyUnifiedSession(p)["protocol"]=="hid","single HID media remains distinct from idle control");
    auto web=apple;web["protocol"]="webcast";p["sessions"]=Json::array({idle,web});
    Require(LegacyUnifiedSession(p)["protocol"]=="unknown","legacy WebCast projection does not masquerade as HID");
    auto priming=apple;priming["presentationEligibility"]="priming";priming["receiverState"]="mediaStarting";
    p["sessions"]=Json::array({idle,priming});Require(LegacyUnifiedSession(p)["protocol"]=="airplay","pending real media is retained");
    p["sessions"]=Json::array({idle});p["airplay"]={{"attempts",Json::array({{{"state","waitingForPassword"}}})}};
    summary=LegacyUnifiedSession(p);Require(summary["protocol"]=="airplay"&&summary["receiverPhase"]=="authenticating"&&!summary.contains("sessionId"),"idle HID does not mask an AirPlay authentication request");
    std::cout<<"Legacy capacity1 source projection preserves new connections and precise queries\n";
}
void MeetingContracts(){
    Fixture empty;empty.state["sessions"]=Json::array();empty.state["presentation"]["slots"]=Json::array();empty.state["audioPolicy"]["enabledSessions"]=Json::array();empty.state["audioPolicy"]["effectiveAudioSessions"]=Json::array();empty.service->Poll();
    const auto noSource=empty.Settings("layoutMode","presentation");const auto before=empty.Snapshot();
    Require(empty.service->Call("cast.setPresentationSettings",noSource).status==Status::invalid_state()&&empty.Snapshot()["presentationSettings"]==before["presentationSettings"],"empty receiver stays Grid without adopting a future Presentation entry");
    Require(!empty.service->Call("cast.getStatus",{{"include",Json::array({"airplay"})}}).status.ok(),"new authentication section requires explicit control version and capability");
    Fixture f;auto p=f.Params();p["target"]=Target("b",1);p["display"]="sidebar";p["expectedMeetingRevision"]="0";
    Require(f.service->Call("cast.setPresentationFocus",p).status.ok(),"meeting focus queued with exact target");
    const auto done=f.Wait(p);Require(done["state"]=="applied"&&f.Snapshot()["presentation"]["meeting"]["primary"]==Ref("b"),"meeting focus committed");
    const auto calls=f.mutations;Require(f.service->Call("cast.setPresentationFocus",p).body==done&&f.mutations==calls,"dedup precedes meeting revision comparison");
    p["commandId"]=NewControlUuid();p["target"]=Target("a",0);f.service->Call("cast.setPresentationFocus",p);
    Require(f.Wait(p)["state"]=="rejected"&&f.Snapshot()["presentation"]["meeting"]["primary"]==Ref("b"),"stale queued focus cannot switch current primary");
    Require(f.Snapshot()["presentationSettings"]["configured"]["presentationFocusOnDoubleClick"]==true,"Focus gesture preference defaults on");
    auto preference=f.Settings("presentationFocusOnDoubleClick",false,true);
    f.service->Call("cast.setPresentationSettings",preference);const auto preferenceDone=f.Wait(preference);
    Require(preferenceDone["state"]=="applied"&&f.Snapshot()["presentationSettings"]["applied"]["presentationFocusOnDoubleClick"]==false&&f.store->Read().overrides["presentationFocusOnDoubleClick"]==false,"Focus off saves before live apply");
    const auto liveCount=f.liveCalls;
    Require(f.service->Call("cast.setPresentationSettings",preference).body==preferenceDone&&f.liveCalls==liveCount,"Focus preference retry is deduplicated before revision comparison");
    f.store->fail=true;preference=f.Settings("presentationFocusOnDoubleClick",true,true);f.service->Call("cast.setPresentationSettings",preference);
    Require(f.Wait(preference)["state"]=="failed"&&f.Snapshot()["presentationSettings"]["configured"]["presentationFocusOnDoubleClick"]==false&&f.Snapshot()["presentationSettings"]["applied"]["presentationFocusOnDoubleClick"]==false,"failed Focus preference save preserves configured and applied off");
    f.store->fail=false;
    Require(f.Snapshot()["presentationSettings"]["configured"]["presentationAutoEnter"]==true,"product auto-entry defaults on independently from primary selection");
    Require(f.Snapshot()["presentationSettings"]["configured"]["presentationAutoTouchback"]==true,"automatic control defaults on for old settings");
    auto invalidAutoControl=f.Settings("presentationAutoTouchback","false",true);
    Require(!f.service->Call("cast.setPresentationSettings",invalidAutoControl).status.ok(),"automatic control requires a boolean");
    auto autoControl=f.Settings("presentationAutoTouchback",false,true);
    f.service->Call("cast.setPresentationSettings",autoControl);
    Require(f.Wait(autoControl)["state"]=="applied"&&f.Snapshot()["presentationSettings"]["applied"]["presentationAutoTouchback"]==false&&
        f.store->Read().overrides["presentationAutoTouchback"]==false,"automatic control uses the same save and live apply as layout settings");
    auto entry=f.Settings("presentationAutoEnter",false,false);f.service->Call("cast.setPresentationSettings",entry);Require(f.Wait(entry)["state"]=="applied"&&f.Snapshot()["presentationSettings"]["applied"]["presentationAutoEnter"]==false,"auto-entry uses the same bounded settings lane");
    Require(f.Snapshot()["presentationSettings"]["configured"]["presentationGridOnDoubleClick"]==false,"Split inclusion defaults off independently from Focus");
    auto splitPreference=f.Settings("presentationGridOnDoubleClick",true,true);f.service->Call("cast.setPresentationSettings",splitPreference);
    Require(f.Wait(splitPreference)["state"]=="applied"&&f.store->Read().overrides["presentationGridOnDoubleClick"]==true&&f.Snapshot()["presentationSettings"]["applied"]["presentationGridOnDoubleClick"]==true,"Split preference saves and applies without changing Focus off");
    Require(f.Snapshot()["presentationSettings"]["configured"]["presentationFocusOnDoubleClick"]==false,"Split preference cannot implicitly enable Focus");
    auto setting=f.Settings("presentationAudioFollow",false,true);f.service->Call("cast.setPresentationSettings",setting);
    Require(f.Wait(setting)["state"]=="applied"&&f.store->Read().overrides["presentationAudioFollow"]==false,"follow false saved through field transaction");
    Require(f.Snapshot()["presentationSettings"]["applied"]["presentationAudioFollow"]==false,"follow false adopted");
    f.store->fail=true;setting=f.Settings("presentationAudioFollow",true,true);f.service->Call("cast.setPresentationSettings",setting);
    Require(f.Wait(setting)["state"]=="failed"&&f.Snapshot()["presentationSettings"]["configured"]["presentationAudioFollow"]==false,"failed follow persistence retains configured/applied false");
    auto focus=f.Params();focus["target"]=Target("b",1);focus["display"]="focus";focus["expectedMeetingRevision"]=f.Snapshot()["presentation"]["meeting"]["revision"];
    f.events.clear();const auto prior=f.Snapshot();
    Require(f.service->Call("cast.setPresentationFocus",focus).status.ok(),"capability-gated focus admitted through generated schema");
    const auto focused=f.Wait(focus);Require(focused["state"]=="applied"&&f.Snapshot()["presentation"]["meeting"]["view"]=="focus","full replacement reports Focus without changing primary");
    Require(f.Snapshot()["presentationSettings"]==prior["presentationSettings"]&&f.Snapshot()["audioPolicy"]==prior["audioPolicy"],"view transition changes neither settings nor audio stream");
    bool saw=false;for(const auto& event:f.events)if(event.name=="cast.presentationChanged")saw=event.data.dump().find("focus")!=std::string::npos;
    Require(saw,"Focus participates in existing event commit groups");
    Require(f.service->Call("cast.setPresentationFocus",focus).body==focused,"Focus duplicate returns original terminal result before revision check");
    auto invalid=focus;invalid["commandId"]=NewControlUuid();invalid["sidebarPage"]=0;
    Require(!f.service->Call("cast.setPresentationFocus",invalid).status.ok(),"Focus rejects page rather than partially mutating");
    std::cout<<"Meeting exact target, dedup, revision and field persistence passed\n";
}
void WindowPreferences(){
    Fixture f;
    const std::vector<std::pair<std::string,Json>> live={{"topBarTrigger","always"},{"topBarShowLayout",false},
        {"topBarShowCastCode",true},{"topBarShowDebug",true},{"topBarShowMinimize",true},{"topBarShowMaximize",true},{"topBarShowBackground",true}};
    const auto start=f.Snapshot()["presentationSettings"];
    Require(start["configured"].value("topBarTrigger",std::string{})=="canvas-click","enabled elements default to click and auto-hide");
    for(const auto* field:kTopBarVisibilityFields)
        Require(start["configured"][field]==(std::string(field)=="topBarShowLayout"),"only the layout selector is enabled by default");
    Require(start["activeStartup"]["startupWindowMode"]=="fullscreen","fresh RX starts fullscreen");
    for(const auto& [field,value]:live){
        const auto command=f.Settings(field,value,true);
        Require(f.service->Call("cast.setPresentationSettings",command).status.ok(),"window policy accepts advertised values");
        Require(f.Wait(command)["settingsResult"]["applicationStatus"]=="applied","window policy is confirmed by the owner");
        Require(f.Snapshot()["presentationSettings"]["applied"][field]==value&&f.store->Read().overrides[field]==value,"live window preference is reported and saved");
    }
    const auto invalid=f.Settings("topBarShowDebug","true",false);
    Require(!f.service->Call("cast.setPresentationSettings",invalid).status.ok(),"window booleans require JSON boolean values");
    SettingsStoreObservation saved;
    saved.overrides={{"topBarShowDebug",false},{"topBarTrigger","top-click"},{"topBarShowBackground",true}};
    const auto debug=ResolvePresentationSettings(DefaultUnifiedControlOptions().defaults,saved,Json::object(),true);
    Require(debug["topBarShowDebug"]==true&&debug["topBarTrigger"]=="top-click"&&debug["topBarShowBackground"]==true,
        "internal-debug enables only the debug item for the current launch");
    const auto calls=f.liveCalls;
    const auto windowed=f.Settings("startupWindowMode","windowed",true);
    Require(f.service->Call("cast.setPresentationSettings",windowed).status.ok(),"windowed startup accepted");
    Require(f.Wait(windowed)["settingsResult"]["applicationStatus"]=="pendingRestart"&&f.liveCalls==calls,"startup setting never changes the running window");
    const auto after=f.Snapshot()["presentationSettings"];
    Require(after["activeStartup"]["startupWindowMode"]=="fullscreen"&&after["persistedValues"]["startupWindowMode"]=="windowed","active and next-start window modes stay separate");
}
}
int main(){try{LegacySourceProjection();P0();WebCastBackendContracts();CanvasLimits();Settings();Files();LimitsAndRaces();SettingsContracts();Synchronization();EncodingAndPrivacy();ConcurrentCommitBoundary();FailureObservations();MeetingContracts();WindowPreferences();std::cout<<"Unified control service and real store tests passed\n";return 0;}
catch(const std::exception& error){std::cout<<"FAIL: "<<error.what()<<'\n';return 1;}}
