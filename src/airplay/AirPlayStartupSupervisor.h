#pragma once

#include <cstdint>
#include <functional>

namespace nearcast::airplay {

inline constexpr std::uint32_t kBonjourRecoveryProbeIntervalMilliseconds = 30000;

struct AirPlayBackendStartAttempt {
    bool success = false;
    std::uint32_t errorCode = 0;
};

enum class AirPlayStartupOutcome {
    Started,
    BackendStartFailed,
    Stopped,
};

struct AirPlayStartupResult {
    AirPlayStartupOutcome outcome = AirPlayStartupOutcome::Stopped;
    bool recoveredByReadOnlyProbe = false;
    std::uint32_t backendErrorCode = 0;
};

struct AirPlayStartupCallbacks {
    // May install or start Bonjour. It is invoked exactly once.
    std::function<bool()> ensureDependency;
    // Read-only version and service-state probe used after the initial ensure fails.
    std::function<bool()> probeDependency;
    // Returns true after the interval elapses, or false when shutdown interrupts the wait.
    std::function<bool(std::uint32_t delayMilliseconds)> waitForProbe;
    // Invoked exactly once after the dependency becomes ready.
    std::function<AirPlayBackendStartAttempt()> startBackend;
    // Optional notification used to publish starting state before dependency work blocks.
    std::function<void()> startupPending;
};

AirPlayStartupResult RunAirPlayStartupSupervisor(const AirPlayStartupCallbacks& callbacks);

} // namespace nearcast::airplay
