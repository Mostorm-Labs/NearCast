#include "sources/EmbeddedAxentSource.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "CastSourceCoordinator.h"
#include "axent/core/adapter.hpp"

namespace {

int fail(const char* message)
{
    std::cerr << message << '\n';
    return 1;
}

bool waitForFlowCounter(nearcast::sources::EmbeddedAxentSource& source,
                        const char* field,
                        std::uint64_t minimum,
                        std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        const auto flow = source.FlowControlState();
        if (flow.value(field, std::uint64_t{0}) >= minimum) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

axent::MediaFrame makeAxentFrame(std::uint32_t streamId,
                                 std::uint64_t sequenceId,
                                 std::uint64_t cursor,
                                 bool keyFrame = true,
                                 std::uint64_t generation = 0,
                                 std::string sessionId = {})
{
    axent::MediaFrame frame;
    frame.stream_id = streamId;
    frame.kind = axent::MediaKind::Video;
    frame.codec = axent::MediaCodec::H264;
    frame.sequence_id = sequenceId;
    frame.cursor = cursor;
    frame.timestamp_us = cursor;
    frame.generation = generation;
    frame.session_id = std::move(sessionId);
    frame.flags = axent::MediaFrameFlag::EndOfFrame;
    if (keyFrame) {
        frame.flags |= axent::MediaFrameFlag::KeyFrame;
        frame.payload = {0x00, 0x00, 0x01, 0x65};
    } else {
        frame.payload = {0x00, 0x00, 0x01, 0x41, 0x80};
    }
    return frame;
}

axent::MediaFrame makeAxentAudioFrame(std::uint32_t streamId,
                                      std::uint64_t sequenceId,
                                      std::uint64_t cursor,
                                      std::uint64_t generation = 0)
{
    axent::MediaFrame frame;
    frame.stream_id = streamId;
    frame.kind = axent::MediaKind::Audio;
    frame.codec = axent::MediaCodec::Aac;
    frame.sequence_id = sequenceId;
    frame.cursor = cursor;
    frame.timestamp_us = cursor;
    frame.generation = generation;
    frame.flags = axent::MediaFrameFlag::EndOfFrame;
    frame.payload = {0x11, 0x90};
    return frame;
}

axent::MediaStreamEvent makeOpenedStreamEvent(std::uint32_t streamId,
                                               std::uint64_t generation,
                                               axent::MediaKind kind,
                                               axent::MediaCodec codec)
{
    axent::MediaStreamDescriptor descriptor;
    descriptor.key.stream_id = streamId;
    descriptor.key.generation = generation;
    descriptor.kind = kind;
    descriptor.codec = codec;
    descriptor.source = kind == axent::MediaKind::Audio
        ? "wireless_cast_audio"
        : "wireless_cast_video";
    descriptor.stream_profile = kind == axent::MediaKind::Audio
        ? "media.audio"
        : "media.video";
    descriptor.cursor_unit = "timestampUs";
    if (kind == axent::MediaKind::Audio) {
        descriptor.transport_format = "adts";
        descriptor.sample_rate = 48000;
        descriptor.channels = 1;
    }
    return {axent::MediaStreamEventKind::Opened, std::move(descriptor)};
}

struct KeyFrameAdapterState {
    std::uint32_t calls = 0;
    std::string lastMethod;
    nlohmann::json lastParams;
};

class KeyFrameAdapter final : public axent::Adapter {
public:
    explicit KeyFrameAdapter(std::shared_ptr<KeyFrameAdapterState> state)
        : state_(std::move(state))
    {
    }

    axent::AdapterMetadata metadata() const override
    {
        return {"axtp", "Fake AXTP Adapter", true, ""};
    }

    std::vector<axent::Capability> capabilities() const override
    {
        return {};
    }

    std::vector<axent::DeviceSnapshot> discover() override
    {
        axent::DeviceSnapshot device;
        device.id = "fake-axtp-device";
        device.adapter = "axtp";
        device.identity.model = "Fake NA20";
        device.connection.online = true;
        device.connection.transport = "hid";
        return {device};
    }

    axent::ControlResult call(const std::string& deviceId,
                              const std::string& method,
                              const nlohmann::json& params) override
    {
        if (deviceId != "fake-axtp-device") {
            return {axent::ControlStatus::NotFound, {{"error", "device not found"}}};
        }
        state_->lastMethod = method;
        state_->lastParams = params;
        if (method == "video.requestKeyFrame") {
            ++state_->calls;
            return {axent::ControlStatus::Ok, {{"keyframeRequestCount", state_->calls}}};
        }
        return {axent::ControlStatus::NotFound, {{"error", "method not found"}}};
    }

    axent::ControlResult start_firmware_update(const std::string&, const std::string&) override
    {
        return {axent::ControlStatus::Unavailable, {{"error", "unsupported"}}};
    }

private:
    std::shared_ptr<KeyFrameAdapterState> state_;
};

} // namespace

int main()
{
    using namespace std::chrono_literals;

    HidAppOptions options;
    options.provider = HidProviderMode::AxentEmbedded;

    axent::AxentHostOptions hostOptions;
    hostOptions.enable_mock_adapter = true;
    hostOptions.enable_axtp_adapter = false;

    nearcast::sources::EmbeddedAxentSource source(hostOptions);
    std::mutex payloadMutex;
    std::vector<nearcast::sources::AxentMediaPayload> payloads;
    source.SetMediaPayloadSinkForTest(
        [&](const nearcast::sources::AxentMediaPayload& payload) {
            std::lock_guard<std::mutex> lock(payloadMutex);
            payloads.push_back(payload);
        });
    source.DisableMediaCoreForTest();

    if (FAILED(source.Initialize(options))) {
        return fail("Embedded Axent source should initialize");
    }

    const auto status = source.StatusSnapshot(false);
    if (status.at("backend").at("backendType") != "axent-embedded") {
        return fail("backendType should be axent-embedded");
    }
    if (status.at("backend").at("state") != "ready") {
        return fail("backend state should be ready");
    }
    if (status.at("backend").at("connected") != true) {
        return fail("backend should be connected after initialize");
    }
    const auto activeMediaSessionId =
        status.at("session").at("sessionId").get<std::string>();

    const auto flow = source.FlowControlState();
    if (flow.at("provider") != "axent-embedded") {
        return fail("flow provider should be axent-embedded");
    }
    if (flow.at("mediaLease") != true) {
        return fail("flow should report an acquired media lease");
    }
    if (flow.at("mediaLifecycleShadowEnabled") != false ||
        flow.at("mediaLifecycleShadowAvailable") != false) {
        return fail("media lifecycle shadow should remain opt-in by default");
    }
    if (!flow.contains("bridgeVideoFrames") ||
        !flow.contains("bridgeAudioFrames") ||
        !flow.contains("bridgeUnsupportedKindDrops") ||
        !flow.contains("bridgeUnsupportedCodecDrops")) {
        return fail("flow should expose bridge stats using bridge* field names");
    }
    if (!flow.contains("relayPublishedFrames") ||
        !flow.contains("relayQueuedFrames") ||
        !flow.contains("relayQueueLimitFrames") ||
        !flow.contains("subscriptionReceivedFrames") ||
        !flow.contains("subscriptionDeliveredFrames") ||
        !flow.contains("subscriptionDroppedFrames") ||
        !flow.contains("subscriptionQueuedFrames") ||
        !flow.contains("subscriptionQueueLimitFrames") ||
        !flow.contains("configuredDeliveryMode") ||
        !flow.contains("deliveryMode") ||
        !flow.contains("subscriptionDispatch") ||
        !flow.contains("hidPlugArrivals") ||
        !flow.contains("hidPlugRemovals") ||
        !flow.contains("hidHotplugArrivals") ||
        !flow.contains("hidHotplugRemovals") ||
        !flow.contains("hidDisconnectCleanups") ||
        !flow.contains("hidReconnects") ||
        !flow.contains("hidLastDeviceEvent") ||
        !flow.contains("hidLastDeviceReason") ||
        !flow.contains("hidLastDeviceEventAgeSec") ||
        !flow.contains("mediaCoreVideoReceived") ||
        !flow.contains("transportOpen") ||
        !flow.contains("consumedFrames")) {
        return fail("flow should expose embedded Axent observability fields");
    }
    if (flow.at("configuredDeliveryMode") != "push") {
        return fail("embedded Axent should report the configured push delivery mode");
    }
    if (flow.at("deliveryMode") != "push") {
        return fail("embedded Axent should prefer push media delivery");
    }
    if (flow.at("subscriptionDispatch") != "direct") {
        return fail("default push delivery should use direct subscription dispatch");
    }
    if (flow.at("maxQueueLatencyMs") != 500 ||
        flow.at("catchUpRecoveryBufferMs") != 20) {
        return fail("embedded Axent should use the low-latency NA20 flow defaults");
    }
    if (flow.at("relayQueueLimitFrames") != 64) {
        return fail("flow should report the relay frame limit");
    }
    if (flow.at("subscriptionQueueLimitFrames") != 2) {
        return fail("flow should report the subscription frame limit");
    }
    if (flow.at("hidPlugArrivals") != 0 ||
        flow.at("hidPlugRemovals") != 0 ||
        flow.at("hidHotplugArrivals") != 0 ||
        flow.at("hidHotplugRemovals") != 0 ||
        flow.at("hidDisconnectCleanups") != 0 ||
        flow.at("hidReconnects") != 0) {
        return fail("embedded Axent HID health counters should start at zero");
    }
    if (!flow.at("hidLastDeviceEvent").is_null() ||
        !flow.at("hidLastDeviceReason").is_null()) {
        return fail("embedded Axent HID last event should start empty");
    }
    if (flow.at("videoQueueDepth") != flow.at("maxObservedVideoQueueFrames")) {
        return fail("legacy videoQueueDepth should mirror maxObservedVideoQueueFrames");
    }

    const auto invalidRenderFps = source.SetRenderFpsFromControl({{"fps", 241}});
    if (invalidRenderFps.at("accepted") != false) {
        return fail("setRenderFps should reject fps above 240");
    }
    const auto setRenderFps = source.SetRenderFpsFromControl({{"fps", 24}});
    if (setRenderFps.at("accepted") != true ||
        setRenderFps.at("previousTargetRenderFps") != 0 ||
        setRenderFps.at("targetRenderFps") != 24) {
        return fail("setRenderFps should update the embedded Axent target FPS");
    }
    if (source.FlowControlState().at("targetRenderFps") != 24) {
        return fail("setRenderFps should persist through no-media-core flow state");
    }

    const auto invalidFlowMode = source.SetFlowPolicyFromControl({{"mode", "burst"}});
    if (invalidFlowMode.at("accepted") != false) {
        return fail("setFlowPolicy should reject unknown flow modes");
    }
    const auto invalidFlowTargetFps = source.SetFlowPolicyFromControl({{"targetRenderFps", 241}});
    if (invalidFlowTargetFps.at("accepted") != false) {
        return fail("setFlowPolicy should reject targetRenderFps above 240");
    }
    const auto invalidFlowFpsAlias = source.SetFlowPolicyFromControl({{"fps", 241}});
    if (invalidFlowFpsAlias.at("accepted") != false) {
        return fail("setFlowPolicy should reject fps alias above 240");
    }
    const auto invalidFlowLatency = source.SetFlowPolicyFromControl({{"maxQueueLatencyMs", 60001}});
    if (invalidFlowLatency.at("accepted") != false) {
        return fail("setFlowPolicy should reject out-of-range queue latency");
    }
    const auto invalidFlowRecovery = source.SetFlowPolicyFromControl({{"catchUpRecoveryBufferMs", 5001}});
    if (invalidFlowRecovery.at("accepted") != false) {
        return fail("setFlowPolicy should reject out-of-range recovery buffer");
    }
    const auto flowAlias = source.SetFlowPolicyFromControl({{"catchUpTriggerMs", 900}});
    if (flowAlias.at("accepted") != true ||
        flowAlias.at("maxQueueLatencyMs") != 900) {
        return fail("setFlowPolicy should accept catchUpTriggerMs as maxQueueLatencyMs alias");
    }
    const auto flowLatencyPrecedence = source.SetFlowPolicyFromControl({
        {"catchUpTriggerMs", 900},
        {"maxQueueLatencyMs", 350},
    });
    if (flowLatencyPrecedence.at("accepted") != true ||
        flowLatencyPrecedence.at("maxQueueLatencyMs") != 350) {
        return fail("setFlowPolicy should let maxQueueLatencyMs override catchUpTriggerMs alias");
    }
    const auto realtimeFlow = source.SetFlowPolicyFromControl({
        {"mode", "realtime"},
        {"targetRenderFps", 30},
        {"videoQueueLimitFrames", 16},
        {"maxQueueLatencyMs", 250},
        {"catchUpRecoveryBufferMs", 15},
    });
    if (realtimeFlow.at("accepted") != true ||
        realtimeFlow.at("previousTargetRenderFps") != 24 ||
        realtimeFlow.at("mode") != "realtime" ||
        realtimeFlow.at("targetRenderFps") != 30 ||
        realtimeFlow.at("videoQueueLimitFrames") != 16 ||
        realtimeFlow.at("maxQueueLatencyMs") != 250 ||
        realtimeFlow.at("catchUpRecoveryBufferMs") != 15) {
        return fail("setFlowPolicy should update embedded Axent flow knobs");
    }
    const auto restoredFlow = source.SetFlowPolicyFromControl({
        {"mode", "conservative"},
        {"fps", 0},
        {"maxVideoFrames", 0},
        {"maxQueueLatencyMs", 500},
        {"catchUpRecoveryBufferMs", 20},
    });
    if (restoredFlow.at("accepted") != true ||
        restoredFlow.at("mode") != "conservative" ||
        restoredFlow.at("targetRenderFps") != 0 ||
        restoredFlow.at("videoQueueLimitFrames") != 0 ||
        restoredFlow.at("maxQueueLatencyMs") != 500 ||
        restoredFlow.at("catchUpRecoveryBufferMs") != 20) {
        return fail("setFlowPolicy should accept fps and maxVideoFrames aliases");
    }

    if (!source.InjectMediaFrameForTest(
            makeAxentFrame(0x1001, 1, 1000, true, 17, "media-session-17"))) {
        return fail("test frame injection should succeed");
    }
    if (!source.WaitForConsumedFramesForTest(1, 1000ms)) {
        return fail("media loop should consume the injected frame");
    }
    {
        std::lock_guard<std::mutex> lock(payloadMutex);
        if (payloads.size() != 1) {
            return fail("media payload sink should receive one payload");
        }
        if (payloads.front().kind != nearcast::media::EncodedMediaKind::Video) {
            return fail("media payload should be video");
        }
        if (payloads.front().stream.key.streamId != 0x1001) {
            return fail("media payload should preserve the Axent stream id in its key");
        }
        if (payloads.front().stream.key.sessionId != activeMediaSessionId) {
            return fail("media payload key should carry the active Axent media lease session id");
        }
        if (payloads.front().stream.key.generation != 17) {
            return fail("media payload should preserve the Axent stream generation");
        }
    }
    const auto afterFrameFlow = source.FlowControlState();
    if (afterFrameFlow.at("bridgeVideoFrames") != 1) {
        return fail("flow should count bridge video frames");
    }
    if (afterFrameFlow.at("subscriptionReceivedFrames") != 1) {
        return fail("flow should count subscription received frames");
    }
    if (afterFrameFlow.at("subscriptionDeliveredFrames") != 1) {
        return fail("flow should count subscription delivered frames");
    }
    if (afterFrameFlow.at("subscriptionQueuedFrames") != 0 ||
        afterFrameFlow.at("subscriptionQueuedBytes") != 0) {
        return fail("direct push mode should not queue inside Axent subscription");
    }
    if (afterFrameFlow.at("relayPublishedFrames") != 0 ||
        afterFrameFlow.at("relayReadFrames") != 0) {
        return fail("push mode should not use relay counters");
    }
    if (afterFrameFlow.at("consumedFrames") != 1) {
        return fail("flow should count consumed frames");
    }
    source.RecordDeviceEventForTest("arrival", "device-arrival");
    source.RecordDeviceEventForTest("arrival", "device-arrival");
    source.RecordDeviceEventForTest("remove", "device-remove");
    source.RecordDeviceEventForTest("disconnect", "device-remove");
    source.RecordDeviceEventForTest("reconnect", "device-arrival");
    source.RecordDeviceEventForTest("read-error", "fake-transport");
    source.RecordDeviceEventForTest("write-error", "fake-transport");
    source.RecordDeviceEventForTest("report-id", "fake-transport");
    const auto healthFlow = source.FlowControlState();
    if (healthFlow.at("hidHotplugArrivals") != 2 ||
        healthFlow.at("hidPlugArrivals") != 1 ||
        healthFlow.at("hidHotplugRemovals") != 1 ||
        healthFlow.at("hidPlugRemovals") != 1) {
        return fail("embedded Axent HID health should debounce physical plug events");
    }
    if (healthFlow.at("hidDisconnectCleanups") != 1 ||
        healthFlow.at("hidReconnects") != 1 ||
        healthFlow.at("hidReadErrors") != 1 ||
        healthFlow.at("hidWriteErrors") != 1 ||
        healthFlow.at("hidDroppedReportIds") != 1) {
        return fail("embedded Axent HID health should expose cleanup/reconnect/error counters");
    }
    if (healthFlow.at("hidLastDeviceEvent") != "report-id" ||
        healthFlow.at("hidLastDeviceReason") != "fake-transport") {
        return fail("embedded Axent HID health should expose the last device event");
    }
    const auto afterFrameStatus = source.StatusSnapshot(false);
    if (afterFrameStatus.at("session").at("receiverPhase") != "rendering") {
        return fail("status should enter rendering phase after media is consumed");
    }
    if (afterFrameStatus.at("session").at("activeStreams") != 1) {
        return fail("status should report active HID media stream activity");
    }

    const auto stopped = source.StopSessionFromControl({});
    if (stopped.at("accepted") != true) {
        return fail("control stop should be accepted");
    }
    const auto stoppedFlow = source.FlowControlState();
    if (stoppedFlow.at("mediaLease") != true ||
        stoppedFlow.at("productStopLatched") != true) {
        return fail("control stop should retain the HID receiver while latching the current stream");
    }
    const auto stoppedStatus = source.StatusSnapshot(false);
    if (stoppedStatus.at("session").at("activeStreams") != 0 ||
        stoppedStatus.at("backend").at("state") == "stopped" ||
        stoppedStatus.at("backend").at("hostRunning") != true) {
        return fail("control stop should close the HID cast without stopping its backend");
    }
    std::atomic_bool receiverLoopExited{false};
    std::thread receiverThread([&source, &receiverLoopExited]() {
        (void)source.Run();
        receiverLoopExited.store(true);
    });
    std::this_thread::sleep_for(50ms);
    if (receiverLoopExited.load()) {
        receiverThread.join();
        return fail("control stop must not terminate the HID receiver loop");
    }

    std::thread controlStopThread([&source]() {
        (void)source.StopSessionFromControl({{"reason", "concurrent-test"}});
    });
    std::thread shutdownThread([&source]() {
        source.Shutdown();
    });
    controlStopThread.join();
    shutdownThread.join();
    receiverThread.join();
    if (!receiverLoopExited.load()) {
        return fail("shutdown should terminate the HID receiver loop");
    }
    if (source.FlowControlState().at("mediaLease") != false) {
        return fail("concurrent stop and shutdown should release the media lease");
    }
    const auto concurrentStoppedStatus = source.StatusSnapshot(false);
    if (concurrentStoppedStatus.at("backend").at("state") != "stopped") {
        return fail("concurrent shutdown should leave backend stopped");
    }
    if (concurrentStoppedStatus.at("backend").at("connected") != false) {
        return fail("concurrent shutdown should leave backend disconnected");
    }

    source.Shutdown();
    source.Shutdown();
    if (source.FlowControlState().at("mediaLease") != false) {
        return fail("shutdown should leave the media lease released");
    }

    CastSourceCoordinator activationCoordinator;
    activationCoordinator.SetPrivacyMode(CastPrivacyMode::Product);
    HidAppOptions shadowOptions = options;
    shadowOptions.mediaLifecycleShadow = true;
    nearcast::sources::EmbeddedAxentSource activationSource(hostOptions);
    std::mutex activationPayloadMutex;
    std::vector<nearcast::sources::AxentMediaPayload> activationPayloads;
    std::atomic_uint32_t activationAirPlayStops{0};
    activationSource.SetMediaPayloadSinkForTest(
        [&](const nearcast::sources::AxentMediaPayload& payload) {
            std::lock_guard<std::mutex> lock(activationPayloadMutex);
            activationPayloads.push_back(payload);
        });
    activationSource.DisableMediaCoreForTest();
    activationSource.SetSourceCoordinator(&activationCoordinator);
    activationCoordinator.RegisterSource(CastSource::Hid,
        [&](std::wstring_view reason) {
            return activationSource.ForceStopForPrivacy(reason);
        });
    activationCoordinator.RegisterSource(CastSource::AirPlay,
        [&](std::wstring_view) {
            ++activationAirPlayStops;
            return S_OK;
        });
    if (FAILED(activationSource.Initialize(shadowOptions))) {
        return fail("activation characterization source should initialize");
    }
    if (!activationCoordinator.RequestActivate(CastSource::AirPlay,
            L"test non-video activation guard")) {
        return fail("AirPlay should become active before activation guard tests");
    }
    if (!activationSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3001, 11, axent::MediaKind::Audio, axent::MediaCodec::Aac)) ||
        !activationSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3003, 21, axent::MediaKind::Video, axent::MediaCodec::H264))) {
        return fail("media lifecycle shadow should accept audio and video Opened events");
    }
    const auto openedShadowFlow = activationSource.FlowControlState();
    if (openedShadowFlow.at("mediaLifecycleShadowEnabled") != true ||
        openedShadowFlow.at("mediaLifecycleShadowAvailable") != true ||
        openedShadowFlow.at("mediaLifecycleShadowOpenedEvents") != 2 ||
        openedShadowFlow.at("mediaLifecycleShadowActiveStreams") != 2 ||
        activationCoordinator.ActiveSource() != CastSource::AirPlay ||
        activationAirPlayStops.load() != 0) {
        return fail("Opened lifecycle events must remain shadow-only and not activate HID");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (!activationPayloads.empty()) {
            return fail("Opened lifecycle events must not produce product media payloads");
        }
    }
    if (!activationSource.InjectMediaFrameForTest(makeAxentAudioFrame(0x3001, 1, 1000, 11)) ||
        !activationSource.WaitForConsumedFramesForTest(1, 1000ms)) {
        return fail("audio frame should reach the product arbitration boundary");
    }
    if (!activationSource.InjectMediaFrameForTest(makeAxentFrame(0, 1, 2000)) ||
        !activationSource.WaitForConsumedFramesForTest(2, 1000ms)) {
        return fail("zero-ID video frame should reach the product arbitration boundary");
    }
    auto unsupportedVideo = makeAxentFrame(0x3002, 1, 3000);
    unsupportedVideo.codec = axent::MediaCodec::Opaque;
    if (!activationSource.InjectMediaFrameForTest(std::move(unsupportedVideo)) ||
        !waitForFlowCounter(activationSource,
            "bridgeUnsupportedCodecDrops",
            1,
            1000ms)) {
        return fail("unsupported video should be observed as a bridge drop");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (!activationPayloads.empty()) {
            return fail("audio, zero-ID video, and unsupported video must not pass an active AirPlay session");
        }
    }
    if (activationCoordinator.ActiveSource() != CastSource::AirPlay ||
        activationAirPlayStops.load() != 0) {
        return fail("non-video, zero-ID, and unsupported frames must not activate HID");
    }
    if (!activationSource.InjectMediaFrameForTest(makeAxentFrame(0x3003, 1, 4000, true, 21)) ||
        !activationSource.WaitForConsumedFramesForTest(3, 1000ms)) {
        return fail("first valid video should reach product arbitration");
    }
    if (!activationSource.InjectMediaFrameForTest(makeAxentFrame(0x3003, 2, 5000, true, 21)) ||
        !activationSource.WaitForConsumedFramesForTest(4, 1000ms)) {
        return fail("second frame from the active video stream should be consumed");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 2) {
            return fail("both valid frames from the active video stream should pass");
        }
    }
    if (activationCoordinator.ActiveSource() != CastSource::Hid ||
        activationAirPlayStops.load() != 1) {
        return fail("the first valid video frame should preempt AirPlay exactly once");
    }
    const auto matchedShadowFlow = activationSource.FlowControlState();
    if (matchedShadowFlow.at("mediaLifecycleShadowContractFrames") != 3 ||
        matchedShadowFlow.at("mediaLifecycleShadowLegacyFrames") != 5 ||
        matchedShadowFlow.at("mediaLifecycleShadowContractMatchedFrames") != 3 ||
        matchedShadowFlow.at("mediaLifecycleShadowLegacyMatchedFrames") != 3 ||
        matchedShadowFlow.at("mediaLifecycleShadowContractUnboundFrames") != 0 ||
        matchedShadowFlow.at("mediaLifecycleShadowLegacyUnboundFrames") != 2) {
        return fail("lifecycle shadow should reconcile descriptor-bound frames without changing legacy delivery");
    }
    if (!activationCoordinator.RequestActivate(CastSource::AirPlay,
            L"test shadow-only same-ID generation")) {
        return fail("AirPlay should preempt HID before the shadow generation test");
    }
    if (activationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("AirPlay preemption should latch the active legacy HID stream");
    }
    if (!activationSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3003, 22, axent::MediaKind::Video, axent::MediaCodec::H264))) {
        return fail("same-ID replacement generation should reach lifecycle shadow");
    }
    const auto reopenedShadowFlow = activationSource.FlowControlState();
    if (reopenedShadowFlow.at("mediaLifecycleShadowOpenedEvents") != 3 ||
        reopenedShadowFlow.at("mediaLifecycleShadowClosedEvents") != 1 ||
        reopenedShadowFlow.at("mediaLifecycleShadowActiveStreams") != 2 ||
        reopenedShadowFlow.at("productStopLatched") != true ||
        activationCoordinator.ActiveSource() != CastSource::AirPlay ||
        activationAirPlayStops.load() != 1) {
        return fail("same-ID lifecycle generation must update only shadow state while privacy remains latched");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 2) {
            return fail("same-ID lifecycle generation must not create a product payload");
        }
    }
    activationSource.Shutdown();
    const auto terminalShadowFlow = activationSource.FlowControlState();
    if (terminalShadowFlow.at("mediaLifecycleShadowAvailable") != false ||
        terminalShadowFlow.at("mediaLifecycleShadowClosedEvents") != 3 ||
        terminalShadowFlow.at("mediaLifecycleShadowSubscriptionClosedEvents") != 1 ||
        terminalShadowFlow.at("mediaLifecycleShadowSubscriptionClosedWithActiveStreams") != 0 ||
        terminalShadowFlow.at("mediaLifecycleShadowActiveStreams") != 0) {
        return fail("shutdown should preserve a clean Closed-to-SubscriptionClosed shadow snapshot");
    }

    CastSourceCoordinator sourceCoordinator;
    sourceCoordinator.SetPrivacyMode(CastPrivacyMode::Product);
    nearcast::sources::EmbeddedAxentSource arbitrationSource(hostOptions);
    std::mutex arbitrationPayloadMutex;
    std::vector<nearcast::sources::AxentMediaPayload> arbitrationPayloads;
    std::atomic_uint32_t airPlayStops{0};
    arbitrationSource.SetMediaPayloadSinkForTest(
        [&](const nearcast::sources::AxentMediaPayload& payload) {
            std::lock_guard<std::mutex> lock(arbitrationPayloadMutex);
            arbitrationPayloads.push_back(payload);
        });
    arbitrationSource.DisableMediaCoreForTest();
    arbitrationSource.SetSourceCoordinator(&sourceCoordinator);
    sourceCoordinator.RegisterSource(CastSource::Hid,
        [&](std::wstring_view reason) {
            return arbitrationSource.ForceStopForPrivacy(reason);
        });
    sourceCoordinator.RegisterSource(CastSource::AirPlay,
        [&](std::wstring_view) {
            ++airPlayStops;
            return S_OK;
        });
    if (FAILED(arbitrationSource.Initialize(options))) {
        return fail("arbitration source should initialize");
    }
    if (!sourceCoordinator.RequestActivate(CastSource::AirPlay, L"test AirPlay start")) {
        return fail("AirPlay should become active before HID arbitration test");
    }
    if (!arbitrationSource.InjectMediaFrameForTest(makeAxentFrame(0x2001, 100, 5000000)) ||
        !arbitrationSource.WaitForConsumedFramesForTest(1, 1000ms)) {
        return fail("first HID stream should be consumed for arbitration");
    }
    if (sourceCoordinator.ActiveSource() != CastSource::Hid || airPlayStops.load() != 1) {
        return fail("new HID stream should preempt the active AirPlay session");
    }
    if (!sourceCoordinator.RequestActivate(CastSource::AirPlay, L"test AirPlay preempt")) {
        return fail("AirPlay should preempt the active HID stream");
    }
    const auto privacyStoppedFlow = arbitrationSource.FlowControlState();
    if (privacyStoppedFlow.at("mediaLease") != true ||
        privacyStoppedFlow.at("productStopLatched") != true) {
        return fail("AirPlay preemption should retain the HID lease and latch the old stream");
    }
    if (!arbitrationSource.InjectMediaFrameForTest(makeAxentFrame(0x2001, 101, 5033333)) ||
        !arbitrationSource.WaitForConsumedFramesForTest(2, 1000ms)) {
        return fail("latched HID stream frame should reach the arbitration boundary");
    }
    {
        std::lock_guard<std::mutex> lock(arbitrationPayloadMutex);
        if (arbitrationPayloads.size() != 1) {
            return fail("the preempted HID stream must not immediately take back AirPlay");
        }
    }
    if (!arbitrationSource.InjectMediaFrameForTest(makeAxentFrame(0x2001, 1, 0, false)) ||
        !arbitrationSource.WaitForConsumedFramesForTest(3, 1000ms)) {
        return fail("same-ID sequence reset non-keyframe should reach arbitration");
    }
    {
        std::lock_guard<std::mutex> lock(arbitrationPayloadMutex);
        if (arbitrationPayloads.size() != 1) {
            return fail("same-ID reset must wait for a keyframe before resuming media");
        }
    }
    if (sourceCoordinator.ActiveSource() != CastSource::AirPlay || airPlayStops.load() != 1 ||
        arbitrationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("same-ID reset non-keyframe should retain the privacy latch");
    }
    if (!arbitrationSource.InjectMediaFrameForTest(makeAxentFrame(0x2001, 2, 33333)) ||
        !arbitrationSource.WaitForConsumedFramesForTest(4, 1000ms)) {
        return fail("same-ID reset keyframe should reach arbitration");
    }
    {
        std::lock_guard<std::mutex> lock(arbitrationPayloadMutex);
        if (arbitrationPayloads.size() != 2) {
            return fail("same-ID reset keyframe should resume media after preempting AirPlay");
        }
    }
    if (sourceCoordinator.ActiveSource() != CastSource::Hid || airPlayStops.load() != 2 ||
        arbitrationSource.FlowControlState().at("productStopLatched") != false) {
        return fail("same-ID HID generation reset should clear the privacy latch and become active");
    }
    if (!sourceCoordinator.RequestActivate(CastSource::AirPlay, L"test AirPlay gap preempt")) {
        return fail("AirPlay should preempt the restarted HID generation");
    }
    if (!arbitrationSource.InjectMediaFrameForTest(makeAxentFrame(0x2001, 3, 66666)) ||
        !arbitrationSource.WaitForConsumedFramesForTest(5, 1000ms)) {
        return fail("continuous restarted HID frame should reach the arbitration boundary");
    }
    {
        std::lock_guard<std::mutex> lock(arbitrationPayloadMutex);
        if (arbitrationPayloads.size() != 2) {
            return fail("continuous restarted HID generation must remain suppressed");
        }
    }
    std::this_thread::sleep_for(1600ms);
    if (!arbitrationSource.InjectMediaFrameForTest(makeAxentFrame(0x2001, 4, 99999, false)) ||
        !arbitrationSource.WaitForConsumedFramesForTest(6, 1000ms)) {
        return fail("same-ID non-keyframe after a media gap should reach arbitration");
    }
    {
        std::lock_guard<std::mutex> lock(arbitrationPayloadMutex);
        if (arbitrationPayloads.size() != 2) {
            return fail("same-ID media gap must wait for a keyframe before resuming");
        }
    }
    if (sourceCoordinator.ActiveSource() != CastSource::AirPlay || airPlayStops.load() != 2 ||
        arbitrationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("same-ID media-gap non-keyframe should retain the privacy latch");
    }
    if (!arbitrationSource.InjectMediaFrameForTest(makeAxentFrame(0x2001, 5, 133332)) ||
        !arbitrationSource.WaitForConsumedFramesForTest(7, 1000ms)) {
        return fail("same-ID keyframe after a media gap should reach arbitration");
    }
    {
        std::lock_guard<std::mutex> lock(arbitrationPayloadMutex);
        if (arbitrationPayloads.size() != 3) {
            return fail("same-ID keyframe after a media gap should resume media");
        }
    }
    if (sourceCoordinator.ActiveSource() != CastSource::Hid || airPlayStops.load() != 3 ||
        arbitrationSource.FlowControlState().at("productStopLatched") != false) {
        return fail("same-ID HID stream after media gap should become active");
    }
    if (!sourceCoordinator.RequestActivate(CastSource::AirPlay, L"test AirPlay stream-ID preempt")) {
        return fail("AirPlay should preempt HID before replacement stream-ID test");
    }
    if (!arbitrationSource.InjectMediaFrameForTest(makeAxentFrame(0x2002, 1, 3000, false)) ||
        !arbitrationSource.WaitForConsumedFramesForTest(8, 1000ms)) {
        return fail("replacement HID stream ID should be consumed for arbitration");
    }
    {
        std::lock_guard<std::mutex> lock(arbitrationPayloadMutex);
        if (arbitrationPayloads.size() != 4) {
            return fail("replacement HID stream ID should resume media");
        }
    }
    if (sourceCoordinator.ActiveSource() != CastSource::Hid || airPlayStops.load() != 4 ||
        arbitrationSource.FlowControlState().at("productStopLatched") != false) {
        return fail("replacement HID stream ID should become active");
    }
    arbitrationSource.Shutdown();

    auto keyFrameState = std::make_shared<KeyFrameAdapterState>();
    axent::AxentHostOptions keyFrameHostOptions;
    keyFrameHostOptions.enable_mock_adapter = false;
    keyFrameHostOptions.enable_axtp_adapter = true;
    keyFrameHostOptions.axtp_adapter_factory =
        [keyFrameState](axent::AxtpAdapterConfig) -> std::unique_ptr<axent::Adapter> {
        return std::make_unique<KeyFrameAdapter>(keyFrameState);
    };
    nearcast::sources::EmbeddedAxentSource keyFrameSource(keyFrameHostOptions);
    keyFrameSource.DisableMediaCoreForTest();
    if (FAILED(keyFrameSource.Initialize(options))) {
        return fail("Embedded Axent source should initialize with a fake AXTP adapter");
    }
    const auto keyFrameResult = keyFrameSource.RequestKeyFrameFromControl({
        {"streamId", 4097},
        {"reason", "test"},
    });
    if (keyFrameResult.at("accepted") != true) {
        return fail("embedded Axent keyframe request should be accepted");
    }
    if (keyFrameState->calls != 1 ||
        keyFrameState->lastMethod != "video.requestKeyFrame" ||
        keyFrameState->lastParams.at("streamId") != 4097 ||
        keyFrameState->lastParams.at("reason") != "test") {
        return fail("embedded Axent keyframe request should call the AXTP adapter");
    }
    const auto keyFrameFlow = keyFrameSource.FlowControlState();
    if (keyFrameFlow.at("keyframeRequestCount") != 1 ||
        keyFrameFlow.at("controlKeyFrameRequests") != 1 ||
        keyFrameFlow.at("keyFrameRequestFailures") != 0) {
        return fail("flow should expose embedded keyframe request counters");
    }
    keyFrameSource.Shutdown();

    HidAppOptions pushAsyncOptions = options;
    pushAsyncOptions.mediaDeliveryMode = HidMediaDeliveryMode::PushAsync;
    nearcast::sources::EmbeddedAxentSource pushAsyncSource(hostOptions);
    pushAsyncSource.DisableMediaCoreForTest();
    if (FAILED(pushAsyncSource.Initialize(pushAsyncOptions))) {
        return fail("Embedded Axent source should initialize in push-async delivery mode");
    }
    const auto pushAsyncFlow = pushAsyncSource.FlowControlState();
    if (pushAsyncFlow.at("configuredDeliveryMode") != "push-async") {
        return fail("flow should report the configured push-async delivery mode");
    }
    if (pushAsyncFlow.at("deliveryMode") != "push") {
        return fail("push-async delivery mode should still report push delivery");
    }
    if (pushAsyncFlow.at("subscriptionDispatch") != "async-queued") {
        return fail("push-async delivery mode should use async queued subscription dispatch");
    }
    if (!pushAsyncSource.InjectMediaFrameForTest(makeAxentFrame(0x1002, 2, 2000))) {
        return fail("push-async mode test frame injection should succeed");
    }
    if (!pushAsyncSource.WaitForConsumedFramesForTest(1, 1000ms)) {
        return fail("push-async mode should consume the injected frame");
    }
    if (!waitForFlowCounter(pushAsyncSource, "subscriptionDeliveredFrames", 1, 1000ms)) {
        return fail("push-async mode should finish asynchronous subscription delivery");
    }
    const auto afterPushAsyncFrameFlow = pushAsyncSource.FlowControlState();
    if (afterPushAsyncFrameFlow.at("subscriptionReceivedFrames") != 1 ||
        afterPushAsyncFrameFlow.at("subscriptionDeliveredFrames") != 1) {
        return fail("push-async mode should count subscription delivery");
    }
    pushAsyncSource.Shutdown();
    if (pushAsyncSource.FlowControlState().at("mediaLease") != false) {
        return fail("push-async mode shutdown should leave the media lease released");
    }

    HidAppOptions autoOptions = options;
    autoOptions.mediaDeliveryMode = HidMediaDeliveryMode::Auto;
    nearcast::sources::EmbeddedAxentSource autoSource(hostOptions);
    autoSource.DisableMediaCoreForTest();
    if (FAILED(autoSource.Initialize(autoOptions))) {
        return fail("Embedded Axent source should initialize in auto delivery mode");
    }
    const auto autoFlow = autoSource.FlowControlState();
    if (autoFlow.at("configuredDeliveryMode") != "auto") {
        return fail("flow should report the configured auto delivery mode");
    }
    if (autoFlow.at("deliveryMode") != "push" ||
        autoFlow.at("subscriptionDispatch") != "direct") {
        return fail("auto delivery mode should prefer direct push delivery");
    }
    autoSource.Shutdown();
    if (autoSource.FlowControlState().at("mediaLease") != false) {
        return fail("auto mode shutdown should leave the media lease released");
    }

    HidAppOptions relayOptions = options;
    relayOptions.mediaDeliveryMode = HidMediaDeliveryMode::Relay;
    nearcast::sources::EmbeddedAxentSource relaySource(hostOptions);
    std::mutex relayPayloadMutex;
    std::vector<nearcast::sources::AxentMediaPayload> relayPayloads;
    relaySource.SetMediaPayloadSinkForTest(
        [&](const nearcast::sources::AxentMediaPayload& payload) {
            std::lock_guard<std::mutex> lock(relayPayloadMutex);
            relayPayloads.push_back(payload);
        });
    relaySource.DisableMediaCoreForTest();

    if (FAILED(relaySource.Initialize(relayOptions))) {
        return fail("Embedded Axent source should initialize in relay delivery mode");
    }
    const auto relayFlow = relaySource.FlowControlState();
    if (relayFlow.at("configuredDeliveryMode") != "relay") {
        return fail("flow should report the configured relay delivery mode");
    }
    if (relayFlow.at("deliveryMode") != "relay") {
        return fail("relay delivery mode should use the relay media path");
    }
    if (relayFlow.at("subscriptionDispatch") != "none") {
        return fail("relay delivery mode should not have subscription dispatch");
    }
    if (relayFlow.at("subscriptionReceivedFrames") != 0 ||
        relayFlow.at("subscriptionDeliveredFrames") != 0) {
        return fail("relay delivery mode should not use subscription counters before media");
    }
    if (!relaySource.InjectMediaFrameForTest(makeAxentFrame(0x1002, 2, 2000))) {
        return fail("relay mode test frame injection should succeed");
    }
    if (!relaySource.WaitForConsumedFramesForTest(1, 1000ms)) {
        return fail("relay mode should consume the injected frame");
    }
    {
        std::lock_guard<std::mutex> lock(relayPayloadMutex);
        if (relayPayloads.size() != 1) {
            return fail("relay mode media payload sink should receive one payload");
        }
        if (relayPayloads.front().kind != nearcast::media::EncodedMediaKind::Video) {
            return fail("relay mode media payload should be video");
        }
    }
    const auto afterRelayFrameFlow = relaySource.FlowControlState();
    if (afterRelayFrameFlow.at("bridgeVideoFrames") != 1) {
        return fail("relay mode flow should count bridge video frames");
    }
    if (afterRelayFrameFlow.at("relayPublishedFrames") != 1 ||
        afterRelayFrameFlow.at("relayReadFrames") != 1) {
        return fail("relay mode should publish and read through the relay counters");
    }
    if (afterRelayFrameFlow.at("subscriptionReceivedFrames") != 0 ||
        afterRelayFrameFlow.at("subscriptionDeliveredFrames") != 0) {
        return fail("relay mode should not use subscription counters after media");
    }
    if (afterRelayFrameFlow.at("consumedFrames") != 1) {
        return fail("relay mode flow should count consumed frames");
    }
    relaySource.Shutdown();
    if (relaySource.FlowControlState().at("mediaLease") != false) {
        return fail("relay mode shutdown should leave the media lease released");
    }
    return 0;
}
