// Generated tones only. Exercises the real product audio branches and mixer;
// no sender, receiver identity, recording or running receiver is involved.
#include "media/gstreamer/GStreamerRuntime.h"
#include "media/gstreamer/presentation/AudioPresentationPipeline.h"
#include "media/gstreamer/presentation/AudioSinkClockTrial.h"
#include <gst/app/gstappsink.h>
#include <gst/audio/audio.h>
#include <gst/gst.h>
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

using namespace nearcast::media;
using namespace nearcast::media::gstreamer;
using namespace nearcast::media::gstreamer::presentation;
namespace {
constexpr double pi=3.14159265358979323846,frequency=1000.0;
void require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
struct Packet {std::uint64_t pts=0,duration=0;std::vector<std::uint8_t> bytes;};
struct Corpus {EncodedMediaDescriptor descriptor;std::vector<Packet> packets;};
struct Block {std::uint64_t pts=0,duration=0;int rate=0;std::vector<double> samples;};
std::mutex captureMutex;
bool capturing=false;
std::map<std::string,std::vector<Block>> stages;
unsigned segments=0,flushes=0;
std::set<std::string> segmentValues;
std::string factory(GstObject* object){
    if(!object||!GST_IS_ELEMENT(object))return {};
    auto* f=gst_element_get_factory(GST_ELEMENT(object));
    return f?gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)):"";
}
bool branchChild(GstObject* object){
    auto* parent=object?GST_OBJECT_PARENT(object):nullptr;
    return parent&&GST_IS_BIN(parent)&&!GST_IS_PIPELINE(parent);
}
void collect(const char* stage,GstPad* pad,GstBuffer* buffer){
    GstCaps* caps=gst_pad_get_current_caps(pad);GstAudioInfo info{};
    if(!caps||!gst_audio_info_from_caps(&info,caps)){if(caps)gst_caps_unref(caps);return;}
    gst_caps_unref(caps);
    GstMapInfo mapped{};if(!gst_buffer_map(buffer,&mapped,GST_MAP_READ))return;
    Block block;block.pts=GST_BUFFER_PTS(buffer);block.duration=GST_BUFFER_DURATION(buffer);
    block.rate=GST_AUDIO_INFO_RATE(&info);
    const auto bps=GST_AUDIO_INFO_BPS(&info),bpf=GST_AUDIO_INFO_BPF(&info);
    const auto frames=bpf?mapped.size/bpf:0;
    const auto stride=GST_AUDIO_INFO_LAYOUT(&info)==GST_AUDIO_LAYOUT_NON_INTERLEAVED?bps:bpf;
    block.samples.reserve(frames);
    for(std::size_t i=0;i<frames;++i){
        const auto* data=mapped.data+i*stride;double value=0;
        switch(GST_AUDIO_INFO_FORMAT(&info)){
        case GST_AUDIO_FORMAT_F32LE:{float v;std::memcpy(&v,data,4);value=v;break;}
        case GST_AUDIO_FORMAT_F64LE:std::memcpy(&value,data,8);break;
        case GST_AUDIO_FORMAT_S16LE:{std::int16_t v;std::memcpy(&v,data,2);value=v/32768.0;break;}
        case GST_AUDIO_FORMAT_S32LE:{std::int32_t v;std::memcpy(&v,data,4);value=v/2147483648.0;break;}
        default:gst_buffer_unmap(buffer,&mapped);return;
        }
        block.samples.push_back(value);
    }
    gst_buffer_unmap(buffer,&mapped);
    std::lock_guard<std::mutex> lock(captureMutex);
    if(capturing&&stages[stage].size()<1200)stages[stage].push_back(std::move(block));
}
struct FidelityTracer {GstTracer parent;};
struct FidelityTracerClass {GstTracerClass parent;};
G_DEFINE_TYPE(FidelityTracer,fidelity_tracer,GST_TYPE_TRACER)
void pushed(GstTracer*,guint64,GstPad* pad,GstBuffer* buffer){
    auto* parent=GST_OBJECT_PARENT(pad);const auto name=factory(parent);
    if(name=="capsfilter"&&branchChild(parent))collect("normalized",pad,buffer);
    else if(name=="audiomixer")collect("mixed",pad,buffer);
}
void chained(GstTracer*,guint64,GstPad* pad,GstBuffer* buffer){
    auto* parent=GST_OBJECT_PARENT(pad);const auto name=factory(parent);
    if(name=="audioconvert"&&branchChild(parent))collect("decoded",pad,buffer);
    else if(name=="fakesink"||name=="wasapi2sink"||name=="wasapisink")collect("sink-input",pad,buffer);
}
void event(GstTracer*,guint64,GstPad* pad,GstEvent* value){
    if(factory(GST_OBJECT_PARENT(pad))!="appsrc")return;
    std::lock_guard<std::mutex> lock(captureMutex);if(!capturing)return;
    if(GST_EVENT_TYPE(value)==GST_EVENT_SEGMENT){
        ++segments;const GstSegment* segment=nullptr;gst_event_parse_segment(value,&segment);
        std::ostringstream key;key<<segment->rate<<':'<<segment->applied_rate<<':'<<segment->start<<':'
            <<segment->time<<':'<<segment->base<<':'<<segment->offset<<':'<<segment->stop;
        segmentValues.insert(key.str());
    }
    if(GST_EVENT_TYPE(value)==GST_EVENT_FLUSH_START)++flushes;
}
void fidelity_tracer_class_init(FidelityTracerClass*){}
void fidelity_tracer_init(FidelityTracer* tracer){
    gst_tracing_register_hook(GST_TRACER(tracer),"pad-push-pre",G_CALLBACK(pushed));
    gst_tracing_register_hook(GST_TRACER(tracer),"pad-chain-pre",G_CALLBACK(chained));
    gst_tracing_register_hook(GST_TRACER(tracer),"pad-push-event-pre",G_CALLBACK(event));
}
Corpus pcmCorpus(unsigned rate){
    Corpus c;c.descriptor.kind=EncodedMediaKind::Audio;c.descriptor.codec="pcm";
    c.descriptor.transportFormat="s16le";c.descriptor.sampleRate=rate;c.descriptor.channels=2;
    for(unsigned packet=0;packet<300;++packet){
        Packet p;p.pts=packet*10*GST_MSECOND;p.duration=10*GST_MSECOND;p.bytes.resize(rate/100*4);
        for(unsigned frame=0;frame<rate/100;++frame){
            const auto value=static_cast<std::int16_t>(std::lround(6553.6*std::sin(2*pi*frequency*(packet*(rate/100)+frame)/rate)));
            std::memcpy(p.bytes.data()+frame*4,&value,2);std::memcpy(p.bytes.data()+frame*4+2,&value,2);
        }c.packets.push_back(std::move(p));
    }return c;
}
Corpus encodedCorpus(const char* codec){
    const bool alac=std::string(codec)=="alac";
    const std::string graph=std::string("audiotestsrc wave=sine freq=1000 volume=0.2 samplesperbuffer=1024 num-buffers=144 ! audio/x-raw,rate=48000,channels=2 ! audioconvert ! ")+
        (alac?"avenc_alac":"avenc_aac")+" ! appsink name=corpus sync=false";
    GError* error=nullptr;auto* pipeline=gst_parse_launch(graph.c_str(),&error);
    if(error){std::string message=error->message;g_error_free(error);if(pipeline)gst_object_unref(pipeline);throw std::runtime_error(message);}
    auto* sink=GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline),"corpus"));
    require(gst_element_set_state(pipeline,GST_STATE_PLAYING)!=GST_STATE_CHANGE_FAILURE,"test encoder starts");
    Corpus c;c.descriptor.kind=EncodedMediaKind::Audio;c.descriptor.codec=codec;
    c.descriptor.transportFormat="raw";c.descriptor.sampleRate=48000;c.descriptor.channels=2;
    while(auto* sample=gst_app_sink_try_pull_sample(sink,5*GST_SECOND)){
        auto* caps=gst_sample_get_caps(sample);const auto* s=gst_caps_get_structure(caps,0);
        if(c.descriptor.codecData.empty())if(const auto* data=gst_structure_get_value(s,"codec_data")){
            auto* buffer=gst_value_get_buffer(data);GstMapInfo map{};
            if(gst_buffer_map(buffer,&map,GST_MAP_READ)){c.descriptor.codecData.assign(map.data,map.data+map.size);gst_buffer_unmap(buffer,&map);}
        }
        auto* buffer=gst_sample_get_buffer(sample);GstMapInfo map{};Packet p;
        p.pts=GST_BUFFER_PTS(buffer);p.duration=GST_BUFFER_DURATION(buffer);
        if(gst_buffer_map(buffer,&map,GST_MAP_READ)){p.bytes.assign(map.data,map.data+map.size);gst_buffer_unmap(buffer,&map);}
        c.packets.push_back(std::move(p));gst_sample_unref(sample);
    }
    const bool eos=gst_app_sink_is_eos(sink);gst_element_set_state(pipeline,GST_STATE_NULL);
    gst_object_unref(sink);gst_object_unref(pipeline);
    require(eos&&c.packets.size()>30&&!c.descriptor.codecData.empty(),"known encoder corpus and negotiated codec data complete");
    const auto origin=c.packets.front().pts;for(auto& p:c.packets)p.pts-=origin;
    return c;
}
struct Metrics {double frequencyHz=0,minHz=1e9,maxHz=0,noiseRatio=0,peak=0;std::size_t frames=0,windows=0,gaps=0,regressions=0,durationErrors=0;};
double measuredFrequency(const std::vector<double>& values,int rate){
    double first=0,last=0;std::size_t crossings=0;
    for(std::size_t i=1;i<values.size();++i)if(values[i-1]<=0&&values[i]>0){
        const double position=i-1-values[i-1]/(values[i]-values[i-1]);
        if(!crossings)first=position;last=position;++crossings;
    }
    return crossings>1?(crossings-1)*rate/(last-first):0;
}
Metrics analyze(const std::vector<Block>& blocks,std::uint64_t from,std::uint64_t until){
    Metrics m;std::vector<double> values;int rate=0;std::uint64_t previousEnd=GST_CLOCK_TIME_NONE;
    for(const auto& b:blocks){
        if(!GST_CLOCK_TIME_IS_VALID(b.pts)||b.rate<=0)continue;
        const auto end=b.pts+gst_util_uint64_scale(b.samples.size(),GST_SECOND,b.rate);
        if(end<=from||b.pts>=until)continue;
        if(rate)require(rate==b.rate,"stage sample rate stable");rate=b.rate;
        if(GST_CLOCK_TIME_IS_VALID(previousEnd)){
            if(b.pts+2<previousEnd)++m.regressions;
            if(b.pts>previousEnd+2)++m.gaps;
        }previousEnd=end;
        if(GST_CLOCK_TIME_IS_VALID(b.duration)&&std::abs(static_cast<double>(end-b.pts)-b.duration)>GST_SECOND/static_cast<double>(rate)+2)++m.durationErrors;
        for(std::size_t i=0;i<b.samples.size();++i){
            const auto pts=b.pts+gst_util_uint64_scale(i,GST_SECOND,b.rate);
            if(pts>=from&&pts<until)values.push_back(b.samples[i]);
        }
    }
    require(rate>0&&values.size()>static_cast<std::size_t>(rate),"each actual graph stage has over one second of measurable tone");
    m.frames=values.size();m.frequencyHz=measuredFrequency(values,rate);
    const auto count=static_cast<std::size_t>(rate/10);
    for(std::size_t offset=0;offset+count<=values.size();offset+=count){
        const std::vector<double> window(values.begin()+offset,values.begin()+offset+count);
        const double f=measuredFrequency(window,rate);m.minHz=std::min(m.minHz,f);m.maxHz=std::max(m.maxHz,f);++m.windows;
    }
    double ss=0,cc=0,sc=0,xs=0,xc=0,power=0;
    for(std::size_t i=0;i<values.size();++i){
        const auto phase=2*pi*m.frequencyHz*i/rate,s=std::sin(phase),c=std::cos(phase),x=values[i];
        require(std::isfinite(x),"PCM samples are finite");m.peak=std::max(m.peak,std::abs(x));
        ss+=s*s;cc+=c*c;sc+=s*c;xs+=x*s;xc+=x*c;power+=x*x;
    }
    const double determinant=ss*cc-sc*sc,a=(xs*cc-xc*sc)/determinant,b=(xc*ss-xs*sc)/determinant;
    m.noiseRatio=std::sqrt(std::max(0.0,power-a*xs-b*xc)/power);
    return m;
}
bool stable(const Metrics& m){return std::abs(m.frequencyHz-frequency)<0.5&&m.minHz>frequency-0.5&&m.maxHz<frequency+0.5&&m.noiseRatio<0.1&&m.peak>0.1&&m.peak<0.4&&!m.gaps&&!m.regressions&&!m.durationErrors;}
void verifyClockTrial(){
    const char* value=g_getenv("NEARCAST_AUDIO_CLOCK_TRIAL");
    const bool wasSet=value!=nullptr;const std::string saved=value?value:"";
    struct Restore {bool set;std::string value;~Restore(){if(set)g_setenv("NEARCAST_AUDIO_CLOCK_TRIAL",value.c_str(),TRUE);else g_unsetenv("NEARCAST_AUDIO_CLOCK_TRIAL");}} restore{wasSet,saved};
    auto* sink=gst_element_factory_make("wasapi2sink",nullptr);
    if(!sink)sink=gst_element_factory_make("wasapisink",nullptr);
    require(sink!=nullptr,"real audio sink is available for policy inspection without opening a device");
    for(const char* trial:{static_cast<const char*>(nullptr),"","resample","none"}){
        if(trial)g_setenv("NEARCAST_AUDIO_CLOCK_TRIAL",trial,TRUE);else g_unsetenv("NEARCAST_AUDIO_CLOCK_TRIAL");
        require(ConfigureAudioSinkClockTrial(sink),"valid clock trial is configured");
        gint method=-1;gboolean sync=FALSE,provide=TRUE;
        g_object_get(sink,"slave-method",&method,"sync",&sync,"provide-clock",&provide,nullptr);
        require(method==(trial&&std::string(trial)=="resample"?GST_AUDIO_BASE_SINK_SLAVE_RESAMPLE:GST_AUDIO_BASE_SINK_SLAVE_NONE)&&sync&&!provide,
                "NONE is the default for absent/empty values; RESAMPLE requires explicit opt-in; scheduling and clock ownership stay fixed");
    }
    g_setenv("NEARCAST_AUDIO_CLOCK_TRIAL","nonne",TRUE);
    require(!ConfigureAudioSinkClockTrial(sink),"invalid trial is rejected instead of silently testing RESAMPLE");
    gint method=-1;g_object_get(sink,"slave-method",&method,nullptr);
    require(method==GST_AUDIO_BASE_SINK_SLAVE_NONE,"invalid trial does not mutate the sink");
    gst_object_unref(sink);
    std::cout<<"Clock trial configuration oracle passed (no physical device opened)\n";
}
void verifyOracle(){
    Block block;block.rate=48000;block.pts=0;block.duration=2*GST_SECOND;
    for(unsigned i=0;i<96000;++i)block.samples.push_back(0.2*std::sin(2*pi*frequency*i/48000));
    require(stable(analyze({block},0,2*GST_SECOND)),"measurement oracle accepts exact tone");
    auto wrong=block;for(std::size_t i=0;i<wrong.samples.size();++i)wrong.samples[i]=0.2*std::sin(2*pi*1050*i/48000);
    require(!stable(analyze({wrong},0,2*GST_SECOND)),"oracle rejects shifted pitch");
    wrong=block;wrong.duration+=10*GST_MSECOND;
    require(!stable(analyze({wrong},0,2*GST_SECOND)),"oracle rejects incorrect sample-duration contract");
}
void verifyCorpus(const std::string& name,const Corpus& corpus){
    {std::lock_guard<std::mutex> lock(captureMutex);stages.clear();segments=flushes=0;segmentValues.clear();capturing=true;}
    PresentationClockDomainWinGst clock;require(clock.Start(),"real shared system clock starts");
    AudioPresentationPipeline pipeline;AudioPipelineConfig config;config.outputMode=PresentationOutputMode::SyntheticTest;
    require(pipeline.Start(clock,config),"product audio graph starts with silent synthetic output");
    const auto initial=clock.Snapshot();
    auto descriptor=corpus.descriptor;descriptor.key={"fidelity",0x2001,1};
    const auto branch=pipeline.PrepareEncodedBranch({"fidelity",1},descriptor,1).get();
    require(branch.handle&&pipeline.Prime(*branch.handle).get(),"actual product decoder branch primes");
    const auto anchor=clock.Snapshot().nowClockTimeNs+300*GST_MSECOND;
    const auto anchorHost=std::chrono::steady_clock::now();
    bool enabled=false;
    for(const auto& p:corpus.packets){
        std::this_thread::sleep_until(anchorHost+std::chrono::nanoseconds(p.pts));
        IngressSample sample;sample.payload=p.bytes;sample.target.presentationClockEpoch=initial.presentationClockEpoch;
        sample.target.sessionGeneration=sample.target.trackGeneration=sample.target.mapperSegmentId=sample.target.mappingRevision=1;
        sample.target.targetClockTimeNs=anchor+p.pts;sample.target.durationNs=p.duration;
        require(pipeline.Submit(*branch.handle,std::move(sample)).status==IngressSubmitStatus::Submitted,"paced synthetic tone admitted without queue drops");
        if(!enabled&&pipeline.Branch(*branch.handle)->state==BranchLifecycleState::Ready){
            require(pipeline.ApplyParticipation({{*branch.handle,true,1.0}}).get(),"sole branch enabled at unity gain");enabled=true;
        }
    }
    require(enabled,"product branch becomes ready and audible");
    std::this_thread::sleep_for(std::chrono::milliseconds(450));
    const auto final=pipeline.Snapshot();pipeline.Stop();clock.Stop();
    std::map<std::string,std::vector<Block>> captured;unsigned segmentCount=0,flushCount=0;
    {std::lock_guard<std::mutex> lock(captureMutex);capturing=false;captured=std::move(stages);segmentCount=segments;flushCount=flushes;}
    require(final.presentationClockEpoch==initial.presentationClockEpoch,"test does not renew the product clock");
    const auto from=anchor-final.baseTimeNs+600*GST_MSECOND;
    const auto until=anchor-final.baseTimeNs+2500*GST_MSECOND;
    for(const char* stage:{"decoded","normalized","mixed","sink-input"}){
        const auto metrics=analyze(captured[stage],from,until);
        std::cout<<"corpus="<<name<<" stage="<<stage<<" frames="<<metrics.frames<<" hz="<<metrics.frequencyHz
            <<" windowMinHz="<<metrics.minHz<<" windowMaxHz="<<metrics.maxHz<<" noiseRatio="<<metrics.noiseRatio
            <<" peak="<<metrics.peak<<" ptsGaps="<<metrics.gaps<<" ptsRegressions="<<metrics.regressions
            <<" durationErrors="<<metrics.durationErrors<<std::endl;
        require(stable(metrics),"generated tone retains stable frequency, waveform and timestamps through the actual product stage");
    }
    std::cout<<"corpus="<<name<<" appsrcSegmentPushes="<<segmentCount<<" distinctSegments="<<segmentValues.size()<<" flushStarts="<<flushCount<<std::endl;
    for(const auto& value:segmentValues)std::cout<<"segment="<<value<<std::endl;
    // GStreamer can re-send a sticky segment during activation. Count actual
    // segment changes separately from repeated pushes of the identical value.
    require(segmentValues.size()==1&&!flushCount,"continuous tone retains a single unchanged segment and has no flush");
}
void observePhysicalDeviceClock(){
    // Explicit opt-in only, never CTest. A separate shared-mode product graph
    // submits digital silence: no system capture/settings change or audible tone.
    // Explicit diagnostic environment variables may save this generated silence.
    PresentationClockDomainWinGst clock;require(clock.Start(),"physical observation clock starts");
    AudioPresentationPipeline pipeline;AudioPipelineConfig config;config.diagnosticsEnabled=true;
    require(pipeline.Start(clock,config),"independent product WASAPI graph starts");
    const auto module=GetModuleHandleW(L"gstaudio-1.0-0.dll");require(module!=nullptr,"physical sink loads its audio dependency");
    wchar_t loaded[MAX_PATH]{};require(GetModuleFileNameW(module,loaded,MAX_PATH)!=0,"physical sink dependency path resolves");
    std::cout<<"loadedAudioLibrary="<<std::filesystem::path(loaded).u8string()<<std::endl;
    auto descriptor=pcmCorpus(48000).descriptor;descriptor.key={"silent-clock-observation",0x2001,1};
    const auto branch=pipeline.PrepareEncodedBranch({"silent-clock-observation",1},descriptor,1).get();
    require(branch.handle&&pipeline.Prime(*branch.handle).get(),"independent silent device branch primes");
    const auto initial=clock.Snapshot();const auto anchor=initial.nowClockTimeNs+300*GST_MSECOND;
    const auto hostStart=std::chrono::steady_clock::now();
    bool enabled=false;std::size_t valid=0;double minPpm=1e9,maxPpm=-1e9;
    std::uint64_t previousSampledHost=0,firstDone=0,lastDone=0,firstInternal=0,lastInternal=0;
    for(unsigned i=0;i<1200;++i){
        std::this_thread::sleep_until(hostStart+std::chrono::milliseconds(i*10));
        IngressSample sample;sample.payload.resize(480*4,0);
        sample.target.presentationClockEpoch=initial.presentationClockEpoch;
        sample.target.sessionGeneration=sample.target.trackGeneration=sample.target.mapperSegmentId=sample.target.mappingRevision=1;
        sample.target.targetClockTimeNs=anchor+i*10*GST_MSECOND;sample.target.durationNs=10*GST_MSECOND;
        require(pipeline.Submit(*branch.handle,std::move(sample)).status==IngressSubmitStatus::Submitted,"silent hardware input is accepted");
        if(!enabled&&pipeline.Branch(*branch.handle)->state==BranchLifecycleState::Ready){
            require(pipeline.ApplyParticipation({{*branch.handle,true,1.0}}).get(),"silent fixture participates");enabled=true;
        }
        if(i%25==0){
            const auto d=pipeline.Snapshot().audioOutput;
            if(d.deviceClockValid&&d.ringBufferValid&&d.calibrationDenominator&&d.sampledHostNs!=previousSampledHost){
                previousSampledHost=d.sampledHostNs;
                const auto ppm=(static_cast<double>(d.calibrationNumerator)/d.calibrationDenominator-1)*1e6;
                minPpm=std::min(minPpm,ppm);maxPpm=std::max(maxPpm,ppm);
                if(!valid){firstDone=d.samplesDone;firstInternal=d.deviceInternalNs;}
                lastDone=d.samplesDone;lastInternal=d.deviceInternalNs;++valid;
                std::cout<<"deviceClockSample elapsedMs="<<i*10<<" calibrationPpm="<<ppm
                    <<" calibrationInternalNs="<<d.calibrationInternalNs<<" calibrationExternalNs="<<d.calibrationExternalNs
                    <<" deviceInternalNs="<<d.deviceInternalNs<<" deviceAdjustedNs="<<d.deviceAdjustedNs
                    <<" samplesDone="<<d.samplesDone<<" delaySamples="<<d.delaySamples
                    <<" rendered="<<d.rendered<<" dropped="<<d.dropped<<std::endl;
            }
        }
    }
    const auto final=pipeline.Snapshot();pipeline.Stop();clock.Stop();
    std::cout<<"physicalSilentObservation validSnapshots="<<valid<<" calibrationMinPpm="<<minPpm<<" calibrationMaxPpm="<<maxPpm
        <<" samplesDoneDelta="<<lastDone-firstDone<<" internalElapsedNs="<<lastInternal-firstInternal
        <<" rendered="<<final.audioOutput.rendered<<" dropped="<<final.audioOutput.dropped<<std::endl;
    require(enabled&&valid>20&&lastDone>firstDone&&lastInternal>firstInternal,"real shared audio device exposes advancing clock and ringbuffer diagnostics");
    std::cout<<"Physical silent clock observation complete; only generated silence, no loopback capture or audible-quality verdict\n";
}
std::string utf8(const std::wstring& text){const int n=WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),nullptr,0,nullptr,nullptr);std::string out(n,0);WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),out.data(),n,nullptr,nullptr);return out;}
}
int wmain(int argc,wchar_t** argv){try{
    require(argc==2||(argc==3&&std::wstring(argv[2])==L"--device-clock"),"pass isolated GStreamer runtime root and optional --device-clock");const std::filesystem::path root(argv[1]);
    RuntimeConfig config;config.runtimeBinDirectory=utf8((root/L"bin").wstring());
    config.pluginPath=config.pluginSystemPath=utf8((root/L"lib/gstreamer-1.0").wstring());
    config.pluginScanner=utf8((root/L"libexec/gstreamer-1.0/gst-plugin-scanner.exe").wstring());
    config.registryPath=utf8((std::filesystem::temp_directory_path()/(L"nearcast-fidelity-"+std::to_wstring(GetCurrentProcessId())+L".bin")).wstring());
    require(ConfigureGStreamerRuntime(config),"matching isolated runtime bootstraps");
    if(argc==3){observePhysicalDeviceClock();return 0;}
    verifyClockTrial();verifyOracle();
    // Encode before activating the tracer: the corpus producer is not a
    // product input/output stage and must not pollute measured boundaries.
    const auto aac=encodedCorpus("aac"),alac=encodedCorpus("alac");
    const auto module=GetModuleHandleW(L"gstaudio-1.0-0.dll");require(module!=nullptr,"audio DLL is actually loaded before reporting provenance");
    wchar_t loaded[MAX_PATH]{};require(GetModuleFileNameW(module,loaded,MAX_PATH)!=0,"loaded audio library path resolves");
    std::cout<<"loadedAudioLibrary="<<utf8(loaded)<<std::endl;
    auto* tracer=GST_TRACER(g_object_new(fidelity_tracer_get_type(),nullptr));gst_object_ref_sink(tracer);gst_object_unref(tracer);
    verifyCorpus("pcm-48000",pcmCorpus(48000));verifyCorpus("pcm-44100",pcmCorpus(44100));
    verifyCorpus("aac-raw-48000",aac);verifyCorpus("alac-raw-48000",alac);
    std::cout<<"Product decoder/normalizer/mixer/sink-input tone fidelity passed; physical device and sender timing remain unqualified\n";
    return 0;
}catch(const std::exception& error){std::cerr<<"FAIL: "<<error.what()<<std::endl;return 1;}}
