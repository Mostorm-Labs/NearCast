#include "media/gstreamer/presentation/HidUnifiedPresentationSession.h"
#include "airplay/AirPlayReceiverProvider.h"
#include "media/gstreamer/GStreamerRuntime.h"
#include "airplay_protocol_test_client.h"
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
#include <chrono>
#include <thread>
#include <cmath>
#include <iostream>
#include <stdexcept>
using namespace nearcast::media;
using namespace nearcast::media::gstreamer::presentation;
namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void recoveredTimeline() {
    HidUnifiedSessionModel model;
    require(model.Begin({"airplay:1",1}, PresentationExecutionProfile::UnifiedPresentation, 300), "begin recovered session");
    EncodedMediaDescriptor d; d.key={"airplay:1",1,1}; d.codec="h264"; d.transportFormat="annexb";
    d.timingBasis=MediaTimingBasis::RecoveredLocalNtp;
    require(model.OpenTrack(d), "open recovered track");
    EncodedMediaChunk a; a.key=d.key; a.flags=EncodedMediaChunkFlag::KeyFrame;
    a.recoveredTimestampNs=1'792'133'600'000'000'123ULL; a.recoveredTimestampValid=true;
    a.data={0,0,0,1,0x65,1};
    auto first=model.Route(EncodedMediaKind::Video,a,{1,5'000'000'000ULL},1);
    require(first.target.has_value(), "restored AirPlay clock must route without a HID source cursor");
    require(first.target->targetClockTimeNs==5'300'000'000ULL, "one presentation lead, no double mapping");
    a.recoveredTimestampNs+=20'000'127; a.flags=EncodedMediaChunkFlag::None;
    auto next=model.Route(EncodedMediaKind::Video,a,{1,5'020'000'000ULL},2);
    require(next.target && next.target->targetClockTimeNs-first.target->targetClockTimeNs==20'000'127,
            "recovered nanosecond delta must not truncate or run through HID PLL");
    auto audio=d; audio.kind=EncodedMediaKind::Audio; audio.key.streamId=2; audio.codec="aac";
    audio.transportFormat="raw"; audio.codecData={0xf8,0xe8,0x50,0}; audio.sampleRate=44100; audio.channels=2; audio.samplesPerFrame=480;
    require(model.OpenTrack(audio), "open negotiated AAC-ELD");
    EncodedMediaChunk b=a; b.key=audio.key; b.recoveredTimestampNs+=10'000'321;
    auto sound=model.Route(EncodedMediaKind::Audio,b,{1,5'030'000'000ULL},3);
    require(sound.target && sound.target->targetClockTimeNs-next.target->targetClockTimeNs==10'000'321,
            "tracks share restored NTP origin, not independent arrival anchors");
    require(sound.target->durationNs==480ULL*1'000'000'000/44100, "negotiated AAC-ELD frame duration");
    b.recoveredTimestampNs+=11'000'000; b.flags=EncodedMediaChunkFlag::Discontinuity;
    auto resumed=model.Route(EncodedMediaKind::Audio,b,{1,8'000'000'000ULL},4);
    require(resumed.target && resumed.target->discontinuity && resumed.target->targetClockTimeNs==8'300'000'000ULL,
            "flush rebases this track without resetting shared clock");
    a.recoveredTimestampNs+=20'000'000;
    auto video=model.Route(EncodedMediaKind::Video,a,{1,5'040'000'000ULL},5);
    require(video.target && video.target->targetClockTimeNs==next.target->targetClockTimeNs+20'000'000,
            "audio flush cannot reanchor another track");
    a.recoveredTimestampNs+=10'000'000'000ULL; a.flags=EncodedMediaChunkFlag::KeyFrame;
    auto jump=model.Route(EncodedMediaKind::Video,a,{1,5'060'000'000ULL},6);
    require(jump.target && jump.target->targetClockTimeNs==5'360'000'000ULL && jump.target->discontinuity,
            "protocol clock jump cannot queue video many seconds into shared future");
    model.End(1); require(!model.Route(EncodedMediaKind::Video,a,{1,9'000'000'000ULL},6).target, "closed generation fenced");
}
std::vector<EncodedMediaBytes> h264Fixture(unsigned width,unsigned height) {
    GError* error=nullptr;
    const auto launch="videotestsrc num-buffers=12 pattern=ball ! video/x-raw,width="+std::to_string(width)+
        ",height="+std::to_string(height)+",framerate=30/1 ! x264enc tune=zerolatency key-int-max=1 ! "
        "video/x-h264,stream-format=byte-stream,alignment=au ! appsink name=out sync=false";
    auto* pipeline=gst_parse_launch(launch.c_str(),&error);
    require(pipeline && !error,"fixture H264 encoder available");
    auto* sink=gst_bin_get_by_name(GST_BIN(pipeline),"out");
    gst_element_set_state(pipeline,GST_STATE_PLAYING);
    std::vector<EncodedMediaBytes> frames;
    while(auto* sample=gst_app_sink_try_pull_sample(GST_APP_SINK(sink),2*GST_SECOND)) {
        GstMapInfo map{}; require(gst_buffer_map(gst_sample_get_buffer(sample),&map,GST_MAP_READ),"map fixture AU");
        frames.emplace_back(map.data,map.data+map.size);
        gst_buffer_unmap(gst_sample_get_buffer(sample),&map); gst_sample_unref(sample);
    }
    gst_element_set_state(pipeline,GST_STATE_NULL); gst_object_unref(sink); gst_object_unref(pipeline);
    require(frames.size()==12,"complete independently encoded H264 fixtures"); return frames;
}
EncodedMediaBytes idrOnly(const EncodedMediaBytes& frame) {
    for(size_t i=0;i+4<frame.size();++i) {
        if(frame[i]==0 && frame[i+1]==0 && frame[i+2]==1 && (frame[i+3]&31)==5)
            return {frame.begin()+i,frame.end()};
    }
    throw std::runtime_error("independent fixture must contain an IDR slice");
}
void providerToSharedOutput() {
    using namespace nearcast::airplay;
    const std::string root=NEARCAST_UNIFIED_GST_ROOT;
    nearcast::media::gstreamer::RuntimeConfig config;
    config.runtimeBinDirectory=root+"/bin"; config.pluginPath=root+"/lib/gstreamer-1.0";
    config.pluginSystemPath=config.pluginPath; config.pluginScanner=root+"/libexec/gstreamer-1.0/gst-plugin-scanner.exe";
    require(nearcast::media::gstreamer::ConfigureGStreamerRuntime(config),"configure actual shared Gst runtime");
    const auto av=h264Fixture(64,96),bv=h264Fixture(128,72);
    auto runtime=std::make_shared<HidConcurrentPresentationRuntime>();
    HidUnifiedPresentationOptions options; options.outputMode=PresentationOutputMode::SyntheticTest;
    options.presentationCapacity=2; options.mediaDiagnostics=true;
    options.audioMixMode=nearcast::presentation::AudioMixMode::Mix;
    options.meeting.audioFollow=false;
    require(runtime->Start(options),"one shared video/audio graph");
    AirPlayReceiverProvider provider(runtime,nullptr,16,1024*1024);
    ProtocolSession a,b; a.id=1; b.id=2; a.generation=b.generation=1;
    require(provider.admit(a) && provider.admit(b),"independent sessions accepted");
    provider.audioVolumeChanged(a,-20.0f);
    ProtocolVideoFormat fa,fb; fa.codec=fb.codec=ProtocolVideoFormat::Codec::H264;
    fa.sizeValid=fb.sizeValid=true; fa.sourceWidth=64;fa.sourceHeight=96;fb.sourceWidth=128;fb.sourceHeight=72;
    ProtocolAudioFormat af; af.compressionType=1;af.sampleRate=44100;
    ProtocolAudioFormat eld=af;eld.compressionType=8;eld.samplesPerFrame=480;
    const auto eldContract=AirPlayAudioDescriptor(eld);
    require(eldContract && eldContract->codecData==EncodedMediaBytes({0xf8,0xe8,0x50,0}) &&
            eldContract->samplesPerFrame==480,"negotiated AAC-ELD retains its config/duration");
    eld.sampleRate=48000;require(!AirPlayAudioDescriptor(eld),"unimplemented AirPlay rate must not be guessed");
    ProtocolMediaUnit initial;initial.data=av[0].data();initial.size=av[0].size();
    provider.onVideo(a,fa,initial);
    require(provider.WaitForIdle(),"retain early parameter sets without inventing a timestamp");
    require(runtime->Snapshot().submittedVideo==0,"untimed initial AU cannot enter presentation");
    std::vector<unsigned char> pcm(1470*4);
    for(size_t i=0;i<1470;++i) { const auto value=static_cast<int16_t>(std::sin(i*0.1)*10000);
        for(unsigned c=0;c<2;++c) {pcm[i*4+c*2]=value&255;pcm[i*4+c*2+1]=static_cast<uint16_t>(value)>>8;} }
    auto send=[&](const ProtocolSession& session,const ProtocolVideoFormat& format,const EncodedMediaBytes& frame,uint64_t i) {
        ProtocolMediaUnit u;u.recoveredTimeValid=true;u.recoveredLocalNtpNs=1'792'133'600'000'000'123ULL+i*33'333'333;
        u.data=frame.data();u.size=frame.size();provider.onVideo(session,format,u);
        u.data=pcm.data();u.size=pcm.size();provider.onAudio(session,af,u);
    };
    // A's later slices have no SPS/PPS. Decoder success therefore requires
    // retaining config from its initial untimed AU, as real startup can need.
    for(unsigned i=0;i<42;++i) { send(a,fa,idrOnly(av[i%12]),i);send(b,fb,bv[i%12],i);
        std::this_thread::sleep_for(std::chrono::milliseconds(33)); }
    require(provider.WaitForIdle(),"provider control drains without native thread waiting");
    runtime->PollPresentation();
    auto state=runtime->Snapshot();
    require(state.presentationCapacity==2 && state.slots.size()==2 &&
            state.sessionCount==2 && state.presentedSessions.size()==2,"both decoded branches reach capacity-two shared layout");
    require(state.slotGeometry.size()==2 && state.submittedVideo>50 && state.submittedAudio>50,
            "two streams use real product submission, not callback-only counters");
    const auto aa=runtime->SessionSnapshot(state.presentedSessions[0]);
    std::cerr << "progress: video=" << (aa && aa->videoBranch?aa->videoBranch->decoded.buffers:0)
        << " audio=" << (aa && aa->audioBranch?aa->audioBranch->branchPcm.buffers:0)
        << " mixed=" << state.audioPipeline.mixed.buffers << " sink=" << state.audioPipeline.sinkInput.buffers
        << " rejects=" << provider.Snapshot().rejected << '\n';
    // decoded.buffers is an audio-only diagnostic in the current graph.
    // Video's decoder-output caps, MediaReady admission and final output
    // progress are its independent real-encoded-decode observation seam.
    require(aa && aa->videoBranch && aa->videoBranch->decodedVideoDisplayAspectRatio>0 &&
            state.videoPipeline.outputProgress>0 &&
            aa->audioBranch && aa->audioBranch->branchPcm.buffers>0,"actual H264 decoder and PCM mixer ingress advance");
    require(state.audioPipeline.mixed.buffers>state.audioPipeline.mixed.gapBuffers &&
            state.audioPipeline.sinkInput.buffers>0,"shared mixer reaches sink with non-GAP buffers");
    const nearcast::presentation::SessionKey keyA{"airplay:"+std::to_string(a.id),1};
    const nearcast::presentation::SessionKey keyB{"airplay:"+std::to_string(b.id),1};
    const auto expectGains=[&](double expectedA,double expectedB,const char* reason){
        airplay_test::waitFor([&]{
            const auto left=runtime->SessionSnapshot(keyA),right=runtime->SessionSnapshot(keyB);
            return left&&right&&left->audioBranch&&right->audioBranch&&
                std::abs(left->audioBranch->audioGain-expectedA)<1e-8&&
                std::abs(right->audioBranch->audioGain-expectedB)<1e-8;
        },reason);
    };
    expectGains(.05,.5,"pre-media -20 dB attenuates only the matching AirPlay mixer branch");
    provider.audioVolumeChanged(a,-144.0f);
    expectGains(0.0,.5,"sender mute leaves the other AirPlay branch audible");
    require(runtime->SetMasterMuted(true),"RX master mute can still silence both inputs");
    provider.audioVolumeChanged(a,-6.0f);
    require(provider.WaitForIdle(),"accept the sender's new gain during master mute");
    expectGains(0.0,0.0,"sender volume does not override RX master mute");
    require(runtime->SetMasterMuted(false),"restore receiver mix");
    expectGains(.5*std::pow(10.0,-6.0/20.0),.5,"unmuting RX restores the latest sender gain");
    require(runtime->SetAudioEnabled(keyA,false),"RX can mute the selected AirPlay stream");
    provider.audioVolumeChanged(a,0.0f);
    require(provider.WaitForIdle(),"accept the sender's new gain during per-source mute");
    expectGains(0.0,1.0,"full sender volume does not override RX per-source mute");
    require(runtime->SetAudioEnabled(keyA,true),"unmute the selected AirPlay stream");
    expectGains(.5,.5,"re-enabling the AirPlay stream uses the latest sender volume");
    const auto epoch=state.videoPipeline.pipelineEpoch;
    provider.discontinuity(a,"flush",0);provider.closed(a);
    provider.audioVolumeChanged(a,-144.0f);
    require(provider.WaitForIdle(),"close one session asynchronously");
    const auto before=runtime->Snapshot().submittedVideo;
    for(unsigned i=42;i<54;++i) {send(b,fb,bv[i%12],i);std::this_thread::sleep_for(std::chrono::milliseconds(33));}
    require(provider.WaitForIdle(),"B continues after A exits"); runtime->PollPresentation();
    state=runtime->Snapshot();
    require(state.sessionCount==1 && state.presentedSessions.size()==1 && state.submittedVideo>before &&
            state.videoPipeline.pipelineEpoch==epoch,"A exit cannot reset B or shared pipeline");
    const auto rejected=provider.Snapshot().rejected;
    send(a,fa,av[0],54); require(provider.Snapshot().rejected>rejected,"late callbacks after close cannot recreate A");
    ProtocolMediaUnit tooLarge; std::vector<unsigned char> oversized(1024*1024+1);
    tooLarge.data=oversized.data();tooLarge.size=oversized.size();tooLarge.recoveredTimeValid=true;
    const auto dropped=provider.Snapshot().dropped;provider.onVideo(b,fb,tooLarge);
    require(provider.Snapshot().dropped==dropped+1 && provider.Snapshot().queuedBytes<=1024*1024,
            "oversized borrowed unit is rejected before copy");
    provider.closed(b);provider.Stop();require(runtime->Snapshot().sessionCount==0,"provider releases only owned sessions");
    runtime->Stop();
}
void receiverFifoDisconnect() {
    using namespace nearcast::airplay;
    WSADATA sockets{};require(WSAStartup(MAKEWORD(2,2),&sockets)==0,"Winsock fixture owner");
    struct NetworkOwner{~NetworkOwner(){WSACleanup();}} network;
    const auto frames=h264Fixture(96,64);
    auto runtime=std::make_shared<HidConcurrentPresentationRuntime>();
    HidUnifiedPresentationOptions options;options.outputMode=PresentationOutputMode::SyntheticTest;
    options.presentationCapacity=2;options.layoutMode=nearcast::presentation::LayoutMode::AutoFitContent;
    require(runtime->Start(options),"FIFO disconnect shared runtime");
    AirPlayReceiverProvider provider(runtime);AirPlayProtocolService service(provider);
    AirPlayProtocolService::Config config;config.capacityPreset=2;std::string error;
    require(service.start(config,error),"FIFO disconnect protocol service");
    airplay_test::TimingPeer timing(21000);
    airplay_test::Client a(service.port()),b(service.port()),c(service.port());
    for(auto* peer:{&a,&b,&c}){peer->timingPort=timing.port;peer->verify();peer->fairplay();require(peer->setup("same-claim").status==200,"independent crypto admission before media readiness");}
    const auto snapshots=service.snapshots();
    auto find=[&](const auto& key){auto i=std::find_if(snapshots.begin(),snapshots.end(),[&](const auto& s){return s.session.verifiedPeerKey==key;});require(i!=snapshots.end(),"verified protocol mapping");return i->session;};
    const auto sa=find(a.publicKey),sb=find(b.publicKey),sc=find(c.publicKey);
    ProtocolVideoFormat format;format.codec=ProtocolVideoFormat::Codec::H264;format.sizeValid=true;format.sourceWidth=96;format.sourceHeight=64;
    auto feed=[&](const ProtocolSession& session,unsigned first){
        for(unsigned i=0;i<18;++i){ProtocolMediaUnit unit;unit.data=frames[i%frames.size()].data();unit.size=frames[i%frames.size()].size();unit.recoveredTimeValid=true;unit.recoveredLocalNtpNs=1'792'133'600'000'000'123ULL+(first+i)*33'333'333ULL;provider.onVideo(session,format,unit);std::this_thread::sleep_for(std::chrono::milliseconds(33));}
        require(provider.WaitForIdle(),"drain real encoded video");runtime->PollPresentation();
    };
    feed(sa,0);airplay_test::waitFor([&]{return runtime->Snapshot().presentedSessions.size()==1;},"A becomes ready first");
    feed(sb,0);airplay_test::waitFor([&]{return runtime->Snapshot().presentedSessions.size()==2;},"B joins A");
    const auto epoch=runtime->Snapshot().videoPipeline.pipelineEpoch;
    feed(sc,0);
    std::vector<nearcast::presentation::RetentionRequest> retention;
    airplay_test::waitFor([&]{retention=runtime->TakeRetentionRequests();return !retention.empty();},"C produces receiver-side FIFO Disconnect intent");
    require(retention.size()==1,"one displaced victim only");
    bool applied=false;
#ifdef NEARCAST_AIRPLAY_SESSION_DISCONNECT_API_VERSION
    auto standby=retention.front();standby.action=nearcast::presentation::RetentionAction::KeepStandby;
    require(!ApplyAirPlayPresentationRetention(standby,provider,service) && service.snapshots().size()==3,
            "standby is not a receiver disconnect");
    applied=ApplyAirPlayPresentationRetention(retention.front(),provider,service);
#endif
    require(applied,"receiver owner must route FIFO withdrawal through provider to protocol disconnect");
    airplay_test::waitFor([&]{const auto s=service.snapshots();return s.size()==2 && std::none_of(s.begin(),s.end(),[&](const auto& p){return p.session.id==sa.id;});},"displaced A protocol closes without a sender Stop click");
    require(provider.WaitForIdle(),"retired provider queue drains");
    char byte{};require(recv(a.socket.fd,&byte,1,0)==0,"A receives actual control EOF");
    require(b.request("OPTIONS","*").status==200 && c.request("OPTIONS","*").status==200,"B and C controls survive");
    const auto before=runtime->Snapshot().submittedVideo;
    feed(sb,18);require(runtime->Snapshot().submittedVideo>before && runtime->Snapshot().videoPipeline.pipelineEpoch==epoch,"B decoded output continues without graph rebuild");
    const auto rejected=provider.Snapshot().rejected;feed(sa,18);
    require(provider.Snapshot().rejected>rejected && provider.Snapshot().sessions==2 && runtime->Snapshot().sessionCount==2,"late A ingress cannot recreate a retired presentation");
#ifdef NEARCAST_AIRPLAY_SESSION_DISCONNECT_API_VERSION
    const auto slots=runtime->Snapshot().slots;
    require(slots[0].occupant.has_value(),"replacement C occupies A's released slot");
    const nearcast::presentation::PresentationControlTarget uiStop{*slots[0].occupant,slots[0].slotId,
        slots[0].bindingGeneration,runtime->Snapshot().lifecycleGeneration};
    require(runtime->ApplyPresentationControl(uiStop,nearcast::presentation::PresentationControlAction::StopCasting),"fenced UI Stop accepted for C");
    const auto requests=runtime->TakeRetentionRequests();
    require(requests.size()==1&&ApplyAirPlayPresentationRetention(requests.front(),provider,service),"explicit UI Stop uses the actual scoped protocol route");
    require(!runtime->ApplyPresentationControl(uiStop,nearcast::presentation::PresentationControlAction::StopCasting),"repeated UI Stop cannot disconnect survivor");
    airplay_test::waitFor([&]{const auto s=service.snapshots();return s.size()==1 && s.front().session.id==sb.id;},"explicit Stop closes C, not B");
    require(provider.WaitForIdle(),"explicit Stop graph cleanup");
    feed(sb,36);require(runtime->Snapshot().presentedSessions.size()==1 && runtime->Snapshot().videoPipeline.pipelineEpoch==epoch,"B survives explicit receiver Stop without rebuilding output");
#endif
    service.stop();provider.Stop();runtime->Stop();
    std::cout<<"actual FIFO retention -> provider fence -> scoped protocol EOF preserves shared survivor\n";
}
}
int main() { try { recoveredTimeline(); providerToSharedOutput(); receiverFifoDisconnect(); std::cout<<"AirPlay Unified timeline and encoded shared output passed\n"; return 0; }
catch(const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<'\n'; return 1; } }
