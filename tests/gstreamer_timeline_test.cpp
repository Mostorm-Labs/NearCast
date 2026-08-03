#include "media/gstreamer/GStreamerTimeline.h"
#include "media/gstreamer/GStreamerAudioTimeline.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace {

using nearcast::media::gstreamer::SourceTimelineMappingSnapshot;
using nearcast::media::gstreamer::kMaxValidGstClockTimeNs;
using nearcast::media::gstreamer::sourceTimelineDiscontinuityNeedsReanchor;
using nearcast::media::gstreamer::sourceTimestampToRunningTimeNs;
using nearcast::media::gstreamer::AudioPtsTimeline;

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

} // namespace

int main()
{
    constexpr std::uint64_t sourceAnchorUs = 9'000'000ULL;
    constexpr std::uint64_t gstAnchorNs = 5'000'000ULL;

    require(
        sourceTimestampToRunningTimeNs(
            sourceAnchorUs, gstAnchorNs, sourceAnchorUs) == gstAnchorNs,
        "the source anchor must map to the shared Gst running-time anchor");
    require(
        sourceTimestampToRunningTimeNs(
            sourceAnchorUs, gstAnchorNs, sourceAnchorUs + 33'333ULL) ==
            gstAnchorNs + 33'333'000ULL,
        "an increasing device timestamp must produce an increasing PTS");
    require(
        sourceTimestampToRunningTimeNs(
            sourceAnchorUs, 50'000'000ULL, sourceAnchorUs - 10'000ULL) ==
            40'000'000ULL,
        "a timestamp before the anchor must subtract from running time");
    require(
        sourceTimestampToRunningTimeNs(
            sourceAnchorUs, gstAnchorNs, sourceAnchorUs - 10'000ULL) == 0,
        "a timestamp before running-time zero must clamp instead of wrapping");
    require(
        sourceTimestampToRunningTimeNs(0, 0, 0) == 0,
        "device clocks are allowed to begin with a valid zero timestamp");

    constexpr std::uint64_t nearMaximum = kMaxValidGstClockTimeNs - 500ULL;
    require(
        sourceTimestampToRunningTimeNs(0, nearMaximum, 1) ==
            kMaxValidGstClockTimeNs,
        "PTS addition must saturate below GST_CLOCK_TIME_NONE");

    // Audio and video carry timestamps from the same device clock.  They do
    // not need a clock report or sequence-derived PTS: one shared anchor maps
    // their observed sampling distance directly into the Gst clock domain.
    const auto videoPts = sourceTimestampToRunningTimeNs(
        sourceAnchorUs, gstAnchorNs, sourceAnchorUs + 40'000ULL);
    const auto audioPts = sourceTimestampToRunningTimeNs(
        sourceAnchorUs, gstAnchorNs, sourceAnchorUs + 55'000ULL);
    require(audioPts - videoPts == 15'000'000ULL,
            "shared device timestamps must preserve the A/V sampling delta");

    SourceTimelineMappingSnapshot mapping;
    mapping.anchorValid = true;
    mapping.sourceAnchorUs = sourceAnchorUs;
    mapping.gstAnchorRunningNs = gstAnchorNs;
    mapping.pipelineRunningTimeValid = true;
    mapping.pipelineRunningTimeNs = gstAnchorNs + 50'000'000ULL;
    require(
        !sourceTimelineDiscontinuityNeedsReanchor(
            mapping, sourceAnchorUs + 40'000ULL),
        "an ordinary local DISCONT marker must keep a plausible shared anchor");

    mapping.pipelineRunningTimeNs = gstAnchorNs + 5'000'000'000ULL;
    require(
        sourceTimelineDiscontinuityNeedsReanchor(
            mapping, sourceAnchorUs + 40'000ULL),
        "a device-clock discontinuity far from running time must re-anchor");

    mapping.pipelineRunningTimeValid = false;
    require(
        !sourceTimelineDiscontinuityNeedsReanchor(
            mapping, std::numeric_limits<std::uint64_t>::max()),
        "an unavailable Gst running time must remain unknown, not force reset");

    // Device timestamps remain the A/V phase reference, but the sink-facing
    // AAC PTS is sample-cadence paced. HID delivery is bursty; using each raw
    // cursor delta as an audible PTS would turn transport jitter/gaps into
    // crackle and long silence.
    AudioPtsTimeline audioTimeline;
    const auto first = audioTimeline.push(1'000'000'000ULL, 1024, 48'000);
    const auto second = audioTimeline.push(1'001'000'000ULL, 1024, 48'000);
    const auto third = audioTimeline.push(1'043'000'000ULL, 1024, 48'000);
    require(first.anchored, "first AAC packet must establish the device anchor");
    const auto secondDelta = second.ptsNs - first.ptsNs;
    const auto thirdDelta = third.ptsNs - second.ptsNs;
    require(secondDelta == first.durationNs,
            "AAC PTS must keep sample cadence across cursor jitter");
    require(thirdDelta == second.durationNs,
            "AAC PTS must not turn a device-clock gap into an audible hole");
    require(second.durationNs == 21'333'333ULL ||
                second.durationNs == 21'333'334ULL,
            "AAC duration must be derived from 1024 samples at 48 kHz");

    // A long run with noisy/device-burst timestamps must remain monotonic and
    // must not manufacture a multi-second future PTS.
    AudioPtsTimeline longJitterTimeline;
    auto previousStep = longJitterTimeline.push(2'000'000'000ULL, 1024, 48'000);
    auto deviceCursor = 2'000'000'000ULL;
    for (std::uint64_t index = 0; index < 10'000; ++index) {
        // Deterministic +/- 3 ms burst jitter and one large cursor excursion.
        deviceCursor += 21'333ULL;
        const auto jitter = static_cast<std::int64_t>((index % 7) * 1000ULL) -
            3000LL;
        auto observed = jitter < 0 &&
                static_cast<std::uint64_t>(-jitter) > deviceCursor
            ? 0ULL
            : static_cast<std::uint64_t>(
                  static_cast<std::int64_t>(deviceCursor) + jitter);
        if (index == 5000) {
            observed += 800'000'000ULL;
        }
        const auto step = longJitterTimeline.push(observed, 1024, 48'000);
        const auto delta = step.ptsNs - previousStep.ptsNs;
        require(step.ptsNs >= previousStep.ptsNs,
                "long-run AAC sink PTS must remain monotonic");
        if (index == 5000) {
            require(step.deviceGapObserved && delta == previousStep.durationNs,
                    "large device-clock excursion must be observable without changing cadence");
        }
        previousStep = step;
    }

    AudioPtsTimeline gapTimeline;
    const auto gapFirst = gapTimeline.push(10'000'000'000ULL, 1024, 48'000);
    const auto gapSecond = gapTimeline.push(
        10'500'000'000ULL, 1024, 48'000);
    require(gapSecond.deviceGapObserved,
            "a real device-clock gap must remain observable");
    require(gapSecond.ptsNs - gapFirst.ptsNs == gapFirst.durationNs,
            "a device-clock gap must not become a future audio PTS gap");

    // When the host queue has fallen behind the live point, move the local
    // sink timeline forward once. Subsequent packets must continue with a
    // non-zero AAC cadence; a one-time clamp must never freeze the branch.
    AudioPtsTimeline lateTimeline;
    const auto lateFirst = lateTimeline.push(
        1'000'000'000ULL, 1024, 48'000, true, 0);
    const auto lateSecond = lateTimeline.push(
        1'021'000'000ULL, 1024, 48'000, false, 1'000'000'000ULL);
    const auto lateThird = lateTimeline.push(
        1'042'000'000ULL, 1024, 48'000, false, 1'021'000'000ULL);
    require(lateSecond.playoutReanchored,
            "a materially late audio timeline must re-anchor at the live point");
    require(lateSecond.ptsNs > lateFirst.ptsNs + lateFirst.durationNs,
            "late re-anchor must move to a bounded future live point");
    require(lateThird.ptsNs > lateSecond.ptsNs,
            "packets after a late re-anchor must keep advancing");
    require(lateThird.ptsNs - lateSecond.ptsNs == lateSecond.durationNs,
            "late re-anchor must not produce duplicate/frozen AAC PTS");

    // A regressed packet must not lower the high-water cursor. Otherwise the
    // next genuine gap would be misclassified as ordinary jitter.
    AudioPtsTimeline highWaterTimeline;
    highWaterTimeline.push(20'000'000'000ULL, 1024, 48'000);
    const auto regression = highWaterTimeline.push(
        19'900'000'000ULL, 1024, 48'000);
    require(regression.ptsNs > 0,
            "a regressed device timestamp must still produce a valid PTS");
    const auto gapAfterRegression = highWaterTimeline.push(
        20'500'000'000ULL, 1024, 48'000);
    require(gapAfterRegression.deviceGapObserved,
            "high-water cursor must preserve gap detection after regression");

    audioTimeline.reset();
    const auto reopened = audioTimeline.push(
        5'000'000'000ULL, 1024, 48'000, true);
    require(reopened.anchored && reopened.ptsNs == 5'000'000'000ULL,
            "audio reset must establish a fresh device timestamp anchor");
    const auto missingTimestamp = audioTimeline.push(
        AudioPtsTimeline::kNoTimestamp, 1024, 48'000);
    require(missingTimestamp.ptsNs >= reopened.ptsNs + reopened.durationNs - 1,
            "missing device timestamp must not reset a healthy AAC timeline");

    // A branch can be opened after encoded audio has waited in the ingress
    // queue.  Do not hand a clocked sink a first PTS several seconds in the
    // past: it would preroll/replay the stale interval while the rest of the
    // A/V pipeline appears healthy.  Keep the device timestamp as a phase
    // reference, but anchor the sink-facing timeline near current running
    // time.
    AudioPtsTimeline startupTimeline;
    const auto staleStartup = startupTimeline.push(
        1'000'000'000ULL, 1024, 48'000, true, 5'000'000'000ULL);
    require(staleStartup.anchored && staleStartup.startupPastClamped,
            "stale first audio PTS must be clamped at branch startup");
    require(staleStartup.ptsNs >= 5'500'000'000ULL &&
                staleStartup.ptsNs <= 5'510'000'000ULL,
            "clamped first audio PTS must include the configured 500 ms lead");

    AudioPtsTimeline nearRealtimeTimeline;
    const auto nearRealtime = nearRealtimeTimeline.push(
        5'100'000'000ULL, 1024, 48'000, true, 5'000'000'000ULL);
    require(nearRealtime.anchored && !nearRealtime.startupPastClamped &&
                nearRealtime.ptsNs == 5'100'000'000ULL,
            "near-realtime first audio PTS must remain unchanged");

    AudioPtsTimeline longRateTimeline;
    std::uint64_t previous =
        longRateTimeline.push(0, 1024, 44'100).ptsNs;
    std::uint64_t devicePts = 23'219'954ULL;
    for (int index = 0; index < 441; ++index) {
        const auto step = longRateTimeline.push(
            devicePts, 1024, 44'100);
        require(step.ptsNs >= previous,
                "long-run 44.1 kHz AAC PTS must remain monotonic");
        previous = step.ptsNs;
        devicePts += 23'219'954ULL;
    }

    return 0;
}
