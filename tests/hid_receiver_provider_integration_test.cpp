#ifdef NDEBUG
#undef NDEBUG
#endif

#include "sources/HidReceiverProvider.h"
#include "sources/AxentMediaBridge.h"
#include "media/gstreamer/GStreamerRuntime.h"

#include <windows.h>

#include <cassert>
#include <atomic>
#include <chrono>
#include <functional>
#include <filesystem>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;
using nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime;
using nearcast::media::gstreamer::presentation::HidUnifiedPresentationOptions;
using nearcast::media::gstreamer::presentation::PresentationOutputMode;
using nearcast::sources::HidReceiverProjectionRequest;
using nearcast::sources::HidReceiverProvider;
using nearcast::sources::HidReceiverProviderOptions;

std::string utf8(const std::wstring& value)
{
    if (value.empty()) return {};
    const int required = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
        nullptr, 0, nullptr, nullptr);
    assert(required > 0);
    std::string result(static_cast<std::size_t>(required), '\0');
    assert(WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
        result.data(), required, nullptr, nullptr) == required);
    return result;
}

axent::DeviceSnapshot device(std::string id, std::string endpoint)
{
    axent::DeviceSnapshot result;
    result.id = std::move(id);
    result.adapter = "mock";
    result.identity.model = "NA20";
    result.connection.online = true;
    result.connection.transport = "hid";
    result.endpoint_id = std::move(endpoint);
    return result;
}

HidReceiverProjectionRequest request(std::string inventoryKey, std::string deviceId)
{
    HidReceiverProjectionRequest result;
    result.inventoryKey = std::move(inventoryKey);
    result.acquire.client_id = "nearcast-hid-provider-test";
    result.acquire.device_id = std::move(deviceId);
    result.acquire.media = true;
    return result;
}

bool waitUntil(const std::function<bool()>& predicate,
               std::chrono::milliseconds timeout = 2000ms)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do {
        if (predicate()) return true;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return predicate();
}

std::shared_ptr<HidConcurrentPresentationRuntime> startRuntime(
    bool enableAudio = false, std::uint32_t presentationCapacity = 1)
{
    auto runtime = std::make_shared<HidConcurrentPresentationRuntime>();
    HidUnifiedPresentationOptions options;
    options.outputMode = PresentationOutputMode::SyntheticTest;
    options.enableVideo = true;
    options.enableAudio = enableAudio;
    options.presentationCapacity = presentationCapacity;
    assert(runtime->Start(options));
    return runtime;
}

void publishReadyVideo(axent::AxentHost& host,
                       const std::string& sessionId,
                       std::uint32_t streamId,
                       std::uint64_t timestampUs);
std::string sessionFor(const HidReceiverProvider& provider,
                       const std::string& inventoryKey);

