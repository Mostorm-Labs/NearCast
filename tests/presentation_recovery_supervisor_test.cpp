#include "media/gstreamer/presentation/PresentationRecoverySupervisor.h"

#include <cstdlib>
#include <iostream>

namespace {

using namespace nearcast::media::gstreamer::presentation;

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void verifyClassification()
{
    require(ClassifyPresentationFailure({FailureSource::BranchParser,
                                         nearcast::presentation::MediaKind::Video})
                .scope == FailureScope::SessionVideo,
            "video parser failures must remain branch-local");
    require(ClassifyPresentationFailure({FailureSource::BranchDecoder,
                                         nearcast::presentation::MediaKind::Audio})
                .scope == FailureScope::SessionAudio,
            "audio decoder failures must remain branch-local");
    require(ClassifyPresentationFailure({FailureSource::VideoCompositor})
                .scope == FailureScope::SharedVideo,
            "compositor failures belong to shared video");
    auto invalidEndpoint = FailureObservation{FailureSource::DefaultAudioEndpoint};
    require(ClassifyPresentationFailure(invalidEndpoint).scope == FailureScope::None,
            "an unchanged default-endpoint hint must not authorize recovery");
    invalidEndpoint.endpointInvalid = true;
    require(ClassifyPresentationFailure(invalidEndpoint)
                .scope == FailureScope::SharedAudio,
            "default endpoint failures belong to shared audio");

    const auto eos = ClassifyPresentationFailure(
        {FailureSource::BranchEndOfStream, nearcast::presentation::MediaKind::Video});
    require(eos.action == FailureAction::DetachBranch &&
                eos.scope == FailureScope::SessionVideo,
            "branch EOS must detach only that branch");
    require(ClassifyPresentationFailure({FailureSource::LatencyMessage})
                .action == FailureAction::RecalculateLatency,
            "LATENCY must remain a local recalculation");
    require(ClassifyPresentationFailure({FailureSource::ClockLost})
                .scope == FailureScope::None,
            "an ordinary CLOCK_LOST observation must not escalate globally");
    auto commonClock = FailureObservation{FailureSource::ClockLost};
    commonClock.commonClockInvalid = true;
    require(ClassifyPresentationFailure(commonClock).scope ==
                FailureScope::PresentationClock,
            "only evidence of common clock invalidity may authorize global recovery");

    require(ClassifyGStreamerBusMessage(
                "nearcast-session-video-bin-7-h265parse", nearcast::presentation::MediaKind::Video,
                PresentationBusMessageKind::Error).scope == FailureScope::SessionVideo,
            "a branch parser bus error must resolve to its session-video owner");
    require(ClassifyGStreamerBusMessage(
                "d3d11compositor0", nearcast::presentation::MediaKind::Video,
                PresentationBusMessageKind::Error).scope == FailureScope::SharedVideo,
            "a compositor bus error must resolve to shared video");
    require(ClassifyGStreamerBusMessage(
                "wasapi2sink0", nearcast::presentation::MediaKind::Audio,
                PresentationBusMessageKind::Error).scope == FailureScope::SharedAudio,
            "a WASAPI bus error must resolve to shared audio");
    require(ClassifyGStreamerBusMessage(
                "nearcast-session-audio-bin-4", nearcast::presentation::MediaKind::Audio,
                PresentationBusMessageKind::EndOfStream).action ==
                FailureAction::DetachBranch,
            "a branch EOS bus message must resolve to exact-branch detach");
}

void verifyBudgetAndFences()
{
    PresentationRecoverySupervisor supervisor;
    RecoveryFence fence;
    fence.lifecycleGeneration = 7;
    fence.presentationClockEpoch = 11;
    fence.pipelineEpoch = 13;
    fence.branchGeneration = 17;
    fence.sessionGeneration = 19;
    fence.trackGeneration = 23;
    fence.slotBindingGeneration = 29;

    for (std::uint32_t attempt = 1; attempt <= 3; ++attempt) {
        const auto authorization = supervisor.Authorize(
            FailureScope::SessionVideo, "session-a/video", fence);
        require(authorization.authorized && authorization.attempt == attempt,
                "an episode must authorize exactly three ordered attempts");
        require(!supervisor.Authorize(FailureScope::SessionVideo,
                                      "session-a/video", fence).authorized,
                "the same scope must be non-reentrant");
        supervisor.Complete(authorization.token, false, fence);
    }
    require(!supervisor.Authorize(FailureScope::SessionVideo,
                                  "session-a/video", fence).authorized,
            "the fourth attempt must be exhausted and quarantined");

    supervisor.MarkHealthy(FailureScope::SessionVideo, "session-a/video", fence);
    require(!supervisor.Authorize(FailureScope::SessionVideo,
                                  "session-a/video", fence).authorized,
            "an exhausted episode must not reset on unrecovered old output");

    const auto first = supervisor.Authorize(
        FailureScope::SessionVideo, "healthy-session/video", fence);
    require(first.authorized, "healthy recovery fixture must authorize");
    supervisor.Complete(first.token, true, fence);
    supervisor.MarkHealthy(FailureScope::SessionVideo, "healthy-session/video", fence);
    const auto second = supervisor.Authorize(
        FailureScope::SessionVideo, "healthy-session/video", fence);
    require(second.authorized && second.attempt == 2,
            "old-generation output must not reset a completed recovery budget");
    auto recoveredFence = fence;
    ++recoveredFence.branchGeneration;
    supervisor.Complete(second.token, true, fence);
    supervisor.MarkHealthy(FailureScope::SessionVideo,
                           "healthy-session/video", recoveredFence);
    const auto reset = supervisor.Authorize(
        FailureScope::SessionVideo, "healthy-session/video", recoveredFence);
    require(reset.authorized && reset.attempt == 1,
            "verified recovered-generation output must start a new episode");

    auto stale = recoveredFence;
    ++stale.branchGeneration;
    supervisor.Complete(reset.token, true, stale);
    const auto events = supervisor.Events();
    require(!events.empty() && events.back().phase == RecoveryPhase::StaleEventDropped,
            "completion against a changed fence must be diagnostic-only");

    supervisor.InvalidateLifecycle(8);
    require(!supervisor.Authorize(FailureScope::SharedVideo, "video", fence).authorized,
            "a stopped lifecycle must reject old-generation callbacks");
}

} // namespace

int main()
{
    verifyClassification();
    verifyBudgetAndFences();
    std::cout << "presentation recovery supervisor tests passed\n";
    return 0;
}
