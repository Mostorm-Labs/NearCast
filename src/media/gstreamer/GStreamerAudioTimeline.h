#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>

#include "media/gstreamer/GStreamerTimeline.h"

namespace nearcast::media::gstreamer {

// A small, GStreamer-independent accumulator for AAC sink timestamps.  The
// cursor carried by the device is the media clock and is therefore the
// primary source for the sink-facing PTS.  HID delivery is bursty, however:
// an AU can sit in the host queue for a long time or several AUs can arrive in
// one burst.  The accumulator consequently applies only a bounded live-point
// correction when a cursor is already stale/future relative to the pipeline.
// It must not replace the device clock with a packet-count clock: doing that
// makes every transport gap accumulate as permanent audio latency.
struct AudioPtsTimelineStep {
    std::uint64_t ptsNs = 0;
    std::uint64_t durationNs = 0;
    std::int64_t devicePhaseErrorNs = 0;
    bool anchored = false;
    // The device cursor can describe a packet which sat in the MediaCore or
    // Gst admission queues for a long time.  A clocked sink must not start a
    // new segment several seconds in the past; this flag makes that local
    // (sink-facing) correction observable without changing the device-clock
    // phase diagnostic.
    bool startupPastClamped = false;
    // The local sink timeline was moved to a bounded live point because the
    // host had fallen materially behind.  This is deliberately separate from
    // a device-clock gap: it describes a host playout correction, not a wire
    // or device failure.
    bool playoutReanchored = false;
    bool largePhaseError = false;
    // A device-clock jump is an observation, not permission to insert a
    // multi-second future PTS.  The caller may provide running time so the
    // next packet can be re-anchored near the live playout point.
    bool deviceGapObserved = false;
};

class AudioPtsTimeline {
public:
    static constexpr std::uint64_t kNoTimestamp =
        std::numeric_limits<std::uint64_t>::max();
    static constexpr std::uint32_t kDefaultRate = 48000;
    static constexpr std::uint64_t kDefaultSamples = 1024;

    void reset()
    {
        *this = {};
    }