void testCapacityTwoProviderProjectionsAndFifoVictimRetention()
{
    axent::AxentHost host;
    assert(host.start());
    host.upsert_device(device("device-a", "endpoint/a"));
    host.upsert_device(device("device-b", "endpoint/b"));
    host.upsert_device(device("device-c", "endpoint/c"));

    auto runtime = startRuntime(false, 2);
    HidReceiverProvider provider(host, runtime);
    assert(provider.Reconcile({request("endpoint/a", "device-a"),
                               request("endpoint/b", "device-b"),
                               request("endpoint/c", "device-c")}));
    assert(waitUntil([&] {
        return provider.Snapshot().activeProjectionCount == 3 &&
            runtime->Snapshot().sessionCount == 3;
    }));
    const auto sessionA = sessionFor(provider, "endpoint/a");
    const auto sessionB = sessionFor(provider, "endpoint/b");
    const auto sessionC = sessionFor(provider, "endpoint/c");
    assert(!sessionA.empty() && !sessionB.empty() && !sessionC.empty());

    publishReadyVideo(host, sessionA, 0x5101, 1000);
    assert(waitUntil([&] {
        const auto snapshot = runtime->Snapshot();
        return snapshot.presentedSessions.size() == 1 &&
            snapshot.presentedSessions[0].id == sessionA;
    }));
    publishReadyVideo(host, sessionB, 0x5201, 2000);
    assert(waitUntil([&] {
        const auto snapshot = runtime->Snapshot();
        return snapshot.presentedSessions.size() == 2 &&
            snapshot.presentedSessions[0].id == sessionA &&
            snapshot.presentedSessions[1].id == sessionB;
    }));
    const auto before = runtime->Snapshot();

    publishReadyVideo(host, sessionC, 0x5301, 3000);
    assert(waitUntil([&] {
        const auto snapshot = runtime->Snapshot();
        return snapshot.presentedSessions.size() == 2 &&
            snapshot.presentedSessions[0].id == sessionC &&
            snapshot.presentedSessions[1].id == sessionB;
    }));
    const auto after = runtime->Snapshot();
    assert(after.slots[0].slotId == before.slots[0].slotId &&
        after.slots[0].occupant->id == sessionC &&
        after.slots[1] == before.slots[1] &&
        after.slotGeometry[1] == before.slotGeometry[1] &&
        after.videoPipeline.pipelineId == before.videoPipeline.pipelineId &&
        after.videoPipeline.pipelineEpoch == before.videoPipeline.pipelineEpoch);

    provider.DrainRetentionRequests();
    assert(waitUntil([&] {
        const auto snapshot = provider.Snapshot();
        return snapshot.activeProjectionCount == 2 &&
            sessionFor(provider, "endpoint/a").empty() &&
            sessionFor(provider, "endpoint/b") == sessionB &&
            sessionFor(provider, "endpoint/c") == sessionC;
    }));

    provider.Stop();
    runtime->Stop();
    host.stop();
}

void publishReadyVideo(axent::AxentHost& host,
                       const std::string& sessionId,
                       std::uint32_t streamId,
                       std::uint64_t timestampUs)
{
    axent::MediaStreamDescriptor descriptor;
    descriptor.key = {sessionId, streamId, 1};
    descriptor.kind = axent::MediaKind::Video;
    descriptor.codec = axent::MediaCodec::H264;
    descriptor.source = "wireless_cast_video";
    descriptor.transport_format = "annexb";
    descriptor.alignment = "au";
    descriptor.stream_profile = "media.video";
    descriptor.cursor_unit = "timestampUs";
    assert(host.publish_media_stream_event(
        sessionId, {axent::MediaStreamEventKind::Opened, descriptor}));

    axent::MediaFrame frame;
    frame.session_id = sessionId;
    frame.stream_id = streamId;
    frame.kind = axent::MediaKind::Video;
    frame.codec = axent::MediaCodec::H264;
    frame.sequence_id = 1;
    frame.cursor = timestampUs;
    frame.timestamp_us = timestampUs;
    frame.flags = axent::MediaFrameFlag::KeyFrame |
        axent::MediaFrameFlag::EndOfFrame;
    frame.generation = 1;
    // This suite uses PrepareSyntheticBranch (raw 64x64 BGRA), not an encoded
    // decoder. Keep the Axent metadata seam but feed a complete raw buffer so
    // sustained ingress cannot create unrelated malformed-buffer bus errors.
    frame.payload.assign(64U * 64U * 4U, 0x80);
    assert(host.publish_media_frame(sessionId, std::move(frame)));
}

void publishVideoFrame(axent::AxentHost& host,
                       const std::string& sessionId,
                       std::uint32_t streamId,
                       std::uint64_t sequenceId,
                       std::uint64_t timestampUs,
                       bool keyFrame)
{
    axent::MediaFrame frame;
    frame.session_id = sessionId;
    frame.stream_id = streamId;
    frame.kind = axent::MediaKind::Video;
    frame.codec = axent::MediaCodec::H264;
    frame.sequence_id = sequenceId;
    frame.cursor = timestampUs;
    frame.timestamp_us = timestampUs;
    frame.flags = axent::MediaFrameFlag::EndOfFrame;
    if (keyFrame) frame.flags = frame.flags | axent::MediaFrameFlag::KeyFrame;
    frame.generation = 1;
    frame.payload.assign(64U * 64U * 4U, 0x80);
    assert(host.publish_media_frame(sessionId, std::move(frame)));
}

