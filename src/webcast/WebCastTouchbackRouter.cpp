#include "webcast/WebCastTouchbackRouter.h"
#include <axent/control/control_contract.hpp>
#include <algorithm>
#include <limits>
namespace nearcast::webcast {
namespace {auto key(const PeerKey& peer){return std::make_pair(peer.id,peer.generation);}}
bool WebCastTouchbackRouter::Bind(const PeerKey& peer,const nearcast::presentation::PresentationControlTarget& target){
    if(peer.id.empty()||!peer.generation||target.session.id.empty()||!target.session.generation||!target.bindingGeneration||!target.lifecycleGeneration)return false;
    auto& slot=bindings_[key(peer)];auto& b=slot.binding;
    if(b.peer==peer&&b.target==target)return true;
    if(b.streamId||!b.pendingCommandId.empty())return false;
    b.peer=peer;b.target=target;b.state=TouchbackStreamState::Bound;return true;
}
bool WebCastTouchbackRouter::SetSource(const PeerKey& peer,const std::string& source,bool ready,std::size_t contacts,std::size_t bytes){
    const auto it=bindings_.find(key(peer));if(it==bindings_.end())return false;auto& b=it->second.binding;
    if(b.streamId||!b.pendingCommandId.empty()){
        // The accepted limits belong to this stream, not a later advertisement.
        return source==b.sourceBindingId&&ready&&contacts>=b.maxContacts&&bytes>=b.maxDataBytes;
    }
    b.sourceBindingId=source;b.sourceReady=ready&&!source.empty()&&contacts>0&&bytes>=8&&bytes<=4096;
    b.maxDataBytes=std::min<std::size_t>(4096,bytes);b.maxContacts=std::min({std::size_t(32),contacts,(b.maxDataBytes?b.maxDataBytes-1:0)/7});
    if(!b.sourceReady)b.diagnosticReason="INPUT_SOURCE_UNAVAILABLE";
    return true;
}
void WebCastTouchbackRouter::SetReady(const PeerKey& peer,bool ready){const auto it=bindings_.find(key(peer));if(it!=bindings_.end())it->second.binding.transportReady=ready;}
void WebCastTouchbackRouter::SourceChanged(const PeerKey& peer){
    const auto it=bindings_.find(key(peer));if(it==bindings_.end())return;auto& b=it->second.binding;
    b.enabled=false;b.sourceReady=false;b.diagnosticReason="INPUT_SOURCE_CHANGED";
    if(b.streamId&&b.state!=TouchbackStreamState::Closing)b.state=TouchbackStreamState::CleanupBlocked;
}
void WebCastTouchbackRouter::Fence(const PeerKey& peer){bindings_.erase(key(peer));}
TouchbackStreamState WebCastTouchbackRouter::State(const PeerKey& peer)const{const auto b=Binding(peer);return b?b->state:TouchbackStreamState::Fenced;}
bool WebCastTouchbackRouter::BeginOpen(const PeerKey& peer,const std::string& command){
    const auto it=bindings_.find(key(peer));if(it==bindings_.end()||command.empty())return false;auto& b=it->second.binding;
    if(!b.sourceReady||!b.transportReady||b.streamId||!b.pendingCommandId.empty()||it->second.usedStreams.size()>=4096||
       (b.state!=TouchbackStreamState::Bound&&b.state!=TouchbackStreamState::Unavailable))return false;
    b.pendingCommandId=command;b.state=TouchbackStreamState::Opening;b.diagnosticReason="INPUT_OPENING";return true;
}
bool WebCastTouchbackRouter::AcceptOpen(const PeerKey& peer,const std::string& command,const Json& result){
    const auto it=bindings_.find(key(peer));if(it==bindings_.end())return false;auto& slot=it->second;auto& b=slot.binding;
    if(b.state!=TouchbackStreamState::Opening||b.pendingCommandId!=command)return false;
    const auto reject=[&]{b.state=TouchbackStreamState::CleanupBlocked;b.enabled=false;b.diagnosticReason="INVALID_OPEN_RESULT";return false;};
    if(!axent::control::validate_payload("input.openStream",axent::control::PayloadRole::Response,result)||!result.value("accepted",false)||
       result.value("format",std::string{})!="input-sample-v1"||result.value("acceptedInputTypes",Json::array())!=Json::array({"touch"})||!result.contains("touch"))return reject();
    const auto stream=result.at("streamId").get<std::uint32_t>();const auto bytes=result.at("maxDataBytes").get<std::size_t>();
    const auto contacts=result.at("touch").value("maxContacts",std::size_t(0));
    if(!stream||slot.usedStreams.count(stream)||bytes>b.maxDataBytes||bytes<8||!contacts||contacts>b.maxContacts||contacts>(bytes-1)/7)return reject();
    slot.usedStreams.insert(stream);slot.contacts.clear();b.streamId=stream;b.maxDataBytes=bytes;b.maxContacts=contacts;
    b.nextOutgoingSequence=1;b.lastCursor=0;b.revision=result.at("revision").get<std::string>();b.pendingCommandId.clear();
    b.state=TouchbackStreamState::Active;b.enabled=true;b.diagnosticReason="ACTIVE";return true;
}
bool WebCastTouchbackRouter::BeginClose(const PeerKey& peer,const std::string& command){
    const auto it=bindings_.find(key(peer));if(it==bindings_.end()||command.empty())return false;auto& b=it->second.binding;
    if(!b.streamId||!b.pendingCommandId.empty()||(b.state!=TouchbackStreamState::Active&&b.state!=TouchbackStreamState::CleanupBlocked&&b.state!=TouchbackStreamState::Closing))return false;
    b.enabled=false;b.pendingCommandId=command;b.state=TouchbackStreamState::Closing;b.diagnosticReason="INPUT_CLOSING";return true;
}
bool WebCastTouchbackRouter::AcceptClose(const PeerKey& peer,const std::string& command,const Json& result){
    const auto it=bindings_.find(key(peer));if(it==bindings_.end())return false;auto& slot=it->second;auto& b=slot.binding;
    if(b.state!=TouchbackStreamState::Closing||b.pendingCommandId!=command||
       !axent::control::validate_payload("input.closeStream",axent::control::PayloadRole::Response,result)||
       result.value("streamId",0U)!=b.streamId||!result.value("closed",false))return false;
    b.streamId=0;b.enabled=false;b.pendingCommandId.clear();slot.contacts.clear();b.state=TouchbackStreamState::Bound;b.diagnosticReason="CLOSED";return true;
}
void WebCastTouchbackRouter::Reject(const PeerKey& peer,const std::string& command,const std::string& reason,bool cleanupPending){
    const auto it=bindings_.find(key(peer));if(it==bindings_.end())return;auto& b=it->second.binding;if(command!=b.pendingCommandId)return;
    b.enabled=false;b.pendingCommandId.clear();b.state=(b.streamId||cleanupPending)?TouchbackStreamState::CleanupBlocked:TouchbackStreamState::Unavailable;b.diagnosticReason=reason;
}
void WebCastTouchbackRouter::RemoteState(const PeerKey& peer,std::uint32_t stream,const std::string& state){
    const auto it=bindings_.find(key(peer));if(it==bindings_.end()||it->second.binding.streamId!=stream||state=="streaming")return;
    auto& b=it->second.binding;b.enabled=false;if(b.state!=TouchbackStreamState::Closing)b.state=TouchbackStreamState::CleanupBlocked;b.diagnosticReason="REMOTE_"+state;
}
std::optional<TouchbackBinding> WebCastTouchbackRouter::Binding(const PeerKey& peer)const{const auto it=bindings_.find(key(peer));if(it==bindings_.end())return {};return it->second.binding;}
std::vector<PeerKey> WebCastTouchbackRouter::Peers()const{std::vector<PeerKey> peers;for(const auto& pair:bindings_)peers.push_back(pair.second.binding.peer);return peers;}
std::optional<TouchbackFrame> WebCastTouchbackRouter::PrepareOutgoing(const nearcast::presentation::PresentationControlTarget& target,TouchbackFrame frame){
    for(auto& pair:bindings_){auto& slot=pair.second;auto& b=slot.binding;if(!(b.target==target))continue;
        if(!b.enabled||!b.sourceReady||!b.transportReady||b.state!=TouchbackStreamState::Active)return {};
        const auto reject=[&]()->std::optional<TouchbackFrame>{b.enabled=false;b.state=TouchbackStreamState::CleanupBlocked;b.diagnosticReason="INVALID_TOUCH_SAMPLE";return {};};
        if(frame.records.empty()||frame.records.size()>b.maxContacts||1+7*frame.records.size()>b.maxDataBytes||!b.nextOutgoingSequence||frame.cursor<b.lastCursor)return reject();
        std::set<std::uint16_t> present,next=slot.contacts;
        for(const auto& record:frame.records){
            if(!present.insert(record.contactId).second)return reject();const bool existed=slot.contacts.count(record.contactId)!=0;
            if(record.phase==TouchbackPhase::Down){if(existed)return reject();next.insert(record.contactId);}
            else {if(!existed)return reject();if(record.phase==TouchbackPhase::Up||record.phase==TouchbackPhase::Cancel)next.erase(record.contactId);else if(record.phase!=TouchbackPhase::Move)return reject();}
        }
        if(!std::includes(present.begin(),present.end(),slot.contacts.begin(),slot.contacts.end()))return reject();
        frame.streamId=b.streamId;frame.sequence=b.nextOutgoingSequence++;b.lastCursor=frame.cursor;slot.contacts=std::move(next);return frame;
    }return {};
}
}
