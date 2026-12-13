#include "webcast/WebCastSignaling.h"
#include "webcast/TouchbackCapabilities.h"
#include "webcast/WebCastSourceInfo.h"
#include <axent/control/control_contract.hpp>
#include <limits>
#include <stdexcept>
namespace nearcast::webcast {
namespace {
constexpr std::uint64_t kCodeResponseTimeoutMs=10000;
constexpr std::uint64_t kSocketQuietIntervalMs=30000;
constexpr std::uint64_t kSocketProbeTimeoutMs=5000;
bool elapsed(std::uint64_t now,std::uint64_t since,std::uint64_t duration) {
    return now>=since&&now-since>=duration;
}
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
void WebCastSignaling::SetDisplayName(std::string name) {
    name_=std::move(name);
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
    peers_.clear(); pendingKicks_.clear(); roomName_.clear(); roomId_.clear(); receiverId_.clear(); pairCode_.clear();
    ResetCodeWait();
}
void WebCastSignaling::ResetCodeWait() {
    codeWaitSince_.reset();codeUpdatePending_=false;codeRefreshRetried_=false;
}
Effects WebCastSignaling::CreateRoom() {
    state_=SignalingState::CreatingRoom;
    roomName_=name_;
    return {socket({{"type","create_room"},{"name",roomName_},{"maxMembers",ingressBudget_}})};
}
Effects WebCastSignaling::SocketOpened(std::uint64_t now) {
    if(state_==SignalingState::Stopped) return {};
    if(epoch_==std::numeric_limits<std::uint64_t>::max()) throw std::overflow_error("WebCast socket epoch exhausted");
    ++epoch_; socketOpen_=true;
    lastMessageAt_=now;messageReceived_=false;probeSentAt_.reset();
    ResetCodeWait();
    if(!token_.empty()&&!roomId_.empty()) {
        state_=SignalingState::AwaitingRestore;
        restoreDeadline_=now>std::numeric_limits<std::uint64_t>::max()-3000 ? std::numeric_limits<std::uint64_t>::max() : now+3000;
        return {};
    }
    Effects out; ClearRoom(out);codeWaitSince_=now;
    auto create=CreateRoom(); out.insert(out.end(),create.begin(),create.end()); return out;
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
    messageReceived_=true;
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
        ResetCodeWait();
        return {{EffectKind::CodeChanged,{},{{"pairCode",pairCode_}}},{EffectKind::Restored,{},{{"needsRenegotiation",false}}}};
    }
    if(type=="max_members_updated" && state_==SignalingState::CreatingRoom && RoomMatches(j)) {
        auto max=j.find("maxMembers");
        if(max==j.end()||!max->is_number_integer()||(*max!=0&&*max<ingressBudget_)) {
            Effects out; ClearRoom(out); state_=SignalingState::Failed; out.push_back(fault("capacity_not_applied")); return out;
        }
        state_=SignalingState::Ready;
        ResetCodeWait();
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
        pairCode_=code;ResetCodeWait();return {{EffectKind::CodeChanged,{},{{"pairCode",pairCode_}}}};
    }
    if(type=="member_left" && RoomMatches(j,true)) {
        const auto id=str(j,"userId"); Effects out; RemovePeer(id,out); pendingKicks_.erase(id); return out;
    }
    if(type=="joined" && RoomMatches(j) && str(j,"hostUserId")==receiverId_) {
        auto id=str(j,"userId");
        if(id.empty()||id==receiverId_)return {};
        // The signaling service rotates the code after each successful join.
        codeUpdatePending_=true;
        if(peers_.count(id)||pendingKicks_.count(id))return {};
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
        if(payload!=j.end()&&validSignal(type,*payload)){auto out=SignalShareState(it->second,type,*payload);out.push_back({EffectKind::RemoteSignal,it->second.key,{{"type",type},{"payload",*payload}}});return out;}
    }
    return {};
}
Effects WebCastSignaling::ApplyShareState(Peer& peer,const Json& d){
    if(!d.is_object()||d.size()!=6||!d.contains("version")||!d["version"].is_number_integer()||d["version"]!=1||
       str(d,"roomId")!=roomId_||str(d,"senderUserId")!=peer.key.id||str(d,"receiverUserId")!=receiverId_||
       !d.contains("sharing")||!d["sharing"].is_boolean())return {};
    const auto revision=str(d,"revision",20);
    if(revision.empty()||(revision.size()>1&&revision[0]=='0'))return {};
    std::uint64_t number=0;
    for(const char c:revision){if(c<'0'||c>'9'||number>(std::numeric_limits<std::uint64_t>::max()-(c-'0'))/10)return {};number=number*10+(c-'0');}
    if(peer.shareKnown&&number<=peer.shareRevision)return {};
    peer.shareKnown=true;peer.shareRevision=number;peer.sharing=d["sharing"].get<bool>();
    return {{EffectKind::ShareState,peer.key,d}};
}
Effects WebCastSignaling::SignalShareState(Peer& peer,const std::string& type,const Json& payload){
    if(type!="offer"&&type!="ice-restart")return {};
    const auto sdp=str(payload,"sdp",512*1024),prefix=std::string("a=x-nearcast-share-state:");
    auto start=sdp.find(prefix);if(start==std::string::npos||(start&&sdp[start-1]!='\n'))return {};
    if(sdp.find(prefix,start+prefix.size())!=std::string::npos)return {};
    const auto media=sdp.find("\nm=");if(media!=std::string::npos&&start>media)return {};
    start+=prefix.size();auto end=sdp.find_first_of("\r\n",start);const auto line=sdp.substr(start,end-start);const auto space=line.find(' ');
    if(space==std::string::npos||(line.substr(space+1)!="0"&&line.substr(space+1)!="1"))return {};
    return ApplyShareState(peer,{{"version",1},{"roomId",roomId_},{"senderUserId",peer.key.id},{"receiverUserId",receiverId_},
        {"revision",line.substr(0,space)},{"sharing",line.substr(space+1)=="1"}});
}
Effects WebCastSignaling::ReceiveData(const PeerKey& key,const std::string& text) {
    auto peer=Find(key); if(!peer||!peer->channelOpen) return {};
    auto j=parse(text); if(!j.is_object()) return {};
    if(str(j,"action")=="nearcast-source"){
        const auto data=j.find("data");if(text.size()>2048||data==j.end()||!data->is_object()||data->size()!=6)return {};
        const auto& d=*data;
        if(!d.contains("version")||!d["version"].is_number_integer()||d["version"]!=1||
           str(d,"roomId")!=roomId_||str(d,"senderUserId")!=key.id||str(d,"receiverUserId")!=receiverId_||
           !d.contains("source")||!ValidWebCastSource(d["source"]))return {};
        const auto revision=str(d,"revision",20);
        if(revision.empty()||(revision.size()>1&&revision[0]=='0'))return {};
        std::uint64_t number=0;
        for(const auto c:revision){if(c<'0'||c>'9'||number>(std::numeric_limits<std::uint64_t>::max()-(c-'0'))/10)return {};number=number*10+(c-'0');}
        if(!number||(peer->sourceKnown&&number<=peer->sourceRevision))return {};
        peer->sourceKnown=true;peer->sourceRevision=number;peer->source=d["source"];
        return {{EffectKind::SourceInfo,key,peer->source}};
    }
    if(str(j,"action")=="nearcast-share-state") {
        const auto data=j.find("data");
        if(text.size()>2048||data==j.end()||!data->is_object())return {};
        return ApplyShareState(*peer,*data);
    }
    if(str(j,"action")=="leave") {
        Effects out;
        if(socketOpen_&&state_==SignalingState::Ready) out.push_back(socket(WithContext({{"type","kick_member"},{"targetId",key.id}})));
        pendingKicks_.insert(key.id); RemovePeer(key.id,out); return out;
    }
    if(str(j,"action")=="nearcast-input-source") {
        const auto data=j.find("data");if(text.size()>16384||data==j.end()||!data->is_object())return {};
        const auto& d=*data;
        if(d.contains("displaySurface")&&!d["displaySurface"].is_null()&&(!d["displaySurface"].is_string()||
            (d["displaySurface"]!="monitor"&&d["displaySurface"]!="window"&&d["displaySurface"]!="browser"&&d["displaySurface"]!="unknown")))return {};
        if(d.contains("controlConsent")){
            const auto& consent=d["controlConsent"];if(!consent.is_object())return {};
            if(!consent.empty()&&(consent.size()!=2||str(consent,"requestId",128).empty()||
                (str(consent,"status")!="pending"&&str(consent,"status")!="accepted"&&str(consent,"status")!="denied"&&str(consent,"status")!="timeout")))return {};
        }
        if(!d.contains("version")||!d["version"].is_number_integer()||d["version"]!=1||
           str(d,"contractFingerprint")!=WebCastTouchbackCapabilities().contractFingerprint||
           str(d,"roomId")!=roomId_||str(d,"senderUserId")!=key.id||str(d,"receiverUserId")!=receiverId_||
           !d.contains("available")||!d["available"].is_boolean()||!d.contains("inputCapability")||
           !axent::control::validate_object("InputStreamCapability",d["inputCapability"]))return {};
        const auto& capability=d["inputCapability"];
        if(str(capability,"capability")!="input.stream"||str(capability,"direction")!="receiver_to_source"||str(capability,"reliability")!="ordered_reliable")return {};
        const auto profiles=capability.value("profiles",Json::array()),formats=capability.value("formats",Json::array());
        if(std::find(profiles.begin(),profiles.end(),"AXTP-TYPED-INPUT-V1")==profiles.end()||std::find(formats.begin(),formats.end(),"input-sample-v1")==formats.end())return {};
        if(d["available"].get<bool>()){
            if(str(d,"sourceBindingId",128).empty()||str(d,"geometryRevision",128).empty()||!d.contains("disabledReason")||!d["disabledReason"].is_null())return {};
        }else if(!d.contains("sourceBindingId")||!d["sourceBindingId"].is_null()||!d.contains("geometryRevision")||!d["geometryRevision"].is_null()||str(d,"disabledReason",128).empty())return {};
        return {{EffectKind::ControlMessage,key,std::move(j)}};
    }
    auto data=j.find("data");
    if(str(j,"action")!="webrtc-signal"||data==j.end()||!data->is_object()) return {};
    const auto type=str(*data,"type"); auto payload=data->find("payload");
    if(payload!=data->end()&&validSignal(type,*payload)){auto out=SignalShareState(*peer,type,*payload);out.push_back({EffectKind::RemoteSignal,key,{{"type",type},{"payload",*payload}}});return out;}
    return {};
}
Json WebCastSignaling::SourceInfo(const PeerKey& key)const{
    const auto it=peers_.find(key.id);
    return it!=peers_.end()&&it->second.key==key&&it->second.sourceKnown?it->second.source:UnknownWebCastSource();
}
std::optional<bool> WebCastSignaling::ShareSelection(const PeerKey& key) const {
    const auto it = peers_.find(key.id);
    if (it == peers_.end() || !(it->second.key == key)) return std::nullopt;
    const auto& peer = it->second;
    if (peer.shareKnown) return peer.sharing;
    // Some web senders only report the surface returned by screen capture.
    if (peer.sourceKnown && peer.source.at("displaySurface") != "unknown") return true;
    return std::nullopt;
}
Effects WebCastSignaling::SendProductMessage(const PeerKey& key,const std::string& action,const Json& data) {
    const auto peer=Find(key);if(!peer||!peer->channelOpen||action!="nearcast-input-target"||!data.is_object())return {};
    return {{EffectKind::DataSend,key,{{"action",action},{"data",data}}}};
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
    if(!socketOpen_)return {};
    if(messageReceived_){
        lastMessageAt_=now;messageReceived_=false;probeSentAt_.reset();
    }
    if(state_==SignalingState::Failed)return Reconnect("room_setup_failed",false);
    const bool idle=peers_.empty()&&pendingKicks_.empty();
    const bool rename=state_==SignalingState::Ready&&roomName_!=name_&&idle;
    if(rename||(state_==SignalingState::AwaitingRestore&&now>=restoreDeadline_)){
        Effects out;
        // The cloud service sets the name at room creation. Retire the idle room first.
        if(rename)out.push_back(socket(WithContext({{"type","peer_leave"}})));
        ClearRoom(out);
        codeWaitSince_=now;
        auto create=CreateRoom();
        out.insert(out.end(),create.begin(),create.end());
        return out;
    }
    if(state_==SignalingState::CreatingRoom||(state_==SignalingState::Ready&&(pairCode_.empty()||codeUpdatePending_))){
        if(!codeWaitSince_)codeWaitSince_=now;
        if(elapsed(now,*codeWaitSince_,kCodeResponseTimeoutMs)){
            if(state_==SignalingState::CreatingRoom)return Reconnect("room_setup_timeout",false);
            if(codeRefreshRetried_&&idle)return Reconnect("pair_code_timeout",true);
            // Keep the existing room and P2P senders while retrying its code.
            pairCode_.clear();
            codeWaitSince_=now;codeRefreshRetried_=true;
            return RefreshCode();
        }
    }
    if(probeSentAt_&&elapsed(now,*probeSentAt_,kSocketProbeTimeoutMs))
        return Reconnect("socket_idle_timeout",state_!=SignalingState::CreatingRoom);
    if(!probeSentAt_&&elapsed(now,lastMessageAt_,kSocketQuietIntervalMs)){
        probeSentAt_=now;
        return {socket({{"type","ping"},{"ts",now}})};
    }
    return {};
}
Effects WebCastSignaling::Reconnect(const char* reason,bool resumable) {
    auto out=SocketClosed(epoch_,resumable);
    out.push_back({EffectKind::Reconnect,{},{{"reason",reason}}});
    return out;
}
Effects WebCastSignaling::RefreshCode() {
    if(!socketOpen_||state_!=SignalingState::Ready)return {};
    codeUpdatePending_=true;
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
