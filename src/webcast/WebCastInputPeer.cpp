#include "webcast/WebCastInputPeer.h"
#include "webcast/TouchbackCapabilities.h"
#include <axent/control/control_contract.hpp>
#include <algorithm>
#include <charconv>
namespace nearcast::webcast {
WebCastInputPeer::WebCastInputPeer(PeerKey peer,std::string runtime,SendBinary send,SendText text,Control control,Fault fault):peer_(std::move(peer)),runtime_(std::move(runtime)),send_(std::move(send)),text_(std::move(text)),control_(std::move(control)),fault_(std::move(fault)){}
bool WebCastInputPeer::Fail(){if(failed_)return false;failed_=true;router_.SetReady(peer_,false);if(const auto b=Binding())router_.RemoteState(peer_,b->streamId,"failed");if(fault_)fault_();return false;}
bool WebCastInputPeer::Flush(){if(failed_)return false;for(const auto& frame:client_.TakeFrames())if(!send_||!send_(frame))return Fail();return true;}
Json WebCastInputPeer::Target()const{const auto b=Binding();if(!b)return Json::object();const auto& t=b->target;return {{"sessionId",t.session.id},{"sessionGeneration",std::to_string(t.session.generation)},{"slotId",std::to_string(t.slotId)},{"bindingGeneration",std::to_string(t.bindingGeneration)},{"lifecycleGeneration",std::to_string(t.lifecycleGeneration)}};}
bool WebCastInputPeer::Start(std::uint64_t now,std::uint32_t seed){
    if(started_||failed_)return false;started_=true;now_=now;const auto masks=axent::control::event_masks({"stream.stateChanged"});
    if(!masks||!client_.Start(now,seed,*masks))return Fail();
    if(const auto b=Binding())if(!text_||!text_({{"action","nearcast-input-target"},{"data",{{"version",1},{"contractFingerprint",WebCastTouchbackCapabilities().contractFingerprint},{"runtimeInstanceId",runtime_},{"target",Target()}}}}))return Fail();
    return Flush();
}
bool WebCastInputPeer::Present(const nearcast::presentation::PresentationControlTarget& target){
    if(failed_)return false;const auto old=Binding();if(old&&old->target==target)return true;
    if(!router_.Bind(peer_,target))return Fail();router_.SetReady(peer_,client_.Ready());
    if(!ApplySource())return false;
    if(started_&&(!text_||!text_({{"action","nearcast-input-target"},{"data",{{"version",1},{"contractFingerprint",WebCastTouchbackCapabilities().contractFingerprint},{"runtimeInstanceId",runtime_},{"target",Target()}}}})))return Fail();
    return true;
}
bool WebCastInputPeer::ApplySource(){
    const auto b=Binding();if(source_.is_null()||!b)return true;
    const bool owned=b->streamId||!b->pendingCommandId.empty();
    if(owned&&sourceChanged_){router_.SourceChanged(peer_);return true;}
    const auto& capability=source_.at("inputCapability");const auto types=capability.at("inputTypes");
    const bool touch=std::find(types.begin(),types.end(),"touch")!=types.end()&&capability.contains("touch");
    const bool mouse=std::find(types.begin(),types.end(),"mouse")!=types.end()&&capability.contains("mouse");
    axent::input::Limits limits;limits.allow_touch=touch;limits.allow_mouse=mouse;limits.allow_continuous_wheel=false;limits.modifier_mask=0;
    if(mouse){const auto& m=capability.at("mouse");limits.buttons_mask=m.at("buttonsMask").get<std::uint32_t>()&31;limits.modifier_mask=0;limits.allow_chords=m.at("allowChords").get<bool>();const auto& units=m.at("wheelUnits");limits.allow_detent_wheel=std::find(units.begin(),units.end(),"detent120")!=units.end();}
    const bool matches=!source_.contains("displaySurface")||source_["displaySurface"]==sourceInfo_["displaySurface"];
    const bool available=FullScreenWebCastInputSource(sourceInfo_)&&matches&&source_.value("available",false)&&(touch||mouse);
    const auto id=source_.value("sourceBindingId",Json()).is_string()?source_.at("sourceBindingId").get<std::string>():std::string{};
    const auto contacts=touch?capability.at("touch").value("maxContacts",std::size_t(0)):0;
    if(router_.SetSource(peer_,id,available,contacts,capability.at("maxDataBytes").get<std::size_t>(),limits)){
        if(!owned)sourceChanged_=false;return true;
    }
    // Valid source advertisements can change independently of an input stream.
    // Fence samples, retain the old ID for confirmed native cleanup, and stage
    // the latest source without retiring the authenticated control session.
    if(owned){sourceChanged_=true;router_.SourceChanged(peer_);return true;}
    return Fail();
}
bool WebCastInputPeer::Source(const Json& descriptor){
    if(failed_||!descriptor.is_object()||!descriptor.contains("inputCapability")||!axent::control::validate_object("InputStreamCapability",descriptor["inputCapability"]))return Fail();
    const auto b=Binding();
    if(b&&(b->streamId||!b->pendingCommandId.empty())&&!source_.is_null()&&descriptor.value("geometryRevision",Json())!=source_.value("geometryRevision",Json()))sourceChanged_=true;
    source_=descriptor;const bool applied=ApplySource();
    // Observe revocation before another queued advertisement replaces it. This
    // is a private product-owner callback, never an AXTP method or wire message.
    if(applied&&control_&&Binding())control_({{"localInputSourceChange",true},{"target",Target()},{"consent",descriptor.value("controlConsent",Json::object())}});
    return applied;
}
bool WebCastInputPeer::SourceInfo(const Json& descriptor){
    if(failed_||!ValidWebCastSource(descriptor))return false;
    if(descriptor==sourceInfo_)return true;
    const auto b=Binding();
    if(b&&(b->streamId||!b->pendingCommandId.empty()))sourceChanged_=true;
    sourceInfo_=descriptor;const bool applied=ApplySource();
    if(applied&&control_&&Binding())control_({{"localInputSourceChange",true},{"sourceInfoChanged",true},{"target",Target()}});
    return applied;
}
bool WebCastInputPeer::RequestConsent(const nearcast::presentation::PresentationControlTarget& target,const std::string& requestId,bool cancel){
    const auto binding=Binding();
    if(!binding||(!cancel&&!binding->desktopSource)||!(binding->target==target)||!binding->transportReady||requestId.empty()||requestId.size()>128||!text_)return false;
    return text_({{"action","nearcast-input-target"},{"data",{{"version",1},{"contractFingerprint",WebCastTouchbackCapabilities().contractFingerprint},
        {"runtimeInstanceId",runtime_},{"target",Target()},{"controlRequest",{{"requestId",requestId},{"timeoutMs",8000},{"cancel",cancel}}}}}});
}
bool WebCastInputPeer::Request(const std::string& method,const std::string& command,const Json& params,std::uint32_t stream){
    if(failed_||nextRequest_==0xffffffffU||!axent::control::validate_payload(method,axent::control::PayloadRole::Request,params))return Fail();
    const auto id=++nextRequest_;if(!client_.Request(id,method,params.dump(),now_))return Fail();
    pending_[id]={command,method,stream};return Flush();
}
bool WebCastInputPeer::Open(const nearcast::presentation::PresentationControlTarget& target,const std::string& command,bool mouseOnly){
    if(failed_||!FullScreenWebCastInputSource(sourceInfo_)||!ApplySource())return false;
    const auto before=Binding();if(!before||!(before->target==target)||!router_.BeginOpen(peer_,command,mouseOnly))return false;
    const auto b=Binding();
    Json params={{"controlVersion",1},{"runtimeInstanceId",runtime_},{"target",Target()},{"sourceBindingId",b->sourceBindingId},
        {"streamKind","touchback"},{"format","input-sample-v1"},{"inputTypes",b->inputTypes},{"maxDataBytes",b->maxDataBytes},{"commandId",command}};
    if(b->limits.allow_touch)params["touch"]={{"maxContacts",b->maxContacts}};
    if(b->limits.allow_mouse)params["mouse"]={{"buttonsMask",b->limits.buttons_mask},{"modifierMask",b->limits.modifier_mask},{"allowChords",b->limits.allow_chords},{"wheelUnits",b->limits.allow_detent_wheel?Json::array({"detent120"}):Json::array()},{"continuousScroll",false}};
    return Request("input.openStream",command,params);
}
bool WebCastInputPeer::Close(const nearcast::presentation::PresentationControlTarget& target,const std::string& command,const std::string& reason){
    const auto b=Binding();if(failed_||!b||!(b->target==target))return false;
    if(b->state==TouchbackStreamState::Opening)return Fail();
    if(!router_.BeginClose(peer_,command))return false;
    Json params={{"controlVersion",1},{"runtimeInstanceId",runtime_},{"target",Target()},{"streamKind","touchback"},{"streamId",b->streamId},{"reason",reason},{"commandId",command}};
    if(b->nextOutgoingSequence!=1)params["finalSeqId"]=b->nextOutgoingSequence?b->nextOutgoingSequence-1:0xffffffffU;
    return Request("input.closeStream",command,params,b->streamId);
}
void WebCastInputPeer::Messages(){
    for(const auto& message:client_.TakeMessages()){
        auto body=Json::parse(message.body,nullptr,false);if(body.is_discarded())body=Json::object();
        if(message.kind==axent::control::FramedMessage::Kind::Request){
            if(control_)control_({{"id",std::to_string(message.id)},{"method",message.method},{"params",body}});continue;
        }
        if(message.kind==axent::control::FramedMessage::Kind::Event){
            if(message.method=="stream.stateChanged"){
                if(!axent::control::validate_payload(message.method,axent::control::PayloadRole::Event,body)){Fail();return;}
                const auto b=Binding();if(!b||!b->streamId)continue;
                if(!body.contains("streamId")){nextQuery_=now_;continue;}
                if(body.at("streamId")!=b->streamId)continue;
                router_.RemoteState(peer_,b->streamId,body.at("state").at("state").get<std::string>());
                if(control_)control_({{"method",message.method},{"params",body}});
            }continue;
        }
        const auto found=pending_.find(message.id);if(found==pending_.end())continue;const auto pending=found->second;pending_.erase(found);
        if(message.status&&body.contains("reason")&&body["reason"]=="RPC_TIMEOUT"){Fail();return;}
        if(pending.method=="stream.getState"){
            const auto b=Binding();if(!b||b->streamId!=pending.stream)continue;
            if(message.status||!axent::control::validate_payload(pending.method,axent::control::PayloadRole::Response,body)||body.value("streamId",0U)!=b->streamId){Fail();return;}
            router_.RemoteState(peer_,b->streamId,body.at("state").get<std::string>());
            if(body.at("state")!="streaming"&&control_)control_({{"method","stream.stateChanged"},{"params",{{"streamId",b->streamId},{"state",body}}}});continue;
        }
        if(message.status){
            const auto status=body.value("status",Json::object());const auto details=status.is_object()?status.value("details",Json::object()):Json::object();
            const bool cleanup=details.is_object()&&details.contains("cleanupPending")&&details["cleanupPending"].is_boolean()&&details["cleanupPending"].get<bool>();
            router_.Reject(peer_,pending.command,cleanup?"CLEANUP_PENDING":"REMOTE_INPUT_REJECTED",cleanup);
        }
        else {
            const bool accepted=pending.method=="input.openStream"?router_.AcceptOpen(peer_,pending.command,body):router_.AcceptClose(peer_,pending.command,body);
            if(!accepted){Fail();return;}
            if(pending.method=="input.openStream"&&sourceChanged_)router_.SourceChanged(peer_);
            if(pending.method=="input.closeStream"&&!ApplySource())return;
            nextQuery_=now_+5000;
        }
        if(control_){Json event={{"id",pending.command},{"method",pending.method}};
            if(message.status)event["error"]={{"code",message.status},{"details",body}};else event["result"]=body;control_(event);}
        // Let the product owner observe why this prepare was retired before
        // applying the replacement source and clearing the source-change latch.
        const auto b=Binding();if(message.status&&sourceChanged_&&b&&!b->streamId&&b->state==TouchbackStreamState::Unavailable&&!ApplySource())return;
    }
}
bool WebCastInputPeer::Receive(const std::vector<std::uint8_t>& bytes,std::uint64_t now){
    try{now_=now;if(failed_||!client_.Consume(bytes,now))return Fail();router_.SetReady(peer_,client_.Ready());Messages();return Flush();}catch(...){return Fail();}
}
void WebCastInputPeer::Tick(std::uint64_t now){
    if(!started_||failed_)return;now_=now;client_.Tick(now);if(client_.Failed()){Fail();return;}Messages();
    const auto b=Binding();
    if(b&&b->state==TouchbackStreamState::Active&&now>=nextQuery_&&std::none_of(pending_.begin(),pending_.end(),[](const auto& p){return p.second.method=="stream.getState";})){
        nextQuery_=now+5000;Request("stream.getState","",{{"streamId",b->streamId}},b->streamId);
    }Flush();
}
bool WebCastInputPeer::Send(const nearcast::presentation::PresentationControlTarget& target,TouchbackFrame frame){
    if(failed_||sourceChanged_||!FullScreenWebCastInputSource(sourceInfo_))return false;const auto prepared=router_.PrepareOutgoing(target,std::move(frame));
    if(!prepared){const auto b=Binding();return b&&b->state==TouchbackStreamState::CleanupBlocked?Fail():false;}
    const auto b=Binding();const auto frames=EncodeTouchbackFrames(*prepared,client_.MaxFrameBytes(),b->maxContacts,b->maxDataBytes,b->limits);
    if(frames.empty())return Fail();for(const auto& bytes:frames)if(!send_||!send_(bytes))return Fail();return true;
}
bool WebCastInputPeer::Respond(const std::string& id,const std::string& method,const Json& result,const Json& error){
    std::uint32_t numeric=0;const auto parsed=std::from_chars(id.data(),id.data()+id.size(),numeric);if(parsed.ec!=std::errc{}||parsed.ptr!=id.data()+id.size())return false;
    std::uint16_t status=0;
    if(error.is_object()&&!error.empty()){
        const auto value=error.value("code",Json());
        if(value.is_number_unsigned()||value.is_number_integer())status=value.get<std::uint16_t>();
        else {const auto code=value.is_string()?value.get<std::string>():std::string{};
            const auto mapped=code=="NOT_SUPPORTED"?axent::control::ControlStatus::not_supported():code=="INVALID_STATE"?axent::control::ControlStatus::invalid_state():code=="INVALID_ARGUMENT"?axent::control::ControlStatus::invalid_argument():axent::control::ControlStatus::unavailable();status=static_cast<std::uint16_t>(mapped.code);}
    }
    return client_.Respond(numeric,method,(result.is_object()?result:Json::object()).dump(),status)&&Flush();
}
std::optional<TouchbackBinding> WebCastInputPeer::Binding()const{
    auto b=router_.Binding(peer_);if(!b)return {};
    b->sourceInfo=sourceInfo_;
    b->desktopSource=FullScreenWebCastInputSource(sourceInfo_);
    b->sourceChanged=sourceChanged_;
    if(!source_.is_null()){
        if(!source_.value("available",false))b->sourceUnavailableReason=source_.value("disabledReason",std::string("INPUT_SOURCE_UNAVAILABLE"));
        else {const auto& types=source_.at("inputCapability").at("inputTypes");if(types.empty())b->sourceUnavailableReason="NATIVE_INPUT_UNSUPPORTED";}
    }
    if(!b->desktopSource){
        b->sourceReady=false;
        b->sourceUnavailableReason=NativeWebCastClient(sourceInfo_)&&sourceInfo_.at("displaySurface")=="unknown"?"CAPTURE_CHANGED":"DESKTOP_INPUT_ONLY";
        b->diagnosticReason=b->sourceUnavailableReason;
    }
    else if(!source_.is_null()&&source_.contains("displaySurface")&&source_["displaySurface"]!=sourceInfo_["displaySurface"]){
        b->sourceReady=false;b->sourceUnavailableReason="CAPTURE_CHANGED";b->diagnosticReason="CAPTURE_CHANGED";
    }
    else if(sourceChanged_)b->diagnosticReason="INPUT_SOURCE_CHANGED";
    else if(!b->sourceReady&&!source_.is_null()){
        if(!source_.value("available",false))b->diagnosticReason=source_.value("disabledReason",std::string("INPUT_SOURCE_UNAVAILABLE"));
        else b->diagnosticReason="NATIVE_INPUT_UNSUPPORTED";
    }else if(!b->transportReady)b->diagnosticReason="INPUT_TRANSPORT_UNAVAILABLE";
    return b;
}
void WebCastInputPeer::Retire(){Fail();}
}
