#include "webcast/GstWebRtcReceiver.h"
#include "webcast/WebCastReceiverProvider.h"
#include "webcast/WebCastUnifiedHost.h"
#include "media/gstreamer/GStreamerRuntime.h"
#include <gst/gst.h>
#include <gst/webrtc/webrtc.h>
#include <gst/sdp/sdp.h>
#include <algorithm>
#include <chrono>
#include <deque>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <future>
#include <windows.h>
using namespace nearcast::webcast;
using namespace std::chrono_literals;
static void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
// Generated native sender is test-only: no desktop/microphone capture and no
// public service. It mirrors the browser's data-first, media-later lifecycle.
#include "webcast_native_fixture.h"
#include "typed_input_native_fixture.h"
using webcast_fixture::Sender;
using webcast_fixture::Wire;
using webcast_fixture::FakeTransport;
struct HardwareWindow {
    HWND window=nullptr;
    std::thread thread;
    explicit HardwareWindow(bool enabled){
        if(!enabled)return;
        std::promise<HWND> ready;auto result=ready.get_future();
        thread=std::thread([&ready]{
            const auto window=CreateWindowExW(0,L"STATIC",L"NearCast hardware stop fixture",WS_POPUP,0,0,1280,720,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
            ready.set_value(window);if(!window)return;
            MSG message;while(GetMessageW(&message,nullptr,0,0)>0){TranslateMessage(&message);DispatchMessageW(&message);}
            DestroyWindow(window);
        });
        window=result.get();if(!window){thread.join();throw std::runtime_error("hardware fixture owns an offscreen render window");}
    }
    ~HardwareWindow(){if(window)PostThreadMessageW(GetWindowThreadProcessId(window,nullptr),WM_QUIT,0,0);if(thread.joinable())thread.join();}
};
struct Session {
    WebCastSignaling signaling;PeerKey key;GstWebRtcReceiver receiver;Sender sender;
    std::uint64_t video=0,audio=0;bool nativeChannel=false;std::vector<WebCastMediaFrame> frames;
    WebCastReceiverProvider* provider=nullptr;PeerKey productKey;bool outputPaused=false;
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
                if(provider&&!outputPaused)check(provider->Enqueue(productKey,f),"provider accepts recovered media");
                frames.push_back(std::move(f));if(frames.size()>128)frames.erase(frames.begin());break;}
            case RtcEventKind::Fault:throw std::runtime_error("native receiver fault: "+event.type);
            default:break;
        }}
    }
    template<class P>void Wait(P predicate,const char* why,int seconds=12){auto end=std::chrono::steady_clock::now()+std::chrono::seconds(seconds);while(std::chrono::steady_clock::now()<end){Pump();if(predicate())return;std::this_thread::sleep_for(5ms);}auto snapshot=receiver.Snapshot();GstWebRTCPeerConnectionState connection;GstWebRTCICEConnectionState ice;g_object_get(sender.rtc,"connection-state",&connection,"ice-connection-state",&ice,nullptr);std::cerr<<"timeout native negotiating="<<snapshot.negotiating<<" queued="<<snapshot.queuedBytes<<" rejected="<<snapshot.rejected<<" sender connection="<<connection<<" ice="<<ice<<'\n';throw std::runtime_error(why);}
};
static void hostLifecycle(bool hardware=false,int videoWidth=160,int videoHeight=90){
    using namespace nearcast::media::gstreamer::presentation;
    HardwareWindow hardwareWindow(hardware);
    auto runtime=std::make_shared<HidConcurrentPresentationRuntime>();HidUnifiedPresentationOptions out;out.outputMode=PresentationOutputMode::SyntheticTest;
    if(hardware){
        out.outputMode=PresentationOutputMode::Product;out.videoWindowHandle=reinterpret_cast<std::uintptr_t>(hardwareWindow.window);
    }
    check(runtime->Start(out),"cloud owner injected runtime");auto wire=std::make_shared<Wire>();
    WebCastUnifiedHost host(runtime,[wire]{return std::make_unique<FakeTransport>(wire);});WebCastHostOptions options;options.localFallback=false;options.stunServer="";
    bool shareStopped=false,shareStarted=false;
    options.diagnostic=[&](const std::string& reason){
        if(reason=="share_stopped")shareStopped=true;
        if(reason=="share_started")shareStarted=true;
    };
    check(host.Start(options)&&wire->starts==1,"cloud owner connects opt-in transport");wire->opened();host.Poll();
    check(!wire->sent.empty()&&wire->sent.front()["type"]=="create_room","cloud owner creates room through signaling contract");wire->sent.clear();
    wire->message(R"({"type":"reconnection_token","token":"private-fixture-token"})");
    wire->message(R"({"type":"created","roomId":"r","userId":"h","hostUserId":"h","pairCode":"4321","maxMembers":32})");host.Poll();
    check(host.PrivatePairCode()=="4321","pair code available through private owner API only");
    wire->message(R"({"type":"joined","roomId":"r","hostUserId":"h","userId":"s"})");
    wire->message(R"({"type":"code_updated","roomId":"r","pairCode":"4322"})");host.Poll();
    check(host.Snapshot().nativePeers==1&&runtime->Snapshot().sessionCount==0,"data-only join must not occupy a visible slot");
    check(host.WaitingForSharePeers().empty(),"room membership alone cannot show a connected waiting guide");
    check(wire->refreshes==0,"data-only admission is not a successful-casting refresh trigger");
    auto shareSelectionTime=std::chrono::steady_clock::now()+1min;
    host.Poll(shareSelectionTime);
    check(host.Snapshot().nativePeers==1&&host.WaitingForSharePeers().empty(),"the selection deadline does not run while only room membership is known");
    Sender sender;typed_input_fixture::Server inputServer([&](const auto& bytes){sender.SendBinary(bytes);});bool sourceSent=false;
    bool senderReceivedLeave=false;
    bool checkingInitialPriming=false;
    auto incoming=[&](const std::string& type,const Json& payload){wire->message(Json{{"type",type},{"roomId","r"},{"userId","s"},{"hostUserId","h"},{"targetId","h"},{type=="offer"?"offer":"candidate",payload}}.dump());};
    incoming("offer",sender.Offer());
    auto pump=[&]{
        std::deque<Json> candidates;std::deque<std::string> data;std::deque<std::vector<std::uint8_t>> binary;
        {std::lock_guard<std::mutex> lock(sender.mutex);candidates.swap(sender.candidates);data.swap(sender.data);binary.swap(sender.binary);}
        for(const auto& bytes:binary)inputServer.consume(bytes);
        for(const auto& candidate:candidates)incoming("ice-candidate",candidate);
        for(const auto& text:data){const auto j=Json::parse(text);
            if(j["action"]=="webrtc-signal")sender.Apply(j["data"]["type"],j["data"]["payload"]);
            else if(j["action"]=="leave")senderReceivedLeave=j["data"]["reason"]=="kicked_by_host";
            else inputServer.product(j);
        }
        if(sender.Open()&&!sourceSent){sender.Send(inputServer.sourceInfo());sender.Send(inputServer.source());sourceSent=true;}
        host.Poll(shareSelectionTime);
        if(checkingInitialPriming&&sender.Open()&&runtime->Snapshot().presentedSessions.empty())
            check(!host.WaitingForSharePeers().empty(),"decoder priming cannot create an empty/hideable UI frame between waiting and presentation");
        while(!wire->sent.empty()){auto j=std::move(wire->sent.front());wire->sent.pop_front();if(j["type"]=="answer")sender.Apply("answer",j["answer"]);if(j["type"]=="ice-candidate")sender.Apply("ice-candidate",j["candidate"]);}
        runtime->PollPresentation();
    };
    auto wait=[&](auto predicate,const char* why){auto until=std::chrono::steady_clock::now()+12s;while(std::chrono::steady_clock::now()<until){pump();if(predicate())return;std::this_thread::sleep_for(5ms);}throw std::runtime_error(why);};
    wait([&]{return sender.Open()&&host.WaitingForSharePeers().size()==1;},"actual serial owner completes data-first peer and projects waiting UI");
    checkingInitialPriming=true;
    const auto waitingPeer=host.WaitingForSharePeers().front();
    check(waitingPeer.id=="s"&&waitingPeer.generation>0&&runtime->Snapshot().sessionCount==0,"waiting guide keeps exact peer generation without fake media admission");
    auto share=[&](const char* revision,bool active){sender.Send({{"action","nearcast-share-state"},{"data",{{"version",1},{"roomId","r"},{"senderUserId","s"},{"receiverUserId","h"},{"revision",revision},{"sharing",active}}}});};
    share("0",false);
    wait([&]{return shareStopped;},"receiver observes the app's initial idle state");
    shareSelectionTime+=59999ms;pump();
    check(host.Snapshot().nativePeers==1,"app can select a share just before the deadline");
    share("1",true);
    wait([&]{return shareStarted;},"receiver observes capture selection before the first frame");
    shareSelectionTime+=1ms;pump();
    check(host.Snapshot().nativePeers==1&&host.Snapshot().videoBuffers==0&&host.WaitingForSharePeers().size()==1,
        "selection cancels the deadline and preserves the guide during media startup");
    sender.AddMedia();if(hardware)sender.SetVideoSize(videoWidth,videoHeight);sender.Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",sender.Offer()}}}});
    wait([&]{return !runtime->Snapshot().presentedSessions.empty()&&host.Snapshot().audioBuffers>10;},"actual cloud owner routes DC renegotiation into shared media");
    checkingInitialPriming=false;
    // PollPresentation above can make the renderer visible after this pump's
    // host.Poll. Let the serial host consume that presentation on its next tick.
    wait([&]{return host.WaitingForSharePeers().empty();},"first actual video removes pre-share guidance");
    wait([&]{return wire->refreshes==1;},"new source reaching actual presentation requests a fresh authoritative code");
    wire->message(R"({"type":"code_updated","roomId":"r","pairCode":"4323"})");host.Poll();
    const auto codeRefreshVideo=host.Snapshot().videoBuffers;
    wait([&]{return host.Snapshot().videoBuffers>codeRefreshVideo+5;},"continue media after fresh-code request");
    check(wire->refreshes==1,"subsequent frames do not rotate the pairing code repeatedly");
    const auto presentation=runtime->Snapshot();
    const auto slot=std::find_if(presentation.slots.begin(),presentation.slots.end(),[](const auto& value){return value.occupant.has_value();});
    check(slot!=presentation.slots.end(),"typed source maps to occupied product slot");
    const nearcast::presentation::PresentationControlTarget target{*slot->occupant,slot->slotId,slot->bindingGeneration,presentation.lifecycleGeneration};
    wait([&]{const auto b=host.TouchbackBindingFor(target);return b&&b->transportReady&&b->sourceReady&&inputServer.ready&&!inputServer.target.is_null();},"standard APP_READY plus product source and target binding");
    check(inputServer.target["sessionId"]==target.session.id&&inputServer.target["sessionGeneration"]==std::to_string(target.session.generation),"text descriptor preserves exact product owner");
    TouchbackFrame down;down.cursor=1000;down.records={{65535,TouchbackPhase::Down,32768,16384},{7,TouchbackPhase::Down,49152,32768}};
    auto staleTarget=target;++staleTarget.bindingGeneration;
    check(!host.SendTouchback(staleTarget,down)&&!host.SendTouchback(target,down),"stale target or unopened context cannot emit input");
    check(host.OpenTouchback(target,"fixture-open"),"receiver opens typed input after explicit gate");
    wait([&]{return host.TouchbackBindingFor(target)->state==TouchbackStreamState::Active;},"real DC carries successful open response");
    check(host.SendTouchback(target,down),"two-finger Down is sent as one OS sample");
    auto up=down;up.cursor=1001;up.records[0].phase=TouchbackPhase::Up;up.records[1].phase=TouchbackPhase::Move;
    check(host.SendTouchback(target,up),"Up includes stationary active finger");
    auto last=down;last.cursor=1002;last.records={down.records[1]};last.records[0].phase=TouchbackPhase::Up;
    check(host.SendTouchback(target,last),"next sample removes terminated contact");
    wait([&]{return inputServer.samples.size()==3;},"all complete samples traverse native WebRTC");
    check(inputServer.samples[0].sequence==1&&inputServer.samples[1].sequence==2&&inputServer.samples[2].sequence==3&&inputServer.contacts.empty(),"independent endpoint verifies sequence and complete contact lifecycles");
    check(host.CloseTouchback(target,"fixture-close"),"normal close starts");
    wait([&]{return host.TouchbackBindingFor(target)->state==TouchbackStreamState::Bound;},"confirmed release and closed event complete close");
    const auto beforeInputFault=host.Snapshot().videoBuffers;
    sender.SendBinary({0,1,2});
    wait([&]{return !sender.Open();},"malformed input closes only dedicated control channel");
    wait([&]{return host.Snapshot().videoBuffers>beforeInputFault+5;},"input protocol fault does not stop video/audio");
    inputServer.ready=false;inputServer.target=nullptr;inputServer.sid="native-session-2";sourceSent=false;
    {std::lock_guard<std::mutex> lock(sender.mutex);sender.binary.clear();}
    check(host.RetryTouchback(target),"explicit operator retry rebuilds only control DC on existing media peer");
    wait([&]{const auto binding=host.TouchbackBindingFor(target);return sender.Open()&&binding&&binding->transportReady&&binding->sourceReady&&inputServer.ready;},"replacement control DC redoes source binding and APP_READY");
    check(host.OpenTouchback(target,"after-fault"),"new dedicated DC opens fresh input context");
    wait([&]{return host.TouchbackBindingFor(target)->state==TouchbackStreamState::Active;},"new session open result");
    down.cursor=2000;check(host.SendTouchback(target,down),"replacement session starts fresh contact sample");
    up=down;up.cursor=2001;for(auto& contact:up.records)contact.phase=TouchbackPhase::Up;
    check(host.SendTouchback(target,up),"replacement session releases both fingers");
    wait([&]{return inputServer.samples.size()==5;},"replacement input travels without media restart");
    check(inputServer.samples[3].sequence==1&&inputServer.samples[4].sequence==2,"new DC starts a new sequence domain");
    check(host.CloseTouchback(target,"after-fault-close"),"replacement native owner closes");
    wait([&]{return host.TouchbackBindingFor(target)->state==TouchbackStreamState::Bound;},"replacement owner release confirmed");
    const auto originalPresentation=runtime->Snapshot().presentedSessions.front();
    share("1",true);
    wait([&]{return host.Snapshot().videoBuffers>codeRefreshVideo+7;},"explicit sharing start keeps legacy active media");
    auto stopOffer=sender.Offer();auto& stopSdp=stopOffer["sdp"].get_ref<std::string&>();
    const auto firstMedia=stopSdp.find("m=");check(firstMedia!=std::string::npos,"media offer has m-lines");
    stopSdp.insert(firstMedia,"a=x-nearcast-share-state:2 0\r\n");incoming("offer",stopOffer);
    wait([&]{return runtime->Snapshot().sessionCount==0&&host.WaitingForSharePeers().size()==1;},"stop sharing clears visible session and returns to waiting guide");
    shareSelectionTime+=59999ms;pump();
    check(host.Snapshot().nativePeers==1&&sender.Open(),"stop sharing retains paired WebRTC/DataChannel peer");
    const auto stoppedFrames=host.Snapshot().videoBuffers;
    for(int i=0;i<40;++i){pump();std::this_thread::sleep_for(5ms);}
    check(runtime->Snapshot().sessionCount==0&&host.Snapshot().videoBuffers==stoppedFrames,"late RTP cannot revive stopped presentation");
    share("1",true);
    for(int i=0;i<10;++i){pump();std::this_thread::sleep_for(5ms);}
    check(runtime->Snapshot().sessionCount==0,"stale start cannot restore last frame");
    share("3",true);
    wait([&]{return !runtime->Snapshot().presentedSessions.empty()&&host.WaitingForSharePeers().empty();},"same peer resumes with fresh presentation after reselecting share");
    check(!(runtime->Snapshot().presentedSessions.front()==originalPresentation),"resumed share owns a new presentation identity");
    auto late=wire->message;wire->closed(123);host.Poll();const auto before=host.Snapshot().videoBuffers;
    wait([&]{return wire->starts==2&&host.Snapshot().videoBuffers>before+5;},"P2P survives WSS loss while owner reconnects with token");
    check(wire->token=="private-fixture-token","reconnection token is reused privately");
    wire->opened();host.Poll();late(R"({"type":"room_closed","roomId":"r"})");host.Poll();
    check(host.Snapshot().nativePeers==1,"old socket epoch cannot close live P2P");
    wire->message(R"({"type":"restored","roomId":"r","userId":"h","hostUserId":"h","needsRenegotiation":true})");host.Poll();
    wire->message(R"({"type":"code_updated","roomId":"r","pairCode":"5678"})");host.Poll();check(host.PrivatePairCode()=="5678","restored room requests and exposes fresh private code");
    const auto presented=runtime->Snapshot().presentedSessions.front();
    if (hardware) {
        check(host.ApplyRetention({presented,nearcast::presentation::RetentionAction::Disconnect}) &&
            host.Snapshot().nativePeers==0,"retirement fences exact WebCast peer before server ack");
    } else {
        WebCastReceiverProvider replacementProvider(runtime,"replacement-fixture");
        Session replacement(&replacementProvider,"replacement");
        replacement.Wait([&]{return replacement.nativeChannel&&replacement.sender.Open();},"replacement connects without taking the slot");
        replacement.sender.AddMedia();
        replacement.sender.Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",replacement.sender.Offer()}}}});
        wait([&]{
            replacement.Pump();
            const auto sessions=runtime->Snapshot().presentedSessions;
            return sessions.size()==1&&!(sessions.front()==presented);
        },"new source replaces the WebCast picture at capacity one");

        // UnifiedCastHost polls the WebCast owner before draining retention.
        host.Poll();
        const auto requests=runtime->TakeRetentionRequests();
        check(requests.size()==1&&requests.front().session==presented,"single-slot replacement requests retirement for the old peer");
        check(host.ApplyRetention(requests.front())&&host.Snapshot().nativePeers==0,"replaced WebCast peer is fenced immediately");
        check(std::any_of(wire->sent.begin(),wire->sent.end(),[](const auto& message){
            return message["type"]=="kick_member"&&message["targetId"]=="s";
        }),"replaced WebCast member is kicked through signaling");
        wait([&]{return senderReceivedLeave;},"replaced WebCast sender receives leave before backend acknowledgement");
    }
    check(!host.SendTouchback(target,down),"retired WebCast picture cannot receive another contact");
    wire->message(R"({"type":"member_left","roomId":"r","userId":"s"})");host.Poll();
    check(host.Snapshot().nativePeers==0,"authoritative leave seals exact helper");
    auto stale=wire->message;host.Stop();stale(R"({"type":"joined","roomId":"r","userId":"late"})");host.Poll();
    check(host.PrivatePairCode().empty()&&host.Snapshot().nativePeers==0&&host.WaitingForSharePeers().empty(),"shutdown rejects late callback and clears private code and waiting peers");runtime->Stop();
}

