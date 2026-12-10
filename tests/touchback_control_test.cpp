#include "control/TouchbackControl.h"
#include <algorithm>
#include <iostream>
#include <stdexcept>
using nearcast::control::TouchbackControl;
using Json=nlohmann::json;
void check(bool v,const char* m){if(!v)throw std::runtime_error(m);}
int main(){try{
    const std::string epoch="12345678-1234-4234-8234-123456789abc";
    TouchbackControl master;master.runtimeInstanceId=epoch;bool masterEnabled=true;unsigned masterWrites=0;
    master.observeMaster=[&]{return Json{{"enabled",masterEnabled},{"revision",std::to_string(masterWrites)}};};
    master.setMasterEnabled=[&](bool enabled){masterEnabled=enabled;++masterWrites;
        return TouchbackControl::Result{axent::control::ControlStatus::success(),Json::object()};};
    check(master.MasterCall("cast.getTouchbackMaster",Json::object()).body.at("enabled")==true,"master query works without a presented target");
    const Json disable={{"enabled",false},{"commandId","master-disable"},{"controlVersion",1},{"runtimeInstanceId",epoch}};
    check(master.MasterCall("cast.setTouchbackMaster",disable).status.ok()&&!masterEnabled&&masterWrites==1,"master can be controlled without route consent");
    check(master.MasterCall("cast.setTouchbackMaster",disable).status.ok()&&masterWrites==1,"master replay cannot repeat release or reopen");
    check(!master.MasterCall("cast.setTouchbackMaster",{{"enabled",true},{"commandId","master-disable"},{"controlVersion",1},{"runtimeInstanceId",epoch}}).status.ok()&&!masterEnabled,"conflicting master replay cannot reenable input");
    for(const auto& params:Json::array({Json{{"enabled","false"},{"commandId","bad"}},Json{{"enabled",true}},Json{{"enabled",true},{"commandId","bad"},{"extra",1}}}))check(!master.MasterCall("cast.setTouchbackMaster",params).status.ok()&&masterWrites==1,"malformed master requests cannot mutate input policy");
    TouchbackControl c;c.runtimeInstanceId=epoch;Json a={{"sessionId","A"},{"sessionGeneration","1"},{"slotId","0"},{"bindingGeneration","2"},{"lifecycleGeneration","3"}},b=a;b["sessionId"]="B";b["slotId"]="1";
    bool enabledA=false,enabledB=false,stale=false;unsigned mutations=0,events=0;
    c.typedInputReady=true;
    c.observe=[&](const Json& t)->std::optional<Json>{if(stale||t["lifecycleGeneration"]!="3")return {};
        Json state={{"target",t},{"receiverOptIn",true},{"controllerRequested",t["sessionId"]=="A"?enabledA:enabledB},
            {"effectiveEnabled",t["sessionId"]=="A"?enabledA:enabledB},
            {"acceptedInputTypes",(t["sessionId"]=="A"?enabledA:enabledB)?Json::array({"touch"}):Json::array()},
            {"lifecycleState",(t["sessionId"]=="A"?enabledA:enabledB)?"active":"inactive"},
            {"resolutionPreference","inherit"},{"canvasRevision","1"},{"geometryRevision","1"},{"revision","0"}};
        if(t["sessionId"]=="A"?enabledA:enabledB){state["format"]="input-sample-v1";state["streamId"]=1;}return state;};
    c.setEnabled=[&](const Json& t,bool e){++mutations;(t["sessionId"]=="A"?enabledA:enabledB)=e;return true;};
    Json lastEvent;
    c.changed=[&](const Json& e){lastEvent=e;++events;check(axent::control::validate_payload("cast.touchbackChanged",axent::control::PayloadRole::Event,e),"event follows AXTP schema");};
    auto query=c.Call("cast.getTouchbackState",{{"target",a}});check(query.status.ok()&&!query.body["effectiveEnabled"].get<bool>(),"default disabled");
    check(query.body.contains("acceptedInputTypes")&&query.body.contains("lifecycleState"),"R2 fields required");
    Json request={{"target",a},{"enabled",true},{"commandId","one"}};
    auto enabled=c.Call("cast.setTouchbackEnabled",request);check(enabled.status.ok()&&enabledA&&!enabledB,"control plane enables only selected route");
    check(enabled.body["effectiveEnabled"].get<bool>()&&enabled.body["acceptedInputTypes"]==Json::array({"touch"}),"prepared typed context is projected active");
    for(const auto* field:{"controllerRequested","effectiveEnabled","streamId","format","revision"})check(std::find(lastEvent["changedFields"].begin(),lastEvent["changedFields"].end(),field)!=lastEvent["changedFields"].end(),"changedFields includes actual stream and gate changes");
    check(c.Call("cast.setTouchbackEnabled",request).status.ok()&&mutations==1,"same command replays without a second mutation");
    request["enabled"]=false;check(!c.Call("cast.setTouchbackEnabled",request).status.ok()&&enabledA,"conflicting command ID rejected");
    request["commandId"]="two";check(c.Call("cast.setTouchbackEnabled",request).status.ok()&&!enabledA&&events==2,"disable observable in event");
    auto bad=request;bad["commandId"]="bad";bad["target"]["lifecycleGeneration"]="4";check(!c.Call("cast.setTouchbackEnabled",bad).status.ok()&&mutations==2,"stale route never mutates");
    check(!c.Call("cast.setTouchbackMode",{{"target",a},{"mode","mouse"},{"commandId","mouse"}}).status.ok(),"unsupported mouse rejected honestly");
    check(!c.Call("cast.setTouchbackEnabled",{{"target",a},{"enabled","yes"},{"commandId","wrong"}}).status.ok(),"invalid enable rejected");
    check(c.Snapshot(Json::array({a,b})).size()==2,"snapshot contains independent routes");
    std::string mode="native";unsigned modeWrites=0;
    c.observeMode=[&](const Json& t)->std::optional<Json>{return Json{{"target",t},{"inputMode",mode},{"switching",false}};};
    c.setInputMode=[&](const Json&,const std::string& value){mode=value;++modeWrites;return true;};
    auto modeRequest=Json{{"target",a},{"inputMode","touch-to-mouse"},{"commandId","mode-1"},{"controlVersion",1},{"runtimeInstanceId",epoch}};
    check(c.ModeCall("cast.setInputMode",modeRequest).status.ok()&&mode=="touch-to-mouse","explicit product mode can change without creating implicit wire fallback");
    check(c.ModeCall("cast.setInputMode",modeRequest).status.ok()&&modeWrites==1,"mode command replay does not repeat release/open");
    modeRequest["inputMode"]="native";check(!c.ModeCall("cast.setInputMode",modeRequest).status.ok(),"mode conflicting command rejected");
    modeRequest["commandId"]="mode-2";modeRequest["inputMode"]="invalid";check(!c.ModeCall("cast.setInputMode",modeRequest).status.ok()&&modeWrites==1,"unknown mode cannot mutate");
    modeRequest["inputMode"]="native";modeRequest["target"]["lifecycleGeneration"]="999";check(!c.ModeCall("cast.setInputMode",modeRequest).status.ok(),"mode honors target generation fence");
    Json gestures={{"rightClick","both"},{"rightHoldMs",900},{"scrollDirection","follow-finger"},{"feedback",true}};unsigned settingsWrites=0;
    c.setInputOptions=[&](const Json&,const Json& params){++settingsWrites;gestures=params.at("gestureSettings");if(params.contains("inputMode"))mode=params.at("inputMode").get<std::string>();return true;};
    c.observeMode=[&](const Json& t)->std::optional<Json>{return Json{{"target",t},{"inputMode",mode},{"gestureSettings",gestures},{"switching",false}};};
    auto settingsRequest=Json{{"target",a},{"gestureSettings",gestures},{"commandId","settings-1"},{"controlVersion",1},{"runtimeInstanceId",epoch}};
    check(c.ModeCall("cast.setInputMode",settingsRequest).status.ok()&&settingsWrites==1,"settings-only route uses exact target and shared owner");
    check(c.ModeCall("cast.setInputMode",settingsRequest).status.ok()&&settingsWrites==1,"settings replay never repeats cancellation");
    auto invalidSettings=settingsRequest;invalidSettings["commandId"]="settings-invalid";invalidSettings["gestureSettings"]["rightHoldMs"]=500;
    check(!c.ModeCall("cast.setInputMode",invalidSettings).status.ok()&&settingsWrites==1,"invalid threshold rejected before owner mutation");
    invalidSettings["gestureSettings"]["rightHoldMs"]=Json::number_unsigned_t(-1);check(!c.ModeCall("cast.setInputMode",invalidSettings).status.ok(),"overflow threshold rejected");
    invalidSettings=settingsRequest;invalidSettings["commandId"]="settings-extra";invalidSettings["gestureSettings"]["extra"]=true;check(c.ModeCall("cast.setInputMode",invalidSettings).status.ok(),"unknown optional settings fields ignored");--settingsWrites;
    invalidSettings=settingsRequest;invalidSettings["commandId"]="settings-stale";invalidSettings["target"]["lifecycleGeneration"]="4";check(!c.ModeCall("cast.setInputMode",invalidSettings).status.ok()&&settingsWrites==1,"stale settings cannot mutate new share");
    settingsRequest["commandId"]="settings-2";settingsRequest["inputMode"]="native";
    check(c.ModeCall("cast.setInputMode",settingsRequest).status.ok()&&mode=="native"&&settingsWrites==2,"mode and settings reach owner together");
    check(c.ModeCall("cast.getInputMode",{{"target",a}}).body.at("gestureSettings")==gestures,"settings readback supports RX and control console");
    settingsRequest["commandId"]="settings-speed";settingsRequest["gestureSettings"]["scrollSpeed"]=2.5;
    check(c.ModeCall("cast.setInputMode",settingsRequest).status.ok()&&gestures.at("scrollSpeed")==2.5&&settingsWrites==3,"gesture speed reaches product owner and readback");
    for(const auto& speed:Json::array({0.49,4.01,"2",true,nullptr})){
        invalidSettings=settingsRequest;invalidSettings["commandId"]="settings-bad-speed";invalidSettings["gestureSettings"]["scrollSpeed"]=speed;
        check(!c.ModeCall("cast.setInputMode",invalidSettings).status.ok()&&settingsWrites==3,"invalid gesture speed cannot mutate owner");
    }
    auto staleRuntime=settingsRequest;staleRuntime["commandId"]="stale-runtime";staleRuntime["runtimeInstanceId"]="00000000-0000-4000-8000-000000000000";
    check(!c.ModeCall("cast.setInputMode",staleRuntime).status.ok()&&settingsWrites==3,"stale runtime cannot mutate new receiver instance");
    auto wrongVersion=settingsRequest;wrongVersion["controlVersion"]=2;check(!c.ModeCall("cast.setInputMode",wrongVersion).status.ok(),"unsupported control version rejected");
    check(!c.ModeCall("nearcast.setInputMode",settingsRequest).status.ok(),"private policy name no longer accepted");
    c.observeMaster=[&]{return Json{{"enabled",masterEnabled},{"revision","1"},{"runtimeInstanceId",epoch}};};
    c.setMasterEnabled=[&](bool enabled){masterEnabled=enabled;
        return TouchbackControl::Result{axent::control::ControlStatus::success(),Json::object()};};
    check(!c.MasterCall("cast.setTouchbackMaster",{{"enabled",false},{"commandId","settings-speed"},{"controlVersion",1},{"runtimeInstanceId",epoch}}).status.ok(),"dedup identity includes method across policy and master");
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
    auto paused=inconsistent;paused["streamId"]=9;paused["receiverOptIn"]=true;paused["controllerRequested"]=true;
    paused["effectiveEnabled"]=false;paused["diagnosticReason"]="INPUT_WINDOW_INACTIVE";
    const auto projectedPause=TouchbackControl::ProjectState(paused);
    check(projectedPause["lifecycleState"]=="active"&&!projectedPause["effectiveEnabled"].get<bool>()&&projectedPause["acceptedInputTypes"]==Json::array({"touch"}),"window pause preserves the valid context and negotiated types without claiming effective input");
    check(axent::control::validate_payload("cast.getTouchbackState",axent::control::PayloadRole::Response,projectedPause),"paused context uses the unchanged R2 response schema");
    const auto observeReady=c.observe;
    c.observe=[&](const Json& t)->std::optional<Json>{auto state=observeReady(t);if(state)state->erase("format");return state;};
    c.typedInputReady=false;
    check(c.Call("cast.setTouchbackEnabled",{{"target",a},{"enabled",true},{"commandId","one"}}).status==axent::control::ControlStatus::not_supported(),"cached enable rechecks current protocol readiness");
    c.typedInputReady=true;
    c.observe=[&](const Json& t)->std::optional<Json>{auto state=observeReady(t);if(state)(*state)["receiverOptIn"]=false;return state;};
    check(c.Call("cast.setTouchbackEnabled",{{"target",a},{"enabled",false},{"commandId","cleanup-without-consent"}}).status.ok(),"revoked local opt-in cannot prevent an authenticated controller from requesting cleanup");
    TouchbackControl asynchronous;auto observation=observeReady(a).value();unsigned asynchronousEvents=0;
    asynchronous.observe=[&](const Json&)->std::optional<Json>{return observation;};
    asynchronous.changed=[&](const Json& event){++asynchronousEvents;check(axent::control::validate_payload("cast.touchbackChanged",axent::control::PayloadRole::Event,event),"asynchronous state follows event schema");};
    asynchronous.Refresh(a);asynchronous.Refresh(a);
    observation["controllerRequested"]=true;observation["lifecycleState"]="opening";asynchronous.Refresh(a);
    check(asynchronousEvents==1,"asynchronous preparation publishes one versioned state change");
    asynchronous.Refresh(a);check(asynchronousEvents==1,"unchanged polling cannot generate duplicate state events");
    auto idle=observation;idle.erase("format");idle.erase("streamId");idle["lifecycleState"]="inactive";idle["effectiveEnabled"]=false;
    const auto projectedIdle=TouchbackControl::ProjectState(idle);
    check(!projectedIdle.contains("format")&&!projectedIdle.contains("streamId")&&projectedIdle["lifecycleState"]=="inactive","pre-open state does not invent a stream format or context");
    auto failed=idle;failed["lifecycleState"]="faulted";failed["diagnosticReason"]="DISABLED";failed["ownerDiagnosticReason"]="REMOTE_INPUT_REJECTED";
    check(TouchbackControl::ProjectState(failed)["diagnosticReason"]=="REMOTE_INPUT_REJECTED","owner failure cannot be overwritten by a disabled gate hint");
    observation=idle;observation["lifecycleState"]="cleanup_blocked";observation["receiverOptIn"]=false;
    asynchronous.typedInputReady=true;unsigned blockedMutations=0;asynchronous.setEnabled=[&](const Json&,bool){++blockedMutations;return true;};
    check(!asynchronous.Call("cast.setTouchbackEnabled",{{"target",a},{"enabled",true},{"commandId","blocked-enable"}}).status.ok()&&blockedMutations==0,"cleanup must finish before a new enable request");
    check(asynchronous.Call("cast.setTouchbackEnabled",{{"target",a},{"enabled",false},{"commandId","blocked-stop"}}).status.ok(),"release and consent revocation remain allowed while cleanup is blocked");
    stale=true;check(c.Snapshot(Json::array({a}))[0]["effectiveEnabled"]==false,"withdrawn target cannot be resurrected from an active cache");
    stale=false;enabledA=true;c.Refresh(a);const auto retirementRevision=c.Snapshot(Json::array({a}))[0]["revision"];
    c.RetainTargets(Json::array({b}));
    check(lastEvent["state"]["target"]==a&&lastEvent["state"]["diagnosticReason"]=="TARGET_RETIRED"&&!lastEvent["state"]["effectiveEnabled"].get<bool>(),"retired route emits a fenced terminal state");
    check(!lastEvent["state"].contains("streamId")&&!lastEvent["state"].contains("format")&&lastEvent["state"]["revision"]!=retirementRevision,"retirement releases context with a new revision");
    std::cout<<"Touchback control: per-route gate, replay, stale fence and AXTP schemas passed\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
