#include "media/gstreamer/HidGstSessionClock.h"
#include "media/gstreamer/HidGstSplitPolicy.h"

#include <cstdlib>
#include <iostream>

namespace {

using nearcast::media::gstreamer::HidGstSessionClock;
using nearcast::media::gstreamer::hidGstAudioSampleTargetNs;
using nearcast::media::gstreamer::hidGstAudioPlayedSamples;
using nearcast::media::gstreamer::hidGstAudioSubmissionNeedsReanchor;
using nearcast::media::gstreamer::hidGstAudioTimelineNeedsReanchor;
using nearcast::media::gstreamer::hidGstBranchQueueWouldBlock;
using nearcast::media::gstreamer::hidGstVideoThrottleTimeNs;

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void testSharedAbsoluteTargetAcrossIndependentBaseTimes()
{
    HidGstSessionClock clock(300);
    constexpr std::uint64_t nowNs = 8'000'000'000ULL;
    const auto videoTarget = clock.absoluteTargetNs(1'000'000ULL, nowNs);
    const auto audioTarget = clock.absoluteTargetNs(1'020'000ULL, nowNs);
    require(videoTarget == nowNs + 300'000'000ULL,
            "session clock must apply the configured 300 ms lead once");
    require(audioTarget - videoTarget == 20'000'000ULL,
            "session clock must preserve the device A/V sampling delta");

    constexpr std::uint64_t videoBaseNs = 7'000'000'000ULL;
    constexpr std::uint64_t audioBaseNs = 7'500'000'000ULL;
    const auto videoPts = HidGstSessionClock::branchPtsNs(videoTarget, videoBaseNs);
    const auto audioPts = HidGstSessionClock::branchPtsNs(audioTarget, audioBaseNs);
    require(videoPts + videoBaseNs == videoTarget,
            "video PTS must recover the common absolute target");
    require(audioPts + audioBaseNs == audioTarget,
            "audio PTS must recover the common absolute target");

    clock.reset(300, 2);
    require(clock.absoluteTargetNs(1'030'000ULL, nowNs, 1) ==
                HidGstSessionClock::kNoTime,
            "an old session serial must not establish the replacement anchor");
    require(clock.absoluteTargetNs(5'000'000ULL, nowNs, 2) ==
                nowNs + 300'000'000ULL,
            "the replacement session must establish its own anchor");
}

void testClockJumpAndPresentationPolicy()
{
    HidGstSessionClock clock;
    require(!clock.fatalRegression(1'000'000ULL, 999'000ULL),
            "small timestamp regression must remain clampable");
    require(clock.fatalRegression(4'000'001ULL, 1'000'000ULL),
            "regression above two seconds must be fatal");
    require(clock.fatalJump(1'000'000ULL, 4'000'001ULL),
            "forward jump above two seconds must be fatal");
    require(hidGstVideoThrottleTimeNs(0) == 0,
            "zero FPS must disable sink throttle-time");
    require(hidGstVideoThrottleTimeNs(30) == 33'333'333ULL,
            "30 FPS must map to GST_SECOND/30");
}

void testAudioTimelineReanchorPolicy()
{
    require(!hidGstAudioTimelineNeedsReanchor(
                1'000'000ULL, 1'021'333ULL,
                10'000'000'000ULL, 10'021'333'000ULL),
            "normal AAC cadence must keep the existing audio sample anchor");
    require(hidGstAudioTimelineNeedsReanchor(
                1'000'000ULL, 3'000'001ULL,
                10'000'000'000ULL, 10'021'333'000ULL),
            "a forward cursor jump above two seconds must reanchor audio only");
    require(hidGstAudioTimelineNeedsReanchor(
                4'000'001ULL, 1'000'000ULL,
                10'000'000'000ULL, 10'021'333'000ULL),
            "a backward cursor jump above two seconds must reanchor audio only");
    require(hidGstAudioTimelineNeedsReanchor(
                1'000'000ULL, 1'021'333ULL,
                10'000'000'000ULL, 12'000'000'001ULL),
            "a long ingress outage must reanchor even when the cursor resumes smoothly");

    HidGstSessionClock clock(300);
    require(clock.currentTargetNs(8'000'000'000ULL) == 8'300'000'000ULL,
            "audio reanchor must target current shared clock plus playout delay");

    require(!hidGstAudioSubmissionNeedsReanchor(
                false, false, 0, 8'000'000ULL, 0, 1'000'000'000ULL),
            "the first ordinary audio AU must establish the timeline without a flush");
    require(hidGstAudioSubmissionNeedsReanchor(
                true, true, 8'000'000ULL, 8'494'000ULL,
                1'000'000'000ULL, 1'020'000'000ULL),
            "a MediaCore cursor-mismatch marker must reanchor below the 2s fallback threshold");
    require(hidGstAudioSubmissionNeedsReanchor(
                false, true, 0, 8'494'000ULL, 0, 1'020'000'000ULL),
            "an explicit discontinuity on the first retained AU must still reanchor");
}

void testIndependentQueueBudgetsAndAudioSampleClock()
{
    require(!hidGstBranchQueueWouldBlock(47, 1000, 100, 48, 2'000'000),
            "audio FIFO must admit its 48th AU");
    require(hidGstBranchQueueWouldBlock(48, 1000, 100, 48, 2'000'000),
            "a full audio FIFO must backpressure only audio");
    require(!hidGstBranchQueueWouldBlock(3, 1000, 100, 4, 8'000'000),
            "video FIFO must use its independent four-AU budget");
    require(hidGstBranchQueueWouldBlock(4, 1000, 100, 4, 8'000'000),
            "a full video FIFO must backpressure video");
    const auto oneHour = hidGstAudioSampleTargetNs(
        9'000'000'000ULL, 48'000ULL * 60ULL * 60ULL, 48'000);
    require(oneHour == 3'609'000'000'000ULL,
            "48 kHz sample-count PTS must not accumulate packet rounding drift");

    const auto firstTarget = 8'300'000'000ULL;
    require(hidGstAudioPlayedSamples(
                8'800'000'000ULL, firstTarget, 0, 48'000, 48'000) == 24'000ULL,
            "the live playback cursor must use the shared clock, not a stale status tick");
    require(hidGstAudioPlayedSamples(
                8'800'000'000ULL, firstTarget, 100'000'000ULL, 48'000, 48'000) ==
                19'200ULL,
            "audio-only delay must remain distinct from the common session lead");
    require(hidGstAudioPlayedSamples(
                9'800'000'000ULL, firstTarget, 0, 10'000ULL, 48'000) == 10'000ULL,
            "the playback cursor must never advance beyond submitted samples");
}

} // namespace

int main()
{
    testSharedAbsoluteTargetAcrossIndependentBaseTimes();
    testClockJumpAndPresentationPolicy();
    testAudioTimelineReanchorPolicy();
    testIndependentQueueBudgetsAndAudioSampleClock();
    std::cout << "HID GStreamer split policy tests passed\n";
    return 0;
}
