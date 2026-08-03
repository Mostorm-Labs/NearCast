#include "media/gstreamer/GStreamerAudioRecoveryPolicy.h"

#include <cstdlib>
#include <iostream>

namespace {

using nearcast::media::gstreamer::AudioBranchRecoveryState;
using nearcast::media::gstreamer::AudioBranchClockSnapshot;
using nearcast::media::gstreamer::PipelinePlayingAction;
using nearcast::media::gstreamer::PipelinePlayingWatchdog;
using nearcast::media::gstreamer::audioBranchPreservesSharedClock;
using nearcast::media::gstreamer::isAudioSinkMessageSource;
using nearcast::media::gstreamer::isRecoverableAudioSinkError;
using nearcast::media::gstreamer::shouldReanchorAudioBranch;

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void testOnlyAudioSinkErrorsAreRecoverable()
{
    require(isAudioSinkMessageSource("nearcast-hid-av:hid-audio-sink"),
            "HID WASAPI sink path should be recognized");
    require(isAudioSinkMessageSource("GstWasapiSink"),
            "WASAPI implementation source should be recognized");
    require(!isAudioSinkMessageSource("hid-video-sink"),
            "video sink must not be classified as audio recovery");
    require(isRecoverableAudioSinkError(
                "nearcast-hid-av:hid-audio-sink", "AUDCLNT_E_DEVICE_INVALIDATED"),
            "device invalidation should recover the audio branch");
    require(isRecoverableAudioSinkError(
                "GstWasapiSink", "Internal data stream error"),
            "generic WASAPI sink failure should recover the audio branch");
    require(!isRecoverableAudioSinkError(
                "nearcast-hid-av:hid-audio-sink", "not-negotiated caps"),
            "caps negotiation failure must remain session-fatal");
    require(!isRecoverableAudioSinkError(
                "nearcast-hid-av:hid-video-sink", "device removed"),
            "video device failure must not restart audio");
}

void testRecoveryAttemptsAreBounded()
{
    AudioBranchRecoveryState state;
    require(state.begin(), "first recovery should be admitted");
    require(!state.begin(), "reentrant recovery must be rejected");
    state.complete();
    require(state.begin(), "second recovery should be admitted after completion");
    state.complete();
    require(state.begin(), "third recovery should be admitted");
    state.complete();
    require(!state.begin(), "recovery storm must be bounded");
    require(state.attempts == AudioBranchRecoveryState::kMaxAttempts,
            "attempt count should remain observable and bounded");
}

void testRecoveryRequiresTheSharedClockAndBaseTimeToStayPut()
{
    const AudioBranchClockSnapshot before{0x1234, 987654321};
    require(audioBranchPreservesSharedClock(before, before),
            "unchanged clock identity and base-time should be accepted");
    require(!audioBranchPreservesSharedClock(
                before, AudioBranchClockSnapshot{0x5678, before.baseTime}),
            "a newly selected clock must not be accepted");
    require(!audioBranchPreservesSharedClock(
                before, AudioBranchClockSnapshot{before.clockIdentity, 987654322}),
            "a moved base-time must not be accepted");
}

void testPausedPipelineRecoveryNeverWaitsIndefinitely()
{
    using namespace std::chrono_literals;
    PipelinePlayingWatchdog watchdog;
    const auto start = std::chrono::steady_clock::time_point{1s};

    require(watchdog.observe(false, false, start) ==
                PipelinePlayingAction::None,
            "an idle pipeline must not be forced to PLAYING");
    require(watchdog.observe(true, false, start) ==
                PipelinePlayingAction::RequestPlaying,
            "the first active PAUSED sample should request PLAYING");
    require(watchdog.observe(true, false, start + 100ms) ==
                PipelinePlayingAction::None,
            "state recovery must be rate limited without sleeping");
    require(watchdog.observe(true, false, start + 250ms) ==
                PipelinePlayingAction::RequestPlaying,
            "a still-paused pipeline should be retried");
    require(watchdog.observe(
                true, false,
                start + PipelinePlayingWatchdog::kFailureTimeout) ==
                PipelinePlayingAction::FailSession,
            "a persistently paused pipeline must end the session");

    require(watchdog.observe(true, true, start + 4s) ==
                PipelinePlayingAction::None,
            "reaching PLAYING should reset the watchdog");
    require(watchdog.requests == 0,
            "a recovered pipeline must clear prior retry state");
    require(watchdog.observe(true, false, start + 5s) ==
                PipelinePlayingAction::RequestPlaying,
            "a later independent pause should start a new recovery window");
}

void testArrivalGapDoesNotFlushTheGstAudioBranch()
{
    require(!shouldReanchorAudioBranch("arrival-gap"),
            "a transport arrival gap must not re-preroll the Gst audio branch");
    require(shouldReanchorAudioBranch("cursor-mismatch"),
            "cursor mismatch remains an explicit re-anchor observation");
    require(shouldReanchorAudioBranch("sequence-gap"),
            "sequence gap remains an explicit re-anchor observation");
    require(shouldReanchorAudioBranch("explicit"),
            "explicit lifecycle discontinuity must re-anchor the branch");
}

} // namespace

int main()
{
    testOnlyAudioSinkErrorsAreRecoverable();
    testRecoveryAttemptsAreBounded();
    testRecoveryRequiresTheSharedClockAndBaseTimeToStayPut();
    testPausedPipelineRecoveryNeverWaitsIndefinitely();
    testArrivalGapDoesNotFlushTheGstAudioBranch();
    std::cout << "GStreamer audio recovery policy tests passed\n";
    return 0;
}
