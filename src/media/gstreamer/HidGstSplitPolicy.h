#pragma once

#include "media/AudioLatencyPolicy.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace nearcast::media::gstreamer {

inline constexpr std::uint64_t kGstSecondNs = 1'000'000'000ULL;
inline constexpr std::size_t kHidGstVideoQueueBuffers = 4;
inline constexpr std::uint64_t kHidGstVideoQueueBytes = 8ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kHidGstAudioQueueBuffers = 16;
inline constexpr std::uint64_t kHidGstAudioQueueBytes = 2ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t kHidGstAudioQueueTimeNs =
    nearcast::media::AudioLatencyPolicy::kGstQueueCapMs * 1'000'000ULL;
inline constexpr std::uint64_t kHidGstAudioBacklogLimitMs =
    nearcast::media::AudioLatencyPolicy::kMaxQueueAgeMs;
inline constexpr std::uint64_t kHidGstAudioCatchUpTargetMs =
    nearcast::media::AudioLatencyPolicy::kTargetQueueAgeMs;
inline constexpr std::uint64_t kHidGstAacSamplesPerRawBlock = 1024ULL;

// Lifecycle commands and asynchronous backend events must carry both halves
// of the product fence.  Zero is reserved for an uninitialized value and is
// never a valid lifecycle fence.  A few controls (mute, delay and FPS) are
// intentionally global compatibility controls; callers can explicitly mark
// those as global instead of accidentally treating a missing fence as valid.
enum class HidGstControlScope {
    Lifecycle,
    Global,
};

inline bool hidGstFenceMatches(
    std::uint64_t valueSessionSerial,
    std::uint64_t valueHandoffEpoch,
    std::uint64_t currentSessionSerial,
    std::uint64_t currentHandoffEpoch) noexcept
{
    return valueSessionSerial != 0 && valueHandoffEpoch != 0 &&
        currentSessionSerial != 0 && currentHandoffEpoch != 0 &&
        valueSessionSerial == currentSessionSerial &&
        valueHandoffEpoch == currentHandoffEpoch;
}

inline bool hidGstControlMayRun(
    HidGstControlScope scope,
    std::uint64_t valueSessionSerial,
    std::uint64_t valueHandoffEpoch,
    std::uint64_t currentSessionSerial,
    std::uint64_t currentHandoffEpoch) noexcept
{
    return scope == HidGstControlScope::Global || hidGstFenceMatches(
        valueSessionSerial, valueHandoffEpoch,
        currentSessionSerial, currentHandoffEpoch);
}

// A large forward cursor step is a source interruption/restart boundary, not
// a fatal clock-domain violation. MediaCore fences it to a safe IDR; the Gst
// video branch then flushes and re-anchors without touching audio or the HID
// session.
inline constexpr std::uint64_t kHidGstVideoForwardGapUs = 2'000'000ULL;

inline bool hidGstVideoForwardGap(
    std::uint64_t previousUs, std::uint64_t currentUs)
{
    return currentUs > previousUs &&
        currentUs - previousUs > kHidGstVideoForwardGapUs;
}

inline std::optional<std::uint64_t> hidGstAdtsSamplesInChunk(
    const std::uint8_t* data, std::size_t size)
{
    if (data == nullptr || size == 0) return std::nullopt;
    std::size_t offset = 0;
    std::uint64_t samples = 0;
    while (offset + 7 <= size) {
        if (data[offset] != 0xFF || (data[offset + 1] & 0xF6U) != 0xF0U) break;
        const std::size_t frameLength =
            (static_cast<std::size_t>(data[offset + 3] & 0x03U) << 11U) |
            (static_cast<std::size_t>(data[offset + 4]) << 3U) |
            (static_cast<std::size_t>(data[offset + 5] & 0xE0U) >> 5U);
        const std::size_t headerLength = (data[offset + 1] & 0x01U) != 0 ? 7U : 9U;
        if (frameLength < headerLength || frameLength > size - offset) break;
        samples += (static_cast<std::uint64_t>(data[offset + 6] & 0x03U) + 1ULL) *
            kHidGstAacSamplesPerRawBlock;
        offset += frameLength;
    }
    return samples != 0 && offset == size
        ? std::optional<std::uint64_t>(samples)
        : std::nullopt;
}

inline std::optional<std::uint64_t> hidGstLoasSamplesInChunk(
    const std::uint8_t* data, std::size_t size)
{
    if (data == nullptr || size == 0) return std::nullopt;
    std::size_t offset = 0;
    std::uint64_t samples = 0;
    while (offset + 3 <= size) {
        if (data[offset] != 0x56 || (data[offset + 1] & 0xE0U) != 0xE0U) break;
        const auto payloadBytes =
            (static_cast<std::size_t>(data[offset + 1] & 0x1FU) << 8U) |
            static_cast<std::size_t>(data[offset + 2]);
        const auto frameBytes = 3U + payloadBytes;
        if (frameBytes <= 3U || frameBytes > size - offset) break;
        // The current HID LOAS contract carries one 1024-sample AAC raw data
        // block per AudioMuxElement. Count complete transport frames instead
        // of deriving duration from seqDelta or packet count.
        samples += kHidGstAacSamplesPerRawBlock;
        offset += frameBytes;
    }
    return samples != 0 && offset == size
        ? std::optional<std::uint64_t>(samples)
        : std::nullopt;
}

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

