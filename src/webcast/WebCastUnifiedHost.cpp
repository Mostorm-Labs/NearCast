#include "webcast/WebCastUnifiedHost.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <thread>
namespace nearcast::webcast {
namespace {
std::uint64_t nowMs(){return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
std::string newTouchbackBindingToken(){
    try {
        std::random_device random;
        std::ostringstream out;
        out << "tb-";
        for (unsigned i=0;i<4;++i) out << std::hex << random();
        return out.str();
    } catch (...) {
        static std::atomic<std::uint64_t> fallback{0};
        return "tb-fallback-" + std::to_string(++fallback);
    }
}
using Key=std::pair<std::string,std::uint64_t>;
Key mapKey(const PeerKey& peer){return {peer.id,peer.generation};}
class HttpTransport final:public WebCastTransport {
    WinHttpWebSocket socket_;
public:
    bool Start(const std::string& url,const std::string& name,const std::string& token,WinHttpWebSocket::Opened opened,WinHttpWebSocket::Message message,WinHttpWebSocket::Closed closed)override{return socket_.Start(url,name,token,std::move(opened),std::move(message),std::move(closed));}
    bool Send(const std::string& text)override{return socket_.Send(text);}
    void Stop()override{socket_.Stop();}
};
}
struct WebCastUnifiedHost::Impl {
    struct NetworkEvent {unsigned kind;std::uint64_t serial;std::string text;std::uint32_t error=0;};
    struct Ingress {
        std::mutex mutex;std::deque<NetworkEvent> events;std::size_t bytes=0;bool sealed=false,overflow=false;
        void push(NetworkEvent e){std::lock_guard<std::mutex> lock(mutex);if(sealed)return;
            if(events.size()>=128||e.text.size()>4U*1024U*1024U-bytes){overflow=true;return;}bytes+=e.text.size();events.push_back(std::move(e));}
    };
    std::shared_ptr<WebCastReceiverProvider::Runtime> runtime;
    WebCastReceiverProvider provider;TransportFactory factory;WebCastHostOptions options;
    std::unique_ptr<LocalWebCastBackend> localBackend;
    std::unique_ptr<WebCastUnifiedHost> localReceiver;
    std::uint64_t unavailableFrom=0,nextLocalAttempt=0,nextLocalReceiverAttempt=0;
    WebCastSignaling signaling;std::shared_ptr<Ingress> ingress=std::make_shared<Ingress>();
    WebCastTouchbackRouter touchback;
    std::map<std::string,std::pair<PeerKey,std::string>> pendingTouchbackControls;
    std::unique_ptr<WebCastTransport> transport;
    std::map<Key,std::unique_ptr<GstWebRtcReceiver>> peers;
    std::set<Key> presented,pendingCodeRefresh;
    std::mutex reapMutex;std::condition_variable reapWake;std::deque<std::unique_ptr<GstWebRtcReceiver>> retired;
    std::thread reaper;std::atomic<std::size_t> reaping{0};bool reapStop=false;
    bool started=false,stopped=false,socketOpen=false;
    std::uint64_t serial=0,epoch=0,retryAt=0;unsigned retryDelay=2000,maxPeers=4;
    WebCastHostSnapshot counters;
    void fault(const std::string& reason){
        ++counters.faults;
        if(options.diagnostic)try{options.diagnostic(reason);}catch(...){/* diagnostics cannot break the owner lane */}
    }
    bool startLocalBackend(){
        ++counters.localStartAttempts;
        nextLocalAttempt=nowMs()+30000;
        auto backend=std::make_unique<LocalWebCastBackend>();
        if(!backend->Start(options.local)){
            counters.localError=backend->Snapshot().error;
            if(!counters.localError)counters.localError=1;
            return false;
        }
        counters.localError=0;localBackend=std::move(backend);return true;
    }
    Impl(std::shared_ptr<WebCastReceiverProvider::Runtime> r,TransportFactory f,std::string endpoint):runtime(r),provider(std::move(r),std::move(endpoint)),factory(std::move(f)){
        if(!factory)factory=[] {return std::make_unique<HttpTransport>();};
        reaper=std::thread([this]{for(;;){std::unique_ptr<GstWebRtcReceiver> peer;
            {std::unique_lock<std::mutex> lock(reapMutex);reapWake.wait(lock,[this]{return reapStop||!retired.empty();});if(retired.empty()&&reapStop)break;peer=std::move(retired.front());retired.pop_front();}
            peer->Stop();peer.reset();--reaping;
        }});
    }
    void reap(std::unique_ptr<GstWebRtcReceiver> peer){
        peer->Seal();++reaping;{std::lock_guard<std::mutex> lock(reapMutex);retired.push_back(std::move(peer));}reapWake.notify_one();
    }
    void close(const PeerKey& key){provider.Close(key);presented.erase(mapKey(key));pendingCodeRefresh.erase(mapKey(key));auto i=peers.find(mapKey(key));if(i==peers.end())return;
        touchback.Fence(key);const auto s=i->second->Snapshot();counters.nativeDropped+=s.dropped;counters.nativeRejected+=s.rejected;
        auto peer=std::move(i->second);peers.erase(i);reap(std::move(peer));
    }
    void disconnected(std::uint32_t error){if(!socketOpen&&!retryAt&&stopped)return;socketOpen=false;counters.lastNetworkError=error;
        apply(signaling.SocketClosed(epoch,error!=0));retryAt=nowMs()+retryDelay;retryDelay=std::min(30000U,retryDelay*2);}
    void connect(){
        if(transport){transport->Stop();transport.reset();}
        const auto tag=++serial;auto input=ingress;transport=factory();
        if(!transport||!transport->Start(options.endpoint,options.name,signaling.PrivateReconnectionToken(),
            [input,tag]{input->push({0,tag,{}});},[input,tag](const std::string& text){input->push({1,tag,text});},
            [input,tag](std::uint32_t error){input->push({2,tag,{},error});})){
            ++counters.faults;retryAt=nowMs()+retryDelay;retryDelay=std::min(30000U,retryDelay*2);
        }
    }
    void apply(Effects effects){
        std::deque<Effect> pending;for(auto& e:effects)pending.push_back(std::move(e));unsigned count=0;
        auto append=[&](Effects more){for(auto& e:more)pending.push_back(std::move(e));};
        while(!pending.empty()&&++count<=512){auto effect=std::move(pending.front());pending.pop_front();auto i=peers.find(mapKey(effect.peer));
            switch(effect.kind){
            case EffectKind::SocketSend:
                if(!socketOpen||!transport||!transport->Send(effect.payload.dump())){socketOpen=false;retryAt=nowMs()+retryDelay;append(signaling.SocketClosed(epoch,true));}break;
            case EffectKind::DataSend:
                if(i==peers.end()||!i->second->SendData(effect.payload.dump()))append(signaling.DataSendFailed(effect));break;
            case EffectKind::ControlMessage:
                if(effect.payload.contains("result")||effect.payload.contains("error")) {
                    const auto id=effect.payload.value("id",std::string{}); auto pending=pendingTouchbackControls.find(id);
                    if(pending!=pendingTouchbackControls.end()) {
                        const auto peer=pending->second.first; const auto method=pending->second.second;
                        const auto result=effect.payload.value("result",Json::object());
                        const bool accepted=method=="input.openStream" ? touchback.AcceptOpen(peer,effect.payload.value("id",std::string{}),result.value("streamId",0U),result.value("epoch",0U),result.value("canvasToken",0U),result.value("geometryToken",0U),result.value("acceptedMode",std::string{}),result.value("revision",std::string{})) : method=="input.closeStream" && result.value("closed",false) && touchback.AcceptClose(peer,effect.payload.value("id",std::string{}),result.value("epoch",0U));
                        pendingTouchbackControls.erase(pending); if(!accepted)fault("touchback_control_rejected");
                    }
                }
                if(options.controlMessage) {
                    try { options.controlMessage(effect.peer, effect.payload); } catch (...) { fault("control_message_rejected"); }
                }
                break;
            case EffectKind::BinaryDataSend:
                if(i==peers.end()||!i->second->SendData(effect.binary))++counters.faults;
                break;
            case EffectKind::PeerOpened:{
                if(peers.size()>=maxPeers||reaping>=17||!provider.Open(effect.peer)){fault("peer_admission_limit");append(signaling.Retire(effect.peer));break;}
                auto peer=std::make_unique<GstWebRtcReceiver>();
                if(!peer->Start(options.stunServer)){fault("peer_start_failed");provider.Close(effect.peer);reap(std::move(peer));append(signaling.Retire(effect.peer));break;}
                peers.emplace(mapKey(effect.peer),std::move(peer));break;}
            case EffectKind::PeerClosed:close(effect.peer);break;
            case EffectKind::RemoteSignal:
                if(i!=peers.end()&&!i->second->ReceiveSignal(effect.payload["type"],effect.payload["payload"])){fault("peer_signal_rejected");append(signaling.Retire(effect.peer));}break;
            case EffectKind::Fault:++counters.faults;break;
            default:break;
            }
        }
        if(!pending.empty())++counters.faults;
    }
};
WebCastUnifiedHost::WebCastUnifiedHost(std::shared_ptr<WebCastReceiverProvider::Runtime> r,TransportFactory f,std::string endpoint):impl_(std::make_unique<Impl>(std::move(r),std::move(f),std::move(endpoint))){}
WebCastUnifiedHost::~WebCastUnifiedHost(){Stop();}
bool WebCastUnifiedHost::Start(const WebCastHostOptions& options){
    auto& s=*impl_;if(s.started||s.stopped||options.capacity<1||options.capacity>16||options.name.empty()||options.name.size()>256)return false;
    try{ParseWebCastEndpoint(options.endpoint);}catch(...){return false;}
    if(options.localFallbackDelayMs>60000)return false;
    s.options=options;
    const auto failure=GstWebRtcReceiver::RuntimeFailure();
    if(!failure.empty()){s.fault(failure);return false;}
    if (s.options.runtimeInstanceId.empty()) s.options.runtimeInstanceId = "runtime";
    s.maxPeers=std::min(options.capacity+2,17U);s.signaling=WebCastSignaling(options.name,32);
    // Only the root owns discovery. A nested fallback receiver shares this
    // backend and explicitly disables both localDiscovery and localFallback.
    if(s.options.localDiscovery)s.startLocalBackend();
    s.started=true;s.unavailableFrom=nowMs();s.connect();return true;
}
void WebCastUnifiedHost::Poll(){
    auto& s=*impl_;if(!s.started||s.stopped)return;
    std::deque<Impl::NetworkEvent> network;bool overflow=false;
    {std::lock_guard<std::mutex> lock(s.ingress->mutex);network.swap(s.ingress->events);s.ingress->bytes=0;overflow=s.ingress->overflow;s.ingress->overflow=false;}
    if(overflow){++s.counters.faults;s.disconnected(8);}
    for(auto& e:network){if(e.serial!=s.serial)continue;
        if(e.kind==0){s.socketOpen=true;s.retryAt=0;s.apply(s.signaling.SocketOpened(nowMs()));s.epoch=s.signaling.Snapshot().socketEpoch;}
        else if(e.kind==1&&s.socketOpen){s.apply(s.signaling.Receive(s.epoch,e.text));if(s.signaling.Snapshot().state==SignalingState::Ready)s.retryDelay=2000;}
        else if(e.kind==2)s.disconnected(e.error);
    }
    s.apply(s.signaling.Tick(nowMs()));
    std::vector<PeerKey> keys;for(const auto& p:s.peers)keys.push_back({p.first.first,p.first.second});
    for(const auto& key:keys){auto i=s.peers.find(mapKey(key));if(i==s.peers.end())continue;
        auto events=i->second->Poll();for(auto& e:events){if(!s.peers.count(mapKey(key)))break;
            switch(e.kind){
            case RtcEventKind::Signal:s.apply(s.signaling.SendSignal(key,e.type,e.payload));break;
            case RtcEventKind::ChannelOpened:s.signaling.ChannelState(key,true);break;
            case RtcEventKind::ChannelClosed:s.signaling.ChannelState(key,false);s.touchback.Fence(key);break;
            case RtcEventKind::Data:s.apply(s.signaling.ReceiveData(key,e.type));break;
            case RtcEventKind::BinaryData:
                {const auto decoded=DecodeTouchbackFrame(ByteView{e.binary.data(),e.binary.size()},1024*1024,1024);
                if(!decoded){++s.counters.faults;
                    if(const auto reset=s.touchback.BuildReset(key,1))s.apply({Effect{EffectKind::BinaryDataSend,key,{},EncodeTouchbackFrame(*reset,1024*1024,1024)}});
                } else if(decoded->kind==TouchbackFrameKind::Reset){
                    s.touchback.Accept(key,*decoded);
                } else if(s.touchback.Accept(key,*decoded)==TouchbackResult::InvalidState){++s.counters.faults;
                    if(const auto reset=s.touchback.BuildReset(key,1))s.apply({Effect{EffectKind::BinaryDataSend,key,{},EncodeTouchbackFrame(*reset,1024*1024,1024)}});
                }}
                break;
            case RtcEventKind::Media:
                if(e.frame.descriptor.kind==nearcast::media::EncodedMediaKind::Video)++s.counters.videoBuffers;else ++s.counters.audioBuffers;
                s.provider.Enqueue(key,std::move(e.frame));break;
            case RtcEventKind::TrackClosed:s.provider.CloseTrack(key,e.frame.descriptor.kind,e.frame.descriptor.key.generation);break;
            case RtcEventKind::Fault:s.fault(e.type);s.apply(s.signaling.Retire(key));break;
            }
        }
    }
    const auto presentedPeers=s.provider.PresentedPeers();std::set<Key> currentPresented;
    for(const auto& key:presentedPeers)if(s.peers.count(mapKey(key))){currentPresented.insert(mapKey(key));
        if(s.presented.insert(mapKey(key)).second)s.pendingCodeRefresh.insert(mapKey(key));
        const auto session=s.provider.SessionForPeer(key);const auto snapshot=s.runtime->Snapshot();
        if(session&&snapshot.lifecycleGeneration){for(const auto& slot:snapshot.slots)if(slot.occupant&&*slot.occupant==*session){
            nearcast::presentation::PresentationControlTarget target{*session,slot.slotId,slot.bindingGeneration,snapshot.lifecycleGeneration};
            const auto previous=s.touchback.Binding(key);const bool changed=!previous||!(previous->target==target);
            const auto bindingToken = newTouchbackBindingToken();
            if(s.touchback.Bind(key,target,static_cast<std::uint32_t>(snapshot.lifecycleGeneration),bindingToken)&&changed){
                TouchbackFrame bind;bind.kind=TouchbackFrameKind::Bind;bind.streamId=s.touchback.Binding(key)->streamId;bind.epoch=s.touchback.Binding(key)->epoch;
                bind.controlPayload=EncodeTouchbackBindPayload({s.options.runtimeInstanceId,session->id,bindingToken,session->generation,slot.slotId,slot.bindingGeneration,snapshot.lifecycleGeneration});
                auto bytes=EncodeTouchbackFrame(bind,1024*1024,1024);if(!bytes.empty())s.apply({Effect{EffectKind::BinaryDataSend,key,{},std::move(bytes)}});
            }break;
        }}
    }
    for(auto it=s.presented.begin();it!=s.presented.end();)if(!currentPresented.count(*it)){s.touchback.Fence({it->first,it->second});it=s.presented.erase(it);}else ++it;
    if(s.socketOpen&&s.signaling.Snapshot().state==SignalingState::Ready){
        // One request per new peer generation actually presented, not per
        // data-only join, buffer, layout refresh or existing peer recovery.
        auto pending=std::move(s.pendingCodeRefresh);s.pendingCodeRefresh.clear();
        for(const auto& key:pending){
            if(!s.socketOpen){s.pendingCodeRefresh.insert(key);continue;}
            if(s.peers.count(key))s.apply(s.signaling.RefreshCode());
        }
    }
    if(!s.socketOpen&&s.retryAt&&nowMs()>=s.retryAt){s.retryAt=0;++s.counters.reconnects;s.connect();}
    const auto now=nowMs();
    if(s.signaling.Snapshot().state==SignalingState::Ready)s.unavailableFrom=0;
    else if(!s.unavailableFrom)s.unavailableFrom=now;
    if(s.options.localDiscovery&&!s.localBackend&&now>=s.nextLocalAttempt)s.startLocalBackend();
    if(s.options.localFallback&&!s.localReceiver&&s.unavailableFrom&&now-s.unavailableFrom>=s.options.localFallbackDelayMs){
        if(!s.localBackend&&now>=s.nextLocalAttempt)s.startLocalBackend();
        if(s.localBackend&&now>=s.nextLocalReceiverAttempt){
            s.nextLocalReceiverAttempt=now+30000;
            auto* backend=s.localBackend.get();
            s.localReceiver=std::make_unique<WebCastUnifiedHost>(s.runtime,[backend]{return backend->NewReceiverTransport();},"webcast-local");
            auto options=s.options;options.localFallback=false;options.localDiscovery=false;options.endpoint=backend->ReceiverEndpoint();options.stunServer.clear();
            if(!s.localReceiver->Start(options)){s.localReceiver.reset();s.counters.localError=5;}
            else s.counters.localError=0;
        }
    }
    // Independent rooms/tokens: keep existing cloud and LAN peers alive across
    // recovery. Never migrate or replay a media session into another backend.
    if(s.localBackend)s.localBackend->Poll();
    if(s.localReceiver)s.localReceiver->Poll();
}
bool WebCastUnifiedHost::ApplyRetention(const nearcast::presentation::RetentionRequest& r){
    if(r.action!=nearcast::presentation::RetentionAction::Disconnect)return false;auto& s=*impl_;auto peer=s.provider.RetirePresentation(r.session);if(!peer)return s.localReceiver&&s.localReceiver->ApplyRetention(r);s.apply(s.signaling.Retire(*peer));return true;
}
bool WebCastUnifiedHost::SendTouchback(const PeerKey& key, const TouchbackFrame& frame){
    auto& s=*impl_;if(!s.started||s.stopped)return false;
    if(s.peers.find(mapKey(key))==s.peers.end())return false;
    if(!s.touchback.Binding(key))return false;
    auto bytes=EncodeTouchbackFrame(frame,1024*1024,1024);if(bytes.empty())return false;
    s.apply({Effect{EffectKind::BinaryDataSend,key,{},std::move(bytes)}});return true;
}
bool WebCastUnifiedHost::SendControlResponse(const PeerKey& key,const std::string& id,const std::string& method,const Json& result,const Json& error){
    auto& s=*impl_; if(!s.started||s.stopped)return false;
    auto effects=s.signaling.SendControlResponse(key,id,method,result,error);
    if(!effects.empty()){s.apply(std::move(effects));return true;}
    return s.localReceiver&&s.localReceiver->SendControlResponse(key,id,method,result,error);
}
bool WebCastUnifiedHost::OpenTouchback(const nearcast::presentation::PresentationControlTarget& target,const std::string& commandId,const std::string& mode,const Json& extra){
    auto& s=*impl_; if(!s.started||s.stopped||commandId.empty())return false;
    for(const auto& peer:s.touchback.Peers()){
        const auto binding=s.touchback.Binding(peer); if(!binding||!(binding->target==target))continue;
        if(!s.touchback.BeginOpen(peer,commandId,mode))return false;
        Json params={{"controlVersion",1U},{"runtimeInstanceId",s.options.runtimeInstanceId},
            {"target",{{"sessionId",target.session.id},{"sessionGeneration",std::to_string(target.session.generation)},
                {"slotId",std::to_string(target.slotId)},{"bindingGeneration",std::to_string(target.bindingGeneration)},
                {"lifecycleGeneration",std::to_string(target.lifecycleGeneration)}}},
            {"streamKind","touchback"},{"format","touch-batch-v1"},{"preferredMode",mode},
            {"supportedModes",Json::array({"touch","mouse"})},{"canvasRevision",std::to_string(target.lifecycleGeneration)},
            {"geometryRevision",std::to_string(target.bindingGeneration)},{"canvasToken",binding->canvasToken},
            {"geometryToken",binding->geometryToken},{"maxBatchEvents",1024},{"maxFrameBytes",1024U*1024U},
            {"maxContacts",16},{"modeRequirement","preferred"},{"commandId",commandId}};
        for(auto it=extra.begin();it!=extra.end();++it)params[it.key()]=it.value();
        s.pendingTouchbackControls[commandId]={peer,"input.openStream"};
        auto effects=s.signaling.SendControlRequest(peer,commandId,"input.openStream",params); if(effects.empty()){s.pendingTouchbackControls.erase(commandId);return false;} s.apply(std::move(effects)); return true;
    }
    return s.localReceiver&&s.localReceiver->OpenTouchback(target,commandId,mode,extra);
}
bool WebCastUnifiedHost::CloseTouchback(const nearcast::presentation::PresentationControlTarget& target,const std::string& commandId,const std::string& reason){
    auto& s=*impl_; if(!s.started||s.stopped||commandId.empty())return false;
    for(const auto& peer:s.touchback.Peers()){
        const auto binding=s.touchback.Binding(peer); if(!binding||!(binding->target==target))continue;
        if(!s.touchback.BeginClose(peer,commandId))return false;
        if(const auto reset=s.touchback.BuildReset(peer,2))s.apply({Effect{EffectKind::BinaryDataSend,peer,{},EncodeTouchbackFrame(*reset,1024*1024,1024)}});
        const auto current=s.touchback.Binding(peer); if(!current)return false;
        Json params={{"controlVersion",1U},{"runtimeInstanceId",s.options.runtimeInstanceId},
            {"target",{{"sessionId",target.session.id},{"sessionGeneration",std::to_string(target.session.generation)},
                {"slotId",std::to_string(target.slotId)},{"bindingGeneration",std::to_string(target.bindingGeneration)},
                {"lifecycleGeneration",std::to_string(target.lifecycleGeneration)}}},
            {"streamKind","touchback"},{"streamId",current->streamId},{"epoch",current->epoch},
            {"reason",reason},{"finalSeqId",current->nextOutgoingSequence?current->nextOutgoingSequence-1:0},{"commandId",commandId}};
        s.pendingTouchbackControls[commandId]={peer,"input.closeStream"};
        auto effects=s.signaling.SendControlRequest(peer,commandId,"input.closeStream",params); if(effects.empty()){s.pendingTouchbackControls.erase(commandId);return false;} s.apply(std::move(effects)); return true;
    }
    return s.localReceiver&&s.localReceiver->CloseTouchback(target,commandId,reason);
}
bool WebCastUnifiedHost::AcceptTouchbackOpen(const PeerKey& peer,const Json& response){
    auto& s=*impl_; const auto binding=s.touchback.Binding(peer); if(!binding||!response.is_object())return false;
    const auto result=response.contains("result")?response.at("result"):response;
    if(!result.is_object())return false;
    return s.touchback.AcceptOpen(peer,response.value("id",std::string{}),result.value("streamId",0U),result.value("epoch",0U),result.value("canvasToken",0U),result.value("geometryToken",0U),result.value("acceptedMode",std::string{}),result.value("revision",std::string{}));
}
bool WebCastUnifiedHost::AcceptTouchbackClose(const PeerKey& peer,const Json& response){
    auto& s=*impl_; const auto binding=s.touchback.Binding(peer); if(!binding||!response.is_object())return false;
    const auto result=response.contains("result")?response.at("result"):response;
    return result.is_object()&&result.value("closed",false)&&s.touchback.AcceptClose(peer,response.value("id",std::string{}),result.value("epoch",0U));
}
bool WebCastUnifiedHost::SendTouchback(const nearcast::presentation::PresentationControlTarget& target, const TouchbackFrame& input){
    auto& s=*impl_;if(!s.started||s.stopped)return false;
    const auto prepared=s.touchback.PrepareOutgoing(target,input);
    if(!prepared)return s.localReceiver&&s.localReceiver->SendTouchback(target,input);
    for(const auto& peer:s.touchback.Peers()){
        const auto current=s.touchback.Binding(peer);if(!current||!(current->target==target))continue;
        const auto bytes=EncodeTouchbackFrame(*prepared,1024*1024,1024);if(bytes.empty())return false;
        s.apply({Effect{EffectKind::BinaryDataSend,peer,{},bytes}});return true;
    }
    return false;
}
std::optional<TouchbackBinding> WebCastUnifiedHost::TouchbackBindingFor(const nearcast::presentation::PresentationControlTarget& target) const{
    for(const auto& peer:impl_->touchback.Peers()){
        const auto binding=impl_->touchback.Binding(peer);if(binding&&binding->target==target)return binding;
    }
    return impl_->localReceiver?impl_->localReceiver->TouchbackBindingFor(target):std::nullopt;
}
bool WebCastUnifiedHost::TouchbackTargetMatches(const PeerKey& peer, const nearcast::presentation::PresentationControlTarget& target) const {
    const auto binding=impl_->touchback.Binding(peer);
    if(binding&&binding->target==target)return true;
    return impl_->localReceiver&&impl_->localReceiver->TouchbackTargetMatches(peer,target);
}
bool WebCastUnifiedHost::ResetTouchback(const nearcast::presentation::PresentationControlTarget& target){
    for(const auto& peer:impl_->touchback.Peers()){
        const auto binding=impl_->touchback.Binding(peer);if(!binding||!(binding->target==target))continue;
        const auto reset=impl_->touchback.BuildReset(peer,2);return reset&&SendTouchback(peer,*reset);
    }
    return impl_->localReceiver&&impl_->localReceiver->ResetTouchback(target);
}
bool WebCastUnifiedHost::OwnsPresentation(const nearcast::presentation::SessionKey& session)const {
    return impl_->provider.OwnsPresentation(session)||(impl_->localReceiver&&impl_->localReceiver->OwnsPresentation(session));
}
std::size_t WebCastUnifiedHost::StopCurrentPeers(){
    auto& s=*impl_;const auto peers=s.signaling.Peers();
    for(const auto& peer:peers)s.apply(s.signaling.Retire(peer));
    return peers.size()+(s.localReceiver?s.localReceiver->StopCurrentPeers():0);
}
void WebCastUnifiedHost::Stop(){
    auto& s=*impl_;if(s.stopped)return;s.stopped=true;
    if(s.localReceiver){s.localReceiver->Stop();s.localReceiver.reset();}
    if(s.localBackend){s.localBackend->Stop();s.localBackend.reset();}
    {std::lock_guard<std::mutex> lock(s.ingress->mutex);s.ingress->sealed=true;s.ingress->events.clear();s.ingress->bytes=0;}
    s.apply(s.signaling.Stop());if(s.transport){s.transport->Stop();s.transport.reset();}
    while(!s.peers.empty())s.close({s.peers.begin()->first.first,s.peers.begin()->first.second});
    {std::lock_guard<std::mutex> lock(s.reapMutex);s.reapStop=true;}s.reapWake.notify_all();if(s.reaper.joinable())s.reaper.join();s.provider.Stop();
}
WebCastHostSnapshot WebCastUnifiedHost::Snapshot()const{auto& s=*impl_;auto out=s.counters;out.signaling=s.signaling.Snapshot();out.provider=s.provider.Snapshot();out.nativePeers=s.peers.size();out.reaping=s.reaping;
    out.cloudReady=out.signaling.state==SignalingState::Ready;
    for(const auto& peer:s.peers){auto p=peer.second->Snapshot();out.nativeDropped+=p.dropped;out.nativeRejected+=p.rejected;}
    if(s.localBackend){const auto local=s.localBackend->Snapshot();out.localRunning=local.running;out.localPort=local.port;out.localError=local.error;}
    if(s.localReceiver){const auto local=s.localReceiver->Snapshot();out.localReady=local.signaling.state==SignalingState::Ready;
        if(!out.cloudReady&&out.localReady)out.signaling=local.signaling;
        out.nativePeers+=local.nativePeers;out.reaping+=local.reaping;out.videoBuffers+=local.videoBuffers;out.audioBuffers+=local.audioBuffers;
        out.faults+=local.faults;out.reconnects+=local.reconnects;out.nativeDropped+=local.nativeDropped;out.nativeRejected+=local.nativeRejected;
        out.provider.sessions+=local.provider.sessions;out.provider.queuedBytes+=local.provider.queuedBytes;out.provider.submitted+=local.provider.submitted;out.provider.dropped+=local.provider.dropped;out.provider.rejected+=local.provider.rejected;
    }return out;}
std::string WebCastUnifiedHost::PrivatePairCode()const{if(impl_->signaling.Snapshot().state==SignalingState::Ready)return impl_->signaling.PrivatePairCode();return PrivateLocalPairCode();}
WebCastBackendObservation WebCastUnifiedHost::BackendObservation()const {
    const auto& s=*impl_;WebCastBackendObservation out;if(!s.started)return out;
    out.enabled=true;out.stopped=s.stopped;out.fallbackEnabled=s.options.localFallback;
    out.localStartAttempts=s.counters.localStartAttempts;out.lastLocalStartError=s.counters.localError;
    const auto node=[](const Impl& owner){WebCastSignalingObservation n;
        n.state=owner.signaling.Snapshot().state;n.transportConnected=!owner.stopped&&owner.socketOpen;
        n.retainedPeers=owner.peers.size();n.lastNetworkError=owner.counters.lastNetworkError;
        for(const auto& p:owner.peers)if(p.second->Snapshot().channelOpen)++n.connectedPeers;return n;};
    out.cloud=node(s);
    out.localService=!out.fallbackEnabled?LocalWebCastServiceState::Disabled:
        s.stopped?LocalWebCastServiceState::Stopped:s.counters.localError?LocalWebCastServiceState::Failed:LocalWebCastServiceState::Dormant;
    if(s.localBackend){const auto local=s.localBackend->Snapshot();
        out.localPort=local.running?local.port:0;out.lastLocalStartError=local.error;
        out.localService=local.running?LocalWebCastServiceState::Running:local.error?LocalWebCastServiceState::Failed:out.localService;}
    if(s.localReceiver)out.local=node(*s.localReceiver->impl_);
    if(!s.stopped){
        if(out.cloud.state==SignalingState::Ready&&out.cloud.transportConnected)out.selected=WebCastBackendKind::Cloud;
        else if(out.localService==LocalWebCastServiceState::Running&&out.local.state==SignalingState::Ready&&out.local.transportConnected)out.selected=WebCastBackendKind::Local;
    }
    return out;
}
std::string WebCastUnifiedHost::PrivateLocalPairCode()const{return impl_->localReceiver?impl_->localReceiver->PrivatePairCode():std::string{};}
std::vector<std::string> WebCastUnifiedHost::PrivateLocalSenderUrls()const{return impl_->localBackend?impl_->localBackend->PrivateSenderUrls():std::vector<std::string>{};}
std::vector<PeerKey> WebCastUnifiedHost::WaitingForSharePeers()const {
    std::vector<PeerKey> waiting;
    for(const auto& peer:impl_->peers){
        const auto state=peer.second->Snapshot();
        if(state.channelOpen && !state.videoBuffers)waiting.push_back({peer.first.first,peer.first.second});
    }
    if(impl_->localReceiver)for(auto peer:impl_->localReceiver->WaitingForSharePeers()){peer.id="local:"+peer.id;waiting.push_back(std::move(peer));}
    return waiting;
}
}
