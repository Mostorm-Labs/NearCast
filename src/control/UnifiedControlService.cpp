#include "control/UnifiedControlService.h"
#include "control/WebCastBackendState.h"
#include "presentation/PresentationCanvasLimits.h"
#include <windows.h>
#include <objbase.h>
#include <algorithm>
#include <ctime>
#include <deque>
#include <future>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>

namespace nearcast::control {
namespace {
using Json=ControlJson;
using Status=axent::control::ControlStatus;
using Result=axent::control::ControlResult;
using Clock=std::chrono::steady_clock;
std::string Timestamp() {
    const auto value=std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm utc{};gmtime_s(&utc,&value);char text[32]{};
    std::strftime(text,sizeof(text),"%Y-%m-%dT%H:%M:%SZ",&utc);return text;
}
bool Uuid(const Json& value) {
    if(!value.is_string())return false;
    const auto s=value.get<std::string>();if(s.size()!=36)return false;
    for(std::size_t i=0;i<s.size();++i) {
        if(i==8 || i==13 || i==18 || i==23){if(s[i]!='-')return false;}
        else if(!((s[i]>='0'&&s[i]<='9')||(s[i]>='a'&&s[i]<='f')))return false;
    }
    return true;
}
Json Known(const Json& value,std::initializer_list<const char*> keys) {
    Json result=Json::object();for(auto key:keys)if(value.contains(key))result[key]=value[key];return result;
}
Json Canonical(const std::string& method,const Json& params) {
    auto command=Known(params,{"controlVersion","runtimeInstanceId","clientInstanceId","commandId"});
    command["method"]=method;
    if(method=="cast.setPresentationSettings") {
        command["expectedSettingsRevision"]=params.at("expectedSettingsRevision");
        command["persist"]=params.at("persist");command["patch"]=params.at("patch");
        auto& patch=command["patch"];
        if(patch.contains("enabledProtocols"))std::sort(patch["enabledProtocols"].begin(),patch["enabledProtocols"].end());
    } else {
        command["target"]=Known(params.at("target"),{"slotId","bindingGeneration","lifecycleGeneration"});
        command["target"]["session"]=Known(params.at("target").at("session"),{"id","generation"});
        if(method=="cast.setSessionAudioEnabled")command["enabled"]=params.at("enabled");
        if(method=="cast.setPresentationFocus"){
            command["expectedMeetingRevision"]=params.at("expectedMeetingRevision");command["display"]=params.at("display");
            if(params.contains("sidebarPage"))command["sidebarPage"]=params.at("sidebarPage");
        }
        if(method=="cast.stopPresentation" && params.contains("reason"))command["reason"]=params["reason"];
    }
    return command;
}
Result Error(Status status,const char* reason) {return {status,{{"reason",reason}}};}
bool Has(const Json& values,const Json& value) {return std::find(values.begin(),values.end(),value)!=values.end();}
Json LimitsJson(const UnifiedControlLimits& l) {
    return {{"maxPendingOperations",l.maxPendingOperations},{"maxPendingPerClient",l.maxPendingPerClient},
        {"maxRetainedResults",l.maxRetainedResults},{"replayWindowMs",l.replayWindowMs},
        {"maxEventBufferEvents",l.maxEventBufferEvents},{"maxEventBufferBytes",l.maxEventBufferBytes},
        {"maxRequestBytes",l.maxRequestBytes},{"maxSnapshotBytes",l.maxSnapshotBytes}};
}
constexpr const char* kSettings="cast.setPresentationSettings";
const std::map<std::string,std::string> kFeatureEvents={{"receivers","cast.receiversChanged"},
    {"sessions","cast.sessionsChanged"},{"presentation","cast.presentationChanged"},
    {"audioPolicy","cast.audioPolicyChanged"},{"window","cast.windowChanged"},{"airplay","cast.airplayChanged"}};
}

std::string NewControlUuid() {
    GUID id{};if(FAILED(CoCreateGuid(&id)))throw std::runtime_error("control UUID allocation failed");
    wchar_t buffer[40]{};StringFromGUID2(id,buffer,40);std::string value;
    for(unsigned i=1;i<37;++i){char c=static_cast<char>(buffer[i]);if(c>='A'&&c<='F')c=static_cast<char>(c-'A'+'a');value.push_back(c);}
    return value;
}

UnifiedControlOptions DefaultUnifiedControlOptions() {
    UnifiedControlOptions options;
    options.defaults={{"layoutMode","presentation"},{"contentAdaptation","auto-fit"},{"audioControlMode","manual"},{"audioMixMode","exclusive"},
        {"capacity",1},{"enabledProtocols",Json::array({"airplay","hid"})},{"profileHint","unified"}};
    options.defaults["canvasMode"]="adaptive";
    options.defaults["baseWidth"]=presentation::kDefaultCanvasWidth;
    options.defaults["baseHeight"]=presentation::kDefaultCanvasHeight;
    options.defaults["maxWidth"]=presentation::kCanvasMaxWidth;
    options.defaults["maxHeight"]=presentation::kCanvasMaxHeight;
    options.defaults["topBarTrigger"]="canvas-click";
    for(const auto* field:kTopBarVisibilityFields)options.defaults[field]=false;
    options.defaults["topBarShowLayout"]=true;
    options.defaults["startupWindowMode"]="fullscreen";
    options.startup=options.defaults;
    const Json meetingDefaults={{"presentationAutoEnter",true},{"presentationAutoTouchback",true},{"presentationMode","automatic"},{"presentationSidebar","right"},{"presentationAudioFollow",true},{"presentationFocusOnDoubleClick",true},{"presentationGridOnDoubleClick",false}};
    for(const auto& pair:meetingDefaults.items())options.defaults[pair.key()]=pair.value();
    options.startup=options.defaults;
    options.startup["profileHint"]="unified"; // This service runs in an explicitly selected Unified composition.
    options.settingsCapability={{"fields",Json::array({"layoutMode","contentAdaptation","audioControlMode","audioMixMode","capacity","enabledProtocols","profileHint","canvasMode","baseWidth","baseHeight","maxWidth","maxHeight"})},
        {"liveFields",Json::array({"layoutMode","contentAdaptation","audioControlMode","audioMixMode"})},
        {"restartOnlyFields",Json::array({"capacity","enabledProtocols","profileHint"})},{"supportsPersistence",true},
        {"capacityChoices",Json::array({1,2,4,9,16})},{"layoutModes",Json::array({"grid","presentation"})},{"contentAdaptations",Json::array({"fixed","auto-fit"})},
        {"canvasModes",Json::array({"adaptive","fixed"})},
        {"canvasMaxWidth",presentation::kCanvasMaxWidth},{"canvasMaxHeight",presentation::kCanvasMaxHeight},
        {"profileHints",Json::array({"legacy","unified"})},{"minEnabledProtocols",0}};
    options.presentationCapability={{"protocols",Json::array({"hid","airplay","webcast"})},
        {"supportsAtomicSnapshot",true},{"supportsStrictTargets",true},{"maxPresentationCapacity",16},
        {"capacityChoices",Json::array({1,2,4,9,16})},{"layoutModes",Json::array({"grid","presentation"})},{"contentAdaptations",Json::array({"fixed","auto-fit"})}};
    options.audioCapability={{"controlModes",Json::array({"automatic","manual"})},
        {"mixModes",Json::array({"exclusive","mix"})},{"supportsMasterMute",true},{"supportsPerSessionEnable",true},{"reportsEffectiveSet",true}};
    options.settingsCapability["fields"].push_back("topBarTrigger");
    options.settingsCapability["liveFields"].push_back("topBarTrigger");
    for(const auto* field:kTopBarVisibilityFields){
        options.settingsCapability["fields"].push_back(field);
        options.settingsCapability["liveFields"].push_back(field);
    }
    options.settingsCapability["fields"].push_back("startupWindowMode");
    options.settingsCapability["restartOnlyFields"].push_back("startupWindowMode");
    for(const auto* field:{"presentationAutoEnter","presentationAutoTouchback","presentationMode","presentationSidebar","presentationAudioFollow","presentationFocusOnDoubleClick","presentationGridOnDoubleClick"}){
        options.settingsCapability["fields"].push_back(field);options.settingsCapability["liveFields"].push_back(field);
    }
    for(const auto* field:{"canvasMode","baseWidth","baseHeight","maxWidth","maxHeight"})options.settingsCapability["liveFields"].push_back(field);
    return options;
}

struct UnifiedControlService::Impl {
    struct Record {Json command,operation;Clock::time_point retainedFrom;bool terminal=false;};
    UnifiedControlOptions options;
    UnifiedControlOwner owner;
    mutable std::mutex mutex;
    bool sealed=false,valid=false;
    std::uint64_t revision=0,sequence=0,settingsRevision=0,settingsSequence=0;
    std::uint64_t backendRevision=0,backendSequence=0;
    Json projection=Json::object(),configured,applied=Json::object(),activeStartup=Json::object();
    Json issues=Json::array();
    SettingsStoreObservation stored;
    std::string persistError;
    std::optional<std::uint64_t> appliedControlRevision;
    std::map<std::string,Record> records;
    std::deque<std::string> pending;
    std::optional<std::string> writing;
    std::future<SettingsSaveResult> save;

