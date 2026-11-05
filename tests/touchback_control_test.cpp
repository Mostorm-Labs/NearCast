#include "control/TouchbackControl.h"
#include <iostream>
#include <stdexcept>
using nearcast::control::TouchbackControl;
using Json=nlohmann::json;
void check(bool v,const char* m){if(!v)throw std::runtime_error(m);}
int main(){try{
    TouchbackControl c;Json a={{"sessionId","A"},{"sessionGeneration","1"},{"slotId","0"},{"bindingGeneration","2"},{"lifecycleGeneration","3"}},b=a;b["sessionId"]="B";b["slotId"]="1";
    bool enabledA=false,enabledB=false,stale=false;unsigned mutations=0,events=0;
    c.observe=[&](const Json& t)->std::optional<Json>{if(stale||t["lifecycleGeneration"]!="3")return {};
        return Json{{"target",t},{"receiverOptIn",true},{"controllerRequested",t["sessionId"]=="A"?enabledA:enabledB},
            {"effectiveEnabled",t["sessionId"]=="A"?enabledA:enabledB},
            {"format","input-sample-v1"},{"streamId",1},{"acceptedInputTypes",(t["sessionId"]=="A"?enabledA:enabledB)?Json::array({"touch"}):Json::array()},
            {"lifecycleState",(t["sessionId"]=="A"?enabledA:enabledB)?"active":"inactive"},
            {"resolutionPreference","inherit"},{"canvasRevision","1"},{"geometryRevision","1"},{"revision","0"}};};
    c.setEnabled=[&](const Json& t,bool e){++mutations;(t["sessionId"]=="A"?enabledA:enabledB)=e;return true;};
    c.changed=[&](const Json& e){++events;check(axent::control::validate_payload("cast.touchbackChanged",axent::control::PayloadRole::Event,e),"event follows AXTP schema");};
    auto query=c.Call("cast.getTouchbackState",{{"target",a}});check(query.status.ok()&&!query.body["effectiveEnabled"].get<bool>(),"default disabled");
    check(query.body.contains("acceptedInputTypes")&&query.body.contains("lifecycleState"),"R2 fields required");
    Json request={{"target",a},{"enabled",true},{"commandId","one"}};
    auto enabled=c.Call("cast.setTouchbackEnabled",request);check(enabled.status.ok()&&enabledA&&!enabledB,"control plane enables only selected route");
    check(enabled.body["effectiveEnabled"].get<bool>()&&enabled.body["acceptedInputTypes"]==Json::array({"touch"}),"prepared typed context is projected active");
    check(c.Call("cast.setTouchbackEnabled",request).status.ok()&&mutations==1,"same command replays without a second mutation");
    request["enabled"]=false;check(!c.Call("cast.setTouchbackEnabled",request).status.ok()&&enabledA,"conflicting command ID rejected");
    request["commandId"]="two";check(c.Call("cast.setTouchbackEnabled",request).status.ok()&&!enabledA&&events==2,"disable observable in event");
    auto bad=request;bad["commandId"]="bad";bad["target"]["lifecycleGeneration"]="4";check(!c.Call("cast.setTouchbackEnabled",bad).status.ok()&&mutations==2,"stale route never mutates");
    check(!c.Call("cast.setTouchbackMode",{{"target",a},{"mode","mouse"},{"commandId","mouse"}}).status.ok(),"unsupported mouse rejected honestly");
    check(!c.Call("cast.setTouchbackEnabled",{{"target",a},{"enabled","yes"},{"commandId","wrong"}}).status.ok(),"invalid enable rejected");
    check(c.Snapshot(Json::array({a,b})).size()==2,"snapshot contains independent routes");
    auto legacy=Json{{"target",a},{"receiverOptIn",true},{"controllerRequested",true},{"effectiveEnabled",true},
        {"requestedMode","touch"},{"negotiatedMode","touch"},{"epoch",1},{"canvasToken",2},{"geometryToken",3},
        {"resolutionPreference","inherit"},{"canvasRevision","1"},{"geometryRevision","1"},{"revision","0"}};
    TouchbackControl old;old.observe=[&](const Json&)->std::optional<Json>{return legacy;};
    old.setEnabled=[&](const Json&,bool){throw std::runtime_error("legacy enable must not be invoked");return true;};
    const auto unavailable=old.Call("cast.getTouchbackState",{{"target",a}});
    check(unavailable.status.ok()&&!unavailable.body["effectiveEnabled"].get<bool>()&&unavailable.body["acceptedInputTypes"].empty(),"legacy state must not claim typed readiness");
    check(!unavailable.body.contains("requestedMode")&&!unavailable.body.contains("epoch"),"retired fields not projected");
    check(old.Call("cast.setTouchbackEnabled",{{"target",a},{"enabled",true},{"commandId","legacy"}}).status==axent::control::ControlStatus::not_supported(),"old data path explicitly unavailable");
    auto inconsistent=legacy;inconsistent["format"]="input-sample-v1";inconsistent["lifecycleState"]="active";inconsistent["acceptedInputTypes"]=Json::array();
    check(!TouchbackControl::ProjectState(inconsistent)["effectiveEnabled"].get<bool>(),"empty accepted types cannot activate");
    inconsistent["acceptedInputTypes"]=Json::array({"touch"});inconsistent["streamId"]=0;
    check(!TouchbackControl::ProjectState(inconsistent)["effectiveEnabled"].get<bool>(),"zero stream ID cannot activate");
    const auto observeReady=c.observe;
    c.observe=[&](const Json& t)->std::optional<Json>{auto state=observeReady(t);if(state)state->erase("format");return state;};
    check(c.Call("cast.setTouchbackEnabled",{{"target",a},{"enabled",true},{"commandId","one"}}).status==axent::control::ControlStatus::not_supported(),"cached enable rechecks current protocol readiness");
    c.observe=[&](const Json& t)->std::optional<Json>{auto state=observeReady(t);if(state)(*state)["receiverOptIn"]=false;return state;};
    check(c.Call("cast.setTouchbackEnabled",{{"target",a},{"enabled",false},{"commandId","cleanup-without-consent"}}).status.ok(),"revoked local opt-in cannot prevent an authenticated controller from requesting cleanup");
    TouchbackControl asynchronous;auto observation=observeReady(a).value();unsigned asynchronousEvents=0;
    asynchronous.observe=[&](const Json&)->std::optional<Json>{return observation;};
    asynchronous.changed=[&](const Json& event){++asynchronousEvents;check(axent::control::validate_payload("cast.touchbackChanged",axent::control::PayloadRole::Event,event),"asynchronous state follows event schema");};
    asynchronous.Refresh(a);asynchronous.Refresh(a);
    observation["controllerRequested"]=true;observation["lifecycleState"]="opening";asynchronous.Refresh(a);
    check(asynchronousEvents==1,"asynchronous preparation publishes one versioned state change");
    asynchronous.Refresh(a);check(asynchronousEvents==1,"unchanged polling cannot generate duplicate state events");
    std::cout<<"Touchback control: per-route gate, replay, stale fence and AXTP schemas passed\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
