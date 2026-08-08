#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>

namespace nearcast::media {

inline std::int64_t deltaU64AsI64(std::uint64_t value, std::uint64_t base)
{
    constexpr auto kMax = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (value >= base) {
        return static_cast<std::int64_t>(std::min(value - base, kMax));
    }
    return -static_cast<std::int64_t>(std::min(base - value, kMax));
}

inline std::uint64_t extendSeq32(std::uint32_t seq,
                                 std::uint32_t lastSeq,
                                 std::uint64_t lastExtended)
{
    const std::int64_t delta = static_cast<std::int32_t>(seq - lastSeq);
    if (delta >= 0) {
        return lastExtended + static_cast<std::uint64_t>(delta);
    }

    const auto backwards = static_cast<std::uint64_t>(-delta);
    return backwards > lastExtended ? 0 : lastExtended - backwards;
}

inline std::uint64_t samplesToUs(std::uint64_t samples, std::uint32_t sampleRate)
{
    if (sampleRate == 0) {
        return 0;
    }
    return (samples * 1000000ULL) / sampleRate;
}

inline double driftPpm(std::int64_t cursorDeltaUs, std::uint64_t mediaDeltaUs)
{
    if (mediaDeltaUs == 0) {
        return 0.0;
    }
    return ((static_cast<double>(cursorDeltaUs) / static_cast<double>(mediaDeltaUs)) - 1.0) *
        1000000.0;
}

enum class AudioTimelineDiscontinuity {
    None,
    Explicit,
    SequenceGap,
    ArrivalGap,
    CursorMismatch,
};

inline const char* audioTimelineDiscontinuityName(AudioTimelineDiscontinuity reason)
{
    switch (reason) {
    case AudioTimelineDiscontinuity::Explicit:
        return "explicit";
    case AudioTimelineDiscontinuity::SequenceGap:
        return "sequence-gap";
    case AudioTimelineDiscontinuity::ArrivalGap:
        return "arrival-gap";
    case AudioTimelineDiscontinuity::CursorMismatch:
        return "cursor-mismatch";
    case AudioTimelineDiscontinuity::None:
    default:
        return "none";
    }
}

struct AudioTimelinePacketResult {
    bool accepted = true;
    bool reset = false;
    std::uint64_t mediaUs = 0;
    std::int64_t cursorErrorUs = 0;
    AudioTimelineDiscontinuity discontinuity = AudioTimelineDiscontinuity::None;
};

// Tracks the media clock represented by fixed-size AAC packets. The caller
// supplies arrival time so discontinuity handling is deterministic in tests.
// A discontinuity re-anchors both the media mapping and the drift estimator;
// duplicate or backwards packets are rejected without perturbing the anchor.
class AudioTimelineState {
public:
    using Clock = std::chrono::steady_clock;

    static constexpr std::uint32_t kDefaultSampleRate = 48000;
    static constexpr std::uint64_t kSamplesPerPacket = 1024;
    static constexpr std::uint64_t kDriftWindowUs = 5ULL * 60ULL * 1000000ULL;
    static constexpr std::uint64_t kCursorMismatchUs = 100000ULL;
    static constexpr auto kArrivalGap = std::chrono::seconds(1);

    void reset()
    {
        *this = {};
    }

    void open(std::uint32_t nextStreamId, std::uint32_t nextSampleRate)
    {
        reset();
        streamId = nextStreamId;
        sampleRate = nextSampleRate == 0 ? kDefaultSampleRate : nextSampleRate;
    }

    void close(std::uint32_t closingStreamId)
    {
        if (streamId == closingStreamId) {
            reset();
        }
    }