std::string sessionFor(const HidReceiverProvider& provider,
                       const std::string& inventoryKey)
{
    const auto snapshot = provider.Snapshot();
    for (const auto& projection : snapshot.projections) {
        if (projection.inventoryKey == inventoryKey) return projection.axentSessionId;
    }
    return {};
}

void testTwoAxentProjectionsAndExactVictimRetention()
{
    axent::AxentHost host;
    assert(host.start());
    host.upsert_device(device("device-a", "endpoint/a"));
    host.upsert_device(device("device-b", "endpoint/b"));

    auto runtime = startRuntime();
    HidReceiverProvider provider(host, runtime);
    const auto adoptedA = host.acquire_session(
        {"nearcast-selected-device-bootstrap", "device-a", true});
    assert(adoptedA.acquired);
    assert(provider.Reconcile({request("endpoint/a", "device-a"),
                               request("endpoint/b", "device-b")}, adoptedA));
    assert(waitUntil([&] {
        return provider.Snapshot().activeProjectionCount == 2 &&
            runtime->Snapshot().sessionCount == 2;
    }));

    const auto sessionA = sessionFor(provider, "endpoint/a");
    const auto sessionB = sessionFor(provider, "endpoint/b");
    assert(sessionA == adoptedA.session_id && !sessionB.empty() && sessionA != sessionB);

    publishReadyVideo(host, sessionA, 0x1001, 1000);
    assert(waitUntil([&] {
        const auto presented = runtime->Snapshot().presentedSession;
        return presented && presented->id == sessionA;
    }));
    publishReadyVideo(host, sessionB, 0x2001, 2000);
    assert(waitUntil([&] {
        const auto presented = runtime->Snapshot().presentedSession;
        return presented && presented->id == sessionB;
    }));

    const auto blockedA = host.acquire_session(
        {"probe-before-retention", "device-a", true});
    assert(!blockedA.acquired && blockedA.status == axent::ControlStatus::Busy);

    provider.DrainRetentionRequests();
    assert(waitUntil([&] {
        return provider.Snapshot().activeProjectionCount == 1 &&
            runtime->Snapshot().sessionCount == 1;
    }));

    const auto releasedA = host.acquire_session(
        {"probe-after-retention", "device-a", true});
    assert(releasedA.acquired);
    const auto stillOwnedB = host.acquire_session(
        {"probe-exact-victim", "device-b", true});
    assert(!stillOwnedB.acquired && stillOwnedB.status == axent::ControlStatus::Busy);
    host.release_session(releasedA.session_id, "test-complete");

    provider.Stop();
    runtime->Stop();
    host.stop();
}

