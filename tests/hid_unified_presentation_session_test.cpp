#include "media/gstreamer/presentation/HidUnifiedPresentationSession.h"

#include <cstdlib>
#include <iostream>

namespace {

using namespace nearcast::media::gstreamer::presentation;
using nearcast::media::EncodedMediaChunk;
using nearcast::media::EncodedMediaChunkFlag;
using nearcast::media::EncodedMediaDescriptor;
using nearcast::media::EncodedMediaKind;
using nearcast::presentation::PresentationClockSnapshot;
using nearcast::presentation::SessionKey;

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

EncodedMediaDescriptor videoDescriptor(std::uint64_t generation)
{
    EncodedMediaDescriptor descriptor;
    descriptor.key = {"hid-session", 0x1001, generation};
    descriptor.kind = EncodedMediaKind::Video;
    descriptor.codec = "h265";
    descriptor.transportFormat = "annexb";
    descriptor.alignment = "au";
    descriptor.frameRate = 30;
    return descriptor;
}

EncodedMediaDescriptor audioDescriptor(std::uint64_t generation)
{
    EncodedMediaDescriptor descriptor;
    descriptor.key = {"hid-session", 0x2001, generation};
    descriptor.kind = EncodedMediaKind::Audio;
    descriptor.codec = "aac";
    descriptor.transportFormat = "adts";
    descriptor.sampleRate = 48000;
    descriptor.channels = 2;
    return descriptor;
}

EncodedMediaChunk chunk(const EncodedMediaDescriptor& descriptor,
                        std::uint32_t sequence,
                        std::uint64_t sourceTimestampUs,
                        EncodedMediaChunkFlag flags)
{
    EncodedMediaChunk value;
    value.key = descriptor.key;
    value.seqId = sequence;
    value.cursor = sourceTimestampUs;
    value.sourceTimestampUs = sourceTimestampUs;
    value.sourceTimestampValid = true;
    value.flags = flags;
    value.data = descriptor.kind == EncodedMediaKind::Video
        ? nearcast::media::EncodedMediaBytes{0x00, 0x00, 0x01, 0x26, 0x01}
        : nearcast::media::EncodedMediaBytes{0xFF, 0xF1, 0x50, 0x80, 0x01, 0x3F, 0xFC, 0x00, 0x00};
    return value;
}

} // namespace