    AudioTimelinePacketResult notePacket(
        std::uint32_t packetStreamId,
        std::uint32_t seq,
        std::uint64_t cursorUs,
        bool explicitDiscontinuity,
        Clock::time_point arrival = Clock::now(),
        // A bounded ingress queue can discard several consecutive packets as
        // one local overload incident. Its first retained packet is marked
        // explicit by MediaCore; while that incident is still draining, later
        // sequence gaps describe the same loss and must only re-anchor this
        // timeline, not repeatedly reset the renderer.
        bool suppressImplicitReset = false,
        bool sourceTimestampValid = true)
    {
        AudioTimelinePacketResult result;
        result.mediaUs = lastMediaUs;
        if (streamId != 0 && packetStreamId != streamId) {
            result.accepted = false;
            return result;
        }

        if (!active) {
            anchor(packetStreamId, seq, cursorUs, arrival);
            result.mediaUs = cursorUs;
            if (explicitDiscontinuity) {
                result.reset = true;
                result.discontinuity = AudioTimelineDiscontinuity::Explicit;
            }
            return result;
        }

        // An explicit discontinuity starts a new sequence domain even when
        // the producer restarts its counter at the same (or a lower) value.
        // Check it before duplicate/backward classification so a legitimate
        // source restart cannot leave the audio path permanently rejecting
        // packets from the new timeline.
        if (explicitDiscontinuity) {
            anchor(packetStreamId, seq, cursorUs, arrival);
            result.reset = true;
            result.mediaUs = cursorUs;
            result.discontinuity = AudioTimelineDiscontinuity::Explicit;
            return result;
        }

        const std::uint32_t sequenceDelta = seq - lastSeq;
        if (sequenceDelta == 0 || sequenceDelta >= 0x80000000U) {
            result.accepted = false;
            return result;
        }

        const auto extended =
            lastExtendedSeq + static_cast<std::uint64_t>(sequenceDelta);
        const auto predictedMediaUs =
            anchorCursorUs + samplesToUs(extended * kSamplesPerPacket, sampleRate);
        const bool hasSourceTimestamp = sourceTimestampValid;
        result.cursorErrorUs = hasSourceTimestamp
            ? deltaU64AsI64(cursorUs, predictedMediaUs)
            : 0;

        AudioTimelineDiscontinuity reason = AudioTimelineDiscontinuity::None;
        if (sequenceDelta != 1) {
            reason = AudioTimelineDiscontinuity::SequenceGap;
        } else if (arrival > lastArrival && arrival - lastArrival > kArrivalGap) {
            reason = AudioTimelineDiscontinuity::ArrivalGap;
        } else if (hasSourceTimestamp &&
                   magnitude(result.cursorErrorUs) > kCursorMismatchUs) {
            reason = AudioTimelineDiscontinuity::CursorMismatch;
        }

        if (reason != AudioTimelineDiscontinuity::None) {
            anchor(packetStreamId, seq, cursorUs, arrival);
            result.mediaUs = cursorUs;
            if (suppressImplicitReset) {
                return result;
            }
            result.reset = true;
            result.discontinuity = reason;
            return result;
        }

        lastSeq = seq;
        lastExtendedSeq = extended;
        lastArrival = arrival;
        // The packet timestamp is sampled from the device's own media clock
        // and is therefore the primary A/V timeline.  The sequence-derived
        // value is retained only as a continuity/drift check (and as the
        // fallback for legacy packets that carry a zero timestamp).
        const auto timestampMediaUs = hasSourceTimestamp ? cursorUs : predictedMediaUs;
        lastMediaUs = timestampMediaUs;
        lastCursorUs = cursorUs;
        if (hasSourceTimestamp) {
            updateDrift(predictedMediaUs, cursorUs);
        }
        result.mediaUs = timestampMediaUs;
        return result;
    }

    std::uint64_t mediaUsFromPlaybackFrames(
        std::uint64_t playedFrames,
        std::uint32_t playbackSampleRate) const
    {
        if (!active) {
            return 0;
        }
        return anchorCursorUs + samplesToUs(
            playedFrames,
            playbackSampleRate == 0 ? sampleRate : playbackSampleRate);
    }

    std::uint32_t streamId = 0;
    std::uint32_t sampleRate = kDefaultSampleRate;
    bool active = false;
    std::uint32_t firstSeq = 0;
    std::uint32_t lastSeq = 0;
    std::uint64_t lastExtendedSeq = 0;
    std::uint64_t anchorCursorUs = 0;
    std::uint64_t lastMediaUs = 0;
    std::uint64_t lastCursorUs = 0;
    bool hasDriftStart = false;
    std::uint64_t firstDriftMediaUs = 0;
    std::uint64_t firstDriftCursorUs = 0;
    bool driftValid = false;
    double driftPpm = 0.0;

private:
    static std::uint64_t magnitude(std::int64_t value)
    {
        if (value >= 0) {
            return static_cast<std::uint64_t>(value);
        }
        return static_cast<std::uint64_t>(-(value + 1)) + 1ULL;
    }

    void anchor(std::uint32_t packetStreamId,
                std::uint32_t seq,
                std::uint64_t cursorUs,
                Clock::time_point arrival)
    {
        active = true;
        streamId = packetStreamId;
        firstSeq = seq;
        lastSeq = seq;
        lastExtendedSeq = 0;
        anchorCursorUs = cursorUs;
        lastMediaUs = cursorUs;
        lastCursorUs = cursorUs;
        lastArrival = arrival;
        hasDriftStart = true;
        firstDriftMediaUs = cursorUs;
        firstDriftCursorUs = cursorUs;
        driftValid = false;
        driftPpm = 0.0;
    }

    void updateDrift(std::uint64_t mediaUs, std::uint64_t cursorUs)
    {
        if (!hasDriftStart ||
            mediaUs < firstDriftMediaUs ||
            mediaUs - firstDriftMediaUs > kDriftWindowUs) {
            hasDriftStart = true;
            firstDriftMediaUs = mediaUs;
            firstDriftCursorUs = cursorUs;
            driftValid = false;
            driftPpm = 0.0;
            return;
        }

        const auto mediaDeltaUs = mediaUs - firstDriftMediaUs;
        if (mediaDeltaUs < 1000000ULL) {
            driftValid = false;
            driftPpm = 0.0;
            return;
        }

        const auto cursorDeltaUs = deltaU64AsI64(cursorUs, firstDriftCursorUs);
        driftPpm = nearcast::media::driftPpm(cursorDeltaUs, mediaDeltaUs);
        driftValid = true;
    }

    Clock::time_point lastArrival{};
};

} // namespace nearcast::media