void testDelayedRetentionCannotReleaseReplacementProjection()
{
    axent::AxentHost host;
    assert(host.start());
    host.upsert_device(device("device-a", "endpoint/a"));
    host.upsert_device(device("device-b", "endpoint/b"));

    auto runtime = startRuntime();
    HidReceiverProvider provider(host, runtime);
    const auto both = std::vector<HidReceiverProjectionRequest>{
        request("endpoint/a", "device-a"), request("endpoint/b", "device-b")};
    assert(provider.Reconcile(both));
    const auto oldSessionA = sessionFor(provider, "endpoint/a");
    const auto sessionB = sessionFor(provider, "endpoint/b");
    assert(!oldSessionA.empty() && !sessionB.empty());

    publishReadyVideo(host, oldSessionA, 0x3001, 3000);
    assert(waitUntil([&] {
        const auto presented = runtime->Snapshot().presentedSession;
        return presented && presented->id == oldSessionA;
    }));
    publishReadyVideo(host, sessionB, 0x4001, 4000);
    assert(waitUntil([&] {
        const auto presented = runtime->Snapshot().presentedSession;
        return presented && presented->id == sessionB;
    }));

    assert(provider.Reconcile({request("endpoint/b", "device-b")}));
    assert(provider.Reconcile(both));
    const auto replacementSessionA = sessionFor(provider, "endpoint/a");
    assert(!replacementSessionA.empty() && replacementSessionA != oldSessionA);

    provider.DrainRetentionRequests();
    assert(provider.Snapshot().activeProjectionCount == 2);
    const auto replacementStillOwned = host.acquire_session(
        {"probe-stale-retention", "device-a", true});
    assert(!replacementStillOwned.acquired &&
        replacementStillOwned.status == axent::ControlStatus::Busy);

    provider.Stop();
    runtime->Stop();
    host.stop();
}

void testProductAdmissionGatePrecedesRuntimeSubmission()
{
    axent::AxentHost host;
    assert(host.start());
    host.upsert_device(device("device-a", "endpoint/a"));

    auto runtime = startRuntime();
    std::atomic<std::uint32_t> observedPayloads{0};
    HidReceiverProviderOptions options;
    options.authorizePayload = [&](const auto&) {
        observedPayloads.fetch_add(1, std::memory_order_relaxed);
        return false;
    };
    HidReceiverProvider provider(host, runtime, std::move(options));
    assert(provider.Reconcile({request("endpoint/a", "device-a")}));

    const auto sessionA = sessionFor(provider, "endpoint/a");
    assert(!sessionA.empty());
    publishReadyVideo(host, sessionA, 0x5001, 5000);
    assert(waitUntil([&] {
        return observedPayloads.load(std::memory_order_relaxed) == 1;
    }));
    assert(!runtime->Snapshot().presentedSession.has_value());

    provider.Stop();
    runtime->Stop();
    host.stop();
}