    AudioPtsTimelineStep push(
        std::uint64_t mappedDevicePtsNs,
        std::uint64_t samples,
        std::uint32_t sampleRate,
        bool resetAnchor = false,
        std::uint64_t pipelineRunningNs = kNoTimestamp)
    {
        AudioPtsTimelineStep result;
        const auto rate = std::max<std::uint32_t>(1, sampleRate == 0
            ? kDefaultRate : sampleRate);
        if (samples == 0) {
            samples = kDefaultSamples;
        }
        if (resetAnchor) {
            // A branch reset starts a new sample-count domain as well as a
            // new device-clock anchor; do not carry a fractional nanosecond
            // remainder across generations.
            durationRemainder_ = 0;
        }
        result.durationNs = durationForSamples(samples, rate);

        const bool mappedUnavailable = mappedDevicePtsNs >= kNoTimestamp - 1;
        if (resetAnchor || !valid_) {
            auto anchor = mappedUnavailable
                ? std::uint64_t{0}
                : mappedDevicePtsNs;
            // A stale first timestamp must not make a clocked sink replay a
            // multi-second backlog while the source is reopening.  Likewise
            // a future timestamp must not make the sink wait indefinitely.
            // The device timestamp remains available as a phase reference;
            // only the local sink-facing anchor is moved to the current Gst
            // running time.  This is especially important after a bounded
            // HID burst or an audio branch reset.
            constexpr std::uint64_t kFutureToleranceNs = 500'000'000ULL;
            constexpr std::uint64_t kPastToleranceNs = 500'000'000ULL;
            constexpr std::uint64_t kStartupLeadNs =
                kGstreamerPlayoutLeadNs;
            const auto runningAnchor = [&]() {
                if (pipelineRunningNs == kNoTimestamp) {
                    return std::uint64_t{0};
                }
                return pipelineRunningNs > (kNoTimestamp - 1) -
                        kStartupLeadNs
                    ? kNoTimestamp - 1
                    : pipelineRunningNs + kStartupLeadNs;
            };
            if (mappedUnavailable && pipelineRunningNs != kNoTimestamp) {
                anchor = runningAnchor();
                result.playoutReanchored = true;
            }
            if (pipelineRunningNs != kNoTimestamp &&
                anchor > pipelineRunningNs &&
                anchor - pipelineRunningNs > kFutureToleranceNs) {
                anchor = runningAnchor();
                result.playoutReanchored = true;
            } else if (pipelineRunningNs != kNoTimestamp &&
                       anchor < pipelineRunningNs &&
                       pipelineRunningNs - anchor > kPastToleranceNs) {
                anchor = runningAnchor();
                result.startupPastClamped = true;
                result.playoutReanchored = true;
            }
            result.ptsNs = anchor;
            result.anchored = true;
            result.devicePhaseErrorNs = 0;
            valid_ = true;
            lastPtsNs_ = anchor;
            lastDurationNs_ = result.durationNs;
            nextPtsNs_ = saturatingAdd(anchor, result.durationNs);
            largePhaseActive_ = false;
            lastDevicePtsNs_ = mappedDevicePtsNs;
            return result;
        }

        if (mappedUnavailable) {
            // A legacy/malformed packet without a mapped device timestamp
            // must not reset a healthy AAC sample timeline. Keep the expected
            // cadence and leave phase error unknown for this sample.
            result.ptsNs = nextPtsNs_;
            result.devicePhaseErrorNs = 0;
            lastPtsNs_ = result.ptsNs;
            lastDurationNs_ = result.durationNs;
            nextPtsNs_ = saturatingAdd(result.ptsNs, result.durationNs);
            return result;
        }

        const auto expected = nextPtsNs_;
        const auto error = signedDelta(mappedDevicePtsNs, expected);
        result.devicePhaseErrorNs = error;

        // The device cursor remains the shared A/V phase reference, but it is
        // not a safe per-buffer pacing source for this transport.  HID reports
        // can be coalesced and then delivered in a burst; feeding a 400 ms
        // cursor gap directly to an AAC sink creates a long audible hole, and
        // feeding a short cursor jitter directly creates overlap/crackle.  The
        // sink-facing timeline therefore advances by decoded sample duration.
        // We retain the cursor phase below and use it only to classify gaps,
        // regressions and genuine clock excursions.
        constexpr std::uint64_t kGapSlackNs = 100'000'000ULL;
        constexpr std::int64_t kHardPhaseErrorNs = 250'000'000LL;
        const auto magnitude = error >= 0
            ? error
            : (error == std::numeric_limits<std::int64_t>::min()
                ? std::numeric_limits<std::int64_t>::max() : -error);
        auto pts = expected;
        if (lastDevicePtsNs_ != kNoTimestamp &&
            mappedDevicePtsNs < lastDevicePtsNs_) {
            // A timestamp regression is an ordering/clock observation, not a
            // reason to move the sink backwards. Keep the expected cadence
            // and let the next valid cursor sample rejoin the phase.
            largePhaseActive_ = false;
            pts = expected;
        } else if (lastDevicePtsNs_ != kNoTimestamp &&
                   mappedDevicePtsNs - lastDevicePtsNs_ >
                       result.durationNs + kGapSlackNs) {
            // Record a genuine device-clock pause/loss, but never feed the
            // raw jump to WASAPI. A HID source can pause for seconds while
            // the session remains alive; inserting that jump makes the sink
            // wait in the future and then emit an audible catch-up burst.
            // If a current running-time sample is available, move the next
            // packet to a bounded live point instead.
            result.deviceGapObserved = true;
            result.largePhaseError = !largePhaseActive_;
            largePhaseActive_ = true;
        } else if (magnitude > kHardPhaseErrorNs) {
            // A large phase excursion without a measurable cursor gap is
            // still bounded. Do not integrate it into an ever-growing offset;
            // wait for the cursor to settle while keeping PTS monotonic.
            result.largePhaseError = !largePhaseActive_;
            largePhaseActive_ = true;
        } else {
            largePhaseActive_ = false;
            // Small cursor jitter is intentionally diagnostic-only.  Keeping
            // it out of the sink PTS preserves a stable AAC write cadence.
        }

        // Do not let a late command queue turn into seconds of audible
        // latency.  The correction is bounded to the same host-side playout
        // lead used by the shared A/V anchor; it does not alter the device
        // phase diagnostic above.  Only a *past* local timeline is moved here:
        // all ordinary packets remain sample-cadence paced, so a future device
        // cursor can never park WASAPI waiting for a multi-second PTS.
        if (pipelineRunningNs != kNoTimestamp) {
            // Keep this below the product queue-age target.  A source-side
            // 400--700 ms burst is consequently compressed at the next live
            // point instead of becoming a permanent late/quiet segment.
            constexpr std::uint64_t kMaxPastNs = 250'000'000ULL;
            constexpr std::uint64_t kLeadNs = kGstreamerPlayoutLeadNs;
            const auto livePoint = pipelineRunningNs > (kNoTimestamp - 1) - kLeadNs
                ? kNoTimestamp - 1
                : pipelineRunningNs + kLeadNs;
            if (pipelineRunningNs > pts && pipelineRunningNs - pts > kMaxPastNs) {
                pts = livePoint;
                result.startupPastClamped = true;
                result.playoutReanchored = true;
            }
        }

        const auto minimumPts = lastPtsNs_ > 0 &&
                lastPtsNs_ <= kNoTimestamp - 1
            ? lastPtsNs_
            : (expected >= lastDurationNs_ ? expected - lastDurationNs_ : 0);
        if (pts < minimumPts) {
            // Never move a sink PTS backwards, even if the device clock
            // briefly regresses.  Keep one continuous sink segment while the
            // next valid cursor sample rejoins the device phase.
            pts = minimumPts;
        }
        result.ptsNs = pts;
        lastPtsNs_ = pts;
        lastDurationNs_ = result.durationNs;
        nextPtsNs_ = saturatingAdd(pts, result.durationNs);
        // Keep a high-water mark.  A late/out-of-order packet must remain a
        // regression observation and must not become the new baseline, or the
        // following real gap will be missed.
        if (mappedDevicePtsNs != kNoTimestamp &&
            (lastDevicePtsNs_ == kNoTimestamp ||
             mappedDevicePtsNs > lastDevicePtsNs_)) {
            lastDevicePtsNs_ = mappedDevicePtsNs;
        }
        return result;
    }

