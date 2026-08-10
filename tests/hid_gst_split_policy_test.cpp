#include "media/gstreamer/HidGstSessionClock.h"
#include "media/gstreamer/HidGstAudioClockDiscipline.h"
#include "media/gstreamer/HidGstSplitPolicy.h"
#include "media/AudioLatencyPolicy.h"

#include <array>
#include <cstdlib>
#include <cmath>
#include <iostream>

namespace {

using nearcast::media::gstreamer::HidGstSessionClock;
using nearcast::media::gstreamer::HidGstAudioClockDecision;
using nearcast::media::gstreamer::HidGstAudioClockDiscipline;
using nearcast::media::gstreamer::HidGstAudioClockObservation;
using nearcast::media::gstreamer::HidGstAudioGapKind;
using nearcast::media::gstreamer::hidGstAudioSampleTargetNs;
using nearcast::media::gstreamer::hidGstAudioPlayedSamples;
using nearcast::media::gstreamer::hidGstAudioPlayedSamplesFromTimeline;
using nearcast::media::gstreamer::hidGstAudioResumeTargetNs;
using nearcast::media::gstreamer::hidGstAdtsSamplesInChunk;
using nearcast::media::gstreamer::hidGstBranchQueueWouldBlock;
using nearcast::media::gstreamer::hidGstLoasSamplesInChunk;
using nearcast::media::gstreamer::hidGstVideoForwardGap;
using nearcast::media::gstreamer::hidGstVideoThrottleTimeNs;
using nearcast::media::gstreamer::HidGstControlScope;
using nearcast::media::gstreamer::hidGstControlMayRun;
using nearcast::media::gstreamer::hidGstFenceMatches;
using nearcast::media::gstreamer::hidGstAudioPhaseDebtEligible;

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void testRecentBackpressureWindow()
{
    using nearcast::media::AudioLatencyPolicy;
    constexpr std::uint64_t last = 10'000'000'000ULL;
    require(AudioLatencyPolicy::backpressureRecent(
                last + 100'000'000ULL, last),
            "a recent WouldBlock must remain visible to phase-debt policy");
    require(!AudioLatencyPolicy::backpressureRecent(
                last + (AudioLatencyPolicy::kRecentBackpressureWindowMs + 1) *
                    1'000'000ULL,
                last),
            "an old WouldBlock must not suppress recovery forever");
    require(!AudioLatencyPolicy::backpressureRecent(last - 1, last),
            "a backwards clock sample must not be treated as recent backpressure");
}

void testPhaseDebtCatchUpEligibility()
{
    require(hidGstAudioPhaseDebtEligible(
                true, true, true, true, false, 100, 501'000ULL),
            "a healthy empty queue with 500 ms phase debt must catch up");
    require(!hidGstAudioPhaseDebtEligible(
                true, true, true, true, true, 100, 501'000ULL),
            "recent backpressure must defer phase-debt catch-up");
    require(!hidGstAudioPhaseDebtEligible(
                true, true, false, true, false, 100, 501'000ULL),
            "a stalled sink must not trigger a blind phase flush");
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
    require(hidGstVideoForwardGap(1'000'000ULL, 4'000'001ULL),
            "forward jump above two seconds must enter video-only re-anchor");
    require(!clock.fatalRegression(1'000'000ULL, 4'000'001ULL),
            "forward jump must not be a fatal clock regression");
    require(hidGstVideoThrottleTimeNs(0) == 0,
            "zero FPS must disable sink throttle-time");
    require(hidGstVideoThrottleTimeNs(30) == 33'333'333ULL,
            "30 FPS must map to GST_SECOND/30");
}

void testLifecycleFencePolicy()
{
    require(hidGstFenceMatches(7, 11, 7, 11),
            "a lifecycle fence must match both session serial and handoff epoch");
    require(!hidGstFenceMatches(0, 11, 7, 11),
            "zero session serial must never be treated as a valid lifecycle fence");
    require(!hidGstFenceMatches(7, 0, 7, 11),
            "zero handoff epoch must never be treated as a valid lifecycle fence");
    require(!hidGstFenceMatches(7, 11, 8, 11),
            "a session serial mismatch must reject a lifecycle command");
    require(!hidGstFenceMatches(7, 11, 7, 12),
            "a handoff epoch mismatch must reject a lifecycle command");
    require(hidGstControlMayRun(
                HidGstControlScope::Global, 0, 0, 7, 11),
            "global mute/FPS/delay controls must not require a lifecycle fence");
    require(!hidGstControlMayRun(
                HidGstControlScope::Lifecycle, 0, 0, 7, 11),
            "lifecycle controls must not use zero as a wildcard fence");
}

void testIndependentQueueBudgetsAndAudioSampleClock()
{
    require(!hidGstBranchQueueWouldBlock(15, 1000, 100, 16, 2'000'000),
            "audio FIFO must admit its 16th AU");
    require(hidGstBranchQueueWouldBlock(16, 1000, 100, 16, 2'000'000),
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
    require(hidGstAudioPlayedSamplesFromTimeline(
                10'500'011'500ULL, 10'000'000'000ULL,
                11'000'023'000ULL, 0, 48'000ULL, 48'000) == 24'000ULL,
            "playback diagnostics must follow the PLL-corrected PTS timeline");
}

void testAacTransportSampleCounting()
{
    // Two complete seven-byte ADTS frames. The first contains one raw data
    // block, the second advertises two; sample duration must come from those
    // headers rather than seqDelta or the number of transport chunks.
    constexpr std::array<std::uint8_t, 14> adts = {
        0xFF, 0xF1, 0x50, 0x00, 0x00, 0xE0, 0xFC,
        0xFF, 0xF1, 0x50, 0x00, 0x00, 0xE0, 0xFD,
    };
    const auto adtsSamples = hidGstAdtsSamplesInChunk(adts.data(), adts.size());
    require(adtsSamples.has_value() && *adtsSamples == 3ULL * 1024ULL,
            "ADTS raw-data-block count must determine samplesInChunk");
    require(!hidGstAdtsSamplesInChunk(adts.data(), adts.size() - 1).has_value(),
            "a truncated ADTS access unit must not silently assume 1024 samples");

    constexpr std::array<std::uint8_t, 8> loas = {
        0x56, 0xE0, 0x01, 0x00,
        0x56, 0xE0, 0x01, 0x00,
    };
    const auto loasSamples = hidGstLoasSamplesInChunk(loas.data(), loas.size());
    require(loasSamples.has_value() && *loasSamples == 2ULL * 1024ULL,
            "complete LOAS frames must determine samplesInChunk");
    require(!hidGstLoasSamplesInChunk(loas.data(), loas.size() - 1).has_value(),
            "a truncated LOAS access unit must not silently assume 1024 samples");
}

HidGstAudioClockDecision observeAudio(
    HidGstAudioClockDiscipline& clock,
    std::uint32_t seq,
    std::uint64_t cursorUs,
    std::uint64_t arrivalNs,
    std::uint64_t samples = 48'000,
    std::uint64_t queueAgeMs = 0,
    bool discontinuity = false,
    std::uint64_t liveTargetNs = 0)
{
    HidGstAudioClockObservation observation;
    observation.seqId = seq;
    observation.cursorUs = cursorUs;
    observation.samples = samples;
    observation.arrivalNs = arrivalNs;
    observation.deviceTargetNs = 10'000'000'000ULL + cursorUs * 1000ULL;
    observation.liveTargetNs = liveTargetNs;
    // Preserve the legacy model helper's explicit live point. Production
    // submissions provide a bounded branch-local resume target instead.
    observation.resumeTargetNs = liveTargetNs;
    observation.queueAgeMs = queueAgeMs;
    observation.sampleRate = 48'000;
    observation.explicitDiscontinuity = discontinuity;
    return clock.observe(observation);
}

void testAudioResumeTargetUsesConfiguredLeadWithoutOldDebt()
{
    constexpr std::uint64_t nowNs = 100'000'000'000ULL;
    constexpr std::uint64_t sessionLeadNs = 300'000'000ULL;
    constexpr std::uint64_t nominalDurationNs =
        1024ULL * 1'000'000'000ULL / 48'000ULL;
    const auto resumeTarget = hidGstAudioResumeTargetNs(
        nowNs, 0, nominalDurationNs, 300);
    require(resumeTarget == nowNs + sessionLeadNs,
            "source resume must use the configured 300 ms playout lead");
    require(hidGstAudioResumeTargetNs(
                nowNs, nowNs + 1'650'000'000ULL, nominalDurationNs, 300) ==
                resumeTarget,
            "source resume must ignore a stale future submitted endpoint");

    HidGstAudioClockDiscipline clock;
    clock.open(48'000);
    HidGstAudioClockObservation first;
    first.seqId = 1;
    first.cursorUs = 1'000'000ULL;
    first.samples = 1024;
    first.arrivalNs = 10'000'000'000ULL;
    first.deviceTargetNs = nowNs - 100'000'000ULL;
    first.sampleRate = 48'000;
    require(clock.observe(first).reanchor,
            "the first packet must establish the audio segment");

    HidGstAudioClockObservation resumed;
    resumed.seqId = 2;
    resumed.cursorUs = 1'100'000ULL;
    resumed.samples = 1024;
    resumed.arrivalNs = 11'000'000'000ULL;
    resumed.deviceTargetNs = nowNs - 100'000'000ULL;
    resumed.liveTargetNs = nowNs + sessionLeadNs;
    resumed.resumeTargetNs = resumeTarget;
    resumed.clockNowNs = nowNs;
    resumed.sampleRate = 48'000;
    const auto decision = clock.observe(resumed);
    require(decision.gap == HidGstAudioGapKind::SourceSilenceResume,
            "an expired mapped target with seq+1 must be source silence");
    require(decision.reanchor && !decision.flush,
            "source silence must start a new audio segment without flushing");
    require(decision.ptsNs == resumeTarget,
            "source silence must use the configured branch resume target");
    require(decision.ptsNs == resumed.liveTargetNs,
            "source silence must retain the common 300 ms playout lead");
}

void testAudioClockDisciplineLongDrift()
{
    HidGstAudioClockDiscipline clock;
    clock.open(48'000);
    std::uint64_t cursorUs = 1'000'000ULL;
    std::uint64_t arrivalNs = 20'000'000'000ULL;
    auto decision = observeAudio(clock, 1, cursorUs, arrivalNs);
    require(decision.reanchor, "first audio packet must establish the phase anchor");

    auto previousCorrection = decision.rateCorrectionPpm;
    for (std::uint32_t seq = 2; seq <= 43'200; ++seq) {
        cursorUs += 1'000'023ULL;
        arrivalNs += 1'000'000'000ULL;
        decision = observeAudio(clock, seq, cursorUs, arrivalNs);
        require(decision.gap == HidGstAudioGapKind::Continuous,
                "ordinary 23 ppm drift must remain continuous");
        require(!decision.reanchor && !decision.flush,
                "ordinary clock drift must not reanchor or flush audio");
        require(decision.rateCorrectionPpm >= -200.0 &&
                    decision.rateCorrectionPpm <= 200.0,
                "PLL correction must remain bounded");
        require(std::abs(decision.rateCorrectionPpm - previousCorrection) <= 2.001,
                "PLL correction slew must remain below 2 ppm/s");
        previousCorrection = decision.rateCorrectionPpm;
    }
    require(clock.rateEstimatePpm() > 20.0 && clock.rateEstimatePpm() < 26.0,
            "five-minute estimator must converge on approximately +23 ppm");
    require(clock.rateCorrectionPpm() > 20.0 && clock.rateCorrectionPpm() < 30.0,
            "applied PLL correction must track the measured source rate");

    clock.open(48'000);
    cursorUs = 1'000'000ULL;
    arrivalNs = 20'000'000'000ULL;
    observeAudio(clock, 1, cursorUs, arrivalNs);
    for (std::uint32_t seq = 2; seq <= 43'200; ++seq) {
        cursorUs += 999'970ULL;
        arrivalNs += 1'000'000'000ULL;
        decision = observeAudio(clock, seq, cursorUs, arrivalNs);
        require(!decision.reanchor && !decision.flush,
                "ordinary -30 ppm drift must not reanchor or flush audio");
    }
    require(clock.rateEstimatePpm() < -27.0 && clock.rateEstimatePpm() > -33.0,
            "five-minute estimator must converge on approximately -30 ppm");
}

void testAudioClockDisciplineGapClassification()
{
    HidGstAudioClockDiscipline clock;
    clock.open(48'000);
    auto decision = observeAudio(clock, 100, 1'000'000ULL, 10'000'000'000ULL);
    require(decision.reanchor, "initial packet must establish the audio phase");

    decision = observeAudio(
        clock, 101, 11'000'000ULL, 20'000'000'000ULL, 1024, 0, false,
        30'000'000'000ULL);
    require(decision.gap == HidGstAudioGapKind::SourceSilenceResume,
            "matching cursor and arrival gaps with seq+1 must be source silence");
    require(decision.reanchor && !decision.flush,
            "source silence resume must rephase without flushing the branch");
    require(decision.ptsNs == 30'000'000'000ULL,
            "source silence resume must anchor at the live shared-clock target");

    clock.open(48'000);
    observeAudio(clock, 200, 20'000'000ULL, 30'000'000'000ULL, 1024);
    decision = observeAudio(
        clock, 201, 20'494'000ULL, 30'494'000'000ULL, 1024, 0, false,
        31'000'000'000ULL);
    require(decision.gap == HidGstAudioGapKind::SourceSilenceResume,
            "a sub-second NT10 silence with matching cursor/arrival advance must rephase");
    require(decision.reanchor && !decision.flush,
            "a 494 ms source silence must rephase without flushing the branch");
    require(decision.ptsNs == 31'000'000'000ULL,
            "source silence must not schedule audio at the old cursor target");

    clock.open(48'000);
    observeAudio(clock, 300, 40'000'000ULL, 50'000'000'000ULL);
    decision = observeAudio(
        clock, 301, 47'500'000ULL, 55'000'000'000ULL, 1024, 0, false,
        56'000'000'000ULL);
    require(decision.gap == HidGstAudioGapKind::SourceSilenceResume,
            "a fresh seq+1 resume may include bounded host scheduling skew");
    require(decision.reanchor && !decision.flush,
            "bounded long silence must re-anchor without flushing the branch");

    clock.open(48'000);
    observeAudio(clock, 200, 20'000'000ULL, 30'000'000'000ULL, 1024);
    observeAudio(
        clock, 201, 20'494'000ULL, 30'494'000'000ULL, 1024, 0, false,
        31'000'000'000ULL);
    decision = observeAudio(
        clock, 202, 20'515'333ULL, 32'494'000'000ULL, 1024, 100);
    require(decision.gap == HidGstAudioGapKind::HostBacklog,
            "arrival-only delay with continuous cursor must be host backlog");
    require(!decision.reanchor && !decision.flush,
            "sub-budget host backlog must not move the clock anchor");

    decision = observeAudio(
        clock, 204, 20'536'666ULL, 33'494'000'000ULL, 1024);
    require(decision.gap == HidGstAudioGapKind::SequenceLoss,
            "seq delta greater than one must report sequence loss");
    require(decision.reanchor && decision.flush,
            "sequence loss must perform an audio-only flush and rephase");

    clock.open(48'000);
    observeAudio(clock, 1, 5'000'000ULL, 30'000'000'000ULL);
    decision = observeAudio(clock, 2, 4'000'000ULL, 31'000'000'000ULL);
    require(decision.gap == HidGstAudioGapKind::CursorHardJump,
            "large cursor regression must be a hard audio jump");
    require(decision.flush, "hard cursor jump must flush audio only");

    clock.open(48'000);
    observeAudio(clock, 10, 100'000'000ULL, 40'000'000'000ULL, 1024);
    decision = observeAudio(
        clock, 11, 118'838'000ULL, 45'300'000'000ULL, 1024, 0, false,
        46'000'000'000ULL);
    require(decision.gap == HidGstAudioGapKind::SourceSilenceResume,
            "seq+1 with an arrival gap must remain source silence despite cursor skew");
    require(decision.reanchor && !decision.flush,
            "source silence cursor skew must re-anchor without flushing the branch");
    require(decision.ptsNs == 46'000'000'000ULL,
            "source silence cursor skew must resume at the current shared-clock target");

}

void testSourceResumeStartsFreshBranchTimeline()
{
    HidGstAudioClockDiscipline clock;
    clock.open(48'000);

    auto first = observeAudio(
        clock, 1, 1'000'000ULL, 10'000'000'000ULL, 1024);
    require(first.reanchor, "the initial AU must establish the segment");

    // Warm the long-term frequency estimator without creating a silence
    // interval.  This estimate is allowed to survive a source resume.
    std::uint64_t cursorUs = 1'000'000ULL;
    std::uint64_t arrivalNs = 10'000'000'000ULL;
    for (std::uint32_t seq = 2; seq <= 36; ++seq) {
        cursorUs += 1'000'023ULL;
        arrivalNs += 1'000'000'000ULL;
        observeAudio(clock, seq, cursorUs, arrivalNs);
    }
    const auto longTermRate = clock.rateEstimatePpm();
    require(longTermRate > 0.0,
            "continuous playback must establish a positive long-term rate estimate");

    // Simulate the old session mapper carrying a 1.65 s future phase debt.
    HidGstAudioClockObservation resumed;
    resumed.seqId = 37;
    resumed.cursorUs = cursorUs + 4'000'000ULL;
    resumed.samples = 1024;
    resumed.arrivalNs = arrivalNs + 5'000'000'000ULL;
    resumed.deviceTargetNs = 52'650'000'000ULL;
    resumed.clockNowNs = 51'000'000'000ULL;
    resumed.resumeTargetNs = 51'300'000'000ULL;
    resumed.playoutDelayMs = 300;
    resumed.sampleRate = 48'000;
    const auto resume = clock.observe(resumed);
    require(resume.gap == HidGstAudioGapKind::SourceSilenceResume,
            "the resumed AU must begin a source-silence segment");
    require(!resume.flush, "source resume must not flush the encoded audio branch");
    require(resume.ptsNs == resumed.resumeTargetNs,
            "resume target must ignore the old future session mapping");
    require(clock.rateEstimatePpm() > 0.0 &&
                std::abs(clock.rateCorrectionPpm() - clock.rateEstimatePpm()) < 0.001,
            "source resume must retain rate estimate without carrying phase correction");

    HidGstAudioClockObservation next = resumed;
    next.seqId = 38;
    next.cursorUs += 21'333ULL;
    next.arrivalNs += 21'333'000ULL;
    next.deviceTargetNs = 16'671'333'000ULL;
    const auto following = clock.observe(next);
    require(following.gap == HidGstAudioGapKind::Continuous,
            "post-resume AU must continue within the new segment");
    require(following.ptsNs >= resume.ptsNs + 21'000'000ULL &&
                following.ptsNs <= resume.ptsNs + 22'000'000ULL,
            "post-resume PTS must advance only by the actual AAC samples");
}

void testAudioClockDisciplineBacklogAndDuplicateFence()
{
    HidGstAudioClockDiscipline clock;
    clock.open(48'000);
    observeAudio(clock, 1, 1'000'000ULL, 10'000'000'000ULL, 1024);
    auto decision = observeAudio(
        clock, 2, 1'021'333ULL, 12'000'000'000ULL, 1024, 700);
    require(decision.gap == HidGstAudioGapKind::HostBacklog,
            "large arrival-only queue age must be host backlog");
    require(decision.reanchor && decision.flush,
            "over-budget host backlog must catch up at the live point");

    decision = observeAudio(clock, 2, 1'021'333ULL, 12'100'000'000ULL, 1024);
    require(!decision.accepted, "duplicate seq id must not perturb the PLL");

    clock.open(48'000);
    observeAudio(clock, 0xFFFFFFFEU, 2'000'000ULL, 20'000'000'000ULL, 1024);
    decision = observeAudio(
        clock, 0xFFFFFFFFU, 2'021'333ULL, 20'021'333'000ULL, 1024);
    require(decision.accepted && !decision.reanchor,
            "sequence wrap pre-boundary must remain continuous");
    decision = observeAudio(
        clock, 0U, 2'042'666ULL, 20'042'666'000ULL, 1024);
    require(decision.accepted && !decision.reanchor,
            "32-bit audio sequence wrap must remain continuous");
}

} // namespace

int main()
{
    testRecentBackpressureWindow();
    testPhaseDebtCatchUpEligibility();
    testSharedAbsoluteTargetAcrossIndependentBaseTimes();
    testClockJumpAndPresentationPolicy();
    testLifecycleFencePolicy();
    testIndependentQueueBudgetsAndAudioSampleClock();
    testAacTransportSampleCounting();
    testAudioResumeTargetUsesConfiguredLeadWithoutOldDebt();
    testAudioClockDisciplineLongDrift();
    testAudioClockDisciplineGapClassification();
    testSourceResumeStartsFreshBranchTimeline();
    testAudioClockDisciplineBacklogAndDuplicateFence();
    std::cout << "HID GStreamer split policy tests passed\n";
    return 0;
}