    Impl(UnifiedControlOptions o,UnifiedControlOwner callbacks):options(std::move(o)),owner(std::move(callbacks)) {
        if(options.runtimeInstanceId.empty())options.runtimeInstanceId=NewControlUuid();
        if(!Uuid(options.runtimeInstanceId))throw std::invalid_argument("invalid control epoch");
        const auto limits=LimitsJson(options.limits);
        for(const auto& item:limits.items())
            if(item.value().get<std::uint64_t>()==0)throw std::invalid_argument("zero control limit");
        if(!options.monotonicNow)options.monotonicNow=[] {return Clock::now();};
        configured=options.startup;stored=options.initialStore;
        for(const auto& key:options.settingsCapability.at("restartOnlyFields"))activeStartup[key.get<std::string>()]=configured.at(key.get<std::string>());
    }
    Clock::time_point Now()const{return options.monotonicNow();}
    void Bump(std::uint64_t& value) {
        if(value==UINT64_MAX){sealed=true;throw std::overflow_error("control counter exhausted");}++value;
    }
    std::string Key(const Json& p)const{return p.at("clientInstanceId").get<std::string>()+"/"+p.at("commandId").get<std::string>();}
    bool IsSettings(const Record& r)const{return r.command.at("method")==kSettings;}
    Json Cursor()const{return {{"controlVersion",1},{"runtimeInstanceId",options.runtimeInstanceId},
        {"revision",std::to_string(revision)},{"eventSequence",std::to_string(sequence)}};}
    bool HasWebCastBackend()const{return options.webcastBackendCapability.is_object();}
    Json BackendSnapshot(const Json& state)const {
        return {{"backendContext",{{"controlVersion",1},{"runtimeInstanceId",options.runtimeInstanceId},
            {"backendRevision",std::to_string(backendRevision)},{"backendEventSequence",std::to_string(backendSequence)}}},
            {"state",state}};
    }
    std::optional<Json> StoredValues()const {
        if(stored.state!="absent" && stored.state!="loaded" && stored.state!="saved")return std::nullopt;
        auto values=ResolvePresentationSettings(options.defaults,stored);
        for(const auto& field:options.lockedFields)
            if(values.contains(field))values[field]=options.startup.at(field);
        return values;
    }
    bool AutoTouchbackLocked()const {
        const auto preferences=projection.find("windowPreferences");
        return preferences!=projection.end()&&preferences->value("autoTouchbackLocked",false);
    }
    Json LockedFields()const {
        Json fields=options.lockedFields;
        if(AutoTouchbackLocked())for(const auto* field:{"layoutMode","presentationMode","presentationAutoEnter","presentationGridOnDoubleClick"})
            if(!Has(fields,field))fields.push_back(field);
        return fields;
    }
    Json Settings()const {
        Json restart=Json::array(),unsaved=Json::array(),unapplied=Json::array();const auto disk=StoredValues();
        const auto locked=LockedFields();
        for(const auto& item:options.settingsCapability.at("fields")) {
            const auto key=item.get<std::string>();
            if(!disk || !disk->contains(key) || disk->at(key)!=configured.at(key))unsaved.push_back(key);
            if(Has(options.settingsCapability.at("restartOnlyFields"),item)) {
                if(configured.at(key)!=activeStartup.at(key))restart.push_back(key);
            } else if(!Has(locked,item)&&(!applied.contains(key) || configured.at(key)!=applied.at(key)))unapplied.push_back(key);
        }
        Json state={{"settingsRevision",std::to_string(settingsRevision)},{"settingsEventSequence",std::to_string(settingsSequence)},
            {"configured",configured},{"applied",applied},{"activeStartup",activeStartup},{"pendingRestart",restart},
            {"persisted",disk && *disk==configured},{"unsavedFields",unsaved},{"unappliedFields",unapplied},
            {"storageState",stored.state},{"lockedFields",locked},{"applicationIssues",issues}};
        if(disk)state["persistedValues"]=*disk;
        if(stored.revision)state["storeRevision"]=std::to_string(*stored.revision);
        if(appliedControlRevision)state["appliedControlRevision"]=std::to_string(*appliedControlRevision);
        if(!persistError.empty())state["persistError"]=persistError;
        return state;
    }
    void Publish(std::vector<UnifiedControlEvent> events) {
        try {if(!events.empty() && owner.publish)(void)owner.publish(std::move(events));}catch(...){}
    }
    void PublishSettings(const Json& before) {
        auto after=Settings();after["settingsRevision"]=before.at("settingsRevision");after["settingsEventSequence"]=before.at("settingsEventSequence");
        if(before==after)return;
        Bump(settingsRevision);Bump(settingsSequence);
        const auto state=Settings();
        Publish({{"cast.presentationSettingsChanged",{{"settingsContext",{{"controlVersion",1},
            {"runtimeInstanceId",options.runtimeInstanceId},{"settingsRevision",state.at("settingsRevision")},
            {"settingsEventSequence",state.at("settingsEventSequence")}}},{"settings",state}}}});
    }
    Result WriteReceiverSettings(const Json& patch,std::optional<SettingsRestoreSource> restore,
        std::uint64_t expectedRevision) {
        std::shared_ptr<IPresentationSettingsStore> store;
        SettingsStoreObservation current;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if(sealed)return Error(Status::unavailable(),"SETTINGS_STORE_UNAVAILABLE");
            if(!options.store) {
                const auto before=Settings();
                persistError="SETTINGS_STORE_UNAVAILABLE";PublishSettings(before);
                return Error(Status::unavailable(),persistError.c_str());
            }
            if(writing)return Error(Status::busy(),"SETTINGS_STORE_BUSY");
            if(stored.revision.value_or(0)!=expectedRevision)
                return Error(Status::invalid_state(),"SETTINGS_STORE_CHANGED");
            store=options.store;
            current=stored;
        }
        auto result=restore?store->Restore(*restore,current.identity):store->SavePatch(patch,current.identity);
        std::lock_guard<std::mutex> lock(mutex);
        const auto before=Settings();
        if(result.status==SettingsSaveStatus::Unchanged && stored.state=="saved" &&
           stored.identity==result.observation.identity)result.observation.state="saved";
        stored=std::move(result.observation);
        switch(result.status) {
        case SettingsSaveStatus::ExternalChanged:
            persistError="SETTINGS_STORE_CHANGED";PublishSettings(before);
            return Error(Status::invalid_state(),persistError.c_str());
        case SettingsSaveStatus::Failed:
        case SettingsSaveStatus::Busy:
            persistError="SETTINGS_PERSIST_FAILED";PublishSettings(before);
            return Error(result.status==SettingsSaveStatus::Busy?Status::busy():Status::unavailable(),persistError.c_str());
        default:
            persistError.clear();PublishSettings(before);
            return {Status::success(),{{"persistenceStatus",result.status==SettingsSaveStatus::Stored?"stored":"unchanged"}}};
        }
    }
    void PublishGroup(std::vector<UnifiedControlEvent> events) {
        if(events.empty())return;
        if(events.size()>UINT64_MAX-sequence){sealed=true;throw std::overflow_error("event sequence exhausted");}
        const auto first=sequence+1;const auto count=events.size();
        for(std::size_t i=0;i<count;++i) {
            Bump(sequence);auto context=Cursor();context["batchId"]=std::to_string(first);
            context["partIndex"]=i;context["partCount"]=count;
            events[i].data[events[i].name=="cast.windowChanged"?"controlContext":"context"]=std::move(context);
        }
        Publish(std::move(events));
    }
    bool ValidProjection(const Json& p)const {
        try {
            for(const auto& section:kFeatureEvents)if((section.first!="airplay"||options.airplayCapability.is_object())&&!p.contains(section.first))return false;
            auto full=p;full["controlSync"]=Cursor();full["sampledAt"]=Timestamp();
            full.erase("windowPreferences"); // Private owner observation, reported through P1 only.
            if(HasWebCastBackend()) {
                if(!p.contains("webcastBackend"))return false;
                full["webcastBackend"]=BackendSnapshot(p.at("webcastBackend"));
                if(!ValidateWebCastBackendSnapshot(full.at("webcastBackend")))return false;
            } else if(p.contains("webcastBackend"))return false;
            if(!full.contains("receiver"))return false;
            if(!axent::control::validate_payload("cast.getStatus",axent::control::PayloadRole::Response,full))return false;
            std::set<std::string> sessions;
            std::map<std::string,std::string> receivers;
            for(const auto& item:p.at("receivers"))if(!receivers.emplace(item.at("receiverId").template get<std::string>(),item.at("protocol").template get<std::string>()).second)return false;
            for(const auto& item:p.at("sessions")) {
                if(!sessions.insert(item.at("session").dump()).second)return false;
                const auto receiver=receivers.find(item.at("receiverId").template get<std::string>());
                if(receiver==receivers.end() || receiver->second!=item.at("protocol"))return false;
            }
            std::set<std::uint32_t> slots;
            for(const auto& slot:p.at("presentation").at("slots")) {
                if(!slots.insert(slot.at("slotId").get<std::uint32_t>()).second)return false;
                if(slot.at("occupied").get<bool>()) {
                    const auto& target=slot.at("target");
                    if(!sessions.count(target.at("session").dump()) || target.at("slotId")!=slot.at("slotId") ||
                        target.at("bindingGeneration")!=slot.at("bindingGeneration") ||
                        target.at("lifecycleGeneration")!=p.at("presentation").at("lifecycleGeneration"))return false;
                } else if(slot.contains("target"))return false;
            }
            for(const auto* field:{"enabledSessions","effectiveAudioSessions"}) {
                std::set<std::string> unique;
                for(const auto& ref:p.at("audioPolicy").at(field))
                    if(!sessions.count(ref.dump()) || !unique.insert(ref.dump()).second)return false;
            }
            const auto& pres=p.at("presentation");
            if(pres.at("validationAvailable").get<bool>()!=pres.contains("validatedCapacity"))return false;
            return full.dump().size()<=options.limits.maxSnapshotBytes;
        } catch(...) {return false;}
    }
    void CommitProjection(Json next,bool forceCommit=false) {
        if(!ValidProjection(next)){valid=false;return;}
        const bool backendChanged=HasWebCastBackend() && (!projection.contains("webcastBackend") ||
            projection.at("webcastBackend")!=next.at("webcastBackend"));
        std::vector<UnifiedControlEvent> changed;
        for(const auto& section:kFeatureEvents)if(next.contains(section.first)&&(!valid || !projection.contains(section.first) || projection.at(section.first)!=next.at(section.first))) {
            if(section.first=="window")changed.push_back({section.second,{{"changedFields",Json::array({"state"})},{"state",next.at("window")}}});
            else changed.push_back({section.second,{{section.first,next.at(section.first)}}});
        }
        if(!changed.empty() || forceCommit)Bump(revision);
        projection=std::move(next);valid=true;
        PublishGroup(std::move(changed));
        if(backendChanged) {
            Bump(backendRevision);Bump(backendSequence);
            Publish({{"cast.webcastBackendChanged",BackendSnapshot(projection.at("webcastBackend"))}});
        }
    }
    void RefreshApplied() {
        if(!valid)return;
        const auto layout=projection.at("presentation").at("layoutMode");
        // Gestures, admissions/departures and explicit focus commands change
        // the same layout truth. Do not overwrite a failed, unapplied intent.
        if(!AutoTouchbackLocked()&&(!applied.contains("layoutMode") || configured.at("layoutMode")==applied.at("layoutMode")))configured["layoutMode"]=layout;
        applied["layoutMode"]=layout;
        applied["contentAdaptation"]=projection.at("presentation").at("contentAdaptation");
        for(const auto* field:{"canvasMode","baseWidth","baseHeight","maxWidth","maxHeight"})
            if(projection.at("presentation").contains(field))applied[field]=projection.at("presentation").at(field);
        applied["audioControlMode"]=projection.at("audioPolicy").at("controlMode");
        applied["audioMixMode"]=projection.at("audioPolicy").at("mixMode");
        if(projection.at("presentation").contains("meeting")){
            const auto& m=projection.at("presentation").at("meeting");
            applied["presentationAutoTouchback"]=m.value("autoTouchback",true);
            for(const auto& pair:std::map<std::string,std::string>{{"presentationAutoEnter","autoEnter"},{"presentationMode","mode"},{"presentationSidebar","sidebar"},{"presentationAudioFollow","audioFollow"},{"presentationFocusOnDoubleClick","focusOnDoubleClick"},{"presentationGridOnDoubleClick","gridOnDoubleClick"}})
                applied[pair.first]=(pair.second=="focusOnDoubleClick"||pair.second=="autoEnter")?Json(m.value(pair.second,true)):pair.second=="gridOnDoubleClick"?Json(m.value(pair.second,false)):m.at(pair.second);
        }
        applied["capacity"]=projection.at("presentation").at("appliedCapacity");
        applied["enabledProtocols"]=activeStartup.at("enabledProtocols");
        applied["profileHint"]=activeStartup.at("profileHint");
        const auto windowPreferences=projection.find("windowPreferences");
        const auto observeWindowPreference=[&](const char* field){
            if(windowPreferences!=projection.end()&&windowPreferences->contains(field))
                applied[field]=windowPreferences->at(field);
            else
                applied.erase(field);
        };
        for(const auto* field:kTopBarVisibilityFields)observeWindowPreference(field);
        observeWindowPreference("topBarTrigger");
        observeWindowPreference("startupWindowMode");
        issues.erase(std::remove_if(issues.begin(),issues.end(),[](const auto& issue){
            return issue.at("field")=="capacity";
        }),issues.end());
        if(applied.at("capacity")!=activeStartup.at("capacity"))issues.push_back({{"field","capacity"},
            {"kind",projection.at("presentation").value("validationAvailable",false)?"limitedByValidation":"unknown"}});
    }
    void Prune() {
        const auto now=Now();
        for(auto i=records.begin();i!=records.end();) {
            if(i->second.terminal && now-i->second.retainedFrom>=std::chrono::milliseconds(options.limits.replayWindowMs))i=records.erase(i);
            else ++i;
        }
    }
    Json Capabilities()const {
        Json result= {{"supportedControlVersions",Json::array({1})},{"runtimeInstanceId",options.runtimeInstanceId},
            {"methods",Json::array({"cast.getControlCapabilities","cast.stopPresentation","cast.setSessionAudioEnabled",
                "cast.getControlOperation",kSettings,"cast.getStatus"})},
            {"events",Json::array({"cast.receiversChanged","cast.sessionsChanged","cast.presentationChanged",
                "cast.audioPolicyChanged","cast.controlOperationChanged","cast.windowChanged","cast.presentationSettingsChanged"})},
            {"statusSections",Json::array({"controlSync","receivers","sessions","presentation","audioPolicy","window","presentationSettings"})},
            {"presentation",options.presentationCapability},{"audioPolicy",options.audioCapability},
            {"operations",{{"supportsQuery",true},{"supportsDedup",true},{"limits",LimitsJson(options.limits)}}},
            {"presentationSettings",options.settingsCapability}};
        if(Has(options.settingsCapability.at("fields"),"layoutMode")){
            result["meetingPresentation"]={{"modes",Json::array({"manual","automatic"})},{"sidebars",Json::array({"left","right"})},
                {"mainSharePermille",840},{"supportsAudioFollow",true},{"supportsPaging",true},{"supportsFocusView",true}};
            result["methods"].push_back("cast.setPresentationFocus");
        }
        if(HasWebCastBackend()) {
            result["webcastBackend"]=options.webcastBackendCapability;
            result["methods"].push_back("cast.getWebCastBackendState");
            result["events"].push_back("cast.webcastBackendChanged");
            result["statusSections"].push_back("webcastBackend");
        }
        if(options.airplayCapability.is_object()){
            result["airplayControl"]=options.airplayCapability;result["events"].push_back("cast.airplayChanged");result["statusSections"].push_back("airplay");
        }
        for(const auto& method:options.legacyMethods)result["methods"].push_back(method);
        if(owner.touchback){
            for(const auto* name:{"cast.getInputMode","cast.setInputMode","cast.getTouchbackMaster","cast.setTouchbackMaster"})result["methods"].push_back(name);
            result["events"].push_back("cast.touchbackMasterChanged");
        }
        if(options.touchbackCapability.is_object()){
            result["touchback"]=options.touchbackCapability;
            for(const auto* method:{"cast.getTouchbackState","cast.setTouchbackEnabled"})result["methods"].push_back(method);
            if(options.supportsTouchbackResolutionPreference)result["methods"].push_back("cast.setTouchbackResolutionPreference");
            result["events"].push_back("cast.touchbackChanged");result["statusSections"].push_back("touchback");
        }
        return result;
    }
    Result Snapshot(const Json& params)const {
        if(!valid || sealed)return Error(Status::unavailable(),"SNAPSHOT_UNAVAILABLE");
        if(params.contains("controlVersion") && params["controlVersion"]!=1)return Error(Status::not_supported(),"CONTROL_VERSION_UNSUPPORTED");
        Json result=Known(projection,{"receiver","window"});result["sampledAt"]=Timestamp();
        const auto include=params.value("include",Json::array());
        if(!include.is_array())return Error(Status::invalid_argument(),"INVALID_INCLUDE");
        bool p0=false,p1=false,backend=false,newSection=false;
        for(const auto& section:include) {
            if(!section.is_string())return Error(Status::invalid_argument(),"INVALID_INCLUDE");
            if(section=="unifiedControl")p0=true;
            if(section=="presentationSettings")p1=true;
            if(section=="webcastBackend")backend=true;
            if(section=="controlSync" || section=="receivers" || section=="sessions" || section=="presentation" || section=="audioPolicy" || section=="airplay")newSection=true;
        }
        const bool versioned=params.contains("controlVersion");
        if((p0 || p1 || backend || newSection) && !versioned)return Error(Status::not_supported(),"CONTROL_VERSION_REQUIRED");
        if(versioned) {
            for(const auto& section:include) {
                const auto name=section.get<std::string>();
                if(name=="webcastBackend" && !HasWebCastBackend())return Error(Status::not_supported(),"STATUS_SECTION_UNSUPPORTED");
                if(name=="airplay" && !options.airplayCapability.is_object())return Error(Status::not_supported(),"STATUS_SECTION_UNSUPPORTED");
                if(name!="touchback" && name!="webcastBackend" && name!="unifiedControl" && name!="presentationSettings" && name!="controlSync" &&
                    name!="receiver" && name!="sampledAt" && !kFeatureEvents.count(name))
                    return Error(Status::not_supported(),"STATUS_SECTION_UNSUPPORTED");
            }
            result["controlSync"]=Cursor();
            for(const auto& section:kFeatureEvents)if((p0 || Has(include,section.first))&&projection.contains(section.first))result[section.first]=projection.at(section.first);
            if(p1)result["presentationSettings"]=Settings();
            if(backend)result["webcastBackend"]=BackendSnapshot(projection.at("webcastBackend"));
            if((p0||Has(include,"touchback"))&&projection.contains("touchback"))result["touchback"]=projection.at("touchback");
        }
        if(result.dump().size()>options.limits.maxSnapshotBytes)return Error(Status::unavailable(),"SNAPSHOT_LIMIT");
        return {Status::success(),std::move(result)};
    }
    std::optional<Result> CheckSetting(const Json& command,bool checkRevision)const {
        const auto& patch=command.at("patch");
        if(!patch.is_object() || patch.size()!=1)return Error(Status::invalid_argument(),"SETTINGS_PATCH_INVALID");
        const auto field=patch.begin().key();const auto& value=patch.begin().value();
        static const std::set<std::string> keys={"layoutMode","contentAdaptation","audioControlMode","audioMixMode","capacity","enabledProtocols","profileHint","presentationAutoEnter","presentationAutoTouchback","presentationMode","presentationSidebar","presentationAudioFollow","presentationFocusOnDoubleClick","presentationGridOnDoubleClick","canvasMode","baseWidth","baseHeight","maxWidth","maxHeight",
            "topBarTrigger","startupWindowMode"};
        if(!keys.count(field)&&!IsTopBarVisibilityField(field))return Error(Status::invalid_argument(),"SETTINGS_PATCH_INVALID");
        if(!Has(options.settingsCapability.at("fields"),field))return Error(Status::not_supported(),"SETTINGS_FIELD_UNSUPPORTED");
        if(Has(LockedFields(),field))return Error(Status::invalid_state(),"SETTINGS_LOCKED");
        if(checkRevision && command.at("expectedSettingsRevision")!=std::to_string(settingsRevision))
            return Error(Status::invalid_state(),"SETTINGS_REVISION_CONFLICT");
        if(command.at("persist").get<bool>() && (!options.store || !options.settingsCapability.value("supportsPersistence",false)))
            return Error(Status::not_supported(),"SETTINGS_PERSIST_UNSUPPORTED");
        if(field=="layoutMode"&&value=="presentation"&&std::none_of(projection.at("sessions").begin(),projection.at("sessions").end(),[](const auto& s){return s.at("presentationEligibility")=="presented";}))
            return Error(Status::invalid_state(),"LAYOUT_REQUIRES_PRESENTED_SOURCE");
        const auto range=Status::from_protocol_code(0x000B);
        if(field.rfind("presentation",0)==0||field.rfind("topBar",0)==0||field=="startupWindowMode"){
            if(!IsPresentationSettingValue(field,value))return Error(Status::invalid_argument(),"SETTINGS_PATCH_INVALID");
        }
        else if(field=="capacity") {if(!Has(options.settingsCapability.at("capacityChoices"),value))return Error(range,"SETTINGS_OUT_OF_RANGE");}
        else if(field=="canvasMode") {if(!Has(options.settingsCapability.at("canvasModes"),value))return Error(Status::not_supported(),"SETTINGS_MODE_UNSUPPORTED");}
        else if(presentation::CanvasDimensionLimit(field)) {if(!IsPresentationSettingValue(field,value))return Error(range,"SETTINGS_OUT_OF_RANGE");}
        else if(field=="enabledProtocols") {
            std::set<std::string> seen;
            for(const auto& item:value)if(!item.is_string() || !seen.insert(item.get<std::string>()).second)
                return Error(Status::invalid_argument(),"SETTINGS_PATCH_INVALID");
            for(const auto& item:value)if(!Has(options.presentationCapability.at("protocols"),item))return Error(range,"SETTINGS_OUT_OF_RANGE");
            if(value.size()<options.settingsCapability.at("minEnabledProtocols").get<std::size_t>())return Error(range,"SETTINGS_OUT_OF_RANGE");
        } else {
            const auto choices=field=="layoutMode"?options.settingsCapability.at("layoutModes"):
                field=="contentAdaptation"?options.settingsCapability.at("contentAdaptations"):
                field=="profileHint"?options.settingsCapability.at("profileHints"):
                options.audioCapability.at(field=="audioControlMode"?"controlModes":"mixModes");
            if(!Has(choices,value))return Error(Status::not_supported(),"SETTINGS_MODE_UNSUPPORTED");
        }
        return std::nullopt;
    }
    Result Call(const std::string& method,const Json& params) {
        std::unique_lock<std::mutex> lock(mutex);
        if(sealed)return Error(Status::unavailable(),"CONTROL_STOPPED");
        if(!params.is_object())return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
        try {
            if(params.dump().size()>options.limits.maxRequestBytes)return Error(Status::busy(),"REQUEST_LIMIT");
            if(method=="cast.getControlCapabilities")return {Status::success(),Capabilities()};
            if(method=="cast.getTouchbackMaster"||method=="cast.setTouchbackMaster"||method=="cast.getInputMode"||method=="cast.setInputMode"||method=="cast.getTouchbackState"||method=="cast.setTouchbackEnabled"||method=="cast.setTouchbackResolutionPreference"){
                if(method=="cast.setTouchbackResolutionPreference"&&!options.supportsTouchbackResolutionPreference)return Error(Status::not_supported(),"TOUCHBACK_OPTION_UNSUPPORTED");
                auto handler=owner.touchback;lock.unlock();
                return handler?handler(method,params):Error(Status::unavailable(),"TOUCHBACK_UNAVAILABLE");
            }
            if(method=="cast.getStatus") {
                if(!axent::control::validate_payload(method,axent::control::PayloadRole::Request,params))return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
                return Snapshot(params);
            }
            if(method=="cast.getWebCastBackendState") {
                if(!HasWebCastBackend())return Error(Status::not_supported(),"METHOD_UNSUPPORTED");
                if(!axent::control::validate_payload(method,axent::control::PayloadRole::Request,params))return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
                if(params.at("controlVersion")!=1)return Error(Status::not_supported(),"CONTROL_VERSION_UNSUPPORTED");
                if(!valid)return Error(Status::unavailable(),"SNAPSHOT_UNAVAILABLE");
                return {Status::success(),BackendSnapshot(projection.at("webcastBackend"))};
            }
            if(!axent::control::validate_payload(method,axent::control::PayloadRole::Request,params))
                return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
            if(params.at("controlVersion")!=1)return Error(Status::not_supported(),"CONTROL_VERSION_UNSUPPORTED");
            if(!Uuid(params.at("runtimeInstanceId")) || !Uuid(params.at("clientInstanceId")) || !Uuid(params.at("commandId")))
                return Error(Status::invalid_argument(),"INVALID_IDENTITY");
            if(params.at("runtimeInstanceId")!=options.runtimeInstanceId)return Error(Status::invalid_state(),"STALE_RUNTIME");
            Prune();const auto key=Key(params);
            const auto old=records.find(key);
            if(method=="cast.getControlOperation")return old==records.end()?Error(Status::not_found(),"UNKNOWN_OUTCOME"):Result{Status::success(),old->second.operation};
            if(method!="cast.stopPresentation" && method!="cast.setSessionAudioEnabled" && method!="cast.setPresentationFocus" && method!=kSettings)
                return Error(Status::not_supported(),"METHOD_UNSUPPORTED");
            const auto command=Canonical(method,params);
            if(old!=records.end())return old->second.command==command?Result{Status::success(),old->second.operation}:Error(Status::invalid_argument(),"COMMAND_ID_CONFLICT");
            if(method=="cast.setPresentationFocus"){
                if(!Has(options.settingsCapability.at("fields"),"layoutMode"))return Error(Status::not_supported(),"METHOD_UNSUPPORTED");
                if(command.contains("sidebarPage")&&command.at("display")!="sidebar")return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
            }
            if(method==kSettings) {
                if(auto error=CheckSetting(command,false))return *error;
            } else {
                const auto& id=params.at("target").at("session").at("id");
                bool found=false;
                if(valid)for(const auto& session:projection.at("sessions"))if(session.at("session").at("id")==id)found=true;
                if(!found)return Error(Status::invalid_state(),"STALE_TARGET");
            }
            std::size_t total=0,client=0;
            for(const auto& item:records)if(!item.second.terminal){++total;if(item.second.operation.at("clientInstanceId")==params.at("clientInstanceId"))++client;}
            if(total>=options.limits.maxPendingOperations || client>=options.limits.maxPendingPerClient || records.size()>=options.limits.maxRetainedResults)
                return Error(Status::busy(),"CONTROL_BACKPRESSURE");
            Json operation={{"operationId",NewControlUuid()},{"runtimeInstanceId",options.runtimeInstanceId},
                {"clientInstanceId",params.at("clientInstanceId")},{"commandId",params.at("commandId")},
                {"kind",method.substr(5)},{"state","queued"},{"submittedAt",Timestamp()}};
            if(method==kSettings)operation["settingsResult"]={{"field",command.at("patch").begin().key()},
                {"settingsRevision",std::to_string(settingsRevision)},{"configurationStatus","notCommitted"},
                {"applicationStatus","notAttempted"},{"persistenceStatus",command.at("persist").get<bool>()?"pending":"notRequested"}};
            else operation["target"]=command.at("target");
            records.emplace(key,Record{command,operation,Now(),false});pending.push_back(key);
            if(method!=kSettings)PublishGroup({{"cast.controlOperationChanged",{{"operation",operation}}}});
            return {Status::success(),std::move(operation)};
        } catch(...) {return Error(Status::invalid_argument(),"INVALID_ARGUMENT");}
    }
    void Terminal(Record& record,const char* state,Status status,const std::string& reason) {
        record.operation["state"]=state;record.operation["completedAt"]=Timestamp();
        record.operation["statusCode"]=status.code;record.operation["outcomeReason"]=reason;record.terminal=true;
        record.retainedFrom=Now(); // Minimum query/replay window after completion, also for slow owner/store operations.
        if(IsSettings(record))record.operation["settingsResult"]["settingsRevision"]=std::to_string(settingsRevision);
        else PublishGroup({{"cast.controlOperationChanged",{{"operation",record.operation}}}});
    }
    void FinishSetting(const std::string& key,std::optional<SettingsSaveResult> saved) {
        Json command;std::string field;Json value,before;bool live=false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto& record=records.at(key);if(sealed)return;
            command=record.command;field=command.at("patch").begin().key();value=command.at("patch").begin().value();before=Settings();
            if(saved) {
                auto& details=record.operation["settingsResult"];
                if(saved->status==SettingsSaveStatus::ExternalChanged) {
                    details["persistenceStatus"]="notRequested";
                    stored=saved->observation;PublishSettings(before);
                    Terminal(record,"rejected",Status::invalid_state(),"SETTINGS_STORE_CHANGED");return;
                }
                if(saved->status==SettingsSaveStatus::Failed || saved->status==SettingsSaveStatus::Busy) {
                    stored=saved->observation;
                    persistError="SETTINGS_PERSIST_FAILED";details["persistenceStatus"]="failed";PublishSettings(before);
                    Terminal(record,"failed",saved->status==SettingsSaveStatus::Busy?Status::busy():Status::internal_error(),persistError);return;
                }
                const bool sameSaved=saved->status==SettingsSaveStatus::Unchanged && stored.state=="saved" &&
                    stored.identity==saved->observation.identity;
                stored=saved->observation;if(sameSaved)stored.state="saved";persistError.clear();
                details["persistenceStatus"]=saved->status==SettingsSaveStatus::Stored?"stored":"unchanged";
            }
            auto& details=record.operation["settingsResult"];
            details["configurationStatus"]=configured.at(field)==value?"unchanged":"committed";
            configured[field]=value;live=Has(options.settingsCapability.at("liveFields"),field);
            if(!live) {
                const bool pendingRestart=configured.at(field)!=activeStartup.at(field);
                details["applicationStatus"]=pendingRestart?"pendingRestart":"unchanged";
                PublishSettings(before);Terminal(record,"applied",Status::success(),pendingRestart?"SETTINGS_PENDING_RESTART":
                    command.at("persist").get<bool>()?"SETTINGS_SAVED":"SETTINGS_ACCEPTED");return;
            }
            if(applied.contains(field) && applied.at(field)==value) {
                issues.erase(std::remove_if(issues.begin(),issues.end(),[&](const auto& issue){
                    return issue.at("field")==field && issue.at("kind")=="liveApplyFailed";
                }),issues.end());
                details["applicationStatus"]="unchanged";PublishSettings(before);
                Terminal(record,"applied",Status::success(),command.at("persist").get<bool>()?"SETTINGS_SAVED":"SETTINGS_ACCEPTED");return;
            }
            // Configured/durable adoption is a distinct, versioned host commit
            // before calling an owner outside this mutex. Concurrent snapshots
            // can truthfully report unappliedFields, never a new value with an
            // old settings barrier. The later policy observation is another commit.
            PublishSettings(before);details["settingsRevision"]=std::to_string(settingsRevision);before=Settings();
        }
        UnifiedOwnerResult result;
        try {if(owner.applySetting)result=owner.applySetting(field,value);}catch(...){result.status=Status::internal_error();}
        Json next;try{if(owner.capture)next=owner.capture();}catch(...){}
        std::lock_guard<std::mutex> lock(mutex);if(sealed)return;
        auto& record=records.at(key);
        const auto previousRevision=revision;CommitProjection(std::move(next),result.committed);RefreshApplied();
        auto& details=record.operation["settingsResult"];
        const bool adopted=result.accepted && applied.contains(field) && applied.at(field)==value;
        details["applicationStatus"]=adopted?"applied":"failed";
        issues.erase(std::remove_if(issues.begin(),issues.end(),[&](const auto& issue){return issue.at("field")==field;}),issues.end());
        const auto failure=result.status.ok()?Status::unavailable():result.status;
        if(!adopted)issues.push_back({{"field",field},{"kind","liveApplyFailed"},{"reason","SETTINGS_LIVE_APPLY_FAILED"},{"statusCode",failure.code}});
        if(result.committed) {
            record.operation["appliedRevision"]=std::to_string(revision);appliedControlRevision=revision;
            details["appliedControlRevision"]=std::to_string(revision);
        }
        PublishSettings(before);
        Terminal(record,adopted?"applied":"failed",adopted?Status::success():failure,adopted?"SETTINGS_ACCEPTED":"SETTINGS_LIVE_APPLY_FAILED");
    }
    void Poll() {
        Json observed;try{if(owner.capture)observed=owner.capture();}catch(...){}
        {
            std::lock_guard<std::mutex> lock(mutex);if(sealed)return;
            const auto before=Settings();const auto priorApplied=applied;
            CommitProjection(std::move(observed));RefreshApplied();
            if(applied!=priorApplied)appliedControlRevision=revision;
            PublishSettings(before);
        }
        if(writing && save.valid() && save.wait_for(std::chrono::milliseconds(0))==std::future_status::ready) {
            auto key=*writing;SettingsSaveResult result;
            try{result=save.get();}catch(...){result.status=SettingsSaveStatus::Failed;}
            writing.reset();FinishSetting(key,std::move(result));
        }
        std::string key;Json command;
        {
            std::lock_guard<std::mutex> lock(mutex);if(sealed)return;Prune();
            auto found=std::find_if(pending.begin(),pending.end(),[&](const auto& id){return !writing || !IsSettings(records.at(id));});
            if(found==pending.end())return;key=*found;pending.erase(found);auto& record=records.at(key);command=record.command;
            if(IsSettings(record)) {
                if(auto error=CheckSetting(command,true)) {
                    record.operation["settingsResult"]["persistenceStatus"]="notRequested";
                    Terminal(record,"rejected",error->status,error->body.at("reason"));return;
                }
                if(command.at("persist").get<bool>()) {
                    const auto field=command.at("patch").begin().key();const auto value=command.at("patch").begin().value();
                    const auto identity=stored.identity;const auto store=options.store;
                    writing=key;save=std::async(std::launch::async,[store,field,value,identity]{return store->Save(field,value,identity);});return;
                }
            }
        }
        if(command.at("method")==kSettings){FinishSetting(key,std::nullopt);return;}
        UnifiedOwnerResult result;
        try {if(command.at("method")=="cast.setPresentationFocus"){if(owner.mutateFocus)result=owner.mutateFocus(command);}
            else if(owner.mutatePresentation)result=owner.mutatePresentation(command.at("target"),
            command.at("method")=="cast.stopPresentation",command.value("enabled",false));}catch(...){result.status=Status::internal_error();}
        Json next;try{if(owner.capture)next=owner.capture();}catch(...){}
        std::lock_guard<std::mutex> lock(mutex);if(sealed)return;
        const auto before=Settings();CommitProjection(std::move(next),result.committed);RefreshApplied();PublishSettings(before);
        auto& record=records.at(key);
        if(result.committed)record.operation["appliedRevision"]=std::to_string(revision);
        if(command.at("method")=="cast.stopPresentation")record.operation["ownerCleanup"]=result.cleanup;
        Terminal(record,result.accepted?"applied":result.committed?"failed":"rejected",
            result.accepted?Status::success():result.status,result.reason);
    }
    void Shutdown() {
        {std::lock_guard<std::mutex> lock(mutex);sealed=true;pending.clear();}
        // The worker captures store/value only. Joining outside the projection
        // mutex prevents callbacks from publishing or applying into a new epoch.
        if(save.valid())save.wait();writing.reset();
    }
};

