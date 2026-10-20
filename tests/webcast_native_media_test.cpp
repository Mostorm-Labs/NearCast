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
struct Sender {
    GstElement* pipeline=nullptr;GstElement* rtc=nullptr;GstWebRTCDataChannel* channel=nullptr;
    std::mutex mutex;std::deque<Json> candidates;std::deque<std::string> data;
    bool channelOpen=false;
    Sender(){
        pipeline=gst_pipeline_new(nullptr);rtc=gst_element_factory_make("webrtcbin",nullptr);
        check(pipeline&&rtc,"test sender webrtcbin available");gst_bin_add(GST_BIN(pipeline),rtc);
        g_object_set(rtc,"bundle-policy",GST_WEBRTC_BUNDLE_POLICY_MAX_BUNDLE,nullptr);
        g_signal_connect(rtc,"on-ice-candidate",G_CALLBACK(+[](GstElement*,guint line,gchar* candidate,gpointer opaque){
            auto& self=*static_cast<Sender*>(opaque);std::lock_guard<std::mutex> lock(self.mutex);
            self.candidates.push_back({{"candidate",candidate?candidate:""},{"sdpMLineIndex",line},{"sdpMid",std::to_string(line)}});
        }),this);
        check(gst_element_set_state(pipeline,GST_STATE_PLAYING)!=GST_STATE_CHANGE_FAILURE,"test sender starts");
        g_signal_emit_by_name(rtc,"create-data-channel","control",nullptr,&channel);check(channel!=nullptr,"sender control channel");
        g_signal_connect(channel,"on-open",G_CALLBACK(+[](GstWebRTCDataChannel*,gpointer opaque){auto& self=*static_cast<Sender*>(opaque);std::lock_guard<std::mutex> lock(self.mutex);self.channelOpen=true;}),this);
        g_signal_connect(channel,"on-message-string",G_CALLBACK(+[](GstWebRTCDataChannel*,gchar* text,gpointer opaque){auto& self=*static_cast<Sender*>(opaque);std::lock_guard<std::mutex> lock(self.mutex);self.data.emplace_back(text?text:"");}),this);
    }
    ~Sender(){if(pipeline){gst_element_set_state(pipeline,GST_STATE_NULL);gst_object_unref(pipeline);}if(channel)g_object_unref(channel);}
    static GstWebRTCSessionDescription* Description(const std::string& text,GstWebRTCSDPType type){GstSDPMessage* sdp=nullptr;check(gst_sdp_message_new(&sdp)==GST_SDP_OK,"SDP alloc");check(gst_sdp_message_parse_buffer(reinterpret_cast<const guint8*>(text.data()),static_cast<guint>(text.size()),sdp)==GST_SDP_OK,"test SDP parse");return gst_webrtc_session_description_new(type,sdp);}
    void Set(const char* action,GstWebRTCSessionDescription* description){auto* promise=gst_promise_new();g_signal_emit_by_name(rtc,action,description,promise);check(gst_promise_wait(promise)==GST_PROMISE_RESULT_REPLIED,"test SDP application");auto* reply=gst_promise_get_reply(promise);bool okay=!reply||!gst_structure_has_field(reply,"error");gst_promise_unref(promise);check(okay,"sender SDP operation has no error");}
    Json Offer(){
        auto* promise=gst_promise_new();g_signal_emit_by_name(rtc,"create-offer",nullptr,promise);check(gst_promise_wait(promise)==GST_PROMISE_RESULT_REPLIED,"test offer ready");
        GstWebRTCSessionDescription* offer=nullptr;gst_structure_get(gst_promise_get_reply(promise),"offer",GST_TYPE_WEBRTC_SESSION_DESCRIPTION,&offer,nullptr);check(offer!=nullptr,"test offer exists");gst_promise_unref(promise);
        for(guint i=0;i<gst_sdp_message_medias_len(offer->sdp);++i){auto* m=gst_sdp_message_get_media(offer->sdp,i);std::cout<<"fixture mline="<<i<<" kind="<<gst_sdp_media_get_media(m)<<" port="<<gst_sdp_media_get_port(m)<<" hasSsrc="<<(gst_sdp_media_get_attribute_val(m,"ssrc")!=nullptr)<<std::endl;}
        Set("set-local-description",offer);auto* text=gst_sdp_message_as_text(offer->sdp);Json result={{"type","offer"},{"sdp",text}};g_free(text);gst_webrtc_session_description_free(offer);return result;
    }
    void Apply(const std::string& type,const Json& payload){
        if(type=="answer"){auto* answer=Description(payload["sdp"],GST_WEBRTC_SDP_TYPE_ANSWER);Set("set-remote-description",answer);gst_webrtc_session_description_free(answer);}
        else if(type=="ice-candidate")g_signal_emit_by_name(rtc,"add-ice-candidate",payload["sdpMLineIndex"].get<unsigned>(),payload["candidate"].get_ref<const std::string&>().c_str());
    }
    bool Open(){std::lock_guard<std::mutex> lock(mutex);return channelOpen;}
    void Send(const Json& json){auto text=json.dump();GError* error=nullptr;bool okay=gst_webrtc_data_channel_send_string_full(channel,text.c_str(),&error);if(error)g_error_free(error);check(okay,"native sender DataChannel send");}
    void AddMedia(){
        for(const char* launch:{"videotestsrc is-live=true pattern=ball ! video/x-raw,width=160,height=90,framerate=15/1 ! x264enc tune=zerolatency speed-preset=ultrafast key-int-max=15 ! h264parse ! rtph264pay pt=96 config-interval=-1 ! capsfilter caps=\"application/x-rtp,media=video,encoding-name=H264,clock-rate=90000,payload=96\"",
            "audiotestsrc is-live=true wave=sine freq=440 ! audioconvert ! audioresample ! audio/x-raw,rate=48000,channels=2 ! opusenc ! rtpopuspay pt=97 ! capsfilter caps=\"application/x-rtp,media=audio,encoding-name=OPUS,clock-rate=48000,payload=97,encoding-params=(string)2\""}){
            GError* error=nullptr;auto* source=gst_parse_bin_from_description(launch,TRUE,&error);if(error){std::cerr<<"generated fixture: "<<error->message<<'\n';g_error_free(error);if(source)gst_object_unref(source);throw std::runtime_error("generated media fixture");}check(source,"generated media fixture");gst_bin_add(GST_BIN(pipeline),source);check(gst_element_link(source,rtc),"link RTP fixture to sender");check(gst_element_sync_state_with_parent(source),"fixture starts live");
            // Real browser offers include the initialized RTP sender/SSRC. Wait
            // for the generated live payloader's caps, not an arbitrary delay.
            auto* output=gst_element_get_static_pad(source,"src");bool ready=false;auto until=std::chrono::steady_clock::now()+2s;
            while(std::chrono::steady_clock::now()<until){auto* caps=gst_pad_get_current_caps(output);if(caps){ready=gst_structure_has_field(gst_caps_get_structure(caps,0),"ssrc");gst_caps_unref(caps);}if(ready)break;std::this_thread::sleep_for(5ms);}gst_object_unref(output);check(ready,"fixture RTP sender has SSRC before offer");
        }
    }
};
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
struct Wire {
    WinHttpWebSocket::Opened opened;WinHttpWebSocket::Message message;WinHttpWebSocket::Closed closed;
    std::deque<Json> sent;unsigned starts=0,stops=0,refreshes=0;std::string token;
};
struct FakeTransport:WebCastTransport {
    std::shared_ptr<Wire> wire;explicit FakeTransport(std::shared_ptr<Wire> w):wire(std::move(w)){}
    bool Start(const std::string&,const std::string&,const std::string& token,WinHttpWebSocket::Opened opened,WinHttpWebSocket::Message message,WinHttpWebSocket::Closed closed)override{wire->opened=std::move(opened);wire->message=std::move(message);wire->closed=std::move(closed);wire->token=token;++wire->starts;return true;}
    bool Send(const std::string& text)override{auto message=Json::parse(text);if(message["type"]=="refresh_code")++wire->refreshes;wire->sent.push_back(std::move(message));return true;}
    void Stop()override{++wire->stops;}
};
static void hostLifecycle(){
    using namespace nearcast::media::gstreamer::presentation;
    auto runtime=std::make_shared<HidConcurrentPresentationRuntime>();HidUnifiedPresentationOptions out;out.outputMode=PresentationOutputMode::SyntheticTest;
    check(runtime->Start(out),"cloud owner injected runtime");auto wire=std::make_shared<Wire>();
    WebCastUnifiedHost host(runtime,[wire]{return std::make_unique<FakeTransport>(wire);});WebCastHostOptions options;options.stunServer="";
    check(host.Start(options)&&wire->starts==1,"cloud owner connects opt-in transport");wire->opened();host.Poll();
    check(!wire->sent.empty()&&wire->sent.front()["type"]=="create_room","cloud owner creates room through signaling contract");wire->sent.clear();
    wire->message(R"({"type":"reconnection_token","token":"private-fixture-token"})");
    wire->message(R"({"type":"created","roomId":"r","userId":"h","hostUserId":"h","pairCode":"4321","maxMembers":32})");host.Poll();
    check(host.PrivatePairCode()=="4321","pair code available through private owner API only");
    wire->message(R"({"type":"joined","roomId":"r","hostUserId":"h","userId":"s"})");host.Poll();
    check(host.Snapshot().nativePeers==1&&runtime->Snapshot().sessionCount==0,"data-only join must not occupy a visible slot");
    check(wire->refreshes==0,"data-only admission is not a successful-casting refresh trigger");
    Sender sender;
    auto incoming=[&](const std::string& type,const Json& payload){wire->message(Json{{"type",type},{"roomId","r"},{"userId","s"},{"hostUserId","h"},{"targetId","h"},{type=="offer"?"offer":"candidate",payload}}.dump());};
    incoming("offer",sender.Offer());
    auto pump=[&]{
        std::deque<Json> candidates;std::deque<std::string> data;
        {std::lock_guard<std::mutex> lock(sender.mutex);candidates.swap(sender.candidates);data.swap(sender.data);}
        for(const auto& candidate:candidates)incoming("ice-candidate",candidate);
        for(const auto& text:data){auto j=Json::parse(text);if(j["action"]=="webrtc-signal")sender.Apply(j["data"]["type"],j["data"]["payload"]);}
        host.Poll();while(!wire->sent.empty()){auto j=std::move(wire->sent.front());wire->sent.pop_front();if(j["type"]=="answer")sender.Apply("answer",j["answer"]);if(j["type"]=="ice-candidate")sender.Apply("ice-candidate",j["candidate"]);}
        runtime->PollPresentation();
    };
    auto wait=[&](auto predicate,const char* why){auto until=std::chrono::steady_clock::now()+12s;while(std::chrono::steady_clock::now()<until){pump();if(predicate())return;std::this_thread::sleep_for(5ms);}throw std::runtime_error(why);};
    wait([&]{return sender.Open();},"actual serial owner completes data-first peer");
    sender.AddMedia();sender.Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",sender.Offer()}}}});
    wait([&]{return !runtime->Snapshot().presentedSessions.empty()&&host.Snapshot().audioBuffers>10;},"actual cloud owner routes DC renegotiation into shared media");
    wait([&]{return wire->refreshes==1;},"new source reaching actual presentation requests a fresh authoritative code");
    const auto codeRefreshVideo=host.Snapshot().videoBuffers;
    wait([&]{return host.Snapshot().videoBuffers>codeRefreshVideo+5;},"continue media after fresh-code request");
    check(wire->refreshes==1,"subsequent frames do not rotate the pairing code repeatedly");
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
    wire->message(R"({"type":"member_left","roomId":"r","userId":"s"})");host.Poll();
    check(host.Snapshot().nativePeers==0,"authoritative leave seals exact helper");
    auto stale=wire->message;host.Stop();stale(R"({"type":"joined","roomId":"r","userId":"late"})");host.Poll();
    check(host.PrivatePairCode().empty()&&host.Snapshot().nativePeers==0,"shutdown rejects late callback and clears private code");runtime->Stop();
}
int main(){try{
    const std::string root=NEARCAST_UNIFIED_GST_ROOT;nearcast::media::gstreamer::RuntimeConfig config;
    config.runtimeBinDirectory=root+"/bin";config.pluginPath=root+"/lib/gstreamer-1.0";config.pluginSystemPath=config.pluginPath;config.pluginScanner=root+"/libexec/gstreamer-1.0/gst-plugin-scanner.exe";
    check(nearcast::media::gstreamer::ConfigureGStreamerRuntime(config),"configure Gst for native WebRTC tests");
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
