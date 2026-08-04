#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace nearcast::media::gstreamer {

inline constexpr std::uint64_t kGstSecondNs = 1'000'000'000ULL;
inline constexpr std::size_t kHidGstVideoQueueBuffers = 4;
inline constexpr std::uint64_t kHidGstVideoQueueBytes = 8ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kHidGstAudioQueueBuffers = 48;
inline constexpr std::uint64_t kHidGstAudioQueueBytes = 2ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t kHidGstAudioReanchorThresholdUs = 2'000'000ULL;
inline constexpr std::uint64_t kHidGstAudioReanchorThresholdNs =
    kHidGstAudioReanchorThresholdUs * 1000ULL;

inline bool hidGstBranchQueueWouldBlock(
    std::size_t queuedBuffers,
    std::uint64_t queuedBytes,
    std::uint64_t incomingBytes,
    std::size_t maximumBuffers,
    std::uint64_t maximumBytes)
{
    return queuedBuffers >= maximumBuffers || queuedBytes > maximumBytes ||
        incomingBytes > maximumBytes - std::min(queuedBytes, maximumBytes);
}

// cast.setRenderFps is a presentation-throttle compatibility control. It is
// intentionally not a decoder cap and does not rewrite buffer timestamps.
inline std::uint64_t hidGstVideoThrottleTimeNs(std::uint32_t fps)
{
    return fps == 0 ? 0 : kGstSecondNs / fps;
}

// A long ingress outage and a large device-cursor discontinuity are audio
// branch boundaries, not proof that the shared A/V clock or video branch is
// invalid. The audio feeder uses this decision to flush only its own queued
// data and establish a fresh sample-count anchor near the current clock.
inline bool hidGstAudioTimelineNeedsReanchor(
    std::uint64_t previousSourceUs,
    std::uint64_t currentSourceUs,
    std::uint64_t previousIngressTickNs,
    std::uint64_t currentIngressTickNs)
{
    const auto sourceDeltaUs = previousSourceUs >= currentSourceUs
        ? previousSourceUs - currentSourceUs
        : currentSourceUs - previousSourceUs;
    const bool cursorJump = sourceDeltaUs > kHidGstAudioReanchorThresholdUs;
    const bool ingressGap = previousIngressTickNs != 0 &&
        currentIngressTickNs > previousIngressTickNs &&
        currentIngressTickNs - previousIngressTickNs >
            kHidGstAudioReanchorThresholdNs;
    return cursorJump || ingressGap;
}

// Convert an absolute AAC sample cursor into a clock-domain target without
// per-packet rounding accumulation. The caller subtracts its current audio
// pipeline base-time only after computing this absolute value.
inline std::uint64_t hidGstAudioSampleTargetNs(
    std::uint64_t firstAbsoluteTargetNs,
    std::uint64_t cumulativeSamples,
    std::uint32_t sampleRate)
{
    const auto rate = std::max<std::uint32_t>(1, sampleRate);
    const auto seconds = cumulativeSamples / rate;
    const auto remainder = cumulativeSamples % rate;
    const auto maximum = std::numeric_limits<std::uint64_t>::max() - 1ULL;
    if (seconds > maximum / kGstSecondNs) return maximum;
    const auto wholeNs = seconds * kGstSecondNs;
    const auto fractionalNs = remainder * kGstSecondNs / rate;
    const auto offset = wholeNs > maximum - fractionalNs
        ? maximum : wholeNs + fractionalNs;
    return firstAbsoluteTargetNs > maximum - offset
        ? maximum : firstAbsoluteTargetNs + offset;
}

} // namespace nearcast::media::gstreamer
