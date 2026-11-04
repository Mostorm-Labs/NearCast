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
            {"effectiveEnabled",t["sessionId"]=="A"?enabledA:enabledB},{"requestedMode","touch"},{"negotiatedMode","none"},
            {"resolutionPreference","inherit"},{"canvasRevision","1"},{"geometryRevision","1"},{"canvasToken",0},{"geometryToken",0},{"revision","0"}};};
    c.setEnabled=[&](const Json& t,bool e){++mutations;(t["sessionId"]=="A"?enabledA:enabledB)=e;return true;};
    c.changed=[&](const Json& e){++events;check(axent::control::validate_payload("cast.touchbackChanged",axent::control::PayloadRole::Event,e),"event follows AXTP schema");};
    auto query=c.Call("cast.getTouchbackState",{{"target",a}});check(query.status.ok()&&!query.body["effectiveEnabled"].get<bool>(),"default disabled");
    Json request={{"target",a},{"enabled",true},{"commandId","one"}};
    auto enabled=c.Call("cast.setTouchbackEnabled",request);check(enabled.status.ok()&&enabledA&&!enabledB,"control plane enables only selected route");
    check(c.Call("cast.setTouchbackEnabled",request).status.ok()&&mutations==1,"same command replays without a second mutation");
    request["enabled"]=false;check(!c.Call("cast.setTouchbackEnabled",request).status.ok()&&enabledA,"conflicting command ID rejected");
    request["commandId"]="two";check(c.Call("cast.setTouchbackEnabled",request).status.ok()&&!enabledA&&events==2,"disable observable in event");
    auto bad=request;bad["commandId"]="bad";bad["target"]["lifecycleGeneration"]="4";check(!c.Call("cast.setTouchbackEnabled",bad).status.ok()&&mutations==2,"stale route never mutates");
    check(!c.Call("cast.setTouchbackMode",{{"target",a},{"mode","mouse"},{"commandId","mouse"}}).status.ok(),"unsupported mouse rejected honestly");
    check(!c.Call("cast.setTouchbackEnabled",{{"target",a},{"enabled","yes"},{"commandId","wrong"}}).status.ok(),"invalid enable rejected");
    check(c.Snapshot(Json::array({a,b})).size()==2,"snapshot contains independent routes");
    std::cout<<"Touchback control: per-route gate, replay, stale fence and AXTP schemas passed\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
