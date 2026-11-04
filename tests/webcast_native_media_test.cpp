#include "webcast/GstWebRtcReceiver.h"
#include "webcast/WebCastReceiverProvider.h"
#include "webcast/WebCastUnifiedHost.h"
#include "media/gstreamer/GStreamerRuntime.h"
#include <gst/gst.h>
#include <gst/webrtc/webrtc.h>
#include <gst/sdp/sdp.h>
#include <chrono>
#include <deque>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
using namespace nearcast::webcast;
using namespace std::chrono_literals;
static void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
// Generated native sender is test-only: no desktop/microphone capture and no
// public service. It mirrors the browser's data-first, media-later lifecycle.
#include "webcast_native_fixture.h"
using webcast_fixture::Sender;
using webcast_fixture::Wire;
using webcast_fixture::FakeTransport;
struct Session {
    WebCastSignaling signaling;PeerKey key;GstWebRtcReceiver receiver;Sender sender;
    std::uint64_t video=0,audio=0;bool nativeChannel=false;std::vector<WebCastMediaFrame> frames;
    WebCastReceiverProvider* provider=nullptr;PeerKey productKey;
    explicit Session(WebCastReceiverProvider* output=nullptr,std::string id="sender"):provider(output),productKey{std::move(id),1}{
        signaling.SocketOpened(0);auto epoch=signaling.Snapshot().socketEpoch;
        signaling.Receive(epoch,R"({"type":"created","roomId":"room","userId":"host","hostUserId":"host","pairCode":"2234","maxMembers":32})");
        auto joined=signaling.Receive(epoch,R"({"type":"joined","roomId":"room","hostUserId":"host","userId":"sender"})");
        check(!joined.empty(),"test signaling peer admitted");key=joined.front().peer;
        check(receiver.Start(""),"native receiver starts with real WebRTC factories");
        if(provider)check(provider->Open(productKey),"WebCast provider opens independent peer");
        check(receiver.ReceiveSignal("offer",sender.Offer()),"data-only offer accepted");
    }
    void Dispatch(const Effects& effects){for(const auto& e:effects){
        if(e.kind==EffectKind::RemoteSignal)check(receiver.ReceiveSignal(e.payload["type"],e.payload["payload"]),"receiver accepts verified peer signal");
        if(e.kind==EffectKind::SocketSend){const auto type=e.payload["type"].get<std::string>();if(type=="answer")sender.Apply(type,e.payload["answer"]);else if(type=="ice-candidate")sender.Apply(type,e.payload["candidate"]);}
        if(e.kind==EffectKind::DataSend){if(!receiver.SendData(e.payload.dump()))Dispatch(signaling.DataSendFailed(e));}
    }}
    void Pump(){
        std::deque<Json> ice;std::deque<std::string> data;{std::lock_guard<std::mutex> lock(sender.mutex);ice.swap(sender.candidates);data.swap(sender.data);}
        for(auto& candidate:ice){if(nativeChannel&&sender.Open())sender.Send({{"action","webrtc-signal"},{"data",{{"type","ice-candidate"},{"payload",candidate}}}});else check(receiver.ReceiveSignal("ice-candidate",candidate),"initial ICE accepted");}
        for(auto& text:data){auto j=Json::parse(text);if(j["action"]=="webrtc-signal")sender.Apply(j["data"]["type"],j["data"]["payload"]);}
        for(auto& event:receiver.Poll()){
            if(event.kind!=RtcEventKind::Media)std::cout<<"rtc-event kind="<<static_cast<int>(event.kind)<<" signal="<<(event.kind==RtcEventKind::Signal?event.type:"")<<std::endl;
            switch(event.kind){
            case RtcEventKind::Signal:Dispatch(signaling.SendSignal(key,event.type,event.payload));break;
            case RtcEventKind::ChannelOpened:nativeChannel=true;signaling.ChannelState(key,true);break;
            case RtcEventKind::ChannelClosed:nativeChannel=false;signaling.ChannelState(key,false);break;
            case RtcEventKind::Data:Dispatch(signaling.ReceiveData(key,event.type));break;
            case RtcEventKind::Media:{auto& f=event.frame;check(f.chunk.recoveredTimestampValid&&f.chunk.recoveredPlayoutAgeValid,"post-recovery helper timing is explicit");
                if(f.descriptor.kind==nearcast::media::EncodedMediaKind::Video){++video;check(f.descriptor.codec=="h264"&&f.descriptor.width==160&&f.descriptor.height==90,"actual H264 source dimensions");}
                else{++audio;check(f.descriptor.codec=="pcm"&&f.descriptor.transportFormat=="s16le"&&f.descriptor.sampleRate==48000&&f.descriptor.channels==2,"Opus is decoded to explicit stereo PCM");}
                if(provider)check(provider->Enqueue(productKey,f),"provider accepts recovered media");
                frames.push_back(std::move(f));if(frames.size()>128)frames.erase(frames.begin());break;}
            case RtcEventKind::Fault:throw std::runtime_error("native receiver fault: "+event.type);
            default:break;
        }}
    }
    template<class P>void Wait(P predicate,const char* why,int seconds=12){auto end=std::chrono::steady_clock::now()+std::chrono::seconds(seconds);while(std::chrono::steady_clock::now()<end){Pump();if(predicate())return;std::this_thread::sleep_for(5ms);}auto snapshot=receiver.Snapshot();GstWebRTCPeerConnectionState connection;GstWebRTCICEConnectionState ice;g_object_get(sender.rtc,"connection-state",&connection,"ice-connection-state",&ice,nullptr);std::cerr<<"timeout native negotiating="<<snapshot.negotiating<<" queued="<<snapshot.queuedBytes<<" rejected="<<snapshot.rejected<<" sender connection="<<connection<<" ice="<<ice<<'\n';throw std::runtime_error(why);}
};
static void hostLifecycle(){
    using namespace nearcast::media::gstreamer::presentation;
    auto runtime=std::make_shared<HidConcurrentPresentationRuntime>();HidUnifiedPresentationOptions out;out.outputMode=PresentationOutputMode::SyntheticTest;
    check(runtime->Start(out),"cloud owner injected runtime");auto wire=std::make_shared<Wire>();
    WebCastUnifiedHost host(runtime,[wire]{return std::make_unique<FakeTransport>(wire);});WebCastHostOptions options;options.localFallback=false;options.stunServer="";
    check(host.Start(options)&&wire->starts==1,"cloud owner connects opt-in transport");wire->opened();host.Poll();
    check(!wire->sent.empty()&&wire->sent.front()["type"]=="create_room","cloud owner creates room through signaling contract");wire->sent.clear();
    wire->message(R"({"type":"reconnection_token","token":"private-fixture-token"})");
    wire->message(R"({"type":"created","roomId":"r","userId":"h","hostUserId":"h","pairCode":"4321","maxMembers":32})");host.Poll();
    check(host.PrivatePairCode()=="4321","pair code available through private owner API only");
    wire->message(R"({"type":"joined","roomId":"r","hostUserId":"h","userId":"s"})");host.Poll();
    check(host.Snapshot().nativePeers==1&&runtime->Snapshot().sessionCount==0,"data-only join must not occupy a visible slot");
    check(host.WaitingForSharePeers().empty(),"room membership alone cannot show a connected waiting guide");
    check(wire->refreshes==0,"data-only admission is not a successful-casting refresh trigger");
    Sender sender;std::vector<TouchbackFrame> touchbackFrames;
    auto incoming=[&](const std::string& type,const Json& payload){wire->message(Json{{"type",type},{"roomId","r"},{"userId","s"},{"hostUserId","h"},{"targetId","h"},{type=="offer"?"offer":"candidate",payload}}.dump());};
    incoming("offer",sender.Offer());
    auto pump=[&]{
        std::deque<Json> candidates;std::deque<std::string> data;std::deque<std::vector<std::uint8_t>> binary;
        {std::lock_guard<std::mutex> lock(sender.mutex);candidates.swap(sender.candidates);data.swap(sender.data);binary.swap(sender.binary);}
        for(const auto& bytes:binary){
            const auto frame=DecodeTouchbackFrame({bytes.data(),bytes.size()},1024*1024,1024);
            check(frame.has_value(),"real control DataChannel delivers valid binary touchback frames");touchbackFrames.push_back(*frame);
        }
        for(const auto& candidate:candidates)incoming("ice-candidate",candidate);
        for(const auto& text:data){
            auto j=Json::parse(text);
            if(j["action"]=="webrtc-signal")sender.Apply(j["data"]["type"],j["data"]["payload"]);
            else if(j["action"]=="axtp-control"&&j["method"]=="input.openStream"){
                const auto& p=j["params"];
                sender.Send({{"action","axtp-control"},{"id",j["id"]},{"method","input.openStream"},{"result",{
                    {"streamId",p.value("slotId",std::string("0"))=="0"?1U:2U},{"epoch",1U},{"acceptedMode",p.value("preferredMode",std::string("touch"))},
                    {"format","touch-batch-v1"},{"canvasToken",p.value("canvasToken",0U)},{"geometryToken",p.value("geometryToken",0U)},
                    {"revision","fixture-open"},{"accepted",true}}}});
            } else if(j["action"]=="axtp-control"&&j["method"]=="input.closeStream"){
                const auto& p=j["params"];sender.Send({{"action","axtp-control"},{"id",j["id"]},{"method","input.closeStream"},{"result",{{"streamId",p.value("streamId",1U)},{"epoch",p.value("epoch",1U)},{"closed",true}}}});
            }
        }
        host.Poll();while(!wire->sent.empty()){auto j=std::move(wire->sent.front());wire->sent.pop_front();if(j["type"]=="answer")sender.Apply("answer",j["answer"]);if(j["type"]=="ice-candidate")sender.Apply("ice-candidate",j["candidate"]);}
        runtime->PollPresentation();
    };
    auto wait=[&](auto predicate,const char* why){auto until=std::chrono::steady_clock::now()+12s;while(std::chrono::steady_clock::now()<until){pump();if(predicate())return;std::this_thread::sleep_for(5ms);}throw std::runtime_error(why);};
    wait([&]{return sender.Open()&&host.WaitingForSharePeers().size()==1;},"actual serial owner completes data-first peer and projects waiting UI");
    const auto waitingPeer=host.WaitingForSharePeers().front();
    check(waitingPeer.id=="s"&&waitingPeer.generation>0&&runtime->Snapshot().sessionCount==0,"waiting guide keeps exact peer generation without fake media admission");
    sender.AddMedia();sender.Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",sender.Offer()}}}});
    wait([&]{return !runtime->Snapshot().presentedSessions.empty()&&host.Snapshot().audioBuffers>10;},"actual cloud owner routes DC renegotiation into shared media");
    check(host.WaitingForSharePeers().empty(),"first actual video removes pre-share guidance");
    wait([&]{return wire->refreshes==1;},"new source reaching actual presentation requests a fresh authoritative code");
    const auto codeRefreshVideo=host.Snapshot().videoBuffers;
    wait([&]{return host.Snapshot().videoBuffers>codeRefreshVideo+5;},"continue media after fresh-code request");
    check(wire->refreshes==1,"subsequent frames do not rotate the pairing code repeatedly");
    wait([&]{return !touchbackFrames.empty();},"presented WebCast sends a BIND over the actual binary DataChannel");
    check(touchbackFrames.size()==1&&touchbackFrames.front().kind==TouchbackFrameKind::Bind,"ordinary presentation frames do not repeat BIND");
    const auto bind=DecodeTouchbackBindPayload({touchbackFrames.front().controlPayload.data(),touchbackFrames.front().controlPayload.size()});
    const auto presentation=runtime->Snapshot();
    const auto slot=std::find_if(presentation.slots.begin(),presentation.slots.end(),[](const auto& value){return value.occupant.has_value();});
    check(bind.has_value()&&slot!=presentation.slots.end(),"BIND describes an occupied product slot");
    const nearcast::presentation::PresentationControlTarget target{*slot->occupant,slot->slotId,slot->bindingGeneration,presentation.lifecycleGeneration};
    check(bind->sessionId==target.session.id&&bind->sessionGeneration==target.session.generation&&bind->slotId==target.slotId&&
        bind->bindingGeneration==target.bindingGeneration&&bind->lifecycleGeneration==target.lifecycleGeneration&&!bind->bindingToken.empty(),"binary BIND identifies the exact presented owner");
    TouchbackFrame down;down.streamId=1;down.records={{65535,TouchbackPhase::Down,0,32768,16384,0,0,0,0}};
    auto staleTarget=target;++staleTarget.bindingGeneration;
    check(!host.SendTouchback(staleTarget,down),"stale picture binding cannot consume a touchback sequence");
    check(!host.SendTouchback(target,down),"BIND alone cannot emit a touchback batch");
    check(host.OpenTouchback(target,"fixture-open","touch"),"receiver requests input.openStream after controller enable");
    wait([&]{return host.SendTouchback(target,down);},"sender accepts receiver-owned input.openStream");
    TouchbackFrame up=down;up.records.front().phase=TouchbackPhase::Up;
    check(host.SendTouchback(target,up),"terminal event uses the same target and contact identity");
    wait([&]{size_t batches=0;for(const auto& frame:touchbackFrames)if(frame.kind==TouchbackFrameKind::Batch)++batches;return batches>=2;},"BIND, Down and Up traverse real native WebRTC");
    std::vector<TouchbackFrame> batches;for(const auto& frame:touchbackFrames)if(frame.kind==TouchbackFrameKind::Batch)batches.push_back(frame);
    std::cerr<<"touchback batch count="<<batches.size()<<" first="<<batches[0].records[0].contactId<<","<<batches[0].records[0].x<<","<<batches[0].records[0].y<<" seq="<<batches[0].sequence<<" epoch="<<batches[0].epoch<<"\n";
    const auto downIt=std::find_if(batches.begin(),batches.end(),[](const auto& frame){return frame.sequence==0&&frame.records.size()==1&&frame.records[0].contactId==65535&&frame.records[0].phase==TouchbackPhase::Down&&frame.records[0].x==32768&&frame.records[0].y==16384;});
    check(downIt!=batches.end(),"binary Down retains high contact ID and normalized content coordinates");
    const auto upIt=std::find_if(batches.begin(),batches.end(),[](const auto& frame){return frame.sequence==1&&frame.records.size()==1&&frame.records[0].contactId==65535&&frame.records[0].phase==TouchbackPhase::Up;});
    check(upIt!=batches.end(),"binary Up follows the same contact in reliable order");
    TouchbackFrame remoteReset;remoteReset.kind=TouchbackFrameKind::Reset;remoteReset.streamId=touchbackFrames[0].streamId;remoteReset.epoch=touchbackFrames[0].epoch+1;
    const auto beforeResetFrames = touchbackFrames.size();
    sender.SendBinary(EncodeTouchbackFrame(remoteReset,1024*1024,1024));
    for (unsigned i = 0; i != 20; ++i) { pump(); std::this_thread::sleep_for(5ms); }
    check(touchbackFrames.size()==beforeResetFrames,"reset does not create an application ACK");
    check(host.SendTouchback(target,down)&&host.SendTouchback(target,up),"current picture resumes after sender RESET");
    wait([&]{return touchbackFrames.size()>=5;},"post-reset Down and Up are delivered");
    batches.clear();for(const auto& frame:touchbackFrames)if(frame.kind==TouchbackFrameKind::Batch)batches.push_back(frame);
    check(batches[batches.size()-2].epoch==remoteReset.epoch&&batches[batches.size()-2].sequence==0&&batches.back().sequence==1,
        "post-reset binary output starts a new sequence instead of causing another gap");
    auto late=wire->message;wire->closed(123);host.Poll();const auto before=host.Snapshot().videoBuffers;
    wait([&]{return wire->starts==2&&host.Snapshot().videoBuffers>before+5;},"P2P survives WSS loss while owner reconnects with token");
    check(wire->token=="private-fixture-token","reconnection token is reused privately");
    wire->opened();host.Poll();late(R"({"type":"room_closed","roomId":"r"})");host.Poll();
    check(host.Snapshot().nativePeers==1,"old socket epoch cannot close live P2P");
    wire->message(R"({"type":"restored","roomId":"r","userId":"h","hostUserId":"h","needsRenegotiation":true})");host.Poll();
    wire->message(R"({"type":"code_updated","roomId":"r","pairCode":"5678"})");host.Poll();check(host.PrivatePairCode()=="5678","restored room requests and exposes fresh private code");
    const auto presented=runtime->Snapshot().presentedSessions.front();
    nearcast::presentation::RetentionRequest retention;retention.session=presented;retention.action=nearcast::presentation::RetentionAction::Disconnect;
    check(host.ApplyRetention(retention)&&host.Snapshot().nativePeers==0,"shared UI/FIFO retirement fences exact WebCast peer before server ack");
    check(!host.SendTouchback(target,down),"retired WebCast picture cannot receive another contact");
    wire->message(R"({"type":"member_left","roomId":"r","userId":"s"})");host.Poll();
    check(host.Snapshot().nativePeers==0,"authoritative leave seals exact helper");
    auto stale=wire->message;host.Stop();stale(R"({"type":"joined","roomId":"r","userId":"late"})");host.Poll();
    check(host.PrivatePairCode().empty()&&host.Snapshot().nativePeers==0&&host.WaitingForSharePeers().empty(),"shutdown rejects late callback and clears private code and waiting peers");runtime->Stop();
}
int main(int argc,char** argv){try{
    const std::string root=NEARCAST_UNIFIED_GST_ROOT;nearcast::media::gstreamer::RuntimeConfig config;
    config.runtimeBinDirectory=root+"/bin";config.pluginPath=root+"/lib/gstreamer-1.0";config.pluginSystemPath=config.pluginPath;config.pluginScanner=root+"/libexec/gstreamer-1.0/gst-plugin-scanner.exe";
    check(nearcast::media::gstreamer::ConfigureGStreamerRuntime(config),"configure Gst for native WebRTC tests");
    if(argc==2&&std::string(argv[1])=="--missing-runtime-only"){
        // Model an incomplete deployed SDK in a separate process. Removing
        // WebRTC must prevent room/code/discovery publication before a join.
        auto* feature=gst_registry_find_feature(gst_registry_get(),"webrtcbin",GST_TYPE_ELEMENT_FACTORY);
        check(feature!=nullptr,"complete fixture SDK has WebRTC before removal");
        gst_registry_remove_feature(gst_registry_get(),feature);gst_object_unref(feature);
        using namespace nearcast::media::gstreamer::presentation;
        auto runtime=std::make_shared<HidConcurrentPresentationRuntime>();HidUnifiedPresentationOptions output;
        output.outputMode=PresentationOutputMode::SyntheticTest;
        check(runtime->Start(output),"shared output can start without WebRTC");
        auto wire=std::make_shared<Wire>();WebCastUnifiedHost host(runtime,[wire]{return std::make_unique<FakeTransport>(wire);});
        WebCastHostOptions options;std::string failure;options.diagnostic=[&](const auto& value){failure=value;};
        check(!host.Start(options),"missing WebRTC rejects receiver startup before advertising a usable room");
        check(wire->starts==0&&!host.Snapshot().localRunning&&host.PrivatePairCode().empty(),"missing WebRTC cannot publish discovery, signaling or a pairing code");
        check(failure=="missing_gstreamer_factory:webrtcbin","startup failure identifies the missing dependency without exposing peer data");
        host.Stop();runtime->Stop();return 0;
    }
    Session session;session.Wait([&]{return session.nativeChannel&&session.sender.Open();},"data-only initial P2P control channel opens");
    check(session.video==0&&session.audio==0,"data-only connection produces no fictitious media");
    session.sender.AddMedia();session.sender.Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",session.sender.Offer()}}}});
    session.Wait([&]{return session.video>=5&&session.audio>=10;},"real media arrives after DataChannel renegotiation");
    auto began=std::chrono::steady_clock::now();session.receiver.Seal();session.receiver.Stop();check(std::chrono::steady_clock::now()-began<4s,"native receiver bounded shutdown");
    check(session.receiver.Poll().empty()&&!session.receiver.ReceiveSignal("offer",Json::object()),"closed native peer is sealed");
    using namespace nearcast::media::gstreamer::presentation;
    auto runtime=std::make_shared<HidConcurrentPresentationRuntime>();HidUnifiedPresentationOptions options;
    options.outputMode=PresentationOutputMode::SyntheticTest;options.presentationCapacity=2;options.mediaDiagnostics=true;
    check(runtime->Start(options),"one injected shared product output");WebCastReceiverProvider provider(runtime);
    Session a(&provider,"a"),b(&provider,"b");
    auto pump=[&]{a.Pump();b.Pump();runtime->PollPresentation();};
    auto wait=[&](auto predicate,const char* why){auto until=std::chrono::steady_clock::now()+12s;while(std::chrono::steady_clock::now()<until){pump();if(predicate())return;std::this_thread::sleep_for(5ms);}throw std::runtime_error(why);};
    wait([&]{return a.nativeChannel&&b.nativeChannel&&a.sender.Open()&&b.sender.Open();},"two data-only peers connect");
    for(auto* p:{&a,&b}){p->sender.AddMedia();p->sender.Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",p->sender.Offer()}}}});}
    wait([&]{auto s=runtime->Snapshot();return s.presentedSessions.size()==2&&s.audioPipeline.mixed.buffers>s.audioPipeline.mixed.gapBuffers&&s.videoPipeline.outputProgress>0;},"two actual WebRTC peers decode and share output");
    const auto readyPeers=provider.PresentedPeers();
    check(readyPeers.size()==2&&std::find(readyPeers.begin(),readyPeers.end(),a.productKey)!=readyPeers.end()&&std::find(readyPeers.begin(),readyPeers.end(),b.productKey)!=readyPeers.end(),"readiness projection retains both exact peer generations");
    const auto epoch=runtime->Snapshot().videoPipeline.pipelineEpoch;
    provider.Close(a.productKey);a.receiver.Stop();check(provider.WaitForIdle(),"retirement cleanup drains");
    check(provider.PresentedPeers()==std::vector<PeerKey>{b.productKey},"retired peer cannot remain in code-refresh readiness projection");
    check(!provider.Enqueue(a.productKey,a.frames.back()),"late retired media cannot recreate source");
    const auto before=b.video;wait([&]{return b.video>before+5&&runtime->Snapshot().sessionCount==1;},"surviving peer advances after A retires");
    check(runtime->Snapshot().videoPipeline.pipelineEpoch==epoch,"retirement does not reset shared output clock");
    b.receiver.Stop();provider.Stop();check(runtime->Snapshot().sessionCount==0,"provider closes owned graph sessions");runtime->Stop();
    hostLifecycle();
    GstWebRtcReceiver unsupported;check(unsupported.Start(""),"unsupported-format test helper starts");
    check(!unsupported.ReceiveSignal("offer",{{"type","offer"},{"sdp","v=0\r\no=- 0 0 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\na=rtpmap:96 VP8/90000\r\n"}}),"unsupported codec is rejected instead of mislabeled H264");unsupported.Stop();
    std::cout<<"WebCast real data-first P2P, DataChannel media renegotiation, H264/Opus and shutdown passed\n";
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
