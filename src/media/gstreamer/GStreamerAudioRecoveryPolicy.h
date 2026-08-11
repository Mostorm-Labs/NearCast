#pragma once

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace nearcast::media::gstreamer {

enum class DefaultRenderEndpointAction {
    None,
    Retry,
    RecoverActiveStream,
    RebuildBeforeOpen,
};

// Endpoint notifications are only hints: Windows can deliver the callback
// before GetDefaultAudioEndpoint observes the replacement device.  Keep a
// failed query pending, ignore an unchanged endpoint, and route an actual
// change through the existing branch recovery/lifecycle fences.
inline DefaultRenderEndpointAction defaultRenderEndpointAction(
    bool querySucceeded,
    std::string_view configuredEndpointId,
    std::string_view observedEndpointId,
    bool activeStream) noexcept
{
    if (!querySucceeded || observedEndpointId.empty()) {
        return DefaultRenderEndpointAction::Retry;
    }
    if (configuredEndpointId == observedEndpointId) {
        return DefaultRenderEndpointAction::None;
    }
    return activeStream
        ? DefaultRenderEndpointAction::RecoverActiveStream
        : DefaultRenderEndpointAction::RebuildBeforeOpen;
}

inline bool audioRecoveryContainsInsensitive(
    std::string_view value,
    std::string_view needle) noexcept
{
    if (needle.empty() || value.size() < needle.size()) {
        return false;
    }
    for (std::size_t offset = 0; offset + needle.size() <= value.size(); ++offset) {
        bool match = true;
        for (std::size_t index = 0; index < needle.size(); ++index) {
            const auto lhs = static_cast<unsigned char>(value[offset + index]);
            const auto rhs = static_cast<unsigned char>(needle[index]);
            if (std::tolower(lhs) != std::tolower(rhs)) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

inline bool isAudioSinkMessageSource(std::string_view source) noexcept
{
    return audioRecoveryContainsInsensitive(source, "hid-audio-sink") ||
        audioRecoveryContainsInsensitive(source, "wasapi2sink") ||
        audioRecoveryContainsInsensitive(source, "wasapisink") ||
        audioRecoveryContainsInsensitive(source, "wasapi");
}

// Only endpoint-owned failures are branch-recoverable. Parser, decoder and
// caps failures are session-fatal because rebuilding WASAPI cannot repair the
// encoded stream.
inline bool isRecoverableAudioSinkError(
    std::string_view source,
    std::string_view reason) noexcept
{
    if (!isAudioSinkMessageSource(source)) return false;
    return !audioRecoveryContainsInsensitive(reason, "not-negotiated") &&
        !audioRecoveryContainsInsensitive(reason, "not negotiated") &&
        !audioRecoveryContainsInsensitive(reason, "caps") &&
        !audioRecoveryContainsInsensitive(reason, "decoder") &&
        !audioRecoveryContainsInsensitive(reason, "aacparse");
}

// Existing MediaCore timestamp/sequence observations must not rebuild the
// Gst parser, decoder or WASAPI sink. The marked AAC AU performs a cheap
// audio-only flush/re-anchor in the feeder instead.
inline bool isOrdinaryAudioTimelineReason(std::string_view reason) noexcept
{
    return reason == "arrival-gap" || reason == "cursor-mismatch" ||
        reason == "sequence-gap" || reason == "timeline-discontinuity" ||
        reason == "packet-gap" || reason == "explicit" ||
        reason == "audio-latency-catchup";
}

struct AudioBranchRecoveryState {
    static constexpr std::uint32_t kMaxAttempts = 3;

    std::uint32_t attempts = 0;
    bool inProgress = false;

    bool begin() noexcept
    {
        if (inProgress || attempts >= kMaxAttempts) return false;
        inProgress = true;
        ++attempts;
        return true;
    }

    void complete(bool resetBudget = false) noexcept
    {
        inProgress = false;
        if (resetBudget) attempts = 0;
    }
    void reset() noexcept
    {
        attempts = 0;
        inProgress = false;
    }
};

} // namespace nearcast::media::gstreamer