void testProductQuiesceClosesEveryProjectionWithoutDisconnectingReceivers()
{
    axent::AxentHost host;
    assert(host.start());
    host.upsert_device(device("device-a", "endpoint/a"));
    host.upsert_device(device("device-b", "endpoint/b"));

    auto runtime = startRuntime(true);
    HidReceiverProvider provider(host, runtime);
    assert(provider.Reconcile({request("endpoint/a", "device-a"),
                               request("endpoint/b", "device-b")}));
    const auto snapshot = provider.Snapshot();
    assert(snapshot.activeProjectionCount == 2);
    const auto sessionA = sessionFor(provider, "endpoint/a");
    const auto sessionB = sessionFor(provider, "endpoint/b");
    assert(!sessionA.empty() && !sessionB.empty());
    const auto projectionA = std::find_if(
        snapshot.projections.begin(), snapshot.projections.end(),
        [](const auto& value) { return value.inventoryKey == "endpoint/a"; });
    assert(projectionA != snapshot.projections.end());
    const auto presentationSessionA = projectionA->presentationSession;

    publishReadyVideo(host, sessionA, 0x5101, 5100);
    assert(waitUntil([&] {
        const auto presented = runtime->Snapshot().presentedSession;
        return presented && presented->id == sessionA;
    }));

    axent::MediaStreamDescriptor audioDescriptorA;
    audioDescriptorA.key = {sessionA, 0x5102, 1};
    audioDescriptorA.kind = axent::MediaKind::Audio;
    audioDescriptorA.codec = axent::MediaCodec::Aac;
    audioDescriptorA.source = "wireless_cast_audio";
    audioDescriptorA.transport_format = "adts";
    audioDescriptorA.stream_profile = "media.audio";
    audioDescriptorA.cursor_unit = "timestampUs";
    audioDescriptorA.sample_rate = 48'000;
    audioDescriptorA.channels = 1;
    assert(host.publish_media_stream_event(
        sessionA, {axent::MediaStreamEventKind::Opened, audioDescriptorA}));
    assert(waitUntil([&] {
        const auto state = runtime->SessionSnapshot(presentationSessionA);
        return state && state->audioBranch.has_value();
    }));

    axent::MediaStreamDescriptor descriptorB;
    descriptorB.key = {sessionB, 0x5201, 1};
    descriptorB.kind = axent::MediaKind::Video;
    descriptorB.codec = axent::MediaCodec::H264;
    descriptorB.source = "wireless_cast_video";
    descriptorB.transport_format = "annexb";
    descriptorB.alignment = "au";
    descriptorB.stream_profile = "media.video";
    descriptorB.cursor_unit = "timestampUs";
    assert(host.publish_media_stream_event(
        sessionB, {axent::MediaStreamEventKind::Opened, descriptorB}));

    assert(provider.QuiescePresentation());
    const auto quiesced = runtime->Snapshot();
    assert(quiesced.sessionCount == 2);
    assert(!quiesced.presentedSession.has_value());
    for (const auto& projection : provider.Snapshot().projections) {
        const auto state = runtime->SessionSnapshot(projection.presentationSession);
        assert(state.has_value());
        assert(!state->videoBranch.has_value());
        assert(!state->audioBranch.has_value());
    }
    const auto stillOwnedA = host.acquire_session(
        {"probe-quiesced-a", "device-a", true});
    const auto stillOwnedB = host.acquire_session(
        {"probe-quiesced-b", "device-b", true});
    assert(!stillOwnedA.acquired && stillOwnedA.status == axent::ControlStatus::Busy);
    assert(!stillOwnedB.acquired && stillOwnedB.status == axent::ControlStatus::Busy);

    publishVideoFrame(host, sessionA, 0x5101, 2, 5200, false);
    assert(waitUntil([&] {
        const auto state = runtime->SessionSnapshot(presentationSessionA);
        return state && state->videoBranch.has_value();
    }));
    assert(!runtime->Snapshot().presentedSession.has_value());

    publishVideoFrame(host, sessionA, 0x5101, 3, 5300, true);
    assert(waitUntil([&] {
        const auto presented = runtime->Snapshot().presentedSession;
        return presented && presented->id == sessionA;
    }));

    provider.Stop();
    runtime->Stop();
    host.stop();
}

void testLifecycleIngressBudgetIsBounded()
{
    axent::AxentHost host;
    assert(host.start());
    host.upsert_device(device("device-a", "endpoint/a"));

    auto runtime = startRuntime();
    HidReceiverProviderOptions options;
    options.maxPendingEvents = 0;
    HidReceiverProvider provider(host, runtime, options);
    assert(provider.Reconcile({request("endpoint/a", "device-a")}));

    const auto sessionA = sessionFor(provider, "endpoint/a");
    assert(!sessionA.empty());
    publishReadyVideo(host, sessionA, 0x6001, 6000);
    assert(waitUntil([&] {
        const auto snapshot = provider.Snapshot();
        return snapshot.droppedLifecycleEvents == 1;
    }));
    assert(!runtime->Snapshot().presentedSession.has_value());

    provider.Stop();
    runtime->Stop();
    host.stop();
}

