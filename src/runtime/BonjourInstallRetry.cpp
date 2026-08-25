#include "runtime/BonjourInstallRetry.h"

namespace nearcast::runtime {
namespace {

void Observe(const BonjourInstallRetryCallbacks& callbacks,
             BonjourInstallRetryEventKind kind,
             std::size_t attempt,
             std::size_t maximumAttempts,
             const BonjourInstallerAttempt& installer,
             std::uint32_t delayMilliseconds = 0,
             bool serviceReady = false)
{
    if (!callbacks.observe) {
        return;
    }
    callbacks.observe({
        kind,
        attempt,
        maximumAttempts,
        installer.exitCode,
        delayMilliseconds,
        installer.finished,
        serviceReady,
    });
}

BonjourInstallRetryResult FailureResult(std::size_t attempts,
                                        std::uint32_t lastExitCode,
                                        BonjourInstallRetryFailure failure)
{
    return {false, attempts, lastExitCode, failure};
}

} // namespace

bool IsMsiInstallSuccess(std::uint32_t exitCode) noexcept
{
    return exitCode == kMsiInstallSuccess ||
           exitCode == kMsiInstallSuccessRebootRequired ||
           exitCode == kMsiInstallSuccessRebootInitiated;
}

BonjourInstallRetryResult RunBonjourInstallWithRetry(
    const std::vector<std::uint32_t>& retryDelaysMilliseconds,
    const BonjourInstallRetryCallbacks& callbacks)
{
    if (!callbacks.install || !callbacks.serviceReady || !callbacks.sleep) {
        return FailureResult(0, 0, BonjourInstallRetryFailure::InstallerDidNotFinish);
    }

    const std::size_t maximumAttempts = retryDelaysMilliseconds.size() + 1;
    for (std::size_t attempt = 1; attempt <= maximumAttempts; ++attempt) {
        const BonjourInstallerAttempt emptyAttempt = {};
        Observe(callbacks,
                BonjourInstallRetryEventKind::AttemptStarting,
                attempt,
                maximumAttempts,
                emptyAttempt);

        const BonjourInstallerAttempt installer = callbacks.install(attempt, maximumAttempts);
        Observe(callbacks,
                BonjourInstallRetryEventKind::AttemptFinished,
                attempt,
                maximumAttempts,
                installer);

        if (!installer.finished) {
            Observe(callbacks,
                    BonjourInstallRetryEventKind::InstallerFailed,
                    attempt,
                    maximumAttempts,
                    installer);
            return FailureResult(
                attempt, installer.exitCode, BonjourInstallRetryFailure::InstallerDidNotFinish);
        }

        if (IsMsiInstallSuccess(installer.exitCode)) {
            const bool ready = callbacks.serviceReadyAfterInstall
                ? callbacks.serviceReadyAfterInstall()
                : callbacks.serviceReady();
            Observe(callbacks,
                    ready ? BonjourInstallRetryEventKind::ReadyAfterInstall
                          : BonjourInstallRetryEventKind::ServiceUnavailableAfterInstall,
                    attempt,
                    maximumAttempts,
                    installer,
                    0,
                    ready);
            if (ready) {
                return {true, attempt, installer.exitCode, BonjourInstallRetryFailure::None};
            }
            return FailureResult(attempt,
                                 installer.exitCode,
                                 BonjourInstallRetryFailure::ServiceUnavailableAfterInstall);
        }

        if (installer.exitCode != kMsiInstallAlreadyRunning) {
            Observe(callbacks,
                    BonjourInstallRetryEventKind::InstallerFailed,
                    attempt,
                    maximumAttempts,
                    installer);
            return FailureResult(
                attempt, installer.exitCode, BonjourInstallRetryFailure::InstallerFailed);
        }

        const bool immediatelyReady = callbacks.serviceReady();
        Observe(callbacks,
                BonjourInstallRetryEventKind::BusyImmediateProbe,
                attempt,
                maximumAttempts,
                installer,
                0,
                immediatelyReady);
        if (immediatelyReady) {
            return {true, attempt, installer.exitCode, BonjourInstallRetryFailure::None};
        }

        if (attempt == maximumAttempts) {
            Observe(callbacks,
                    BonjourInstallRetryEventKind::BusyRetriesExhausted,
                    attempt,
                    maximumAttempts,
                    installer);
            return FailureResult(
                attempt, installer.exitCode, BonjourInstallRetryFailure::BusyRetriesExhausted);
        }

        const std::uint32_t delayMilliseconds = retryDelaysMilliseconds[attempt - 1];
        Observe(callbacks,
                BonjourInstallRetryEventKind::RetryWaiting,
                attempt,
                maximumAttempts,
                installer,
                delayMilliseconds);
        callbacks.sleep(delayMilliseconds);

        const bool readyAfterWait = callbacks.serviceReady();
        Observe(callbacks,
                BonjourInstallRetryEventKind::BusyDelayedProbe,
                attempt,
                maximumAttempts,
                installer,
                delayMilliseconds,
                readyAfterWait);
        if (readyAfterWait) {
            return {true, attempt, installer.exitCode, BonjourInstallRetryFailure::None};
        }
    }

    return FailureResult(maximumAttempts,
                         kMsiInstallAlreadyRunning,
                         BonjourInstallRetryFailure::BusyRetriesExhausted);
}

} // namespace nearcast::runtime