enum class ManualKickConnection { Online, SocketOffline, DataChannelClosed };

static void manualKickBrowser(ManualKickConnection connection)
{
    using namespace nearcast::media::gstreamer::presentation;
    using namespace nearcast::presentation;
    auto runtime = std::make_shared<HidConcurrentPresentationRuntime>();
    HidUnifiedPresentationOptions output;
    output.outputMode = PresentationOutputMode::SyntheticTest;
    check(runtime->Start(output), "manual-kick presentation runtime starts");

    auto wire = std::make_shared<Wire>();
    bool inputHandshakeFailed = false;
    bool receiverSawChannelClose = false;
    WebCastUnifiedHost host(runtime, [wire] { return std::make_unique<FakeTransport>(wire); });
    WebCastHostOptions options;
    options.localFallback = options.localDiscovery = false;
    options.stunServer.clear();
    options.diagnostic = [&](const std::string& reason) {
        if (reason == "input_session_fault") inputHandshakeFailed = true;
        if (reason == "control_closed") receiverSawChannelClose = true;
    };
    check(host.Start(options), "manual-kick WebCast receiver starts");
    wire->opened();
    host.Poll();
    wire->message(R"({"type":"reconnection_token","token":"fixture-token"})");
    wire->message(R"({"type":"created","roomId":"r","userId":"h","hostUserId":"h","pairCode":"4321","maxMembers":32})");
    wire->message(R"({"type":"joined","roomId":"r","hostUserId":"h","userId":"s"})");
    host.Poll();

    Sender sender;
    const Json kickedMessage = {{"action", "leave"}, {"data", {{"reason", "kicked_by_host"}}}};
    bool receivedLeave = false;
    bool receivedDataChannelAnswer = false;
    bool receivedInputFrames = false;
    std::vector<std::string> serverKicks;
    const auto forwardSignal = [&](const std::string& kind, const Json& payload) {
        wire->message(Json{{"type", kind}, {"roomId", "r"}, {"userId", "s"},
            {"hostUserId", "h"}, {"targetId", "h"},
            {kind == "offer" ? "offer" : "candidate", payload}}.dump());
    };
    const auto pump = [&] {
        std::deque<Json> candidates;
        std::deque<std::string> data;
        {
            std::lock_guard<std::mutex> lock(sender.mutex);
            candidates.swap(sender.candidates);
            data.swap(sender.data);
            // A browser that only uses text signaling never answers typed input.
            receivedInputFrames = receivedInputFrames || !sender.binary.empty();
            sender.binary.clear();
        }
        for (const auto& candidate : candidates) forwardSignal("ice-candidate", candidate);
        for (const auto& text : data) {
            const auto message = Json::parse(text);
            if (message == kickedMessage) receivedLeave = true;
            if (message["action"] == "webrtc-signal") {
                const auto& signal = message.at("data");
                sender.Apply(signal.at("type"), signal.at("payload"));
                if (signal.at("type") == "answer") receivedDataChannelAnswer = true;
            }
        }
        host.Poll();
        while (!wire->sent.empty()) {
            const auto message = std::move(wire->sent.front());
            wire->sent.pop_front();
            if (message["type"] == "answer") sender.Apply("answer", message.at("answer"));
            if (message["type"] == "ice-candidate") sender.Apply("ice-candidate", message.at("candidate"));
            if (message["type"] == "kick_member") serverKicks.push_back(message.at("targetId"));
        }
        runtime->PollPresentation();
    };
    const auto waitFor = [&](auto predicate, auto timeout) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        do {
            pump();
            if (predicate()) return true;
            std::this_thread::sleep_for(5ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    };
    forwardSignal("offer", sender.Offer());
    check(waitFor([&] { return sender.Open() && !host.WaitingForSharePeers().empty(); }, 12s),
        "text-only browser control channel opens");
    const auto channelOpenedAt = std::chrono::steady_clock::now();
    sender.AddMedia();
    sender.Send({{"action", "webrtc-signal"}, {"data", {{"type", "offer"}, {"payload", sender.Offer()}}}});
    check(waitFor([&] { return receivedDataChannelAnswer && runtime->Snapshot().presentedSessions.size() == 1; }, 12s),
        "browser presentation is admitted via DataChannel renegotiation");

    if (connection == ManualKickConnection::Online) {
        // Keep the peer active beyond the optional input handshake deadline.
        check(waitFor([&] { return std::chrono::steady_clock::now() >= channelOpenedAt + 5500ms; }, 6s),
            "browser presentation remains live through the handshake deadline");
    } else if (connection == ManualKickConnection::SocketOffline) {
        wire->closed(123);
        host.Poll();
        check(!host.Snapshot().cloudReady && sender.Open(), "resumable WS loss keeps the media control channel");
    } else {
        gst_webrtc_data_channel_close(sender.channel);
        check(waitFor([&] { return receiverSawChannelClose && !sender.Open(); }, 3s),
            "receiver observes a closed DataChannel before manual kick");
    }

    const bool channelWasOpen = sender.Open();
    const auto before = runtime->Snapshot();
    check(before.presentedSessions.size() == 1, "browser still occupies the same presentation before manual kick");
    const auto slot = std::find_if(before.slots.begin(), before.slots.end(), [&](const auto& value) {
        return value.occupant == before.presentedSessions.front();
    });
    check(slot != before.slots.end(), "manual kick has an exact visible slot");
    const PresentationControlTarget target{before.presentedSessions.front(), slot->slotId,
        slot->bindingGeneration, before.lifecycleGeneration};
    check(runtime->ApplyPresentationControl(target, PresentationControlAction::StopCasting),
        "manual stop command retires the bound presentation");
    host.Poll();
    const auto requests = runtime->TakeRetentionRequests();
    check(requests.size() == 1 && requests.front().session == target.session &&
        requests.front().action == RetentionAction::Disconnect, "manual stop queues the exact disconnect");
    check(host.ApplyRetention(requests.front()) && host.Snapshot().nativePeers == 0,
        "receiver fences the exact browser immediately");

    if (connection != ManualKickConnection::DataChannelClosed) {
        const bool delivered = waitFor([&] { return receivedLeave; }, 3s);
        if (!delivered) {
            std::cerr << "manual kick with DataChannel open=" << channelWasOpen
                      << " receiver observed close=" << receiverSawChannelClose
                      << " input handshake failed=" << inputHandshakeFailed
                      << " binary input received=" << receivedInputFrames
                      << " WS kicks=" << serverKicks.size() << '\n';
        }
        check(delivered, "browser receives the exact kicked_by_host leave from manual stop");
        check(channelWasOpen && !inputHandshakeFailed && !receivedInputFrames,
            "text-only browser keeps casting control without starting typed input");
    } else {
        pump();
        check(!receivedLeave, "closed DataChannel does not report delivery");
    }
    if (connection == ManualKickConnection::SocketOffline) {
        check(serverKicks.empty(), "local stop and leave do not wait for WS recovery");
        check(waitFor([&] { return wire->starts == 2; }, 5s), "receiver reconnects after local kick");
        wire->opened();
        host.Poll();
        wire->message(R"({"type":"restored","roomId":"r","userId":"h","hostUserId":"h"})");
    }
    check(waitFor([&] { return !serverKicks.empty(); }, 3s) &&
        serverKicks == std::vector<std::string>{"s"}, "WS synchronizes the exact kicked member once");
    check(runtime->Snapshot().sessionCount == 0, "late media cannot recreate a retired browser presentation");
    host.Stop();
    runtime->Stop();
}

int main(int argc,char** argv){try{
    const std::string root=NEARCAST_UNIFIED_GST_ROOT;nearcast::media::gstreamer::RuntimeConfig config;
    config.runtimeBinDirectory=root+"/bin";config.pluginPath=root+"/lib/gstreamer-1.0";config.pluginSystemPath=config.pluginPath;config.pluginScanner=root+"/libexec/gstreamer-1.0/gst-plugin-scanner.exe";
    check(nearcast::media::gstreamer::ConfigureGStreamerRuntime(config),"configure Gst for native WebRTC tests");
    if (argc == 2 && std::string(argv[1]) == "--manual-kick-only") {
        manualKickBrowser(ManualKickConnection::Online);
        manualKickBrowser(ManualKickConnection::SocketOffline);
        manualKickBrowser(ManualKickConnection::DataChannelClosed);
        std::cout << "WebCast manual kick passed with both channels, WS offline, and DataChannel closed\n";
        return 0;
    }
    if(argc==2&&std::string(argv[1])=="--hardware-stop-stress"){
        for(int pass=0;pass<10;++pass){
            const int width=pass%2?3840:1920,height=pass%2?2160:1080;
            std::cout<<"hardware stop pass="<<pass<<" size="<<width<<"x"<<height<<std::endl;
            hostLifecycle(true,width,height);
        }
        return 0;
    }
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
    a.outputPaused=true;provider.SetSharing(a.productKey,false);check(provider.WaitForIdle(),"paused peer session cleanup drains");
    check(!provider.Enqueue(a.productKey,a.frames.back()),"paused provider rejects queued or late media");
    wait([&]{return runtime->Snapshot().sessionCount==1&&!provider.PresentedPeers().empty();},"pausing one share preserves the other sender");
    check(provider.PresentedPeers()==std::vector<PeerKey>{b.productKey},"paused peer cannot remain visible beside survivor");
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
