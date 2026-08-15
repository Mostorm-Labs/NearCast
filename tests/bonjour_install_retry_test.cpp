#include "runtime/BonjourInstallRetry.h"

#include <deque>
#include <iostream>
#include <string>
#include <vector>

namespace {

using nearcast::runtime::BonjourInstallRetryCallbacks;
using nearcast::runtime::BonjourInstallRetryEvent;
using nearcast::runtime::BonjourInstallRetryFailure;
using nearcast::runtime::BonjourInstallerAttempt;
using nearcast::runtime::RunBonjourInstallWithRetry;

constexpr std::uint32_t kErrorInstallFailure = 1603;
constexpr std::uint32_t kErrorTimeout = 1460;
const std::vector<std::uint32_t> kRetryDelays = {5000, 15000, 30000};

bool Expect(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << message << '\n';
        return false;
    }
    return true;
}

struct Scenario {
    std::deque<BonjourInstallerAttempt> installerAttempts;
    std::deque<bool> serviceStates;
    std::vector<std::uint32_t> sleeps;
    std::vector<BonjourInstallRetryEvent> events;
    std::size_t installCalls = 0;
    std::size_t serviceCalls = 0;
    std::size_t afterInstallServiceCalls = 0;

    BonjourInstallRetryCallbacks Callbacks()
    {
        return {
            [this](std::size_t, std::size_t) {
                ++installCalls;
                if (installerAttempts.empty()) {
                    return BonjourInstallerAttempt{};
                }
                const BonjourInstallerAttempt result = installerAttempts.front();
                installerAttempts.pop_front();
                return result;
            },
            [this]() {
                ++serviceCalls;
                if (serviceStates.empty()) {
                    return false;
                }
                const bool ready = serviceStates.front();
                serviceStates.pop_front();
                return ready;
            },
            [this]() {
                ++afterInstallServiceCalls;
                if (serviceStates.empty()) {
                    return false;
                }
                const bool ready = serviceStates.front();
                serviceStates.pop_front();
                return ready;
            },
            [this](std::uint32_t delayMilliseconds) { sleeps.push_back(delayMilliseconds); },
            [this](const BonjourInstallRetryEvent& event) { events.push_back(event); },
        };
    }
};

bool TestBusyBecomesReadyWhileWaiting()
{
    Scenario scenario;
    scenario.installerAttempts = {{true, nearcast::runtime::kMsiInstallAlreadyRunning}};
    scenario.serviceStates = {false, true};

    const auto result = RunBonjourInstallWithRetry(kRetryDelays, scenario.Callbacks());
    bool ok = true;
    ok &= Expect(result.success, "1618 followed by a ready service must succeed");
    ok &= Expect(result.attempts == 1, "service recovery during the first wait must report one attempt");
    ok &= Expect(scenario.installCalls == 1, "service recovery must not launch a second installer");
    ok &= Expect(scenario.serviceCalls == 2, "1618 recovery must probe immediately and after waiting");
    ok &= Expect(scenario.afterInstallServiceCalls == 0,
                 "1618 recovery must use only the read-only service probe");
    ok &= Expect(scenario.sleeps == std::vector<std::uint32_t>{5000},
                 "the first busy recovery delay must be five seconds");
    return ok;
}

bool TestBusyBusySuccess()
{
    Scenario scenario;
    scenario.installerAttempts = {
        {true, nearcast::runtime::kMsiInstallAlreadyRunning},
        {true, nearcast::runtime::kMsiInstallAlreadyRunning},
        {true, nearcast::runtime::kMsiInstallSuccess},
    };
    scenario.serviceStates = {false, false, false, false, true};

    const auto result = RunBonjourInstallWithRetry(kRetryDelays, scenario.Callbacks());
    bool ok = true;
    ok &= Expect(result.success, "1618, 1618, 0 must succeed after service verification");
    ok &= Expect(result.attempts == 3, "the successful third install attempt must be reported");
    ok &= Expect(scenario.installCalls == 3, "the installer must run three times");
    ok &= Expect(scenario.sleeps == std::vector<std::uint32_t>({5000, 15000}),
                 "busy retries must use the configured first two delays");
    return ok;
}

