#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>
#include <mutex>

namespace nearcast::media::gstreamer {

// Session-scoped device-clock mapping shared by the split audio/video Gst
// pipelines.  It produces an absolute GstClock target; each branch subtracts
// its own pipeline base-time afterwards.
class HidGstSessionClock {
public:
    static constexpr std::uint64_t kNoTime =
        std::numeric_limits<std::uint64_t>::max();
    static constexpr std::uint64_t kFatalClockJumpNs = 2'000'000'000ULL;

    explicit HidGstSessionClock(std::uint32_t playoutDelayMs = 300)
    {
        reset(playoutDelayMs);
    }

    void reset(std::uint32_t playoutDelayMs, std::uint64_t sessionSerial = 1)
    {
        std::lock_guard<std::mutex> lock(anchorMutex_);
        revision_.fetch_add(1, std::memory_order_acq_rel);
        anchored_.store(false, std::memory_order_release);
        sessionSerial_.store(sessionSerial, std::memory_order_relaxed);
        sourceAnchorUs_.store(0, std::memory_order_relaxed);
        targetAnchorClockNs_.store(0, std::memory_order_relaxed);
        playoutDelayNs_.store(
            static_cast<std::uint64_t>(playoutDelayMs) * 1'000'000ULL,
            std::memory_order_relaxed);
        revision_.fetch_add(1, std::memory_order_release);
    }

    std::uint64_t absoluteTargetNs(
        std::uint64_t sourceTimestampUs,
        std::uint64_t sharedClockNowNs,
        std::uint64_t expectedSessionSerial = 0)
    {
        if (expectedSessionSerial == 0) {
            expectedSessionSerial = sessionSerial_.load(std::memory_order_acquire);
        }
        if (sessionSerial_.load(std::memory_order_acquire) != expectedSessionSerial) {
            return kNoTime;
        }
        if (!anchored_.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lock(anchorMutex_);
            if (sessionSerial_.load(std::memory_order_relaxed) !=
                expectedSessionSerial) {
                return kNoTime;
            }
            if (!anchored_.load(std::memory_order_relaxed)) {
                revision_.fetch_add(1, std::memory_order_acq_rel);
                sourceAnchorUs_.store(sourceTimestampUs, std::memory_order_relaxed);
                targetAnchorClockNs_.store(
                    saturatingAdd(
                        sharedClockNowNs,
                        playoutDelayNs_.load(std::memory_order_relaxed)),
                    std::memory_order_relaxed);
                anchored_.store(true, std::memory_order_release);
                revision_.fetch_add(1, std::memory_order_release);
            }
        }
        std::uint64_t sourceAnchorUs = 0;
        std::uint64_t targetAnchorClockNs = 0;
        for (;;) {
            const auto before = revision_.load(std::memory_order_acquire);
            if ((before & 1ULL) != 0) continue;
            const auto serial = sessionSerial_.load(std::memory_order_relaxed);
            const auto valid = anchored_.load(std::memory_order_relaxed);
            sourceAnchorUs = sourceAnchorUs_.load(std::memory_order_relaxed);
            targetAnchorClockNs = targetAnchorClockNs_.load(std::memory_order_relaxed);
            const auto after = revision_.load(std::memory_order_acquire);
            if (before == after && (after & 1ULL) == 0) {
                if (!valid || serial != expectedSessionSerial) return kNoTime;
                break;
            }
        }
        if (sourceTimestampUs >= sourceAnchorUs) {
            return saturatingAdd(
                targetAnchorClockNs,
                saturatingMultiplyUs(sourceTimestampUs - sourceAnchorUs));
        }
        const auto backwardsNs = saturatingMultiplyUs(
            sourceAnchorUs - sourceTimestampUs);
        return backwardsNs >= targetAnchorClockNs
            ? 0
            : targetAnchorClockNs - backwardsNs;
    }

    // Install a phase mapping established by the session owner.  Branches
    // have independent Gst base-times, but must use the same absolute
    // device-cursor target.  This operation is intentionally small and
    // lock-protected so a feeder can publish the mapping without touching
    // the other branch's pipeline.
    void setAnchor(
        std::uint64_t sourceAnchorUs,
        std::uint64_t targetAnchorClockNs,
        std::uint64_t sessionSerial)
    {
        std::lock_guard<std::mutex> lock(anchorMutex_);
        revision_.fetch_add(1, std::memory_order_acq_rel);
        sessionSerial_.store(sessionSerial, std::memory_order_relaxed);
        sourceAnchorUs_.store(sourceAnchorUs, std::memory_order_relaxed);
        targetAnchorClockNs_.store(targetAnchorClockNs, std::memory_order_relaxed);
        anchored_.store(true, std::memory_order_release);
        revision_.fetch_add(1, std::memory_order_release);
    }

    static std::uint64_t branchPtsNs(
        std::uint64_t absoluteTargetNs,
        std::uint64_t pipelineBaseTimeNs)
    {
        return absoluteTargetNs > pipelineBaseTimeNs
            ? absoluteTargetNs - pipelineBaseTimeNs
            : 0;
    }

    bool anchored() const noexcept
    {
        return anchored_.load(std::memory_order_acquire);
    }
    std::uint64_t sourceAnchorUs() const noexcept
    {
        return sourceAnchorUs_.load(std::memory_order_relaxed);
    }
    std::uint64_t targetAnchorClockNs() const noexcept
    {
        return targetAnchorClockNs_.load(std::memory_order_relaxed);
    }
    std::uint64_t playoutDelayNs() const noexcept
    {
        return playoutDelayNs_.load(std::memory_order_relaxed);
    }
    std::uint64_t currentTargetNs(std::uint64_t sharedClockNowNs) const noexcept
    {
        return saturatingAdd(
            sharedClockNowNs,
            playoutDelayNs_.load(std::memory_order_relaxed));
    }
    std::uint64_t sessionSerial() const noexcept
    {
        return sessionSerial_.load(std::memory_order_acquire);
    }

    bool fatalRegression(std::uint64_t previousUs, std::uint64_t currentUs) const
    {
        return previousUs > currentUs &&
            saturatingMultiplyUs(previousUs - currentUs) > kFatalClockJumpNs;
    }

    bool fatalJump(std::uint64_t previousUs, std::uint64_t currentUs) const
    {
        const auto deltaUs = previousUs >= currentUs
            ? previousUs - currentUs : currentUs - previousUs;
        return saturatingMultiplyUs(deltaUs) > kFatalClockJumpNs;
    }

private:
    static std::uint64_t saturatingAdd(std::uint64_t lhs, std::uint64_t rhs)
    {
        const auto maximum = kNoTime - 1;
        return lhs > maximum - std::min(rhs, maximum)
            ? maximum
            : lhs + rhs;
    }

    static std::uint64_t saturatingMultiplyUs(std::uint64_t valueUs)
    {
        constexpr std::uint64_t scale = 1000ULL;
        const auto maximum = kNoTime - 1;
        return valueUs > maximum / scale ? maximum : valueUs * scale;
    }

    mutable std::mutex anchorMutex_;
    std::atomic<std::uint64_t> revision_{0};
    std::atomic<bool> anchored_{false};
    std::atomic<std::uint64_t> sessionSerial_{1};
    std::atomic<std::uint64_t> sourceAnchorUs_{0};
    std::atomic<std::uint64_t> targetAnchorClockNs_{0};
    std::atomic<std::uint64_t> playoutDelayNs_{300'000'000ULL};
};

} // namespace nearcast::media::gstreamer
