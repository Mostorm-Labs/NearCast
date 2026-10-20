#include "airplay_protocol_test_client.h"
#include "airplay/AirPlayReceiverProvider.h"
#include "airplay/MixedPresentationRetention.h"
#include "sources/UnifiedHidReceiverHost.h"
#include "media/gstreamer/GStreamerRuntime.h"
#include <gst/app/gstappsink.h>
#include <iostream>

using namespace nearcast::airplay;
using namespace nearcast::sources;
using namespace nearcast::media::gstreamer::presentation;
using airplay_test::require;
using airplay_test::waitFor;
namespace {
axent::DeviceSnapshot device(bool online=true) {
    axent::DeviceSnapshot d; d.id="hid-a"; d.adapter="mock"; d.endpoint_id="endpoint/hid-a";
    d.identity.model="NA20"; d.connection.online=online; d.connection.transport="hid"; return d;
}
UnifiedHidReceiverOptions fixtureOptions() {
    // Publish controlled device/media fixtures into the real host registry;
    // do not enable MockAdapter's unrelated, automatically discovered camera.
    UnifiedHidReceiverOptions o; o.host.enable_mock_adapter=false; o.host.enable_axtp_adapter=false;
    o.eligibleAdapter="mock"; return o;
}
std::vector<std::vector<unsigned char>> encodedVideo() {
    GError* error=nullptr;
    auto* p=gst_parse_launch("videotestsrc num-buffers=12 ! video/x-raw,width=96,height=64,framerate=30/1 ! x264enc tune=zerolatency key-int-max=1 ! video/x-h264,stream-format=byte-stream,alignment=au ! appsink name=out sync=false",&error);
    require(p && !error,"independent encoded AirPlay fixture");
    auto* sink=gst_bin_get_by_name(GST_BIN(p),"out"); gst_element_set_state(p,GST_STATE_PLAYING);
    std::vector<std::vector<unsigned char>> frames;
    while(auto* s=gst_app_sink_try_pull_sample(GST_APP_SINK(sink),2*GST_SECOND)) {
        GstMapInfo m{};require(gst_buffer_map(gst_sample_get_buffer(s),&m,GST_MAP_READ),"fixture map");
        frames.emplace_back(m.data,m.data+m.size);gst_buffer_unmap(gst_sample_get_buffer(s),&m);gst_sample_unref(s);
    }
    gst_element_set_state(p,GST_STATE_NULL);gst_object_unref(sink);gst_object_unref(p);
    require(frames.size()==12,"fixture AUs");return frames;
}
void hidVideo(axent::AxentHost& host,const std::string& id,unsigned sequence=1,unsigned generation=1,unsigned streamId=0x5101) {
    if(sequence==1) {
        axent::MediaStreamDescriptor d;d.key={id,streamId,generation};d.kind=axent::MediaKind::Video;
        d.codec=axent::MediaCodec::H264;d.source="wireless_cast_video";d.transport_format="annexb";
        d.alignment="au";d.cursor_unit="timestampUs";
        require(host.publish_media_stream_event(id,{axent::MediaStreamEventKind::Opened,d}),"HID stream open through Axent contract");
    }
    axent::MediaFrame f;f.session_id=id;f.stream_id=streamId;f.generation=generation;f.kind=axent::MediaKind::Video;
    f.codec=axent::MediaCodec::H264;f.sequence_id=sequence;f.cursor=f.timestamp_us=sequence*33333ULL;
    f.flags=axent::MediaFrameFlag::KeyFrame|axent::MediaFrameFlag::EndOfFrame;
    // Existing synthetic HID branch consumes raw 64x64 BGRA; this is not encoded NT10 proof.
    f.payload.assign(64*64*4,0x80);require(host.publish_media_frame(id,std::move(f)),"HID fixture ingress");
}
void sendAir(AirPlayReceiverProvider& p,const ProtocolSession& s,const std::vector<std::vector<unsigned char>>& frames,unsigned offset=0) {
    ProtocolVideoFormat f;f.codec=ProtocolVideoFormat::Codec::H264;f.sizeValid=true;f.sourceWidth=96;f.sourceHeight=64;
    for(unsigned i=0;i<18;++i) {
        ProtocolMediaUnit u;u.data=frames[i%frames.size()].data();u.size=frames[i%frames.size()].size();
        u.recoveredTimeValid=true;u.recoveredLocalNtpNs=1'792'133'600'000'000'123ULL+(offset+i)*33'333'333ULL;
        p.onVideo(s,f,u);std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
    require(p.WaitForIdle(),"AirPlay queue drains");
}
std::shared_ptr<HidConcurrentPresentationRuntime> runtime(unsigned capacity) {
    auto r=std::make_shared<HidConcurrentPresentationRuntime>();HidUnifiedPresentationOptions o;
    o.outputMode=PresentationOutputMode::SyntheticTest;o.presentationCapacity=capacity;
    o.layoutMode=nearcast::presentation::LayoutMode::AutoFitContent;
    require(r->Start(o),"one shared graph");return r;
}
void fourSourcesAndIndependentStop(const std::vector<std::vector<unsigned char>>& frames) {
    auto r=runtime(4);UnifiedHidReceiverHost hid(r,fixtureOptions());require(hid.Start(),"start injected-runtime HID host");
    auto a=device(), b=device();b.id="hid-b";b.endpoint_id="endpoint/hid-b";
    hid.ControlHost()->upsert_device(a);hid.ControlHost()->upsert_device(b);hid.Poll();
    auto projections=hid.Snapshot().provider.projections;require(projections.size()==2,"both physical receiver projections acquired");
    for(const auto& p:projections) hidVideo(*hid.ControlHost(),p.axentSessionId);
    waitFor([&]{return r->Snapshot().presentedSessions.size()==2;},"two HID sessions reach common graph");
    AirPlayReceiverProvider air(r);ProtocolSession x,y;x.id=101;y.id=102;x.generation=y.generation=1;
    require(air.admit(x)&&air.admit(y),"two independent AirPlay sessions");sendAir(air,x,frames);sendAir(air,y,frames);
    waitFor([&]{return r->Snapshot().presentedSessions.size()==4;},"two HID plus two AirPlay use total capacity four");
    const auto before=r->Snapshot();require(before.slots.size()==4 && before.audibleSessions.size()<=1,"shared four slots and single audio policy");
    air.closed(x);require(air.WaitForIdle(),"AirPlay-only withdrawal");
    require(hid.Snapshot().provider.activeProjectionCount==2 && r->Snapshot().sessionCount==3,"AirPlay exit cannot release HID leases");
    const auto current=r->Snapshot();const auto target=projections.front().presentationSession;
    const auto slot=std::find_if(current.slots.begin(),current.slots.end(),[&](const auto& s){return s.occupant==target;});
    require(slot!=current.slots.end(),"HID UI stop target is currently on screen");
    require(r->ApplyPresentationControl({target,slot->slotId,slot->bindingGeneration,current.lifecycleGeneration},
        nearcast::presentation::PresentationControlAction::StopCasting),"fenced HID UI stop");
    const auto stops=r->TakeRetentionRequests();
    require(stops.size()==1&&hid.ApplyRetention(stops.front()),"UI stop retires only the exact HID presentation through its owner");
    require(hid.Snapshot().provider.activeProjectionCount==1&&r->Snapshot().sessionCount==2,"one HID and one AirPlay survive targeted HID Stop");
    hid.Stop();require(r->Snapshot().started && r->Snapshot().sessionCount==1,"HID shutdown never stops injected shared runtime or AirPlay");
    const auto submitted=r->Snapshot().submittedVideo;sendAir(air,y,frames,18);
    auto after=r->Snapshot();require(after.submittedVideo>submitted && after.videoPipeline.pipelineEpoch==before.videoPipeline.pipelineEpoch &&
        after.audioPipeline.pipelineEpoch==before.audioPipeline.pipelineEpoch,"survivor output progresses without rebuilding either graph");
    air.Stop();r->Stop();
}
void exactMixedRetentionAndReconnect(const std::vector<std::vector<unsigned char>>& frames) {
    auto r=runtime(1);UnifiedHidReceiverHost hid(r,fixtureOptions());require(hid.Start(),"retention HID owner");
    hid.ControlHost()->upsert_device(device());hid.Poll();
    auto h=hid.Snapshot().provider.projections.front();hidVideo(*hid.ControlHost(),h.axentSessionId);
    waitFor([&]{return r->Snapshot().presentedSessions.size()==1;},"HID ready first");
    AirPlayReceiverProvider air(r);AirPlayProtocolService service(air);AirPlayProtocolService::Config config;
    config.capacityPreset=1;std::string error;require(service.start(config,error),"actual scoped AirPlay service");
    airplay_test::TimingPeer timing(25000);airplay_test::Client client(service.port());client.timingPort=timing.port;
    client.verify();client.fairplay();require(client.setup("mixed-peer").status==200,"verified AirPlay admitted");
    auto peer=service.snapshots().front().session;sendAir(air,peer,frames);
    std::vector<nearcast::presentation::RetentionRequest> requests;
    waitFor([&]{requests=r->TakeRetentionRequests();return !requests.empty();},"AirPlay ready displaces oldest HID");
    auto standby=requests.front();standby.action=nearcast::presentation::RetentionAction::KeepStandby;
    require(!ApplyMixedPresentationRetention(standby,hid,air,service),"standby cannot disconnect either protocol");
    require(ApplyMixedPresentationRetention(requests.front(),hid,air,service),"central dispatcher must not lose HID victim intent");
    require(!ApplyMixedPresentationRetention(requests.front(),hid,air,service),"stale request cannot retire a second session");
    for(unsigned i=0;i<3;++i)hid.Poll();
    require(hid.Snapshot().provider.activeProjectionCount==0 && service.snapshots().size()==1,"retired HID cannot auto-reacquire and steal AirPlay slot");
    hid.ControlHost()->upsert_device(device(false));hid.Poll();hid.ControlHost()->upsert_device(device());hid.Poll();
    auto next=hid.Snapshot().provider.projections;require(next.size()==1 && next.front().axentSessionId!=h.axentSessionId,"new online generation may reacquire, never old lease");
    hidVideo(*hid.ControlHost(),next.front().axentSessionId);
    requests.clear();waitFor([&]{requests=r->TakeRetentionRequests();return !requests.empty();},"new HID ready displaces AirPlay");
    require(ApplyMixedPresentationRetention(requests.front(),hid,air,service),"same dispatcher routes AirPlay victim to exact protocol close");
    waitFor([&]{return service.snapshots().empty();},"AirPlay closes, not HID owner");
    char byte{};require(recv(client.socket.fd,&byte,1,0)==0,"actual AirPlay control EOF");require(air.WaitForIdle(),"AirPlay retire cleanup");
    require(hid.Snapshot().provider.activeProjectionCount==1 && r->Snapshot().sessionCount==1 && r->Snapshot().started,"HID survives AirPlay close");
    service.stop();air.Stop();hid.Stop();r->Stop();
}
void senderRestartAfterRetirement(const std::vector<std::vector<unsigned char>>& frames,bool fifo) {
    // Break caught: receiver-online-only retirement loses the NT10 source
    // lifecycle and cannot re-present while the NA20 endpoint stays online.
    auto r=runtime(fifo?1:2);UnifiedHidReceiverHost hid(r,fixtureOptions());
    require(hid.Start(),"sender restart HID owner");
    hid.ControlHost()->upsert_device(device());hid.Poll();
    const auto original=hid.Snapshot().provider.projections.front();
    hidVideo(*hid.ControlHost(),original.axentSessionId);
    waitFor([&]{return r->Snapshot().presentedSessions.size()==1;},"original HID ready");
    AirPlayReceiverProvider air(r);ProtocolSession peer;peer.id=201;peer.generation=1;
    require(air.admit(peer),"independent AirPlay peer");sendAir(air,peer,frames);
    const auto before=r->Snapshot();
    nearcast::presentation::PresentationControlTarget oldTarget;
    if(!fifo) {
        require(before.presentedSessions.size()==2,"two slots before targeted UI stop");
        const auto slot=std::find_if(before.slots.begin(),before.slots.end(),[&](const auto& s){return s.occupant==original.presentationSession;});
        require(slot!=before.slots.end(),"HID stop binding");
        oldTarget={original.presentationSession,slot->slotId,slot->bindingGeneration,before.lifecycleGeneration};
        require(r->ApplyPresentationControl(oldTarget,nearcast::presentation::PresentationControlAction::StopCasting),"explicit HID UI stop");
    }
    std::vector<nearcast::presentation::RetentionRequest> requests;
    waitFor([&]{requests=r->TakeRetentionRequests();return !requests.empty();},"exact retirement request");
    const auto stale=requests.front();require(hid.ApplyRetention(stale),"HID retirement routed");
    for(unsigned i=0;i<3;++i)hid.Poll();
    require(hid.Snapshot().provider.activeProjectionCount==0&&r->Snapshot().presentedSessions.size()==1,
        "ordinary polling cannot resurrect old HID or steal the peer slot");
    axent::MediaStreamDescriptor d;d.key={original.axentSessionId,0x5101,1};d.kind=axent::MediaKind::Video;
    d.codec=axent::MediaCodec::H264;d.source="wireless_cast_video";d.transport_format="annexb";
    d.alignment="au";d.cursor_unit="timestampUs";
    const auto observed=[&]{const auto s=hid.Snapshot().provider;return s.projections.empty()?s.parkedProjections.front():s.projections.front();};
    const auto lifecycle=[&](axent::MediaStreamEventKind kind,const axent::MediaStreamDescriptor& desc,axent::MediaStreamEventReason reason){
        const auto count=observed().lifecycleEventsProcessed;
        require(hid.ControlHost()->publish_media_stream_event(original.axentSessionId,{kind,desc,reason}),
            "NT10 lifecycle must remain observable without NA20 receiver hotplug");
        waitFor([&]{return observed().lifecycleEventsProcessed>count;},"serialized lifecycle processed before negative assertions");
    };
    const auto remainsParked=[&]{require(hid.Snapshot().provider.activeProjectionCount==0&&
        hid.Snapshot().provider.parkedProjections.size()==1&&r->Snapshot().presentedSessions.size()==1,
        "old/duplicate/unrelated lifecycle must not steal the peer's slot");};
    require(hid.Snapshot().provider.parkedProjections.size()==1,"retired presentation retains bounded source observation");
    const auto submittedWhileParked=r->Snapshot().submittedVideo;
    for(unsigned i=20;i<25;++i)hidVideo(*hid.ControlHost(),original.axentSessionId,i);
    require(observed().parkedFramesDropped>=5&&r->Snapshot().submittedVideo==submittedWhileParked,
        "parked payloads never enter decode or shared submission");
    // No close edge, wrong recovery kind, or same-generation replay may re-admit.
    lifecycle(axent::MediaStreamEventKind::Closed,d,axent::MediaStreamEventReason::Unspecified);
    d.key.generation=2;
    lifecycle(axent::MediaStreamEventKind::Opened,d,axent::MediaStreamEventReason::SourceRecovery);remainsParked();
    lifecycle(axent::MediaStreamEventKind::Closed,d,axent::MediaStreamEventReason::ParameterReconfigure);
    d.key.generation=3;
    lifecycle(axent::MediaStreamEventKind::Opened,d,axent::MediaStreamEventReason::ParameterReconfigure);remainsParked();
    lifecycle(axent::MediaStreamEventKind::Closed,d,axent::MediaStreamEventReason::SessionRecovery);
    d.key.generation=4;
    lifecycle(axent::MediaStreamEventKind::Opened,d,axent::MediaStreamEventReason::SessionRecovery);remainsParked();
    auto audio=d;audio.kind=axent::MediaKind::Audio;audio.key.stream_id=0x6101;audio.source="wireless_cast_audio";
    audio.codec=axent::MediaCodec::Pcm;audio.transport_format="raw";audio.sample_rate=48000;audio.channels=1;
    lifecycle(axent::MediaStreamEventKind::Opened,audio,axent::MediaStreamEventReason::SourceRecovery);remainsParked();
    lifecycle(axent::MediaStreamEventKind::Closed,d,axent::MediaStreamEventReason::SourceRecovery);
    lifecycle(axent::MediaStreamEventKind::Opened,d,axent::MediaStreamEventReason::SourceRecovery);remainsParked();
    lifecycle(axent::MediaStreamEventKind::Closed,d,axent::MediaStreamEventReason::SourceRecovery);
    d.key.generation=5;
    lifecycle(axent::MediaStreamEventKind::Opened,d,axent::MediaStreamEventReason::SourceRecovery);
    waitFor([&]{return hid.Snapshot().provider.activeProjectionCount==1;},"source restart creates new HID presentation without receiver offline");
    const auto next=hid.Snapshot().provider.projections.front();
    require(next.presentationSession.id==original.presentationSession.id&&
        next.presentationSession.generation==original.presentationSession.generation+1&&next.sourceRestarts==1,
        "only the genuine source cycle creates exactly one fresh presentation generation");
    hidVideo(*hid.ControlHost(),next.axentSessionId,2,5);
    waitFor([&]{const auto v=r->Snapshot().presentedSessions;return std::find(v.begin(),v.end(),next.presentationSession)!=v.end();},"fresh HID source re-presents");
    require(!hid.ApplyRetention(stale),"stale retention cannot retire the replacement");
    if(!fifo) {
        require(!r->ApplyPresentationControl(oldTarget,nearcast::presentation::PresentationControlAction::StopCasting),"stale UI cannot stop replacement");
        const auto submitted=r->Snapshot().submittedVideo;sendAir(air,peer,frames,18);
        const auto after=r->Snapshot();
        require(after.submittedVideo>submitted&&after.presentedSessions.size()==2&&
            after.videoPipeline.pipelineEpoch==before.videoPipeline.pipelineEpoch&&after.audioPipeline.pipelineEpoch==before.audioPipeline.pipelineEpoch,
            "unrelated AirPlay progresses without shared graph rebuild");
        // Repeat UI retirement; a new physical stream ID may restart at generation
        // one because Axent generations are per ID, not a global scalar.
        const auto view=r->Snapshot();
        const auto slot=std::find_if(view.slots.begin(),view.slots.end(),[&](const auto& s){return s.occupant==next.presentationSession;});
        require(slot!=view.slots.end()&&r->ApplyPresentationControl({next.presentationSession,slot->slotId,slot->bindingGeneration,view.lifecycleGeneration},
            nearcast::presentation::PresentationControlAction::StopCasting),"repeat UI retirement");
        const auto repeat=r->TakeRetentionRequests();require(repeat.size()==1&&hid.ApplyRetention(repeat.front()),"repeat park exact generation");
        remainsParked();
        lifecycle(axent::MediaStreamEventKind::Closed,d,axent::MediaStreamEventReason::SourceRecovery);
        d.key.stream_id=0x5102;d.key.generation=1;
        lifecycle(axent::MediaStreamEventKind::Opened,d,axent::MediaStreamEventReason::SourceRecovery);
        const auto third=hid.Snapshot().provider.projections.front();
        require(third.presentationSession.generation==next.presentationSession.generation+1&&third.sourceRestarts==2,"second sender cycle is fresh, not old generation reuse");
        hidVideo(*hid.ControlHost(),third.axentSessionId,2,1,0x5102);
        waitFor([&]{const auto v=r->Snapshot().presentedSessions;return std::find(v.begin(),v.end(),third.presentationSession)!=v.end();},"new stream ID becomes visible");
        require(!hid.ApplyRetention(repeat.front()),"previous stop cannot park the newer source");
    }
    const auto contexts=hid.Snapshot().inventory;
    require(contexts.size()==1&&contexts.front().online&&contexts.front().diagnostics.offline_transitions==0,
        "test must not simulate receiver removal");
    air.Stop();hid.Stop();
    require(!hid.ControlHost()->publish_media_stream_event(original.axentSessionId,
        {axent::MediaStreamEventKind::Opened,d,axent::MediaStreamEventReason::SourceRecovery}),"host stop releases even parked observation lease");
    r->Stop();
}
}
int main(){try {
    const std::string root=NEARCAST_UNIFIED_GST_ROOT;nearcast::media::gstreamer::RuntimeConfig c;
    c.runtimeBinDirectory=root+"/bin";c.pluginPath=c.pluginSystemPath=root+"/lib/gstreamer-1.0";c.pluginScanner=root+"/libexec/gstreamer-1.0/gst-plugin-scanner.exe";
    require(nearcast::media::gstreamer::ConfigureGStreamerRuntime(c),"bootstrap Gst");
    const auto frames=encodedVideo();senderRestartAfterRetirement(frames,false);senderRestartAfterRetirement(frames,true);
    fourSourcesAndIndependentStop(frames);exactMixedRetentionAndReconnect(frames);
    std::cout<<"mixed Axent/AirPlay shared capacity, stop, retention and reconnect passed\n";return 0;
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
