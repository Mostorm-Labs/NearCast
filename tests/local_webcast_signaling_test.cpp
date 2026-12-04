#include "webcast/LocalWebCastSignaling.h"
#include <iostream>
#include <stdexcept>
using namespace nearcast::webcast;
static void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
static Json get(const LocalSignalDeliveries& messages,const char* type,const std::string& connection=""){
    for(const auto& m:messages)if(!m.close&&m.message.value("type","")==type&&(connection.empty()||m.connection==connection))return m.message;
    throw std::runtime_error("expected local signal absent");
}
int main(){try{
    unsigned serial=0;LocalWebCastSignaling server([&](unsigned n){return std::string(n,'A')+std::to_string(++serial);});
    const auto host=server.Open("h",true,"",100);const auto owner=get(host,"connected")["userId"].get<std::string>();const auto token=get(host,"reconnection_token")["token"].get<std::string>();
    auto created=get(server.Receive("h",R"({"type":"create_room","name":"fixture","maxMembers":32})",101),"created");
    const auto room=created["roomId"],code=created["pairCode"];
    server.Open("s",false,"",102);auto joined=server.Receive("s",Json{{"type","join"},{"pairCode",code},{"name","fixture"}}.dump(),103);
    const auto sender=get(joined,"joined","s")["userId"].get<std::string>();
    check(get(joined,"joined","h")["hostUserId"]==owner,"join context reaches exact receiver");check(get(joined,"code_updated")["pairCode"]!=code,"successful join rotates one-time LAN code");
    const auto forwarded=get(server.Receive("s",Json{{"type","offer"},{"roomId",room},{"userId",owner},{"hostUserId",sender},{"targetId","spoof"},{"offer",{{"type","offer"},{"sdp","fixture"}}}}.dump(),104),"offer");
    check(forwarded["userId"]==sender&&forwarded["hostUserId"]==owner&&forwarded["targetId"]==owner,"authoritative roles replace spoofed signal context");
    check(get(server.Receive("s",Json{{"type","kick_member"},{"roomId",room},{"targetId",owner}}.dump(),105),"error")["reason"]=="not_allowed","sender cannot kick receiver");
    server.Open("outsider",false,"",106);
    check(get(server.Receive("outsider",Json{{"type","answer"},{"roomId",room},{"targetId",sender},{"answer",Json::object()}}.dump(),107),"error")["reason"]=="not_allowed","unjoined connection cannot relay into room");
    server.Closed("h",200);auto restored=get(server.Open("h2",true,token,201),"restored");check(restored["userId"]==owner&&restored["roomId"]==room,"same-backend receiver token restores exact room without migration");
    server.Closed("h",202);check(get(server.Receive("h2",Json{{"type","refresh_code"},{"roomId",room}}.dump(),203),"code_updated")["roomId"]==room,"late old close cannot retire restored owner");
    auto kick=server.Receive("h2",Json{{"type","kick_member"},{"roomId",room},{"targetId",sender}}.dump(),204);check(get(kick,"member_left")["userId"]==sender,"exact peer retirement notifies receiver");
    check(get(server.Receive("s",Json{{"type","offer"},{"roomId",room},{"offer",Json::object()}}.dump(),205),"error")["reason"]=="not_allowed","kicked sender cannot keep relaying");
    auto bad=server.Receive("h2",std::string(1024*1024+1,'x'),206);check(bad.size()==1&&bad.front().close,"oversized message rejected before JSON parsing");
    server.Closed("h2",300);server.Tick(60301);check(get(server.Receive("outsider",Json{{"type","join"},{"pairCode",code}}.dump(),60302),"join_failed")["reason"]=="invalid_code","expired receiver cannot leave usable stale code");
    for(unsigned i=0;i<100;++i)server.Open("bounded-"+std::to_string(i),false,"",70000+i);check(server.Clients()<=64,"client and token retention is bounded");
    server.Stop();check(server.Receive("s","{}",90000).empty()&&server.Clients()==0,"shutdown seals late input and clears tokens");
    LocalWebCastSignaling limited([&](unsigned n){return std::string(n,'B')+std::to_string(++serial);});
    limited.Open("owner",true,"",1);auto one=get(limited.Receive("owner",R"({"type":"create_room","maxMembers":1})",2),"created");
    limited.Open("first",false,"",3);auto first=limited.Receive("first",Json{{"type","join"},{"pairCode",one["pairCode"]}}.dump(),4);
    const auto next=get(first,"code_updated")["pairCode"];limited.Open("second",false,"",5);
    limited.SetDisplayName("Renamed LAN receiver");
    check(get(limited.Receive("second",Json{{"type","join"},{"pairCode",next}}.dump(),6),"join_failed")["reason"]=="room_full","room ingress capacity is enforced without creating a phantom join");
    auto left=limited.Receive("first",R"({"type":"peer_leave"})",7);check(get(left,"member_left","owner")["userId"]==get(first,"joined","first")["userId"],"existing receiver peer_leave releases its exact member");
    const auto afterRename=get(limited.Receive("second",Json{{"type","join"},{"pairCode",next}}.dump(),8),"joined","second");
    check(afterRename["roomId"]==one["roomId"]&&afterRename["RoomName"]=="Renamed LAN receiver",
        "new senders read the updated name in the same existing LAN room");
    std::cout<<"Local WebCast roles, pairing, relay, restore, TTL, bounds and shutdown passed\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
