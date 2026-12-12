#include "airplay/AirPlayReceiverProvider.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
namespace nearcast::airplay {
using namespace nearcast::media;
using namespace nearcast::media::gstreamer::presentation;
std::optional<EncodedMediaDescriptor> AirPlayAudioDescriptor(const ProtocolAudioFormat& f) {
    // Same supported negotiated formats/config as UxPlay audio_renderer.c;
    // the protocol core currently supports 44.1 kHz stereo only.
    if (f.sampleRate != 44100) return {};
    EncodedMediaDescriptor d; d.kind=EncodedMediaKind::Audio; d.sampleRate=f.sampleRate; d.channels=2;
    d.timingBasis=MediaTimingBasis::RecoveredLocalNtp; d.source="airplay"; d.samplesPerFrame=f.samplesPerFrame;
    switch(f.compressionType) {
    case 1: d.codec="pcm"; d.transportFormat="s16le"; break;
    case 2:
        if (f.samplesPerFrame != 352) return {};
        d.codec="alac"; d.transportFormat="raw";
        d.codecData={0,0,0,0x24,0x61,0x6c,0x61,0x63,0,0,0,0,0,0,1,0x60,
            0,0x10,0x28,0x0a,0x0e,2,0,0xff,0,0,0,0,0,0,0,0,0,0,0xac,0x44}; break;
    case 4:
        if (f.samplesPerFrame != 1024) return {};
        d.codec="aac"; d.transportFormat="adts"; break;
    case 8:
        if (f.samplesPerFrame != 480) return {};
        d.codec="aac"; d.transportFormat="raw"; d.codecData={0xf8,0xe8,0x50,0}; break;
    default: return {};
    }
    return d;
}
namespace {
using Key=std::pair<uint64_t,uint64_t>;
bool sameFormat(const EncodedMediaDescriptor& a,const EncodedMediaDescriptor& b) {
    return a.codec==b.codec && a.transportFormat==b.transportFormat && a.codecData==b.codecData &&
        a.sampleRate==b.sampleRate && a.channels==b.channels && a.samplesPerFrame==b.samplesPerFrame &&
        a.width==b.width && a.height==b.height;
}
EncodedMediaChunkFlag nalFlags(const EncodedMediaBytes& b,bool hevc) {
    auto flags=EncodedMediaChunkFlag::EndOfFrame;
    for(size_t i=0;i+4<b.size();++i) {
        size_t n=0;
        if(b[i]==0 && b[i+1]==0 && b[i+2]==1) n=i+3;
        else if(b[i]==0 && b[i+1]==0 && b[i+2]==0 && b[i+3]==1) n=i+4;
        if(!n || n>=b.size()) continue;
        unsigned type=hevc ? ((b[n]>>1)&63) : (b[n]&31);
        if(hevc ? (type>=16 && type<=21) : type==5) flags|=EncodedMediaChunkFlag::KeyFrame;
        if(hevc ? (type>=32 && type<=34) : (type==7 || type==8)) flags|=EncodedMediaChunkFlag::Config;
        i=n;
    }
    return flags;
}
EncodedMediaBytes parameterSets(const EncodedMediaBytes& b,bool hevc) {
    std::vector<std::pair<size_t,size_t>> starts;
    for(size_t i=0;i+3<b.size();++i) {
        if(b[i] || b[i+1]) continue;
        if(b[i+2]==1) { starts.emplace_back(i,i+3);i+=2; }
        else if(i+4<b.size() && !b[i+2] && b[i+3]==1) { starts.emplace_back(i,i+4);i+=3; }
    }
    EncodedMediaBytes result;
    for(size_t i=0;i<starts.size();++i) {
        const auto payload=starts[i].second; if(payload>=b.size()) continue;
        const auto type=hevc?((b[payload]>>1)&63):(b[payload]&31);
        if(hevc?(type>=32 && type<=34):(type==7 || type==8)) {
            const auto end=i+1<starts.size()?starts[i+1].first:b.size();
            if(end-starts[i].first>64U*1024U-result.size()) return {};
            result.insert(result.end(),b.begin()+starts[i].first,b.begin()+end);
        }
    }
    return result;
}
}
struct AirPlayReceiverProvider::Impl {
    struct Frame { EncodedMediaDescriptor descriptor; EncodedMediaChunk chunk; };
    struct Record {
        ProtocolSession input;
        bool published{},closed{};
        std::optional<nearcast::presentation::SessionKey> session;
        nearcast::presentation::ReceiverFence fence;
        std::optional<double> pendingAudioGain;
        EncodedMediaDescriptor inputVideo,inputAudio;
        std::optional<EncodedMediaDescriptor> openedVideo,openedAudio;
        uint64_t videoGeneration{},audioGeneration{};
        bool videoDiscontinuity{},audioDiscontinuity{};
        EncodedMediaBytes config;
        std::string configCodec;
        std::deque<Frame> frames;
    };
    std::shared_ptr<Runtime> runtime;
    ProtocolObserver* observer;
    size_t maxBuffers,maxBytes,bytes{};
    mutable std::mutex mutex;
    std::condition_variable wake,idle;
    std::map<Key,std::shared_ptr<Record>> records;
    std::thread worker;
    bool stop{},busy{};
    Key previous{};
    uint64_t accepted{},submitted{},dropped{},rejected{};
    Impl(std::shared_ptr<Runtime> r,ProtocolObserver* o,size_t buffers,size_t capacity)
        :runtime(std::move(r)),observer(o),maxBuffers(std::max(size_t{1},buffers)),maxBytes(std::max(size_t{1},capacity)) {
        if(!runtime) throw std::invalid_argument("AirPlay provider requires an injected Unified runtime");
        worker=std::thread([this]{run();});
    }
    static bool hasWork(const Record& r) {
        return r.closed || (r.published && (!r.frames.empty() || (r.session && r.pendingAudioGain)));
    }
    bool pending() const {
        for(const auto& e:records) if(hasWork(*e.second)) return true;
        return false;
    }
    void enqueue(const ProtocolSession& s,EncodedMediaDescriptor d,const ProtocolMediaUnit& u) {
        std::lock_guard<std::mutex> lock(mutex);
        auto found=records.find({s.id,s.generation});
        if(stop || found==records.end() || found->second->closed ||
            (d.kind==EncodedMediaKind::Audio && !u.recoveredTimeValid) || !u.data || !u.size) { ++rejected; return; }
        auto& r=*found->second;
        if(u.size>maxBytes || bytes>maxBytes-u.size || r.frames.size()>=maxBuffers) {
            ++dropped;
            (d.kind==EncodedMediaKind::Video?r.videoDiscontinuity:r.audioDiscontinuity)=true;
            return;
        }
        auto& old=d.kind==EncodedMediaKind::Video?r.inputVideo:r.inputAudio;
        auto& gen=d.kind==EncodedMediaKind::Video?r.videoGeneration:r.audioGeneration;
        if(!gen || !sameFormat(old,d)) { ++gen; old=d; }
        Frame f; f.descriptor=std::move(d); f.descriptor.key={"airplay:"+std::to_string(s.id),
            f.descriptor.kind==EncodedMediaKind::Video?1U:2U,gen};
        f.chunk.key=f.descriptor.key; f.chunk.seqId=u.sequence;
        f.chunk.recoveredTimestampNs=u.recoveredLocalNtpNs; f.chunk.recoveredTimestampValid=u.recoveredTimeValid;
        f.chunk.data.assign(u.data,u.data+u.size);
        auto& discontinuity=f.descriptor.kind==EncodedMediaKind::Video?r.videoDiscontinuity:r.audioDiscontinuity;
        if(f.descriptor.kind==EncodedMediaKind::Video) f.chunk.flags=nalFlags(f.chunk.data,f.descriptor.codec=="h265");
        if(discontinuity) { f.chunk.flags|=EncodedMediaChunkFlag::Discontinuity; discontinuity=false; }
        bytes+=u.size; r.frames.push_back(std::move(f)); wake.notify_one();
    }
    void run() {
        for(;;) {
            std::shared_ptr<Record> record;
            std::optional<Frame> frame;
            std::optional<double> gain;
            bool closing=false;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock,[this]{return stop || pending();});
                if(stop && records.empty()) break;
                auto choose=[&](auto begin,auto end) {
                    for(auto i=begin;i!=end;++i) if(hasWork(*i->second)) return i;
                    return records.end();
                };
                auto found=choose(records.upper_bound(previous),records.end());
                if(found==records.end()) found=choose(records.begin(),records.upper_bound(previous));
                if(found==records.end()) continue;
                previous=found->first; record=found->second; closing=record->closed;
                if(closing) {
                    records.erase(found);
                } else {
                    if(record->session) gain=std::exchange(record->pendingAudioGain,std::nullopt);
                    if(!record->frames.empty()) {
                        frame=std::move(record->frames.front());
                        record->frames.pop_front();
                        bytes-=frame->chunk.data.size();
                    }
                }
                busy=true;
            }
            if(closing) {
                if(record->session) runtime->CloseReceiverSession(*record->session,record->fence);
            } else {
                try {
                    if(gain) runtime->SetSourceAudioGain(*record->session,record->fence,*gain);
                    if(frame) process(*record,*frame);
                }
                catch(...) { std::lock_guard<std::mutex> lock(mutex); ++rejected; }
            }
            { std::lock_guard<std::mutex> lock(mutex); busy=false; idle.notify_all(); }
        }
        idle.notify_all();
    }
    void process(Record& r,Frame& f) {
        { std::lock_guard<std::mutex> lock(mutex); if(r.closed) return; }
        if(f.descriptor.kind==EncodedMediaKind::Video) {
            if(r.configCodec!=f.descriptor.codec) { r.config.clear();r.configCodec=f.descriptor.codec; }
            const auto config=parameterSets(f.chunk.data,f.descriptor.codec=="h265");
            if(!config.empty()) r.config=config;
            // The initial config/IDR may precede a valid NTP observation.
            // Retain only bounded parameter sets; never guess a render time.
            if(!f.chunk.recoveredTimestampValid) return;
        }
        if(!r.session) {
            r.fence={r.input.generation,1,1};
            const auto openedSession=runtime->OpenReceiverSession({"airplay","airplay-service","airplay:"+std::to_string(r.input.id),
                r.input.generation,""},r.fence);
            bool closing;
            std::optional<double> initialGain;
            { std::lock_guard<std::mutex> lock(mutex);closing=r.closed;
              if(!closing && openedSession) {
                  r.session=openedSession;
                  initialGain=std::exchange(r.pendingAudioGain,std::nullopt);
              }
              if(!openedSession) ++rejected; }
            if(closing) { if(openedSession) runtime->CloseReceiverSession(*openedSession,r.fence);return; }
            if(!openedSession) return;
            if(initialGain) runtime->SetSourceAudioGain(*openedSession,r.fence,*initialGain);
        }
        f.descriptor.key.sessionId=r.session->id; f.chunk.key=f.descriptor.key;
        auto& opened=f.descriptor.kind==EncodedMediaKind::Video?r.openedVideo:r.openedAudio;
        if(!opened || opened->key.generation!=f.descriptor.key.generation) {
            if(!runtime->OpenStream(*r.session,r.fence,f.descriptor)) { std::lock_guard<std::mutex> lock(mutex); ++rejected; return; }
            opened=f.descriptor;
        }
        if(f.descriptor.kind==EncodedMediaKind::Video) {
            const bool key=hasFlag(f.chunk.flags,EncodedMediaChunkFlag::KeyFrame);
            if(hasFlag(f.chunk.flags,EncodedMediaChunkFlag::Config) && !key) {
                return;
            }
            if(key && !r.config.empty()) f.chunk.data.insert(f.chunk.data.begin(),r.config.begin(),r.config.end());
        }
        const auto status=runtime->Submit(*r.session,r.fence,f.descriptor.kind,f.chunk);
        std::lock_guard<std::mutex> lock(mutex);
        if(status==HidUnifiedRouteStatus::Routed) ++submitted;
        else if(status!=HidUnifiedRouteStatus::AwaitingSafeKeyFrame) ++rejected;
    }
};
AirPlayReceiverProvider::AirPlayReceiverProvider(std::shared_ptr<Runtime> r,ProtocolObserver* o,size_t n,size_t b)
    :impl_(std::make_unique<Impl>(std::move(r),o,n,b)) {}
