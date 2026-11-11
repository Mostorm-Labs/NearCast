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
bool WebCastTouchbackRouter::SetSource(const PeerKey& peer,const std::string& source,bool ready,std::size_t contacts,std::size_t bytes,axent::input::Limits limits){
    const auto it=bindings_.find(key(peer));if(it==bindings_.end())return false;auto& b=it->second.binding;
    if(b.streamId||!b.pendingCommandId.empty()){
        // The accepted limits belong to this stream, not a later advertisement.
        return source==b.sourceBindingId&&ready&&(!b.limits.allow_touch||(limits.allow_touch&&contacts>=b.maxContacts))&&
            (!b.limits.allow_mouse||(limits.allow_mouse&&!(b.limits.buttons_mask&~limits.buttons_mask)&&!(b.limits.modifier_mask&~limits.modifier_mask)&&(!b.limits.allow_chords||limits.allow_chords)&&(!b.limits.allow_detent_wheel||limits.allow_detent_wheel)))&&bytes>=b.maxDataBytes;
    }
    b.sourceBindingId=source;b.sourceReady=ready&&!source.empty()&&((limits.allow_touch&&contacts>0&&bytes>=8)||(limits.allow_mouse&&bytes>=12))&&bytes<=4096;
    b.maxDataBytes=std::min<std::size_t>(4096,bytes);b.maxContacts=std::min({std::size_t(32),contacts,(b.maxDataBytes?b.maxDataBytes-1:0)/7});
    b.limits=limits;b.limits.max_data_bytes=b.maxDataBytes;b.limits.max_contacts=b.maxContacts;
    b.inputTypes.clear();if(limits.allow_touch)b.inputTypes.push_back("touch");if(limits.allow_mouse)b.inputTypes.push_back("mouse");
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
bool WebCastTouchbackRouter::BeginOpen(const PeerKey& peer,const std::string& command,bool mouseOnly){
    const auto it=bindings_.find(key(peer));if(it==bindings_.end()||command.empty())return false;auto& b=it->second.binding;
    if(!b.sourceReady||!b.transportReady||b.streamId||!b.pendingCommandId.empty()||it->second.usedStreams.size()>=4096||
       (b.state!=TouchbackStreamState::Bound&&b.state!=TouchbackStreamState::Unavailable))return false;
    if(mouseOnly){if(!b.limits.allow_mouse||(b.limits.buttons_mask&3)!=3||!b.limits.allow_detent_wheel||b.maxDataBytes<22)return false;b.limits.allow_touch=false;b.maxContacts=0;b.limits.max_contacts=0;b.inputTypes={"mouse"};}
    b.pendingCommandId=command;b.state=TouchbackStreamState::Opening;b.diagnosticReason="INPUT_OPENING";return true;
}
bool WebCastTouchbackRouter::AcceptOpen(const PeerKey& peer,const std::string& command,const Json& result){
    const auto it=bindings_.find(key(peer));if(it==bindings_.end())return false;auto& slot=it->second;auto& b=slot.binding;
    if(b.state!=TouchbackStreamState::Opening||b.pendingCommandId!=command)return false;
    const auto reject=[&]{b.state=TouchbackStreamState::CleanupBlocked;b.enabled=false;b.diagnosticReason="INVALID_OPEN_RESULT";return false;};
    if(!axent::control::validate_payload("input.openStream",axent::control::PayloadRole::Response,result)||!result.value("accepted",false)||
       result.value("format",std::string{})!="input-sample-v1")return reject();
    const auto stream=result.at("streamId").get<std::uint32_t>();const auto bytes=result.at("maxDataBytes").get<std::size_t>();
    const auto types=result.at("acceptedInputTypes").get<std::vector<std::string>>();
    if(types.empty()||types.size()>2||std::set<std::string>(types.begin(),types.end()).size()!=types.size()||
        std::any_of(types.begin(),types.end(),[&](const auto& t){return std::find(b.inputTypes.begin(),b.inputTypes.end(),t)==b.inputTypes.end();})||!stream||slot.usedStreams.count(stream)||bytes>b.maxDataBytes)return reject();
    auto limits=b.limits;limits.max_data_bytes=bytes;
    limits.allow_touch=std::find(types.begin(),types.end(),"touch")!=types.end();
    limits.allow_mouse=std::find(types.begin(),types.end(),"mouse")!=types.end();
    const auto contacts=limits.allow_touch?result.at("touch").value("maxContacts",std::size_t(0)):0;
    if(limits.allow_touch&&(bytes<8||!contacts||contacts>b.maxContacts||contacts>(bytes-1)/7))return reject();
    if(limits.allow_mouse){
        const auto& m=result.at("mouse");
        const auto buttons=m.at("buttonsMask").get<std::uint32_t>();const auto modifiers=m.at("modifierMask").get<std::uint16_t>();
        const auto& units=m.at("wheelUnits");
        const bool detent=std::find(units.begin(),units.end(),"detent120")!=units.end(),continuous=std::find(units.begin(),units.end(),"regionQ16_16")!=units.end();
        if(bytes<12||(buttons&~limits.buttons_mask)||(modifiers&~limits.modifier_mask)||(m.at("allowChords").get<bool>()&&!limits.allow_chords)||(detent&&!limits.allow_detent_wheel)||continuous||m.at("continuousScroll").get<bool>()||((detent||continuous)&&bytes<22))return reject();
        limits.buttons_mask=buttons;limits.modifier_mask=modifiers;limits.allow_chords=m.at("allowChords").get<bool>();limits.allow_detent_wheel=detent;limits.allow_continuous_wheel=false;
    }
    limits.max_contacts=contacts;
    slot.usedStreams.insert(stream);slot.contacts.clear();slot.mouseButtons=0;b.streamId=stream;b.maxDataBytes=bytes;b.maxContacts=contacts;b.limits=limits;b.inputTypes=types;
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
    b.streamId=0;b.enabled=false;b.pendingCommandId.clear();slot.contacts.clear();slot.mouseButtons=0;b.state=TouchbackStreamState::Bound;b.diagnosticReason="CLOSED";return true;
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
        const auto reject=[&]()->std::optional<TouchbackFrame>{b.enabled=false;b.state=TouchbackStreamState::CleanupBlocked;b.diagnosticReason="INVALID_INPUT_SAMPLE";return {};};
        if(!b.nextOutgoingSequence||frame.cursor<b.lastCursor)return reject();
        if(frame.inputType==axent::input::Type::Mouse){
            using axent::input::MouseKind;
            axent::input::Sample sample;sample.type=frame.inputType;sample.mouse=frame.mouse;std::vector<std::uint8_t> data;
            if(!frame.records.empty()||!axent::input::encode_data(sample,data,b.limits))return reject();
            const auto& m=frame.mouse;
            if(m.kind==MouseKind::Buttons){if(m.buttons==slot.mouseButtons)return reject();slot.mouseButtons=m.buttons;}
            else if(m.kind==MouseKind::Cancel)slot.mouseButtons=0;
            else if((m.kind==MouseKind::Move||m.kind==MouseKind::Wheel)&&m.buttons!=slot.mouseButtons)return reject();
            frame.streamId=b.streamId;frame.sequence=b.nextOutgoingSequence++;b.lastCursor=frame.cursor;return frame;
        }
        if(frame.inputType!=axent::input::Type::Touch||!b.limits.allow_touch)return reject();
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
