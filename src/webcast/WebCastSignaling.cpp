#include "webcast/WebCastSignaling.h"
#include <limits>
#include <stdexcept>
namespace nearcast::webcast {
namespace {
std::string str(const Json& j, const char* key, std::size_t limit = 256) {
    auto it=j.find(key);
    if(it==j.end() || !it->is_string()) return {};
    const auto& value=it->get_ref<const std::string&>();
    return value.size()<=limit && value.find('\0')==std::string::npos ? value : std::string{};
}
Json parse(const std::string& text) {
    if(text.size()>1024*1024) return {};
    // Bound nesting before parsing untrusted peer input (including DC input).
    bool quoted=false, escaped=false; int depth=0;
    for(char c:text) {
        if(quoted) { if(escaped) escaped=false; else if(c=='\\') escaped=true; else if(c=='"') quoted=false; }
        else if(c=='"') quoted=true;
        else if(c=='{'||c=='[') { if(++depth>32) return {}; }
        else if(c=='}'||c==']') --depth;
    }
    auto result=Json::parse(text,nullptr,false);
    return result.is_object() ? result : Json{};
}
bool validSignal(const std::string& type,const Json& payload) {
    if(!payload.is_object()) return false;
    if(type=="offer"||type=="answer"||type=="ice-restart") {
        const auto expected=type=="ice-restart" ? "offer" : type;
        return str(payload,"type")==expected && !str(payload,"sdp",512*1024).empty();
    }
    if(type=="ice-candidate") {
        auto index=payload.find("sdpMLineIndex");
        return payload.contains("candidate") && payload["candidate"].is_string()
            && payload["candidate"].get_ref<const std::string&>().size()<=8192
            && index!=payload.end() && index->is_number_integer()
            && *index>=0 && *index<=65535
            && (!payload.contains("sdpMid")||payload["sdpMid"].is_null()||payload["sdpMid"].is_string());
    }
    return false;
}
Effect socket(Json value) { return {EffectKind::SocketSend,{},std::move(value)}; }
Effect fault(const char* code) { return {EffectKind::Fault,{},{{"code",code}}}; }
}
WebCastSignaling::WebCastSignaling(std::string name, std::uint32_t budget) : name_(std::move(name)), ingressBudget_(budget) {
    if(name_.empty()||name_.size()>256||name_.find('\0')!=std::string::npos||budget==0||budget>32)
        throw std::invalid_argument("Invalid WebCast receiver settings");
}
WebCastSignaling::Peer* WebCastSignaling::Find(const PeerKey& key) {
    auto it=peers_.find(key.id);
    return it!=peers_.end() && it->second.key==key ? &it->second : nullptr;
}
Json WebCastSignaling::WithContext(Json value) const {
    value["roomId"]=roomId_; value["userId"]=receiverId_; value["hostUserId"]=receiverId_; return value;
}
bool WebCastSignaling::RoomMatches(const Json& value,bool optional) const {
    return !roomId_.empty() && ((optional&&!value.contains("roomId"))||str(value,"roomId")==roomId_);
}
void WebCastSignaling::RemovePeer(const std::string& id,Effects& out) {
    auto it=peers_.find(id);
    if(it!=peers_.end()) { out.push_back({EffectKind::PeerClosed,it->second.key,{}}); peers_.erase(it); }
}
void WebCastSignaling::ClearRoom(Effects& out) {
    for(const auto& item:peers_) out.push_back({EffectKind::PeerClosed,item.second.key,{}});
    peers_.clear(); pendingKicks_.clear(); roomId_.clear(); receiverId_.clear(); pairCode_.clear();
}
Effects WebCastSignaling::CreateRoom() {
    state_=SignalingState::CreatingRoom;
    return {socket({{"type","create_room"},{"name",name_},{"maxMembers",ingressBudget_}})};
}
Effects WebCastSignaling::SocketOpened(std::uint64_t now) {
    if(state_==SignalingState::Stopped) return {};
    if(epoch_==std::numeric_limits<std::uint64_t>::max()) throw std::overflow_error("WebCast socket epoch exhausted");
    ++epoch_; socketOpen_=true;
    if(!token_.empty()&&!roomId_.empty()) {
        state_=SignalingState::AwaitingRestore;
        restoreDeadline_=now>std::numeric_limits<std::uint64_t>::max()-3000 ? std::numeric_limits<std::uint64_t>::max() : now+3000;
        return {};
    }
    Effects out; ClearRoom(out); auto create=CreateRoom(); out.insert(out.end(),create.begin(),create.end()); return out;
}
Effects WebCastSignaling::SocketClosed(std::uint64_t epoch,bool resumable) {
    if(epoch!=epoch_||!socketOpen_||state_==SignalingState::Stopped) return {};
    socketOpen_=false; state_=SignalingState::Offline;
    if(resumable&&!token_.empty()&&!roomId_.empty()) return {};
    Effects out; ClearRoom(out); token_.clear(); return out;
}
Effects WebCastSignaling::Receive(std::uint64_t epoch,const std::string& text) {
    if(epoch!=epoch_||!socketOpen_||state_==SignalingState::Stopped||state_==SignalingState::Failed) return {};
    auto j=parse(text); if(!j.is_object()) return {};
    const auto type=str(j,"type");
    if(type=="ping") {
        auto it=j.find("ts"); if(it==j.end()||!it->is_number_integer()) return {};
        return {socket({{"type","pong"},{"ts",*it}})};
    }
    if(type=="reconnection_token") { auto token=str(j,"token",4096); if(!token.empty()) token_=token; return {}; }
    if(type=="created" && state_==SignalingState::CreatingRoom && roomId_.empty()) {
        const auto room=str(j,"roomId"), id=str(j,"userId"), host=str(j,"hostUserId"), code=str(j,"pairCode",64);
        if(room.empty()||id.empty()||host!=id||code.empty()) return {};
        roomId_=room; receiverId_=id; pairCode_=code;
        auto max=j.find("maxMembers");
        if(max==j.end()||!max->is_number_integer()||(*max!=0&&*max<ingressBudget_))
            return {socket(WithContext({{"type","update_max_members"},{"maxMembers",ingressBudget_}}))};
        state_=SignalingState::Ready;
        return {{EffectKind::CodeChanged,{},{{"pairCode",pairCode_}}},{EffectKind::Restored,{},{{"needsRenegotiation",false}}}};
    }
    if(type=="max_members_updated" && state_==SignalingState::CreatingRoom && RoomMatches(j)) {
        auto max=j.find("maxMembers");
        if(max==j.end()||!max->is_number_integer()||(*max!=0&&*max<ingressBudget_)) {
            Effects out; ClearRoom(out); state_=SignalingState::Failed; out.push_back(fault("capacity_not_applied")); return out;
        }
        state_=SignalingState::Ready;
        return {{EffectKind::CodeChanged,{},{{"pairCode",pairCode_}}},{EffectKind::Restored,{},{{"needsRenegotiation",false}}}};
    }
    if(type=="restored" && state_==SignalingState::AwaitingRestore) {
        if(str(j,"roomId")!=roomId_||str(j,"userId")!=receiverId_||str(j,"hostUserId")!=receiverId_) {
            Effects out; ClearRoom(out); auto create=CreateRoom(); out.insert(out.end(),create.begin(),create.end()); return out;
        }
        state_=SignalingState::Ready;
        Effects out{{EffectKind::Restored,{},{{"needsRenegotiation",j.contains("needsRenegotiation")&&j["needsRenegotiation"]==true}}}};
        for(const auto& id:pendingKicks_) out.push_back(socket(WithContext({{"type","kick_member"},{"targetId",id}})));
        // restored does not carry pairCode; request the authoritative fresh code.
        pairCode_.clear(); out.push_back(socket(WithContext({{"type","refresh_code"}}))); return out;
    }
    if(type=="error") {
        if(j.contains("roomId")&&!RoomMatches(j)) return {};
        if(j.contains("userId")&&!receiverId_.empty()&&str(j,"userId")!=receiverId_) return {};
        const auto reason=str(j,"reason");
        if(reason=="room_closed"||reason=="not_allowed"||state_==SignalingState::CreatingRoom) {
            Effects out; ClearRoom(out); state_=SignalingState::Failed; token_.clear(); out.push_back(fault("server_session_rejected")); return out;
        }
        return {fault("server_request_rejected")};
    }
    if(type=="room_closed" && RoomMatches(j,true)) {
        Effects out; ClearRoom(out); token_.clear(); state_=SignalingState::Failed; out.push_back(fault("room_closed")); return out;
    }
    if(state_!=SignalingState::Ready) return {};
    if(type=="code_updated" && RoomMatches(j)) {
        const auto code=str(j,"pairCode",64); if(code.empty()) return {};
        pairCode_=code; return {{EffectKind::CodeChanged,{},{{"pairCode",pairCode_}}}};
    }
    if(type=="member_left" && RoomMatches(j,true)) {
        const auto id=str(j,"userId"); Effects out; RemovePeer(id,out); pendingKicks_.erase(id); return out;
    }
    if(type=="joined" && RoomMatches(j) && str(j,"hostUserId")==receiverId_) {
        auto id=str(j,"userId");
        if(id.empty()||id==receiverId_||peers_.count(id)||pendingKicks_.count(id)) return {};
        if(peers_.size()+pendingKicks_.size()>=ingressBudget_) {
            // Do not accumulate unbounded tombstones for hostile excess joins.
            return {socket(WithContext({{"type","kick_member"},{"targetId",id}}))};
        }
        if(generation_==std::numeric_limits<std::uint64_t>::max()) throw std::overflow_error("WebCast peer generation exhausted");
        Peer peer{{id,++generation_},false}; peers_.emplace(id,peer);
        return {{EffectKind::PeerOpened,peer.key,{{"name",str(j,"userName")}}}};
    }
    if(RoomMatches(j) && str(j,"hostUserId")==receiverId_
        && (!j.contains("targetId")||str(j,"targetId")==receiverId_)) {
        auto it=peers_.find(str(j,"userId")); if(it==peers_.end()) return {};
        const auto field=type=="ice-candidate" ? "candidate" : type=="ice-restart" ? "offer" : type;
        auto payload=j.find(field);
        if(payload!=j.end()&&validSignal(type,*payload)) return {{EffectKind::RemoteSignal,it->second.key,{{"type",type},{"payload",*payload}}}};
    }
    return {};
}
Effects WebCastSignaling::ReceiveData(const PeerKey& key,const std::string& text) {
    auto peer=Find(key); if(!peer||!peer->channelOpen) return {};
    auto j=parse(text); if(!j.is_object()) return {};
    if(str(j,"action")=="leave") {
        Effects out;
        if(socketOpen_&&state_==SignalingState::Ready) out.push_back(socket(WithContext({{"type","kick_member"},{"targetId",key.id}})));
        pendingKicks_.insert(key.id); RemovePeer(key.id,out); return out;
    }
    if(str(j,"action")=="axtp-control") {
        const auto id=str(j,"id",128), method=str(j,"method",128);
        const auto params=j.find("params");
        const auto result=j.find("result");
        const auto error=j.find("error");
        if(id.empty()||method.empty()||
           (params==j.end()&&!((result!=j.end()&&result->is_object())||(error!=j.end()&&error->is_object())))||
           (params!=j.end()&&!params->is_object())) return {};
        // Control requests from the sender are delivered to the serial product
        // owner. They are never interpreted by signaling, which only fences
        // the authenticated peer and preserves the request envelope.
        Json message={{"id",id},{"method",method}};
        if(params!=j.end())message["params"]=*params;
        if(result!=j.end())message["result"]=*result;
        if(error!=j.end())message["error"]=*error;
        return {{EffectKind::ControlMessage,key,std::move(message)}};
    }
    auto data=j.find("data");
    if(str(j,"action")!="webrtc-signal"||data==j.end()||!data->is_object()) return {};
    const auto type=str(*data,"type"); auto payload=data->find("payload");
    if(payload!=data->end()&&validSignal(type,*payload)) return {{EffectKind::RemoteSignal,key,{{"type",type},{"payload",*payload}}}};
    return {};
}
Effects WebCastSignaling::SendControlRequest(const PeerKey& key,const std::string& id,const std::string& method,const Json& params) {
    auto peer=Find(key); if(!peer||!peer->channelOpen||id.empty()||method.empty()||!params.is_object()) return {};
    return {{EffectKind::DataSend,key,{{"action","axtp-control"},{"id",id},{"method",method},{"params",params}}}};
}
Effects WebCastSignaling::SendControlResponse(const PeerKey& key,const std::string& id,const std::string& method,const Json& result,const Json& error) {
    auto peer=Find(key); if(!peer||!peer->channelOpen||id.empty()||method.empty()||!result.is_object()&&!error.is_object()) return {};
    Json response={{"action","axtp-control"},{"id",id},{"method",method}};
    if(error.is_object()&&!error.empty()) response["error"]=error; else response["result"]=result;
    return {{EffectKind::DataSend,key,std::move(response)}};
}
void WebCastSignaling::ChannelState(const PeerKey& key,bool open) { if(auto peer=Find(key)) peer->channelOpen=open; }
Effects WebCastSignaling::SendSignal(const PeerKey& key,const std::string& type,const Json& payload) {
    auto peer=Find(key); if(!peer||!validSignal(type,payload)) return {};
    if(peer->channelOpen) return {{EffectKind::DataSend,key,{{"action","webrtc-signal"},{"data",{{"type",type},{"payload",payload}}}}}};
    if(!socketOpen_||state_!=SignalingState::Ready) return {};
    auto field=type=="ice-candidate" ? "candidate" : type=="ice-restart" ? "offer" : type;
    return {socket(WithContext({{"type",type},{"targetId",key.id},{field,payload}}))};
}
Effects WebCastSignaling::DataSendFailed(const Effect& effect) {
    if(effect.kind!=EffectKind::DataSend||!Find(effect.peer)||!effect.payload.is_object()||str(effect.payload,"action")!="webrtc-signal") return {};
    auto data=effect.payload.find("data");
    if(data==effect.payload.end()||!data->is_object()||!data->contains("payload")) return {};
    // Transport feedback marks this channel unavailable before choosing WSS.
    ChannelState(effect.peer,false);
    return SendSignal(effect.peer,str(*data,"type"),(*data)["payload"]);
}
Effects WebCastSignaling::Retire(const PeerKey& key) {
    auto peer=Find(key); if(!peer) return {};
    Effects out;
    if(peer->channelOpen) out.push_back({EffectKind::DataSend,key,{{"action","leave"},{"data",{{"reason","kicked_by_host"}}}}});
    if(socketOpen_&&state_==SignalingState::Ready) out.push_back(socket(WithContext({{"type","kick_member"},{"targetId",key.id}})));
    pendingKicks_.insert(key.id); RemovePeer(key.id,out); return out;
}
Effects WebCastSignaling::Tick(std::uint64_t now) {
    if(state_!=SignalingState::AwaitingRestore||!socketOpen_||now<restoreDeadline_) return {};
    Effects out; ClearRoom(out); auto create=CreateRoom(); out.insert(out.end(),create.begin(),create.end()); return out;
}
Effects WebCastSignaling::RefreshCode() {
    if(!socketOpen_||state_!=SignalingState::Ready)return {};
    return {socket(WithContext({{"type","refresh_code"}}))};
}
Effects WebCastSignaling::Stop() {
    if(state_==SignalingState::Stopped) return {};
    Effects out;
    if(socketOpen_&&!roomId_.empty()) out.push_back(socket(WithContext({{"type","peer_leave"}})));
    ClearRoom(out); token_.clear(); socketOpen_=false; state_=SignalingState::Stopped; return out;
}
SignalingSnapshot WebCastSignaling::Snapshot() const { return {state_,epoch_,peers_.size(),state_==SignalingState::Ready&&!pairCode_.empty(),!token_.empty()}; }
std::string WebCastSignaling::PrivatePairCode() const { return state_==SignalingState::Ready ? pairCode_ : std::string{}; }
std::string WebCastSignaling::PrivateReconnectionToken() const { return token_; }
std::vector<PeerKey> WebCastSignaling::Peers() const {
    std::vector<PeerKey> result; for(const auto& item:peers_) result.push_back(item.second.key); return result;
}
}
