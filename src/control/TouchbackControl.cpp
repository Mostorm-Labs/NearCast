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
    const bool write=method=="nearcast.setInputMode";
    if(!write&&method!="nearcast.getInputMode")return Error(Status::not_supported(),"METHOD_UNSUPPORTED");
    if(!params.is_object()||(write?(params.size()<3||params.size()>4):params.size()!=1)||!params.contains("target")||!axent::control::validate_payload("cast.getTouchbackState",axent::control::PayloadRole::Request,{{"target",params.at("target")}}))return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
    const auto target=params.at("target");const auto observed=observe?observe(target):std::nullopt;
    if(!observed||observed->value("target",Json())!=target)return Error(Status::invalid_state(),"STALE_TARGET");
    if(!observeMode)return Error(Status::not_supported(),"INPUT_MODE_UNAVAILABLE");
    if(!write){const auto state=observeMode(target);return state?Result{Status::success(),*state}:Error(Status::invalid_state(),"STALE_TARGET");}
    for(const auto& item:params.items())if(item.key()!="target"&&item.key()!="commandId"&&item.key()!="inputMode"&&item.key()!="gestureSettings")return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
    if((!params.contains("inputMode")&&!params.contains("gestureSettings"))||(params.contains("inputMode")&&(!params["inputMode"].is_string()||(params["inputMode"]!="native"&&params["inputMode"]!="touch-to-mouse")))||!params.contains("commandId")||!params["commandId"].is_string()||params["commandId"].get_ref<const std::string&>().empty()||params["commandId"].get_ref<const std::string&>().size()>128)return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
    if(params.contains("gestureSettings")){
        const auto& g=params["gestureSettings"];
        if(!g.is_object()||g.size()!=4+g.count("scrollSpeed")||!g.contains("rightClick")||(g["rightClick"]!="two-finger-tap"&&g["rightClick"]!="long-press"&&g["rightClick"]!="both")||!g.contains("rightHoldMs")||!g["rightHoldMs"].is_number_integer()||g["rightHoldMs"]<600||g["rightHoldMs"]>2000||!g.contains("scrollDirection")||(g["scrollDirection"]!="follow-finger"&&g["scrollDirection"]!="reverse")||!g.contains("feedback")||!g["feedback"].is_boolean())return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
        if(g.contains("scrollSpeed")&&(!g["scrollSpeed"].is_number()||!std::isfinite(g["scrollSpeed"].get<double>())||g["scrollSpeed"]<0.5||g["scrollSpeed"]>4))return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
    }
    const auto id=params.at("commandId").get<std::string>();const auto now=std::chrono::steady_clock::now();
    for(auto it=replay_.begin();it!=replay_.end();)if(now-it->second.time>std::chrono::minutes(5))it=replay_.erase(it);else ++it;
    if(const auto old=replay_.find(id);old!=replay_.end())return old->second.command==params?Result{old->second.result.status,observeMode(target).value_or(Json::object())}:Error(Status::invalid_argument(),"COMMAND_ID_CONFLICT");
    if(replay_.size()>=1024)return Error(Status::busy(),"REPLAY_LIMIT");
    if(!(setInputOptions?setInputOptions(target,params):(!params.contains("gestureSettings")&&setInputMode&&setInputMode(target,params.at("inputMode").get<std::string>()))))return Error(Status::unavailable(),"INPUT_MODE_UNAVAILABLE");
    const Result result{Status::success(),observeMode(target).value_or(Json::object())};replay_.emplace(id,Replay{params,result,now});Refresh(target);return result;
}
TouchbackControl::Result TouchbackControl::MasterCall(const std::string& method,const Json& params){
    const bool write=method=="nearcast.setTouchbackMaster";
    if(!write&&method!="nearcast.getTouchbackMaster")return Error(Status::not_supported(),"METHOD_UNSUPPORTED");
    if(!observeMaster||!setMasterEnabled)return Error(Status::unavailable(),"TOUCHBACK_UNAVAILABLE");
    if(!params.is_object()||(!write&&!params.empty())||(write&&(params.size()!=2||!params.contains("enabled")||!params["enabled"].is_boolean()||!params.contains("commandId")||!params["commandId"].is_string()||params["commandId"].get_ref<const std::string&>().empty()||params["commandId"].get_ref<const std::string&>().size()>128)))return Error(Status::invalid_argument(),"INVALID_ARGUMENT");
    if(!write)return {Status::success(),observeMaster()};
    const auto id=params.at("commandId").get<std::string>();const auto now=std::chrono::steady_clock::now();
    for(auto it=replay_.begin();it!=replay_.end();)if(now-it->second.time>std::chrono::minutes(5))it=replay_.erase(it);else ++it;
    const Json command={{"method",method},{"params",params}};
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
    const auto old=replay_.find(commandId);
    if(old!=replay_.end())return old->second.command==params?Result{old->second.result.status,state}:Error(Status::invalid_argument(),"COMMAND_ID_CONFLICT");
    if(replay_.size()>=1024)return Error(Status::busy(),"REPLAY_LIMIT");
    if(requested&&!state.value("receiverOptIn",false))return Error(Status::not_supported(),"RECEIVER_OPT_IN_REQUIRED");
    const auto before=states_.count(key)?states_.at(key):state;
    if(resolution){if(!setResolution||!setResolution(target,params.at("resolutionPreference").get<std::string>()))return Error(Status::not_supported(),"TOUCHBACK_OPTION_UNSUPPORTED");}
    else if(!setEnabled||!setEnabled(target,requested))return Error(Status::unavailable(),"TOUCHBACK_UNAVAILABLE");
    state=State(target);state["revision"]=std::to_string(++revisions_[key]);states_[key]=state;
    const Result result{Status::success(),state};replay_.emplace(commandId,Replay{params,result,now});
    if(changed)changed({{"state",state},{"changedFields",Changes(before,state)},{"accepted",true}});return result;
}
}