    bool valid() const { return valid_; }
    std::uint64_t nextPtsNs() const { return nextPtsNs_; }
    std::uint64_t lastDevicePtsNs() const { return lastDevicePtsNs_; }

private:
    std::uint64_t durationForSamples(
        std::uint64_t samples, std::uint32_t rate)
    {
        constexpr auto kScale = std::uint64_t{1'000'000'000};
        const auto maxValue = std::numeric_limits<std::uint64_t>::max();
        if (samples > (maxValue - durationRemainder_) / kScale) {
            durationRemainder_ = 0;
            const auto wholeSeconds = samples / rate;
            if (wholeSeconds > (kNoTimestamp - 1) / kScale) {
                return kNoTimestamp - 1;
            }
            return std::max<std::uint64_t>(1, wholeSeconds * kScale);
        }
        const auto numerator = samples * kScale + durationRemainder_;
        const auto duration = numerator / rate;
        durationRemainder_ = numerator % rate;
        return std::max<std::uint64_t>(1, duration);
    }

    static std::int64_t signedDelta(
        std::uint64_t lhs, std::uint64_t rhs)
    {
        constexpr auto kMax = static_cast<std::uint64_t>(
            std::numeric_limits<std::int64_t>::max());
        if (lhs >= rhs) {
            return static_cast<std::int64_t>(std::min(lhs - rhs, kMax));
        }
        return -static_cast<std::int64_t>(std::min(rhs - lhs, kMax));
    }

    static std::uint64_t saturatingAdd(
        std::uint64_t value, std::uint64_t amount)
    {
        const auto maxValue = kNoTimestamp - 1;
        return value > maxValue - std::min(amount, maxValue)
            ? maxValue
            : value + amount;
    }

    bool valid_ = false;
    std::uint64_t nextPtsNs_ = kNoTimestamp;
    std::uint64_t lastPtsNs_ = 0;
    std::uint64_t lastDurationNs_ = 0;
    std::uint64_t durationRemainder_ = 0;
    bool largePhaseActive_ = false;
    std::uint64_t lastDevicePtsNs_ = kNoTimestamp;
};

} // namespace nearcast::media::gstreamer
