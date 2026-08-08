#pragma once

#include <chrono>
#include <cstdint>

namespace nearcast::media {

// One policy object owns the audio latency budget used by MediaCore and the
// clocked Gst audio branch. Keeping the values together prevents independent
// recovery thresholds from creating flush/rephase storms.
struct AudioLatencyPolicy {
    static constexpr std::uint64_t kMaxQueueAgeMs = 500;
    static constexpr std::uint64_t kTargetQueueAgeMs = 300;
    static constexpr std::uint64_t kMinimumRecoveryIntervalMs = 1000;

    static constexpr std::uint64_t kGstIngressMaxMs = 300;
    static constexpr std::uint64_t kMfIngressMaxMs = 1000;
    static constexpr std::uint64_t kGstIngressMaxBytes = 2ULL * 1024ULL * 1024ULL;
    static constexpr std::uint64_t kMfIngressMaxBytes = 4ULL * 1024ULL * 1024ULL;
    static constexpr std::uint64_t kGstQueueCapMs = 350;

    static constexpr auto maxQueueAge() noexcept
    {
        return std::chrono::milliseconds(kMaxQueueAgeMs);
    }

    static constexpr auto minimumRecoveryInterval() noexcept
    {
        return std::chrono::milliseconds(kMinimumRecoveryIntervalMs);
    }
};

} // namespace nearcast::media