AirPlayReceiverProvider::~AirPlayReceiverProvider(){Stop();}
bool AirPlayReceiverProvider::admit(const ProtocolSession& s) noexcept {
    try {
        auto r=std::make_shared<Impl::Record>(); r->input=s;
        { std::lock_guard<std::mutex> lock(impl_->mutex);
          if(impl_->stop || impl_->records.size()>=16 || !s.id || !s.generation ||
             !impl_->records.emplace(Key{s.id,s.generation},r).second) return false; }
        if(impl_->observer && !impl_->observer->admit(s)) {
            std::lock_guard<std::mutex> lock(impl_->mutex);impl_->records.erase({s.id,s.generation});return false;
        }
        { std::lock_guard<std::mutex> lock(impl_->mutex); r->published=true; ++impl_->accepted; }
        impl_->wake.notify_one(); return true;
    } catch(...) { return false; }
}
void AirPlayReceiverProvider::closed(const ProtocolSession& s) noexcept {
    { std::lock_guard<std::mutex> lock(impl_->mutex); auto i=impl_->records.find({s.id,s.generation});
      if(i!=impl_->records.end()) { i->second->closed=true;
        for(auto& f:i->second->frames) impl_->bytes-=f.chunk.data.size(); i->second->frames.clear(); } }
    impl_->wake.notify_one(); if(impl_->observer) impl_->observer->closed(s);
}
void AirPlayReceiverProvider::audioVolumeChanged(const ProtocolSession& s,float decibels) noexcept {
    if(!std::isfinite(decibels)) return;
    const double gain=decibels<=-144.0f ? 0.0 : std::pow(10.0,std::min(decibels,0.0f)/20.0);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        const auto i=impl_->records.find({s.id,s.generation});
        if(impl_->stop || i==impl_->records.end() || i->second->closed) return;
        i->second->pendingAudioGain=gain;
    }
    impl_->wake.notify_one();
}
void AirPlayReceiverProvider::onAudio(const ProtocolSession& s,const ProtocolAudioFormat& f,const ProtocolMediaUnit& u) noexcept {
    try { auto d=AirPlayAudioDescriptor(f); if(d) impl_->enqueue(s,std::move(*d),u);
          else { std::lock_guard<std::mutex> lock(impl_->mutex); ++impl_->rejected; } }
    catch(...) { std::lock_guard<std::mutex> lock(impl_->mutex);++impl_->rejected; }
}
void AirPlayReceiverProvider::onVideo(const ProtocolSession& s,const ProtocolVideoFormat& f,const ProtocolMediaUnit& u) noexcept {
    try {
        if(f.codec==ProtocolVideoFormat::Codec::Unknown) {
            std::lock_guard<std::mutex> lock(impl_->mutex);++impl_->rejected;return;
        }
        EncodedMediaDescriptor d; d.codec=f.codec==ProtocolVideoFormat::Codec::H265?"h265":"h264";
        d.transportFormat="annexb"; d.alignment="au"; d.source="airplay"; d.timingBasis=MediaTimingBasis::RecoveredLocalNtp;
        if(f.sizeValid && std::isfinite(f.sourceWidth) && std::isfinite(f.sourceHeight) &&
            f.sourceWidth>=1 && f.sourceWidth<=16384 && f.sourceHeight>=1 && f.sourceHeight<=16384) {
            d.width=static_cast<uint32_t>(f.sourceWidth); d.height=static_cast<uint32_t>(f.sourceHeight);
        }
        impl_->enqueue(s,std::move(d),u);
    } catch(...) { std::lock_guard<std::mutex> lock(impl_->mutex);++impl_->rejected; }
}
void AirPlayReceiverProvider::discontinuity(const ProtocolSession& s,const char* kind,int reason) noexcept {
    { std::lock_guard<std::mutex> lock(impl_->mutex); auto i=impl_->records.find({s.id,s.generation});
      if(i!=impl_->records.end()) {
        const std::string_view event=kind?kind:"";
        if(event.substr(0,6)!="video-") i->second->audioDiscontinuity=true;
        if(event.substr(0,6)!="audio-") i->second->videoDiscontinuity=true;
        for(auto it=i->second->frames.begin();it!=i->second->frames.end();) {
            const bool affected=it->descriptor.kind==EncodedMediaKind::Audio?
                event.substr(0,6)!="video-":event.substr(0,6)!="audio-";
            if(affected) {impl_->bytes-=it->chunk.data.size();it=i->second->frames.erase(it);} else ++it;
        }
      } }
    if(impl_->observer) impl_->observer->discontinuity(s,kind,reason);
}
void AirPlayReceiverProvider::passwordRequired(const ProtocolPasswordChallenge& c) noexcept { if(impl_->observer) impl_->observer->passwordRequired(c); }
void AirPlayReceiverProvider::passwordDismissed(uint64_t a,uint64_t b) noexcept { if(impl_->observer) impl_->observer->passwordDismissed(a,b); }
void AirPlayReceiverProvider::authenticationChanged(const ProtocolAuthenticationEvent& e) noexcept {if(impl_->observer)impl_->observer->authenticationChanged(e);}
void AirPlayReceiverProvider::diagnostic(int l,const char* t) noexcept { if(impl_->observer) impl_->observer->diagnostic(l,t); }
void AirPlayReceiverProvider::controlDiagnostic(const ProtocolControlDiagnostic& d) noexcept { if(impl_->observer) impl_->observer->controlDiagnostic(d); }
bool AirPlayReceiverProvider::WaitForIdle(unsigned ms) { std::unique_lock<std::mutex> lock(impl_->mutex);
    return impl_->idle.wait_for(lock,std::chrono::milliseconds(ms),[this]{return !impl_->busy && !impl_->pending();}); }
