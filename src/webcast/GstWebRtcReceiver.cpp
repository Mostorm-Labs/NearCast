#include "webcast/GstWebRtcReceiver.h"
#include "media/gstreamer/presentation/AudioDiagnosticGst.h"
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
#include <gst/webrtc/webrtc.h>
#include <gst/sdp/sdp.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
namespace nearcast::webcast {
using namespace nearcast::media;
namespace {
std::atomic<std::uint64_t> captureHelperId{0};
std::uint64_t hostNow(){return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
EncodedMediaChunkFlag h264Flags(const EncodedMediaBytes& bytes){
    auto flags=EncodedMediaChunkFlag::EndOfFrame;
    for(std::size_t i=0;i+3<bytes.size();++i){
        std::size_t pos=0;if(bytes[i]==0&&bytes[i+1]==0&&bytes[i+2]==1)pos=i+3;
        else if(i+4<bytes.size()&&bytes[i]==0&&bytes[i+1]==0&&bytes[i+2]==0&&bytes[i+3]==1)pos=i+4;
        if(!pos||pos>=bytes.size())continue;auto type=bytes[pos]&31;
        if(type==5)flags|=EncodedMediaChunkFlag::KeyFrame;
        if(type==7||type==8)flags|=EncodedMediaChunkFlag::Config;i=pos;
    }return flags;
}
GstWebRTCSessionDescription* description(const std::string& text,GstWebRTCSDPType type){
    if(text.empty()||text.size()>512*1024)return nullptr;
    GstSDPMessage* sdp=nullptr;if(gst_sdp_message_new(&sdp)!=GST_SDP_OK)return nullptr;
    if(gst_sdp_message_parse_buffer(reinterpret_cast<const guint8*>(text.data()),static_cast<guint>(text.size()),sdp)!=GST_SDP_OK){gst_sdp_message_free(sdp);return nullptr;}
    return gst_webrtc_session_description_new(type,sdp);
}
}
struct GstWebRtcReceiver::State : std::enable_shared_from_this<State> {
    std::shared_ptr<nearcast::media::gstreamer::presentation::AudioDiagnosticCapture> audioCapture;
    std::uint64_t captureId = ++captureHelperId;
    enum class Op { Public, Remote, Answer, Local };
    struct Pending {Op op=Op::Public;std::uint64_t promiseId=0,negotiation=0;bool okay=true;std::string sdp;RtcEvent event{RtcEventKind::Fault};std::size_t bytes=0;};
    struct PromiseContext {std::shared_ptr<State> state;Op op;std::uint64_t id,negotiation;};
    struct Track {GstPad* pad;GstElement* bin;EncodedMediaKind kind;std::uint64_t generation;bool ended=false;};
    struct SampleContext {State* state;EncodedMediaKind kind;std::uint64_t generation;};
    GstElement* pipeline=nullptr;GstElement* rtc=nullptr;GstWebRTCDataChannel* channel=nullptr;
    struct ChannelContext {std::weak_ptr<State> owner;std::uint64_t generation;};
    std::atomic<std::uint64_t> channelGeneration{0},inputOverflowGeneration{0};
    bool channelRetired=false;
    std::mutex queueMutex,graphMutex,channelMutex;
    std::deque<Pending> controls;std::deque<WebCastMediaFrame> media;
    std::size_t controlBytes=0,mediaBytes=0;
    std::map<GstPad*,Track> tracks;
    std::map<std::uint64_t,GstPromise*> promises;
    std::deque<Json> offers,candidates;
    std::vector<std::string> mids;
    std::atomic<bool> stopping{false},channelOpen{false},busy{false},overflow{false};
    std::atomic<std::uint64_t> video{0},audio{0},dropped{0},rejected{0},nextTrack{0},latestVideo{0},latestAudio{0};
    std::uint64_t nextPromise=0,negotiation=0;
    bool started=false,remoteReady=false,faulted=false;
    bool videoGap=false,audioGap=false;
    bool sharing=true;
    std::uint64_t shareGeneration=0;
    void push(Pending pending){
        if(stopping)return;pending.bytes=pending.sdp.size()+pending.event.type.size()+pending.event.payload.dump().size()+pending.event.binary.size();
        std::lock_guard<std::mutex> lock(queueMutex);if(stopping)return;
        if(pending.event.channelGeneration&&pending.event.channelGeneration==inputOverflowGeneration)return;
        if(controls.size()>=128||pending.bytes>2*1024*1024-controlBytes){
            if(pending.event.channelGeneration){
                inputOverflowGeneration=pending.event.channelGeneration;
                for(auto it=controls.begin();it!=controls.end();)if(it->event.channelGeneration==pending.event.channelGeneration){controlBytes-=it->bytes;it=controls.erase(it);}else ++it;
            }else overflow=true;
            ++rejected;return;
        }
        controlBytes+=pending.bytes;controls.push_back(std::move(pending));
    }
    void emit(RtcEvent event){Pending pending;pending.event=std::move(event);push(std::move(pending));}
    void fail(const char* code){emit({RtcEventKind::Fault,code});}
    static void promiseChanged(GstPromise* promise,gpointer opaque){
        auto context=*static_cast<PromiseContext*>(opaque);Pending pending;pending.op=context.op;pending.promiseId=context.id;pending.negotiation=context.negotiation;
        const auto result=gst_promise_wait(promise);pending.okay=result==GST_PROMISE_RESULT_REPLIED;
        if(pending.okay){auto* reply=gst_promise_get_reply(promise);if(reply&&gst_structure_has_field(reply,"error"))pending.okay=false;
            if(pending.okay&&context.op==Op::Answer){
                GstWebRTCSessionDescription* answer=nullptr;
                if(reply)gst_structure_get(reply,"answer",GST_TYPE_WEBRTC_SESSION_DESCRIPTION,&answer,nullptr);
                pending.okay=answer!=nullptr;
                if(answer){auto* text=gst_sdp_message_as_text(answer->sdp);if(text){pending.sdp=text;g_free(text);}gst_webrtc_session_description_free(answer);}
            }
        }
        context.state->push(std::move(pending));gst_promise_unref(promise);
    }
    GstPromise* promise(Op op){
        auto id=++nextPromise;auto* context=new PromiseContext{shared_from_this(),op,id,negotiation};
        auto* result=gst_promise_new_with_change_func(promiseChanged,context,+[](gpointer p){delete static_cast<PromiseContext*>(p);});
        promises.emplace(id,gst_promise_ref(result));return result;
    }
    bool offer(const Json& value){
        if(!value.is_object()||!value.contains("sdp")||!value["sdp"].is_string()||value["sdp"].get_ref<const std::string&>().size()>512*1024)return false;
        auto* remote=description(value["sdp"],GST_WEBRTC_SDP_TYPE_OFFER);if(!remote)return false;
        bool supported=true;mids.clear();
        for(guint i=0;i<gst_sdp_message_medias_len(remote->sdp);++i){
            auto* m=gst_sdp_message_get_media(remote->sdp,i);const auto* mid=gst_sdp_media_get_attribute_val(m,"mid");mids.emplace_back(mid?mid:std::to_string(i));
            const auto* kind=gst_sdp_media_get_media(m);
            // BUNDLE-only sections use port 0 but are not rejected media.
            if(!kind||(gst_sdp_media_get_port(m)==0&&!gst_sdp_media_get_attribute_val(m,"bundle-only"))||gst_sdp_media_get_attribute_val(m,"inactive"))continue;
            const bool videoKind=std::string(kind)=="video",audioKind=std::string(kind)=="audio";if(!videoKind&&!audioKind)continue;
            bool found=false;for(guint j=0;j<gst_sdp_media_attributes_len(m);++j){auto* attribute=gst_sdp_media_get_attribute(m,j);if(attribute&&attribute->key&&attribute->value&&std::string(attribute->key)=="rtpmap"){
                std::string encoding=attribute->value;std::transform(encoding.begin(),encoding.end(),encoding.begin(),[](unsigned char c){return static_cast<char>(g_ascii_toupper(c));});
                if(encoding.find(videoKind?" H264/90000":" OPUS/48000")!=std::string::npos)found=true;
            }}
            if(!found)supported=false;
        }
        if(!supported){gst_webrtc_session_description_free(remote);fail("unsupported_media_codec");return false;}
        ++negotiation;busy=true;remoteReady=false;
        auto* pending=promise(Op::Remote);g_signal_emit_by_name(rtc,"set-remote-description",remote,pending);gst_webrtc_session_description_free(remote);return true;
    }
    static void transceiver(GstElement*,GstWebRTCRTPTransceiver* transceiver,gpointer){
        GstWebRTCKind kind=GST_WEBRTC_KIND_UNKNOWN;g_object_get(transceiver,"kind",&kind,nullptr);
        GstCaps* caps=nullptr;
        if(kind==GST_WEBRTC_KIND_VIDEO)caps=gst_caps_from_string("application/x-rtp,media=video,encoding-name=H264,clock-rate=90000");
        else if(kind==GST_WEBRTC_KIND_AUDIO)caps=gst_caps_from_string("application/x-rtp,media=audio,encoding-name=OPUS,clock-rate=48000,encoding-params=(string)2");
        if(caps){g_object_set(transceiver,"codec-preferences",caps,nullptr);gst_caps_unref(caps);}
    }
    static void disconnectChannel(GstWebRTCDataChannel* channel){
        if(const auto context=g_object_get_data(G_OBJECT(channel),"nearcast-input-context"))g_signal_handlers_disconnect_by_data(channel,context);
    }
    static std::shared_ptr<State> channelOwner(GstWebRTCDataChannel* channel,gpointer opaque,bool requireOpen){
        const auto& context=*static_cast<ChannelContext*>(opaque);const auto owner=context.owner.lock();if(!owner||owner->stopping)return {};
        std::lock_guard<std::mutex> lock(owner->channelMutex);
        if(owner->channel!=channel||owner->channelRetired||owner->channelGeneration!=context.generation||(requireOpen&&!owner->channelOpen))return {};
        return owner;
    }
    void closedChannel(GstWebRTCDataChannel* input,std::uint64_t generation){
        {std::lock_guard<std::mutex> lock(channelMutex);if(channel!=input||channelRetired||channelGeneration!=generation)return;channelRetired=true;channelOpen=false;}
        RtcEvent event{RtcEventKind::ChannelClosed};event.channelGeneration=generation;emit(std::move(event));
    }
    static void prepareChannel(GstElement*,GstWebRTCDataChannel* input,gboolean,gpointer opaque){
        auto& self=*static_cast<State*>(opaque);if(self.stopping)return;
        ChannelContext* context=nullptr;
        {std::lock_guard<std::mutex> lock(self.channelMutex);
            if(self.channel&&!self.channelRetired){gst_webrtc_data_channel_close(input);return;}
            if(self.channel){disconnectChannel(self.channel);g_object_unref(self.channel);}
            self.channel=GST_WEBRTC_DATA_CHANNEL(g_object_ref(input));self.channelRetired=false;self.channelOpen=false;
            context=new ChannelContext{self.shared_from_this(),++self.channelGeneration};
            g_object_set_data_full(G_OBJECT(input),"nearcast-input-context",context,+[](gpointer p){delete static_cast<ChannelContext*>(p);});
        }
        g_signal_connect(input,"on-open",G_CALLBACK(+[](GstWebRTCDataChannel* channel,gpointer p){const auto owner=channelOwner(channel,p,false);if(!owner)return;
            const auto generation=static_cast<ChannelContext*>(p)->generation;
            gchar* label=nullptr;gboolean ordered=FALSE;gint retries=-1;gint lifetime=-1;
            g_object_get(channel,"label",&label,"ordered",&ordered,"max-retransmits",&retries,"max-packet-lifetime",&lifetime,nullptr);
            const bool valid=label&&std::string(label)=="control"&&ordered&&retries<0&&lifetime<0;g_free(label);
            if(!valid){gst_webrtc_data_channel_close(channel);owner->closedChannel(channel,generation);return;}
            owner->channelOpen=true;RtcEvent event{RtcEventKind::ChannelOpened};event.channelGeneration=generation;owner->emit(std::move(event));}),context);
        g_signal_connect(input,"on-close",G_CALLBACK(+[](GstWebRTCDataChannel* channel,gpointer p){if(const auto owner=channelOwner(channel,p,false))owner->closedChannel(channel,static_cast<ChannelContext*>(p)->generation);}),context);
        g_signal_connect(input,"on-error",G_CALLBACK(+[](GstWebRTCDataChannel* channel,GError*,gpointer p){if(const auto owner=channelOwner(channel,p,false)){owner->closedChannel(channel,static_cast<ChannelContext*>(p)->generation);gst_webrtc_data_channel_close(channel);}}),context);
        g_signal_connect(input,"on-message-string",G_CALLBACK(+[](GstWebRTCDataChannel* channel,gchar* text,gpointer p){const auto owner=channelOwner(channel,p,true);if(!owner||!text)return;
            const auto size=std::char_traits<char>::length(text);if(size>1024*1024){gst_webrtc_data_channel_close(channel);return;}
            RtcEvent event{RtcEventKind::Data};event.type=std::string(text,size);event.channelGeneration=static_cast<ChannelContext*>(p)->generation;owner->emit(std::move(event));}),context);
        g_signal_connect(input,"on-message-data",G_CALLBACK(+[](GstWebRTCDataChannel* channel,GBytes* data,gpointer p){const auto owner=channelOwner(channel,p,true);if(!owner||!data)return;
            gsize size=0;const auto* bytes=static_cast<const std::uint8_t*>(g_bytes_get_data(data,&size));
            if(!bytes||!size||size>4096){gst_webrtc_data_channel_close(channel);return;}
            RtcEvent event{RtcEventKind::BinaryData};event.binary.assign(bytes,bytes+size);event.channelGeneration=static_cast<ChannelContext*>(p)->generation;owner->emit(std::move(event));}),context);
    }
    static GstFlowReturn sample(GstAppSink* sink,gpointer opaque){
        auto& context=*static_cast<SampleContext*>(opaque);auto& self=*context.state;
        GstSample* sample=gst_app_sink_pull_sample(sink);if(!sample)return GST_FLOW_EOS;
        if(self.stopping){gst_sample_unref(sample);return GST_FLOW_FLUSHING;}
        try{self.copySample(sample,context);}catch(...){++self.rejected;}
        gst_sample_unref(sample);return GST_FLOW_OK;
    }
    void copySample(GstSample* sample,const SampleContext& context){
        if(context.generation!=(context.kind==EncodedMediaKind::Video?latestVideo.load():latestAudio.load()))return;
        auto* buffer=gst_sample_get_buffer(sample);const auto* segment=gst_sample_get_segment(sample);auto* caps=gst_sample_get_caps(sample);
        if(!buffer||!segment||segment->format!=GST_FORMAT_TIME||!GST_BUFFER_PTS_IS_VALID(buffer)||!caps||gst_caps_is_empty(caps)){++rejected;return;}
        auto timestamp=gst_segment_to_running_time(segment,GST_FORMAT_TIME,GST_BUFFER_PTS(buffer));if(!GST_CLOCK_TIME_IS_VALID(timestamp)){++rejected;return;}
        auto* clock=gst_element_get_clock(pipeline);if(!clock){++rejected;return;}auto now=gst_clock_get_time(clock),base=gst_element_get_base_time(pipeline);gst_object_unref(clock);
        if(!GST_CLOCK_TIME_IS_VALID(base)||now<base){++rejected;return;}
        WebCastMediaFrame frame;
        {std::lock_guard<std::mutex> lock(queueMutex);if(!sharing||stopping)return;frame.shareGeneration=shareGeneration;}
        frame.copiedHostNs=hostNow();auto& d=frame.descriptor;auto& c=frame.chunk;
        d.kind=context.kind;d.source="webcast";d.timingBasis=MediaTimingBasis::RecoveredSessionTime;d.key.streamId=context.kind==EncodedMediaKind::Video?1U:2U;d.key.generation=context.generation;
        c.recoveredTimestampNs=timestamp;c.recoveredTimestampValid=true;c.recoveredPlayoutAgeNs=now-base>timestamp?now-base-timestamp:0;c.recoveredPlayoutAgeValid=true;
        const auto* spec=gst_caps_get_structure(caps,0);int width=0,height=0,num=0,den=1;
        if(context.kind==EncodedMediaKind::Video){d.codec="h264";d.transportFormat="annexb";d.alignment="au";
            gst_structure_get_int(spec,"width",&width);gst_structure_get_int(spec,"height",&height);gst_structure_get_fraction(spec,"framerate",&num,&den);
            if(width<=0||height<=0||width>16384||height>16384){++rejected;return;}d.width=width;d.height=height;d.frameRate=num>0&&den>0?static_cast<unsigned>((num+den/2)/den):0;
        }else{d.codec="pcm";d.transportFormat="s16le";d.sampleRate=48000;d.channels=2;}
        auto size=gst_buffer_get_size(buffer);if(!size||size>8*1024*1024){++dropped;return;}
        GstMapInfo map{};if(!gst_buffer_map(buffer,&map,GST_MAP_READ)){++rejected;return;}c.data.assign(map.data,map.data+map.size);gst_buffer_unmap(buffer,&map);
        if(context.kind==EncodedMediaKind::Video)c.flags=h264Flags(c.data);
        if(GST_BUFFER_FLAG_IS_SET(buffer,GST_BUFFER_FLAG_DISCONT))c.flags|=EncodedMediaChunkFlag::Discontinuity;
        std::lock_guard<std::mutex> lock(queueMutex);if(stopping||!sharing||frame.shareGeneration!=shareGeneration)return;
        auto& gap=context.kind==EncodedMediaKind::Video?videoGap:audioGap;
        if(media.size()>=32||size>8*1024*1024-mediaBytes){++dropped;gap=true;return;}
        if(gap){c.flags|=EncodedMediaChunkFlag::Discontinuity;gap=false;}
        c.seqId=static_cast<std::uint32_t>(context.kind==EncodedMediaKind::Video?++video:++audio);
        mediaBytes+=size;media.push_back(std::move(frame));
    }
    static void padAdded(GstElement*,GstPad* pad,gpointer opaque){
        auto& self=*static_cast<State*>(opaque);if(self.stopping||GST_PAD_DIRECTION(pad)!=GST_PAD_SRC)return;
        std::lock_guard<std::mutex> lock(self.graphMutex);if(self.stopping)return;
        auto* caps=gst_pad_get_current_caps(pad);if(!caps)caps=gst_pad_query_caps(pad,nullptr);
        if(!caps||gst_caps_is_empty(caps)){if(caps)gst_caps_unref(caps);self.fail("missing_rtp_caps");return;}
        auto* spec=gst_caps_get_structure(caps,0);const char* kind=gst_structure_get_string(spec,"media");const char* encoding=gst_structure_get_string(spec,"encoding-name");
        bool videoKind=kind&&std::string(kind)=="video",audioKind=kind&&std::string(kind)=="audio";
        bool supported=(videoKind&&encoding&&g_ascii_strcasecmp(encoding,"H264")==0)||(audioKind&&encoding&&g_ascii_strcasecmp(encoding,"OPUS")==0);gst_caps_unref(caps);
        if(!supported){self.fail("unsupported_rtp_caps");return;}
        auto mediaKind=videoKind?EncodedMediaKind::Video:EncodedMediaKind::Audio;
        if(self.tracks.size()>=4||std::any_of(self.tracks.begin(),self.tracks.end(),[&](const auto& item){return !item.second.ended&&item.second.kind==mediaKind;})){self.fail("multiple_tracks_per_kind");return;}
        const char* launch=videoKind?
            "queue max-size-buffers=64 max-size-bytes=2097152 max-size-time=0 leaky=downstream ! rtph264depay request-keyframe=true wait-for-keyframe=true ! h264parse config-interval=-1 ! video/x-h264,stream-format=byte-stream,alignment=au ! appsink name=out sync=false async=false max-buffers=8 drop=true":
            "queue name=audioqueue max-size-buffers=64 max-size-bytes=2097152 max-size-time=0 leaky=downstream ! rtpopusdepay ! opusdec name=audiodecoder ! audioconvert ! audioresample ! audio/x-raw,format=S16LE,rate=48000,channels=2,layout=interleaved ! appsink name=out sync=false async=false max-buffers=8 drop=true";
        GError* error=nullptr;auto* bin=gst_parse_bin_from_description(launch,TRUE,&error);
        if(!bin||error){if(error)g_error_free(error);if(bin)gst_object_unref(bin);self.fail("receiver_branch_unavailable");return;}
        auto* sink=gst_bin_get_by_name(GST_BIN(bin),"out");auto generation=++self.nextTrack;
        if(audioKind&&self.audioCapture) {
            using namespace nearcast::media::gstreamer::presentation;
            AudioCaptureRecord r;r.stage="webcast-opus-decoded";r.branchId=self.captureId;r.trackGeneration=generation;
            r.pipelineId="webrtc-helper-"+std::to_string(self.captureId);
            r.detail="clockDomain=webrtc-helper; PTS is not product pipeline time";
            auto* decoder=gst_bin_get_by_name(GST_BIN(bin),"audiodecoder");
            auto* queue=gst_bin_get_by_name(GST_BIN(bin),"audioqueue");
            auto* pad=gst_element_get_static_pad(decoder,"src");
            InstallAudioDiagnosticTap(pad,self.audioCapture,r,nullptr,queue);gst_object_unref(pad);gst_object_unref(decoder);
            pad=gst_element_get_static_pad(sink,"sink");r.stage="webcast-handoff";
            InstallAudioDiagnosticTap(pad,self.audioCapture,r,nullptr,queue);gst_object_unref(pad);gst_object_unref(queue);
        }
        auto* context=new SampleContext{&self,mediaKind,generation};GstAppSinkCallbacks callbacks{};callbacks.new_sample=sample;
        gst_app_sink_set_callbacks(GST_APP_SINK(sink),&callbacks,context,+[](gpointer p){delete static_cast<SampleContext*>(p);});gst_object_unref(sink);
        gst_bin_add(GST_BIN(self.pipeline),bin);auto* target=gst_element_get_static_pad(bin,"sink");
        const bool linked=target&&gst_pad_link(pad,target)==GST_PAD_LINK_OK;if(target)gst_object_unref(target);
        if(!linked||!gst_element_sync_state_with_parent(bin)){gst_element_set_state(bin,GST_STATE_NULL);gst_bin_remove(GST_BIN(self.pipeline),bin);self.fail("receiver_branch_link");return;}
        (videoKind?self.latestVideo:self.latestAudio)=generation;
        self.tracks.emplace(pad,Track{GST_PAD(gst_object_ref(pad)),bin,mediaKind,generation});
    }
    static void padRemoved(GstElement*,GstPad* pad,gpointer opaque){
        auto& self=*static_cast<State*>(opaque);if(self.stopping)return;std::lock_guard<std::mutex> lock(self.graphMutex);
        auto it=self.tracks.find(pad);if(it==self.tracks.end()||it->second.ended)return;it->second.ended=true;
        RtcEvent event{RtcEventKind::TrackClosed};event.frame.descriptor.kind=it->second.kind;event.frame.descriptor.key.generation=it->second.generation;self.emit(std::move(event));
    }
    void cleanupTracks(){
        std::lock_guard<std::mutex> lock(graphMutex);
        for(auto it=tracks.begin();it!=tracks.end();){if(!it->second.ended){++it;continue;}auto track=it->second;it=tracks.erase(it);
            auto* peer=gst_pad_get_peer(track.pad);if(peer){gst_pad_unlink(track.pad,peer);gst_object_unref(peer);}
            gst_element_set_state(track.bin,GST_STATE_NULL);gst_bin_remove(GST_BIN(pipeline),track.bin);gst_object_unref(track.pad);
        }
    }
};
GstWebRtcReceiver::GstWebRtcReceiver():state_(std::make_shared<State>()){}
GstWebRtcReceiver::~GstWebRtcReceiver(){Stop();}
std::string GstWebRtcReceiver::RuntimeFailure(){
    if(!gst_is_initialized()){
        GError* error=nullptr;const bool okay=gst_init_check(nullptr,nullptr,&error);if(error)g_error_free(error);
        if(!okay)return "gstreamer_init_failed";
    }
    for(const char* factory:{"webrtcbin","nicesrc","nicesink","dtlsdec","dtlsenc","dtlssrtpdec","dtlssrtpenc",
        "srtpdec","srtpenc","sctpdec","sctpenc","rtpbin","rtpsession","rtph264depay","h264parse",
        "rtpopusdepay","opusdec","audioconvert","audioresample","appsink","queue"}){
        auto* found=gst_element_factory_find(factory);
        if(!found)return std::string("missing_gstreamer_factory:")+factory;
        gst_object_unref(found);
    }
    return {};
}
bool GstWebRtcReceiver::Start(const std::string& stun){
    auto& s=*state_;if(s.started||s.stopping)return false;
    try{s.audioCapture=nearcast::media::gstreamer::presentation::AudioDiagnosticCapture::FromEnvironment("webcast-helper");}
    catch(...){return false;}
    if(!RuntimeFailure().empty())return false;
    s.pipeline=gst_pipeline_new(nullptr);s.rtc=gst_element_factory_make("webrtcbin",nullptr);
    if(!s.pipeline||!s.rtc){Stop();return false;}gst_bin_add(GST_BIN(s.pipeline),s.rtc);
    g_object_set(s.rtc,"bundle-policy",GST_WEBRTC_BUNDLE_POLICY_MAX_BUNDLE,nullptr);if(!stun.empty())g_object_set(s.rtc,"stun-server",stun.c_str(),nullptr);
    g_signal_connect(s.rtc,"on-new-transceiver",G_CALLBACK(State::transceiver),&s);
    g_signal_connect(s.rtc,"prepare-data-channel",G_CALLBACK(State::prepareChannel),&s);
    g_signal_connect(s.rtc,"pad-added",G_CALLBACK(State::padAdded),&s);g_signal_connect(s.rtc,"pad-removed",G_CALLBACK(State::padRemoved),&s);
    g_signal_connect(s.rtc,"on-ice-candidate",G_CALLBACK(+[](GstElement*,guint index,gchar* candidate,gpointer p){
        auto& state=*static_cast<State*>(p);if(state.stopping||!candidate)return;
        if(std::char_traits<char>::length(candidate)>8192){state.fail("ice_candidate_limit");return;}
        state.emit({RtcEventKind::Signal,"ice-candidate",{{"candidate",candidate},{"sdpMLineIndex",index}}});
    }),&s);
    g_signal_connect(s.rtc,"notify::connection-state",G_CALLBACK(+[](GObject* object,GParamSpec*,gpointer p){
        auto& state=*static_cast<State*>(p);if(state.stopping)return;GstWebRTCPeerConnectionState status;g_object_get(object,"connection-state",&status,nullptr);
        if(status==GST_WEBRTC_PEER_CONNECTION_STATE_FAILED||status==GST_WEBRTC_PEER_CONNECTION_STATE_CLOSED)state.fail("peer_connection_failed");
    }),&s);
    if(gst_element_set_state(s.pipeline,GST_STATE_PLAYING)==GST_STATE_CHANGE_FAILURE){Stop();return false;}s.started=true;return true;
}
bool GstWebRtcReceiver::ReceiveSignal(const std::string& type,const Json& payload){
    auto& s=*state_;if(!s.started||s.stopping)return false;
    if(type=="offer"||type=="ice-restart"){
        if(s.busy){if(s.offers.size()>=2){++s.rejected;return false;}s.offers.push_back(payload);return true;}return s.offer(payload);
    }
    if(type=="ice-candidate"){
        if(!payload.is_object()||!payload.contains("candidate")||!payload["candidate"].is_string()||!payload.contains("sdpMLineIndex")||!payload["sdpMLineIndex"].is_number_integer())return false;
        auto index=payload["sdpMLineIndex"].get<std::int64_t>();auto& candidate=payload["candidate"].get_ref<const std::string&>();if(index<0||index>65535||candidate.size()>8192||candidate.find('\0')!=std::string::npos)return false;
        if(!s.remoteReady){if(s.candidates.size()>=64){++s.rejected;return false;}s.candidates.push_back(payload);return true;}
        g_signal_emit_by_name(s.rtc,"add-ice-candidate",static_cast<guint>(index),candidate.c_str());return true;
    }
    return false;
}
void GstWebRtcReceiver::CloseControlChannel(){
    auto& s=*state_;GstWebRTCDataChannel* channel=nullptr;
    {std::lock_guard<std::mutex> lock(s.channelMutex);if(s.channel)channel=GST_WEBRTC_DATA_CHANNEL(g_object_ref(s.channel));}
    if(channel){gst_webrtc_data_channel_close(channel);g_object_unref(channel);}
}
void GstWebRtcReceiver::WaitForControlChannelClose(std::chrono::steady_clock::time_point deadline)
{
    if (std::chrono::steady_clock::now() >= deadline) return;

    auto& state = *state_;
    GstWebRTCDataChannel* channel = nullptr;
    {
        std::lock_guard<std::mutex> lock(state.channelMutex);
        if (state.channel) channel = GST_WEBRTC_DATA_CHANNEL(g_object_ref(state.channel));
    }
    if (!channel) return;

    for (;;) {
        GstWebRTCDataChannelState readyState;
        g_object_get(channel, "ready-state", &readyState, nullptr);
        const auto now = std::chrono::steady_clock::now();
        if (readyState == GST_WEBRTC_DATA_CHANNEL_STATE_CLOSED || now >= deadline) break;
        std::this_thread::sleep_until(std::min(deadline, now + std::chrono::milliseconds(5)));
    }
    g_object_unref(channel);
}
bool GstWebRtcReceiver::RequestControlChannel(){
    auto& s=*state_;if(!s.started||s.stopping||!s.remoteReady)return false;
    {std::lock_guard<std::mutex> lock(s.channelMutex);if(s.channel&&!s.channelRetired)return false;}
    auto* options=gst_structure_new("application/data-channel","ordered",G_TYPE_BOOLEAN,TRUE,nullptr);
    GstWebRTCDataChannel* channel=nullptr;g_signal_emit_by_name(s.rtc,"create-data-channel","control",options,&channel);gst_structure_free(options);
    if(!channel)return false;g_object_unref(channel);return true;
}
bool GstWebRtcReceiver::SendData(const std::string& text){
    auto& s=*state_;if(s.stopping||!s.channelOpen||text.size()>1024*1024)return false;GstWebRTCDataChannel* channel=nullptr;
    {std::lock_guard<std::mutex> lock(s.channelMutex);if(s.channel)channel=GST_WEBRTC_DATA_CHANNEL(g_object_ref(s.channel));}
    if(!channel)return false;GError* error=nullptr;auto sent=gst_webrtc_data_channel_send_string_full(channel,text.c_str(),&error);if(error)g_error_free(error);g_object_unref(channel);return sent;
}
bool GstWebRtcReceiver::SendData(const std::vector<std::uint8_t>& data){
    auto& s=*state_;if(s.stopping||!s.channelOpen||data.empty()||data.size()>1024*1024)return false;GstWebRTCDataChannel* channel=nullptr;
    {std::lock_guard<std::mutex> lock(s.channelMutex);if(s.channel)channel=GST_WEBRTC_DATA_CHANNEL(g_object_ref(s.channel));}
    if(!channel)return false;guint64 queued=0;g_object_get(channel,"buffered-amount",&queued,nullptr);
    if(queued>2*1024*1024||data.size()>2*1024*1024-queued){g_object_unref(channel);return false;}
    auto* bytes=g_bytes_new(data.data(),data.size());if(!bytes){g_object_unref(channel);return false;}
    GError* error=nullptr;const auto sent=gst_webrtc_data_channel_send_data_full(channel,bytes,&error);if(error)g_error_free(error);
    g_bytes_unref(bytes);g_object_unref(channel);return sent;
}
void GstWebRtcReceiver::SetSharing(bool sharing){
    auto& s=*state_;std::lock_guard<std::mutex> lock(s.queueMutex);
    if(s.sharing==sharing)return;
    s.sharing=sharing;++s.shareGeneration;s.media.clear();s.mediaBytes=0;s.videoGap=s.audioGap=true;
}
bool GstWebRtcReceiver::AcceptsMedia(const WebCastMediaFrame& frame)const{
    auto& s=*state_;std::lock_guard<std::mutex> lock(s.queueMutex);
    return !s.stopping&&s.sharing&&frame.shareGeneration==s.shareGeneration;
}
std::vector<RtcEvent> GstWebRtcReceiver::Poll(){
    auto& s=*state_;if(s.stopping||!s.started)return {};std::vector<RtcEvent> out;
    if(s.overflow.exchange(false)){out.push_back({RtcEventKind::Fault,"control_event_limit"});Seal();return out;}
    const auto inputOverflow=s.inputOverflowGeneration.exchange(0);
    if(inputOverflow&&inputOverflow==s.channelGeneration){CloseControlChannel();RtcEvent event{RtcEventKind::ChannelClosed};event.channelGeneration=inputOverflow;out.push_back(std::move(event));}
    std::deque<State::Pending> controls;std::deque<WebCastMediaFrame> frames;
    {std::lock_guard<std::mutex> lock(s.queueMutex);controls.swap(s.controls);frames.swap(s.media);s.controlBytes=s.mediaBytes=0;}
    for(auto& pending:controls){
        if(pending.op==State::Op::Public){
            if(pending.event.channelGeneration&&pending.event.channelGeneration!=s.channelGeneration)continue;
            if(pending.event.kind==RtcEventKind::Signal&&pending.event.type=="ice-candidate"){
                auto index=pending.event.payload["sdpMLineIndex"].get<unsigned>();if(index<s.mids.size())pending.event.payload["sdpMid"]=s.mids[index];
            }out.push_back(std::move(pending.event));continue;
        }
        auto promise=s.promises.find(pending.promiseId);if(promise!=s.promises.end()){gst_promise_unref(promise->second);s.promises.erase(promise);}
        if(pending.negotiation!=s.negotiation)continue;
        if(!pending.okay){out.push_back({RtcEventKind::Fault,"sdp_operation_failed"});s.busy=false;continue;}
        if(pending.op==State::Op::Remote){
            s.remoteReady=true;auto candidates=std::move(s.candidates);s.candidates.clear();for(const auto& candidate:candidates)ReceiveSignal("ice-candidate",candidate);
            auto* promise=s.promise(State::Op::Answer);g_signal_emit_by_name(s.rtc,"create-answer",nullptr,promise);
        }else if(pending.op==State::Op::Answer){
            auto* answer=description(pending.sdp,GST_WEBRTC_SDP_TYPE_ANSWER);
            if(!answer){out.push_back({RtcEventKind::Fault,"invalid_native_answer"});continue;}
            // Keep the answer until local-description completion; it is not sent
            // before the local transport has accepted the same SDP transaction.
            auto* promise=s.promise(State::Op::Local);g_signal_emit_by_name(s.rtc,"set-local-description",answer,promise);gst_webrtc_session_description_free(answer);
            s.offers.push_front({{"_answer",pending.sdp}});
        }else if(pending.op==State::Op::Local){
            if(s.offers.empty()||!s.offers.front().contains("_answer")){out.push_back({RtcEventKind::Fault,"answer_transaction_lost"});continue;}
            auto answer=s.offers.front()["_answer"];s.offers.pop_front();out.push_back({RtcEventKind::Signal,"answer",{{"type","answer"},{"sdp",answer}}});s.busy=false;
            if(!s.offers.empty()){auto next=std::move(s.offers.front());s.offers.pop_front();if(!s.offer(next))out.push_back({RtcEventKind::Fault,"queued_offer_rejected"});}
        }
    }
    auto* bus=gst_element_get_bus(s.pipeline);
    while(auto* message=gst_bus_pop_filtered(bus,GST_MESSAGE_ERROR)){
        GError* error=nullptr;gchar* debug=nullptr;gst_message_parse_error(message,&error,&debug);
        if(!s.faulted){
            RtcEvent event{RtcEventKind::Fault,"gst_peer_error"};
            const auto* domain=error?g_quark_to_string(error->domain):nullptr;
            event.payload={{"element",GST_MESSAGE_SRC(message)?GST_OBJECT_NAME(GST_MESSAGE_SRC(message)):"unknown"},
                {"message",error&&error->message?error->message:"unknown"},
                {"domain",domain?domain:"unknown"},
                {"code",error?error->code:0},{"debug",debug?debug:""}};
            out.push_back(std::move(event));s.faulted=true;
        }
        if(error)g_error_free(error);
        g_free(debug);gst_message_unref(message);
    }
    gst_object_unref(bus);
    s.cleanupTracks();for(auto& frame:frames){RtcEvent event{RtcEventKind::Media};event.frame=std::move(frame);out.push_back(std::move(event));}return out;
}
void GstWebRtcReceiver::Seal(){
    auto& s=*state_;s.stopping=true;s.channelOpen=false;std::lock_guard<std::mutex> lock(s.queueMutex);s.controls.clear();s.media.clear();s.controlBytes=s.mediaBytes=0;
}
void GstWebRtcReceiver::Stop(){
    auto& s=*state_;Seal();
    for(const auto& pending:s.promises){gst_promise_interrupt(pending.second);gst_promise_unref(pending.second);}s.promises.clear();s.offers.clear();s.candidates.clear();
    // Drain any in-flight branch construction before NULL, but never hold its
    // lock while NULL waits for a streaming callback that needs the same lock.
    {std::lock_guard<std::mutex> graph(s.graphMutex);}
    if(s.pipeline){gst_element_set_state(s.pipeline,GST_STATE_NULL);gst_element_get_state(s.pipeline,nullptr,nullptr,2*GST_SECOND);
        std::lock_guard<std::mutex> graph(s.graphMutex);
        for(auto& track:s.tracks)gst_object_unref(track.second.pad);s.tracks.clear();gst_object_unref(s.pipeline);s.pipeline=nullptr;s.rtc=nullptr;}
    {std::lock_guard<std::mutex> channel(s.channelMutex);if(s.channel){State::disconnectChannel(s.channel);g_object_unref(s.channel);s.channel=nullptr;}}
    s.busy=false;s.started=false;
}
RtcSnapshot GstWebRtcReceiver::Snapshot()const{
    auto& s=*state_;std::lock_guard<std::mutex> lock(s.queueMutex);return {s.video.load(),s.audio.load(),s.dropped.load(),s.rejected.load(),s.controlBytes+s.mediaBytes,s.channelOpen.load(),s.busy.load()};
}
}
