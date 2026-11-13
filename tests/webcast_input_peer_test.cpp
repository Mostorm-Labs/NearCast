#include "webcast/WebCastInputPeer.h"
#include <axent/input/input_stream.hpp>
#include <iostream>
#include <stdexcept>
using namespace nearcast::webcast;
void check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
using Bytes=std::vector<std::uint8_t>;
const Json desktop={{"platform","windows"},{"clientKind","desktop"},{"product","nearhub-cast"},{"displaySurface","monitor"}};
// Independent standard-frame fixture encoder; no production encoding helper is
// used to manufacture the expected server handshake or RPC response.
Bytes frame(unsigned type,const Bytes& payload){
    Bytes b={0x41,0x58,1,std::uint8_t(type),std::uint8_t(payload.size()>>8),std::uint8_t(payload.size()),0,0,0,1,0,1};b.insert(b.end(),payload.begin(),payload.end());
    std::uint16_t crc=0xffff;for(auto value:b){crc^=std::uint16_t(value)<<8;for(unsigned bit=0;bit<8;++bit)crc=std::uint16_t((crc<<1)^((crc&0x8000)?0x1021:0));}
    b.push_back(std::uint8_t(crc>>8));b.push_back(std::uint8_t(crc));return b;
}
Bytes rpc(const Json& j){const auto s=j.dump();Bytes payload={1};payload.insert(payload.end(),s.begin(),s.end());return frame(2,payload);}
Json request(const Bytes& b){check(b.size()>15&&b[3]==2&&b[12]==1,"standard binary JSON RPC");return Json::parse(b.begin()+13,b.end()-2);}
int main(){try{
    std::vector<Bytes> sent;std::vector<Json> texts,events;unsigned faults=0;
    const nearcast::presentation::PresentationControlTarget target{{"share",1},0,1,1};
    WebCastInputPeer peer({"sender",1},"rx-runtime-1",[&](const auto& b){sent.push_back(b);return true;},[&](const auto& j){texts.push_back(j);return true;},[&](const auto& j){events.push_back(j);},[&]{++faults;});
    check(peer.Present(target),"media presentation provides current full target");
    check(peer.Start(100,123),"paired control DC starts standard input client");
    check(peer.SourceInfo(desktop),"explicit desktop monitor source precedes input capability");
    check(sent.size()==1&&sent[0][3]==1&&texts.size()==1&&texts[0]["action"]=="nearcast-input-target","standard OPEN and independent product target descriptor");sent.clear();
    const Json capability={{"capability","input.stream"},{"direction","receiver_to_source"},{"reliability","ordered_reliable"},{"profiles",{"AXTP-TYPED-INPUT-V1"}},{"formats",{"input-sample-v1"}},{"inputTypes",{"touch"}},{"maxDataBytes",4096},{"touch",{{"maxContacts",10}}}};
    for(const auto& classification:Json::array({UnknownWebCastSource(),Json{{"platform","windows"},{"clientKind","web"},{"product","webcast"},{"displaySurface","monitor"}},
        Json{{"platform","windows"},{"clientKind","desktop"},{"product","nearhub-cast"},{"displaySurface","window"}},
        Json{{"platform","macos"},{"clientKind","desktop"},{"product","nearhub-cast"},{"displaySurface","browser"}},
        Json{{"platform","android"},{"clientKind","web"},{"product","nearhub-cast"},{"displaySurface","monitor"}},
        Json{{"platform","android"},{"clientKind","mobile"},{"product","nearhub-cast"},{"displaySurface","window"}},
        Json{{"platform","ios"},{"clientKind","mobile"},{"product","nearhub-cast"},{"displaySurface","monitor"}}})){
        WebCastInputPeer videoOnly({"video",1},"rx-runtime-1",[](const auto&){return true;},[](const auto&){return true;},{},{});
        check(videoOnly.Present(target)&&videoOnly.SourceInfo(classification)&&videoOnly.Source({{"available",true},{"sourceBindingId","native"},{"inputCapability",capability}}),"video-only classification accepted without trusting native capability");
        check(!videoOnly.Binding()->desktopSource&&!videoOnly.Binding()->sourceReady&&!videoOnly.Open(target,"forbidden")&&!videoOnly.RequestConsent(target,"no-prompt"),"web, unknown, windows and tabs never enable input");
    }
    check(peer.Source({{"available",true},{"sourceBindingId","source-1"},{"inputCapability",capability}}),"validated source descriptor installs native limits");
    check(!peer.Open(target,"too-early"),"source and channel alone do not grant APP_READY");
    check(peer.Receive(frame(1,{2,0,1,0,0,4,2,0x10,0,0x1e,1,1,0x0a,2,3,0xe8,0x0b,1,0}),101),"standard ACCEPT");
    check(peer.Receive(rpc({{"sid",""},{"op",0},{"d",{{"axtpVersion","0.18.0-dev.feac6fa2a4b9"}}}}),102),"server Hello");
    check(sent.size()==1&&request(sent[0])["op"]==2&&request(sent[0])["d"]["eventMasks"]=="050101","Identify subscribes only to required state event");sent.clear();
    check(peer.Receive(rpc({{"sid","12345678"},{"op",3},{"d",Json::object()}}),103),"server Identified");
    check(peer.RequestConsent(target,"consent-request"),"authenticated target can request sender consent without an input RPC timeout");
    check(texts.back().at("data").at("controlRequest").at("timeoutMs")==8000&&texts.back().at("data").at("controlRequest").at("requestId")=="consent-request","consent request preserves target, request id and 8 second deadline");
    auto foreign=target;++foreign.bindingGeneration;check(!peer.RequestConsent(foreign,"foreign"),"stale target cannot prompt sender");
    check(peer.Open(target,"open"),"ready typed Touch open");
    auto open=request(sent.back());sent.clear();
    check(open["op"]==7&&open["d"]["method"]=="input.openStream"&&open["d"]["params"]["sourceBindingId"]=="source-1"&&open["d"]["params"]["inputTypes"]==Json::array({"touch"})&&!open["d"]["params"].contains("preferredMode"),"only typed control context crosses RPC");
    const Json result={{"accepted",true},{"streamId",9},{"format","input-sample-v1"},{"acceptedInputTypes",{"touch"}},{"maxDataBytes",4096},{"touch",{{"maxContacts",10}}},{"revision","1"}};
    check(peer.Receive(rpc({{"sid","12345678"},{"op",8},{"d",{{"id",open["d"]["id"]},{"status",{{"ok",true},{"code",0}}},{"result",result}}}}),104),"matching open completes");
    check(peer.Receive(rpc({{"sid","12345678"},{"op",7},{"d",{{"id",44},{"method","cast.getControlCapabilities"},{"params",Json::object()}}}}),104),"TX can issue an independent product control request");
    check(!events.empty()&&events.back()["method"]=="cast.getControlCapabilities","product request is dispatched on the owner lane");
    check(peer.Respond("44","cast.getControlCapabilities",{{"fixture","opaque-object"}},Json::object()),"product result objects serialize through standard RPC response");
    check(request(sent.back())["d"]["result"]["fixture"]=="opaque-object","response preserves JSON object fields");sent.clear();
    TouchbackFrame touch;touch.cursor=1000;TouchbackRecord a;a.contactId=7;a.phase=TouchbackPhase::Down;a.x=100;a.y=200;auto b=a;b.contactId=8;touch.records={a,b};
    check(peer.Send(target,touch)&&sent.size()==1&&sent[0].size()==45,"actual peer sends one complete two-finger frame");
    axent::input::FrameDecoder decoder;std::optional<axent::input::Packet> packet;
    check(decoder.consume(sent[0],packet)&&packet&&packet->stream_id==9&&packet->sequence==1&&packet->sample.contacts.size()==2,"independent Axent boundary decodes actual producer output");sent.clear();
    check(peer.Close(target,"close","requested"),"control close begins");auto close=request(sent.back());sent.clear();
    check(!peer.Send(target,touch)&&close["d"]["params"]["streamId"]==9&&!close["d"]["params"].contains("epoch"),"close fences sample and carries only current context");
    check(peer.Receive(rpc({{"sid","12345678"},{"op",8},{"d",{{"id",close["d"]["id"]},{"status",{{"ok",true},{"code",0}}},{"result",{{"streamId",9},{"closed",true},{"revision","2"}}}}}}),105)&&peer.Binding()->state==TouchbackStreamState::Bound,"confirmed native close completes bound lifecycle");
    check(faults==0,"normal lifecycle does not retire media/control transport");
    check(peer.Open(target,"blocked-open"),"a new prepare may begin after confirmed cleanup");const auto blocked=request(sent.back());sent.clear();
    check(peer.Receive(rpc({{"sid","12345678"},{"op",8},{"d",{{"id",blocked["d"]["id"]},{"status",{{"ok",false},{"code",15},{"details",{{"cleanupPending",true}}}}}}}}),106),"prepare failure preserves structured error");
    check(peer.Binding()->state==TouchbackStreamState::CleanupBlocked&&!peer.Open(target,"unsafe-reopen"),"failed prepare with unconfirmed release cannot be hidden as a retryable inactive state");
    for(unsigned change=0;change<6;++change){
        sent.clear();unsigned invalidated=0;
        WebCastInputPeer changed({"sender",2},"rx-runtime-1",[&](const auto& bytes){sent.push_back(bytes);return true;},[](const auto&){return true;},{},[&]{++invalidated;});
        Json source={{"available",true},{"sourceBindingId","source-1"},{"geometryRevision","1"},{"inputCapability",capability}};
        check(changed.Present(target)&&changed.Start(100,123)&&changed.SourceInfo(desktop)&&changed.Source(source),"independent geometry owner starts");sent.clear();
        check(changed.Receive(frame(1,{2,0,1,0,0,4,2,0x10,0,0x1e,1,1,0x0a,2,3,0xe8,0x0b,1,0}),101)&&changed.Receive(rpc({{"sid",""},{"op",0},{"d",Json::object()}}),102)&&changed.Receive(rpc({{"sid","12345678"},{"op",3},{"d",Json::object()}}),103),"independent source handshake");
        check(changed.Open(target,"changed-open"),"context prepare before source change");const auto prepare=request(sent.back());sent.clear();
        const auto prepared=rpc({{"sid","12345678"},{"op",8},{"d",{{"id",prepare["d"]["id"]},{"status",{{"ok",true},{"code",0}}},{"result",result}}}});
        if(change!=5)check(changed.Receive(prepared,104),"source context activates");
        if(change==0)source["geometryRevision"]="2";
        else if(change==1)source["inputCapability"]["touch"]["maxContacts"]=2;
        else if(change==2){source["available"]=false;source["sourceBindingId"]=nullptr;source["geometryRevision"]=nullptr;}
        else source["sourceBindingId"]="source-2";
        check(changed.Source(source)&&invalidated==0&&!changed.Send(target,touch),"valid source changes fence input without destroying the authenticated channel");
        if(change==5)check(changed.Receive(prepared,104),"late prepare success is retained only for cleanup after source replacement");
        check(changed.Binding()->state==TouchbackStreamState::CleanupBlocked&&changed.Binding()->transportReady&&!changed.Open(target,"premature"),"source change cannot reopen before confirmed native cleanup");
        check(changed.Close(target,"source-close","route_changed"),"old source remains addressable for explicit cleanup");auto release=request(sent.back());sent.clear();
        // Availability may recover repeatedly while native cleanup is pending.
        source["available"]=true;source["sourceBindingId"]="source-latest";source["geometryRevision"]="3";
        check(changed.Source(source)&&changed.Binding()->state==TouchbackStreamState::Closing,"latest source is staged without losing the in-flight close");
        if(change==4){
            check(changed.Receive(rpc({{"sid","12345678"},{"op",8},{"d",{{"id",release["d"]["id"]},{"status",{{"ok",false},{"code",15},{"details",{{"cleanupPending",true}}}}}}}}),105),"failed release preserves cleanup ownership");
            check(changed.Binding()->state==TouchbackStreamState::CleanupBlocked&&!changed.Open(target,"unsafe-retry"),"release failure never activates a new source");
            check(changed.Close(target,"source-close-retry","route_changed"),"explicit release retry uses the same old stream");release=request(sent.back());sent.clear();
        }
        check(changed.Receive(rpc({{"sid","12345678"},{"op",8},{"d",{{"id",release["d"]["id"]},{"status",{{"ok",true},{"code",0}}},{"result",{{"streamId",9},{"closed",true},{"revision","2"}}}}}}),106),"source cleanup confirmation remains on the original session");
        check(changed.Binding()->state==TouchbackStreamState::Bound&&changed.Binding()->sourceBindingId=="source-latest"&&changed.Open(target,"recovered"),"Enable can open the latest source after cleanup without reconnecting media");
        const auto reopened=request(sent.back());sent.clear();check(reopened["d"]["params"]["sourceBindingId"]=="source-latest","recovery uses the latest source binding");
        auto next=result;next["streamId"]=10;if(change==1)next["touch"]["maxContacts"]=2;
        check(changed.Receive(rpc({{"sid","12345678"},{"op",8},{"d",{{"id",reopened["d"]["id"]},{"status",{{"ok",true},{"code",0}}},{"result",next}}}}),107)&&changed.Send(target,touch)&&invalidated==0,"fresh contact lifecycle works on a new stream in the original session");
    }

    for(bool includeTouch:{false,true}){
        sent.clear();WebCastInputPeer mousePeer({"mouse",1},"rx-runtime-1",[&](const auto& bytes){sent.push_back(bytes);return true;},[](const auto&){return true;},{},{});
        auto cap=capability;cap["inputTypes"]=includeTouch?Json::array({"touch","mouse"}):Json::array({"mouse"});if(!includeTouch)cap.erase("touch");
        cap["mouse"]={{"buttonsMask",31},{"modifierMask",15},{"allowChords",true},{"wheelUnits",{"detent120","regionQ16_16"}},{"continuousScroll",true}};
        check(mousePeer.Present(target)&&mousePeer.Start(100,123)&&mousePeer.SourceInfo(desktop)&&mousePeer.Source({{"available",true},{"sourceBindingId","mouse-source"},{"inputCapability",cap}}),"Mouse capability installs");sent.clear();
        check(mousePeer.Receive(frame(1,{2,0,1,0,0,4,2,0x10,0,0x1e,1,1,0x0a,2,3,0xe8,0x0b,1,0}),101)&&mousePeer.Receive(rpc({{"sid",""},{"op",0},{"d",Json::object()}}),102)&&mousePeer.Receive(rpc({{"sid","12345678"},{"op",3},{"d",Json::object()}}),103),"Mouse peer handshake");
        check(mousePeer.Open(target,"mouse-open"),"Mouse peer opens");const auto q=request(sent.back());sent.clear();const auto& params=q["d"]["params"];
        check(params["inputTypes"]==cap["inputTypes"]&&params["mouse"]["modifierMask"]==0&&params["mouse"]["wheelUnits"]==Json::array({"detent120"}),"request reflects real RX capture constraints");
        auto accepted=result;accepted["streamId"]=11;accepted["acceptedInputTypes"]=cap["inputTypes"];accepted["mouse"]=params["mouse"];if(!includeTouch)accepted.erase("touch");
        check(mousePeer.Receive(rpc({{"sid","12345678"},{"op",8},{"d",{{"id",q["d"]["id"]},{"status",{{"ok",true},{"code",0}}},{"result",accepted}}}}),104),"Mouse accepted response");
        TouchbackFrame event;event.inputType=axent::input::Type::Mouse;event.cursor=1000;event.mouse.kind=axent::input::MouseKind::Buttons;event.mouse.buttons=1;event.mouse.x=12345;event.mouse.y=54321;
        check(mousePeer.Send(target,event)&&sent.size()==1,"Mouse sends one standard frame");
        axent::input::FrameDecoder wire;std::optional<axent::input::Packet> decoded;
        check(wire.consume(sent.back(),decoded)&&decoded&&decoded->sample.type==axent::input::Type::Mouse&&decoded->sample.mouse.buttons==1&&decoded->sample.mouse.x==12345&&decoded->sequence==1,"actual peer bytes decode as Mouse");
    }
    sent.clear();WebCastInputPeer converted({"converted",1},"rx-runtime-1",[&](const auto& bytes){sent.push_back(bytes);return true;},[](const auto&){return true;},{},{});
    auto mixed=capability;mixed["inputTypes"]={"touch","mouse"};mixed["mouse"]={{"buttonsMask",31},{"modifierMask",0},{"allowChords",true},{"wheelUnits",{"detent120"}},{"continuousScroll",false}};
    check(converted.Present(target)&&converted.Start(100,123)&&converted.SourceInfo(desktop)&&converted.Source({{"available",true},{"sourceBindingId","conversion-source"},{"inputCapability",mixed}}),"conversion has real Mouse source");sent.clear();
    check(converted.Receive(frame(1,{2,0,1,0,0,4,2,0x10,0,0x1e,1,1,0x0a,2,3,0xe8,0x0b,1,0}),101)&&converted.Receive(rpc({{"sid",""},{"op",0},{"d",Json::object()}}),102)&&converted.Receive(rpc({{"sid","12345678"},{"op",3},{"d",Json::object()}}),103),"conversion handshake");
    check(converted.Open(target,"conversion-open",true),"explicit conversion opens Mouse-only");auto convertedOpen=request(sent.back());sent.clear();
    check(convertedOpen["d"]["params"]["inputTypes"]==Json::array({"mouse"})&&!convertedOpen["d"]["params"].contains("touch"),"conversion does not negotiate or leak raw Touch");
    auto convertedResult=result;convertedResult["streamId"]=21;convertedResult["acceptedInputTypes"]={"mouse"};convertedResult.erase("touch");convertedResult["mouse"]=convertedOpen["d"]["params"]["mouse"];
    check(converted.Receive(rpc({{"sid","12345678"},{"op",8},{"d",{{"id",convertedOpen["d"]["id"]},{"status",{{"ok",true},{"code",0}}},{"result",convertedResult}}}}),104),"conversion accepted");
    check(converted.Close(target,"mode-close","requested"),"mode change closes old stream");auto modeClose=request(sent.back());sent.clear();
    check(!converted.Open(target,"unsafe-native"),"mode cannot change while cleanup is pending");
    check(converted.Receive(rpc({{"sid","12345678"},{"op",8},{"d",{{"id",modeClose["d"]["id"]},{"status",{{"ok",true},{"code",0}}},{"result",{{"streamId",21},{"closed",true},{"revision","3"}}}}}}),105),"mode close confirmed");
    check(converted.Open(target,"native-again"),"can restore native after confirmed cleanup");
    check(request(sent.back())["d"]["params"]["inputTypes"]==Json::array({"touch","mouse"}),"native reopen restores source types after Mouse-only stream");
    auto window=desktop;window["displaySurface"]="window";
    check(converted.SourceInfo(window)&&!converted.Binding()->desktopSource&&converted.Binding()->sourceChanged&&!converted.Send(target,touch),"classification change fences even an in-flight native open");
    auto mac=desktop;mac["platform"]="macos";check(FullScreenWebCastInputSource(mac),"macOS desktop monitor is an eligible category");
    auto phone=desktop;phone["platform"]="android";check(!FullScreenWebCastInputSource(phone),"desktop kind cannot authorize an unsupported platform");
    phone["clientKind"]="mobile";
    check(FullScreenWebCastInputSource(phone),"Android native client full screen is eligible");
    std::vector<Bytes> androidSent;
    WebCastInputPeer androidPeer({"android",1},"rx-runtime-1",[&](const auto& bytes){androidSent.push_back(bytes);return true;},[](const auto&){return true;},{},{});
    check(androidPeer.Present(target)&&androidPeer.SourceInfo(phone)&&androidPeer.Start(100,123),"Android classification binds authenticated peer");
    check(androidPeer.Binding()->desktopSource&&!androidPeer.Binding()->sourceReady&&!androidPeer.Open(target,"classification-only"),"Android classification alone cannot open input");
    check(androidPeer.Receive(frame(1,{2,0,1,0,0,4,2,0x10,0,0x1e,1,1,0x0a,2,3,0xe8,0x0b,1,0}),101)&&androidPeer.Receive(rpc({{"sid",""},{"op",0},{"d",Json::object()}}),102)&&androidPeer.Receive(rpc({{"sid","12345678"},{"op",3},{"d",Json::object()}}),103),"Android uses unchanged AXTP handshake");
    check(androidPeer.Source({{"available",false},{"sourceBindingId",nullptr},{"disabledReason","LOCAL_INPUT_DISABLED"},{"inputCapability",capability}})&&androidPeer.RequestConsent(target,"android-permission")&&!androidPeer.Open(target,"denied"),"Android still requires sender permission");
    check(androidPeer.Source({{"available",true},{"sourceBindingId","android-display"},{"displaySurface","monitor"},{"inputCapability",capability}})&&androidPeer.Open(target,"android-open"),"Android native input capability permits open");
    const auto androidOpen=request(androidSent.back());auto androidResult=result;androidResult["streamId"]=31;
    check(androidPeer.Receive(rpc({{"sid","12345678"},{"op",8},{"d",{{"id",androidOpen["d"]["id"]},{"status",{{"ok",true},{"code",0}}},{"result",androidResult}}}}),104)&&androidPeer.Send(target,touch),"Android confirmed stream carries typed Touch");
    phone["clientKind"]="web";
    check(androidPeer.SourceInfo(phone)&&!androidPeer.Send(target,touch)&&!androidPeer.Open(target,"web-reopen"),"Android browser cannot inherit native input");
    std::cout<<"Production peer handshake, source binding, open, two-finger sample and confirmed close passed\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
