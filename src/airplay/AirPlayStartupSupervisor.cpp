#include "airplay/AirPlayStartupSupervisor.h"

namespace nearcast::airplay {
namespace {

AirPlayStartupResult StartBackend(const AirPlayStartupCallbacks& callbacks,
                                  bool recoveredByReadOnlyProbe)
{
    const AirPlayBackendStartAttempt attempt = callbacks.startBackend();
    return {
        attempt.success ? AirPlayStartupOutcome::Started
                        : AirPlayStartupOutcome::BackendStartFailed,
        recoveredByReadOnlyProbe,
        attempt.errorCode,
    };
}

} // namespace

AirPlayStartupResult RunAirPlayStartupSupervisor(const AirPlayStartupCallbacks& callbacks)
{
    if (!callbacks.ensureDependency || !callbacks.probeDependency ||
        !callbacks.waitForProbe || !callbacks.startBackend) {
        return {AirPlayStartupOutcome::BackendStartFailed, false, 0};
    }

    if (callbacks.startupPending) {
        callbacks.startupPending();
    }

    if (callbacks.ensureDependency()) {
        return StartBackend(callbacks, false);
    }

    for (;;) {
        if (!callbacks.waitForProbe(kBonjourRecoveryProbeIntervalMilliseconds)) {
            return {AirPlayStartupOutcome::Stopped, false, 0};
        }
        if (callbacks.probeDependency()) {
            return StartBackend(callbacks, true);
        }
    }
}

} // namespace nearcast::airplay
