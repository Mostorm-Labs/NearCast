#include "airplay/AirPlayStartupSupervisor.h"

#include <deque>
#include <iostream>
#include <string>
#include <vector>

namespace {

using nearcast::airplay::AirPlayBackendStartAttempt;
using nearcast::airplay::AirPlayStartupCallbacks;
using nearcast::airplay::AirPlayStartupOutcome;
using nearcast::airplay::RunAirPlayStartupSupervisor;

bool Expect(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << message << '\n';
        return false;
    }
    return true;
}

struct Scenario {
    bool ensureReady = false;
    std::deque<bool> probeStates;
    std::deque<bool> waitResults;
    AirPlayBackendStartAttempt backendStart{true, 0};
    std::size_t ensureCalls = 0;
    std::size_t probeCalls = 0;
    std::size_t startCalls = 0;
    std::size_t pendingCalls = 0;
    std::vector<std::uint32_t> waits;

    AirPlayStartupCallbacks Callbacks()
    {
        return {
            [this]() {
                ++ensureCalls;
                return ensureReady;
            },
            [this]() {
                ++probeCalls;
                if (probeStates.empty()) {
                    return false;
                }
                const bool ready = probeStates.front();
                probeStates.pop_front();
                return ready;
            },
            [this](std::uint32_t delayMilliseconds) {
                waits.push_back(delayMilliseconds);
                if (waitResults.empty()) {
                    return true;
                }
                const bool result = waitResults.front();
                waitResults.pop_front();
                return result;
            },
            [this]() {
                ++startCalls;
                return backendStart;
            },
            [this]() { ++pendingCalls; },
        };
    }
};

bool TestInitialEnsureStartsBackendOnce()
{
    Scenario scenario;
    scenario.ensureReady = true;

    const auto result = RunAirPlayStartupSupervisor(scenario.Callbacks());
    bool ok = true;
    ok &= Expect(result.outcome == AirPlayStartupOutcome::Started,
                 "a ready initial ensure must start AirPlay");
    ok &= Expect(scenario.ensureCalls == 1, "the dependency ensure must run exactly once");
    ok &= Expect(scenario.probeCalls == 0, "a ready initial ensure must not enter monitoring");
    ok &= Expect(scenario.startCalls == 1, "the backend must start exactly once");
    ok &= Expect(scenario.pendingCalls == 1,
                 "startup must publish pending state before dependency work");
    ok &= Expect(scenario.waits.empty(), "a ready initial ensure must not wait");
    return ok;
}

bool TestReadOnlyRecoveryStartsBackend()
{
    Scenario scenario;
    scenario.probeStates = {false, true};

    const auto result = RunAirPlayStartupSupervisor(scenario.Callbacks());
    bool ok = true;
    ok &= Expect(result.outcome == AirPlayStartupOutcome::Started,
                 "a later read-only probe must start AirPlay");
    ok &= Expect(result.recoveredByReadOnlyProbe,
                 "the result must identify read-only recovery");
    ok &= Expect(scenario.ensureCalls == 1,
                 "monitoring must not repeat the install-capable ensure");
    ok &= Expect(scenario.probeCalls == 2, "monitoring must probe until ready");
    ok &= Expect(scenario.startCalls == 1, "recovery must start the backend once");
    ok &= Expect(scenario.waits == std::vector<std::uint32_t>({30000, 30000}),
                 "dependency monitoring must use fixed 30 second intervals");
    return ok;
}

bool TestMonitoringWaitIsInterruptible()
{
    Scenario scenario;
    scenario.waitResults = {false};

    const auto result = RunAirPlayStartupSupervisor(scenario.Callbacks());
    bool ok = true;
    ok &= Expect(result.outcome == AirPlayStartupOutcome::Stopped,
                 "shutdown during monitoring must stop the supervisor");
    ok &= Expect(scenario.ensureCalls == 1, "shutdown must not repeat ensure");
    ok &= Expect(scenario.probeCalls == 0, "an interrupted wait must not probe");
    ok &= Expect(scenario.startCalls == 0, "an interrupted wait must not start AirPlay");
    return ok;
}

bool TestBackendFailureDoesNotReenterDependencyLoop()
{
    Scenario scenario;
    scenario.ensureReady = true;
    scenario.backendStart = {false, 0x8007042CU};

    const auto result = RunAirPlayStartupSupervisor(scenario.Callbacks());
    bool ok = true;
    ok &= Expect(result.outcome == AirPlayStartupOutcome::BackendStartFailed,
                 "a UxPlay startup failure must remain a backend failure");
    ok &= Expect(result.backendErrorCode == 0x8007042CU,
                 "the backend failure code must be preserved");
    ok &= Expect(scenario.ensureCalls == 1 && scenario.probeCalls == 0,
                 "a backend failure must not be treated as a dependency retry");
    ok &= Expect(scenario.startCalls == 1, "a failed backend start must not loop");
    return ok;
}

} // namespace

int main()
{
    bool ok = true;
    ok &= TestInitialEnsureStartsBackendOnce();
    ok &= TestReadOnlyRecoveryStartsBackend();
    ok &= TestMonitoringWaitIsInterruptible();
    ok &= TestBackendFailureDoesNotReenterDependencyLoop();
    return ok ? 0 : 1;
}
