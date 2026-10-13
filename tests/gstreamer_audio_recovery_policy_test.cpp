#include "media/gstreamer/GStreamerAudioRecoveryPolicy.h"

#include <cstdlib>
#include <iostream>

namespace {

using nearcast::media::gstreamer::AudioBranchRecoveryState;
using nearcast::media::gstreamer::AudioSinkStallWatchdog;
using nearcast::media::gstreamer::DefaultRenderEndpointAction;
using nearcast::media::gstreamer::defaultRenderEndpointAction;
using nearcast::media::gstreamer::isAudioSinkMessageSource;
using nearcast::media::gstreamer::isOrdinaryAudioTimelineReason;
using nearcast::media::gstreamer::isRecoverableAudioSinkError;

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void testOnlyAudioSinkErrorsAreRecoverable()
{
    require(isAudioSinkMessageSource("nearcast-hid-audio:hid-audio-sink"),
            "HID WASAPI sink path should be recognized");
    require(isAudioSinkMessageSource("GstWasapi2Sink"),
            "WASAPI2 implementation source should be recognized");
    require(!isAudioSinkMessageSource("hid-video-sink"),
            "video sink must not be classified as audio recovery");
    require(isRecoverableAudioSinkError(
                "hid-audio-sink", "AUDCLNT_E_DEVICE_INVALIDATED"),
            "device invalidation should recover only the audio renderer");
    require(!isRecoverableAudioSinkError(
                "hid-audio-sink", "not-negotiated caps"),
            "caps negotiation failure must remain session-fatal");
    require(!isRecoverableAudioSinkError(
                "hid-audio-dec", "Internal data stream error"),
            "decoder errors must remain session-fatal");
}

void testRecoveryAttemptsAreBoundedAndResetPerStream()
{
    AudioBranchRecoveryState state;
    require(state.begin(), "first recovery should be admitted");
    require(!state.begin(), "reentrant recovery must be rejected");
    state.complete();
    require(state.begin(), "second recovery should be admitted");
    state.complete();
    require(state.begin(), "third recovery should be admitted");
    state.complete();
    require(!state.begin(), "recovery storm must be bounded");
    state.reset();
    require(state.begin(), "a new stream must receive a fresh recovery budget");
}

void testSuccessfulDefaultDeviceMigrationResetsRecoveryBudget()
{
    AudioBranchRecoveryState state;
    require(state.begin(), "migration recovery should start");
    state.complete(true);
    require(state.begin(),
            "a successful default-device migration should restore its budget");
    state.complete();
}

void testOrdinaryTimelineObservationsNeverRecoverTheSink()
{
    require(isOrdinaryAudioTimelineReason("arrival-gap"),
            "arrival gaps are diagnostic-only");
    require(isOrdinaryAudioTimelineReason("cursor-mismatch"),
            "cursor mismatch must not rebuild the audio renderer");
    require(isOrdinaryAudioTimelineReason("sequence-gap"),
            "sequence gaps must not rebuild the audio renderer");
    require(isOrdinaryAudioTimelineReason("explicit"),
            "an explicit media discontinuity must reanchor without rebuilding the sink");
    require(isOrdinaryAudioTimelineReason("audio-latency-catchup"),
            "a bounded audio catch-up must rephase without rebuilding the sink");
    require(!isOrdinaryAudioTimelineReason("audio-clock-lost"),
            "CLOCK_LOST remains an explicit branch recovery reason");
    require(!isOrdinaryAudioTimelineReason("endpoint-invalidated"),
            "endpoint invalidation remains recoverable");
}

void testDefaultRenderEndpointChangePolicy()
{
    require(defaultRenderEndpointAction(true, "device-a", "device-a", true) ==
                DefaultRenderEndpointAction::None,
            "an unchanged endpoint must not rebuild the audio branch");
    require(defaultRenderEndpointAction(true, "device-a", "device-b", true) ==
                DefaultRenderEndpointAction::RecoverActiveStream,
            "an active stream must recover onto the replacement endpoint");
    require(defaultRenderEndpointAction(true, "device-a", "device-b", false) ==
                DefaultRenderEndpointAction::RebuildBeforeOpen,
            "an idle renderer must defer rebuilding until the next Open");
    require(defaultRenderEndpointAction(false, "device-a", {}, true) ==
                DefaultRenderEndpointAction::Retry,
            "a transient endpoint query failure must remain pending");
    require(defaultRenderEndpointAction(true, "device-a", {}, true) ==
                DefaultRenderEndpointAction::Retry,
            "an empty endpoint id must not be treated as a real device change");
}

void testBlockedSinkSurvivesTimelineRephaseAndRequestsOneRecovery()
{
    AudioSinkStallWatchdog watchdog;
    // A running sink is the baseline. A normal source-silence gap and a
    // transient full queue must not rebuild the audio branch.
    require(!watchdog.observe(1'000'000'000ULL, 100, true, true, false,
                              false, 0).recover,
            "healthy sink must not recover");
    require(!watchdog.observe(1'500'000'000ULL, 101, true, true, false,
                              false, 0).recover,
            "render progress must rearm the sink watchdog");
    require(!watchdog.observe(3'000'000'000ULL, 101, true, true, false,
                              false, 0).recover,
            "source silence without backpressure must not recover the sink");
    require(!watchdog.observe(3'250'000'000ULL, 101, true, true, false,
                              true, 341).recover,
            "one short backpressure sample must not recover the sink");

    // MediaCore rephases on its 500 ms latency budget. The sink's Gst stats
    // counter can restart at zero, but no PCM has advanced to the sink. That
    // flush must not erase the independent stall watchdog's history.
    require(!watchdog.observe(3'500'000'000ULL, 0, true, true, false,
                              true, 341).recover,
            "a rephase counter reset is not sink progress");
    require(watchdog.observe(3'750'000'000ULL, 0, true, true, false,
                             true, 341).recover,
            "sustained backpressure with a non-consuming sink must rebuild it");
    watchdog.markRecoveryQueued();
    require(!watchdog.observe(3'850'000'000ULL, 0, true, true, false,
                              true, 341).recover,
            "a queued recovery must not enqueue another rebuild");

    watchdog.resetForPipeline();
    require(!watchdog.observe(4'000'000'000ULL, 0, true, true, false,
                              true, 341).recover,
            "a replacement pipeline must get a fresh progress window");
    require(!watchdog.observe(5'500'000'000ULL, 0, true, true, true,
                              true, 341).recover,
            "a muted output must not be classified as a stalled sink");
}

} // namespace

int main()
{
    testOnlyAudioSinkErrorsAreRecoverable();
    testRecoveryAttemptsAreBoundedAndResetPerStream();
    testSuccessfulDefaultDeviceMigrationResetsRecoveryBudget();
    testOrdinaryTimelineObservationsNeverRecoverTheSink();
    testDefaultRenderEndpointChangePolicy();
    testBlockedSinkSurvivesTimelineRephaseAndRequestsOneRecovery();
    std::cout << "GStreamer split audio recovery policy tests passed\n";
    return 0;
}
