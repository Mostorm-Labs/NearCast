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

    require(model.CloseTrack(EncodedMediaKind::Video, video.key),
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
