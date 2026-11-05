#include "control/TouchbackControl.h"
#include <algorithm>
#include <set>

namespace nearcast::control {
void TouchbackControl::RetainTargets(const Json& targets){
    std::set<std::string> retained;for(const auto& target:targets)retained.insert(target.dump());
    for(auto it=states_.begin();it!=states_.end();)if(!retained.count(it->first))it=states_.erase(it);else ++it;
    for(auto it=revisions_.begin();it!=revisions_.end();)if(!retained.count(it->first))it=revisions_.erase(it);else ++it;
}
void TouchbackControl::Refresh(const Json& target){
    auto state=State(target);const auto key=target.dump();const auto previous=states_.find(key);
    if(previous==states_.end()){states_[key]=std::move(state);return;}
    auto before=previous->second,after=state;before.erase("revision");after.erase("revision");if(before==after)return;
    std::set<std::string> fields;for(const auto& item:before.items())fields.insert(item.key());for(const auto& item:after.items())fields.insert(item.key());
    Json changedFields=Json::array();for(const auto& field:fields)if(before.value(field,Json())!=after.value(field,Json()))changedFields.push_back(field);
    state["revision"]=std::to_string(++revisions_[key]);states_[key]=state;changedFields.push_back("revision");
    if(changed)changed({{"state",state},{"changedFields",changedFields},{"accepted",true}});
}
namespace {
using Json=nlohmann::json;
using Result=axent::control::ControlResult;
using Status=axent::control::ControlStatus;
bool Target(const Json& p){return p.is_object()&&p.contains("target")&&p.at("target").is_object();}
std::string Key(const Json& target){return target.dump();}
Result Error(Status s,const char* reason){return {s,{{"reason",reason}}};}
}
Json TouchbackControl::ProjectState(const Json& observation){
    Json state=Json::object();
    for(const auto* name:{"target","receiverOptIn","controllerRequested","effectiveEnabled","resolutionPreference",
            "canvasRevision","geometryRevision","revision","diagnosticReason","resolutionState"})
        if(observation.contains(name))state[name]=observation.at(name);
    state["acceptedInputTypes"]=Json::array();state["lifecycleState"]="inactive";
    const bool typed=observation.value("format",std::string{})=="input-sample-v1";
    if(typed){
        state["format"]="input-sample-v1";
        state["lifecycleState"]=observation.value("lifecycleState",std::string("inactive"));
        if(observation.contains("streamId"))state["streamId"]=observation.at("streamId");
        if(state["lifecycleState"]=="active"){
            const auto types=observation.value("acceptedInputTypes",Json::array());
            const bool valid=types.is_array()&&!types.empty()&&types.size()<=2&&
                std::all_of(types.begin(),types.end(),[](const auto& v){return v.is_string()&&(v=="touch"||v=="mouse");})&&
                (types.size()!=2||types[0]!=types[1]);
            const bool stream=observation.contains("streamId")&&observation.at("streamId").is_number_integer()&&
                observation.at("streamId").get<std::uint64_t>()>0&&observation.at("streamId").get<std::uint64_t>()<=0xffffffffULL;
            if(valid&&stream&&observation.value("effectiveEnabled",false)&&observation.value("receiverOptIn",false)&&observation.value("controllerRequested",false))
                state["acceptedInputTypes"]=types;
            else {state["effectiveEnabled"]=false;state["lifecycleState"]="faulted";state["diagnosticReason"]="INVALID_TYPED_INPUT_CONTEXT";}
        }else state["effectiveEnabled"]=false;
    }else{
        state["effectiveEnabled"]=false;
        state["diagnosticReason"]="TYPED_INPUT_MIGRATION_PENDING";
    }
    return state;
}
Json TouchbackControl::State(const Json& target){
    if(observe){if(auto state=observe(target)){
        auto projected=ProjectState(*state);projected["revision"]=std::to_string(revisions_[Key(target)]);return projected;
    }}
    const auto key=Key(target);auto it=states_.find(key);if(it!=states_.end())return it->second;
    return {{"target",target},{"receiverOptIn",false},{"controllerRequested",false},{"effectiveEnabled",false},
        {"acceptedInputTypes",Json::array()},{"lifecycleState","inactive"},{"resolutionPreference","inherit"},
        {"canvasRevision","0"},{"geometryRevision","0"},
        {"revision",std::to_string(revisions_[key])},{"diagnosticReason","NO_PRESENTED_WEBCAST_TARGET"}};
}
Json TouchbackControl::Snapshot(const Json& targets){
    Json result=Json::array();if(!targets.is_array())return result;
    for(const auto& target:targets)if(target.is_object())result.push_back(State(target));return result;
}
TouchbackControl::Result TouchbackControl::Call(const std::string& method,const Json& params){
    const bool isState=method=="cast.getTouchbackState";
    const bool isEnabled=method=="cast.setTouchbackEnabled";
    const bool isResolution=method=="cast.setTouchbackResolutionPreference";
    if(!isState&&!isEnabled&&!isResolution)return Error(Status::not_supported(),"METHOD_UNSUPPORTED");
    if(!axent::control::validate_payload(method,axent::control::PayloadRole::Request,params))return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
    if(!Target(params))return Error(Status::invalid_argument(),"INVALID_TARGET");
    const auto target=params.at("target");const auto key=Key(target);
    const auto observed=observe?observe(target):std::nullopt;
    if(!observed)return Error(Status::invalid_state(),"STALE_TARGET");
    auto state=State(target);
    if(isState)return {Status::success(),state};
    if(isEnabled&&params.at("enabled").get<bool>()&&state.value("format",std::string{})!="input-sample-v1")return Error(Status::not_supported(),"TYPED_INPUT_MIGRATION_PENDING");
    const auto commandId=params.at("commandId").get<std::string>();
    const auto now=std::chrono::steady_clock::now();
    for(auto it=replay_.begin();it!=replay_.end();)if(now-it->second.time>std::chrono::minutes(5))it=replay_.erase(it);else ++it;
    auto old=replay_.find(commandId);
    if(old!=replay_.end())return old->second.command==params?Result{old->second.result.status,state}:Error(Status::invalid_argument(),"COMMAND_ID_CONFLICT");
    if(replay_.size()>=1024)return Error(Status::busy(),"REPLAY_LIMIT");
    if(isResolution){
        const bool ok=setResolution&&setResolution(target,params.at("resolutionPreference").get<std::string>());
        if(!ok)return Error(Status::not_supported(),"TOUCHBACK_OPTION_UNSUPPORTED");
        state=State(target);auto& revision=revisions_[key];state["revision"]=std::to_string(++revision);states_[key]=state;
        const Result result{Status::success(),state};replay_.emplace(commandId,Replay{params,result,std::chrono::steady_clock::now()});
        if(changed)changed({{"state",state},{"changedFields",Json::array({"resolutionPreference","revision"})},{"accepted",true}});return result;
    }
    const bool enabled=params.at("enabled").get<bool>();
    if(enabled&&!state.value("receiverOptIn",false))return Error(Status::not_supported(),"RECEIVER_OPT_IN_REQUIRED");
    if(!setEnabled||!setEnabled(target,enabled))return Error(Status::unavailable(),"TOUCHBACK_UNAVAILABLE");
    state=State(target);
    auto& revision=revisions_[key];state["revision"]=std::to_string(++revision);states_[key]=state;
    const Result result{Status::success(),state};replay_.emplace(commandId,Replay{params,result,std::chrono::steady_clock::now()});
    if(changed)changed({{"state",state},{"changedFields",Json::array({"controllerRequested","effectiveEnabled","acceptedInputTypes","lifecycleState","revision"})},{"accepted",true}});return result;
}
}
