#include "webcast/LocalWebCastSignaling.h"
#include <algorithm>

namespace nearcast::webcast {
namespace {
std::string value(const Json& j,const char* name,std::size_t max=256){auto i=j.find(name);return i!=j.end()&&i->is_string()&&i->get_ref<const std::string&>().size()<=max?i->get<std::string>():std::string{};}
Json bounded(const std::string& text){
    if(text.size()>1024*1024)return {};bool quote=false,escape=false;int depth=0;
    for(char c:text){if(quote){if(escape)escape=false;else if(c=='\\')escape=true;else if(c=='"')quote=false;}
        else if(c=='"')quote=true;else if(c=='{'||c=='['){if(++depth>32)return {};}else if(c=='}'||c==']')--depth;}
    auto j=Json::parse(text,nullptr,false);return j.is_object()?j:Json{};
}
}
LocalWebCastSignaling::LocalWebCastSignaling(std::function<std::string(unsigned)> random):random_(std::move(random)){}
void LocalWebCastSignaling::SetDisplayName(std::string name){displayName_=std::move(name);}
void LocalWebCastSignaling::Send(LocalSignalDeliveries& out,const std::string& id,Json message)const {
    auto i=clients_.find(id);if(i!=clients_.end()&&!i->second.connection.empty())out.push_back({i->second.connection,std::move(message)});
}
void LocalWebCastSignaling::Error(LocalSignalDeliveries& out,const Client& c,const char* reason)const {
    Send(out,c.id,{{"type","error"},{"reason",reason},{"userId",c.id}});
}
void LocalWebCastSignaling::Rotate(LocalSignalDeliveries& out){
    auto next=random_(4);if(next==code_)next=random_(4);code_=std::move(next);
    Send(out,host_,{{"type","code_updated"},{"roomId",room_},{"pairCode",code_}});
}
void LocalWebCastSignaling::ClearRoom(LocalSignalDeliveries& out){
    for(auto& c:clients_)if(c.second.member){Send(out,c.first,{{"type","room_closed"},{"roomId",room_},{"reason","host_left"}});c.second.member=false;c.second.token.clear();}
    room_.clear();code_.clear();host_.clear();name_.clear();
}
void LocalWebCastSignaling::Remove(LocalSignalDeliveries& out,const std::string& id,const char* reason){
    auto i=clients_.find(id);if(i==clients_.end())return;
    if(id==host_)ClearRoom(out);
    else if(i->second.member){
        i->second.member=false;i->second.token.clear();
        Send(out,id,{{"type","peer_leave"},{"roomId",room_},{"userId",id},{"reason",reason}});
        Send(out,host_,{{"type","member_left"},{"roomId",room_},{"userId",id}});
    }
}
LocalSignalDeliveries LocalWebCastSignaling::Open(const std::string& connection,bool receiver,const std::string& token,std::uint64_t now){
    LocalSignalDeliveries out;
    if(stopped_||connection.empty()||connections_.count(connection)){out.push_back({connection,{},true});return out;}
    Client* client=nullptr;
    if(!token.empty())for(auto& item:clients_)if(item.second.token==token&&item.second.receiver==receiver&&item.second.connection.empty()&&item.second.closed&&now-item.second.closed<=60000){client=&item.second;break;}
    if(client){
        client->connection=connection;client->closed=0;client->seen=now;connections_[connection]=client->id;
        Send(out,client->id,{{"type","connected"},{"userId",client->id},{"role",receiver?"receiver":"sender"}});
        Send(out,client->id,{{"type","reconnection_token"},{"token",client->token}});
        if((receiver&&client->id==host_)||client->member)Send(out,client->id,{{"type","restored"},{"roomId",room_},{"userId",client->id},{"hostUserId",host_},{"needsRenegotiation",false}});
        return out;
    }
    if(clients_.size()>=64){out.push_back({connection,{},true});return out;}
    const auto id=random_(24);Client c;c.id=id;c.connection=connection;c.token=random_(48);c.receiver=receiver;c.seen=now;
    clients_.emplace(id,std::move(c));connections_[connection]=id;
    Send(out,id,{{"type","connected"},{"userId",id},{"role",receiver?"receiver":"sender"}});
    Send(out,id,{{"type","reconnection_token"},{"token",clients_.at(id).token}});return out;
}
LocalSignalDeliveries LocalWebCastSignaling::Receive(const std::string& connection,const std::string& text,std::uint64_t now){
    LocalSignalDeliveries out;auto route=connections_.find(connection);if(stopped_||route==connections_.end())return out;
    auto& c=clients_.at(route->second);auto j=bounded(text);if(!j.is_object()){out.push_back({connection,{},true});return out;}c.seen=now;
    const auto type=value(j,"type");
    if(type=="ping"){Send(out,c.id,{{"type","pong"},{"ts",j.value("ts",Json(0))}});return out;}
    if(type=="pong")return out;
    if(type=="create_room"){
        if(!c.receiver||(!host_.empty()&&host_!=c.id)){Error(out,c,"not_allowed");return out;}
        ClearRoom(out);host_=c.id;room_=random_(24);name_=value(j,"name");code_=random_(4);
        const auto max=j.value("maxMembers",Json(32));maxMembers_=max.is_number_integer()&&max>=1&&max<=32?max.get<unsigned>():32;
        Send(out,c.id,{{"type","created"},{"roomId",room_},{"pairCode",code_},{"hostUserId",host_},{"userId",c.id},{"name",RoomName()},{"maxMembers",maxMembers_}});return out;
    }
    if(type=="join"){
        if(c.receiver){Error(out,c,"not_allowed");return out;}
        if(now-c.joinWindow>=10000){c.joinWindow=now;c.joins=0;}if(++c.joins>8){Error(out,c,"rate_limited");return out;}
        if(room_.empty()||value(j,"pairCode",64)!=code_){Send(out,c.id,{{"type","join_failed"},{"reason","invalid_code"},{"userId",c.id}});return out;}
        auto h=clients_.find(host_);if(h==clients_.end()||h->second.connection.empty()){Send(out,c.id,{{"type","join_failed"},{"reason","receiver_offline"},{"userId",c.id}});return out;}
        const auto count=std::count_if(clients_.begin(),clients_.end(),[](const auto& p){return p.second.member;});
        if(!c.member&&count>=maxMembers_){Send(out,c.id,{{"type","join_failed"},{"reason","room_full"},{"userId",c.id}});return out;}
        c.member=true;c.name=value(j,"name");if(c.token.empty()){c.token=random_(48);Send(out,c.id,{{"type","reconnection_token"},{"token",c.token}});}
        Json joined={{"type","joined"},{"roomId",room_},{"hostUserId",host_},{"userId",c.id},{"userName",c.name},{"RoomName",RoomName()}};
        Send(out,host_,joined);Send(out,c.id,joined);Rotate(out);return out;
    }
    if(type=="leave"||type=="peer_leave"){Remove(out,c.id,"sender_left");Send(out,c.id,{{"type","left"},{"userId",c.id}});return out;}
    const bool owner=c.receiver&&c.id==host_&&!room_.empty();
    if(type=="refresh_code"||type=="update_max_members"||type=="kick_member"||type=="close_room"){
        if(!owner||value(j,"roomId")!=room_){Error(out,c,"not_allowed");return out;}
        if(type=="refresh_code")Rotate(out);
        else if(type=="close_room")ClearRoom(out);
        else if(type=="kick_member")Remove(out,value(j,"targetId"),"kicked_by_host");
        else {auto n=j.value("maxMembers",Json{});if(!n.is_number_integer()||n<1||n>32)Error(out,c,"invalid_capacity");else{maxMembers_=n.get<unsigned>();Send(out,c.id,{{"type","max_members_updated"},{"roomId",room_},{"maxMembers",maxMembers_}});}}
        return out;
    }
    if(type=="offer"||type=="answer"||type=="ice-candidate"||type=="ice-restart"){
        const auto field=type=="ice-candidate"?"candidate":type=="ice-restart"?"offer":type.c_str();
        if(value(j,"roomId")!=room_||(!owner&&!c.member)||!j.contains(field)||!j[field].is_object()){Error(out,c,"not_allowed");return out;}
        const auto target=owner?value(j,"targetId"):host_;auto peer=clients_.find(target);
        if(peer==clients_.end()||peer->second.connection.empty()||target==c.id||(owner?!peer->second.member:target!=host_)){Error(out,c,"target_not_found");return out;}
        Send(out,target,{{"type",type},{"roomId",room_},{"userId",c.id},{"hostUserId",host_},{"targetId",target},{field,j[field]}});return out;
    }
    Error(out,c,"unsupported_message");return out;
}
LocalSignalDeliveries LocalWebCastSignaling::Closed(const std::string& connection,std::uint64_t now){
    auto route=connections_.find(connection);if(route==connections_.end())return {};
    auto& c=clients_.at(route->second);c.connection.clear();c.closed=std::max<std::uint64_t>(1,now);connections_.erase(route);return {};
}
LocalSignalDeliveries LocalWebCastSignaling::Tick(std::uint64_t now){
    LocalSignalDeliveries out;if(stopped_)return out;
    for(auto i=clients_.begin();i!=clients_.end();){auto& c=i->second;
        if(c.closed&&now-c.closed>60000){Remove(out,c.id,"peer_expired");i=clients_.erase(i);continue;}
        if(!c.connection.empty()&&now-c.seen>30000){out.push_back({c.connection,{},true});}
        ++i;
    }
    if(!pingAt_||now-pingAt_>=10000){pingAt_=now;for(const auto& c:clients_)Send(out,c.first,{{"type","ping"},{"ts",now}});}return out;
}
void LocalWebCastSignaling::Stop(){stopped_=true;clients_.clear();connections_.clear();host_.clear();room_.clear();code_.clear();}
}