std::optional<ProtocolSession> AirPlayReceiverProvider::RetirePresentation(const nearcast::presentation::SessionKey& session) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for(auto& entry:impl_->records) {
        auto& r=*entry.second;
        if(r.closed || !r.session || *r.session!=session) continue;
        const auto target=r.input;
        r.closed=true;
        for(const auto& frame:r.frames) impl_->bytes-=frame.chunk.data.size();
        r.frames.clear();impl_->wake.notify_one();
        return target;
    }
    return {};
}
bool ApplyAirPlayPresentationRetention(const nearcast::presentation::RetentionRequest& request,
    AirPlayReceiverProvider& provider,AirPlayProtocolService& service) {
    if(request.action!=nearcast::presentation::RetentionAction::Disconnect) return false;
    const auto target=provider.RetirePresentation(request.session);
    return target && service.requestDisconnect(target->id,target->generation);
}
bool AirPlayReceiverProvider::OwnsPresentation(const nearcast::presentation::SessionKey& session) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for(const auto& entry:impl_->records)if(!entry.second->closed && entry.second->session && *entry.second->session==session)return true;
    return false;
}
std::vector<ProtocolSession> AirPlayReceiverProvider::PresentedSessions()const {
    const auto presented=impl_->runtime->Snapshot().presentedSessions;
    std::vector<ProtocolSession> result;std::lock_guard<std::mutex> lock(impl_->mutex);
    for(const auto& entry:impl_->records){const auto& r=*entry.second;
        if(!r.closed&&r.session&&std::find(presented.begin(),presented.end(),*r.session)!=presented.end())result.push_back(r.input);
    }
    return result;
}
void AirPlayReceiverProvider::Stop() {
    { std::lock_guard<std::mutex> lock(impl_->mutex); impl_->stop=true;
      for(auto& r:impl_->records) { r.second->closed=true; r.second->frames.clear(); } impl_->bytes=0; }
    impl_->wake.notify_all(); if(impl_->worker.joinable()) impl_->worker.join();
}
AirPlayProviderSnapshot AirPlayReceiverProvider::Snapshot() const {
    std::lock_guard<std::mutex> lock(impl_->mutex); size_t n=0; for(const auto& r:impl_->records) n+=r.second->frames.size();
    return {impl_->records.size(),n,impl_->bytes,impl_->accepted,impl_->submitted,impl_->dropped,impl_->rejected};
}
}