void testArrivalAndQueueAgeSurviveProviderDispatchDelay()
{
    // A dispatch stall must not relabel already-arrived frames as fresh input.
    axent::AxentHost host;
    assert(host.start());
    host.upsert_device(device("timing-device", "timing-endpoint"));
    auto runtime = startRuntime();
    std::mutex mutex;
    std::condition_variable wake;
    bool entered = false;
    bool release = false;
    std::vector<nearcast::sources::HidReceiverFrameTiming> timings;
    HidReceiverProviderOptions options;
    options.authorizePayload = [&](const auto&) {
        std::unique_lock<std::mutex> lock(mutex);
        if (!entered) {
            entered = true;
            wake.notify_all();
            wake.wait(lock, [&] { return release; });
        }
        return true;
    };
    options.observeFrameTiming = [&](const auto& timing) {
        // This read must be safe: the observer must not hold provider/runtime locks.
        assert(runtime->Snapshot().started);
        std::lock_guard<std::mutex> lock(mutex);
        timings.push_back(timing);
    };
    HidReceiverProvider provider(host, runtime, options);
    assert(provider.Reconcile({request("timing-endpoint", "timing-device")}));
    const auto session = sessionFor(provider, "timing-endpoint");
    publishReadyVideo(host, session, 0x7001, 1'000'000);
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(wake.wait_for(lock, 2s, [&] { return entered; }));
    }
    publishVideoFrame(host, session, 0x7001, 2, 1'033'333, false);
    std::this_thread::sleep_for(150ms);
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    wake.notify_all();
    assert(waitUntil([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return timings.size() == 2;
    }));
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& timing : timings) {
            assert(timing.arrivalNs > 0 && timing.dispatchNs >= timing.arrivalNs);
            assert(timing.queueAgeMs >= 140);
            assert(timing.queueAgeMs == (timing.dispatchNs - timing.arrivalNs) / 1'000'000);
            assert(timing.sessionId == session && timing.trackGeneration == 1);
            assert(timing.submission.target.has_value());
            assert(timing.submission.clockNowNs > timing.submission.pipelineBaseTimeNs);
        }
        assert(timings[0].submission.target->targetClockTimeNs ==
            timings[0].submission.clockNowNs + 300'000'000);
        assert(timings[1].sourceTimestampUs == 1'033'333 && timings[1].sequence == 2);
        assert(timings[1].arrivalNs < timings[0].dispatchNs);
    }
    assert(waitUntil([&] {
        const auto state = runtime->Snapshot();
        return state.presentedSession && state.presentedSession->id == session;
    }));
    const auto projection = provider.Snapshot().projections.front().presentationSession;
    for (std::uint32_t sequence = 3; sequence <= 12; ++sequence) {
        // Ensure the real pipeline consumed its preceding sample. An empty
        // product queue must not be rejected by stale semantic byte accounting.
        assert(waitUntil([&] {
            const auto state = runtime->SessionSnapshot(projection);
            return state && state->videoBranch && state->videoBranch->queuedBuffers == 0;
        }));
        publishVideoFrame(host, session, 0x7001, sequence,
            1'000'000 + (sequence - 1) * 33'333, false);
        assert(waitUntil([&] {
            std::lock_guard<std::mutex> lock(mutex);
            return timings.size() == sequence;
        }));
        std::lock_guard<std::mutex> lock(mutex);
        if (timings.back().status != nearcast::media::gstreamer::presentation::
                HidUnifiedRouteStatus::Routed) {
            std::cerr << "sequence=" << sequence << " status=" << static_cast<int>(timings.back().status) << " rejected=" <<
                timings.back().submission.ingressDetail << '\n';
        }
        assert(timings.back().status == nearcast::media::gstreamer::presentation::
            HidUnifiedRouteStatus::Routed);
    }
    assert(runtime->Snapshot().submittedVideo == 12 && runtime->Snapshot().rejected == 0);
    provider.Stop();
    runtime->Stop();
    host.stop();
}

