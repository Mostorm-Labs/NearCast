#pragma once

#include <chrono>
#include <cctype>
#include <cstdint>
#include <string_view>

namespace nearcast::media::gstreamer {

// Audio device failures are recoverable only when GStreamer identifies the
// WASAPI sink (or its hid-audio-sink wrapper) as the owner of the error.  A
// parser/decoder/caps error must still end the session; rebuilding the sink
// cannot repair malformed encoded media.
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
        if (match) {
            return true;
        }
    }
    return false;
}

inline bool isAudioSinkMessageSource(std::string_view source) noexcept
{
    return audioRecoveryContainsInsensitive(source, "hid-audio-sink") ||
        audioRecoveryContainsInsensitive(source, "wasapisink") ||
        audioRecoveryContainsInsensitive(source, "wasapi");
}

inline bool isRecoverableAudioSinkError(
    std::string_view source,
    std::string_view reason) noexcept
{
    if (!isAudioSinkMessageSource(source)) {
        return false;
    }

    // These errors originate upstream of the device and cannot be repaired by
    // reopening WASAPI.  Keep them on the normal session-fatal path.
    return !audioRecoveryContainsInsensitive(reason, "not-negotiated") &&
        !audioRecoveryContainsInsensitive(reason, "not negotiated") &&
        !audioRecoveryContainsInsensitive(reason, "caps") &&
        !audioRecoveryContainsInsensitive(reason, "decoder") &&
        !audioRecoveryContainsInsensitive(reason, "aacparse");
}

// A HID transport can deliver a valid AAC burst after a quiet interval.  The
// device/media timestamp and AAC sample cadence remain usable in that case;
// flushing appsrc or re-prerolling WASAPI only creates an avoidable silence
// window.  Keep arrival-gap as an observation in MediaCore, but do not turn it
// into a Gst branch re-anchor.  Other reasons still use the existing explicit
// branch-boundary path until a separate recovery policy decides otherwise.
inline bool shouldReanchorAudioBranch(std::string_view reason) noexcept
{
    return reason != "arrival-gap";
}

struct AudioBranchRecoveryState {
    static constexpr std::uint32_t kMaxAttempts = 3;

    std::uint32_t attempts = 0;
    bool inProgress = false;

    bool begin() noexcept
    {
        if (inProgress || attempts >= kMaxAttempts) {
            return false;
        }
        inProgress = true;
        ++attempts;
        return true;
    }

    void complete() noexcept
    {
        inProgress = false;
    }
};

struct AudioBranchClockSnapshot {
    std::uintptr_t clockIdentity = 0;
    std::uint64_t baseTime = 0;
};

inline bool audioBranchPreservesSharedClock(
    const AudioBranchClockSnapshot& before,
    const AudioBranchClockSnapshot& after) noexcept
{
    return before.clockIdentity == after.clockIdentity &&
        before.baseTime == after.baseTime;
}

enum class PipelinePlayingAction {
    None,
    RequestPlaying,
    FailSession,
};

// A HID GStreamer bundle has no product-level PAUSED mode once media has
// arrived.  Keep the state recovery policy independent of Gst types so it can
// be tested without loading the runtime.  The control thread samples this
// state, requests PLAYING without waiting, and lets NearCast rebuild the
// session if a sink keeps the shared pipeline paused for too long.
struct PipelinePlayingWatchdog {
    static constexpr auto kRetryInterval = std::chrono::milliseconds(250);
    static constexpr auto kFailureTimeout = std::chrono::seconds(3);

    std::chrono::steady_clock::time_point pausedSince{};
    std::chrono::steady_clock::time_point lastRequest{};
    std::uint32_t requests = 0;

    void reset() noexcept
    {
        pausedSince = {};
        lastRequest = {};
        requests = 0;
    }

    PipelinePlayingAction observe(
        bool activeMedia,
        bool playing,
        std::chrono::steady_clock::time_point now) noexcept
    {
        if (!activeMedia || playing) {
            reset();
            return PipelinePlayingAction::None;
        }
        if (pausedSince.time_since_epoch().count() == 0) {
            pausedSince = now;
        }
        if (now - pausedSince >= kFailureTimeout) {
            return PipelinePlayingAction::FailSession;
        }
        if (lastRequest.time_since_epoch().count() == 0 ||
            now - lastRequest >= kRetryInterval) {
            lastRequest = now;
            ++requests;
            return PipelinePlayingAction::RequestPlaying;
        }
        return PipelinePlayingAction::None;
    }
};

} // namespace nearcast::media::gstreamer
