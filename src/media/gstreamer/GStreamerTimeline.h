#pragma once

#include <cstdint>
#include <limits>

namespace nearcast::media::gstreamer {

// GstClockTime reserves UINT64_MAX for GST_CLOCK_TIME_NONE.  Keep this
// helper independent from GStreamer headers so the device-clock mapping is
// unit-testable in the normal MF-only build as well.
inline constexpr std::uint64_t kMaxValidGstClockTimeNs =
    std::numeric_limits<std::uint64_t>::max() - 1ULL;

// Map one device sampling timestamp onto the pipeline running-time domain.
// Audio and video use the same source/Gst anchor pair, so increasing device
// timestamps must increase PTS by the same amount.  Saturation keeps malformed
// or discontinuous input away from GST_CLOCK_TIME_NONE without relying on
// unsigned wraparound.
inline std::uint64_t sourceTimestampToRunningTimeNs(
    std::uint64_t sourceAnchorUs,
    std::uint64_t gstAnchorRunningNs,
    std::uint64_t sourceTimestampUs,
    std::uint64_t maxValidClockTimeNs = kMaxValidGstClockTimeNs)
{
    constexpr std::uint64_t kNsPerUs = 1000ULL;
    if (sourceTimestampUs < sourceAnchorUs) {
        const auto deltaUs = sourceAnchorUs - sourceTimestampUs;
        if (deltaUs > std::numeric_limits<std::uint64_t>::max() / kNsPerUs) {
            return 0;
        }
        const auto offsetNs = deltaUs * kNsPerUs;
        return offsetNs >= gstAnchorRunningNs
            ? 0
            : gstAnchorRunningNs - offsetNs;
    }

    const auto deltaUs = sourceTimestampUs - sourceAnchorUs;
    if (gstAnchorRunningNs >= maxValidClockTimeNs ||
        deltaUs > (maxValidClockTimeNs - gstAnchorRunningNs) / kNsPerUs) {
        return maxValidClockTimeNs;
    }
    return gstAnchorRunningNs + deltaUs * kNsPerUs;
}

// A local ingress loss can mark the next retained buffer DISCONT even though
// the device clock itself remains continuous.  Re-anchor only when that
// buffer's timestamp is no longer plausible under the existing source-to-Gst
// mapping.  The tolerance is intentionally above NearCast's 750 ms maximum
// queue-age target so ordinary queue drain and scheduling jitter cannot move
// the shared clock anchor.
inline constexpr std::uint64_t kSourceTimelineReanchorToleranceNs =
    2'000'000'000ULL;

// HID reports are delivered in short bursts (especially around a large H.264
// IDR).  Keep one small, shared playout cushion in the Gst running-time domain
// so both branches are paced by the same future anchor instead of arriving at
// the sink already late and being rendered in bursts.  This is deliberately a
// backend constant, not a device/protocol field; the existing user-visible
// audio delay remains an independent optional offset.
// HID reports are delivered in short bursts.  A small amount of future
// running-time gives the decoder/sink room to absorb an IDR or USB scheduling
// burst without turning late buffers into an audible catch-up burst.  This is
// deliberately a host-side playout policy; it is not a protocol/device field.
inline constexpr std::uint64_t kGstreamerPlayoutLeadNs = 500'000'000ULL;

struct SourceTimelineMappingSnapshot {
    bool anchorValid = false;
    std::uint64_t sourceAnchorUs = 0;
    std::uint64_t gstAnchorRunningNs = 0;
    bool pipelineRunningTimeValid = false;
    std::uint64_t pipelineRunningTimeNs = 0;
};

inline bool sourceTimelineDiscontinuityNeedsReanchor(
    const SourceTimelineMappingSnapshot& mapping,
    std::uint64_t incomingSourceTimestampUs,
    std::uint64_t toleranceNs = kSourceTimelineReanchorToleranceNs)
{
    if (!mapping.anchorValid) {
        // ptsFor() will establish the first anchor; there is no old mapping to
        // invalidate and no reason to flush a branch twice.
        return false;
    }

    const auto projectedPtsNs = sourceTimestampToRunningTimeNs(
        mapping.sourceAnchorUs,
        mapping.gstAnchorRunningNs,
        incomingSourceTimestampUs);

    if (!mapping.pipelineRunningTimeValid) {
        // Treat absence of a selected Gst clock as unknown, not running-time
        // zero.  Even an underflowed projection cannot be classified against
        // the required two-second tolerance until running-time is available.
        return false;
    }

    const auto distanceNs = projectedPtsNs >= mapping.pipelineRunningTimeNs
        ? projectedPtsNs - mapping.pipelineRunningTimeNs
        : mapping.pipelineRunningTimeNs - projectedPtsNs;
    return distanceNs > toleranceNs;
}

} // namespace nearcast::media::gstreamer
