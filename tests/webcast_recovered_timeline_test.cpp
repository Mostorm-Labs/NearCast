#include "media/gstreamer/presentation/HidUnifiedPresentationSession.h"
#include <iostream>
#include <stdexcept>
using namespace nearcast::media;
using namespace nearcast::media::gstreamer::presentation;
static void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
int main(){try{
    HidUnifiedSessionModel model;check(model.Begin({"webcast:a",1},PresentationExecutionProfile::UnifiedPresentation,300),"begin WebCast model");
    EncodedMediaDescriptor video;video.key={"webcast:a",1,1};video.codec="h264";video.transportFormat="annexb";video.frameRate=30;
    video.timingBasis=MediaTimingBasis::RecoveredSessionTime;check(model.OpenTrack(video),"explicit WebRTC video contract");
    EncodedMediaChunk chunk;chunk.key=video.key;chunk.flags=EncodedMediaChunkFlag::KeyFrame;chunk.data={0,0,0,1,0x65,1};
    chunk.recoveredTimestampNs=1'000'000'123;chunk.recoveredTimestampValid=true;chunk.recoveredPlayoutAgeNs=200'000'000;chunk.recoveredPlayoutAgeValid=true;
    auto first=model.Route(EncodedMediaKind::Video,chunk,{1,5'000'000'000ULL},1);
    check(first.target&&first.target->targetClockTimeNs==5'100'000'000ULL,"recovered session time routes without HID cursor and does not add a second full jitter budget");
    auto audio=video;audio.key.streamId=2;audio.kind=EncodedMediaKind::Audio;audio.codec="pcm";audio.transportFormat="s16le";audio.sampleRate=48000;audio.channels=2;
    check(model.OpenTrack(audio),"explicit decoded Opus PCM contract");
    auto pcm=chunk;pcm.key=audio.key;pcm.flags=EncodedMediaChunkFlag::None;pcm.recoveredTimestampNs+=20'000'321;pcm.data.assign(960*2*2,1);
    auto sound=model.Route(EncodedMediaKind::Audio,pcm,{1,5'020'000'000ULL},2);
    check(sound.target&&sound.target->targetClockTimeNs==5'120'000'321ULL&&sound.target->durationNs==20'000'000,"audio shares helper timeline origin and exact PCM duration");
    chunk.recoveredTimestampNs+=33'333'333;chunk.flags=EncodedMediaChunkFlag::None;
    auto next=model.Route(EncodedMediaKind::Video,chunk,{1,5'033'333'333ULL},3);
    check(next.target&&next.target->targetClockTimeNs==5'133'333'333ULL,"helper recovered nanosecond delta preserved");
    pcm.recoveredPlayoutAgeValid=false;check(!model.Route(EncodedMediaKind::Audio,pcm,{1,6'000'000'000ULL},4).target,"missing helper age is unavailable, not guessed");
    pcm.recoveredPlayoutAgeValid=true;pcm.recoveredPlayoutAgeNs=250'000'000;pcm.recoveredTimestampNs+=4'000'000'000ULL;pcm.flags=EncodedMediaChunkFlag::Discontinuity;
    auto resumed=model.Route(EncodedMediaKind::Audio,pcm,{1,8'000'000'000ULL},5);
    check(resumed.target&&resumed.target->targetClockTimeNs==8'050'000'000ULL&&resumed.target->discontinuity,"track-local recovery accounts for elapsed helper time without changing shared clock");
    chunk.recoveredTimestampNs+=33'333'333;
    auto survivor=model.Route(EncodedMediaKind::Video,chunk,{1,5'066'666'666ULL},6);
    check(survivor.target&&survivor.target->targetClockTimeNs==5'166'666'666ULL,"audio reanchor does not reset video origin");
    std::cout<<"WebCast recovered timeline, elapsed budget and A/V mapping passed\n";
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