UnifiedControlService::UnifiedControlService(UnifiedControlOptions o,UnifiedControlOwner owner):impl_(std::make_unique<Impl>(std::move(o),std::move(owner))){}
UnifiedControlService::~UnifiedControlService(){Shutdown();}
Result UnifiedControlService::Call(const std::string& method,const Json& params){return impl_->Call(method,params);}
void UnifiedControlService::Poll(){impl_->Poll();}
void UnifiedControlService::Shutdown(){impl_->Shutdown();}
std::string UnifiedControlService::RuntimeInstanceId()const{return impl_->options.runtimeInstanceId;}
SettingsStoreObservation UnifiedControlService::StoredSettings()const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->stored;
}
Result UnifiedControlService::WriteReceiverSettings(const Json& patch,std::optional<SettingsRestoreSource> restore,
    std::uint64_t expectedStoreRevision) {
    return impl_->WriteReceiverSettings(patch,restore,expectedStoreRevision);
}
Json ResolvePresentationSettings(const Json& defaults,const SettingsStoreObservation& stored,const Json& startupOverrides,bool internalDebug) {
    auto values=defaults;
    for(const auto& [field,value]:stored.overrides.items())
        if(values.contains(field))values[field]=value;
    // The explicit legacy flag enables the same button for this process only.
    if(internalDebug)values["topBarShowDebug"]=true;
    for(const auto& [field,value]:startupOverrides.items()) {
        if(!values.contains(field) || !IsPresentationSettingValue(field,value))
            throw std::invalid_argument("invalid startup setting");
        values[field]=value;
    }
    if (values.contains("baseWidth") && values.contains("baseHeight") &&
        values.contains("maxWidth") && values.contains("maxHeight")) {
        const bool inheritWidth = !stored.overrides.contains("baseWidth") && !startupOverrides.contains("baseWidth");
        const bool inheritHeight = !stored.overrides.contains("baseHeight") && !startupOverrides.contains("baseHeight");
        const auto width = values.at("baseWidth").get<std::uint32_t>();
        const auto height = values.at("baseHeight").get<std::uint32_t>();
        const auto boundedWidth = std::min(width, values.at("maxWidth").get<std::uint32_t>());
        const auto boundedHeight = std::min(height, values.at("maxHeight").get<std::uint32_t>());
        if (inheritWidth && inheritHeight && width && height) {
            // Keep the inherited aspect ratio when a saved cap limits one axis.
            values["baseWidth"] = std::min<std::uint64_t>(boundedWidth,
                std::max<std::uint64_t>(1, std::uint64_t(width) * boundedHeight / height));
            values["baseHeight"] = std::min<std::uint64_t>(boundedHeight,
                std::max<std::uint64_t>(1, std::uint64_t(height) * boundedWidth / width));
        } else {
            if (inheritWidth) values["baseWidth"] = boundedWidth;
            if (inheritHeight) values["baseHeight"] = boundedHeight;
        }
    }
    if(values.contains("enabledProtocols"))std::sort(values["enabledProtocols"].begin(),values["enabledProtocols"].end());
    return values;
}
} // namespace nearcast::control
