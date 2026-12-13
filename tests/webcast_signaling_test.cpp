#include "webcast/WebCastSignaling.h"
#include "webcast/TouchbackCapabilities.h"
#include <iostream>
#include <stdexcept>
using namespace nearcast::webcast;
static void check(bool ok, const char* text) { if (!ok) throw std::runtime_error(text); }
static const Effect& one(const Effects& effects, EffectKind kind) {
    const Effect* found = nullptr;
    for (const auto& effect : effects) if (effect.kind == kind) {
        check(!found, "effect must be unique"); found = &effect;
    }
    if(!found) throw std::runtime_error("expected effect missing, kind="+std::to_string(static_cast<int>(kind)));
    return *found;
}
static Json created(std::string room = "room", std::string host = "host") {
    return {{"type","created"},{"roomId",room},{"userId",host},{"hostUserId",host},{"pairCode","2234"},{"maxMembers",32}};
}
static Json joined(std::string peer) { return {{"type","joined"},{"roomId","room"},{"hostUserId","host"},{"userId",peer},{"userName","Sender"}}; }
static Json description(std::string type) { return {{"type",type},{"sdp","v=0\r\n"}}; }
static void ready(WebCastSignaling& session) {
    session.SocketOpened(0);
    session.Receive(session.Snapshot().socketEpoch, created().dump());
}
static PeerKey join(WebCastSignaling& session, std::string id) {
    auto effects = session.Receive(session.Snapshot().socketEpoch, joined(id).dump());
    return one(effects, EffectKind::PeerOpened).peer;
}
static void checkSignalingRecovery() {
    WebCastSignaling setup;
    setup.SocketOpened(1);
    const auto oldEpoch=setup.Snapshot().socketEpoch;
    setup.Tick(1);
    setup.Receive(oldEpoch,R"({"type":"ping","ts":100})");
    check(setup.Tick(10000).empty(),"heartbeats do not advance an unfinished cloud room");
    setup.Tick(10001);
    check(setup.Snapshot().state==SignalingState::Offline&&!setup.Snapshot().codeAvailable,
        "an open cloud socket with no room response must time out");
    check(setup.Receive(oldEpoch,created().dump()).empty(),"late room response cannot make the expired socket ready");
    check(one(setup.SocketOpened(12001),EffectKind::SocketSend).payload["type"]=="create_room",
        "replacement connection creates a fresh room");
    setup.Receive(setup.Snapshot().socketEpoch,R"({"type":"error","reason":"code_generation_failed"})");
    setup.Tick(12002);
    check(setup.Snapshot().state==SignalingState::Offline,"a rejected room retries even while the socket is still open");

    WebCastSignaling resumed;
    ready(resumed);
    const auto peer=join(resumed,"retained-sender");
    resumed.ChannelState(peer,true);
    resumed.Receive(resumed.Snapshot().socketEpoch,R"({"type":"reconnection_token","token":"fixture-resume-token"})");
    resumed.SocketClosed(resumed.Snapshot().socketEpoch,true);
    resumed.SocketOpened(20000);
    const auto resumedEpoch=resumed.Snapshot().socketEpoch;
    resumed.Receive(resumedEpoch,R"({"type":"restored","roomId":"room","userId":"host","hostUserId":"host"})");
    resumed.Tick(20001);
    check(one(resumed.Tick(30001),EffectKind::SocketSend).payload["type"]=="refresh_code",
        "a missing code response after restoration retries in the same room");
    check(one(resumed.Tick(40001),EffectKind::SocketSend).payload["type"]=="refresh_code"&&resumed.Peers()==std::vector<PeerKey>{peer},
        "code retries preserve the active sender");
    resumed.Receive(resumedEpoch,R"({"type":"member_left","roomId":"room","userId":"retained-sender"})");
    resumed.Tick(50001);
    check(resumed.Snapshot().state==SignalingState::Offline&&resumed.Snapshot().tokenAvailable,
        "an idle restored room without a code reconnects with its resume token");
    check(resumed.SocketOpened(52001).empty(),"known room is restored before allocating a fresh one");
    const auto recoveredEpoch=resumed.Snapshot().socketEpoch;
    resumed.Receive(recoveredEpoch,R"({"type":"restored","roomId":"room","userId":"host","hostUserId":"host"})");
    resumed.Receive(recoveredEpoch,R"({"type":"code_updated","roomId":"room","pairCode":"3489"})");
    check(resumed.Tick(52002).empty()&&resumed.PrivatePairCode()=="3489","confirmed code stops the recovery retries");

    WebCastSignaling rotation;
    ready(rotation);
    const auto rotationEpoch=rotation.Snapshot().socketEpoch;
    join(rotation,"rotating-sender");rotation.Tick(1);
    check(rotation.PrivatePairCode()=="2234"&&rotation.Tick(10000).empty(),
        "normal code rotation can finish before the reply deadline");
    check(one(rotation.Tick(10001),EffectKind::SocketSend).payload["type"]=="refresh_code"&&rotation.PrivatePairCode().empty(),
        "a missing post-join rotation reply withdraws the stale code and requests a fresh one");
    rotation.Receive(rotationEpoch,R"({"type":"code_updated","roomId":"room","pairCode":"4567"})");
    check(rotation.Tick(10002).empty()&&rotation.PrivatePairCode()=="4567"&&rotation.Snapshot().peers==1,
        "the authoritative replacement code restores new joins and preserves the sender");

    WebCastSignaling idle;
    ready(idle);
    const auto idleEpoch=idle.Snapshot().socketEpoch;
    for(std::uint64_t now=5000;now<=50000;now+=5000) {
        join(idle,"repeat-sender");
        idle.Receive(idleEpoch,R"({"type":"code_updated","roomId":"room","pairCode":"2234"})");
        idle.Receive(idleEpoch,R"({"type":"member_left","roomId":"room","userId":"repeat-sender"})");
        idle.Receive(idleEpoch,R"({"type":"ping","ts":100})");
        check(idle.Tick(now).empty()&&idle.Snapshot().peers==0&&idle.Snapshot().codeAvailable,
            "repeated joins and a live heartbeat leave the room ready");
    }
    check(one(idle.Tick(80000),EffectKind::SocketSend).payload["type"]=="ping",
        "an otherwise silent socket is probed before recovery");
    idle.Receive(idleEpoch,R"({"type":"pong","ts":80000})");
    check(idle.Tick(85000).empty()&&idle.Snapshot().codeAvailable,"the probe response keeps an idle room ready");
    check(one(idle.Tick(115000),EffectKind::SocketSend).payload["type"]=="ping","subsequent silence probes again");
    idle.Tick(120000);
    check(idle.Snapshot().state==SignalingState::Offline&&!idle.Snapshot().codeAvailable,
        "an unanswered idle probe retires the stale connection and code");
}
int main() { try {
    checkSignalingRecovery();
    // A sender's joined.userId must never replace the receiver's own identity.
    WebCastSignaling session("Native receiver");
    auto start = session.SocketOpened(100);
    check(one(start,EffectKind::SocketSend).payload == Json({{"type","create_room"},{"name","Native receiver"},{"maxMembers",32}}),
        "open must create room with an ingress budget independent of visible capacity");
    auto epoch = session.Snapshot().socketEpoch;
    session.Receive(epoch, R"({"type":"reconnection_token","token":"private-test-token"})");
    check(session.Receive(epoch, created("bad","wrong").dump()).size() == 2, "well-formed initial created is accepted");
    // Use a fresh model for the reference room fixtures.
    WebCastSignaling s; ready(s); epoch = s.Snapshot().socketEpoch;
    check(s.Snapshot().state == SignalingState::Ready && s.PrivatePairCode() == "2234", "created publishes private pair code");
    check(one(s.RefreshCode(),EffectKind::SocketSend).payload==Json({{"type","refresh_code"},{"roomId","room"},{"userId","host"},{"hostUserId","host"}}),"presentation-ready refresh keeps authoritative receiver context");
    check(s.PrivatePairCode()=="2234","requesting refresh cannot invent a code before authoritative reply");
    auto a = join(s,"a"); auto b = join(s,"b");
    check(s.Receive(epoch,joined("a").dump()).empty(), "duplicate joined is idempotent");
    auto answer = one(s.SendSignal(a,"answer",description("answer")),EffectKind::SocketSend).payload;
    check(answer["targetId"] == "a" && answer["userId"] == "host" && answer["hostUserId"] == "host", "reply uses receiver identity after sender joined");
    check(s.Receive(epoch, R"({"type":"code_updated","roomId":"room","pairCode":"7788"})").size() == 1 && s.PrivatePairCode() == "7788", "code rotates after join");
    check(s.Receive(epoch, R"({"type":"code_updated","roomId":"other","pairCode":"9999"})").empty() && s.PrivatePairCode() == "7788", "foreign room code cannot overwrite current code");
    Json offer={{"type","offer"},{"roomId","room"},{"hostUserId","host"},{"targetId","host"},{"userId","a"},{"offer",description("offer")}};
    check(one(s.Receive(epoch,offer.dump()),EffectKind::RemoteSignal).peer == a, "initial data-only offer routes to exact peer");
    offer["userId"]="stranger"; check(s.Receive(epoch,offer.dump()).empty(), "unjoined peer has no signaling authority");
    offer["userId"]="a"; offer["roomId"]="other"; check(s.Receive(epoch,offer.dump()).empty(), "foreign room signal rejected");
    s.ChannelState(a,true);
    Json origin={{"action","nearcast-source"},{"data",{{"version",1},{"roomId","room"},{"senderUserId","a"},{"receiverUserId","host"},{"revision","1"},
        {"source",{{"platform","windows"},{"clientKind","desktop"},{"product","nearhub-cast"},{"displaySurface","monitor"}}}}}};
    check(s.SourceInfo(a).at("clientKind")=="unknown","legacy sender starts unknown");
    check(!s.ShareSelection(a).has_value(),"data-only connection has no selected capture surface");
    check(one(s.ReceiveData(a,origin.dump()),EffectKind::SourceInfo).payload==origin["data"]["source"],"classification travels independently of input authorization");
    check(s.ShareSelection(a)==true&&!s.ShareSelection(b).has_value(),"a captured surface confirms selection only for its own peer");
    check(s.ReceiveData(a,origin.dump()).empty(),"metadata replay is idempotent");
    auto badOrigin=origin;badOrigin["data"]["senderUserId"]="b";badOrigin["data"]["revision"]="2";
    check(s.ReceiveData(a,badOrigin.dump()).empty(),"source cannot claim another sender");
    for(const auto field:{"platform","clientKind","displaySurface"}){badOrigin=origin;badOrigin["data"]["revision"]="2";badOrigin["data"]["source"][field]="invalid";check(s.ReceiveData(a,badOrigin.dump()).empty(),"invalid source enums rejected");}
    for(const auto revision:{"0","01","-1","18446744073709551616"}){badOrigin=origin;badOrigin["data"]["revision"]=revision;check(s.ReceiveData(a,badOrigin.dump()).empty(),"stale and malformed revisions cannot replace source");}
    badOrigin=origin;badOrigin["data"]["roomId"]="foreign";badOrigin["data"]["revision"]="2";check(s.ReceiveData(a,badOrigin.dump()).empty(),"foreign room source rejected");
    check(s.SourceInfo(b).at("clientKind")=="unknown","one sender cannot classify another peer");
    s.ChannelState(a,false);check(s.ReceiveData(a,origin.dump()).empty(),"closed channel has no source authority");s.ChannelState(a,true);
    check(s.SourceInfo(a)==origin["data"]["source"],"channel replacement retains media peer source");
    auto android=origin;android["data"]["revision"]="2";android["data"]["source"]["platform"]="android";android["data"]["source"]["clientKind"]="mobile";
    check(one(s.ReceiveData(a,android.dump()),EffectKind::SourceInfo).payload==android["data"]["source"],"Android mobile classification reaches exact admitted peer");
    Json source={{"action","nearcast-input-source"},{"data",{
        {"version",1},{"contractFingerprint",WebCastTouchbackCapabilities().contractFingerprint},
        {"roomId","room"},{"senderUserId","a"},{"receiverUserId","host"},{"available",true},
        {"sourceBindingId","source-1"},{"geometryRevision","geometry-1"},{"disabledReason",nullptr},
        {"inputCapability",{{"capability","input.stream"},{"direction","receiver_to_source"},{"reliability","ordered_reliable"},{"profiles",{"AXTP-TYPED-INPUT-V1"}},{"formats",{"input-sample-v1"}},{"inputTypes",{"touch"}},{"maxDataBytes",4096},{"touch",{{"maxContacts",10}}}}}}}};
    check(one(s.ReceiveData(a,source.dump()),EffectKind::ControlMessage).payload==source,"only authenticated media source descriptor reaches the owner");
    auto consentSource=source;consentSource["data"]["displaySurface"]="monitor";consentSource["data"]["controlConsent"]={{"requestId","consent-1"},{"status","pending"}};
    check(one(s.ReceiveData(a,consentSource.dump()),EffectKind::ControlMessage).payload==consentSource,"authenticated consent status reaches product owner without changing typed capability");
    for(const auto& invalid:Json::array({Json{{"requestId","consent-1"},{"status","arbitrary"}},Json{{"requestId",10},{"status","accepted"}},Json::array()})){
        auto malformed=consentSource;malformed["data"]["controlConsent"]=invalid;check(s.ReceiveData(a,malformed.dump()).empty(),"malformed permission status cannot reach owner");
    }
    auto foreignSource=source;foreignSource["data"]["senderUserId"]="b";
    check(s.ReceiveData(a,foreignSource.dump()).empty(),"another joined sender cannot claim this control channel source");
    foreignSource=source;foreignSource["data"]["roomId"]="other";
    check(s.ReceiveData(a,foreignSource.dump()).empty(),"source from foreign room rejected");
    foreignSource=source;foreignSource["data"]["contractFingerprint"]="old";
    check(s.ReceiveData(a,foreignSource.dump()).empty(),"mismatched contract source rejected");
    Json share={{"action","nearcast-share-state"},{"data",{{"version",1},{"roomId","room"},{"senderUserId","a"},{"receiverUserId","host"},{"revision","0"},{"sharing",false}}}};
    check(one(s.ReceiveData(a,share.dump()),EffectKind::ShareState).payload["sharing"]==false,"initial idle share state belongs to exact admitted peer");
    check(s.ShareSelection(a)==false,"explicit idle supersedes previously reported capture surface");
    check(s.ReceiveData(a,share.dump()).empty(),"duplicate share revision is idempotent");
    auto badShare=share;badShare["data"]["senderUserId"]="b";badShare["data"]["revision"]="1";
    check(s.ReceiveData(a,badShare.dump()).empty(),"share identity cannot claim another peer");
    for(const auto revision:{"01","-1","18446744073709551616","garbage"}){badShare=share;badShare["data"]["revision"]=revision;check(s.ReceiveData(a,badShare.dump()).empty(),"invalid decimal share revision rejected");}
    share["data"]["revision"]="1";share["data"]["sharing"]=true;
    check(one(s.ReceiveData(a,share.dump()),EffectKind::ShareState).payload["sharing"]==true,"new revision begins media without reopening peer");
    check(s.ShareSelection(a)==true,"explicit start confirms selection before media arrives");
    s.ChannelState(a,false);s.ChannelState(a,true);
    check(s.ReceiveData(a,share.dump()).empty(),"channel replacement does not reset share revision");
    share["data"]["revision"]="2";share["data"]["sharing"]=false;
    check(one(s.ReceiveData(a,share.dump()),EffectKind::ShareState).peer==a,"stop preserves exact peer identity");
    share["data"]["revision"]="1";share["data"]["sharing"]=true;
    check(s.ReceiveData(a,share.dump()).empty()&&s.Snapshot().peers==2,"stale start cannot resurrect stopped share or evict another peer");
    s.ChannelState(a,false);
    auto stoppedOffer=offer;stoppedOffer["roomId"]="room";
    stoppedOffer["offer"]={{"type","offer"},{"sdp","v=0\r\na=x-nearcast-share-state:3 0\r\nm=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n"}};
    auto stopEffects=s.Receive(epoch,stoppedOffer.dump());
    check(one(stopEffects,EffectKind::ShareState).payload["sharing"]==false&&one(stopEffects,EffectKind::RemoteSignal).peer==a,"WSS SDP transaction carries stop even while input channel is closed");
    check(s.Receive(epoch,stoppedOffer.dump()).size()==1,"duplicate SDP revision does not repeat presentation cleanup");
    s.ChannelState(a,true);
    Json dc={{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",description("offer")}}}};
    check(one(s.ReceiveData(a,dc.dump()),EffectKind::RemoteSignal).payload["type"]=="offer", "media renegotiation over DataChannel is retained");
    check(s.ReceiveData(a,R"({"action":"axtp-control","id":"open-1","method":"input.openStream","params":{"streamKind":"touchback"}})").empty(),"retired private AXTP text envelope cannot reach the input owner");
    const auto target=s.SendProductMessage(a,"nearcast-input-target",{{"version",1}});
    check(one(target,EffectKind::DataSend).payload["action"]=="nearcast-input-target","product descriptor remains text, independently of binary AXTP RPC");
    auto dataAnswer=one(s.SendSignal(a,"answer",description("answer")),EffectKind::DataSend);
    check(dataAnswer.payload["action"]=="webrtc-signal", "ready channel preferred");
    check(one(s.DataSendFailed(dataAnswer),EffectKind::SocketSend).payload["targetId"]=="a", "failed data send falls back with room context");
    s.ChannelState(a,true); // A later channel-open callback permits P2P leave again.
    auto close=s.Retire(a);
    check(one(close,EffectKind::SocketSend).payload["type"]=="kick_member" && one(close,EffectKind::DataSend).payload["action"]=="leave", "retirement changes cloud membership as well as P2P state");
    check(one(close,EffectKind::PeerClosed).peer==a && s.Snapshot().peers==1, "retirement isolates the other peer");
    check(s.ReceiveData(a,dc.dump()).empty() && s.Retire(a).empty(), "retired handle cannot issue duplicate or stale commands");
    check(s.Receive(epoch,joined("a").dump()).empty(), "pending kick fences a premature same-ID rejoin");
    s.Receive(epoch,R"({"type":"member_left","userId":"a"})");
    auto a2=join(s,"a"); check(a2.generation!=a.generation&&!s.ShareSelection(a2).has_value(), "rejoin receives a fresh generation with no inherited selection");
    check(s.SendSignal(a,"answer",description("answer")).empty(), "old callback cannot signal new generation");
    s.Receive(epoch,R"({"type":"reconnection_token","token":"sensitive-token"})");
    check(s.SocketClosed(epoch,true).empty() && s.Snapshot().peers==2, "WSS loss alone preserves P2P peers");
    check(s.PrivatePairCode().empty() && s.SendSignal(b,"answer",description("answer")).empty(), "unconfirmed session gates code and WSS signaling");
    check(s.RefreshCode().empty(),"offline cannot publish a refresh into an unconfirmed room");
    auto restore=s.SocketOpened(1000); auto nextEpoch=s.Snapshot().socketEpoch;
    check(restore.empty() && nextEpoch>epoch, "token reconnect waits for confirmation, not duplicate room creation");
    check(s.RefreshCode().empty(),"awaiting restoration cannot refresh before identity confirmation");
    check(s.Receive(epoch,R"({"type":"member_left","userId":"b"})").empty() && s.Snapshot().peers==2, "old socket callback cannot remove current peer");
    check(s.Tick(3999).empty(), "restore timeout is bounded and monotonic");
    auto restored=s.Receive(nextEpoch,R"({"type":"restored","roomId":"room","userId":"host","hostUserId":"host","needsRenegotiation":true})");
    check(one(restored,EffectKind::Restored).payload["needsRenegotiation"]==true && s.Snapshot().peers==2, "same receiver/room restored preserves exact peers");
    check(one(restored,EffectKind::SocketSend).payload["type"]=="refresh_code", "restoration refreshes code not sent in restored");
    s.SocketClosed(nextEpoch,true); s.SocketOpened(5000);
    auto expired=s.Tick(8000);
    check(one(expired,EffectKind::SocketSend).payload["type"]=="create_room" && s.Snapshot().peers==0, "lost session retires all old peers before fresh room");
    auto current=s.Snapshot().socketEpoch;
    check(s.Receive(current,R"({"type":"restored","roomId":"room","userId":"host","hostUserId":"host"})").empty(), "late restore cannot resurrect expired session");
    s.Receive(current,created().dump()); auto c=join(s,"c");
    s.ChannelState(c,true); s.SocketClosed(current,true);
    check(one(s.SendSignal(c,"answer",description("answer")),EffectKind::DataSend).peer==c, "existing P2P channel remains independent of WSS loss");
    check(one(s.Retire(c),EffectKind::PeerClosed).peer==c, "local stop while offline immediately fences peer");
    s.SocketOpened(9000);
    auto recovered=s.Receive(s.Snapshot().socketEpoch,R"({"type":"restored","roomId":"room","userId":"host","hostUserId":"host"})");
    bool kick=false; for(auto& e:recovered) if(e.kind==EffectKind::SocketSend && e.payload["type"]=="kick_member") kick=true;
    check(kick,"deferred kick reaches authoritative room after restoration");
    auto ping=s.Receive(s.Snapshot().socketEpoch,R"({"type":"ping","ts":9007199254740993})");
    check(one(ping,EffectKind::SocketSend).payload["ts"].get<std::uint64_t>()==9007199254740993ULL,"heartbeat integer preserves 64-bit value");
    for(const auto& text:{"null","[]","{bad","{\"type\":42}","{\"type\":\"joined\",\"userId\":{}}"}) check(s.Receive(s.Snapshot().socketEpoch,text).empty(),"malformed JSON fails closed without exceptions");
    check(s.Receive(s.Snapshot().socketEpoch,std::string(1024*1024+1,' ')).empty(),"oversized signaling rejected");
    auto stopped=s.Stop(); check(s.Snapshot().state==SignalingState::Stopped && !s.Snapshot().tokenAvailable,"stop clears private session and seals callbacks");
    check(s.Stop().empty()&&s.SocketOpened(10000).empty()&&s.Receive(s.Snapshot().socketEpoch,created().dump()).empty(),"stop is terminal and idempotent");
    check(s.RefreshCode().empty(),"shutdown cannot resurrect code publication");
    WebCastSignaling budget("bounded",1); ready(budget); join(budget,"one");
    auto overflow=budget.Receive(budget.Snapshot().socketEpoch,joined("two").dump());
    check(budget.Snapshot().peers==1 && one(overflow,EffectKind::SocketSend).payload["type"]=="kick_member", "ingress overload rejects newcomer rather than evict healthy peer");
    WebCastSignaling leave;ready(leave);auto leaving=join(leave,"leaving");leave.ChannelState(leaving,true);
    auto remoteLeave=leave.ReceiveData(leaving,R"({"action":"leave","data":{"reason":"user_stopped"}})");
    check(one(remoteLeave,EffectKind::PeerClosed).peer==leaving && one(remoteLeave,EffectKind::SocketSend).payload["type"]=="kick_member", "remote P2P leave requests authoritative cleanup, not a fictitious server acknowledgement");
    check(leave.Receive(leave.Snapshot().socketEpoch,joined("leaving").dump()).empty(),"remote leave cannot re-admit the same member until server confirms removal");
    auto errorEpoch=leave.Snapshot().socketEpoch;
    check(leave.Receive(errorEpoch,R"({"type":"error","roomId":"other","reason":"room_closed"})").empty()&&leave.Snapshot().state==SignalingState::Ready,"foreign-room error cannot destroy current session");
    auto missingCapacity=created();missingCapacity.erase("maxMembers");WebCastSignaling capacity;capacity.SocketOpened(0);
    auto pending=capacity.Receive(capacity.Snapshot().socketEpoch,missingCapacity.dump());
    check(one(pending,EffectKind::SocketSend).payload["type"]=="update_max_members"&&!capacity.Snapshot().codeAvailable,"unconfirmed ingress budget does not admit senders");
    check(capacity.Receive(capacity.Snapshot().socketEpoch,joined("no").dump()).empty(),"no peer before capacity acknowledgement");
    capacity.Receive(capacity.Snapshot().socketEpoch,R"({"type":"max_members_updated","roomId":"room","maxMembers":32})");
    check(capacity.Snapshot().state==SignalingState::Ready,"applied ingress budget opens admission");
    std::string deep(33,'[');deep+="0";deep+=std::string(33,']');check(capacity.Receive(capacity.Snapshot().socketEpoch,deep).empty(),"deep JSON rejected before parsing");
    for(auto limit:{0U,33U}) {bool denied=false;try {WebCastSignaling invalid("receiver",limit);}catch(const std::invalid_argument&) {denied=true;}check(denied,"zero and unbounded ingress rejected");}
    std::cout<<"WebCast signaling identity, restoration, DataChannel and retirement tests passed\n";
} catch(const std::exception& e) {std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;} }
