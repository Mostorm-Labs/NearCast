#include "sources/EmbeddedAxentSource.h"

#include <chrono>
#include <iostream>
#include <mutex>
#include <vector>

namespace {

int fail(const char* message)
{
    std::cerr << message << '\n';
    return 1;
}

axent::MediaFrame makeAxentFrame(std::uint32_t streamId,
                                 std::uint64_t sequenceId,
                                 std::uint64_t cursor)
{
    axent::MediaFrame frame;
    frame.stream_id = streamId;
    frame.kind = axent::MediaKind::Video;
    frame.codec = axent::MediaCodec::H264;
    frame.sequence_id = sequenceId;
    frame.cursor = cursor;
    frame.timestamp_us = cursor;
    frame.flags = axent::MediaFrameFlag::KeyFrame | axent::MediaFrameFlag::EndOfFrame;
    frame.payload = {0x00, 0x00, 0x01, 0x65};
    return frame;
}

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

    const auto flow = source.FlowControlState();
    if (flow.at("provider") != "axent-embedded") {
        return fail("flow provider should be axent-embedded");
    }
    if (flow.at("mediaLease") != true) {
        return fail("flow should report an acquired media lease");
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
    if (flow.at("relayQueueLimitFrames") != 64) {
        return fail("flow should report the relay frame limit");
    }
    if (flow.at("subscriptionQueueLimitFrames") != 2) {
        return fail("flow should report the subscription frame limit");
    }
    if (flow.at("videoQueueDepth") != flow.at("maxObservedVideoQueueFrames")) {
        return fail("legacy videoQueueDepth should mirror maxObservedVideoQueueFrames");
    }
    if (!source.InjectMediaFrameForTest(makeAxentFrame(0x1001, 1, 1000))) {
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
        if (payloads.front().kind != axtp::mediahost::MediaKind::Video) {
            return fail("media payload should be video");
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
    if (stoppedFlow.at("mediaLease") != false) {
        return fail("control stop should release the media lease");
    }

    if (FAILED(source.Initialize(options))) {
        return fail("Embedded Axent source should reinitialize after control stop");
    }
    const auto reinitializedFlow = source.FlowControlState();
    if (reinitializedFlow.at("mediaLease") != true) {
        return fail("reinitialize should reacquire a media lease");
    }
    std::thread controlStopThread([&source]() {
        (void)source.StopSessionFromControl({{"reason", "concurrent-test"}});
    });
    std::thread shutdownThread([&source]() {
        source.Shutdown();
    });
    controlStopThread.join();
    shutdownThread.join();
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
        if (relayPayloads.front().kind != axtp::mediahost::MediaKind::Video) {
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