bool TestBusyRetriesExhausted()
{
    Scenario scenario;
    scenario.installerAttempts = {
        {true, 1618}, {true, 1618}, {true, 1618}, {true, 1618},
    };
    scenario.serviceStates = {false, false, false, false, false, false, false};

    const auto result = RunBonjourInstallWithRetry(kRetryDelays, scenario.Callbacks());
    bool ok = true;
    ok &= Expect(!result.success, "four busy installer results must fail finitely");
    ok &= Expect(result.failure == BonjourInstallRetryFailure::BusyRetriesExhausted,
                 "busy exhaustion must expose a distinct failure reason");
    ok &= Expect(result.attempts == 4, "busy exhaustion must stop after four attempts");
    ok &= Expect(result.lastExitCode == 1618, "busy exhaustion must preserve exit code 1618");
    ok &= Expect(scenario.installCalls == 4, "busy exhaustion must launch exactly four installers");
    ok &= Expect(scenario.sleeps == kRetryDelays, "busy exhaustion must wait exactly three times");
    return ok;
}

bool TestUnexpectedInstallerFailureDoesNotRetry()
{
    Scenario scenario;
    scenario.installerAttempts = {{true, kErrorInstallFailure}};

    const auto result = RunBonjourInstallWithRetry(kRetryDelays, scenario.Callbacks());
    bool ok = true;
    ok &= Expect(!result.success, "MSI 1603 must fail");
    ok &= Expect(result.failure == BonjourInstallRetryFailure::InstallerFailed,
                 "MSI 1603 must be classified as installer failure");
    ok &= Expect(scenario.installCalls == 1, "MSI 1603 must not retry");
    ok &= Expect(scenario.serviceCalls == 0, "MSI 1603 must not probe the service");
    ok &= Expect(scenario.sleeps.empty(), "MSI 1603 must not sleep");
    return ok;
}

bool TestInstallerDidNotFinishDoesNotRetry()
{
    bool ok = true;
    for (const std::uint32_t exitCode : {std::uint32_t{5}, kErrorTimeout}) {
        Scenario scenario;
        scenario.installerAttempts = {{false, exitCode}};
        const auto result = RunBonjourInstallWithRetry(kRetryDelays, scenario.Callbacks());
        ok &= Expect(!result.success, "an installer launch/wait failure must fail");
        ok &= Expect(result.failure == BonjourInstallRetryFailure::InstallerDidNotFinish,
                     "an installer launch/wait failure must retain its failure class");
        ok &= Expect(scenario.installCalls == 1, "an installer launch/wait failure must not retry");
        ok &= Expect(scenario.sleeps.empty(), "an installer launch/wait failure must not sleep");
    }
    return ok;
}

bool TestSuccessfulMsiCodesRequireReadyService()
{
    bool ok = true;
    for (const std::uint32_t exitCode : {
             nearcast::runtime::kMsiInstallSuccess,
             nearcast::runtime::kMsiInstallSuccessRebootRequired,
             nearcast::runtime::kMsiInstallSuccessRebootInitiated,
         }) {
        Scenario scenario;
        scenario.installerAttempts = {{true, exitCode}};
        scenario.serviceStates = {true};
        const auto result = RunBonjourInstallWithRetry(kRetryDelays, scenario.Callbacks());
        ok &= Expect(result.success, "each documented successful MSI code must be accepted");
        ok &= Expect(result.lastExitCode == exitCode, "the successful MSI code must be preserved");
        ok &= Expect(scenario.installCalls == 1, "a successful MSI must run once");
        ok &= Expect(scenario.afterInstallServiceCalls == 1,
                     "a successful MSI must run post-install service verification");
        ok &= Expect(scenario.serviceCalls == 0,
                     "a successful MSI must not use the 1618 read-only probe");
    }
    return ok;
}

bool TestSuccessfulMsiWithoutServiceFails()
{
    Scenario scenario;
    scenario.installerAttempts = {{true, nearcast::runtime::kMsiInstallSuccess}};
    scenario.serviceStates = {false};

    const auto result = RunBonjourInstallWithRetry(kRetryDelays, scenario.Callbacks());
    bool ok = true;
    ok &= Expect(!result.success, "MSI success without a compatible running service must fail");
    ok &= Expect(result.failure == BonjourInstallRetryFailure::ServiceUnavailableAfterInstall,
                 "missing service after install must have a distinct failure reason");
    ok &= Expect(scenario.installCalls == 1, "missing service after MSI success must not reinstall");
    ok &= Expect(scenario.sleeps.empty(), "missing service after MSI success must not enter a busy retry");
    return ok;
}

} // namespace

int main()
{
    bool ok = true;
    ok &= TestBusyBecomesReadyWhileWaiting();
    ok &= TestBusyBusySuccess();
    ok &= TestBusyRetriesExhausted();
    ok &= TestUnexpectedInstallerFailureDoesNotRetry();
    ok &= TestInstallerDidNotFinishDoesNotRetry();
    ok &= TestSuccessfulMsiCodesRequireReadyService();
    ok &= TestSuccessfulMsiWithoutServiceFails();
    return ok ? 0 : 1;
}