// Phase debt may remain after the encoded queues have drained because the
// sink/PTS timeline can still be behind the latest device cursor. Keep this
// predicate independent of Gst objects so the recovery boundary is testable:
// a recent WouldBlock suppresses the debt episode, while an old cumulative
// counter does not.
inline bool hidGstAudioPhaseDebtEligible(
    bool warmed,
    bool continuous,
    bool sinkHealthy,
    bool queuesEmpty,
    bool recentBackpressure,
    std::uint64_t packetAgeMs,
    std::uint64_t phaseDebtUs)
{
    return warmed && continuous && sinkHealthy && queuesEmpty &&
        !recentBackpressure && packetAgeMs <= 250ULL &&
        phaseDebtUs >= nearcast::media::AudioLatencyPolicy::kMaxQueueAgeMs *
            1000ULL;
}

// cast.setRenderFps is a presentation-throttle compatibility control. It is
// intentionally not a decoder cap and does not rewrite buffer timestamps.
inline std::uint64_t hidGstVideoThrottleTimeNs(std::uint32_t fps)
{
    return fps == 0 ? 0 : kGstSecondNs / fps;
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

// Derive the current sample cursor from the shared monotonic clock.  The
// common session lead is already part of firstAbsoluteTargetNs; only the
// optional audio-only delay is added here.  Keeping this independent from the
// renderer's low-frequency status tick prevents a stale diagnostic snapshot
// from looking like a real A/V stall.
inline std::uint64_t hidGstAudioPlayedSamples(
    std::uint64_t sharedClockNowNs,
    std::uint64_t firstAbsoluteTargetNs,
    std::uint64_t audioOnlyDelayNs,
    std::uint64_t submittedSamples,
    std::uint32_t sampleRate)
{
    const auto maximum = std::numeric_limits<std::uint64_t>::max() - 1ULL;
    const auto target = firstAbsoluteTargetNs > maximum -
            std::min(audioOnlyDelayNs, maximum)
        ? maximum
        : firstAbsoluteTargetNs + audioOnlyDelayNs;
    if (firstAbsoluteTargetNs == 0 || sharedClockNowNs <= target) {
        return 0;
    }
    const auto elapsedNs = sharedClockNowNs - target;
    const auto rate = std::max<std::uint32_t>(1, sampleRate);
    const auto seconds = elapsedNs / kGstSecondNs;
    const auto remainderNs = elapsedNs % kGstSecondNs;
    const auto wholeSamples = seconds > maximum / rate
        ? maximum
        : seconds * rate;
    const auto fractionalSamples = remainderNs * rate / kGstSecondNs;
    const auto elapsedSamples = wholeSamples > maximum - fractionalSamples
        ? maximum
        : wholeSamples + fractionalSamples;
    return std::min(submittedSamples, elapsedSamples);
}

// The audio PLL slightly changes each AU duration.  Use the accumulated
// corrected timeline for diagnostics instead of converting wall-clock time
// with a fixed sample rate; otherwise the displayed playback cursor slowly
// diverges from the PTS actually handed to GstAudioBaseSink.
inline std::uint64_t hidGstAudioPlayedSamplesFromTimeline(
    std::uint64_t sharedClockNowNs,
    std::uint64_t firstAbsoluteTargetNs,
    std::uint64_t lastAbsoluteEndNs,
    std::uint64_t audioOnlyDelayNs,
    std::uint64_t submittedSamples,
    std::uint32_t sampleRate)
{
    if (lastAbsoluteEndNs <= firstAbsoluteTargetNs) {
        return hidGstAudioPlayedSamples(
            sharedClockNowNs, firstAbsoluteTargetNs, audioOnlyDelayNs,
            submittedSamples, sampleRate);
    }
    const auto maximum = std::numeric_limits<std::uint64_t>::max() - 1ULL;
    const auto target = firstAbsoluteTargetNs > maximum -
            std::min(audioOnlyDelayNs, maximum)
        ? maximum
        : firstAbsoluteTargetNs + audioOnlyDelayNs;
    if (sharedClockNowNs <= target) return 0;
    const auto elapsed = sharedClockNowNs - target;
    const auto timeline = lastAbsoluteEndNs - firstAbsoluteTargetNs;
    const auto played = static_cast<long double>(submittedSamples) *
        static_cast<long double>(elapsed) / static_cast<long double>(timeline);
    return std::min(
        submittedSamples,
        static_cast<std::uint64_t>(std::max<long double>(0.0L, std::floor(played))));
}

} // namespace nearcast::media::gstreamer