int main()
{
    require(ParsePresentationExecutionProfile("").value() ==
                PresentationExecutionProfile::LegacySplitSingleSession &&
                ParsePresentationExecutionProfile("legacy").value() ==
                    PresentationExecutionProfile::LegacySplitSingleSession &&
                ParsePresentationExecutionProfile("unified").value() ==
                    PresentationExecutionProfile::UnifiedPresentation &&
                !ParsePresentationExecutionProfile("future-profile").has_value(),
            "profile selection must be explicit, closed, and Legacy by default");

    HidUnifiedSessionModel model;
    const SessionKey generationOne{"hid-session", 1};
    require(model.Begin(generationOne,
                        PresentationExecutionProfile::UnifiedPresentation,
                        300),
            "the first Unified capacity-one generation must open");
    require(!model.Begin(generationOne,
                         PresentationExecutionProfile::LegacySplitSingleSession,
                         300),
            "one session generation must never have both Legacy and Unified owners");

    const auto video = videoDescriptor(7);
    const auto audio = audioDescriptor(9);
    require(model.OpenTrack(video) && model.OpenTrack(audio),
            "one encoded HID video and audio track must project into the logical session");

    const PresentationClockSnapshot clock{11, 5'000'000'000ULL};
    const auto unsafe = model.Route(
        EncodedMediaKind::Video,
        chunk(video, 1, 1'000'000, EncodedMediaChunkFlag::None),
        clock,
        5'000'000'000ULL);
    require(unsafe.status == HidUnifiedRouteStatus::AwaitingSafeKeyFrame,
            "Unified video must retain the safe-IDR recovery boundary");

    const auto firstVideo = model.Route(
        EncodedMediaKind::Video,
        chunk(video, 2, 1'033'333,
              EncodedMediaChunkFlag::KeyFrame | EncodedMediaChunkFlag::Config),
        clock,
        5'033'333'000ULL);
    require(firstVideo.status == HidUnifiedRouteStatus::Routed &&
                firstVideo.target.has_value() &&
                firstVideo.target->targetClockTimeNs == 5'300'000'000ULL,
            "the first safe video AU must receive exactly one 300 ms presentation lead");

    const auto firstAudio = model.Route(
        EncodedMediaKind::Audio,
        chunk(audio, 1, 1'033'333, EncodedMediaChunkFlag::None),
        clock,
        5'033'333'000ULL);
    require(firstAudio.status == HidUnifiedRouteStatus::Routed &&
                firstAudio.target.has_value() &&
                firstAudio.target->targetClockTimeNs == firstVideo.target->targetClockTimeNs,
            "audio and video must reconstruct the same absolute session target before independent base-time subtraction");

    const PresentationClockSnapshot resumedClock{11, 5'600'000'000ULL};
    const auto resumedAudio = model.Route(
        EncodedMediaKind::Audio,
        chunk(audio, 2, 1'633'333, EncodedMediaChunkFlag::None),
        resumedClock,
        5'633'333'000ULL);
    require(resumedAudio.status == HidUnifiedRouteStatus::Routed &&
                resumedAudio.recovery == HidUnifiedRecoveryDirective::NewSegment &&
                resumedAudio.target->discontinuity,
            "a seq+1 source-silence resume must rephase only the audio branch without a decoder reset");

    const auto restartedVideo = videoDescriptor(8);
    require(model.OpenTrack(restartedVideo), "a newer video track must replace its predecessor");
    const PresentationClockSnapshot replacementClock{11, 6'000'000'000ULL};
    const auto restartedDelta = model.Route(EncodedMediaKind::Video,
        chunk(restartedVideo, 1, 0, EncodedMediaChunkFlag::Discontinuity),
        replacementClock, 6'000'000'000ULL);
    require(restartedDelta.status == HidUnifiedRouteStatus::AwaitingSafeKeyFrame,
        "a restarted video track must still wait for a decodable keyframe");
    const PresentationClockSnapshot keyClock{11, 6'100'000'000ULL};
    const auto restartedKey = model.Route(EncodedMediaKind::Video,
        chunk(restartedVideo, 2, 33'333, EncodedMediaChunkFlag::KeyFrame),
        keyClock, 6'100'000'000ULL);
    require(restartedKey.status == HidUnifiedRouteStatus::Routed &&
        restartedKey.target && restartedKey.target->targetClockTimeNs == 6'400'000'000ULL &&
        restartedKey.target->discontinuity,
        "source-clock restart must not reuse the previous track's source origin, even when the discontinuity arrived on a dropped delta frame");
    const auto continuingAudio = model.Route(EncodedMediaKind::Audio,
        chunk(audio, 3, 1'654'666, EncodedMediaChunkFlag::None),
        keyClock, 5'654'666'000ULL);
    require(continuingAudio.status == HidUnifiedRouteStatus::Routed &&
        continuingAudio.target->targetClockTimeNs >= 5'921'000'000ULL &&
        continuingAudio.target->targetClockTimeNs <= 5'922'000'000ULL,
        "video-track restart must leave the existing audio phase untouched");
    require(model.CloseTrack(EncodedMediaKind::Video, restartedVideo.key),
        "the replacement video generation must close");
    const auto reopenedVideo = videoDescriptor(9);
    require(model.OpenTrack(reopenedVideo), "video can reopen after a track close");
    const auto reopenedKey = model.Route(EncodedMediaKind::Video,
        chunk(reopenedVideo, 1, 0, EncodedMediaChunkFlag::KeyFrame),
        {11, 7'000'000'000ULL}, 7'000'000'000ULL);
    require(reopenedKey.status == HidUnifiedRouteStatus::Routed && reopenedKey.target &&
        reopenedKey.target->targetClockTimeNs == 7'300'000'000ULL,
        "close/reopen with a new source origin must establish a live track anchor");
    require(model.CloseTrack(EncodedMediaKind::Audio, audio.key), "old audio track closes");
    const auto restartedAudio = audioDescriptor(10);
    require(model.OpenTrack(restartedAudio), "audio replacement opens independently");
    const auto newAudio = model.Route(EncodedMediaKind::Audio,
        chunk(restartedAudio, 1, 0, EncodedMediaChunkFlag::None),
        {11, 7'010'000'000ULL}, 7'010'000'000ULL);
    require(newAudio.target && newAudio.target->targetClockTimeNs == 7'310'000'000ULL,
        "a restarted audio track must not inherit its predecessor's sample timeline");

    HidUnifiedSessionModel lateAudioModel;
    require(lateAudioModel.Begin({"hid-session", 3}, PresentationExecutionProfile::UnifiedPresentation, 300) &&
        lateAudioModel.OpenTrack(video), "video-only session opens");
    require(lateAudioModel.Route(EncodedMediaKind::Video,
        chunk(video, 1, 47'000'000'000ULL, EncodedMediaChunkFlag::KeyFrame),
        {11, 8'000'000'000ULL}, 8'000'000'000ULL).target.has_value(), "old video clock established");
    require(lateAudioModel.OpenTrack(restartedVideo), "video source restarts before audio exists");
    const auto lateVideo = lateAudioModel.Route(EncodedMediaKind::Video,
        chunk(restartedVideo, 1, 0, EncodedMediaChunkFlag::KeyFrame),
        {11, 9'000'000'000ULL}, 9'000'000'000ULL);
    require(lateVideo.target && lateVideo.target->targetClockTimeNs == 9'300'000'000ULL,
        "restarted video has a live anchor");
    require(lateAudioModel.OpenTrack(audio), "first audio joins restarted source clock");
    const auto lateAudio = lateAudioModel.Route(EncodedMediaKind::Audio,
        chunk(audio, 1, 10'000, EncodedMediaChunkFlag::None),
        {11, 9'010'000'000ULL}, 9'010'000'000ULL);
    require(lateAudio.target && lateAudio.target->targetClockTimeNs == 9'310'000'000ULL,
        "a first audio track joining after video restart must inherit the new source origin");

    require(model.CloseTrack(EncodedMediaKind::Video, reopenedVideo.key),
            "the active video generation must close exactly once");
    const auto staleAfterClose = model.Route(
        EncodedMediaKind::Video,
        chunk(video, 3, 1'666'666, EncodedMediaChunkFlag::KeyFrame),
        resumedClock,
        5'666'666'000ULL);
    require(staleAfterClose.status == HidUnifiedRouteStatus::TrackNotOpen,
            "closed-generation callbacks must not mutate the active session");

    model.End(1);
    require(model.Begin(SessionKey{"hid-session", 2},
                        PresentationExecutionProfile::UnifiedPresentation,
                        300) &&
                !model.Snapshot().videoTrackOpen && !model.Snapshot().audioTrackOpen,
            "reconnect must create a clean logical generation without stale tracks");

    std::cout << "Unified HID capacity-one session model tests passed\n";
    return 0;
}
