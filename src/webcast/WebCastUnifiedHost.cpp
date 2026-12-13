#include "webcast/WebCastUnifiedHost.h"
#include "webcast/WebCastInputPeer.h"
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
constexpr auto kControlCloseTimeout = std::chrono::seconds(1);
constexpr auto kShareSelectionTimeout = std::chrono::minutes(1);
std::uint64_t nowMs(){return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
std::uint32_t newInputSeed(){try{return std::random_device{}();}catch(...){return static_cast<std::uint32_t>(nowMs());}}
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
    struct RetiredPeer {
        std::unique_ptr<GstWebRtcReceiver> receiver;
        std::chrono::steady_clock::time_point controlCloseDeadline;
    };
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
    std::map<Key,std::unique_ptr<WebCastInputPeer>> inputPeers;
    std::unique_ptr<WebCastTransport> transport;
    std::map<Key,std::unique_ptr<GstWebRtcReceiver>> peers;
    std::set<Key> presented,pendingCodeRefresh,stoppedShares;
    std::map<Key,std::optional<std::chrono::steady_clock::time_point>> waitingForShare;
    std::mutex reapMutex;std::condition_variable reapWake;std::deque<RetiredPeer> retired;
    std::thread reaper;std::atomic<std::size_t> reaping{0};bool reapStop=false;
    bool started=false,stopped=false,socketOpen=false;
    std::uint64_t serial=0,epoch=0,retryAt=0;unsigned retryDelay=2000,maxPeers=4;
    WebCastHostSnapshot counters;
    std::uint64_t nextPrimingDiagnostic=0;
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
    void diagnostic(const std::string& reason){if(options.diagnostic)try{options.diagnostic(reason);}catch(...){}}
    Impl(std::shared_ptr<WebCastReceiverProvider::Runtime> r,TransportFactory f,std::string endpoint):runtime(r),provider(std::move(r),std::move(endpoint)),factory(std::move(f)){
        if(!factory)factory=[] {return std::make_unique<HttpTransport>();};
        reaper=std::thread([this]{for(;;){RetiredPeer peer;
            {std::unique_lock<std::mutex> lock(reapMutex);reapWake.wait(lock,[this]{return reapStop||!retired.empty();});if(retired.empty()&&reapStop)break;peer=std::move(retired.front());retired.pop_front();}
            peer.receiver->WaitForControlChannelClose(peer.controlCloseDeadline);
            peer.receiver->Stop();peer.receiver.reset();--reaping;
        }});
    }
    void reap(std::unique_ptr<GstWebRtcReceiver> peer,std::chrono::steady_clock::time_point controlCloseDeadline={}){
        peer->Seal();++reaping;{std::lock_guard<std::mutex> lock(reapMutex);retired.push_back({std::move(peer),controlCloseDeadline});}reapWake.notify_one();
    }
    void close(const PeerKey& key){provider.Close(key);presented.erase(mapKey(key));pendingCodeRefresh.erase(mapKey(key));waitingForShare.erase(mapKey(key));stoppedShares.erase(mapKey(key));auto i=peers.find(mapKey(key));if(i==peers.end())return;
        i->second->CloseControlChannel();inputPeers.erase(mapKey(key));const auto s=i->second->Snapshot();counters.nativeDropped+=s.dropped;counters.nativeRejected+=s.rejected;
        // Keep the sealed helper alive while the channel closes and flushes its queued leave.
        auto peer=std::move(i->second);peers.erase(i);reap(std::move(peer),std::chrono::steady_clock::now()+kControlCloseTimeout);
    }
    bool ReadyForJoins()const{return socketOpen&&signaling.Snapshot().codeAvailable;}
    void scheduleReconnect(){
        socketOpen=false;retryAt=nowMs()+retryDelay;retryDelay=std::min(30000U,retryDelay*2);
    }
    void disconnected(std::uint32_t error){
        if(!socketOpen&&(retryAt||stopped))return;
        counters.lastNetworkError=error;scheduleReconnect();
        apply(signaling.SocketClosed(epoch,error!=0));
    }
    void connect(){
        if(transport){transport->Stop();transport.reset();}
        const auto tag=++serial;auto input=ingress;transport=factory();
        if(!transport||!transport->Start(options.endpoint,options.name,signaling.PrivateReconnectionToken(),
            [input,tag]{input->push({0,tag,{}});},[input,tag](const std::string& text){input->push({1,tag,text});},
            [input,tag](std::uint32_t error){input->push({2,tag,{},error});})){
            ++counters.faults;retryAt=nowMs()+retryDelay;retryDelay=std::min(30000U,retryDelay*2);
        }
    }
    void prepareInput(const PeerKey& key){
        // Prepare a new input owner for this channel generation. Start its
        // handshake after the sender advertises compatible input capability.
        inputPeers.erase(mapKey(key));
        auto input=std::make_unique<WebCastInputPeer>(key,options.runtimeInstanceId,
            [this,key](const auto& bytes){const auto p=peers.find(mapKey(key));return p!=peers.end()&&p->second->SendData(bytes);},
            [this,key](const Json& message){
                const auto effects=signaling.SendProductMessage(key,message.at("action").get<std::string>(),message.at("data"));
                const auto p=peers.find(mapKey(key));return effects.size()==1&&p!=peers.end()&&p->second->SendData(effects.front().payload.dump());
            },
            [this,key](const Json& message){if(options.controlMessage)try{options.controlMessage(key,message);}catch(...){fault("input_owner_rejected");}},
            [this,key]{fault("input_session_fault");const auto p=peers.find(mapKey(key));if(p!=peers.end())p->second->CloseControlChannel();});
        input->SourceInfo(signaling.SourceInfo(key));
        inputPeers.emplace(mapKey(key),std::move(input));
    }
    void apply(Effects effects){
        std::deque<Effect> pending;for(auto& e:effects)pending.push_back(std::move(e));unsigned count=0;
        auto append=[&](Effects more){for(auto& e:more)pending.push_back(std::move(e));};
        while(!pending.empty()&&++count<=512){auto effect=std::move(pending.front());pending.pop_front();auto i=peers.find(mapKey(effect.peer));
            switch(effect.kind){
            case EffectKind::SocketSend:
                if(socketOpen&&(!transport||!transport->Send(effect.payload.dump()))){
                    scheduleReconnect();append(signaling.SocketClosed(epoch,true));
                }break;
            case EffectKind::DataSend:
                if(i==peers.end()||!i->second->SendData(effect.payload.dump()))append(signaling.DataSendFailed(effect));break;
            case EffectKind::ControlMessage:{
                const auto input=inputPeers.find(mapKey(effect.peer));
                if(input!=inputPeers.end()&&effect.payload.value("action",std::string{})=="nearcast-input-source") {
                    auto& peer = *input->second;
                    if (!peer.Started() && !peer.Start(nowMs(), newInputSeed())) break;
                    peer.Source(effect.payload.at("data"));
                }
                break;}
            case EffectKind::SourceInfo:{
                const auto input=inputPeers.find(mapKey(effect.peer));
                if(input!=inputPeers.end())input->second->SourceInfo(effect.payload);
                break;}
            case EffectKind::BinaryDataSend:
                if(i==peers.end()||!i->second->SendData(effect.binary))++counters.faults;
                break;
            case EffectKind::ShareState:
                if(i!=peers.end()){
                    const bool sharing=effect.payload.at("sharing").get<bool>();
                    diagnostic(sharing?"share_started":"share_stopped");
                    i->second->SetSharing(sharing);provider.SetSharing(effect.peer,sharing);
                    const auto key = mapKey(effect.peer);
                    if (!sharing) {
                        stoppedShares.insert(key);
                        waitingForShare.try_emplace(key);
                        presented.erase(key);
                        pendingCodeRefresh.erase(key);
                    } else {
                        stoppedShares.erase(key);
                        const auto waiting = waitingForShare.find(key);
                        if (waiting != waitingForShare.end()) waiting->second.reset();
                    }
                }break;
            case EffectKind::PeerOpened:{
                if(peers.size()>=maxPeers||reaping>=17||!provider.Open(effect.peer)){fault("peer_admission_limit");append(signaling.Retire(effect.peer));break;}
                auto peer=std::make_unique<GstWebRtcReceiver>();
                if(!peer->Start(options.stunServer)){fault("peer_start_failed");provider.Close(effect.peer);reap(std::move(peer));append(signaling.Retire(effect.peer));break;}
                peers.emplace(mapKey(effect.peer),std::move(peer));break;}
            case EffectKind::PeerClosed:close(effect.peer);break;
            case EffectKind::RemoteSignal:
                if(i!=peers.end()&&!i->second->ReceiveSignal(effect.payload["type"],effect.payload["payload"])){fault("peer_signal_rejected");append(signaling.Retire(effect.peer));}break;
            case EffectKind::Fault:++counters.faults;break;
            case EffectKind::Reconnect:
                fault(effect.payload.at("reason").get<std::string>());scheduleReconnect();break;
            default:break;
            }
        }
        if(!pending.empty())++counters.faults;
    }
    void ExpireShareSelections(std::chrono::steady_clock::time_point now) {
        std::vector<PeerKey> expired;
        for (auto& [key, deadline] : waitingForShare) {
            PeerKey peer{key.first, key.second};
            const auto selection = signaling.ShareSelection(peer);
            // Selection can be confirmed while the decoder is still priming.
            // Older senders can establish it by delivering video.
            const bool selected = selection ? *selection : peers.at(key)->Snapshot().videoBuffers != 0;
            if (selected) deadline.reset();
            else if (!deadline) deadline = now + kShareSelectionTimeout;
            else if (now >= *deadline) expired.push_back(std::move(peer));
        }
        for (const auto& peer : expired) {
            diagnostic("share_selection_timeout");
            apply(signaling.Retire(peer));
        }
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
    s.options.local.runtimeInstanceId=s.options.runtimeInstanceId;
    s.maxPeers=std::min(options.capacity+2,17U);s.signaling=WebCastSignaling(options.name,32);
    // Only the root owns discovery. A nested fallback receiver shares this
    // backend and explicitly disables both localDiscovery and localFallback.
    if(s.options.localDiscovery)s.startLocalBackend();
    s.started=true;s.unavailableFrom=nowMs();s.connect();return true;
}
void WebCastUnifiedHost::SetDisplayName(const std::string& name){
    auto& s=*impl_;if(!s.started||s.stopped)return;
    s.options.name=name;
    s.signaling.SetDisplayName(name);
    s.options.local.displayName=name;
    if(s.localBackend)s.localBackend->SetDisplayName(name);
}
void WebCastUnifiedHost::Poll(std::chrono::steady_clock::time_point shareSelectionTime){
    auto& s=*impl_;if(!s.started||s.stopped)return;
    std::deque<Impl::NetworkEvent> network;bool overflow=false;
    {std::lock_guard<std::mutex> lock(s.ingress->mutex);network.swap(s.ingress->events);s.ingress->bytes=0;overflow=s.ingress->overflow;s.ingress->overflow=false;}
    if(overflow){++s.counters.faults;s.disconnected(8);}
    for(auto& e:network){if(e.serial!=s.serial)continue;
        if(e.kind==0){
            s.socketOpen=true;s.retryAt=0;
            auto effects=s.signaling.SocketOpened(nowMs());s.epoch=s.signaling.Snapshot().socketEpoch;
            s.apply(std::move(effects));
        }
        else if(e.kind==1&&s.socketOpen){s.apply(s.signaling.Receive(s.epoch,e.text));if(s.ReadyForJoins())s.retryDelay=2000;}
        else if(e.kind==2)s.disconnected(e.error);
    }
    s.apply(s.signaling.Tick(nowMs()));
    std::vector<PeerKey> keys;for(const auto& p:s.peers)keys.push_back({p.first.first,p.first.second});
    for(const auto& key:keys){auto i=s.peers.find(mapKey(key));if(i==s.peers.end())continue;
        auto events=i->second->Poll();for(auto& e:events){if(!s.peers.count(mapKey(key)))break;
            switch(e.kind){
            case RtcEventKind::Signal:s.apply(s.signaling.SendSignal(key,e.type,e.payload));break;
            case RtcEventKind::ChannelOpened:s.diagnostic("control_opened");s.signaling.ChannelState(key,true);if(!s.presented.count(mapKey(key)))s.waitingForShare.try_emplace(mapKey(key));s.prepareInput(key);break;
            case RtcEventKind::ChannelClosed:s.diagnostic("control_closed");s.signaling.ChannelState(key,false);s.inputPeers.erase(mapKey(key));break;
            case RtcEventKind::Data:s.apply(s.signaling.ReceiveData(key,e.type));break;
            case RtcEventKind::BinaryData:{
                const auto input=s.inputPeers.find(mapKey(key));
                if(input!=s.inputPeers.end())input->second->Receive(e.binary,nowMs());
                else i->second->CloseControlChannel();
                break;}
            case RtcEventKind::Media:
                if(!i->second->AcceptsMedia(e.frame))break;
                if(e.frame.descriptor.kind==nearcast::media::EncodedMediaKind::Video)++s.counters.videoBuffers;else ++s.counters.audioBuffers;
                s.provider.Enqueue(key,std::move(e.frame));break;
            case RtcEventKind::TrackClosed:s.provider.CloseTrack(key,e.frame.descriptor.kind,e.frame.descriptor.key.generation);break;
            case RtcEventKind::Fault:
                if(e.payload.is_object()&&s.options.nativeDiagnostic)try{s.options.nativeDiagnostic(e.payload.dump());}catch(...){}
                s.fault(e.type);s.apply(s.signaling.Retire(key));break;
            }
        }
    }
    const auto presentedPeers=s.provider.PresentedPeers();std::set<Key> currentPresented;
    if(s.options.nativeDiagnostic&&nowMs()>=s.nextPrimingDiagnostic){
        s.nextPrimingDiagnostic=nowMs()+5000;
        const auto observed=s.runtime->CaptureControlSnapshot();
        for(const auto& session:observed.sessions)if(session.semantic.binding.protocol=="webcast"&&
            session.semantic.eligibility==nearcast::presentation::PresentationEligibility::Priming){
            const auto branch=[](const auto& value)->Json{return value?Json{{"state",static_cast<unsigned>(value->state)},
                {"queuedBuffers",value->queuedBuffers},{"queuedBytes",value->queuedBytes},{"serviceCount",value->serviceCount},
                {"decodedBuffers",value->decoded.buffers},{"decodedAspect",value->decodedVideoDisplayAspectRatio}}:Json();};
            const auto provider=s.provider.Snapshot();
            const auto value=Json{{"stage","webcast-priming"},{"awaitingVideoKeyframe",session.model.awaitingSafeVideoKeyFrame},
                {"videoOpen",session.model.videoTrackOpen},{"audioOpen",session.model.audioTrackOpen},
                {"video",branch(session.videoBranch)},{"audio",branch(session.audioBranch)},
                {"receivedVideo",s.counters.videoBuffers},{"receivedAudio",s.counters.audioBuffers},
                {"submitted",provider.submitted},{"rejected",provider.rejected},{"dropped",provider.dropped},
                {"outputVideo",observed.presentation.videoPipeline.outputProgress},{"runtimeRejected",observed.presentation.rejected}};
            try{s.options.nativeDiagnostic(value.dump());}catch(...){}
        }
    }
    for(const auto& key:presentedPeers)if(s.peers.count(mapKey(key))&&!s.stoppedShares.count(mapKey(key))){currentPresented.insert(mapKey(key));
        // Encoded RTP receipt is not a visible picture. Keep the waiting guide
        // through decoder/compositor priming, then hand off atomically to media.
        s.waitingForShare.erase(mapKey(key));
        if(s.presented.insert(mapKey(key)).second)s.pendingCodeRefresh.insert(mapKey(key));
        const auto session=s.provider.SessionForPeer(key);const auto snapshot=s.runtime->Snapshot();
        if(session&&snapshot.lifecycleGeneration){for(const auto& slot:snapshot.slots)if(slot.occupant&&*slot.occupant==*session){
            nearcast::presentation::PresentationControlTarget target{*session,slot.slotId,slot.bindingGeneration,snapshot.lifecycleGeneration};
            const auto input=s.inputPeers.find(mapKey(key));
            if(input!=s.inputPeers.end())input->second->Present(target);
            break;
        }}
    }
    for(auto it=s.presented.begin();it!=s.presented.end();)if(!currentPresented.count(*it)){
        const auto session=s.provider.SessionForPeer({it->first,it->second});
        const auto peer=s.peers.find(*it);
        // Retention is drained after this poll. Let it send leave before closing the channel.
        if(peer!=s.peers.end()&&(!session||!s.runtime->HasPendingRetentionRequest(*session)))
            peer->second->CloseControlChannel();
        s.inputPeers.erase(*it);it=s.presented.erase(it);
    }else ++it;
    s.ExpireShareSelections(shareSelectionTime);
    for(auto& input:s.inputPeers)input.second->Tick(nowMs());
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
    if(s.ReadyForJoins())s.unavailableFrom=0;
    else if(!s.unavailableFrom)s.unavailableFrom=now;
    if(s.options.localDiscovery&&!s.localBackend&&now>=s.nextLocalAttempt)s.startLocalBackend();
    if(!s.localReceiver&&(s.options.localDiscovery||(s.options.localFallback&&s.unavailableFrom&&now-s.unavailableFrom>=s.options.localFallbackDelayMs))){
        if(!s.localBackend&&now>=s.nextLocalAttempt)s.startLocalBackend();
        if(s.localBackend&&now>=s.nextLocalReceiverAttempt){
            s.nextLocalReceiverAttempt=now+30000;
            auto* backend=s.localBackend.get();
            s.localReceiver=std::make_unique<WebCastUnifiedHost>(s.runtime,[backend]{return backend->NewReceiverTransport();},"webcast-local");
            auto options=s.options;
            const auto callback=options.controlMessage;
            options.controlMessage=[callback](PeerKey peer,const Json& message){peer.id="local:"+peer.id;if(callback)callback(peer,message);};
            options.localFallback=false;options.localDiscovery=false;options.endpoint=backend->ReceiverEndpoint();options.stunServer.clear();
            if(!s.localReceiver->Start(options)){s.localReceiver.reset();s.counters.localError=5;}
            else s.counters.localError=0;
        }
    }
    // Independent rooms/tokens: keep existing cloud and LAN peers alive across
    // recovery. Never migrate or replay a media session into another backend.
    if(s.localBackend)s.localBackend->Poll();
    if(s.localReceiver)s.localReceiver->Poll(shareSelectionTime);
    if(s.localBackend)s.localBackend->UpdateAvailability(s.localReceiver&&s.localReceiver->impl_->ReadyForJoins(),s.ReadyForJoins());
}
bool WebCastUnifiedHost::ApplyRetention(const nearcast::presentation::RetentionRequest& r){
    if(r.action!=nearcast::presentation::RetentionAction::Disconnect)return false;auto& s=*impl_;auto peer=s.provider.RetirePresentation(r.session);if(!peer)return s.localReceiver&&s.localReceiver->ApplyRetention(r);s.apply(s.signaling.Retire(*peer));return true;
}
Json WebCastUnifiedHost::SourceInfoFor(const nearcast::presentation::PresentationControlTarget& target)const{
    for(const auto& peer:impl_->signaling.Peers()){
        const auto session=impl_->provider.SessionForPeer(peer);
        if(session&&*session==target.session)return impl_->signaling.SourceInfo(peer);
    }
    return impl_->localReceiver?impl_->localReceiver->SourceInfoFor(target):UnknownWebCastSource();
}
bool WebCastUnifiedHost::SendControlResponse(const PeerKey& key,const std::string& id,const std::string& method,const Json& result,const Json& error){
    auto& s=*impl_;if(key.id.rfind("local:",0)==0)return s.localReceiver&&s.localReceiver->SendControlResponse({key.id.substr(6),key.generation},id,method,result,error);
    const auto input=s.inputPeers.find(mapKey(key));return input!=s.inputPeers.end()&&input->second->Respond(id,method,result,error);
}
bool WebCastUnifiedHost::OpenTouchback(const nearcast::presentation::PresentationControlTarget& target,const std::string& command,bool mouseOnly){
    for(auto& input:impl_->inputPeers){const auto b=input.second->Binding();if(b&&b->target==target)return input.second->Open(target,command,mouseOnly);}
    return impl_->localReceiver&&impl_->localReceiver->OpenTouchback(target,command,mouseOnly);
}
bool WebCastUnifiedHost::RequestTouchbackConsent(const nearcast::presentation::PresentationControlTarget& target,const std::string& requestId,bool cancel){
    for(auto& input:impl_->inputPeers){const auto b=input.second->Binding();if(b&&b->target==target)return input.second->RequestConsent(target,requestId,cancel);}
    return impl_->localReceiver&&impl_->localReceiver->RequestTouchbackConsent(target,requestId,cancel);
}
bool WebCastUnifiedHost::CloseTouchback(const nearcast::presentation::PresentationControlTarget& target,const std::string& command,const std::string& reason){
    for(auto& input:impl_->inputPeers){const auto b=input.second->Binding();if(b&&b->target==target)return input.second->Close(target,command,reason);}
    return impl_->localReceiver&&impl_->localReceiver->CloseTouchback(target,command,reason);
}
bool WebCastUnifiedHost::SendTouchback(const nearcast::presentation::PresentationControlTarget& target,const TouchbackFrame& frame){
    for(auto& input:impl_->inputPeers){const auto b=input.second->Binding();if(b&&b->target==target)return input.second->Send(target,frame);}
    return impl_->localReceiver&&impl_->localReceiver->SendTouchback(target,frame);
}
std::optional<TouchbackBinding> WebCastUnifiedHost::TouchbackBindingFor(const nearcast::presentation::PresentationControlTarget& target)const{
    for(const auto& input:impl_->inputPeers){const auto b=input.second->Binding();if(b&&b->target==target)return b;}
    return impl_->localReceiver?impl_->localReceiver->TouchbackBindingFor(target):std::nullopt;
}
bool WebCastUnifiedHost::TouchbackTargetMatches(const PeerKey& peer,const nearcast::presentation::PresentationControlTarget& target)const{
    if(peer.id.rfind("local:",0)==0)return impl_->localReceiver&&impl_->localReceiver->TouchbackTargetMatches({peer.id.substr(6),peer.generation},target);
    const auto input=impl_->inputPeers.find(mapKey(peer));const auto b=input!=impl_->inputPeers.end()?input->second->Binding():std::nullopt;return b&&b->target==target;
}
void WebCastUnifiedHost::FenceTouchback(const nearcast::presentation::PresentationControlTarget& target){
    for(auto& input:impl_->inputPeers){const auto b=input.second->Binding();if(b&&b->target==target){input.second->Retire();return;}}
    if(impl_->localReceiver)impl_->localReceiver->FenceTouchback(target);
}
bool WebCastUnifiedHost::RetryTouchback(const nearcast::presentation::PresentationControlTarget& target){
    for(const auto& peer:impl_->peers){const auto session=impl_->provider.SessionForPeer({peer.first.first,peer.first.second});
        if(session&&*session==target.session)return peer.second->RequestControlChannel();}
    return impl_->localReceiver&&impl_->localReceiver->RetryTouchback(target);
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
    out.cloudReady=s.ReadyForJoins();
    for(const auto& peer:s.peers){auto p=peer.second->Snapshot();out.nativeDropped+=p.dropped;out.nativeRejected+=p.rejected;}
    if(s.localBackend){const auto local=s.localBackend->Snapshot();out.localRunning=local.running;out.localPort=local.port;out.localError=local.error;}
    if(s.localReceiver){const auto local=s.localReceiver->Snapshot();out.localReady=local.cloudReady;
        if(!out.cloudReady&&out.localReady)out.signaling=local.signaling;
        out.nativePeers+=local.nativePeers;out.reaping+=local.reaping;out.videoBuffers+=local.videoBuffers;out.audioBuffers+=local.audioBuffers;
        out.faults+=local.faults;out.reconnects+=local.reconnects;out.nativeDropped+=local.nativeDropped;out.nativeRejected+=local.nativeRejected;
        out.provider.sessions+=local.provider.sessions;out.provider.queuedBytes+=local.provider.queuedBytes;out.provider.submitted+=local.provider.submitted;out.provider.dropped+=local.provider.dropped;out.provider.rejected+=local.provider.rejected;
    }return out;}
std::string WebCastUnifiedHost::PrivatePairCode()const{
    const auto code=PrivateCloudPairCode();
    return code.empty()?PrivateLocalPairCode():code;
}
std::string WebCastUnifiedHost::PrivateCloudPairCode()const{return impl_->signaling.PrivatePairCode();}
WebCastBackendObservation WebCastUnifiedHost::BackendObservation()const {
    const auto& s=*impl_;WebCastBackendObservation out;if(!s.started)return out;
    out.enabled=true;out.stopped=s.stopped;out.fallbackEnabled=s.options.localFallback;
    out.localStartAttempts=s.counters.localStartAttempts;out.lastLocalStartError=s.counters.localError;
    const auto node=[](const Impl& owner){WebCastSignalingObservation n;
        const auto snapshot=owner.signaling.Snapshot();
        n.state=snapshot.state==SignalingState::Ready&&!snapshot.codeAvailable?SignalingState::AwaitingRestore:snapshot.state;
        n.transportConnected=!owner.stopped&&owner.socketOpen;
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
        if(impl_->waitingForShare.count(peer.first)||(state.channelOpen&&!state.videoBuffers))waiting.push_back({peer.first.first,peer.first.second});
    }
    if(impl_->localReceiver)for(auto peer:impl_->localReceiver->WaitingForSharePeers()){peer.id="local:"+peer.id;waiting.push_back(std::move(peer));}
    return waiting;
}
}
