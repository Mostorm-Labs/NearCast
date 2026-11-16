#include "control/TouchbackControl.h"
#include <algorithm>
#include <cmath>
#include <set>

namespace nearcast::control {
namespace {
using Json=nlohmann::json;
using Result=axent::control::ControlResult;
using Status=axent::control::ControlStatus;
std::string Key(const Json& target){return target.dump();}
Result Error(Status status,const char* reason){return {status,{{"reason",reason}}};}
Json Changes(const Json& before,const Json& after){
    std::set<std::string> fields;for(const auto& item:before.items())fields.insert(item.key());for(const auto& item:after.items())fields.insert(item.key());
    Json result=Json::array();for(const auto& field:fields)if(before.value(field,Json())!=after.value(field,Json()))result.push_back(field);return result;
}
Json Retired(Json state,const Json& target,std::uint64_t revision){
    state["target"]=target;state["receiverOptIn"]=false;state["controllerRequested"]=false;state["effectiveEnabled"]=false;
    state["acceptedInputTypes"]=Json::array();state["lifecycleState"]="inactive";state["diagnosticReason"]="TARGET_RETIRED";
    state["revision"]=std::to_string(revision);state.erase("streamId");state.erase("format");return state;
}
bool StreamId(const Json& state){const auto value=state.find("streamId");return value!=state.end()&&value->is_number_integer()&&value->get<std::int64_t>()>0&&value->get<std::uint64_t>()<=0xffffffffULL;}
}
void TouchbackControl::RetainTargets(const Json& targets){
    std::set<std::string> retained;for(const auto& target:targets)retained.insert(Key(target));
    for(auto it=states_.begin();it!=states_.end();){
        if(retained.count(it->first)){++it;continue;}
        const auto terminal=Retired(it->second,it->second.at("target"),++revisions_[it->first]);
        if(changed)changed({{"state",terminal},{"changedFields",Changes(it->second,terminal)},{"accepted",true}});
        revisions_.erase(it->first);it=states_.erase(it);
    }
    for(auto it=revisions_.begin();it!=revisions_.end();)if(!retained.count(it->first))it=revisions_.erase(it);else ++it;
}
void TouchbackControl::ModeChanged(const Json& target){
    auto state=State(target);state["revision"]=std::to_string(++revisions_[Key(target)]);states_[Key(target)]=state;
    if(changed)changed({{"state",state},{"changedFields",Json::array({"revision"})},{"accepted",true}});
}
void TouchbackControl::Refresh(const Json& target){
    auto state=State(target);const auto key=Key(target);const auto previous=states_.find(key);
    if(previous==states_.end()){states_[key]=std::move(state);return;}
    if(Changes(previous->second,state).empty())return;
    state["revision"]=std::to_string(++revisions_[key]);const auto fields=Changes(previous->second,state);states_[key]=state;
    if(changed)changed({{"state",state},{"changedFields",fields},{"accepted",true}});
}
Json TouchbackControl::ProjectState(const Json& observation){
    Json state=Json::object();
    for(const auto* name:{"target","receiverOptIn","controllerRequested","effectiveEnabled","resolutionPreference",
            "canvasRevision","geometryRevision","revision","diagnosticReason","resolutionState"})
        if(observation.contains(name))state[name]=observation.at(name);
    auto phase=observation.value("lifecycleState",std::string("inactive"));
    if(phase!="inactive"&&phase!="opening"&&phase!="active"&&phase!="closing"&&phase!="faulted"&&phase!="cleanup_blocked")phase="faulted";
    state["acceptedInputTypes"]=Json::array();state["lifecycleState"]=phase;state["effectiveEnabled"]=false;
    if(phase=="closing"||phase=="faulted"||phase=="cleanup_blocked"){
        const auto reason=observation.find("ownerDiagnosticReason");
        if(reason!=observation.end()&&reason->is_string()&&!reason->get_ref<const std::string&>().empty())state["diagnosticReason"]=reason->get<std::string>().substr(0,256);
    }
    const auto format=observation.find("format");const bool typed=format!=observation.end()&&format->is_string()&&*format=="input-sample-v1";
    const bool stream=StreamId(observation);
    if(stream&&phase!="inactive"&&phase!="opening"){state["streamId"]=observation.at("streamId");if(typed)state["format"]="input-sample-v1";}
    if(phase=="active"){
        const auto types=observation.value("acceptedInputTypes",Json::array());
        const bool valid=types.is_array()&&!types.empty()&&types.size()<=2&&
            std::all_of(types.begin(),types.end(),[](const auto& value){return value.is_string()&&(value=="touch"||value=="mouse");})&&
            (types.size()!=2||types[0]!=types[1]);
        const bool paused=observation.value("diagnosticReason",std::string{})=="INPUT_WINDOW_INACTIVE";
        if(typed&&stream&&valid&&(observation.value("effectiveEnabled",false)||paused)&&observation.value("receiverOptIn",false)&&observation.value("controllerRequested",false)){
            state["effectiveEnabled"]=observation.value("effectiveEnabled",false);state["acceptedInputTypes"]=types;
        }else{state["lifecycleState"]="faulted";state["diagnosticReason"]="INVALID_TYPED_INPUT_CONTEXT";}
    }
    return state;
}
Json TouchbackControl::State(const Json& target){
    if(observe)if(auto observed=observe(target)){
        auto state=ProjectState(*observed);state["revision"]=std::to_string(revisions_[Key(target)]);return state;
    }
    const auto previous=states_.find(Key(target));
    Json state=previous!=states_.end()?previous->second:Json{{"resolutionPreference","inherit"},{"canvasRevision","0"},{"geometryRevision","0"}};
    return Retired(std::move(state),target,revisions_[Key(target)]);
}
Json TouchbackControl::Snapshot(const Json& targets){
    Json result=Json::array();if(!targets.is_array())return result;
    for(const auto& target:targets)if(target.is_object())result.push_back(State(target));return result;
}
TouchbackControl::Result TouchbackControl::ModeCall(const std::string& method,const Json& params){
    const bool write=method=="cast.setInputMode";
    if(!write&&method!="cast.getInputMode")return Error(Status::not_supported(),"METHOD_UNSUPPORTED");
    if(!axent::control::validate_payload(method,axent::control::PayloadRole::Request,params))return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
    if(write&&params.at("controlVersion")!=1)return Error(Status::not_supported(),"CONTROL_VERSION_UNSUPPORTED");
    if(write&&(runtimeInstanceId.empty()||params.at("runtimeInstanceId")!=runtimeInstanceId))return Error(Status::invalid_state(),"STALE_RUNTIME");
    const auto target=params.at("target");const auto observed=observe?observe(target):std::nullopt;
    if(!observed||observed->value("target",Json())!=target)return Error(Status::invalid_state(),"STALE_TARGET");
    if(!observeMode)return Error(Status::not_supported(),"INPUT_MODE_UNAVAILABLE");
    if(!write){const auto state=observeMode(target);return state?Result{Status::success(),*state}:Error(Status::invalid_state(),"STALE_TARGET");}
    if((!params.contains("inputMode")&&!params.contains("gestureSettings"))||params.at("commandId").get_ref<const std::string&>().empty())return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
    Json options={{"target",target},{"commandId",params.at("commandId")},{"controlVersion",params.at("controlVersion")},{"runtimeInstanceId",params.at("runtimeInstanceId")}};
    if(params.contains("inputMode"))options["inputMode"]=params.at("inputMode");
    if(params.contains("gestureSettings")){
        options["gestureSettings"]=Json::object();
        for(const auto* field:{"rightClick","rightHoldMs","scrollDirection","feedback","scrollSpeed"})
            if(params.at("gestureSettings").contains(field))options["gestureSettings"][field]=params.at("gestureSettings").at(field);
    }
    const Json command={{"method",method},{"params",options}};
    const auto id=params.at("commandId").get<std::string>();const auto now=std::chrono::steady_clock::now();
    for(auto it=replay_.begin();it!=replay_.end();)if(now-it->second.time>std::chrono::minutes(5))it=replay_.erase(it);else ++it;
    if(const auto old=replay_.find(id);old!=replay_.end())return old->second.command==command?Result{old->second.result.status,observeMode(target).value_or(Json::object())}:Error(Status::invalid_argument(),"COMMAND_ID_CONFLICT");
    if(replay_.size()>=1024)return Error(Status::busy(),"REPLAY_LIMIT");
    if(!(setInputOptions?setInputOptions(target,options):(!params.contains("gestureSettings")&&setInputMode&&setInputMode(target,params.at("inputMode").get<std::string>()))))return Error(Status::unavailable(),"INPUT_MODE_UNAVAILABLE");
    const Result result{Status::success(),observeMode(target).value_or(Json::object())};replay_.emplace(id,Replay{command,result,now});Refresh(target);return result;
}
TouchbackControl::Result TouchbackControl::MasterCall(const std::string& method,const Json& params){
    const bool write=method=="cast.setTouchbackMaster";
    if(!write&&method!="cast.getTouchbackMaster")return Error(Status::not_supported(),"METHOD_UNSUPPORTED");
    if(!observeMaster||!setMasterEnabled)return Error(Status::unavailable(),"TOUCHBACK_UNAVAILABLE");
    if(!axent::control::validate_payload(method,axent::control::PayloadRole::Request,params))return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
    if(write&&params.at("controlVersion")!=1)return Error(Status::not_supported(),"CONTROL_VERSION_UNSUPPORTED");
    if(write&&(runtimeInstanceId.empty()||params.at("runtimeInstanceId")!=runtimeInstanceId))return Error(Status::invalid_state(),"STALE_RUNTIME");
    if(write&&params.at("commandId").get_ref<const std::string&>().empty())return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
    if(!write)return {Status::success(),observeMaster()};
    const auto id=params.at("commandId").get<std::string>();const auto now=std::chrono::steady_clock::now();
    for(auto it=replay_.begin();it!=replay_.end();)if(now-it->second.time>std::chrono::minutes(5))it=replay_.erase(it);else ++it;
    const Json command={{"method",method},{"params",{{"enabled",params.at("enabled")},{"commandId",params.at("commandId")},{"controlVersion",params.at("controlVersion")},{"runtimeInstanceId",params.at("runtimeInstanceId")}}}};
    if(const auto old=replay_.find(id);old!=replay_.end())return old->second.command==command?Result{old->second.result.status,observeMaster()}:Error(Status::invalid_argument(),"COMMAND_ID_CONFLICT");
    if(replay_.size()>=1024)return Error(Status::busy(),"REPLAY_LIMIT");
    if(!setMasterEnabled(params.at("enabled").get<bool>()))return Error(Status::unavailable(),"TOUCHBACK_UNAVAILABLE");
    const Result result{Status::success(),observeMaster()};replay_.emplace(id,Replay{command,result,now});return result;
}
TouchbackControl::Result TouchbackControl::Call(const std::string& method,const Json& params){
    const bool query=method=="cast.getTouchbackState",enable=method=="cast.setTouchbackEnabled",resolution=method=="cast.setTouchbackResolutionPreference";
    if(!query&&!enable&&!resolution)return Error(Status::not_supported(),"METHOD_UNSUPPORTED");
    if(!axent::control::validate_payload(method,axent::control::PayloadRole::Request,params))return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
    const auto target=params.at("target");const auto key=Key(target);
    const auto observed=observe?observe(target):std::nullopt;
    if(!observed||observed->value("target",Json())!=target)return Error(Status::invalid_state(),"STALE_TARGET");
    auto state=State(target);if(query)return {Status::success(),state};
    const bool requested=enable&&params.at("enabled").get<bool>();
    if(requested&&!typedInputReady)return Error(Status::not_supported(),"TYPED_INPUT_MIGRATION_PENDING");
    if(requested&&state.at("lifecycleState")=="cleanup_blocked")return Error(Status::invalid_state(),"CLEANUP_PENDING");
    if(requested&&state.at("lifecycleState")=="closing")return Error(Status::invalid_state(),"INPUT_CLOSING");
    const auto commandId=params.at("commandId").get<std::string>();const auto now=std::chrono::steady_clock::now();
    for(auto it=replay_.begin();it!=replay_.end();)if(now-it->second.time>std::chrono::minutes(5))it=replay_.erase(it);else ++it;
    const Json command={{"method",method},{"params",params}};
    const auto old=replay_.find(commandId);
    if(old!=replay_.end())return old->second.command==command?Result{old->second.result.status,state}:Error(Status::invalid_argument(),"COMMAND_ID_CONFLICT");
    if(replay_.size()>=1024)return Error(Status::busy(),"REPLAY_LIMIT");
    if(requested&&!state.value("receiverOptIn",false))return Error(Status::not_supported(),"RECEIVER_OPT_IN_REQUIRED");
    const auto before=states_.count(key)?states_.at(key):state;
    if(resolution){if(!setResolution||!setResolution(target,params.at("resolutionPreference").get<std::string>()))return Error(Status::not_supported(),"TOUCHBACK_OPTION_UNSUPPORTED");}
    else if(!setEnabled||!setEnabled(target,requested))return Error(Status::unavailable(),"TOUCHBACK_UNAVAILABLE");
    state=State(target);state["revision"]=std::to_string(++revisions_[key]);states_[key]=state;
    const Result result{Status::success(),state};replay_.emplace(commandId,Replay{command,result,now});
    if(changed)changed({{"state",state},{"changedFields",Changes(before,state)},{"accepted",true}});return result;
}
}