void testProviderBacklogReachesAudioRecoveryPolicy()
{
    axent::AxentHost host;
    assert(host.start());
    host.upsert_device(device("audio-timing", "audio-endpoint"));
    auto runtime = startRuntime(true);
    std::mutex mutex;
    std::condition_variable wake;
    bool blocked = false;
    bool release = false;
    std::vector<nearcast::sources::HidReceiverFrameTiming> timings;
    HidReceiverProviderOptions options;
    options.authorizePayload = [&](const auto& payload) {
        if (payload.stream.seqId == 2) {
            std::unique_lock<std::mutex> lock(mutex);
            blocked = true;
            wake.notify_all();
            wake.wait(lock, [&] { return release; });
        }
        return true;
    };
    options.observeFrameTiming = [&](const auto& t) {
        std::lock_guard<std::mutex> lock(mutex);
        timings.push_back(t);
    };
    HidReceiverProvider provider(host, runtime, options);
    assert(provider.Reconcile({request("audio-endpoint", "audio-timing")}));
    const auto session = sessionFor(provider, "audio-endpoint");
    axent::MediaStreamDescriptor descriptor;
    descriptor.key = {session, 0x7102, 1};
    descriptor.kind = axent::MediaKind::Audio;
    descriptor.codec = axent::MediaCodec::Aac;
    descriptor.transport_format = "adts";
    descriptor.cursor_unit = "timestampUs";
    descriptor.sample_rate = 48000;
    descriptor.channels = 2;
    assert(host.publish_media_stream_event(session, {axent::MediaStreamEventKind::Opened, descriptor}));
    auto publish = [&](std::uint32_t sequence, std::uint64_t cursor) {
        axent::MediaFrame frame;
        frame.session_id = session;
        frame.stream_id = 0x7102;
        frame.generation = 1;
        frame.kind = axent::MediaKind::Audio;
        frame.codec = axent::MediaCodec::Aac;
        frame.sequence_id = sequence;
        frame.cursor = frame.timestamp_us = cursor;
        frame.payload = {0xff, 0xf1, 0x4c, 0x80, 0x01, 0x3f, 0xfc, 0x00, 0x00};
        assert(host.publish_media_frame(session, std::move(frame)));
    };
    publish(1, 1'000'000);
    assert(waitUntil([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return timings.size() == 1;
    }));
    publish(2, 1'021'333);
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(wake.wait_for(lock, 2s, [&] { return blocked; }));
    }
    std::this_thread::sleep_for(600ms);
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    wake.notify_all();
    assert(waitUntil([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return timings.size() == 2;
    }));
    {
        std::lock_guard<std::mutex> lock(mutex);
        // The 600 ms host backlog, not a new source silence segment, must flush.
        assert(timings[1].submission.recovery == nearcast::media::gstreamer::presentation::
            HidUnifiedRecoveryDirective::FlushSegment);
        assert(timings[1].descriptorSampleRate == 48000 && timings[1].adtsSampleRate == 48000);
        assert(timings[1].status == nearcast::media::gstreamer::presentation::HidUnifiedRouteStatus::Routed);
    }
    provider.Stop();
    runtime->Stop();
    host.stop();
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    nearcast::media::gstreamer::RuntimeConfig config;
    if (argc >= 2 && argv[1] != nullptr) {
        const std::filesystem::path root(argv[1]);
        config.runtimeBinDirectory = utf8((root / L"bin").wstring());
        config.pluginPath = utf8((root / L"lib" / L"gstreamer-1.0").wstring());
        config.pluginSystemPath = config.pluginPath;
        config.pluginScanner = utf8(
            (root / L"libexec" / L"gstreamer-1.0" / L"gst-plugin-scanner.exe").wstring());
        config.registryPath = utf8((std::filesystem::temp_directory_path() /
            (L"nearcast-hid-provider-" + std::to_wstring(GetCurrentProcessId()) + L".bin")).wstring());
    }
    assert(nearcast::media::gstreamer::ConfigureGStreamerRuntime(config));
    testArrivalAndQueueAgeSurviveProviderDispatchDelay();
    testProviderBacklogReachesAudioRecoveryPolicy();
    testCapacityTwoProviderProjectionsAndFifoVictimRetention();
    testTwoAxentProjectionsAndExactVictimRetention();
    testDelayedRetentionCannotReleaseReplacementProjection();
    testProductAdmissionGatePrecedesRuntimeSubmission();
    testProductQuiesceClosesEveryProjectionWithoutDisconnectingReceivers();
    testLifecycleIngressBudgetIsBounded();
    return 0;
}
