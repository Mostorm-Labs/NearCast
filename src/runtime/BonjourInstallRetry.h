#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace nearcast::runtime {

inline constexpr std::uint32_t kMsiInstallSuccess = 0;
inline constexpr std::uint32_t kMsiInstallAlreadyRunning = 1618;
inline constexpr std::uint32_t kMsiInstallSuccessRebootInitiated = 1641;
inline constexpr std::uint32_t kMsiInstallSuccessRebootRequired = 3010;

struct BonjourInstallerAttempt {
    bool finished = false;
    std::uint32_t exitCode = 0;
};

enum class BonjourInstallRetryEventKind {
    AttemptStarting,
    AttemptFinished,
    BusyImmediateProbe,
    RetryWaiting,
    BusyDelayedProbe,
    ReadyAfterInstall,
    InstallerFailed,
    ServiceUnavailableAfterInstall,
    BusyRetriesExhausted,
};

struct BonjourInstallRetryEvent {
    BonjourInstallRetryEventKind kind = BonjourInstallRetryEventKind::AttemptStarting;
    std::size_t attempt = 0;
    std::size_t maximumAttempts = 0;
    std::uint32_t exitCode = 0;
    std::uint32_t delayMilliseconds = 0;
    bool installerFinished = false;
    bool serviceReady = false;
};

enum class BonjourInstallRetryFailure {
    None,
    InstallerDidNotFinish,
    InstallerFailed,
    ServiceUnavailableAfterInstall,
    BusyRetriesExhausted,
};

struct BonjourInstallRetryResult {
    bool success = false;
    std::size_t attempts = 0;
    std::uint32_t lastExitCode = 0;
    BonjourInstallRetryFailure failure = BonjourInstallRetryFailure::None;
};

struct BonjourInstallRetryCallbacks {
    std::function<BonjourInstallerAttempt(std::size_t attempt, std::size_t maximumAttempts)> install;
    // Read-only readiness probe used after MSI 1618.
    std::function<bool()> serviceReady;
    // Optional post-success verification that may start a compatible stopped service.
    // Falls back to serviceReady when not supplied.
    std::function<bool()> serviceReadyAfterInstall;
    std::function<void(std::uint32_t delayMilliseconds)> sleep;
    std::function<void(const BonjourInstallRetryEvent& event)> observe;
};

bool IsMsiInstallSuccess(std::uint32_t exitCode) noexcept;

BonjourInstallRetryResult RunBonjourInstallWithRetry(
    const std::vector<std::uint32_t>& retryDelaysMilliseconds,
    const BonjourInstallRetryCallbacks& callbacks);

} // namespace nearcast::runtime
