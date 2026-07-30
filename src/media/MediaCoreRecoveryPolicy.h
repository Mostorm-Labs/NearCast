#pragma once

#include <chrono>
#include <cstdint>

namespace nearcast::media {

enum class MediaCoreRecoveryAction {
    None,
    SwitchToLatestIdr,
    AwaitIdrHard,
};

struct MediaCoreRecoveryObservation {
    bool enabled = false;
    bool externalRequest = false;
    bool hasLaterIdr = false;
    std::uint64_t latencyBudgetMs = 0;
    // Queue recovery is deliberately hysteretic.  A decoder/Present call can
    // occasionally hold the worker for one expensive frame; that is not by
    // itself evidence that the encoded stream needs a decoder flush.  Require
    // the high-water condition to persist for this long before acting.
    std::uint64_t highWaterHoldMs = 0;
    std::uint64_t frontLateMs = 0;
    std::uint64_t queueSpanMs = 0;
};

// Product-level queue recovery policy. Supplying the clock explicitly keeps
// cooldown behavior and latency-budget decisions deterministic in tests.
class MediaCoreRecoveryPolicy {
public:
    using Clock = std::chrono::steady_clock;

    void reset()
    {
        cooldownUntil_ = {};
        clearCandidate();
    }

    void clearCandidate()
    {
        overBudgetSince_ = {};
    }

    void beginCooldown(Clock::time_point now, std::chrono::milliseconds duration)
    {
        cooldownUntil_ = now + duration;
        overBudgetSince_ = {};
    }

    bool coolingDown(Clock::time_point now) const
    {
        return cooldownUntil_.time_since_epoch().count() != 0 &&
            now < cooldownUntil_;
    }

    MediaCoreRecoveryAction observe(
        const MediaCoreRecoveryObservation& observation,
        Clock::time_point now)
    {
        if (!observation.enabled || coolingDown(now)) {
            if (!observation.enabled) {
                overBudgetSince_ = {};
            }
            return MediaCoreRecoveryAction::None;
        }

        // queueSpan is the media-time coverage of the encoded FIFO, not the
        // amount by which its front is late relative to the wall clock.  A
        // bursty producer can legitimately leave several hundred
        // milliseconds of media queued while the front AU is still due on
        // time.  Treating that span as lateness causes a needless flush and
        // creates the very video hole this policy is meant to repair.  Soft
        // recovery therefore requires real front lateness; queueSpan remains
        // available for diagnostics and memory-hard-limit handling in
        // MediaCore.
        const bool overBudget =
            observation.latencyBudgetMs != 0 &&
            observation.frontLateMs >= observation.latencyBudgetMs;
        if (!observation.externalRequest) {
            if (!overBudget) {
                overBudgetSince_ = {};
                return MediaCoreRecoveryAction::None;
            }
            if (overBudgetSince_.time_since_epoch().count() == 0) {
                overBudgetSince_ = now;
            }
            if (now - overBudgetSince_ <
                std::chrono::milliseconds(observation.highWaterHoldMs)) {
                return MediaCoreRecoveryAction::None;
            }
        }
        // External/explicit requests are integrity faults, not a transient
        // performance observation.  They intentionally bypass the hold.
        overBudgetSince_ = {};
        return observation.hasLaterIdr
            ? MediaCoreRecoveryAction::SwitchToLatestIdr
            : MediaCoreRecoveryAction::AwaitIdrHard;
    }

private:
    Clock::time_point cooldownUntil_{};
    Clock::time_point overBudgetSince_{};
};

} // namespace nearcast::media
