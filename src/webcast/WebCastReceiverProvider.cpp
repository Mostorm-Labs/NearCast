#include "webcast/WebCastReceiverProvider.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
namespace nearcast::webcast {
using namespace nearcast::media;
using namespace nearcast::media::gstreamer::presentation;
namespace {
using Key=std::pair<std::string,std::uint64_t>;
std::uint64_t nowNs(){return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
bool sameFormat(const EncodedMediaDescriptor& a,const EncodedMediaDescriptor& b){return a.key.generation==b.key.generation&&a.width==b.width&&a.height==b.height&&a.codec==b.codec&&a.sampleRate==b.sampleRate&&a.channels==b.channels;}
}
struct WebCastReceiverProvider::Impl {
    struct Item {WebCastMediaFrame frame;bool end=false,reset=false;};
    struct Record {
        PeerKey peer;bool closed=false,videoGap=false,audioGap=false,sharing=true;
        std::uint64_t presentationGeneration=1;
        std::optional<nearcast::presentation::SessionKey> session;
        nearcast::presentation::ReceiverFence fence;
        std::optional<EncodedMediaDescriptor> video,audio;
        EncodedMediaDescriptor inputVideo,inputAudio;
        std::uint64_t videoGeneration=0,audioGeneration=0,endedVideo=0,endedAudio=0;
        std::deque<Item> items;
    };
    std::shared_ptr<Runtime> runtime;
    std::string sourceEndpoint;
    mutable std::mutex mutex;std::condition_variable wake,idle;
    std::map<Key,std::shared_ptr<Record>> records;
    Key previous;std::thread worker;bool stopped=false,busy=false;
    std::size_t bytes=0;std::uint64_t submitted=0,dropped=0,rejected=0;
    explicit Impl(std::shared_ptr<Runtime> r,std::string endpoint):runtime(std::move(r)),sourceEndpoint(std::move(endpoint)){
        if(!runtime)throw std::invalid_argument("WebCast requires an injected Unified runtime");
        worker=std::thread([this]{run();});
    }
    bool pending()const{for(const auto& r:records)if(r.second->closed||!r.second->items.empty())return true;return false;}
    void close(Record& r){r.closed=true;for(const auto& item:r.items)bytes-=item.frame.chunk.data.size();r.items.clear();wake.notify_one();}
    void process(Record& r,Item& item){
        {std::lock_guard<std::mutex> lock(mutex);if(r.closed)return;}
        if(item.reset){
            std::optional<nearcast::presentation::SessionKey> session;
            {std::lock_guard<std::mutex> lock(mutex);session=r.session;r.session.reset();}
            if(session)runtime->CloseReceiverSession(*session,r.fence);
            r.video.reset();r.audio.reset();r.inputVideo={};r.inputAudio={};
            r.endedVideo=r.endedAudio=0;++r.presentationGeneration;
            return;
        }
        auto& f=item.frame;const bool videoKind=f.descriptor.kind==EncodedMediaKind::Video;
        auto& opened=videoKind?r.video:r.audio;
        auto& input=videoKind?r.inputVideo:r.inputAudio;
        auto& generation=videoKind?r.videoGeneration:r.audioGeneration;
        auto& ended=videoKind?r.endedVideo:r.endedAudio;
        if(item.end){
            ended=std::max(ended,f.descriptor.key.generation);
            if(opened&&input.key.generation==f.descriptor.key.generation){runtime->CloseStream(*r.session,r.fence,opened->kind,opened->key);opened.reset();}
            return;
        }
        if(f.descriptor.key.generation<=ended)return;
        if(!r.session){
            r.fence={r.peer.generation,r.presentationGeneration,1};auto session=runtime->OpenReceiverSession({"webcast",sourceEndpoint,r.peer.id,r.peer.generation,""},r.fence);
            bool closed;{std::lock_guard<std::mutex> lock(mutex);closed=r.closed;if(!closed)r.session=session;}
            if(closed){if(session)runtime->CloseReceiverSession(*session,r.fence);return;}
            if(!session){std::lock_guard<std::mutex> lock(mutex);++rejected;return;}
        }
        if(!opened||!sameFormat(input,f.descriptor)){
            input=f.descriptor;++generation;f.descriptor.key={r.session->id,videoKind?1U:2U,generation};
            if(!runtime->OpenStream(*r.session,r.fence,f.descriptor)){std::lock_guard<std::mutex> lock(mutex);++rejected;return;}
            opened=f.descriptor;f.chunk.flags|=EncodedMediaChunkFlag::Discontinuity;
        }
        f.chunk.key=opened->key;
        const auto now=nowNs();const auto elapsed=now>=f.copiedHostNs?now-f.copiedHostNs:0;
        f.chunk.recoveredPlayoutAgeNs+=std::min(elapsed,UINT64_MAX-f.chunk.recoveredPlayoutAgeNs);
        const auto routed=runtime->Submit(*r.session,r.fence,opened->kind,f.chunk);
        std::lock_guard<std::mutex> lock(mutex);
        if(routed==HidUnifiedRouteStatus::Routed)++submitted;
        else if(routed!=HidUnifiedRouteStatus::AwaitingSafeKeyFrame)++rejected;
    }
    void run(){for(;;){
        std::shared_ptr<Record> record;Item item;bool closing=false;
        {std::unique_lock<std::mutex> lock(mutex);wake.wait(lock,[this]{return stopped||pending();});if(stopped&&records.empty())break;
            auto choose=[&](auto begin,auto end){for(auto i=begin;i!=end;++i)if(i->second->closed||!i->second->items.empty())return i;return records.end();};
            auto found=choose(records.upper_bound(previous),records.end());if(found==records.end())found=choose(records.begin(),records.upper_bound(previous));if(found==records.end())continue;
            previous=found->first;record=found->second;closing=record->closed;
            if(closing)records.erase(found);else{item=std::move(record->items.front());record->items.pop_front();bytes-=item.frame.chunk.data.size();}busy=true;
        }
        try{if(closing){if(record->session)runtime->CloseReceiverSession(*record->session,record->fence);}else process(*record,item);}
        catch(...){std::lock_guard<std::mutex> lock(mutex);++rejected;}
        {std::lock_guard<std::mutex> lock(mutex);busy=false;idle.notify_all();}
    }idle.notify_all();}
};
WebCastReceiverProvider::WebCastReceiverProvider(std::shared_ptr<Runtime> r,std::string endpoint):impl_(std::make_unique<Impl>(std::move(r),std::move(endpoint))){}
WebCastReceiverProvider::~WebCastReceiverProvider(){Stop();}
bool WebCastReceiverProvider::Open(const PeerKey& peer){
    auto& s=*impl_;std::lock_guard<std::mutex> lock(s.mutex);if(s.stopped||peer.id.empty()||!peer.generation||s.records.size()>=17)return false;
    auto record=std::make_shared<Impl::Record>();record->peer=peer;return s.records.emplace(Key{peer.id,peer.generation},std::move(record)).second;
}
bool WebCastReceiverProvider::Enqueue(const PeerKey& peer,WebCastMediaFrame frame){
    auto& s=*impl_;std::lock_guard<std::mutex> lock(s.mutex);auto i=s.records.find({peer.id,peer.generation});
    const auto& d=frame.descriptor;const auto& c=frame.chunk;
    const bool video=d.kind==EncodedMediaKind::Video;
    const bool contract=d.timingBasis==MediaTimingBasis::RecoveredSessionTime&&c.recoveredTimestampValid&&c.recoveredPlayoutAgeValid&&frame.copiedHostNs&&d.key.generation&&
        (video?(d.codec=="h264"&&d.transportFormat=="annexb"&&d.width&&d.height):(d.codec=="pcm"&&d.transportFormat=="s16le"&&d.sampleRate==48000&&d.channels==2));
    if(s.stopped||i==s.records.end()||i->second->closed||!i->second->sharing||!contract||c.data.empty()){++s.rejected;return false;}
    auto& record=*i->second;auto& gap=video?record.videoGap:record.audioGap;
    if(record.items.size()>=32||c.data.size()>16U*1024U*1024U-s.bytes){++s.dropped;gap=true;return false;}
    if(gap){frame.chunk.flags|=EncodedMediaChunkFlag::Discontinuity;gap=false;}
    s.bytes+=c.data.size();record.items.push_back({std::move(frame),false});s.wake.notify_one();return true;
}
void WebCastReceiverProvider::SetSharing(const PeerKey& peer,bool sharing){
    auto& s=*impl_;std::lock_guard<std::mutex> lock(s.mutex);auto i=s.records.find({peer.id,peer.generation});
    if(i==s.records.end()||i->second->closed||i->second->sharing==sharing)return;
    auto& r=*i->second;r.sharing=sharing;
    if(!sharing){for(const auto& item:r.items)s.bytes-=item.frame.chunk.data.size();r.items.clear();
        Impl::Item item;item.reset=true;r.items.push_back(std::move(item));r.videoGap=r.audioGap=true;s.wake.notify_one();}
}
void WebCastReceiverProvider::CloseTrack(const PeerKey& peer,EncodedMediaKind kind,std::uint64_t generation){
    auto& s=*impl_;std::lock_guard<std::mutex> lock(s.mutex);auto i=s.records.find({peer.id,peer.generation});if(i==s.records.end()||i->second->closed)return;
    if(i->second->items.size()>=36){s.close(*i->second);++s.rejected;return;}
    Impl::Item item;item.end=true;item.frame.descriptor.kind=kind;item.frame.descriptor.key.generation=generation;i->second->items.push_back(std::move(item));s.wake.notify_one();
}
void WebCastReceiverProvider::Close(const PeerKey& peer){auto& s=*impl_;std::lock_guard<std::mutex> lock(s.mutex);auto i=s.records.find({peer.id,peer.generation});if(i!=s.records.end())s.close(*i->second);}
std::optional<PeerKey> WebCastReceiverProvider::RetirePresentation(const nearcast::presentation::SessionKey& session){auto& s=*impl_;std::lock_guard<std::mutex> lock(s.mutex);for(auto& entry:s.records){auto& r=*entry.second;if(!r.closed&&r.session&&*r.session==session){s.close(r);return r.peer;}}return {};}
std::optional<nearcast::presentation::SessionKey> WebCastReceiverProvider::SessionForPeer(const PeerKey& peer)const {
    auto& s=*impl_;std::lock_guard<std::mutex> lock(s.mutex);auto i=s.records.find({peer.id,peer.generation});
    if(i==s.records.end()||i->second->closed||!i->second->session)return std::nullopt;return i->second->session;
}
bool WebCastReceiverProvider::OwnsPresentation(const nearcast::presentation::SessionKey& session)const {
    auto& s=*impl_;std::lock_guard<std::mutex> lock(s.mutex);
    for(const auto& entry:s.records)if(!entry.second->closed && entry.second->session && *entry.second->session==session)return true;
    return false;
}
bool WebCastReceiverProvider::WaitForIdle(unsigned ms){auto& s=*impl_;std::unique_lock<std::mutex> lock(s.mutex);return s.idle.wait_for(lock,std::chrono::milliseconds(ms),[&]{return !s.busy&&!s.pending();});}
void WebCastReceiverProvider::Stop(){auto& s=*impl_;{std::lock_guard<std::mutex> lock(s.mutex);s.stopped=true;for(auto& r:s.records)s.close(*r.second);}s.wake.notify_all();if(s.worker.joinable())s.worker.join();}
WebCastProviderSnapshot WebCastReceiverProvider::Snapshot()const{auto& s=*impl_;std::lock_guard<std::mutex> lock(s.mutex);return {s.records.size(),s.bytes,s.submitted,s.dropped,s.rejected};}
std::vector<PeerKey> WebCastReceiverProvider::PresentedPeers()const{
    auto& s=*impl_;std::vector<std::pair<PeerKey,nearcast::presentation::SessionKey>> candidates;
    {std::lock_guard<std::mutex> lock(s.mutex);for(const auto& entry:s.records){const auto& r=*entry.second;if(!r.closed&&r.session)candidates.emplace_back(r.peer,*r.session);}}
    // Do not call the shared runtime while holding the provider queue lock.
    const auto snapshot=s.runtime->Snapshot();std::vector<PeerKey> result;
    for(const auto& candidate:candidates)if(std::find(snapshot.presentedSessions.begin(),snapshot.presentedSessions.end(),candidate.second)!=snapshot.presentedSessions.end())result.push_back(candidate.first);
    return result;
}
}
