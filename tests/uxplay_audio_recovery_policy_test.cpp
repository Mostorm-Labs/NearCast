#include <cstdint>
#include <iostream>

#include "audio_recovery_policy.h"

namespace {

int failures = 0;

void Expect(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

} // namespace

int main()
{
    using namespace uxplay_audio_recovery;

    Expect(RecoveryDelayUs(0) == 0, "first recovery must be immediate");
    Expect(RecoveryDelayUs(1) == 250000, "second recovery must wait 250 ms");
    Expect(RecoveryDelayUs(2) == 1000000, "third recovery must wait 1 second");
    Expect(RecoveryDelayUs(3) == 5000000, "later recoveries must wait 5 seconds");
    Expect(RecoveryDelayUs(20) == 5000000, "recovery backoff must remain capped");

    HealthState state;
    state.pipelineStartedUs = 1;
    state.lastPushUs = 2000000;
    const std::uint64_t stalledNowUs = 2000001;
    Expect(ShouldRecoverSilentPipeline(state, stalledNowUs, true, true, false, false),
           "fresh input with no decoded output after grace must recover");
    Expect(!ShouldRecoverSilentPipeline(state, stalledNowUs, false, true, false, false),
           "muted audio must not recover");
    Expect(!ShouldRecoverSilentPipeline(state, stalledNowUs, true, false, false, false),
           "stopped renderer must not recover");
    Expect(!ShouldRecoverSilentPipeline(state, stalledNowUs, true, true, true, false),
           "pending recovery must not be duplicated");
    Expect(!ShouldRecoverSilentPipeline(state, stalledNowUs, true, true, false, true),
           "session stop must suppress recovery");

    state.lastPushUs = 1000000;
    Expect(!ShouldRecoverSilentPipeline(state, stalledNowUs, true, true, false, false),
           "stale input must be treated as pause rather than a pipeline stall");
    state.lastPushUs = 2000000;
    state.lastOutputUs = 1500000;
    Expect(!ShouldRecoverSilentPipeline(state, stalledNowUs, true, true, false, false),
           "recent decoded output must suppress recovery");

    state.recoveryAttempts = 2;
    state.stableOutputSinceUs = 0;
    Expect(!NoteOutputAndMaybeReset(state, 3000000),
           "first output heartbeat starts the stability window");
    Expect(!NoteOutputAndMaybeReset(state, 12999999),
           "recovery attempts must remain before ten stable seconds");
    Expect(NoteOutputAndMaybeReset(state, 13000000),
           "ten stable seconds must reset recovery attempts");
    Expect(state.recoveryAttempts == 0, "stable output must clear attempt count");

    ResetSessionHealth(state);
    Expect(state.lastInputUs == 0 && state.lastPushUs == 0 &&
               state.lastOutputUs == 0 && state.recoveryAttempts == 0,
           "session reset must clear health state");

    if (failures != 0) {
        return 1;
    }
    std::cout << "UxPlay audio recovery policy tests passed\n";
    return 0;
}
