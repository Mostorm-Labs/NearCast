#pragma once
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
namespace webcast_fixture {
using namespace nearcast::webcast;
using namespace std::chrono_literals;
static void fixtureRequire(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
// Generated native sender is test-only: no desktop/microphone capture and no
// public service. It mirrors the browser's data-first, media-later lifecycle.
struct Sender {
    GstElement* pipeline=nullptr;GstElement* rtc=nullptr;GstWebRTCDataChannel* channel=nullptr;
    std::mutex mutex;std::deque<Json> candidates;std::deque<std::string> data;std::deque<std::vector<std::uint8_t>> binary;
    bool channelOpen=false;
    void AttachChannel(GstWebRTCDataChannel* input){
        std::lock_guard<std::mutex> lock(mutex);if(channel==input)return;
        if(channel&&channelOpen){gst_webrtc_data_channel_close(input);return;}
        if(channel){g_signal_handlers_disconnect_by_data(channel,this);g_object_unref(channel);}
        channel=GST_WEBRTC_DATA_CHANNEL(g_object_ref(input));channelOpen=false;
        g_signal_connect(channel,"on-open",G_CALLBACK(+[](GstWebRTCDataChannel* input,gpointer opaque){auto& self=*static_cast<Sender*>(opaque);std::lock_guard<std::mutex> lock(self.mutex);if(self.channel==input)self.channelOpen=true;}),this);
        g_signal_connect(channel,"on-close",G_CALLBACK(+[](GstWebRTCDataChannel* input,gpointer opaque){auto& self=*static_cast<Sender*>(opaque);std::lock_guard<std::mutex> lock(self.mutex);if(self.channel==input)self.channelOpen=false;}),this);
        g_signal_connect(channel,"on-message-string",G_CALLBACK(+[](GstWebRTCDataChannel* input,gchar* text,gpointer opaque){auto& self=*static_cast<Sender*>(opaque);std::lock_guard<std::mutex> lock(self.mutex);if(self.channel==input)self.data.emplace_back(text?text:"");}),this);
        g_signal_connect(channel,"on-message-data",G_CALLBACK(+[](GstWebRTCDataChannel* input,GBytes* bytes,gpointer opaque){
            auto& self=*static_cast<Sender*>(opaque);gsize size=0;const auto* data=static_cast<const std::uint8_t*>(g_bytes_get_data(bytes,&size));
            std::lock_guard<std::mutex> lock(self.mutex);if(self.channel==input)self.binary.emplace_back(data,data+size);
        }),this);
    }
    Sender(){
        pipeline=gst_pipeline_new(nullptr);rtc=gst_element_factory_make("webrtcbin",nullptr);
        fixtureRequire(pipeline&&rtc,"test sender webrtcbin available");gst_bin_add(GST_BIN(pipeline),rtc);
        g_object_set(rtc,"bundle-policy",GST_WEBRTC_BUNDLE_POLICY_MAX_BUNDLE,nullptr);
        g_signal_connect(rtc,"on-ice-candidate",G_CALLBACK(+[](GstElement*,guint line,gchar* candidate,gpointer opaque){
            auto& self=*static_cast<Sender*>(opaque);std::lock_guard<std::mutex> lock(self.mutex);
            self.candidates.push_back({{"candidate",candidate?candidate:""},{"sdpMLineIndex",line},{"sdpMid",std::to_string(line)}});
        }),this);
        fixtureRequire(gst_element_set_state(pipeline,GST_STATE_PLAYING)!=GST_STATE_CHANGE_FAILURE,"test sender starts");
        g_signal_connect(rtc,"prepare-data-channel",G_CALLBACK(+[](GstElement*,GstWebRTCDataChannel* input,gboolean local,gpointer opaque){if(!local)static_cast<Sender*>(opaque)->AttachChannel(input);}),this);
        GstWebRTCDataChannel* initial=nullptr;g_signal_emit_by_name(rtc,"create-data-channel","control",nullptr,&initial);fixtureRequire(initial!=nullptr,"sender control channel");
        AttachChannel(initial);g_object_unref(initial);
    }
    ~Sender(){if(pipeline){gst_element_set_state(pipeline,GST_STATE_NULL);gst_object_unref(pipeline);}if(channel)g_object_unref(channel);}
    static GstWebRTCSessionDescription* Description(const std::string& text,GstWebRTCSDPType type){GstSDPMessage* sdp=nullptr;fixtureRequire(gst_sdp_message_new(&sdp)==GST_SDP_OK,"SDP alloc");fixtureRequire(gst_sdp_message_parse_buffer(reinterpret_cast<const guint8*>(text.data()),static_cast<guint>(text.size()),sdp)==GST_SDP_OK,"test SDP parse");return gst_webrtc_session_description_new(type,sdp);}
    void Set(const char* action,GstWebRTCSessionDescription* description){auto* promise=gst_promise_new();g_signal_emit_by_name(rtc,action,description,promise);fixtureRequire(gst_promise_wait(promise)==GST_PROMISE_RESULT_REPLIED,"test SDP application");auto* reply=gst_promise_get_reply(promise);bool okay=!reply||!gst_structure_has_field(reply,"error");gst_promise_unref(promise);fixtureRequire(okay,"sender SDP operation has no error");}
    Json Offer(){
        auto* promise=gst_promise_new();g_signal_emit_by_name(rtc,"create-offer",nullptr,promise);fixtureRequire(gst_promise_wait(promise)==GST_PROMISE_RESULT_REPLIED,"test offer ready");
        GstWebRTCSessionDescription* offer=nullptr;gst_structure_get(gst_promise_get_reply(promise),"offer",GST_TYPE_WEBRTC_SESSION_DESCRIPTION,&offer,nullptr);fixtureRequire(offer!=nullptr,"test offer exists");gst_promise_unref(promise);
        for(guint i=0;i<gst_sdp_message_medias_len(offer->sdp);++i){auto* m=gst_sdp_message_get_media(offer->sdp,i);std::cout<<"fixture mline="<<i<<" kind="<<gst_sdp_media_get_media(m)<<" port="<<gst_sdp_media_get_port(m)<<" hasSsrc="<<(gst_sdp_media_get_attribute_val(m,"ssrc")!=nullptr)<<std::endl;}
        Set("set-local-description",offer);auto* text=gst_sdp_message_as_text(offer->sdp);Json result={{"type","offer"},{"sdp",text}};g_free(text);gst_webrtc_session_description_free(offer);return result;
    }
    void Apply(const std::string& type,const Json& payload){
        if(type=="answer"){auto* answer=Description(payload["sdp"],GST_WEBRTC_SDP_TYPE_ANSWER);Set("set-remote-description",answer);gst_webrtc_session_description_free(answer);}
        else if(type=="ice-candidate")g_signal_emit_by_name(rtc,"add-ice-candidate",payload["sdpMLineIndex"].get<unsigned>(),payload["candidate"].get_ref<const std::string&>().c_str());
    }
    bool Open(){std::lock_guard<std::mutex> lock(mutex);return channelOpen;}
    void Send(const Json& json){auto text=json.dump();GError* error=nullptr;bool okay=gst_webrtc_data_channel_send_string_full(channel,text.c_str(),&error);if(error)g_error_free(error);fixtureRequire(okay,"native sender DataChannel send");}
    void SendBinary(const std::vector<std::uint8_t>& data){auto* bytes=g_bytes_new(data.data(),data.size());gst_webrtc_data_channel_send_data(channel,bytes);g_bytes_unref(bytes);}
    void AddMedia(){
        for(const char* launch:{"videotestsrc is-live=true pattern=ball ! capsfilter name=owned_video_size caps=\"video/x-raw,width=160,height=90,framerate=15/1\" ! valve name=owned_video_gate ! x264enc tune=zerolatency speed-preset=ultrafast key-int-max=15 ! h264parse ! rtph264pay pt=96 config-interval=-1 ! capsfilter caps=\"application/x-rtp,media=video,encoding-name=H264,clock-rate=90000,payload=96\"",
            "audiotestsrc is-live=true wave=sine freq=440 ! audioconvert ! audioresample ! audio/x-raw,rate=48000,channels=2 ! opusenc ! rtpopuspay pt=97 ! capsfilter caps=\"application/x-rtp,media=audio,encoding-name=OPUS,clock-rate=48000,payload=97,encoding-params=(string)2\""}){
            GError* error=nullptr;auto* source=gst_parse_bin_from_description(launch,TRUE,&error);if(error){std::cerr<<"generated fixture: "<<error->message<<'\n';g_error_free(error);if(source)gst_object_unref(source);throw std::runtime_error("generated media fixture");}fixtureRequire(source,"generated media fixture");gst_bin_add(GST_BIN(pipeline),source);fixtureRequire(gst_element_link(source,rtc),"link RTP fixture to sender");fixtureRequire(gst_element_sync_state_with_parent(source),"fixture starts live");
            // Real browser offers include the initialized RTP sender/SSRC. Wait
            // for the generated live payloader's caps, not an arbitrary delay.
            auto* output=gst_element_get_static_pad(source,"src");bool ready=false;auto until=std::chrono::steady_clock::now()+2s;
            while(std::chrono::steady_clock::now()<until){auto* caps=gst_pad_get_current_caps(output);if(caps){ready=gst_structure_has_field(gst_caps_get_structure(caps,0),"ssrc");gst_caps_unref(caps);}if(ready)break;std::this_thread::sleep_for(5ms);}gst_object_unref(output);fixtureRequire(ready,"fixture RTP sender has SSRC before offer");
        }
    }
    void SetVideoSize(int width,int height){
        auto* filter=gst_bin_get_by_name(GST_BIN(pipeline),"owned_video_size");fixtureRequire(filter,"owned video caps filter");
        auto* caps=gst_caps_new_simple("video/x-raw","width",G_TYPE_INT,width,"height",G_TYPE_INT,height,"framerate",GST_TYPE_FRACTION,15,1,nullptr);
        g_object_set(filter,"caps",caps,nullptr);gst_caps_unref(caps);gst_object_unref(filter);
    }
    void SetVideoActive(bool active){
        auto* gate=gst_bin_get_by_name(GST_BIN(pipeline),"owned_video_gate");fixtureRequire(gate,"owned video gate");
        g_object_set(gate,"drop",!active,nullptr);gst_object_unref(gate);
    }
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

} // namespace webcast_fixture
