#include "control/TouchbackControl.h"
#include <algorithm>

namespace nearcast::control {
namespace {
using Json=nlohmann::json;
using Result=axent::control::ControlResult;
using Status=axent::control::ControlStatus;
bool Target(const Json& p){return p.is_object()&&p.contains("target")&&p.at("target").is_object();}
std::string Key(const Json& target){return target.dump();}
Result Error(Status s,const char* reason){return {s,{{"reason",reason}}};}
}
Json TouchbackControl::State(const Json& target){
    if(observe){if(auto state=observe(target)){
        (*state)["revision"]=std::to_string(revisions_[Key(target)]);return *state;
    }}
    const auto key=Key(target);auto it=states_.find(key);if(it!=states_.end())return it->second;
    return {{"target",target},{"receiverOptIn",false},{"controllerRequested",false},{"effectiveEnabled",false},
        {"requestedMode","touch"},{"negotiatedMode","none"},{"resolutionPreference","inherit"},
        {"canvasRevision","0"},{"geometryRevision","0"},{"canvasToken",0},{"geometryToken",0},
        {"revision",std::to_string(revisions_[key])},{"diagnosticReason","NO_PRESENTED_WEBCAST_TARGET"}};
}
Json TouchbackControl::Snapshot(const Json& targets){
    Json result=Json::array();if(!targets.is_array())return result;
    for(const auto& target:targets)if(target.is_object())result.push_back(State(target));return result;
}
TouchbackControl::Result TouchbackControl::Call(const std::string& method,const Json& params){
    const bool isState=method=="cast.getTouchbackState";
    const bool isEnabled=method=="cast.setTouchbackEnabled";
    const bool isMode=method=="cast.setTouchbackMode";
    const bool isResolution=method=="cast.setTouchbackResolutionPreference";
    if(!isState&&!isEnabled&&!isMode&&!isResolution)return Error(Status::not_supported(),"METHOD_UNSUPPORTED");
    if(!axent::control::validate_payload(method,axent::control::PayloadRole::Request,params))return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
    if(!Target(params))return Error(Status::invalid_argument(),"INVALID_TARGET");
    const auto target=params.at("target");const auto key=Key(target);
    const auto observed=observe?observe(target):std::nullopt;
    if(!observed)return Error(Status::invalid_state(),"STALE_TARGET");
    auto state=State(target);
    if(isState)return {Status::success(),state};
    const auto commandId=params.at("commandId").get<std::string>();
    const auto now=std::chrono::steady_clock::now();
    for(auto it=replay_.begin();it!=replay_.end();)if(now-it->second.time>std::chrono::minutes(5))it=replay_.erase(it);else ++it;
    auto old=replay_.find(commandId);
    if(old!=replay_.end())return old->second.command==params?old->second.result:Error(Status::invalid_argument(),"COMMAND_ID_CONFLICT");
    if(replay_.size()>=1024)return Error(Status::busy(),"REPLAY_LIMIT");
    if(isMode||isResolution){
        const bool ok=isMode?(setMode&&setMode(target,params.at("mode").get<std::string>())):(setResolution&&setResolution(target,params.at("resolutionPreference").get<std::string>()));
        if(!ok)return Error(Status::not_supported(),"TOUCHBACK_OPTION_UNSUPPORTED");
        state=State(target);auto& revision=revisions_[key];state["revision"]=std::to_string(++revision);states_[key]=state;
        const Result result{Status::success(),state};replay_.emplace(commandId,Replay{params,result,std::chrono::steady_clock::now()});
        if(changed)changed({{"state",state},{"changedFields",Json::array({isMode?"requestedMode":"resolutionPreference","revision"})},{"accepted",true}});return result;
    }
    const bool enabled=params.at("enabled").get<bool>();
    if(!state.value("receiverOptIn",false))return Error(Status::not_supported(),"RECEIVER_OPT_IN_REQUIRED");
    if(!setEnabled||!setEnabled(target,enabled))return Error(Status::unavailable(),"TOUCHBACK_UNAVAILABLE");
    state=State(target);
    auto& revision=revisions_[key];state["revision"]=std::to_string(++revision);states_[key]=state;
    const Result result{Status::success(),state};replay_.emplace(commandId,Replay{params,result,std::chrono::steady_clock::now()});
    if(changed)changed({{"state",state},{"changedFields",Json::array({"controllerRequested","effectiveEnabled","negotiatedMode","epoch","revision"})},{"accepted",true}});return result;
}
}
