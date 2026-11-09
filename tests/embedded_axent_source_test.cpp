#include "sources/EmbeddedAxentSource.h"
#include "TestJsonHelpers.h"
#include "media/gstreamer/GStreamerRuntime.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "CastSourceCoordinator.h"
#include "axent/core/adapter.hpp"
#include "core/control_operation_internal.hpp"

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

bool waitForProductStopLatch(nearcast::sources::EmbeddedAxentSource& source,
                             bool expected,
                             std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        if (source.FlowControlState().value("productStopLatched", false) == expected) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

bool waitForRecoveredMediaLease(nearcast::sources::EmbeddedAxentSource& source,
                                std::uint64_t minimumReconnects,
                                std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        const auto flow = source.FlowControlState();
        // hidReconnects counts attempts before lease acquisition completes.
        // Read both conditions from one snapshot rather than racing the worker.
        if (flow.value("hidReconnects", std::uint64_t{0}) >= minimumReconnects &&
            flow.at("mediaLease") == true) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

bool waitForActiveStreams(nearcast::sources::EmbeddedAxentSource& source,
                          std::uint32_t minimum,
                          std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        const auto status = source.StatusSnapshot(false);
        if (status.at("session").value("activeStreams", std::uint32_t{0}) >= minimum) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

bool waitForActiveSource(CastSourceCoordinator& coordinator,
                         CastSource expected,
                         std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        if (coordinator.ActiveSource() == expected) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

bool waitForPayloadCount(
    std::mutex& payloadMutex,
    const std::vector<nearcast::sources::AxentMediaPayload>& payloads,
    std::size_t minimum,
    std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(payloadMutex);
            if (payloads.size() >= minimum) {
                return true;
            }
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

bool payloadsContainKind(
    std::mutex& payloadMutex,
    const std::vector<nearcast::sources::AxentMediaPayload>& payloads,
    nearcast::media::EncodedMediaKind kind)
{
    std::lock_guard<std::mutex> lock(payloadMutex);
    for (const auto& payload : payloads) {
        if (payload.kind == kind) {
            return true;
        }
    }
    return false;
}

bool waitForRebuiltMediaPath(nearcast::sources::EmbeddedAxentSource& source,
                             std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        const auto flow = source.FlowControlState();
        const auto status = source.StatusSnapshot(false);
        if (flow.value("hidDisconnectCleanups", std::uint64_t{0}) >= 1 &&
            flow.value("hidReconnects", std::uint64_t{0}) >= 1 &&
            flow.value("mediaLease", false) &&
            flow.value("mediaLifecycleGateAvailable", false) &&
            status.at("backend").value("connected", false) &&
            status.at("backend").value("hostRunning", false)) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

bool flowCounterRemains(nearcast::sources::EmbeddedAxentSource& source,
                        const char* field,
                        std::uint64_t expected,
                        std::chrono::milliseconds duration)
{
    const auto deadline = std::chrono::steady_clock::now() + duration;
    do {
        if (source.FlowControlState().value(field, std::uint64_t{0}) != expected) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    return true;
}

template <typename Predicate>
bool waitForInventoryContext(
    nearcast::sources::EmbeddedAxentSource& source,
    std::string_view key,
    Predicate predicate,
    std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        const auto inventory = source.DeviceInventorySnapshot();
        const auto context = std::find_if(
            inventory.begin(), inventory.end(), [&](const auto& candidate) {
                return candidate.key == key;
            });
        if (context != inventory.end() && predicate(*context)) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

std::uint64_t autoKeyFrameTerminalCount(const nlohmann::json& flow)
{
    return flow.value("autoKeyFrameRequests", std::uint64_t{0}) +
        flow.value("autoKeyFrameRequestCancellations", std::uint64_t{0}) +
        flow.value("keyFrameRequestFailures", std::uint64_t{0}) +
        flow.value("autoKeyFrameRequestExpired", std::uint64_t{0});
}

bool waitForAutoKeyFrameSettlement(
    nearcast::sources::EmbeddedAxentSource& source,
    std::uint64_t previousTerminalCount,
    std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        const auto flow = source.FlowControlState();
        if (autoKeyFrameTerminalCount(flow) > previousTerminalCount &&
            !flow.value("autoKeyFrameRequestPending", false) &&
            !flow.value("autoKeyFrameRequestInFlight", false)) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

const nearcast::sources::DeviceContext* findInventoryContext(
    const std::vector<nearcast::sources::DeviceContext>& inventory,
    std::string_view key)
{
    const auto context = std::find_if(
        inventory.begin(), inventory.end(), [&](const auto& candidate) {
            return candidate.key == key;
        });
    return context == inventory.end() ? nullptr : &*context;
}

bool sendHotplugEvent(std::uint32_t vid,
                      std::uint32_t pid,
                      WPARAM event,
                      std::chrono::milliseconds timeout,
                      std::wstring_view deviceTag = L"nearcast-hotplug-test",
                      const nearcast::sources::EmbeddedAxentSource* expectedSource = nullptr)
{
    constexpr wchar_t kHotplugWindowClass[] = L"NearCastEmbeddedAxentHotplugWindow";
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    HWND hotplugWindow = nullptr;
    do {
        HWND candidate = nullptr;
        while ((candidate = FindWindowExW(
                    HWND_MESSAGE, candidate, kHotplugWindowClass, nullptr)) != nullptr) {
            DWORD processId = 0;
            GetWindowThreadProcessId(candidate, &processId);
            if (processId == GetCurrentProcessId() &&
                (!expectedSource || GetWindowLongPtrW(candidate, GWLP_USERDATA) ==
                    reinterpret_cast<LONG_PTR>(expectedSource))) {
                hotplugWindow = candidate;
                break;
            }
        }
        if (hotplugWindow != nullptr) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    if (hotplugWindow == nullptr) {
        return false;
    }

    std::wostringstream path;
    path << L"\\\\?\\hid#vid_" << std::hex << std::setw(4) << std::setfill(L'0')
         << (vid & 0xffffU) << L"&pid_" << std::setw(4) << (pid & 0xffffU)
         << L"#" << deviceTag;
    const std::wstring pathText = path.str();
    const std::size_t notificationSize =
        offsetof(DEV_BROADCAST_DEVICEINTERFACE_W, dbcc_name) +
        ((pathText.size() + 1) * sizeof(wchar_t));
    std::vector<std::byte> notificationStorage(notificationSize);
    auto* notification = reinterpret_cast<DEV_BROADCAST_DEVICEINTERFACE_W*>(
        notificationStorage.data());
    notification->dbcc_size = static_cast<DWORD>(notificationSize);
    notification->dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    std::memcpy(notification->dbcc_name,
                pathText.c_str(),
                (pathText.size() + 1) * sizeof(wchar_t));

    SendMessageW(hotplugWindow,
                 WM_DEVICECHANGE,
                 event,
                 reinterpret_cast<LPARAM>(notification));
    return true;
}

bool sendHotplugRemoval(std::uint32_t vid,
                        std::uint32_t pid,
                        std::chrono::milliseconds timeout,
                        std::wstring_view deviceTag = L"nearcast-hotplug-test")
{
    return sendHotplugEvent(
        vid, pid, DBT_DEVICEREMOVECOMPLETE, timeout, deviceTag);
}

bool sendHotplugArrival(std::uint32_t vid,
                        std::uint32_t pid,
                        std::chrono::milliseconds timeout,
                        std::wstring_view deviceTag = L"nearcast-hotplug-test",
                        const nearcast::sources::EmbeddedAxentSource* expectedSource = nullptr)
{
    return sendHotplugEvent(vid, pid, DBT_DEVICEARRIVAL, timeout, deviceTag, expectedSource);
}

bool waitForHotplugTeardown(nearcast::sources::EmbeddedAxentSource& source,
                            std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    nlohmann::json lastFlow;
    nlohmann::json lastStatus;
    do {
        lastFlow = source.FlowControlState();
        lastStatus = source.StatusSnapshot(false);
        if (lastFlow.value("hidDisconnectCleanups", std::uint64_t{0}) >= 1 &&
            lastFlow.value("mediaLifecycleGateAvailable", true) == false &&
            lastFlow.value("mediaLease", true) == false &&
            lastStatus.at("session").value("activeStreams", 1U) == 0) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    std::cerr << "hotplug teardown state cleanup="
              << lastFlow.value("hidDisconnectCleanups", std::uint64_t{0})
              << " lifecycleGateAvailable="
              << lastFlow.value("mediaLifecycleGateAvailable", false)
              << " mediaLease=" << lastFlow.value("mediaLease", false)
              << " sessionActive="
              << lastStatus.at("session").value("activeStreams", 0U) << '\n';
    return false;
}

axent::MediaFrame makeAxentFrame(std::uint32_t streamId,
                                 std::uint64_t sequenceId,
                                 std::uint64_t cursor,
                                 bool keyFrame = true,
                                 std::uint64_t generation = 0,
                                 std::string sessionId = {},
                                 axent::MediaCodec codec = axent::MediaCodec::H264)
{
    axent::MediaFrame frame;
    frame.stream_id = streamId;
    frame.kind = axent::MediaKind::Video;
    frame.codec = codec;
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
                                               axent::MediaCodec codec,
                                               axent::MediaStreamEventReason reason =
                                                   axent::MediaStreamEventReason::Unspecified)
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
    return {axent::MediaStreamEventKind::Opened, std::move(descriptor), reason};
}

axent::MediaStreamEvent makeClosedStreamEvent(std::uint32_t streamId,
                                               std::uint64_t generation,
                                               axent::MediaKind kind,
                                               axent::MediaCodec codec,
                                               axent::MediaStreamEventReason reason =
                                                   axent::MediaStreamEventReason::Unspecified)
{
    auto event = makeOpenedStreamEvent(streamId, generation, kind, codec, reason);
    event.kind = axent::MediaStreamEventKind::Closed;
    return event;
}

struct KeyFrameAdapterState {
    std::uint32_t calls = 0;
    std::string lastMethod;
    nlohmann::json lastParams;
};

// Test-only producer for the asynchronous key-frame path.  The private
// ControlOperationSource is deliberately used here rather than changing the
// public Axent contract or adding a production test seam: the test can hold
// call_async() at the exact point where EmbeddedAxentSource transfers the
// operation into its in-flight slot, then deterministically release/complete
// it from another thread.
struct AsyncKeyFrameAdapterState {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<nlohmann::json> calls;
    std::vector<std::shared_ptr<axent::ControlOperationSource>> sources;
    std::atomic<bool> present{true};
    bool blockFirstReturn = false;
    bool firstCallEntered = false;
    bool releaseFirstReturn = false;
    bool returnNullFirst = false;
    std::uint32_t cancelCalls = 0;
};

bool waitForAsyncKeyFrameCalls(
    const std::shared_ptr<AsyncKeyFrameAdapterState>& state,
    std::size_t minimum,
    std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(state->mutex);
    return state->cv.wait_for(lock, timeout, [&]() {
        return state->calls.size() >= minimum;
    });
}

std::shared_ptr<axent::ControlOperationSource> asyncKeyFrameSourceAt(
    const std::shared_ptr<AsyncKeyFrameAdapterState>& state,
    std::size_t index)
{
    std::lock_guard<std::mutex> lock(state->mutex);
    return index < state->sources.size() ? state->sources[index] : nullptr;
}

bool waitForAsyncKeyFrameCancellations(
    const std::shared_ptr<AsyncKeyFrameAdapterState>& state,
    std::uint32_t minimum,
    std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(state->mutex);
    return state->cv.wait_for(lock, timeout, [&]() {
        return state->cancelCalls >= minimum;
    });
}

class AsyncKeyFrameAdapter final : public axent::Adapter {
public:
    explicit AsyncKeyFrameAdapter(std::shared_ptr<AsyncKeyFrameAdapterState> state)
        : state_(std::move(state))
    {
    }

    axent::AdapterMetadata metadata() const override
    {
        return {"axtp", "Async key-frame test adapter", true, ""};
    }

    std::vector<axent::Capability> capabilities() const override
    {
        return {};
    }

    std::vector<axent::DeviceSnapshot> discover() override
    {
        if (!state_->present.load(std::memory_order_relaxed)) {
            return {};
        }
        axent::DeviceSnapshot device;
        device.id = "fake-axtp-device";
        device.adapter = "axtp";
        device.identity.model = "Fake async key-frame device";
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
        if (method == "video.requestKeyFrame") {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->calls.push_back(params);
            state_->cv.notify_all();
            return {axent::ControlStatus::Ok, {{"keyframeRequestCount", state_->calls.size()}}};
        }
        return {axent::ControlStatus::NotFound, {{"error", "method not found"}}};
    }

    axent::ControlOperationPtr call_async(
        const std::string& deviceId,
        const std::string& method,
        const nlohmann::json& params,
        axent::ControlCallOptions options = {}) override
    {
        (void)options;
        if (deviceId != "fake-axtp-device" || method != "video.requestKeyFrame") {
            return axent::make_completed_control_operation(
                {axent::ControlStatus::NotFound, {{"error", "method not found"}}});
        }

        auto source = std::make_shared<axent::ControlOperationSource>();
        source->set_cancel_handler([state = state_]() {
            std::lock_guard<std::mutex> lock(state->mutex);
            ++state->cancelCalls;
            state->cv.notify_all();
        });

        std::unique_lock<std::mutex> lock(state_->mutex);
        state_->calls.push_back(params);
        if (state_->returnNullFirst && state_->calls.size() == 1) {
            state_->cv.notify_all();
            return {};
        }
        state_->sources.push_back(source);
        const bool block = state_->blockFirstReturn && state_->calls.size() == 1;
        if (block) {
            state_->firstCallEntered = true;
            state_->cv.notify_all();
            state_->cv.wait(lock, [state = state_]() {
                return state->releaseFirstReturn;
            });
        }
        state_->cv.notify_all();
        return source->operation();
    }

    axent::ControlResult start_firmware_update(const std::string&,
                                               const std::string&) override
    {
        return {axent::ControlStatus::Unavailable, {{"error", "unsupported"}}};
    }

private:
    std::shared_ptr<AsyncKeyFrameAdapterState> state_;
};

axent::AxentHostOptions makeAsyncKeyFrameHostOptions(
    const std::shared_ptr<AsyncKeyFrameAdapterState>& state)
{
    axent::AxentHostOptions options;
    options.enable_mock_adapter = false;
    options.enable_axtp_adapter = true;
    options.axtp_adapter_factory = [state](axent::AxtpAdapterConfig) {
        return std::make_unique<AsyncKeyFrameAdapter>(state);
    };
    return options;
}

bool openAsyncKeyFrameVideoStream(
    nearcast::sources::EmbeddedAxentSource& source,
    std::uint32_t streamId,
    std::uint64_t generation)
{
    return source.InjectMediaStreamEventForTest(
               makeOpenedStreamEvent(streamId,
                                     generation,
                                     axent::MediaKind::Video,
                                     axent::MediaCodec::H264)) &&
        waitForFlowCounter(source,
                           "mediaLifecycleVideoOpened",
                           1,
                           std::chrono::milliseconds{1000});
}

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

struct DeferredDeviceAdapterState {
    std::atomic<bool> present{false};
};

class DeferredDeviceAdapter final : public axent::Adapter {
public:
    explicit DeferredDeviceAdapter(std::shared_ptr<DeferredDeviceAdapterState> state)
        : state_(std::move(state))
    {
    }

    axent::AdapterMetadata metadata() const override
    {
        return {"axtp", "Deferred HID Adapter", true, ""};
    }

    std::vector<axent::Capability> capabilities() const override
    {
        return {};
    }

    std::vector<axent::DeviceSnapshot> discover() override
    {
        if (!state_->present.load(std::memory_order_relaxed)) {
            return {};
        }
        axent::DeviceSnapshot device;
        device.id = "deferred-hid-device";
        device.adapter = "axtp";
        device.identity.model = "Deferred HID";
        device.connection.online = true;
        device.connection.transport = "hid";
        return {device};
    }

    axent::ControlResult call(const std::string& deviceId,
                              const std::string& method,
                              const nlohmann::json&) override
    {
        if (deviceId != "deferred-hid-device" || method != "video.requestKeyFrame") {
            return {axent::ControlStatus::NotFound, {{"error", "method not found"}}};
        }
        return {axent::ControlStatus::Ok, {{"keyframeRequestCount", 1}}};
    }

    axent::ControlResult start_firmware_update(const std::string&,
                                               const std::string&) override
    {
        return {axent::ControlStatus::Unavailable, {{"error", "unsupported"}}};
    }

private:
    std::shared_ptr<DeferredDeviceAdapterState> state_;
};

axent::AxentHostOptions makeDeferredDeviceHostOptions(
    const std::shared_ptr<DeferredDeviceAdapterState>& state)
{
    axent::AxentHostOptions options;
    options.enable_mock_adapter = false;
    options.enable_axtp_adapter = true;
    options.axtp_adapter_factory = [state](axent::AxtpAdapterConfig) {
        return std::make_unique<DeferredDeviceAdapter>(state);
    };
    return options;
}

class TwoDeviceAdapter final : public axent::Adapter {
public:
    axent::AdapterMetadata metadata() const override
    {
        return {"axtp", "Two-device selection test adapter", true, ""};
    }

    std::vector<axent::Capability> capabilities() const override
    {
        return {};
    }

    std::vector<axent::DeviceSnapshot> discover() override
    {
        axent::DeviceSnapshot deviceA;
        deviceA.id = "provider-a";
        deviceA.adapter = "axtp";
        deviceA.identity.model = "NA20";
        deviceA.connection.online = true;
        deviceA.connection.transport = "hid";
        deviceA.endpoint_id = "endpoint/device-a";
        auto deviceB = deviceA;
        deviceB.id = "provider-b";
        deviceB.endpoint_id = "endpoint/device-b";
        return {std::move(deviceA), std::move(deviceB)};
    }

    axent::ControlResult call(const std::string&,
                              const std::string&,
                              const nlohmann::json&) override
    {
        return {axent::ControlStatus::NotFound, {}};
    }

    axent::ControlResult start_firmware_update(const std::string&,
                                               const std::string&) override
    {
        return {axent::ControlStatus::Unavailable, {}};
    }
};

struct EndpointDispatchRecord {
    std::string deviceId;
    std::string sourceEndpointId;
    std::string destinationEndpointId;
    std::string method;
    nlohmann::json params;
};

struct StableEndpointAdapterState {
    std::mutex mutex;
    std::condition_variable cv;
    std::atomic<bool> deviceAPresent{true};
    std::atomic<bool> deviceBPresent{true};
    std::vector<EndpointDispatchRecord> records;
    std::uint32_t callRequests = 0;
    std::uint32_t asyncCallRequests = 0;
};

class StableEndpointAdapter final : public axent::Adapter {
public:
    explicit StableEndpointAdapter(
        std::shared_ptr<StableEndpointAdapterState> state)
        : state_(std::move(state))
    {
    }

    axent::AdapterMetadata metadata() const override
    {
        return {"axtp", "Stable endpoint dispatch test adapter", true, ""};
    }

    std::vector<axent::Capability> capabilities() const override
    {
        return {};
    }

    std::vector<axent::DeviceSnapshot> discover() override
    {
        std::vector<axent::DeviceSnapshot> devices;
        axent::DeviceSnapshot deviceA;
        deviceA.id = "provider-a";
        deviceA.adapter = "axtp";
        deviceA.identity.model = "NA20";
        deviceA.connection.online = true;
        deviceA.connection.transport = "hid";
        deviceA.endpoint_id = "endpoint/device-a";
        auto deviceB = deviceA;
        deviceB.id = "provider-b";
        deviceB.endpoint_id = "endpoint/device-b";
        if (state_->deviceAPresent.load(std::memory_order_relaxed)) {
            devices.push_back(std::move(deviceA));
        }
        if (state_->deviceBPresent.load(std::memory_order_relaxed)) {
            devices.push_back(std::move(deviceB));
        }
        return devices;
    }

    axent::ControlResult call(const std::string& deviceId,
                              const std::string& method,
                              const nlohmann::json& params) override
    {
        return call(axent::AdapterControlRequest{
            deviceId, {}, {}, axent::EndpointDeliveryMode::LocalProjection,
            method, params});
    }

    axent::ControlResult call(const axent::AdapterControlRequest& request) override
    {
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            ++state_->callRequests;
            state_->records.push_back({
                request.device_id,
                request.source_endpoint_id,
                request.destination_endpoint_id,
                request.method,
                request.params});
        }
        state_->cv.notify_all();
        return {axent::ControlStatus::Ok, {{"accepted", true}}};
    }

    axent::ControlOperationPtr call_async(
        const std::string& deviceId,
        const std::string& method,
        const nlohmann::json& params,
        axent::ControlCallOptions options = {}) override
    {
        return call_async(axent::AdapterControlRequest{
            deviceId, {}, {}, axent::EndpointDeliveryMode::LocalProjection,
            method, params}, std::move(options));
    }

    axent::ControlOperationPtr call_async(
        const axent::AdapterControlRequest& request,
        axent::ControlCallOptions) override
    {
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            ++state_->asyncCallRequests;
            state_->records.push_back({
                request.device_id,
                request.source_endpoint_id,
                request.destination_endpoint_id,
                request.method,
                request.params});
        }
        state_->cv.notify_all();
        return axent::make_completed_control_operation(
            {axent::ControlStatus::Ok, {{"accepted", true}}});
    }

    axent::ControlResult start_firmware_update(const std::string&,
                                               const std::string&) override
    {
        return {axent::ControlStatus::Unavailable, {}};
    }

private:
    std::shared_ptr<StableEndpointAdapterState> state_;
};

axent::AxentHostOptions makeStableEndpointHostOptions(
    const std::shared_ptr<StableEndpointAdapterState>& state)
{
    axent::AxentHostOptions options;
    options.enable_mock_adapter = false;
    options.enable_axtp_adapter = true;
    options.axtp_adapter_factory = [state](axent::AxtpAdapterConfig) {
        return std::make_unique<StableEndpointAdapter>(state);
    };
    return options;
}

std::vector<EndpointDispatchRecord> endpointDispatchRecords(
    const std::shared_ptr<StableEndpointAdapterState>& state)
{
    std::lock_guard<std::mutex> lock(state->mutex);
    return state->records;
}

std::pair<std::uint32_t, std::uint32_t> endpointDispatchCounts(
    const std::shared_ptr<StableEndpointAdapterState>& state)
{
    std::lock_guard<std::mutex> lock(state->mutex);
    return {state->callRequests, state->asyncCallRequests};
}

axent::AxentHostOptions makeTwoDeviceHostOptions()
{
    axent::AxentHostOptions options;
    options.enable_mock_adapter = false;
    options.enable_axtp_adapter = true;
    options.axtp_adapter_factory = [](axent::AxtpAdapterConfig) {
        return std::make_unique<TwoDeviceAdapter>();
    };
    return options;
}

struct HotplugAttributionAdapterState {
    std::atomic<bool> deviceAPresent{true};
    std::atomic<bool> deviceBPresent{true};
    bool legacyIdentity = false;
};

class HotplugAttributionAdapter final : public axent::Adapter {
public:
    explicit HotplugAttributionAdapter(
        std::shared_ptr<HotplugAttributionAdapterState> state)
        : state_(std::move(state))
    {
    }

    axent::AdapterMetadata metadata() const override
    {
        return {"axtp", "Hotplug attribution test adapter", true, ""};
    }

    std::vector<axent::Capability> capabilities() const override
    {
        return {};
    }

    std::vector<axent::DeviceSnapshot> discover() override
    {
        std::vector<axent::DeviceSnapshot> devices;
        if (state_->deviceAPresent.load(std::memory_order_relaxed)) {
            devices.push_back(MakeHotplugDevice(
                "nearcast-hotplug-test-a", state_->legacyIdentity ? "" : "endpoint/device-a"));
        }
        if (state_->deviceBPresent.load(std::memory_order_relaxed)) {
            devices.push_back(MakeHotplugDevice(
                "nearcast-hotplug-test-b", state_->legacyIdentity ? "" : "endpoint/device-b"));
        }
        return devices;
    }

    axent::ControlResult call(const std::string&,
                              const std::string&,
                              const nlohmann::json&) override
    {
        return {axent::ControlStatus::NotFound, {}};
    }

    axent::ControlResult start_firmware_update(const std::string&,
                                               const std::string&) override
    {
        return {axent::ControlStatus::Unavailable, {}};
    }

private:
    static axent::DeviceSnapshot MakeHotplugDevice(
        std::string tag,
        std::string endpoint)
    {
        axent::DeviceSnapshot device;
        device.id = "hid:beef:cafe:\\\\?\\hid#vid_beef&pid_cafe#" + tag;
        device.adapter = "axtp";
        device.identity.model = "NA20";
        device.connection.online = true;
        device.connection.transport = "hid";
        device.endpoint_id = std::move(endpoint);
        return device;
    }

    std::shared_ptr<HotplugAttributionAdapterState> state_;
};

axent::AxentHostOptions makeHotplugAttributionHostOptions(
    const std::shared_ptr<HotplugAttributionAdapterState>& state)
{
    axent::AxentHostOptions options;
    options.enable_mock_adapter = false;
    options.enable_axtp_adapter = true;
    options.axtp_adapter_factory = [state](axent::AxtpAdapterConfig) {
        return std::make_unique<HotplugAttributionAdapter>(state);
    };
    return options;
}

bool TestHotplugNewestSelectionAndDeferredCastHandoff()
{
    using namespace std::chrono_literals;

    auto state = std::make_shared<HotplugAttributionAdapterState>();
    state->deviceBPresent.store(false, std::memory_order_relaxed);
    nearcast::sources::EmbeddedAxentSource source(
        makeHotplugAttributionHostOptions(state));
    source.DisableMediaCoreForTest();

    HidAppOptions options;
    options.provider = HidProviderMode::AxentEmbedded;
    options.vid = 0xbeef;
    options.pid = 0xcafe;
    options.selectedDeviceEndpointPath =
        (std::filesystem::temp_directory_path() /
         (L"nearcast-hotplug-newest-" +
          std::to_wstring(GetCurrentProcessId()) + L".json")).wstring();
    std::error_code storeError;
    std::filesystem::remove(options.selectedDeviceEndpointPath, storeError);
    if (FAILED(source.Initialize(options))) {
        return false;
    }

    state->deviceBPresent.store(true, std::memory_order_relaxed);
    if (!sendHotplugArrival(options.vid, options.pid, 1000ms,
                            L"nearcast-hotplug-newest-b") ||
        !waitForInventoryContext(source, "endpoint/device-b",
                                 [](const auto& context) {
                                     return context.lease_active &&
                                         !context.session_id.empty();
                                 },
                                 5000ms) ||
        source.StatusSnapshot(false).at("deviceInventory").value(
            "selectedKey", std::string{}) != "endpoint/device-b") {
        source.Shutdown();
        std::filesystem::remove(options.selectedDeviceEndpointPath, storeError);
        return false;
    }

    if (!source.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x4401, 81, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !waitForFlowCounter(source, "mediaLifecycleVideoOpened", 1, 1000ms) ||
        !source.InjectMediaFrameForTest(makeAxentFrame(0x4401, 1, 1000, true, 81)) ||
        !source.WaitForConsumedFramesForTest(1, 1000ms)) {
        source.Shutdown();
        std::filesystem::remove(options.selectedDeviceEndpointPath, storeError);
        return false;
    }

    state->deviceAPresent.store(false, std::memory_order_relaxed);
    if (!sendHotplugRemoval(options.vid, options.pid, 1000ms,
                            L"nearcast-hotplug-newest-a") ||
        !waitForInventoryContext(source, "endpoint/device-a",
                                 [](const auto& context) {
                                     return !context.online;
                                 },
                                 5000ms)) {
        source.Shutdown();
        std::filesystem::remove(options.selectedDeviceEndpointPath, storeError);
        return false;
    }
    state->deviceAPresent.store(true, std::memory_order_relaxed);
    if (!sendHotplugArrival(options.vid, options.pid, 1000ms,
                            L"nearcast-hotplug-newest-a-rearrival")) {
        source.Shutdown();
        std::filesystem::remove(options.selectedDeviceEndpointPath, storeError);
        return false;
    }
    const auto deferredStatus = source.StatusSnapshot(false);
    if (deferredStatus.at("deviceInventory").value(
            "selectedKey", std::string{}) != "endpoint/device-b" ||
        deferredStatus.at("deviceInventory").value(
            "pendingSelectionKey", std::string{}) != "endpoint/device-a") {
        source.Shutdown();
        std::filesystem::remove(options.selectedDeviceEndpointPath, storeError);
        return false;
    }

    source.StopSessionFromControl({{"reason", "test-terminal"}});
    const bool handedOff = waitForInventoryContext(
        source, "endpoint/device-a", [](const auto& context) {
            return context.lease_active && !context.session_id.empty();
        }, 5000ms);
    const auto terminalStatus = source.StatusSnapshot(false);
    if (!handedOff ||
        terminalStatus.at("deviceInventory").value(
            "selectedKey", std::string{}) != "endpoint/device-a" ||
        !terminalStatus.at("deviceInventory").at("pendingSelectionKey").is_null()) {
        source.Shutdown();
        std::filesystem::remove(options.selectedDeviceEndpointPath, storeError);
        return false;
    }

    state->deviceAPresent.store(false, std::memory_order_relaxed);
    if (!sendHotplugRemoval(options.vid, options.pid, 1000ms,
                            L"nearcast-hotplug-newest-a-offline") ||
        !waitForInventoryContext(source, "endpoint/device-b",
                                 [](const auto& context) {
                                     return context.lease_active &&
                                         !context.session_id.empty();
                                 },
                                 5000ms) ||
        source.StatusSnapshot(false).at("deviceInventory").value(
            "selectedKey", std::string{}) != "endpoint/device-b") {
        source.Shutdown();
        std::filesystem::remove(options.selectedDeviceEndpointPath, storeError);
        return false;
    }

    source.Shutdown();
    std::filesystem::remove(options.selectedDeviceEndpointPath, storeError);
    return true;
}

#if defined(NEARCAST_ENABLE_GSTREAMER_RUNTIME) && NEARCAST_ENABLE_GSTREAMER_RUNTIME
bool TestUnifiedProviderQuiescesOnAirPlayTakeover()
{
    using namespace std::chrono_literals;
    using nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime;
    using nearcast::media::gstreamer::presentation::HidUnifiedPresentationOptions;
    using nearcast::media::gstreamer::presentation::PresentationOutputMode;
    using nearcast::sources::HidReceiverProjectionRequest;
    using nearcast::sources::HidReceiverProvider;

    axent::AxentHost providerHost;
    if (!providerHost.start()) {
        std::cerr << "unified product quiesce setup failed: provider host\n";
        return false;
    }
    const auto addDevice = [&](std::string id, std::string endpoint) {
        axent::DeviceSnapshot value;
        value.id = std::move(id);
        value.adapter = "mock";
        value.identity.model = "NA20";
        value.connection.online = true;
        value.connection.transport = "hid";
        value.endpoint_id = std::move(endpoint);
        providerHost.upsert_device(std::move(value));
    };
    addDevice("provider-quiesce-a", "endpoint/quiesce-a");
    addDevice("provider-quiesce-b", "endpoint/quiesce-b");

    auto runtime = std::make_shared<HidConcurrentPresentationRuntime>();
    HidUnifiedPresentationOptions runtimeOptions;
    runtimeOptions.outputMode = PresentationOutputMode::SyntheticTest;
    runtimeOptions.enableVideo = true;
    runtimeOptions.enableAudio = false;
    if (!runtime->Start(runtimeOptions)) {
        std::cerr << "unified product quiesce setup failed: runtime\n";
        providerHost.stop();
        return false;
    }
    auto provider = std::make_shared<HidReceiverProvider>(providerHost, runtime);
    const auto projectionRequest = [](std::string inventoryKey,
                                      std::string deviceId) {
        HidReceiverProjectionRequest value;
        value.inventoryKey = std::move(inventoryKey);
        value.acquire.client_id = "nearcast-product-quiesce-test";
        value.acquire.device_id = std::move(deviceId);
        value.acquire.media = true;
        return value;
    };
    if (!provider->Reconcile({
            projectionRequest("endpoint/quiesce-a", "provider-quiesce-a"),
            projectionRequest("endpoint/quiesce-b", "provider-quiesce-b")})) {
        std::cerr << "unified product quiesce setup failed: reconcile\n";
        provider->Stop();
        runtime->Stop();
        providerHost.stop();
        return false;
    }
    const auto providerSnapshot = provider->Snapshot();
    if (providerSnapshot.activeProjectionCount != 2) {
        std::cerr << "unified product quiesce setup failed: projection count\n";
        provider->Stop();
        runtime->Stop();
        providerHost.stop();
        return false;
    }
    const auto projectionA = std::find_if(
        providerSnapshot.projections.begin(), providerSnapshot.projections.end(),
        [](const auto& value) {
            return value.inventoryKey == "endpoint/quiesce-a";
        });
    if (projectionA == providerSnapshot.projections.end()) {
        std::cerr << "unified product quiesce setup failed: projection A\n";
        provider->Stop();
        runtime->Stop();
        providerHost.stop();
        return false;
    }

    axent::MediaStreamDescriptor descriptor;
    descriptor.key = {projectionA->axentSessionId, 0x7101, 1};
    descriptor.kind = axent::MediaKind::Video;
    descriptor.codec = axent::MediaCodec::H264;
    descriptor.source = "wireless_cast_video";
    descriptor.transport_format = "annexb";
    descriptor.alignment = "au";
    descriptor.stream_profile = "media.video";
    descriptor.cursor_unit = "timestampUs";
    if (!providerHost.publish_media_stream_event(
            projectionA->axentSessionId,
            {axent::MediaStreamEventKind::Opened, descriptor})) {
        std::cerr << "unified product quiesce setup failed: stream open\n";
        provider->Stop();
        runtime->Stop();
        providerHost.stop();
        return false;
    }
    auto frame = makeAxentFrame(
        descriptor.key.stream_id, 1, 7100, true, descriptor.key.generation,
        projectionA->axentSessionId);
    if (!providerHost.publish_media_frame(
            projectionA->axentSessionId, std::move(frame))) {
        std::cerr << "unified product quiesce setup failed: frame publish\n";
        provider->Stop();
        runtime->Stop();
        providerHost.stop();
        return false;
    }
    const auto presentationDeadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < presentationDeadline &&
           !runtime->Snapshot().presentedSession.has_value()) {
        std::this_thread::sleep_for(5ms);
    }
    if (!runtime->Snapshot().presentedSession.has_value()) {
        std::cerr << "unified product quiesce setup failed: initial presentation\n";
        provider->Stop();
        runtime->Stop();
        providerHost.stop();
        return false;
    }

    axent::AxentHostOptions sourceHostOptions;
    sourceHostOptions.enable_mock_adapter = true;
    sourceHostOptions.enable_axtp_adapter = false;
    nearcast::sources::EmbeddedAxentSource source(sourceHostOptions);
    source.DisableMediaCoreForTest();
    HidAppOptions sourceOptions;
    sourceOptions.provider = HidProviderMode::AxentEmbedded;
    if (FAILED(source.Initialize(sourceOptions))) {
        std::cerr << "unified product quiesce setup failed: source initialize\n";
        provider->Stop();
        runtime->Stop();
        providerHost.stop();
        return false;
    }
    source.SetUnifiedReceiverProviderForTest(provider);

    CastSourceCoordinator coordinator;
    coordinator.SetPrivacyMode(CastPrivacyMode::Product);
    source.SetSourceCoordinator(&coordinator);
    coordinator.RegisterSource(CastSource::Hid,
        [&](std::wstring_view reason) {
            return source.ForceStopForPrivacy(reason);
        });
    coordinator.RegisterSource(CastSource::AirPlay,
        [](std::wstring_view) { return S_OK; });
    const bool activatedHid = coordinator.RequestActivate(
        CastSource::Hid, L"unified provider product test");
    const bool activatedAirPlay = activatedHid && coordinator.RequestActivate(
        CastSource::AirPlay, L"unified provider product takeover");
    auto quiesced = runtime->Snapshot();
    const auto quiesceDeadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < quiesceDeadline &&
           quiesced.presentedSession.has_value()) {
        std::this_thread::sleep_for(5ms);
        quiesced = runtime->Snapshot();
    }
    const auto stillOwnedA = providerHost.acquire_session(
        {"probe-product-quiesce-a", "provider-quiesce-a", true});
    const auto stillOwnedB = providerHost.acquire_session(
        {"probe-product-quiesce-b", "provider-quiesce-b", true});
    const bool passed = activatedAirPlay && !quiesced.presentedSession.has_value() &&
        quiesced.sessionCount == 2 &&
        provider->Snapshot().activeProjectionCount == 2 &&
        !stillOwnedA.acquired && stillOwnedA.status == axent::ControlStatus::Busy &&
        !stillOwnedB.acquired && stillOwnedB.status == axent::ControlStatus::Busy;
    if (!passed) {
        std::cerr << "unified product quiesce diagnostic hid=" << activatedHid
                  << " airplay=" << activatedAirPlay
                  << " presented=" << quiesced.presentedSession.has_value()
                  << " sessions=" << quiesced.sessionCount
                  << " projections=" << provider->Snapshot().activeProjectionCount
                  << " probeA=" << static_cast<int>(stillOwnedA.status)
                  << " probeB=" << static_cast<int>(stillOwnedB.status) << '\n';
    }

    source.Shutdown();
    provider->Stop();
    runtime->Stop();
    providerHost.stop();
    return passed;
}
#endif

bool TestHotplugRearrivalSupersedesStalePendingSelection()
{
    using namespace std::chrono_literals;

    auto state = std::make_shared<HotplugAttributionAdapterState>();
    state->deviceBPresent.store(false, std::memory_order_relaxed);
    nearcast::sources::EmbeddedAxentSource source(
        makeHotplugAttributionHostOptions(state));
    source.DisableMediaCoreForTest();

    HidAppOptions options;
    options.provider = HidProviderMode::AxentEmbedded;
    options.vid = 0xbeef;
    options.pid = 0xcafe;
    options.selectedDeviceEndpointPath =
        (std::filesystem::temp_directory_path() /
         (L"nearcast-hotplug-rearrival-" +
          std::to_wstring(GetCurrentProcessId()) + L".json")).wstring();
    std::error_code storeError;
    std::filesystem::remove(options.selectedDeviceEndpointPath, storeError);
    if (FAILED(source.Initialize(options))) {
        return false;
    }

    const auto cleanup = [&]() {
        source.Shutdown();
        std::filesystem::remove(options.selectedDeviceEndpointPath, storeError);
    };

    if (!waitForInventoryContext(source, "endpoint/device-a",
                                 [](const auto& context) {
                                     return context.lease_active &&
                                         !context.session_id.empty();
                                 },
                                 5000ms)) {
        cleanup();
        return false;
    }

    if (!source.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x5501, 91, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !waitForFlowCounter(source, "mediaLifecycleVideoOpened", 1, 1000ms) ||
        !source.InjectMediaFrameForTest(makeAxentFrame(0x5501, 1, 1000, true, 91)) ||
        !source.WaitForConsumedFramesForTest(1, 1000ms)) {
        cleanup();
        return false;
    }

    state->deviceAPresent.store(false, std::memory_order_relaxed);
    state->deviceBPresent.store(true, std::memory_order_relaxed);
    if (!sendHotplugRemoval(options.vid, options.pid, 1000ms,
                            L"nearcast-hotplug-rearrival-a") ||
        !waitForInventoryContext(source, "endpoint/device-a",
                                 [](const auto& context) {
                                     return !context.online;
                                 },
                                 5000ms)) {
        cleanup();
        return false;
    }

    // Reinsert A promptly after the physical disconnect.  A must be restored
    // as the selected endpoint instead of leaving the stale B handoff behind.
    state->deviceAPresent.store(true, std::memory_order_relaxed);
    if (!sendHotplugArrival(options.vid, options.pid, 1000ms,
                            L"nearcast-hotplug-rearrival-a-reinserted")) {
        cleanup();
        return false;
    }

    const bool reconnected = waitForInventoryContext(
        source, "endpoint/device-a", [](const auto& context) {
            return context.lease_active && !context.session_id.empty();
        }, 8000ms);
    const auto status = source.StatusSnapshot(false);
    const auto& inventory = status.at("deviceInventory");
    const bool selectedA = inventory.value(
        "selectedKey", std::string{}) == "endpoint/device-a";
    const bool noPendingSelection = inventory.at("pendingSelectionKey").is_null();
    if (!reconnected || !selectedA || !noPendingSelection) {
        cleanup();
        return false;
    }

    cleanup();
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    using namespace std::chrono_literals;

#if defined(NEARCAST_ENABLE_GSTREAMER_RUNTIME) && NEARCAST_ENABLE_GSTREAMER_RUNTIME
    nearcast::media::gstreamer::RuntimeConfig runtimeConfig;
    if (argc >= 2 && argv[1] != nullptr) {
        const std::filesystem::path root(argv[1]);
        runtimeConfig.runtimeBinDirectory = (root / "bin").string();
        runtimeConfig.pluginPath = (root / "lib" / "gstreamer-1.0").string();
        runtimeConfig.pluginSystemPath = runtimeConfig.pluginPath;
        runtimeConfig.pluginScanner =
            (root / "libexec" / "gstreamer-1.0" / "gst-plugin-scanner.exe").string();
        runtimeConfig.registryPath = (std::filesystem::temp_directory_path() /
            ("nearcast-embedded-source-" + std::to_string(GetCurrentProcessId()) +
             ".bin")).string();
    }
    if (!nearcast::media::gstreamer::ConfigureGStreamerRuntime(runtimeConfig)) {
        return fail("embedded source test should configure the packaged GStreamer runtime");
    }
#endif

    if (!TestHotplugRearrivalSupersedesStalePendingSelection()) {
        return fail("reinserted selected hotplug device must supersede stale deferred selection");
    }

    if (!TestHotplugNewestSelectionAndDeferredCastHandoff()) {
        return fail("hotplug newest selection must defer active-cast handoff and fall back after offline");
    }

#if defined(NEARCAST_ENABLE_GSTREAMER_RUNTIME) && NEARCAST_ENABLE_GSTREAMER_RUNTIME
    if (!TestUnifiedProviderQuiescesOnAirPlayTakeover()) {
        return fail("AirPlay takeover must quiesce every Unified HID projection without disconnecting receivers");
    }
#endif

    HidAppOptions options;
    options.provider = HidProviderMode::AxentEmbedded;

    axent::AxentHostOptions hostOptions;
    hostOptions.enable_mock_adapter = true;
    hostOptions.enable_axtp_adapter = false;

    auto hotplugAttributionState =
        std::make_shared<HotplugAttributionAdapterState>();
    nearcast::sources::EmbeddedAxentSource hotplugAttributionSource(
        makeHotplugAttributionHostOptions(hotplugAttributionState));
    hotplugAttributionSource.DisableMediaCoreForTest();
    HidAppOptions hotplugAttributionOptions = options;
    hotplugAttributionOptions.vid = 0xbeef;
    hotplugAttributionOptions.pid = 0xcafe;
    hotplugAttributionOptions.selectedDeviceEndpointPath =
        (std::filesystem::temp_directory_path() /
         (L"nearcast-hotplug-attribution-" +
          std::to_wstring(GetCurrentProcessId()) + L".json")).wstring();
    std::error_code hotplugAttributionStoreError;
    std::filesystem::remove(
        hotplugAttributionOptions.selectedDeviceEndpointPath,
        hotplugAttributionStoreError);
    if (FAILED(hotplugAttributionSource.Initialize(hotplugAttributionOptions))) {
        return fail("hotplug attribution source should initialize");
    }
    hotplugAttributionState->deviceBPresent.store(
        false, std::memory_order_relaxed);
    if (!sendHotplugRemoval(
            hotplugAttributionOptions.vid,
            hotplugAttributionOptions.pid,
            1000ms,
            L"nearcast-hotplug-test-b") ||
        !flowCounterRemains(hotplugAttributionSource, "hidDisconnectCleanups", 0, 750ms) ||
        hotplugAttributionSource.FlowControlState().at("mediaLease") != true ||
        hotplugAttributionSource.StatusSnapshot(false).at("backend").value("hostRunning", false) != true) {
        hotplugAttributionSource.Shutdown();
        return fail("unselected B removal must not tear down selected A media");
    }
    auto removedInventory = hotplugAttributionSource.DeviceInventorySnapshot();
    auto removedA = std::find_if(
        removedInventory.begin(), removedInventory.end(), [](const auto& context) {
            return context.key == "endpoint/device-a";
        });
    auto removedB = std::find_if(
        removedInventory.begin(), removedInventory.end(), [](const auto& context) {
            return context.key == "endpoint/device-b";
        });
    if (removedA == removedInventory.end() || removedB == removedInventory.end() ||
        !removedA->online || removedA->diagnostics.offline_events != 0 ||
        removedB->online || removedB->diagnostics.offline_events != 1) {
        hotplugAttributionSource.Shutdown();
        return fail("authoritative B removal must not be guessed onto active A");
    }

    hotplugAttributionState->deviceBPresent.store(
        true, std::memory_order_relaxed);
    if (!sendHotplugArrival(
            hotplugAttributionOptions.vid,
            hotplugAttributionOptions.pid,
            1000ms,
            L"nearcast-hotplug-test-b") ||
        !waitForInventoryContext(
            hotplugAttributionSource,
            "endpoint/device-b",
            [](const auto& context) {
                return context.lease_active && !context.session_id.empty();
            },
            5000ms) ||
        hotplugAttributionSource.StatusSnapshot(false).at("deviceInventory").value(
            "selectedKey", std::string{}) != "endpoint/device-b") {
        hotplugAttributionSource.Shutdown();
        return fail("idle B arrival should select the newest online device");
    }
    const auto arrivedInventory =
        hotplugAttributionSource.DeviceInventorySnapshot();
    const auto arrivedA = std::find_if(
        arrivedInventory.begin(), arrivedInventory.end(), [](const auto& context) {
            return context.key == "endpoint/device-a";
        });
    const auto arrivedB = std::find_if(
        arrivedInventory.begin(), arrivedInventory.end(), [](const auto& context) {
            return context.key == "endpoint/device-b";
        });
    if (arrivedA == arrivedInventory.end() || arrivedB == arrivedInventory.end() ||
        arrivedA->diagnostics.arrival_events != 1 ||
        arrivedA->diagnostics.offline_events != 0 ||
        arrivedA->lease_active || arrivedB->diagnostics.arrival_events != 2 ||
        arrivedB->diagnostics.offline_events != 1 || !arrivedB->lease_active) {
        hotplugAttributionSource.Shutdown();
        return fail("B transition must be recorded once and own the idle lease");
    }
    hotplugAttributionSource.Shutdown();
    std::filesystem::remove(
        hotplugAttributionOptions.selectedDeviceEndpointPath,
        hotplugAttributionStoreError);

    // Explicit selection must hand off the product lease/media owner even
    // when both stable devices remain online.  This is intentionally a direct
    // API call: no synthetic hotplug event may be required to move A -> B.
    auto directSelectionState = std::make_shared<StableEndpointAdapterState>();
    nearcast::sources::EmbeddedAxentSource directSelectionSource(
        makeStableEndpointHostOptions(directSelectionState));
    directSelectionSource.DisableMediaCoreForTest();
    HidAppOptions directSelectionOptions = options;
    directSelectionOptions.vid = 0xbeef;
    directSelectionOptions.pid = 0xcafe;
    directSelectionOptions.selectedDeviceEndpointPath =
        (std::filesystem::temp_directory_path() /
         (L"nearcast-direct-selection-" +
          std::to_wstring(GetCurrentProcessId()) + L".json")).wstring();
    std::error_code directSelectionStoreError;
    std::filesystem::remove(
        directSelectionOptions.selectedDeviceEndpointPath,
        directSelectionStoreError);
    if (FAILED(directSelectionSource.Initialize(directSelectionOptions))) {
        return fail("direct selection source should initialize");
    }
    const auto directInitialInventory = directSelectionSource.DeviceInventorySnapshot();
    const auto directInitialA = findInventoryContext(
        directInitialInventory, "endpoint/device-a");
    const auto directInitialB = findInventoryContext(
        directInitialInventory, "endpoint/device-b");
    if (directInitialA == nullptr || directInitialB == nullptr ||
        !directInitialA->lease_active || directInitialA->session_id.empty() ||
        directInitialB->lease_active) {
        directSelectionSource.Shutdown();
        return fail("direct selection setup should own stable A only");
    }
    const auto directBHistory = directInitialB->diagnostics.history.size();
    const auto directResult =
        directSelectionSource.SelectDeviceByInventoryKey("endpoint/device-b");
    if (!directResult.selected) {
        directSelectionSource.Shutdown();
        return fail("direct A-to-B selection should be accepted");
    }
    const bool directHandoff = waitForInventoryContext(
        directSelectionSource,
        "endpoint/device-b",
        [](const auto& context) {
            return context.lease_active && context.media_active &&
                !context.session_id.empty() && context.owner_identity == context.key;
        },
        5000ms);
    const auto directFinalInventory = directSelectionSource.DeviceInventorySnapshot();
    const auto directFinalA = findInventoryContext(
        directFinalInventory, "endpoint/device-a");
    const auto directFinalB = findInventoryContext(
        directFinalInventory, "endpoint/device-b");
    const auto directFinalStatus = directSelectionSource.StatusSnapshot(false);
    if (!directHandoff || directFinalA == nullptr || directFinalB == nullptr ||
        directFinalA->lease_active || directFinalA->media_active ||
        directFinalA->media_streams != 0 || !directFinalA->session_id.empty() ||
        directFinalB->media_streams != 0 || directFinalB->session_id.empty() ||
        directFinalStatus.at("session").value("inventoryKey", std::string{}) !=
            "endpoint/device-b" ||
        directFinalB->diagnostics.history.size() < directBHistory) {
        directSelectionSource.Shutdown();
        return fail("direct selection must clear A and activate B without erasing B history");
    }
    directSelectionSource.Shutdown();
    std::filesystem::remove(
        directSelectionOptions.selectedDeviceEndpointPath,
        directSelectionStoreError);

    auto legacyHotplugState = std::make_shared<HotplugAttributionAdapterState>();
    legacyHotplugState->legacyIdentity = true;
    nearcast::sources::EmbeddedAxentSource legacyHotplugSource(
        makeHotplugAttributionHostOptions(legacyHotplugState));
    legacyHotplugSource.DisableMediaCoreForTest();
    HidAppOptions legacyHotplugOptions = options;
    legacyHotplugOptions.vid = 0xbeef;
    legacyHotplugOptions.pid = 0xcafe;
    if (FAILED(legacyHotplugSource.Initialize(legacyHotplugOptions))) {
        return fail("legacy hotplug source should initialize with A selected");
    }
    legacyHotplugState->deviceAPresent.store(false, std::memory_order_relaxed);
    if (!sendHotplugRemoval(legacyHotplugOptions.vid, legacyHotplugOptions.pid, 1000ms,
                            L"nearcast-hotplug-test-a") ||
        !waitForHotplugTeardown(legacyHotplugSource, 5000ms) ||
        !legacyHotplugSource.StatusSnapshot(false).at("backend").value("hostRunning", false)) {
        legacyHotplugSource.Shutdown();
        return fail("legacy selected A removal must tear down A while keeping host running");
    }
    const auto legacyInventory = legacyHotplugSource.DeviceInventorySnapshot();
    const auto legacyA = std::find_if(legacyInventory.begin(), legacyInventory.end(), [](const auto& context) {
        return context.key == "legacy:axtp:hid:beef:cafe:\\\\?\\hid#vid_beef&pid_cafe#nearcast-hotplug-test-a";
    });
    const auto legacyB = std::find_if(legacyInventory.begin(), legacyInventory.end(), [](const auto& context) {
        return context.key == "legacy:axtp:hid:beef:cafe:\\\\?\\hid#vid_beef&pid_cafe#nearcast-hotplug-test-b";
    });
    if (legacyA == legacyInventory.end() || legacyB == legacyInventory.end() ||
        legacyA->lease_active || legacyB->lease_active || !legacyB->online ||
        legacyB->diagnostics.offline_events != 0) {
        legacyHotplugSource.Shutdown();
        return fail("legacy A teardown must remain attributable and preserve B context");
    }
    legacyHotplugSource.Shutdown();

    // Hold reconnect immediately after it captures A's inventory generation.
    // Selecting B while that barrier is held must make the acquired A lease
    // stale; it may never be installed after the source mutex is reacquired.
    nearcast::sources::EmbeddedAxentSource selectionRaceSource(
        makeTwoDeviceHostOptions());
    selectionRaceSource.DisableMediaCoreForTest();
    HidAppOptions selectionRaceOptions = options;
    selectionRaceOptions.vid = 0xbeef;
    selectionRaceOptions.pid = 0xcafe;
    selectionRaceOptions.selectedDeviceEndpointPath =
        (std::filesystem::temp_directory_path() /
         (L"nearcast-selection-race-" + std::to_wstring(GetCurrentProcessId()) +
          L".json")).wstring();
    std::error_code selectionStoreError;
    std::filesystem::remove(
        selectionRaceOptions.selectedDeviceEndpointPath, selectionStoreError);
    if (FAILED(selectionRaceSource.Initialize(selectionRaceOptions))) {
        return fail("two-device selection-race source should initialize");
    }
    auto initialRaceStatus = selectionRaceSource.StatusSnapshot(false);
    if (initialRaceStatus.at("session").value("inventoryKey", std::string{}) !=
            "endpoint/device-a" ||
        initialRaceStatus.at("session").value("deviceId", std::string{}) !=
            "provider-a") {
        return fail("initial lease should identify the first eligible inventory device");
    }
    if (!selectionRaceSource.SelectDeviceByInventoryKey("endpoint/device-b").selected) {
        return fail("explicit B selection should succeed while A lease remains active");
    }
    auto pendingRaceStatus = selectionRaceSource.StatusSnapshot(false);
    const auto& pendingInventory = pendingRaceStatus.at("deviceInventory");
    const auto& observedLease = pendingInventory.at("activeLeaseKey");
    const auto& observedSession = pendingRaceStatus.at("session").at("inventoryKey");
    // Selection wakes a separate worker. This observer may see A pending,
    // the joined no-lease boundary, or B already installed. Require exact
    // attribution in every state, not a scheduler-dependent intermediate.
    const bool observedPending = pendingInventory.at("selectionPending").get<bool>();
    const bool coherentOwner = observedLease.is_null()
        ? observedSession.is_null() && !observedPending
        : ((observedLease == "endpoint/device-a" || observedLease == "endpoint/device-b") &&
           observedSession == observedLease &&
           observedPending == (observedLease != "endpoint/device-b"));
    if (pendingInventory.at("selectedKey") != "endpoint/device-b" || !coherentOwner) {
        selectionRaceSource.Shutdown();
        return fail("asynchronous selection snapshot must keep selected, lease and session ownership coherent");
    }
    if (!selectionRaceSource.SelectDeviceByInventoryKey("endpoint/device-a").selected) {
        return fail("selection-race setup should restore A before reconnect");
    }
    if (!waitForInventoryContext(
            selectionRaceSource,
            "endpoint/device-a",
            [](const auto& context) {
                return context.lease_active && context.media_active &&
                    !context.session_id.empty();
            },
            5000ms) ||
        selectionRaceSource.StatusSnapshot(false).at("deviceInventory").value(
            "selectionPending", true)) {
        selectionRaceSource.Shutdown();
        return fail("selection-race setup should settle the explicit A handoff");
    }
    const auto raceBaselineInventory = selectionRaceSource.DeviceInventorySnapshot();
    const auto raceBaselineA = findInventoryContext(
        raceBaselineInventory, "endpoint/device-a");
    const auto raceBaselineB = findInventoryContext(
        raceBaselineInventory, "endpoint/device-b");
    if (raceBaselineA == nullptr || raceBaselineB == nullptr) {
        selectionRaceSource.Shutdown();
        return fail("selection-race setup should retain both device contexts");
    }
    const auto raceBaselineAStale = raceBaselineA->diagnostics.stale_lease_rejections;
    const auto raceBaselineAReconnects = raceBaselineA->diagnostics.reconnect_successes;
    const auto raceBaselineBStale = raceBaselineB->diagnostics.stale_lease_rejections;
    const auto raceBaselineBReconnects = raceBaselineB->diagnostics.reconnect_successes;
    selectionRaceSource.ArmLeaseAcquireBarrierForTest();
    if (!selectionRaceSource.SelectDeviceByInventoryKey("endpoint/device-b").selected ||
        !selectionRaceSource.WaitForLeaseAcquireBarrierForTest(5000ms)) {
        selectionRaceSource.ReleaseLeaseAcquireBarrierForTest();
        selectionRaceSource.Shutdown();
        return fail("explicit B handoff should reach the deterministic lease-acquire barrier");
    }
    if (!selectionRaceSource.SelectDeviceByInventoryKey("endpoint/device-a").selected) {
        selectionRaceSource.ReleaseLeaseAcquireBarrierForTest();
        selectionRaceSource.Shutdown();
        return fail("A selection should succeed after reconnect captured B");
    }
    selectionRaceSource.ReleaseLeaseAcquireBarrierForTest();

    const auto raceDeadline = std::chrono::steady_clock::now() + 5000ms;
    bool installedA = false;
    while (std::chrono::steady_clock::now() < raceDeadline) {
        const auto status = selectionRaceSource.StatusSnapshot(false);
        const auto deviceId = nearcast::tests::JsonStringField(
            status.at("session"), "deviceId");
        const auto inventoryKey = nearcast::tests::JsonStringField(
            status.at("session"), "inventoryKey");
        if (deviceId == std::optional<std::string>{"provider-a"} &&
            inventoryKey == std::optional<std::string>{"endpoint/device-a"} &&
            !status.at("deviceInventory").value("selectionPending", true)) {
            installedA = true;
            break;
        }
        std::this_thread::sleep_for(5ms);
    }
    const auto raceInventory = selectionRaceSource.DeviceInventorySnapshot();
    const auto deviceAContext = std::find_if(
        raceInventory.begin(), raceInventory.end(), [](const auto& context) {
            return context.key == "endpoint/device-a";
        });
    const auto deviceBContext = std::find_if(
        raceInventory.begin(), raceInventory.end(), [](const auto& context) {
            return context.key == "endpoint/device-b";
        });
    if (!installedA || deviceAContext == raceInventory.end() ||
        deviceBContext == raceInventory.end() ||
        deviceAContext->diagnostics.stale_lease_rejections != raceBaselineAStale ||
        deviceAContext->diagnostics.reconnect_successes != raceBaselineAReconnects + 1 ||
        deviceBContext->diagnostics.stale_lease_rejections != raceBaselineBStale + 1 ||
        deviceBContext->diagnostics.reconnect_successes != raceBaselineBReconnects) {
        selectionRaceSource.Shutdown();
        return fail("stale B lease must be rejected and retried under selected A diagnostics");
    }
    selectionRaceSource.Shutdown();
    std::filesystem::remove(
        selectionRaceOptions.selectedDeviceEndpointPath, selectionStoreError);

    // Hold a stable A reconnect immediately before its lease is acquired,
    // then shut down the source.  The late lease result must not resurrect A
    // (or leave a projected reconnect owner) after Shutdown has joined the
    // reconnect worker.
    {
        auto noLeaseState = std::make_shared<StableEndpointAdapterState>();
        nearcast::sources::EmbeddedAxentSource noLeaseShutdownSource(
            makeStableEndpointHostOptions(noLeaseState));
        noLeaseShutdownSource.DisableMediaCoreForTest();
        HidAppOptions noLeaseOptions = options;
        noLeaseOptions.vid = 0xbeef;
        noLeaseOptions.pid = 0xcafe;
        noLeaseOptions.selectedDeviceEndpointPath =
            (std::filesystem::temp_directory_path() /
             (L"nearcast-no-lease-shutdown-" +
              std::to_wstring(GetCurrentProcessId()) + L".json")).wstring();
        std::error_code noLeaseStoreError;
        std::filesystem::remove(
            noLeaseOptions.selectedDeviceEndpointPath, noLeaseStoreError);
        if (FAILED(noLeaseShutdownSource.Initialize(noLeaseOptions))) {
            return fail("no-lease shutdown source should initialize");
        }
        const auto beforeRace = noLeaseShutdownSource.DeviceInventorySnapshot();
        const auto beforeA = findInventoryContext(beforeRace, "endpoint/device-a");
        const auto beforeB = findInventoryContext(beforeRace, "endpoint/device-b");
        if (beforeA == nullptr || beforeB == nullptr || !beforeA->lease_active ||
            beforeA->session_id.empty()) {
            noLeaseShutdownSource.Shutdown();
            return fail("no-lease shutdown setup should acquire stable A");
        }
        const auto beforeAReconnects = beforeA->diagnostics.reconnect_attempts;
        const auto beforeAHistory = beforeA->diagnostics.history.size();
        const auto beforeBHistory = beforeB->diagnostics.history.size();

        noLeaseShutdownSource.ArmLeaseAcquireBarrierForTest();
        noLeaseState->deviceAPresent.store(false, std::memory_order_relaxed);
        if (!sendHotplugRemoval(noLeaseOptions.vid, noLeaseOptions.pid, 1000ms) ||
            !waitForInventoryContext(noLeaseShutdownSource,
                                     "endpoint/device-a",
                                     [](const auto& context) {
                                         return !context.online &&
                                             !context.lease_active &&
                                             !context.media_active &&
                                             context.session_id.empty();
                                     },
                                     5000ms)) {
            noLeaseShutdownSource.ReleaseLeaseAcquireBarrierForTest();
            noLeaseShutdownSource.Shutdown();
            return fail("no-lease shutdown removal should mark stable A offline");
        }
        noLeaseState->deviceAPresent.store(true, std::memory_order_relaxed);
        if (!sendHotplugArrival(noLeaseOptions.vid, noLeaseOptions.pid, 1000ms) ||
            !noLeaseShutdownSource.WaitForLeaseAcquireBarrierForTest(5000ms)) {
            noLeaseShutdownSource.ReleaseLeaseAcquireBarrierForTest();
            noLeaseShutdownSource.Shutdown();
            return fail("no-lease shutdown reconnect should reach acquire barrier");
        }
        const auto pendingRace = noLeaseShutdownSource.DeviceInventorySnapshot();
        const auto pendingA = findInventoryContext(pendingRace, "endpoint/device-a");
        if (pendingA == nullptr || !pendingA->reconnect_pending ||
            pendingA->lease_active || pendingA->media_active) {
            noLeaseShutdownSource.ReleaseLeaseAcquireBarrierForTest();
            noLeaseShutdownSource.Shutdown();
            return fail("reconnect barrier should project a pending no-lease A owner");
        }

        std::thread shutdownThread([&]() {
            noLeaseShutdownSource.Shutdown();
        });
        if (!noLeaseShutdownSource.WaitForShutdownCommitForTest(5000ms)) {
            noLeaseShutdownSource.ReleaseLeaseAcquireBarrierForTest();
            shutdownThread.join();
            return fail("shutdown should commit stopping state while acquire is held");
        }
        // Shutdown has now set stopping, cleared reconnectOwnerKey_, and
        // cleared the pending A projection while MediaLoop is still paused at
        // the acquire barrier.  Only release after observing that commit.
        const auto shutdownCommitted =
            noLeaseShutdownSource.DeviceInventorySnapshot();
        const auto committedA =
            findInventoryContext(shutdownCommitted, "endpoint/device-a");
        if (committedA == nullptr || committedA->lease_active ||
            committedA->reconnect_pending || committedA->media_active ||
            committedA->media_streams != 0 || !committedA->session_id.empty() ||
            !committedA->owner_identity.empty()) {
            noLeaseShutdownSource.ReleaseLeaseAcquireBarrierForTest();
            shutdownThread.join();
            return fail("shutdown acknowledgement must expose cleared A projection");
        }
        noLeaseShutdownSource.ReleaseLeaseAcquireBarrierForTest();
        shutdownThread.join();

        const auto afterRace = noLeaseShutdownSource.DeviceInventorySnapshot();
        for (const auto& context : afterRace) {
            if (context.key != "endpoint/device-a" &&
                context.key != "endpoint/device-b") {
                continue;
            }
            if (context.lease_active || context.reconnect_pending ||
                context.media_active || context.media_streams != 0 ||
                !context.session_id.empty() || !context.owner_identity.empty()) {
                return fail("shutdown must clear every current A/B lease projection");
            }
        }
        const auto afterA = findInventoryContext(afterRace, "endpoint/device-a");
        const auto afterB = findInventoryContext(afterRace, "endpoint/device-b");
        const auto afterStatus = noLeaseShutdownSource.StatusSnapshot(false);
        if (afterA == nullptr || afterB == nullptr ||
            afterA->diagnostics.reconnect_attempts < beforeAReconnects ||
            afterA->diagnostics.history.size() < beforeAHistory ||
            afterB->diagnostics.history.size() < beforeBHistory ||
            !afterStatus.at("session").at("sessionId").is_null() ||
            afterStatus.at("backend").value("hostRunning", true) ||
            afterStatus.at("deviceInventory").at("activeLeaseKey") != nullptr) {
            return fail("shutdown must stop Host while preserving A diagnostics/history");
        }
        const auto stableSnapshot = noLeaseShutdownSource.DeviceInventorySnapshot();
        const auto stableStatus = noLeaseShutdownSource.StatusSnapshot(false);
        const auto secondSnapshot = noLeaseShutdownSource.DeviceInventorySnapshot();
        bool snapshotStable = stableSnapshot.size() == secondSnapshot.size();
        if (snapshotStable) {
            for (std::size_t index = 0; index < stableSnapshot.size(); ++index) {
                snapshotStable = stableSnapshot[index].key == secondSnapshot[index].key &&
                    stableSnapshot[index].lease_active == secondSnapshot[index].lease_active &&
                    stableSnapshot[index].reconnect_pending == secondSnapshot[index].reconnect_pending &&
                    stableSnapshot[index].media_active == secondSnapshot[index].media_active &&
                    stableSnapshot[index].session_id == secondSnapshot[index].session_id &&
                    stableSnapshot[index].diagnostics.history == secondSnapshot[index].diagnostics.history;
                if (!snapshotStable) {
                    break;
                }
            }
        }
        if (!snapshotStable || stableStatus != noLeaseShutdownSource.StatusSnapshot(false)) {
            return fail("late reconnect completion must not resurrect shutdown state");
        }
        std::filesystem::remove(
            noLeaseOptions.selectedDeviceEndpointPath, noLeaseStoreError);
    }

    // Stable endpoint routing and per-context projection are exercised through
    // the real source lifecycle.  The adapter sees the public routed request,
    // while source barriers make the A->B ownership races deterministic.
    {
        auto endpointState = std::make_shared<StableEndpointAdapterState>();
        nearcast::sources::EmbeddedAxentSource endpointSource(
            makeStableEndpointHostOptions(endpointState));
        endpointSource.DisableMediaCoreForTest();
        HidAppOptions endpointOptions = options;
        endpointOptions.vid = 0xbeef;
        endpointOptions.pid = 0xcafe;
        endpointOptions.sourceEndpointId = "installation/source-endpoint";
        endpointOptions.selectedDeviceEndpointPath =
            (std::filesystem::temp_directory_path() /
             (L"nearcast-stable-endpoint-" +
              std::to_wstring(GetCurrentProcessId()) + L".json")).wstring();
        std::error_code endpointStoreError;
        std::filesystem::remove(
            endpointOptions.selectedDeviceEndpointPath, endpointStoreError);
        if (FAILED(endpointSource.Initialize(endpointOptions))) {
            return fail("stable endpoint source should initialize");
        }

        const auto switchSelection = [&](std::string_view fromKey,
                                         std::wstring_view fromTag,
                                         std::string_view toKey,
                                         std::wstring_view toTag) {
            const bool fromA = fromKey == "endpoint/device-a";
            const bool toA = toKey == "endpoint/device-a";
            if (fromA) {
                endpointState->deviceAPresent.store(false, std::memory_order_relaxed);
            } else {
                endpointState->deviceBPresent.store(false, std::memory_order_relaxed);
            }
            if (!sendHotplugRemoval(endpointOptions.vid,
                                    endpointOptions.pid,
                                    1000ms,
                                    fromTag) ||
                !waitForInventoryContext(endpointSource,
                                         fromKey,
                                         [](const auto& context) {
                                             return !context.lease_active &&
                                                 !context.media_active &&
                                                 context.session_id.empty();
                                         },
                                         5000ms)) {
                return false;
            }
            if (toA) {
                endpointState->deviceAPresent.store(true, std::memory_order_relaxed);
            } else {
                endpointState->deviceBPresent.store(true, std::memory_order_relaxed);
            }
            // Refresh the target while the old selection is still in force,
            // then wait for authoritative online evidence before selecting it.
            // Explicit selection schedules the lifecycle handoff on the media
            // worker; the extra arrival is harmless and keeps this helper
            // compatible with the hotplug-driven path.
            if (!sendHotplugArrival(endpointOptions.vid,
                                    endpointOptions.pid,
                                    1000ms,
                                    toTag) ||
                !waitForInventoryContext(endpointSource,
                                         toKey,
                                         [](const auto& context) {
                                             return context.online &&
                                                 context.eligible &&
                                                 !context.ambiguous;
                                         },
                                         5000ms) ||
                !endpointSource.SelectDeviceByInventoryKey(toKey).selected ||
                !sendHotplugArrival(endpointOptions.vid,
                                    endpointOptions.pid,
                                    1000ms,
                                    std::wstring(toTag) + L"-selected")) {
                return false;
            }
            return waitForInventoryContext(endpointSource,
                                           toKey,
                                           [](const auto& context) {
                                               return context.lease_active &&
                                                   !context.session_id.empty();
                                           },
                                           5000ms);
        };

        const auto initialInventory = endpointSource.DeviceInventorySnapshot();
        const auto initialA = findInventoryContext(initialInventory, "endpoint/device-a");
        const auto initialB = findInventoryContext(initialInventory, "endpoint/device-b");
        if (initialA == nullptr || initialB == nullptr ||
            !initialA->lease_active || initialA->session_id.empty() ||
            initialA->owner_identity != "endpoint/device-a" ||
            !initialA->media_active || initialA->media_streams != 0 ||
            initialA->diagnostics.media_starts == 0 || initialB->lease_active) {
            endpointSource.Shutdown();
            return fail("stable A initialization must project session/owner/lease state");
        }
        const auto initialAHistory = initialA->diagnostics.history.size();

        // Make B authoritatively offline before the first A->B handoff.  This
        // ensures both helper directions exercise arrival/online-before-select
        // ordering instead of passing because the target happened to be online
        // from initialization.
        endpointState->deviceBPresent.store(false, std::memory_order_relaxed);
        if (!sendHotplugRemoval(endpointOptions.vid,
                                endpointOptions.pid,
                                1000ms,
                                L"stable-endpoint-b-before-first-switch") ||
            !waitForInventoryContext(endpointSource,
                                     "endpoint/device-b",
                                     [](const auto& context) {
                                         return !context.online &&
                                             !context.lease_active &&
                                             !context.media_active &&
                                             context.session_id.empty();
                                     },
                                     5000ms) ||
            !waitForInventoryContext(endpointSource,
                                     "endpoint/device-a",
                                     [](const auto& context) {
                                         return context.lease_active &&
                                             !context.session_id.empty();
                                     },
                                     1000ms)) {
            endpointSource.Shutdown();
            return fail("unselected B setup removal must preserve active A");
        }

        if (!endpointSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
                0x2101, 7, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
            !waitForFlowCounter(endpointSource,
                                "mediaLifecycleVideoOpened",
                                1,
                                1000ms) ||
            !waitForInventoryContext(endpointSource,
                                     "endpoint/device-a",
                                     [](const auto& context) {
                                         return context.media_active &&
                                             context.media_streams == 1;
                                     },
                                     1000ms)) {
            endpointSource.Shutdown();
            return fail("opened video lifecycle must update A media projection");
        }
        if (!endpointSource.InjectMediaStreamEventForTest(makeClosedStreamEvent(
                0x2101, 7, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
            !waitForFlowCounter(endpointSource,
                                "mediaLifecycleVideoClosed",
                                1,
                                1000ms) ||
            !waitForInventoryContext(endpointSource,
                                     "endpoint/device-a",
                                     [](const auto& context) {
                                         return !context.media_active &&
                                             context.media_streams == 0 &&
                                             context.diagnostics.media_stops >= 1;
                                     },
                                     1000ms)) {
            endpointSource.Shutdown();
            return fail("closed video lifecycle must clear A media projection");
        }

        const auto normalA = endpointSource.RequestKeyFrameFromControl({
            {"streamId", 9001},
            {"reason", "stable-a-sync"},
        });
        const auto normalRecords = endpointDispatchRecords(endpointState);
        const auto normalDispatchCounts = endpointDispatchCounts(endpointState);
        const auto normalInventory = endpointSource.DeviceInventorySnapshot();
        const auto normalAContext = findInventoryContext(
            normalInventory, "endpoint/device-a");
        const auto normalBContext = findInventoryContext(
            normalInventory, "endpoint/device-b");
        if (normalA.at("accepted") != true || normalRecords.size() != 1 ||
            normalDispatchCounts.first != 0 || normalDispatchCounts.second != 1 ||
            normalRecords.front().deviceId != "provider-a" ||
            normalRecords.front().sourceEndpointId != "installation/source-endpoint" ||
            normalRecords.front().destinationEndpointId != "endpoint/device-a" ||
            normalRecords.front().method != "video.requestKeyFrame" ||
            normalRecords.front().params.at("streamId") != 9001 ||
            normalAContext == nullptr || normalBContext == nullptr ||
            normalAContext->diagnostics.control_requests != 1 ||
            normalAContext->last_control_result != "ok" ||
            normalBContext->diagnostics.control_requests != 0 ||
            !normalBContext->last_control_request.empty() ||
            !normalBContext->last_control_result.empty()) {
            endpointSource.Shutdown();
            return fail("normal A sync control must dispatch one exact endpoint request");
        }

        // Capture a synchronous A request, switch the real lease to B while
        // dispatch is held, and verify the stale request is fenced locally.
        endpointSource.ArmControlDispatchBarrierForTest();
        nlohmann::json staleSyncResult;
        std::thread staleSyncThread([&]() {
            staleSyncResult = endpointSource.RequestKeyFrameFromControl({
                {"streamId", 9002},
                {"reason", "stale-a-sync"},
            });
        });
        if (!endpointSource.WaitForControlDispatchBarrierForTest(1000ms) ||
            !switchSelection("endpoint/device-a",
                             L"stable-endpoint-a-sync",
                             "endpoint/device-b",
                             L"stable-endpoint-b-sync")) {
            endpointSource.ReleaseControlDispatchBarrierForTest();
            staleSyncThread.join();
            endpointSource.Shutdown();
            return fail("stale A sync setup should switch ownership to B under barrier");
        }
        endpointSource.ReleaseControlDispatchBarrierForTest();
        staleSyncThread.join();
        const auto staleRecords = endpointDispatchRecords(endpointState);
        if (staleSyncResult.at("accepted") != false ||
            staleSyncResult.at("controlStatus") != "unavailable" ||
            staleRecords.size() != 1) {
            endpointSource.Shutdown();
            return fail("stale A sync control must return unavailable without adapter dispatch");
        }

        // Return to A and open a fresh stream before capturing an automatic
        // old-A request. While its endpoint dispatch is held, invoke the
        // synchronous selection API; the lifecycle handoff itself remains on
        // the MediaLoop and therefore does not deadlock on the dispatch gate.
        if (!switchSelection("endpoint/device-b",
                             L"stable-endpoint-b-return",
                             "endpoint/device-a",
                             L"stable-endpoint-a-return")) {
            endpointSource.Shutdown();
            return fail("automatic old-A setup should reacquire A");
        }
        const auto beforeSecondVideoOpen = endpointSource.FlowControlState().value(
            "mediaLifecycleVideoOpened", std::uint64_t{0});
        if (!endpointSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
                0x2102, 8, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
            !waitForFlowCounter(endpointSource,
                                "mediaLifecycleVideoOpened",
                                beforeSecondVideoOpen + 1,
                                1000ms)) {
            endpointSource.Shutdown();
            return fail("automatic old-A setup should reacquire A and open video");
        }
        // Keep B online but unselected until the barrier-held selection change;
        // no hotplug message is sent while the MediaLoop is stopped at the
        // dispatch barrier.
        endpointState->deviceBPresent.store(true, std::memory_order_relaxed);
        if (!sendHotplugArrival(endpointOptions.vid,
                                endpointOptions.pid,
                                1000ms,
                                L"stable-endpoint-b-before-async") ||
            !waitForInventoryContext(endpointSource,
                                     "endpoint/device-b",
                                     [](const auto& context) {
                                         return context.online &&
                                             context.eligible &&
                                             !context.ambiguous;
                                     },
                                     5000ms)) {
            endpointSource.Shutdown();
            return fail("automatic old-A setup should refresh online B before barrier");
        }
        const auto beforeAutomaticFlow = endpointSource.FlowControlState();
        const auto beforeAutomaticTerminalCount =
            autoKeyFrameTerminalCount(beforeAutomaticFlow);
        endpointSource.ArmControlDispatchBarrierForTest();
        if (!endpointSource.QueueAutoKeyFrameRequestForTest(
                {0x2102, 9101, "automatic-old-a"}) ||
            !endpointSource.WaitForControlDispatchBarrierForTest(3000ms) ||
            !endpointSource.SelectDeviceByInventoryKey("endpoint/device-b").selected) {
            endpointSource.ReleaseControlDispatchBarrierForTest();
            endpointSource.Shutdown();
            return fail("automatic old-A setup should select B without MediaLoop work");
        }
        // The captured request may be fenced before dispatch (zero records),
        // or may complete against its captured A endpoint.  It must never
        // observe the newly selected B destination.
        endpointSource.ReleaseControlDispatchBarrierForTest();
        if (!waitForAutoKeyFrameSettlement(endpointSource,
                                            beforeAutomaticTerminalCount,
                                            3000ms)) {
            endpointSource.Shutdown();
            return fail("automatic old-A request should settle after dispatch release");
        }
        const auto autoRecords = endpointDispatchRecords(endpointState);
        if (autoRecords.size() < normalRecords.size() ||
            autoRecords.size() > normalRecords.size() + 1) {
            endpointSource.Shutdown();
            return fail("automatic old-A request should add at most one dispatch");
        }
        for (std::size_t index = normalRecords.size(); index < autoRecords.size(); ++index) {
            if (autoRecords[index].deviceId != "provider-a" ||
                autoRecords[index].sourceEndpointId != "installation/source-endpoint" ||
                autoRecords[index].destinationEndpointId != "endpoint/device-a" ||
                autoRecords[index].method != "video.requestKeyFrame") {
                endpointSource.Shutdown();
                return fail("automatic old-A request must never dispatch to B");
            }
        }
        const auto autoDispatchCount = autoRecords.size() - normalRecords.size();
        const auto expectedAControlRequests = 1 + autoDispatchCount;

        // Now that the dispatch barrier is released and the automatic result
        // has settled, exercise the real A->B lifecycle handoff.
        if (!switchSelection("endpoint/device-a",
                             L"stable-endpoint-a-async",
                             "endpoint/device-b",
                             L"stable-endpoint-b-async")) {
            endpointSource.Shutdown();
            return fail("automatic old-A setup should switch to B after barrier release");
        }
        const auto beforeBVideoOpen = endpointSource.FlowControlState().value(
            "mediaLifecycleVideoOpened", std::uint64_t{0});
        if (!endpointSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
                0x2103, 9, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
            !waitForFlowCounter(endpointSource,
                                "mediaLifecycleVideoOpened",
                                beforeBVideoOpen + 1,
                                1000ms) ||
            !waitForInventoryContext(endpointSource,
                                     "endpoint/device-b",
                                     [](const auto& context) {
                                         return context.media_active &&
                                             context.media_streams == 1;
                                     },
                                     1000ms)) {
            endpointSource.Shutdown();
            return fail("B video lifecycle must project the selected B stream");
        }

        const auto switchedInventory = endpointSource.DeviceInventorySnapshot();
        const auto switchedA = findInventoryContext(switchedInventory, "endpoint/device-a");
        const auto switchedB = findInventoryContext(switchedInventory, "endpoint/device-b");
        if (switchedA == nullptr || switchedB == nullptr ||
            switchedA->lease_active || switchedA->media_active ||
            switchedA->reconnect_pending || switchedA->media_streams != 0 ||
            !switchedB->lease_active || switchedB->session_id.empty() ||
            switchedB->owner_identity != "endpoint/device-b" ||
            switchedB->reconnect_pending || !switchedA->owner_identity.empty() ||
            switchedA->session_id != std::string{} ||
            switchedA->diagnostics.history.size() < initialAHistory ||
            switchedA->diagnostics.media_starts < 1 ||
            switchedA->diagnostics.media_stops < 1 ||
            switchedA->diagnostics.session_releases < 1 ||
            switchedB->diagnostics.reconnect_successes < 1 ||
            switchedA->diagnostics.control_requests != 1 + autoDispatchCount ||
            switchedA->last_control_request != "video.requestKeyFrame" ||
            switchedA->last_control_result != "ok" ||
            !switchedB->media_active || switchedB->media_streams != 1 ||
            switchedB->diagnostics.media_starts < 1 ||
            switchedB->diagnostics.control_requests != 0 ||
            !switchedB->last_control_request.empty() ||
            !switchedB->last_control_result.empty()) {
            endpointSource.Shutdown();
            return fail("A/B source projection must isolate current state and history");
        }

        const auto normalB = endpointSource.RequestKeyFrameFromControl({
            {"streamId", 9003},
            {"reason", "stable-b-sync"},
        });
        const auto finalRecords = endpointDispatchRecords(endpointState);
        const auto finalInventory = endpointSource.DeviceInventorySnapshot();
        const auto finalAContext = findInventoryContext(
            finalInventory, "endpoint/device-a");
        const auto finalBContext = findInventoryContext(
            finalInventory, "endpoint/device-b");
        if (normalB.at("accepted") != true ||
            finalRecords.size() != autoRecords.size() + 1 ||
            finalRecords.back().deviceId != "provider-b" ||
            finalRecords.back().sourceEndpointId != "installation/source-endpoint" ||
            finalRecords.back().destinationEndpointId != "endpoint/device-b" ||
            finalRecords.back().method != "video.requestKeyFrame" ||
            finalAContext == nullptr || finalBContext == nullptr ||
            finalAContext->diagnostics.control_requests != expectedAControlRequests ||
            finalAContext->last_control_request != "video.requestKeyFrame" ||
            finalAContext->last_control_result != "ok" ||
            finalBContext->diagnostics.control_requests != 1 ||
            finalBContext->last_control_request != "video.requestKeyFrame" ||
            finalBContext->last_control_result != "ok") {
            endpointSource.Shutdown();
            return fail("B control dispatch must remain owned by B after A handoff");
        }
        endpointSource.Shutdown();
        const auto shutdownInventory = endpointSource.DeviceInventorySnapshot();
        const auto shutdownA = findInventoryContext(shutdownInventory, "endpoint/device-a");
        const auto shutdownB = findInventoryContext(shutdownInventory, "endpoint/device-b");
        const auto shutdownStatus = endpointSource.StatusSnapshot(false);
        if (shutdownA == nullptr || shutdownB == nullptr ||
            shutdownA->lease_active || shutdownA->reconnect_pending || shutdownA->media_active ||
            shutdownB->lease_active || shutdownB->reconnect_pending || shutdownB->media_active ||
            shutdownA->media_streams != 0 || shutdownB->media_streams != 0 ||
            !shutdownA->session_id.empty() || !shutdownB->session_id.empty() ||
            !shutdownA->owner_identity.empty() || !shutdownB->owner_identity.empty() ||
            shutdownA->diagnostics.control_requests != expectedAControlRequests ||
            shutdownB->diagnostics.control_requests != 1 ||
            shutdownA->last_control_request != "video.requestKeyFrame" ||
            shutdownA->last_control_result != "ok" ||
            shutdownB->last_control_request != "video.requestKeyFrame" ||
            shutdownB->last_control_result != "ok" ||
            shutdownA->diagnostics.history.empty() ||
            shutdownB->diagnostics.history.empty() ||
            !shutdownStatus.at("session").at("sessionId").is_null() ||
            shutdownStatus.at("backend").value("hostRunning", true)) {
            return fail("final shutdown must clear current A/B state but retain diagnostics");
        }
        std::filesystem::remove(
            endpointOptions.selectedDeviceEndpointPath, endpointStoreError);
    }

    // A missing HID at process startup is an idle state, not a source
    // initialization failure. Verify that the host and hotplug window remain
    // alive, and that a later arrival can create the media lease.
    auto deferredDeviceState = std::make_shared<DeferredDeviceAdapterState>();
    nearcast::sources::EmbeddedAxentSource deferredSource(
        makeDeferredDeviceHostOptions(deferredDeviceState));
    deferredSource.DisableMediaCoreForTest();
    HidAppOptions deferredOptions = options;
    deferredOptions.vid = 0xbeef;
    deferredOptions.pid = 0xcafe;
    if (FAILED(deferredSource.Initialize(deferredOptions))) {
        return fail("HID source should initialize while the device is absent");
    }
    const auto deferredDeadline = std::chrono::steady_clock::now() + 1000ms;
    bool deferredHotplugReady = false;
    while (std::chrono::steady_clock::now() < deferredDeadline) {
        const auto deferredStatus = deferredSource.StatusSnapshot(false);
        if (deferredStatus.at("backend").value("hostRunning", false)) {
            deferredHotplugReady = true;
            break;
        }
        std::this_thread::sleep_for(5ms);
    }
    if (!deferredHotplugReady ||
        deferredSource.FlowControlState().at("mediaLease") != false) {
        return fail("absent HID should leave a running host without a media lease");
    }
    deferredDeviceState->present.store(true, std::memory_order_relaxed);
    const bool deliveredArrival = sendHotplugArrival(
        deferredOptions.vid, deferredOptions.pid, 1000ms,
        L"nearcast-hotplug-test", &deferredSource);
    if (!deliveredArrival ||
        !waitForRecoveredMediaLease(deferredSource, 1, 3000ms)) {
        return fail("HID arrival should reconnect an initially idle source");
    }
    deferredSource.Shutdown();

    // Keep invalid lifecycle contract coverage isolated from the primary
    // fixture below. Once a source observes any lifecycle descriptor it must
    // no longer accept descriptor-less legacy frames, even after that stream
    // closes; reusing the same source would therefore invalidate the legacy
    // H.264 compatibility test rather than exercise the intended failure
    // state.
    {
        nearcast::sources::EmbeddedAxentSource invalidContractSource(hostOptions);
        invalidContractSource.DisableMediaCoreForTest();
        if (FAILED(invalidContractSource.Initialize(options))) {
            return fail("invalid-contract source should initialize");
        }
        auto invalidVideoContract = makeOpenedStreamEvent(
            0x3011, 41, axent::MediaKind::Video, axent::MediaCodec::H265);
        invalidVideoContract.descriptor.reorder_depth = 1;
        if (!invalidContractSource.InjectMediaStreamEventForTest(
                std::move(invalidVideoContract)) ||
            !invalidContractSource.InjectMediaFrameForTest(makeAxentFrame(
                0x3011,
                1,
                1000,
                true,
                41,
                std::string{},
                axent::MediaCodec::H265)) ||
            !invalidContractSource.WaitForConsumedFramesForTest(1, 1000ms) ||
            !waitForFlowCounter(
                invalidContractSource,
                "mediaLifecycleCodecMismatchDrops",
                1,
                1000ms)) {
            return fail("invalid video contract should be rejected before stream open state advances");
        }
        const auto invalidContractFlow = invalidContractSource.FlowControlState();
        if (invalidContractFlow.at("openedVideoStreamId") != 0) {
            return fail("invalid video contract must not mark the stream as opened");
        }
        invalidContractSource.Shutdown();
    }

    nearcast::sources::EmbeddedAxentSource source(hostOptions);

    // The lifecycle descriptor is the authoritative source contract.  Keep a
    // direct regression assertion on the NearCast mapping seam so a newly
    // added AXTP field cannot silently disappear before MediaCore/GStreamer
    // sees it.
    nearcast::sources::AxentMediaPayload descriptorPayload;
    descriptorPayload.kind = nearcast::media::EncodedMediaKind::Video;
    descriptorPayload.stream.key.sessionId = "test-session";
    descriptorPayload.stream.key.streamId = 7;
    descriptorPayload.stream.key.generation = 3;
    descriptorPayload.codec = "h264";
    descriptorPayload.deviceId = "payload-device";
    axent::MediaStreamDescriptor lifecycleDescriptor;
    lifecycleDescriptor.key.session_id = "test-session";
    lifecycleDescriptor.key.stream_id = 7;
    lifecycleDescriptor.key.generation = 3;
    lifecycleDescriptor.kind = axent::MediaKind::Video;
    lifecycleDescriptor.codec = axent::MediaCodec::H264;
    lifecycleDescriptor.device_id = "descriptor-device";
    lifecycleDescriptor.source = "wireless_cast_video";
    lifecycleDescriptor.stream_profile = "media.video";
    lifecycleDescriptor.cursor_unit = "timestampUs";
    lifecycleDescriptor.width = 1920;
    lifecycleDescriptor.height = 1080;
    lifecycleDescriptor.frame_rate = 30;
    const auto mappedDescriptor = source.MakeEncodedMediaDescriptorForTest(
        descriptorPayload, lifecycleDescriptor);
    if (mappedDescriptor.frameRate != 30 ||
        mappedDescriptor.deviceId != "descriptor-device" ||
        mappedDescriptor.width != 1920 || mappedDescriptor.height != 1080) {
        return fail("lifecycle descriptor frame_rate and video fields should reach EncodedMediaDescriptor");
    }
    auto mismatchedLifecycleDescriptor = lifecycleDescriptor;
    mismatchedLifecycleDescriptor.key.generation = 4;
    const auto unmappedDescriptor = source.MakeEncodedMediaDescriptorForTest(
        descriptorPayload, mismatchedLifecycleDescriptor);
    if (unmappedDescriptor.frameRate != 0 ||
        unmappedDescriptor.deviceId != "payload-device") {
        return fail("a stale lifecycle descriptor must not override payload metadata");
    }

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
    if (flow.at("mediaLifecycleGateAvailable") != true) {
        return fail("descriptor lifecycle gate should be available by default");
    }
    if (!flow.contains("sourceVideo") || flow.at("sourceVideo").at("state") != "idle") {
        return fail("flow should expose the Axent source video parameter state");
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
        !flow.contains("presentationExecutionProfile") ||
        !flow.contains("presentationOwner") ||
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
        !flow.contains("mediaLifecycleVideoOpened") ||
        !flow.contains("mediaLifecycleAudioOpened") ||
        !flow.contains("mediaLifecycleVideoClosed") ||
        !flow.contains("mediaLifecycleAudioClosed") ||
        !flow.contains("mediaCoreVideoReceived") ||
        !flow.contains("transportOpen") ||
        !flow.contains("consumedFrames")) {
        return fail("flow should expose embedded Axent observability fields");
    }
    if (flow.at("presentationExecutionProfile") != "LegacySplitSingleSession" ||
        flow.at("presentationOwner") != "disabled-for-test") {
        return fail("LegacySplit must remain the default and sole presentation owner");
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
    if (flow.at("mediaLifecycleVideoOpened") != 0 ||
        flow.at("mediaLifecycleAudioOpened") != 0 ||
        flow.at("mediaLifecycleVideoClosed") != 0 ||
        flow.at("mediaLifecycleAudioClosed") != 0) {
        return fail("media lifecycle open/close counters should start at zero");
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

    const auto emptyVideoParams = source.SetVideoStreamParamsFromControl(nlohmann::json::object());
    if (emptyVideoParams.at("accepted") != false || emptyVideoParams.at("statusCode") != 0x000A) {
        return fail("setVideoStreamParams should reject an empty request");
    }
    const auto zeroVideoFrameRate = source.SetVideoStreamParamsFromControl({{"frameRate", 0}});
    if (zeroVideoFrameRate.at("accepted") != false || zeroVideoFrameRate.at("statusCode") != 0x000A) {
        return fail("setVideoStreamParams should reject frameRate zero");
    }
    const auto conflictingVideoFrameRate = source.SetVideoStreamParamsFromControl({
        {"frameRate", 15},
        {"resetFields", nlohmann::json::array({"frameRate"})},
    });
    if (conflictingVideoFrameRate.at("accepted") != false ||
        conflictingVideoFrameRate.at("statusCode") != 0x000A) {
        return fail("setVideoStreamParams should reject set/reset conflicts");
    }
    const auto unsupportedBitrate = source.SetVideoStreamParamsFromControl({{"bitrateKbps", 6000}});
    if (unsupportedBitrate.at("accepted") != false || unsupportedBitrate.at("statusCode") != 0x0806) {
        return fail("setVideoStreamParams should report MEDIA_BITRATE_UNSUPPORTED");
    }
    const auto unsupportedBitrateReset = source.SetVideoStreamParamsFromControl({
        {"resetFields", nlohmann::json::array({"bitrateKbps"})},
    });
    if (unsupportedBitrateReset.at("accepted") != false ||
        unsupportedBitrateReset.at("statusCode") != 0x0806) {
        return fail("setVideoStreamParams should reject bitrate reset with the typed error");
    }
    const auto mismatchedVideoSession = source.SetVideoStreamParamsFromControl({
        {"sessionId", "not-the-active-session"},
        {"frameRate", 15},
    });
    if (mismatchedVideoSession.at("accepted") != false ||
        mismatchedVideoSession.at("statusCode") != 0x0004) {
        return fail("setVideoStreamParams should reject a mismatched HID session");
    }
    const auto unavailableVideoParams = source.SetVideoStreamParamsFromControl({
        {"sessionId", activeMediaSessionId},
        {"frameRate", 15},
    });
    if (unavailableVideoParams.at("accepted") != false ||
        unavailableVideoParams.at("statusCode") != 0x000F) {
        return fail("setVideoStreamParams should forward a valid request to Axent");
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
    if (FAILED(source.Initialize(options))) {
        return fail("Embedded Axent source should reinitialize after shutdown");
    }
    const auto restartedStatus = source.StatusSnapshot(false);
    if (restartedStatus.at("session").at("receiverPhase") != "ready" ||
        restartedStatus.at("session").at("sessionState") != "ready" ||
        restartedStatus.at("session").at("activeStreams") != 0) {
        return fail("a restarted media epoch must remain ready with zero streams before its first video frame");
    }
    const auto restartedFlow = source.FlowControlState();
    if (restartedFlow.at("consumedFrames") == 0 ||
        restartedFlow.at("bridgeVideoFrames") == 0) {
        return fail("restart characterization requires cumulative media counters from the previous epoch");
    }
    source.Shutdown();

    HidAppOptions audioOnlyOptions = options;
    audioOnlyOptions.enableVideo = false;
    if (FAILED(source.Initialize(audioOnlyOptions))) {
        return fail("audio-only Embedded Axent source should initialize");
    }
    if (!source.InjectMediaFrameForTest(
            makeAxentAudioFrame(0x1002, 1, 2000, 18)) ||
        !source.WaitForConsumedFramesForTest(2, 1000ms)) {
        return fail("audio-only Embedded Axent source should consume audio");
    }
    const auto audioOnlyStatus = source.StatusSnapshot(false);
    if (audioOnlyStatus.at("session").at("receiverPhase") != "rendering" ||
        audioOnlyStatus.at("session").at("sessionState") != "casting" ||
        audioOnlyStatus.at("session").at("activeStreams") != 1) {
        return fail("audio-only mode should preserve its delivered-stream status compatibility");
    }
    source.Shutdown();

    CastSourceCoordinator activationCoordinator;
    activationCoordinator.SetPrivacyMode(CastPrivacyMode::Product);
    HidAppOptions lifecycleOptions = options;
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
    if (FAILED(activationSource.Initialize(lifecycleOptions))) {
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
        return fail("media lifecycle gate should accept audio and video Opened events");
    }
    if (!waitForFlowCounter(activationSource,
            "mediaLifecycleAudioOpened",
            1,
            1000ms) ||
        !waitForFlowCounter(activationSource,
            "mediaLifecycleVideoOpened",
            1,
            1000ms)) {
        return fail("media lifecycle gate should count initial audio/video Opened events");
    }
    const auto openedLifecycleFlow = activationSource.FlowControlState();
    if (openedLifecycleFlow.at("mediaLifecycleGateAvailable") != true ||
        openedLifecycleFlow.at("mediaLifecycleTerminalActions") != 0 ||
        openedLifecycleFlow.at("mediaLifecycleReplacementActions") != 0 ||
        activationCoordinator.ActiveSource() != CastSource::AirPlay ||
        activationAirPlayStops.load() != 0) {
        return fail("Opened lifecycle events must cache descriptors without activating HID");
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
    // AirPlay→HID activation is intentionally asynchronous.  consumedFrames
    // only acknowledges that the media-loop callback was drained; the
    // handoff worker may still be applying the backend boundary and replaying
    // the retained IDR candidates through the payload sink.
    if (!waitForPayloadCount(activationPayloadMutex, activationPayloads, 2, 1000ms)) {
        return fail("handoff worker should deliver both retained video IDRs");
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
    if (!activationSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3003, 22, axent::MediaKind::Video, axent::MediaCodec::H264))) {
        return fail("same-ID replacement generation should reach the lifecycle gate");
    }
    if (!waitForFlowCounter(activationSource,
            "mediaLifecycleReplacementActions",
            1,
            1000ms)) {
        return fail("same-ID replacement generation should be reconciled by the media loop");
    }
    const auto reopenedLifecycleFlow = activationSource.FlowControlState();
    if (reopenedLifecycleFlow.at("mediaLifecycleTerminalActions") != 0 ||
        reopenedLifecycleFlow.at("mediaLifecycleVideoOpened") != 2 ||
        reopenedLifecycleFlow.at("mediaLifecycleVideoClosed") != 1 ||
        reopenedLifecycleFlow.at("productStopLatched") != false ||
        activationCoordinator.ActiveSource() != CastSource::Hid ||
        activationAirPlayStops.load() != 1) {
        return fail("replacement Opened must retire only the old generation without releasing HID");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 2) {
            return fail("replacement Opened must not create a product payload");
        }
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 3, 6000, false, 21)) ||
        !activationSource.WaitForConsumedFramesForTest(5, 1000ms)) {
        return fail("a late frame from the replaced generation should reach the lifecycle gate");
    }
    if (!waitForFlowCounter(activationSource,
            "mediaLifecycleStaleFrameDrops",
            1,
            1000ms)) {
        return fail("the lifecycle gate should count the replaced generation frame as stale");
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 1, 7000, false, 22)) ||
        !activationSource.WaitForConsumedFramesForTest(6, 1000ms)) {
        return fail("the replacement generation non-keyframe should reach product gating");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 2) {
            return fail("replacement Opened must wait for a valid video keyframe");
        }
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 2, 8000, true, 22)) ||
        !activationSource.WaitForConsumedFramesForTest(7, 1000ms)) {
        return fail("the replacement generation keyframe should reach product gating");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 3 ||
            activationPayloads.back().stream.key.generation != 22) {
            return fail("the first valid replacement keyframe should resume product delivery");
        }
    }
    if (activationCoordinator.ActiveSource() != CastSource::Hid ||
        activationSource.FlowControlState().at("productStopLatched") != false) {
        return fail("the replacement keyframe should keep HID active without a stop latch");
    }

    if (!activationSource.InjectMediaStreamEventForTest(makeClosedStreamEvent(
            0x3003, 21, axent::MediaKind::Video, axent::MediaCodec::H264))) {
        return fail("a stale video Closed event should be accepted as an idempotent update");
    }
    if (!flowCounterRemains(activationSource,
            "mediaLifecycleTerminalActions",
            0,
            400ms) ||
        activationCoordinator.ActiveSource() != CastSource::Hid) {
        return fail("a stale Closed must not close or release the active replacement generation");
    }

    // The HID handoff trim intentionally discards the short historical audio
    // tail while AirPlay is being released.  Let that fence expire so this
    // lifecycle characterization can assert delivery of a live audio AU.
    std::this_thread::sleep_for(800ms);
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentAudioFrame(0x3001, 2, 9000, 11)) ||
        !activationSource.WaitForConsumedFramesForTest(8, 1000ms)) {
        return fail("active audio should reach product delivery before its terminal event");
    }
    if (!activationSource.InjectMediaStreamEventForTest(makeClosedStreamEvent(
            0x3001, 11, axent::MediaKind::Audio, axent::MediaCodec::Aac)) ||
        !waitForFlowCounter(activationSource,
            "mediaLifecycleTerminalActions",
            1,
            1000ms)) {
        return fail("the exact audio Closed should be drained by the media loop");
    }
    if (activationCoordinator.ActiveSource() != CastSource::Hid ||
        activationSource.FlowControlState().at("productStopLatched") != false) {
        return fail("audio Closed must not close video or release HID");
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 3, 10000, true, 22)) ||
        !activationSource.WaitForConsumedFramesForTest(9, 1000ms)) {
        return fail("video should continue after the exact audio Closed");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 5 ||
            activationPayloads.back().kind != nearcast::media::EncodedMediaKind::Video) {
            return fail("audio Closed must leave the active video delivery intact");
        }
    }

    if (!activationSource.InjectMediaStreamEventForTest(makeClosedStreamEvent(
            0x3003, 22, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !waitForFlowCounter(activationSource,
            "mediaLifecycleTerminalActions",
            2,
            1000ms) ||
        !waitForActiveSource(activationCoordinator, CastSource::None, 1000ms)) {
        return fail("the exact video Closed should asynchronously close product casting and release HID");
    }
    const auto closedFlow = activationSource.FlowControlState();
    if (closedFlow.at("productStopLatched") != true ||
        closedFlow.at("productStopReason") != "media-source-closed" ||
        activationSource.StatusSnapshot(false).at("session").at("activeStreams") != 0) {
        return fail("video Closed should leave the receiver ready with terminal product gating armed");
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 4, 11000, true, 22)) ||
        !activationSource.WaitForConsumedFramesForTest(10, 1000ms) ||
        !waitForFlowCounter(activationSource,
            "mediaLifecycleStaleFrameDrops",
            2,
            1000ms)) {
        return fail("a frame queued after exact Closed should be dropped as stale");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 5) {
            return fail("a closed generation must not deliver late product frames");
        }
    }

    if (!activationSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3003, 23, axent::MediaKind::Video, axent::MediaCodec::H264))) {
        return fail("a post-terminal video Opened should reach the lifecycle gate");
    }
    if (!flowCounterRemains(activationSource,
            "mediaLifecycleTerminalActions",
            2,
            100ms) ||
        activationCoordinator.ActiveSource() != CastSource::None ||
        activationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("Opened must only cache the new descriptor and must not activate HID");
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 1, 12000, false, 23)) ||
        !activationSource.WaitForConsumedFramesForTest(11, 1000ms)) {
        return fail("the post-terminal non-keyframe should reach product gating");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 5) {
            return fail("the reopened generation must wait for a valid video keyframe");
        }
    }
    if (activationCoordinator.ActiveSource() != CastSource::None ||
        activationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("a reopened non-keyframe must not activate HID or clear terminal gating");
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 2, 13000, true, 23)) ||
        !activationSource.WaitForConsumedFramesForTest(12, 1000ms) ||
        !waitForActiveSource(activationCoordinator, CastSource::Hid, 1000ms)) {
        return fail("the first valid reopened video keyframe should reactivate HID");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 6 ||
            activationPayloads.back().stream.key.generation != 23) {
            return fail("the first valid reopened keyframe should resume product delivery");
        }
    }
    if (activationSource.FlowControlState().at("productStopLatched") != false) {
        return fail("the first valid reopened keyframe should clear terminal product gating");
    }

    if (!activationSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3003, 24, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !waitForFlowCounter(activationSource,
            "mediaLifecycleReplacementActions",
            2,
            1000ms)) {
        return fail("a second same-ID replacement should be reconciled before terminal close");
    }
    if (activationCoordinator.ActiveSource() != CastSource::Hid) {
        return fail("replacement Opened must keep the old product session until new media is valid");
    }
    if (!activationSource.InjectMediaStreamEventForTest(makeClosedStreamEvent(
            0x3003, 24, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !waitForFlowCounter(activationSource,
            "mediaLifecycleTerminalActions",
            3,
            1000ms) ||
        !waitForActiveSource(activationCoordinator, CastSource::None, 1000ms)) {
        return fail("terminal Closed before a replacement keyframe must close the old product session");
    }
    const auto replacementTerminalFlow = activationSource.FlowControlState();
    if (replacementTerminalFlow.at("productStopLatched") != true ||
        replacementTerminalFlow.at("productStopReason") != "media-source-closed") {
        return fail("replacement terminal close should arm the same product terminal gate");
    }

    const auto descriptorBackedStaleDropsBefore =
        activationSource.FlowControlState().at("mediaLifecycleStaleFrameDrops");
    activationSource.ArmMediaPayloadDrainBarrierForTest();
    if (!activationSource.WaitForMediaPayloadDrainBarrierForTest(1000ms)) {
        activationSource.ReleaseMediaPayloadDrainBarrierForTest();
        return fail("media loop should reach the lifecycle-to-payload test barrier");
    }
    const bool descriptorAudioOpened =
        activationSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3001, 25, axent::MediaKind::Audio, axent::MediaCodec::Aac));
    const bool descriptorVideoOpened =
        activationSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3003, 25, axent::MediaKind::Video, axent::MediaCodec::H264));
    const bool descriptorKeyFrameQueued = activationSource.InjectMediaFrameForTest(
        makeAxentFrame(0x3003, 100, 5000000, true, 25));
    activationSource.ReleaseMediaPayloadDrainBarrierForTest();
    if (!descriptorAudioOpened) {
        return fail("descriptor-backed audio Opened injection should succeed");
    }
    if (!descriptorVideoOpened) {
        return fail("descriptor-backed video Opened injection should succeed");
    }
    if (!descriptorKeyFrameQueued) {
        return fail("descriptor-backed video keyframe injection should succeed");
    }
    if (!activationSource.WaitForConsumedFramesForTest(13, 1000ms)) {
        return fail("descriptor-backed video keyframe should be consumed");
    }
    if (!waitForActiveSource(activationCoordinator, CastSource::Hid, 1000ms)) {
        return fail("descriptor-backed video keyframe should activate HID");
    }
    if (activationSource.FlowControlState().at("mediaLifecycleStaleFrameDrops") !=
        descriptorBackedStaleDropsBefore) {
        return fail("owner-ack-pending keyframe must not be counted as stale");
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentAudioFrame(0x3001, 100, 5000000, 25)) ||
        !activationSource.WaitForConsumedFramesForTest(14, 1000ms)) {
        return fail("descriptor-backed audio should join the active HID generation before privacy preemption");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 8 ||
            activationPayloads.back().kind != nearcast::media::EncodedMediaKind::Audio ||
            activationPayloads.back().stream.key.generation != 25) {
            return fail("the active descriptor generation should deliver its audio before privacy preemption");
        }
    }
    if (!activationCoordinator.RequestActivate(CastSource::AirPlay,
            L"test descriptor-backed privacy preempt")) {
        return fail("AirPlay should preempt the descriptor-backed HID generation");
    }
    if (!waitForProductStopLatch(activationSource, true, 1000ms)) {
        return fail("privacy preempt should latch a descriptor-backed HID generation");
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentAudioFrame(0x3001, 101, 5033333, 25)) ||
        !activationSource.WaitForConsumedFramesForTest(15, 1000ms)) {
        return fail("same-generation audio should reach privacy gating");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 8) {
            return fail("same-generation audio must remain suppressed after AirPlay preempts HID");
        }
    }
    if (activationCoordinator.ActiveSource() != CastSource::AirPlay ||
        activationAirPlayStops.load() != 1 ||
        activationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("same-generation audio must preserve descriptor privacy arbitration");
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 101, 5033333, true, 25)) ||
        !activationSource.WaitForConsumedFramesForTest(16, 1000ms)) {
        return fail("a continuous descriptor-backed frame should reach privacy gating");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 8) {
            return fail("continuous media without a new descriptor must not take back AirPlay");
        }
    }
    if (activationCoordinator.ActiveSource() != CastSource::AirPlay ||
        activationAirPlayStops.load() != 1 ||
        activationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("continuous descriptor-backed media should preserve the privacy latch");
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 1, 0, false, 25)) ||
        !activationSource.WaitForConsumedFramesForTest(17, 1000ms)) {
        return fail("a descriptor-backed sequence reset non-keyframe should reach privacy gating");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 8) {
            return fail("a descriptor-backed sequence reset must still wait for a keyframe");
        }
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 2, 33333, true, 25)) ||
        !activationSource.WaitForConsumedFramesForTest(18, 1000ms)) {
        return fail("a descriptor-backed sequence reset keyframe should reach privacy gating");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 8) {
            return fail("a same-generation sequence reset keyframe must not take back AirPlay");
        }
    }
    if (activationCoordinator.ActiveSource() != CastSource::AirPlay ||
        activationAirPlayStops.load() != 1 ||
        activationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("a same-generation sequence reset must preserve descriptor privacy arbitration");
    }

    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 20, 1000000, true, 25)) ||
        !activationSource.WaitForConsumedFramesForTest(19, 1000ms) ||
        !activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 21, 0, false, 25)) ||
        !activationSource.WaitForConsumedFramesForTest(20, 1000ms) ||
        !activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 22, 33333, true, 25)) ||
        !activationSource.WaitForConsumedFramesForTest(21, 1000ms)) {
        return fail("descriptor-backed cursor rollback frames should reach privacy gating");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 8) {
            return fail("a same-generation cursor rollback keyframe must not take back AirPlay");
        }
    }
    if (activationCoordinator.ActiveSource() != CastSource::AirPlay ||
        activationAirPlayStops.load() != 1 ||
        activationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("a same-generation cursor rollback must preserve descriptor privacy arbitration");
    }

    std::this_thread::sleep_for(1600ms);
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 23, 66666, false, 25)) ||
        !activationSource.WaitForConsumedFramesForTest(22, 1000ms) ||
        !activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 24, 99999, true, 25)) ||
        !activationSource.WaitForConsumedFramesForTest(23, 1000ms)) {
        return fail("descriptor-backed media-gap frames should reach privacy gating");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 8) {
            return fail("a same-generation keyframe after a media gap must not take back AirPlay");
        }
    }
    if (activationCoordinator.ActiveSource() != CastSource::AirPlay ||
        activationAirPlayStops.load() != 1 ||
        activationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("a same-generation media gap must preserve descriptor privacy arbitration");
    }

    activationCoordinator.Release(CastSource::AirPlay,
        L"test AirPlay ended while descriptor privacy latch remains armed");
    if (activationCoordinator.ActiveSource() != CastSource::None ||
        activationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("ending AirPlay must not clear the latched HID descriptor generation");
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 25, 133332, true, 25)) ||
        !activationSource.WaitForConsumedFramesForTest(24, 1000ms)) {
        return fail("an old-generation keyframe should reach privacy gating after AirPlay ends");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 8) {
            return fail("an old-generation keyframe must not reactivate HID after AirPlay ends");
        }
    }
    if (activationCoordinator.ActiveSource() != CastSource::None ||
        activationAirPlayStops.load() != 1 ||
        activationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("the HID descriptor latch must outlive the preempting AirPlay session");
    }
    if (!activationCoordinator.RequestActivate(CastSource::AirPlay,
            L"test AirPlay active before descriptor replacement")) {
        return fail("AirPlay should reactivate before the real HID descriptor replacement");
    }
    if (activationCoordinator.ActiveSource() != CastSource::AirPlay ||
        activationAirPlayStops.load() != 1 ||
        activationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("reactivating AirPlay must retain the old HID descriptor latch");
    }

    if (!activationSource.InjectMediaStreamEventForTest(makeClosedStreamEvent(
            0x3003, 25, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !activationSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3003, 26, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !waitForFlowCounter(activationSource,
            "mediaLifecycleReplacementActions",
            3,
            1000ms)) {
        return fail("a real descriptor close/open should establish a replacement generation");
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 26, 166665, true, 25)) ||
        !activationSource.WaitForConsumedFramesForTest(25, 1000ms) ||
        !waitForFlowCounter(activationSource,
            "mediaLifecycleStaleFrameDrops",
            3,
            1000ms)) {
        return fail("the descriptor replacement should reject a late old-generation keyframe");
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 1, 199998, false, 26)) ||
        !activationSource.WaitForConsumedFramesForTest(26, 1000ms)) {
        return fail("the replacement descriptor non-keyframe should reach privacy gating");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 8) {
            return fail("a replacement descriptor must still wait for its first keyframe");
        }
    }
    if (activationCoordinator.ActiveSource() != CastSource::AirPlay ||
        activationAirPlayStops.load() != 1 ||
        activationSource.FlowControlState().at("productStopLatched") != true) {
        return fail("a replacement descriptor non-keyframe must not take back AirPlay");
    }
    if (!activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 2, 233331, true, 26)) ||
        !activationSource.WaitForConsumedFramesForTest(27, 1000ms) ||
        !waitForActiveSource(activationCoordinator, CastSource::Hid, 1000ms)) {
        return fail("the replacement descriptor first keyframe should reactivate HID");
    }
    if (!waitForPayloadCount(activationPayloadMutex, activationPayloads, 9, 1000ms)) {
        return fail("the replacement handoff worker should deliver the retained keyframe");
    }
    {
        std::lock_guard<std::mutex> lock(activationPayloadMutex);
        if (activationPayloads.size() != 9 ||
            activationPayloads.back().stream.key.generation != 26) {
            return fail("only the replacement descriptor keyframe should resume product delivery");
        }
    }
    if (activationAirPlayStops.load() != 2 ||
        activationSource.FlowControlState().at("productStopLatched") != false) {
        return fail("the replacement descriptor keyframe should clear privacy gating and preempt AirPlay once");
    }

    if (!activationSource.InjectMediaStreamEventForTest(makeClosedStreamEvent(
            0x3003, 26, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !activationSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3003, 27, axent::MediaKind::Video, axent::MediaCodec::H264))) {
        return fail("shutdown race should establish a pending replacement generation");
    }
    std::atomic_bool pendingFrameStarted{false};
    std::atomic_bool pendingFrameExited{false};
    std::atomic_bool concurrentShutdownExited{false};
    const auto concurrentShutdownStart = std::chrono::steady_clock::now();
    std::thread pendingFrameThread([&activationSource,
                                    &pendingFrameStarted,
                                    &pendingFrameExited]() {
        pendingFrameStarted.store(true);
        (void)activationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3003, 1, 0, true, 27));
        pendingFrameExited.store(true);
    });
    while (!pendingFrameStarted.load()) {
        std::this_thread::yield();
    }
    std::thread concurrentShutdownThread([&activationSource,
                                          &concurrentShutdownExited]() {
        activationSource.Shutdown();
        concurrentShutdownExited.store(true);
    });
    concurrentShutdownThread.join();
    pendingFrameThread.join();
    const auto concurrentShutdownElapsed = std::chrono::steady_clock::now() -
        concurrentShutdownStart;
    if (!pendingFrameExited.load() || !concurrentShutdownExited.load() ||
        concurrentShutdownElapsed > 5s) {
        return fail("shutdown must abort a lifecycle-gated frame waiter without deadlock");
    }
    if (activationSource.FlowControlState().at("mediaLease") != false) {
        return fail("concurrent lifecycle shutdown should release the Axent media lease");
    }
    const auto terminalLifecycleFlow = activationSource.FlowControlState();
    if (terminalLifecycleFlow.at("mediaLifecycleGateAvailable") != false ||
        activationSource.StatusSnapshot(false).at("session").at("activeStreams") != 0) {
        return fail("shutdown should release the descriptor lifecycle gate and active streams");
    }

    // A handoff must not turn the video branch into a keyframe-only stream
    // while the source is silent.  This models AirPlay→HID where the first
    // safe IDR is available but NT10 does not emit an AAC AU for a while.
    CastSourceCoordinator noAudioHandoffCoordinator;
    noAudioHandoffCoordinator.SetPrivacyMode(CastPrivacyMode::Product);
    nearcast::sources::EmbeddedAxentSource noAudioHandoffSource(hostOptions);
    std::mutex noAudioPayloadMutex;
    std::vector<nearcast::sources::AxentMediaPayload> noAudioPayloads;
    std::atomic_uint32_t noAudioAirPlayStops{0};
    noAudioHandoffSource.SetMediaPayloadSinkForTest(
        [&](const nearcast::sources::AxentMediaPayload& payload) {
            std::lock_guard<std::mutex> lock(noAudioPayloadMutex);
            noAudioPayloads.push_back(payload);
        });
    noAudioHandoffSource.DisableMediaCoreForTest();
    noAudioHandoffSource.SetSourceCoordinator(&noAudioHandoffCoordinator);
    noAudioHandoffCoordinator.RegisterSource(CastSource::Hid,
        [&](std::wstring_view reason) {
            return noAudioHandoffSource.ForceStopForPrivacy(reason);
        });
    noAudioHandoffCoordinator.RegisterSource(CastSource::AirPlay,
        [&](std::wstring_view) {
            ++noAudioAirPlayStops;
            return S_OK;
        });
    if (FAILED(noAudioHandoffSource.Initialize(lifecycleOptions)) ||
        !noAudioHandoffCoordinator.RequestActivate(
            CastSource::AirPlay, L"no-audio handoff guard")) {
        return fail("no-audio handoff source should initialize with AirPlay active");
    }
    if (!noAudioHandoffSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3303, 61, axent::MediaKind::Video, axent::MediaCodec::H264))) {
        return fail("no-audio handoff video descriptor should be accepted");
    }
    if (!noAudioHandoffSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3303, 1, 1000, true, 61)) ||
        !noAudioHandoffSource.WaitForConsumedFramesForTest(1, 1000ms) ||
        !waitForActiveSource(noAudioHandoffCoordinator, CastSource::Hid, 1000ms) ||
        !waitForPayloadCount(noAudioPayloadMutex, noAudioPayloads, 1, 1000ms)) {
        return fail("no-audio handoff should deliver its first safe IDR");
    }
    if (!noAudioHandoffSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3303, 2, 34333, false, 61)) ||
        !noAudioHandoffSource.WaitForConsumedFramesForTest(2, 1000ms) ||
        !waitForPayloadCount(noAudioPayloadMutex, noAudioPayloads, 2, 1000ms)) {
        return fail("video P frames must continue while the audio branch is waiting");
    }
    {
        std::lock_guard<std::mutex> lock(noAudioPayloadMutex);
        if (noAudioPayloads.size() != 2 ||
            noAudioPayloads.back().kind != nearcast::media::EncodedMediaKind::Video ||
            noAudioPayloads.back().isKeyFrame()) {
            return fail("no-audio handoff should deliver the post-IDR P frame");
        }
    }
    if (noAudioAirPlayStops.load() != 1) {
        return fail("no-audio handoff should preempt AirPlay exactly once");
    }
    noAudioHandoffSource.Shutdown();

    // A slow AirPlay teardown must not hold the media-dispatch path, and the
    // replacement boundary must use a live cursor observed while teardown is
    // in flight rather than the stale cursor that triggered the handoff.
    {
        CastSourceCoordinator delayedHandoffCoordinator;
        delayedHandoffCoordinator.SetPrivacyMode(CastPrivacyMode::Product);
        nearcast::sources::EmbeddedAxentSource delayedHandoffSource(hostOptions);
        std::mutex delayedPayloadMutex;
        std::vector<nearcast::sources::AxentMediaPayload> delayedPayloads;
        std::mutex teardownMutex;
        std::condition_variable teardownCv;
        bool teardownEntered = false;
        bool teardownRelease = false;
        const auto releaseTeardown = [&]() {
            {
                std::lock_guard<std::mutex> lock(teardownMutex);
                teardownRelease = true;
            }
            teardownCv.notify_all();
        };
        std::atomic_uint32_t delayedAirPlayStops{0};
        delayedHandoffSource.SetMediaPayloadSinkForTest(
            [&](const nearcast::sources::AxentMediaPayload& payload) {
                std::lock_guard<std::mutex> lock(delayedPayloadMutex);
                delayedPayloads.push_back(payload);
            });
        delayedHandoffSource.DisableMediaCoreForTest();
        delayedHandoffSource.SetSourceCoordinator(&delayedHandoffCoordinator);
        delayedHandoffCoordinator.RegisterSource(CastSource::Hid,
            [&](std::wstring_view reason) {
                return delayedHandoffSource.ForceStopForPrivacy(reason);
            });
        delayedHandoffCoordinator.RegisterSource(CastSource::AirPlay,
            [&](std::wstring_view) {
                ++delayedAirPlayStops;
                {
                    std::lock_guard<std::mutex> lock(teardownMutex);
                    teardownEntered = true;
                }
                teardownCv.notify_all();
                std::unique_lock<std::mutex> lock(teardownMutex);
                teardownCv.wait_for(lock, 2s, [&]() { return teardownRelease; });
                return S_OK;
            });
        if (FAILED(delayedHandoffSource.Initialize(lifecycleOptions)) ||
            !delayedHandoffCoordinator.RequestActivate(
                CastSource::AirPlay, L"delayed AirPlay teardown guard")) {
            return fail("delayed handoff source should initialize with AirPlay active");
        }
        if (!delayedHandoffSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
                0x3401, 71, axent::MediaKind::Audio, axent::MediaCodec::Aac)) ||
            !delayedHandoffSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
                0x3403, 71, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
            !waitForFlowCounter(delayedHandoffSource,
                "mediaLifecycleAudioOpened", 1, 1000ms) ||
            !waitForFlowCounter(delayedHandoffSource,
                "mediaLifecycleVideoOpened", 1, 1000ms)) {
            return fail("delayed handoff descriptors should be accepted");
        }
        if (!delayedHandoffSource.InjectMediaFrameForTest(
                makeAxentFrame(0x3403, 1, 1'000'000, true, 71)) ||
            !delayedHandoffSource.WaitForConsumedFramesForTest(1, 1000ms)) {
            return fail("delayed handoff trigger frame should be consumed");
        }
        {
            std::unique_lock<std::mutex> lock(teardownMutex);
            if (!teardownCv.wait_for(lock, 1000ms, [&]() { return teardownEntered; })) {
                lock.unlock();
                releaseTeardown();
                delayedHandoffSource.Shutdown();
                return fail("delayed handoff worker should enter AirPlay teardown");
            }
        }

        // These payloads arrive while RequestActivate is blocked.  The
        // media loop must consume them without waiting for the teardown;
        // audio is dropped by policy, while the newer IDR updates the live
        // cursor used by the eventual boundary.
        const auto dispatchStart = std::chrono::steady_clock::now();
        if (!delayedHandoffSource.InjectMediaFrameForTest(
                makeAxentFrame(0x3403, 2, 3'000'000, true, 71)) ||
            !delayedHandoffSource.InjectMediaFrameForTest(
                makeAxentAudioFrame(0x3401, 1, 2'900'000, 71)) ||
            !delayedHandoffSource.WaitForConsumedFramesForTest(3, 250ms)) {
            releaseTeardown();
            delayedHandoffSource.Shutdown();
            return fail("media dispatch must continue while AirPlay teardown is blocked");
        }
        const auto dispatchElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - dispatchStart).count();
        if (dispatchElapsed >= 500) {
            releaseTeardown();
            delayedHandoffSource.Shutdown();
            return fail("media dispatch should not wait for the AirPlay teardown worker");
        }
        releaseTeardown();
        if (!waitForActiveSource(
                delayedHandoffCoordinator, CastSource::Hid, 2000ms) ||
            !waitForPayloadCount(delayedPayloadMutex, delayedPayloads, 1, 2000ms)) {
            delayedHandoffSource.Shutdown();
            return fail("delayed handoff should complete and replay retained IDRs");
        }
        const auto delayedFlow = delayedHandoffSource.FlowControlState();
        if (delayedAirPlayStops.load() != 1 ||
            delayedFlow.value("handoffLatestVideoCursor", std::uint64_t{0}) < 3'000'000ULL ||
            delayedFlow.value("handoffBoundaryCursor", std::uint64_t{0}) < 3'000'000ULL ||
            delayedFlow.value("handoffDroppedAudioAu", std::uint64_t{0}) < 1 ||
            delayedFlow.value("mediaDispatchLockMaxWaitMs", std::uint64_t{0}) >= 500) {
            delayedHandoffSource.Shutdown();
            return fail("handoff boundary must follow the live cursor and shed old audio");
        }
        delayedHandoffSource.Shutdown();
    }

    CastSourceCoordinator recoveryCoordinator;
    recoveryCoordinator.SetPrivacyMode(CastPrivacyMode::Product);
    nearcast::sources::EmbeddedAxentSource recoverySource(hostOptions);
    std::mutex recoveryPayloadMutex;
    std::vector<nearcast::sources::AxentMediaPayload> recoveryPayloads;
    std::atomic_uint32_t recoveryAirPlayStops{0};
    recoverySource.SetMediaPayloadSinkForTest(
        [&](const nearcast::sources::AxentMediaPayload& payload) {
            std::lock_guard<std::mutex> lock(recoveryPayloadMutex);
            recoveryPayloads.push_back(payload);
        });
    recoverySource.DisableMediaCoreForTest();
    recoverySource.SetSourceCoordinator(&recoveryCoordinator);
    recoveryCoordinator.RegisterSource(CastSource::Hid,
        [&](std::wstring_view reason) {
            return recoverySource.ForceStopForPrivacy(reason);
        });
    recoveryCoordinator.RegisterSource(CastSource::AirPlay,
        [&](std::wstring_view) {
            ++recoveryAirPlayStops;
            return S_OK;
        });
    if (FAILED(recoverySource.Initialize(lifecycleOptions)) ||
        !recoveryCoordinator.RequestActivate(CastSource::AirPlay,
            L"session-recovery AirPlay guard")) {
        return fail("session recovery AirPlay guard source should initialize");
    }
    if (!recoverySource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3011, 31, axent::MediaKind::Audio, axent::MediaCodec::Aac,
            axent::MediaStreamEventReason::SessionRecovery)) ||
        !recoverySource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3012, 31, axent::MediaKind::Video, axent::MediaCodec::H264,
            axent::MediaStreamEventReason::SessionRecovery))) {
        return fail("session recovery lifecycle should be accepted while AirPlay is active");
    }
    if (!waitForFlowCounter(recoverySource, "mediaLifecycleVideoOpened", 1, 1000ms)) {
        return fail("session recovery lifecycle should reach the product gate");
    }
    if (!recoverySource.InjectMediaFrameForTest(makeAxentFrame(0x3012, 1, 1000, true, 31)) ||
        !recoverySource.WaitForConsumedFramesForTest(1, 1000ms)) {
        return fail("session recovery keyframe should be consumed while AirPlay is active");
    }
    {
        std::lock_guard<std::mutex> lock(recoveryPayloadMutex);
        if (!recoveryPayloads.empty() || recoveryCoordinator.ActiveSource() != CastSource::AirPlay ||
            recoveryAirPlayStops.load() != 0) {
            return fail("background SessionRecovery must not reclaim an active AirPlay source");
        }
    }
    recoveryCoordinator.Release(CastSource::AirPlay, L"session-recovery guard released");
    if (!recoverySource.InjectMediaFrameForTest(makeAxentFrame(0x3012, 2, 2000, true, 31)) ||
        !recoverySource.WaitForConsumedFramesForTest(2, 1000ms) ||
        !waitForActiveSource(recoveryCoordinator, CastSource::Hid, 1000ms)) {
        return fail("SessionRecovery should activate HID after AirPlay releases");
    }
    {
        std::lock_guard<std::mutex> lock(recoveryPayloadMutex);
        if (recoveryPayloads.size() != 1 || recoveryPayloads.back().stream.key.generation != 31) {
            return fail("SessionRecovery keyframe should resume the cached generation after handoff");
        }
    }
    recoverySource.Shutdown();

    // A playback-time backend fatal must not be collapsed into the UI's
    // logical End Session latch.  It releases the physical Axent lease and
    // MediaCore, then creates a fresh lease/MediaCore/backend on the media
    // loop.  RenderBackend::None keeps this lifecycle test independent from
    // an installed MF or GStreamer runtime.
    HidAppOptions backendFatalOptions = lifecycleOptions;
    backendFatalOptions.renderBackend = nearcast::media::RenderBackend::None;
    backendFatalOptions.enableVideo = false;
    backendFatalOptions.enableAudio = false;
    nearcast::sources::EmbeddedAxentSource backendFatalSource(hostOptions);
    if (FAILED(backendFatalSource.Initialize(backendFatalOptions))) {
        return fail("backend-fatal session source should initialize");
    }
    if (!backendFatalSource.RequestRendererBackendFatalForTest()) {
        return fail("backend-fatal test should arm a live MediaCore request");
    }
    const bool backendFatalCleaned = waitForFlowCounter(
        backendFatalSource, "hidDisconnectCleanups", 1, 3000ms);
    const bool backendFatalReconnected = waitForFlowCounter(
        backendFatalSource, "hidReconnects", 1, 3000ms);
    const bool backendFatalSessionReplaced = waitForRebuiltMediaPath(
        backendFatalSource, 3000ms);
    if (!backendFatalCleaned || !backendFatalReconnected ||
        !backendFatalSessionReplaced) {
        const auto failedFlow = backendFatalSource.FlowControlState();
        const auto failedStatus = backendFatalSource.StatusSnapshot(false);
        std::cerr << "backend fatal restart state cleaned=" << backendFatalCleaned
                  << " reconnected=" << backendFatalReconnected
                  << " sessionReplaced=" << backendFatalSessionReplaced
                  << " disconnects="
                  << failedFlow.value("hidDisconnectCleanups", std::uint64_t{0})
                  << " reconnects="
                  << failedFlow.value("hidReconnects", std::uint64_t{0})
                  << " mediaLease=" << failedFlow.value("mediaLease", false)
                  << " lifecycleGate="
                  << failedFlow.value("mediaLifecycleGateAvailable", false)
                  << " hostRunning="
                  << failedStatus.at("backend").value("hostRunning", false)
                  << " lastReason="
                  << failedFlow.value("hidLastDeviceReason", std::string{}) << '\n';
        return fail("backend fatal should release and rebuild the physical media session");
    }
    const auto backendFatalFlow = backendFatalSource.FlowControlState();
    if (backendFatalFlow.at("productStopLatched") != false ||
        backendFatalFlow.at("mediaLease") != true ||
        backendFatalFlow.at("hidLastDeviceReason") != "renderer-fatal" ||
        backendFatalFlow.at("configuredRenderBackend") != "none" ||
        backendFatalFlow.at("effectiveRenderBackend") != "none") {
        return fail("backend-fatal restart should preserve UI latch semantics and rebuild backend state");
    }
    backendFatalSource.Shutdown();

    // A Gst playback fatal rebuilds the physical session and retries the
    // explicitly configured Gst backend. This characterization target builds
    // the backend without Gst, so both starts take the ordinary build-disabled
    // startup fallback. The replacement must report that fresh startup result,
    // not retain a playback-fatal MF latch from the previous session.
    HidAppOptions gstFatalFallbackOptions = lifecycleOptions;
    gstFatalFallbackOptions.renderBackend =
        nearcast::media::RenderBackend::GstreamerD3d11;
    gstFatalFallbackOptions.enableVideo = false;
    gstFatalFallbackOptions.enableAudio = false;
    nearcast::sources::EmbeddedAxentSource gstFatalFallbackSource(hostOptions);
    if (FAILED(gstFatalFallbackSource.Initialize(gstFatalFallbackOptions))) {
        return fail("Gst playback-fatal fallback source should initialize");
    }
    if (!gstFatalFallbackSource.RequestRendererBackendFatalForTest()) {
        return fail("Gst playback-fatal fallback test should arm the renderer request");
    }
    if (!waitForRebuiltMediaPath(gstFatalFallbackSource, 3000ms)) {
        return fail("Gst playback fatal should rebuild and reselect the configured backend");
    }
    const auto gstFatalFallbackFlow = gstFatalFallbackSource.FlowControlState();
    if (gstFatalFallbackFlow.at("configuredRenderBackend") != "gstreamer-d3d11" ||
        gstFatalFallbackFlow.at("effectiveRenderBackend") != "mf-d3d11" ||
        gstFatalFallbackFlow.at("fallbackReason") != "build-disabled" ||
        gstFatalFallbackFlow.at("fallbackCount") != 1 ||
        gstFatalFallbackFlow.at("fallbackEpoch") != 1) {
        return fail("replacement session should retry Gst and report only its fresh startup fallback");
    }
    if (!flowCounterRemains(
            gstFatalFallbackSource, "hidReconnects", 1, 300ms)) {
        return fail("replacement startup fallback should not enter a reconnect storm");
    }
    gstFatalFallbackSource.Shutdown();

    auto hotplugState = std::make_shared<HotplugAttributionAdapterState>();
    CastSourceCoordinator hotplugCoordinator;
    hotplugCoordinator.SetPrivacyMode(CastPrivacyMode::Product);
    HidAppOptions hotplugOptions = lifecycleOptions;
    hotplugOptions.vid = 0xbeef;
    hotplugOptions.pid = 0xcafe;
    hotplugOptions.selectedDeviceEndpointPath =
        (std::filesystem::temp_directory_path() /
         (L"nearcast-hotplug-teardown-" +
          std::to_wstring(GetCurrentProcessId()) + L".json")).wstring();
    std::error_code hotplugStoreError;
    std::filesystem::remove(
        hotplugOptions.selectedDeviceEndpointPath, hotplugStoreError);
    // Use an authoritative, stateful discovery fixture. The hotplug message
    // identifies a VID/PID interface, while refresh_devices() determines
    // whether the selected inventory endpoint is actually present.
    nearcast::sources::EmbeddedAxentSource hotplugSource(
        makeHotplugAttributionHostOptions(hotplugState));
    hotplugSource.DisableMediaCoreForTest();
    hotplugSource.SetSourceCoordinator(&hotplugCoordinator);
    hotplugCoordinator.RegisterSource(CastSource::Hid,
        [&](std::wstring_view reason) {
            return hotplugSource.ForceStopForPrivacy(reason);
        });
    if (FAILED(hotplugSource.Initialize(hotplugOptions))) {
        return fail("hotplug teardown source should initialize");
    }
    if (!hotplugSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3201, 51, axent::MediaKind::Audio, axent::MediaCodec::Aac)) ||
        !hotplugSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3202, 52, axent::MediaKind::Video, axent::MediaCodec::H264))) {
        return fail("hotplug teardown source should accept active audio/video descriptors");
    }
    std::this_thread::sleep_for(100ms);
    if (!hotplugSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3202, 1, 1000, true, 52)) ||
        !hotplugSource.WaitForConsumedFramesForTest(1, 1000ms) ||
        !hotplugSource.InjectMediaFrameForTest(
            makeAxentAudioFrame(0x3201, 1, 1000, 51)) ||
        !hotplugSource.WaitForConsumedFramesForTest(2, 1000ms) ||
        !waitForActiveSource(hotplugCoordinator, CastSource::Hid, 1000ms)) {
        return fail("hotplug teardown source should activate an audio/video HID product session");
    }
    // A boundary/handoff can legitimately drain the first audio AU after the
    // video branch becomes active.  Do not make the teardown precondition
    // depend on that AU surviving the boundary: wait for both lifecycle
    // streams, then submit one fresh live AU if audio is still absent.
    if (!waitForActiveStreams(hotplugSource, 2, 250ms)) {
        if (!hotplugSource.InjectMediaFrameForTest(
                makeAxentAudioFrame(0x3201, 2, 2000, 51)) ||
            !hotplugSource.WaitForConsumedFramesForTest(3, 1000ms) ||
            !waitForActiveStreams(hotplugSource, 2, 1000ms)) {
            return fail("hotplug teardown precondition should recover a live audio AU after boundary draining");
        }
    }
    const auto hotplugActiveStatus = hotplugSource.StatusSnapshot(false);
    if (hotplugActiveStatus.at("session").at("activeStreams") != 2) {
        return fail("hotplug teardown precondition should expose two active product streams");
    }
    hotplugState->deviceAPresent.store(false, std::memory_order_relaxed);
    if (!sendHotplugRemoval(hotplugOptions.vid, hotplugOptions.pid, 1000ms)) {
        return fail("hotplug teardown should find the listener and deliver a removal message");
    }
    // Queue an arrival before the media loop has completed removal cleanup.
    // The latest expected-presence epoch must survive cleanup and schedule a
    // single reconnect instead of dropping this arrival.
    hotplugState->deviceAPresent.store(true, std::memory_order_relaxed);
    if (!sendHotplugArrival(hotplugOptions.vid, hotplugOptions.pid, 1000ms)) {
        return fail("hotplug arrival before cleanup should be retained");
    }
    if (!sendHotplugArrival(hotplugOptions.vid, hotplugOptions.pid, 1000ms)) {
        return fail("duplicate hotplug arrival should be accepted without extending reconnect state");
    }
    if (!waitForHotplugTeardown(hotplugSource, 5000ms)) {
        return fail("hotplug teardown should reach a zero-stream SubscriptionClosed stable state");
    }
    if (!waitForActiveSource(hotplugCoordinator, CastSource::None, 1000ms)) {
        return fail("hotplug teardown should release HID product ownership");
    }
    const auto hotplugTerminalFlow = hotplugSource.FlowControlState();
    if (hotplugTerminalFlow.at("mediaLifecycleGateAvailable") != false ||
        hotplugTerminalFlow.at("mediaLease") != false ||
        hotplugTerminalFlow.at("transportActiveMediaStreams") != 0) {
        return fail("hotplug teardown must release the descriptor lifecycle and transport state");
    }
    const auto hotplugTerminalStatus = hotplugSource.StatusSnapshot(false);
    if (hotplugTerminalStatus.at("session").at("activeStreams") != 0 ||
        hotplugTerminalStatus.at("backend").at("connected") != false ||
        hotplugTerminalStatus.at("backend").at("hostRunning") != true ||
        hotplugTerminalStatus.at("window").at("hasWindow") != false ||
        hotplugTerminalStatus.at("window").at("visible") != false) {
        return fail("hotplug teardown should release the session and expose a closed product window while the host remains running");
    }
    if (!waitForRecoveredMediaLease(hotplugSource, 1, 3000ms)) {
        return fail("arrival-before-cleanup should schedule one reconnect after the settle window");
    }
    hotplugSource.Shutdown();
    std::filesystem::remove(
        hotplugOptions.selectedDeviceEndpointPath, hotplugStoreError);

    CastSourceCoordinator interleavedCoordinator;
    interleavedCoordinator.SetPrivacyMode(CastPrivacyMode::Product);
    nearcast::sources::EmbeddedAxentSource interleavedSource(hostOptions);
    std::mutex interleavedPayloadMutex;
    std::vector<nearcast::sources::AxentMediaPayload> interleavedPayloads;
    interleavedSource.SetMediaPayloadSinkForTest(
        [&](const nearcast::sources::AxentMediaPayload& payload) {
            std::lock_guard<std::mutex> lock(interleavedPayloadMutex);
            interleavedPayloads.push_back(payload);
        });
    interleavedSource.DisableMediaCoreForTest();
    interleavedSource.SetSourceCoordinator(&interleavedCoordinator);
    interleavedCoordinator.RegisterSource(CastSource::Hid,
        [&](std::wstring_view reason) {
            return interleavedSource.ForceStopForPrivacy(reason);
        });
    if (FAILED(interleavedSource.Initialize(lifecycleOptions))) {
        return fail("interleaved lifecycle source should initialize");
    }
    if (!interleavedSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3101, 31, axent::MediaKind::Audio, axent::MediaCodec::Aac)) ||
        !interleavedSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3102, 41, axent::MediaKind::Video, axent::MediaCodec::H264))) {
        return fail("interleaved lifecycle source should accept initial descriptors");
    }
    std::this_thread::sleep_for(100ms);
    if (!interleavedSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3102, 1, 1000, true, 41)) ||
        !interleavedSource.WaitForConsumedFramesForTest(1, 1000ms) ||
        !interleavedSource.InjectMediaFrameForTest(
            makeAxentAudioFrame(0x3101, 1, 1000, 31)) ||
        !interleavedSource.WaitForConsumedFramesForTest(2, 1000ms)) {
        return fail("interleaved lifecycle source should deliver its initial audio and video");
    }
    if (!waitForActiveSource(interleavedCoordinator, CastSource::Hid, 1000ms) ||
        !waitForPayloadCount(interleavedPayloadMutex, interleavedPayloads, 1, 1000ms)) {
        return fail("interleaved lifecycle source should activate HID before replacement");
    }
    // The first audio AU may arrive while the asynchronous boundary is still
    // draining.  It is intentionally discarded in that case; submit one
    // fresh live AU only when the replayed video has no audio partner yet.
    if (!payloadsContainKind(
            interleavedPayloadMutex,
            interleavedPayloads,
            nearcast::media::EncodedMediaKind::Audio)) {
        if (!interleavedSource.InjectMediaFrameForTest(
                makeAxentAudioFrame(0x3101, 2, 2000, 31)) ||
            !interleavedSource.WaitForConsumedFramesForTest(3, 1000ms) ||
            !waitForPayloadCount(interleavedPayloadMutex, interleavedPayloads, 2, 1000ms)) {
            return fail("interleaved lifecycle source should recover a live audio AU after handoff draining");
        }
    }
    const bool initialVideoDelivered = payloadsContainKind(
        interleavedPayloadMutex,
        interleavedPayloads,
        nearcast::media::EncodedMediaKind::Video);
    const bool initialAudioDelivered = payloadsContainKind(
        interleavedPayloadMutex,
        interleavedPayloads,
        nearcast::media::EncodedMediaKind::Audio);
    {
        std::lock_guard<std::mutex> lock(interleavedPayloadMutex);
        if (interleavedPayloads.size() != 2 ||
            !initialVideoDelivered || !initialAudioDelivered) {
            return fail("interleaved lifecycle source should deliver both initial streams");
        }
    }

    if (!interleavedSource.InjectMediaStreamEventForTest(makeClosedStreamEvent(
            0x3102, 41, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !interleavedSource.InjectMediaStreamEventForTest(makeClosedStreamEvent(
            0x3101, 31, axent::MediaKind::Audio, axent::MediaCodec::Aac)) ||
        !interleavedSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3102, 42, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !interleavedSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x3101, 32, axent::MediaKind::Audio, axent::MediaCodec::Aac))) {
        return fail("interleaved close/open batch should reach the lifecycle gate");
    }
    if (!waitForFlowCounter(interleavedSource,
            "mediaLifecycleReplacementActions",
            2,
            1000ms)) {
        return fail("interleaved video and audio generations should both reconcile as replacements");
    }
    const auto interleavedReplacementFlow = interleavedSource.FlowControlState();
    if (interleavedReplacementFlow.at("mediaLifecycleTerminalActions") != 0 ||
        interleavedReplacementFlow.at("productStopLatched") != false ||
        interleavedCoordinator.ActiveSource() != CastSource::Hid) {
        return fail("interleaved replacement batch must not terminal-close or release HID");
    }
    if (!interleavedSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3102, 2, 2000, true, 41)) ||
        !interleavedSource.WaitForConsumedFramesForTest(3, 1000ms) ||
        !waitForFlowCounter(interleavedSource,
            "mediaLifecycleStaleFrameDrops",
            1,
            1000ms)) {
        return fail("interleaved replacement should discard a late old video frame");
    }
    if (!interleavedSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3102, 1, 3000, false, 42)) ||
        !interleavedSource.WaitForConsumedFramesForTest(4, 1000ms)) {
        return fail("interleaved replacement non-keyframe should reach product gating");
    }
    {
        std::lock_guard<std::mutex> lock(interleavedPayloadMutex);
        if (interleavedPayloads.size() != 2) {
            return fail("interleaved replacement should wait for a new video keyframe");
        }
    }
    if (!interleavedSource.InjectMediaFrameForTest(
            makeAxentFrame(0x3102, 2, 4000, true, 42)) ||
        !interleavedSource.WaitForConsumedFramesForTest(5, 1000ms)) {
        return fail("interleaved replacement keyframe should reach product delivery");
    }
    {
        std::lock_guard<std::mutex> lock(interleavedPayloadMutex);
        if (interleavedPayloads.size() != 3 ||
            interleavedPayloads.back().stream.key.generation != 42) {
            return fail("interleaved replacement keyframe should resume the new video generation");
        }
    }
    if (interleavedCoordinator.ActiveSource() != CastSource::Hid ||
        interleavedSource.FlowControlState().at("productStopLatched") != false) {
        return fail("interleaved replacement keyframe should preserve active HID ownership");
    }
    interleavedSource.Shutdown();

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
    if (!waitForActiveSource(sourceCoordinator, CastSource::Hid, 1000ms) ||
        !waitForPayloadCount(arbitrationPayloadMutex, arbitrationPayloads, 1, 1000ms) ||
        airPlayStops.load() != 1) {
        return fail("new HID stream should preempt the active AirPlay session");
    }
    if (!sourceCoordinator.RequestActivate(CastSource::AirPlay, L"test AirPlay preempt")) {
        return fail("AirPlay should preempt the active HID stream");
    }
    if (!waitForProductStopLatch(arbitrationSource, true, 1000ms)) {
        return fail("AirPlay preemption should retain the HID lease and latch the old stream");
    }
    const auto privacyStoppedFlow = arbitrationSource.FlowControlState();
    if (privacyStoppedFlow.at("mediaLease") != true) {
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
    if (!waitForActiveSource(sourceCoordinator, CastSource::Hid, 1000ms) ||
        !waitForPayloadCount(arbitrationPayloadMutex, arbitrationPayloads, 2, 1000ms)) {
        return fail("same-ID reset handoff should replay its retained keyframe");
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
    if (!waitForProductStopLatch(arbitrationSource, true, 1000ms)) {
        return fail("AirPlay gap preemption should arm the privacy latch before media resumes");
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
    if (!waitForActiveSource(sourceCoordinator, CastSource::Hid, 1000ms) ||
        !waitForPayloadCount(arbitrationPayloadMutex, arbitrationPayloads, 3, 1000ms)) {
        return fail("same-ID media-gap handoff should replay its retained keyframe");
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
    if (!waitForProductStopLatch(arbitrationSource, true, 1000ms)) {
        return fail("stream-ID preemption should arm the privacy latch before replacement media");
    }
    if (!arbitrationSource.InjectMediaFrameForTest(makeAxentFrame(0x2002, 1, 3000, false)) ||
        !arbitrationSource.WaitForConsumedFramesForTest(8, 1000ms)) {
        return fail("replacement HID stream ID should be consumed for arbitration");
    }
    {
        std::lock_guard<std::mutex> lock(arbitrationPayloadMutex);
        if (arbitrationPayloads.size() != 3) {
            return fail("replacement HID non-keyframe must wait for a safe keyframe");
        }
    }
    if (!arbitrationSource.InjectMediaFrameForTest(
            makeAxentFrame(0x2002, 2, 6333, true)) ||
        !arbitrationSource.WaitForConsumedFramesForTest(9, 1000ms) ||
        !waitForPayloadCount(arbitrationPayloadMutex, arbitrationPayloads, 4, 1000ms)) {
        return fail("replacement HID stream ID keyframe should resume media after handoff");
    }
    if (sourceCoordinator.ActiveSource() != CastSource::Hid || airPlayStops.load() != 4 ||
        arbitrationSource.FlowControlState().at("productStopLatched") != false) {
        return fail("replacement HID stream ID should become active");
    }
    arbitrationSource.Shutdown();

    auto keyFrameState = std::make_shared<KeyFrameAdapterState>();
    auto configuredVideoFrameRate = std::make_shared<std::optional<std::uint32_t>>();
    axent::AxentHostOptions keyFrameHostOptions;
    keyFrameHostOptions.enable_mock_adapter = false;
    keyFrameHostOptions.enable_axtp_adapter = true;
    keyFrameHostOptions.axtp_adapter_factory =
        [keyFrameState, configuredVideoFrameRate](
            axent::AxtpAdapterConfig config) -> std::unique_ptr<axent::Adapter> {
        *configuredVideoFrameRate = config.video_frame_rate;
        return std::make_unique<KeyFrameAdapter>(keyFrameState);
    };
    nearcast::sources::EmbeddedAxentSource keyFrameSource(keyFrameHostOptions);
    keyFrameSource.DisableMediaCoreForTest();
    HidAppOptions configuredFrameRateOptions = options;
    configuredFrameRateOptions.videoFrameRate = 25;
    if (FAILED(keyFrameSource.Initialize(configuredFrameRateOptions))) {
        return fail("Embedded Axent source should initialize with a fake AXTP adapter");
    }
    if (!configuredVideoFrameRate->has_value() || **configuredVideoFrameRate != 25) {
        return fail("--hid-video-frame-rate should reach the Axent adapter configuration");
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

    {
        auto disabledState = std::make_shared<AsyncKeyFrameAdapterState>();
        nearcast::sources::EmbeddedAxentSource disabledSource(
            makeAsyncKeyFrameHostOptions(disabledState));
        disabledSource.DisableMediaCoreForTest();
        HidAppOptions disabledOptions = options;
        disabledOptions.autoKeyframeOnDrop = false;
        if (FAILED(disabledSource.Initialize(disabledOptions)) ||
            !openAsyncKeyFrameVideoStream(disabledSource, 0x1001, 1)) {
            return fail("no-auto key-frame source should initialize and open video");
        }
        if (disabledSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 1, "disabled"})) {
            return fail("--hid-no-auto-keyframe-on-drop must reject automatic requests");
        }
        std::this_thread::sleep_for(100ms);
        if (waitForAsyncKeyFrameCalls(disabledState, 1, 1ms) ||
            disabledSource.FlowControlState().at("autoKeyFrameRequests") != 0) {
            return fail("no-auto mode must submit zero key-frame RPCs");
        }
        disabledSource.Shutdown();
    }

    {
        auto asyncState = std::make_shared<AsyncKeyFrameAdapterState>();
        nearcast::sources::EmbeddedAxentSource asyncSource(
            makeAsyncKeyFrameHostOptions(asyncState));
        asyncSource.DisableMediaCoreForTest();
        if (FAILED(asyncSource.Initialize(options)) ||
            !openAsyncKeyFrameVideoStream(asyncSource, 0x1001, 11)) {
            return fail("async key-frame source should initialize and open video");
        }
        if (!asyncSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 101, "dedupe"}) ||
            !waitForAsyncKeyFrameCalls(asyncState, 1, 1000ms)) {
            return fail("automatic key-frame request should submit asynchronously");
        }
        if (asyncSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 101, "duplicate"})) {
            return fail("one recovery incident must submit at most one key-frame request");
        }
        const auto firstAsyncSource = asyncKeyFrameSourceAt(asyncState, 0);
        if (!firstAsyncSource || !firstAsyncSource->complete(
                {axent::ControlStatus::Ok, {{"accepted", true}}}) ||
            !waitForFlowCounter(asyncSource, "autoKeyFrameRequests", 1, 1000ms)) {
            return fail("completed automatic key-frame operation should be applied once");
        }
        if (asyncSource.FlowControlState().at("autoKeyFrameRequestDeduplicated") != 1) {
            return fail("automatic key-frame recovery deduplication should be observable");
        }

        // A newer incident arriving inside the three-second submission guard
        // remains pending for at most one second, then expires without a
        // second RPC. This covers both the throttle and the pending TTL.
        if (!asyncSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 102, "ttl"}) ||
            !waitForFlowCounter(asyncSource,
                                "autoKeyFrameRequestExpired",
                                1,
                                1500ms)) {
            return fail("throttled automatic key-frame request should expire after its TTL");
        }
        if (waitForAsyncKeyFrameCalls(asyncState, 2, 1ms)) {
            return fail("expired automatic key-frame request must not reach the adapter");
        }
        asyncSource.Shutdown();
    }

    {
        auto staleState = std::make_shared<AsyncKeyFrameAdapterState>();
        nearcast::sources::EmbeddedAxentSource staleSource(
            makeAsyncKeyFrameHostOptions(staleState));
        staleSource.DisableMediaCoreForTest();
        if (FAILED(staleSource.Initialize(options)) ||
            !openAsyncKeyFrameVideoStream(staleSource, 0x1001, 21) ||
            !staleSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 201, "stale-generation"}) ||
            !waitForAsyncKeyFrameCalls(staleState, 1, 1000ms)) {
            return fail("stale-generation key-frame setup should reach the adapter");
        }
        if (!staleSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
                0x1001, 22, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
            !waitForFlowCounter(staleSource,
                                "mediaLifecycleReplacementActions",
                                1,
                                1000ms) ||
            !waitForAsyncKeyFrameCancellations(staleState, 1, 1000ms)) {
            return fail("video generation replacement should cancel the old key-frame operation");
        }
        const auto staleOperation = asyncKeyFrameSourceAt(staleState, 0);
        if (!staleOperation || staleOperation->complete(
                {axent::ControlStatus::Ok, {{"accepted", true}}})) {
            return fail("late old-generation completion must lose the completion race");
        }
        if (staleSource.FlowControlState().at("autoKeyFrameRequests") != 0) {
            return fail("old-generation completion must not change current key-frame state");
        }
        staleSource.Shutdown();
    }

    {
        auto failedState = std::make_shared<AsyncKeyFrameAdapterState>();
        nearcast::sources::EmbeddedAxentSource failedSource(
            makeAsyncKeyFrameHostOptions(failedState));
        failedSource.DisableMediaCoreForTest();
        if (FAILED(failedSource.Initialize(options)) ||
            !openAsyncKeyFrameVideoStream(failedSource, 0x1001, 31) ||
            !failedSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 301, "failure-backoff"}) ||
            !waitForAsyncKeyFrameCalls(failedState, 1, 1000ms)) {
            return fail("failed key-frame operation setup should reach the adapter");
        }
        const auto failedOperation = asyncKeyFrameSourceAt(failedState, 0);
        if (!failedOperation || !failedOperation->complete(
                {axent::ControlStatus::Unavailable,
                 {{"error", "control operation timeout"}}}) ||
            !waitForFlowCounter(failedSource, "keyFrameRequestFailures", 1, 1000ms)) {
            return fail("failed automatic key-frame operation should be recorded");
        }
        if (failedSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 302, "inside-backoff"}) ||
            waitForAsyncKeyFrameCalls(failedState, 2, 1ms)) {
            return fail("automatic key-frame failure should enforce the ten-second backoff");
        }
        failedSource.Shutdown();
    }

    {
        auto sessionState = std::make_shared<AsyncKeyFrameAdapterState>();
        nearcast::sources::EmbeddedAxentSource sessionSource(
            makeAsyncKeyFrameHostOptions(sessionState));
        sessionSource.DisableMediaCoreForTest();
        HidAppOptions sessionOptions = options;
        sessionOptions.vid = 0xbeee;
        sessionOptions.pid = 0xcaff;
        if (FAILED(sessionSource.Initialize(sessionOptions)) ||
            !openAsyncKeyFrameVideoStream(sessionSource, 0x1001, 41) ||
            !sessionSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 401, "unsupported-session"}) ||
            !waitForAsyncKeyFrameCalls(sessionState, 1, 1000ms)) {
            return fail("session key-frame latch setup should reach the adapter");
        }
        const auto unsupportedOperation = asyncKeyFrameSourceAt(sessionState, 0);
        if (!unsupportedOperation || !unsupportedOperation->complete(
                {axent::ControlStatus::NotSupported,
                 {{"error", "method not supported"}}}) ||
            !waitForFlowCounter(sessionSource, "keyFrameRequestFailures", 1, 1000ms) ||
            sessionSource.FlowControlState().at("autoKeyFrameUnsupported") != true) {
            return fail("unsupported automatic key-frame requests should latch for the active session");
        }

        if (!sessionSource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
                0x1001, 42, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
            !waitForFlowCounter(sessionSource,
                                "mediaLifecycleReplacementActions",
                                1,
                                1000ms) ||
            sessionSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 402, "replacement-must-not-reset"}) ||
            waitForAsyncKeyFrameCalls(sessionState, 2, 1ms)) {
            return fail("logical stream replacement must retain automatic key-frame session latches");
        }

        sessionState->present.store(false, std::memory_order_relaxed);
        if (!sendHotplugRemoval(sessionOptions.vid, sessionOptions.pid, 1000ms)) {
            return fail("physical session recovery should remove the device from authoritative discovery");
        }
        sessionSource.ArmLeaseAcquireBarrierForTest();
        sessionState->present.store(true, std::memory_order_relaxed);
        if (!sendHotplugArrival(sessionOptions.vid, sessionOptions.pid, 1000ms) ||
            !sessionSource.WaitForLeaseAcquireBarrierForTest(3000ms)) {
            sessionSource.ReleaseLeaseAcquireBarrierForTest();
            return fail("physical session recovery should reach the lease-acquire boundary");
        }
        const auto pendingRecovery = sessionSource.FlowControlState();
        if (pendingRecovery.value("hidReconnects", std::uint64_t{0}) < 1 ||
            pendingRecovery.at("mediaLease") != false ||
            waitForRecoveredMediaLease(sessionSource, 1, 1ms)) {
            sessionSource.ReleaseLeaseAcquireBarrierForTest();
            return fail("reconnect attempt must not imply an acquired media lease");
        }
        sessionSource.ReleaseLeaseAcquireBarrierForTest();
        if (!waitForRecoveredMediaLease(sessionSource, 1, 3000ms) ||
            !openAsyncKeyFrameVideoStream(sessionSource, 0x1001, 43)) {
            return fail("physical session recovery should establish a fresh media generation");
        }
        const auto recoveredFlow = sessionSource.FlowControlState();
        if (recoveredFlow.at("autoKeyFrameUnsupported") != false ||
            recoveredFlow.at("keyFrameRequestFailures") != 1 ||
            !sessionSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 403, "recovered-session"}) ||
            !waitForAsyncKeyFrameCalls(sessionState, 2, 1000ms)) {
            return fail("physical session recovery must reset key-frame latches without clearing counters");
        }
        sessionSource.Shutdown();
    }

    {
        auto nullState = std::make_shared<AsyncKeyFrameAdapterState>();
        nullState->returnNullFirst = true;
        nearcast::sources::EmbeddedAxentSource nullSource(
            makeAsyncKeyFrameHostOptions(nullState));
        nullSource.DisableMediaCoreForTest();
        if (FAILED(nullSource.Initialize(options)) ||
            !openAsyncKeyFrameVideoStream(nullSource, 0x1001, 35) ||
            !nullSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 351, "null-operation"}) ||
            !waitForAsyncKeyFrameCalls(nullState, 1, 1000ms) ||
            !waitForFlowCounter(nullSource, "keyFrameRequestFailures", 1, 1000ms)) {
            return fail("null key-frame operation should complete as a failed submission");
        }
        if (nullSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 352, "null-operation-backoff"}) ||
            waitForAsyncKeyFrameCalls(nullState, 2, 1ms)) {
            return fail("null key-frame operation must enter the ten-second failure backoff");
        }
        nullSource.Shutdown();
    }

    {
        auto handoffState = std::make_shared<AsyncKeyFrameAdapterState>();
        handoffState->blockFirstReturn = true;
        nearcast::sources::EmbeddedAxentSource handoffSource(
            makeAsyncKeyFrameHostOptions(handoffState));
        handoffSource.DisableMediaCoreForTest();
        if (FAILED(handoffSource.Initialize(options)) ||
            !openAsyncKeyFrameVideoStream(handoffSource, 0x1001, 37) ||
            !handoffSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 371, "shutdown-during-submit"})) {
            return fail("key-frame submission handoff setup should initialize");
        }
        {
            std::unique_lock<std::mutex> lock(handoffState->mutex);
            if (!handoffState->cv.wait_for(lock, 1s, [&]() {
                    return handoffState->firstCallEntered;
                })) {
                return fail("key-frame submission should enter the async adapter");
            }
        }
        std::atomic<bool> shutdownFinished{false};
        std::thread shutdownThread([&]() {
            handoffSource.Shutdown();
            shutdownFinished.store(true);
        });
        std::this_thread::sleep_for(20ms);
        {
            std::lock_guard<std::mutex> lock(handoffState->mutex);
            handoffState->releaseFirstReturn = true;
        }
        handoffState->cv.notify_all();
        shutdownThread.join();
        if (!shutdownFinished.load() ||
            !waitForAsyncKeyFrameCancellations(handoffState, 1, 100ms)) {
            return fail("Shutdown must invalidate and cancel the submit-to-inflight handoff");
        }
    }

    {
        auto shutdownState = std::make_shared<AsyncKeyFrameAdapterState>();
        nearcast::sources::EmbeddedAxentSource shutdownSource(
            makeAsyncKeyFrameHostOptions(shutdownState));
        shutdownSource.DisableMediaCoreForTest();
        if (FAILED(shutdownSource.Initialize(options)) ||
            !openAsyncKeyFrameVideoStream(shutdownSource, 0x1001, 41) ||
            !shutdownSource.QueueAutoKeyFrameRequestForTest(
                {0x1001, 401, "shutdown"}) ||
            !waitForAsyncKeyFrameCalls(shutdownState, 1, 1000ms)) {
            return fail("pending shutdown key-frame setup should reach the adapter");
        }
        const auto shutdownStarted = std::chrono::steady_clock::now();
        shutdownSource.Shutdown();
        if (std::chrono::steady_clock::now() - shutdownStarted > 1s ||
            !waitForAsyncKeyFrameCancellations(shutdownState, 1, 100ms)) {
            return fail("Shutdown should cancel a pending key-frame RPC within one second");
        }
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
    CastSourceCoordinator relayCoordinator;
    relayCoordinator.SetPrivacyMode(CastPrivacyMode::Product);
    nearcast::sources::EmbeddedAxentSource relaySource(hostOptions);
    std::mutex relayPayloadMutex;
    std::vector<nearcast::sources::AxentMediaPayload> relayPayloads;
    relaySource.SetMediaPayloadSinkForTest(
        [&](const nearcast::sources::AxentMediaPayload& payload) {
            std::lock_guard<std::mutex> lock(relayPayloadMutex);
            relayPayloads.push_back(payload);
        });
    relaySource.DisableMediaCoreForTest();
    relaySource.SetSourceCoordinator(&relayCoordinator);
    relayCoordinator.RegisterSource(CastSource::Hid,
        [&](std::wstring_view reason) {
            return relaySource.ForceStopForPrivacy(reason);
        });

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
    if (!relaySource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x1002, 61, axent::MediaKind::Video, axent::MediaCodec::H264))) {
        return fail("relay mode should accept the initial video descriptor");
    }
    std::this_thread::sleep_for(100ms);
    if (!relaySource.InjectMediaFrameForTest(
            makeAxentFrame(0x1002, 2, 2000, true, 61))) {
        return fail("relay mode test frame injection should succeed");
    }
    if (!relaySource.WaitForConsumedFramesForTest(1, 1000ms)) {
        return fail("relay mode should consume the injected frame");
    }
    if (!waitForActiveSource(relayCoordinator, CastSource::Hid, 1000ms) ||
        !waitForPayloadCount(relayPayloadMutex, relayPayloads, 1, 1000ms)) {
        return fail("relay mode handoff should replay the initial keyframe");
    }
    {
        std::lock_guard<std::mutex> lock(relayPayloadMutex);
        if (relayPayloads.size() != 1) {
            return fail("relay mode media payload sink should receive one payload");
        }
        if (relayPayloads.front().kind != nearcast::media::EncodedMediaKind::Video) {
            return fail("relay mode media payload should be video");
        }
        if (relayPayloads.front().stream.key.generation != 61) {
            return fail("relay mode media payload should preserve descriptor generation");
        }
    }
    if (relayCoordinator.ActiveSource() != CastSource::Hid) {
        return fail("relay mode first descriptor-backed video should activate HID");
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

    if (!relaySource.InjectMediaStreamEventForTest(makeClosedStreamEvent(
            0x1002, 61, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !relaySource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x1002, 62, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !waitForFlowCounter(relaySource,
            "mediaLifecycleReplacementActions",
            1,
            1000ms)) {
        return fail("relay mode close/open pair should reconcile as a replacement");
    }
    const auto relayReplacementFlow = relaySource.FlowControlState();
    if (relayReplacementFlow.at("mediaLifecycleTerminalActions") != 0 ||
        relayReplacementFlow.at("productStopLatched") != false ||
        relayCoordinator.ActiveSource() != CastSource::Hid) {
        return fail("relay mode replacement must not terminal-close or release HID");
    }
    if (!relaySource.InjectMediaFrameForTest(
            makeAxentFrame(0x1002, 3, 3000, true, 61)) ||
        !relaySource.WaitForConsumedFramesForTest(2, 1000ms) ||
        !waitForFlowCounter(relaySource,
            "mediaLifecycleStaleFrameDrops",
            1,
            1000ms)) {
        return fail("relay mode replacement should discard a late old-generation frame");
    }
    if (!relaySource.InjectMediaFrameForTest(
            makeAxentFrame(0x1002, 1, 4000, false, 62)) ||
        !relaySource.WaitForConsumedFramesForTest(3, 1000ms)) {
        return fail("relay mode replacement non-keyframe should reach product gating");
    }
    {
        std::lock_guard<std::mutex> lock(relayPayloadMutex);
        if (relayPayloads.size() != 1) {
            return fail("relay mode replacement should suppress old and non-key frames");
        }
    }
    if (!relaySource.InjectMediaFrameForTest(
            makeAxentFrame(0x1002, 2, 5000, true, 62)) ||
        !relaySource.WaitForConsumedFramesForTest(4, 1000ms)) {
        return fail("relay mode replacement keyframe should reach product delivery");
    }
    {
        std::lock_guard<std::mutex> lock(relayPayloadMutex);
        if (relayPayloads.size() != 2 ||
            relayPayloads.back().stream.key.generation != 62) {
            return fail("relay mode keyframe should resume the replacement generation");
        }
    }
    if (relayCoordinator.ActiveSource() != CastSource::Hid ||
        relaySource.FlowControlState().at("productStopLatched") != false) {
        return fail("relay mode replacement keyframe should preserve HID ownership");
    }

    const auto differentIdTerminalStart = std::chrono::steady_clock::now();
    if (!relaySource.InjectMediaStreamEventForTest(makeClosedStreamEvent(
            0x1002, 62, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !relaySource.InjectMediaStreamEventForTest(makeOpenedStreamEvent(
            0x1003, 71, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !waitForFlowCounter(relaySource,
            "mediaLifecycleTerminalActions",
            1,
            1000ms) ||
        !waitForActiveSource(relayCoordinator, CastSource::None, 1000ms)) {
        return fail("different-ID relay close/open must terminal-close and release the old HID stream");
    }
    if (std::chrono::steady_clock::now() - differentIdTerminalStart > 1s) {
        return fail("different-ID relay close/open should terminate the old stream within one second");
    }
    const auto differentIdFlow = relaySource.FlowControlState();
    if (differentIdFlow.at("mediaLifecycleReplacementActions") != 1 ||
        differentIdFlow.at("productStopLatched") != true ||
        differentIdFlow.at("productStopReason") != "media-source-closed") {
        return fail("different-ID Opened must cache without suppressing the old terminal close");
    }
    {
        std::lock_guard<std::mutex> lock(relayPayloadMutex);
        if (relayPayloads.size() != 2) {
            return fail("different-ID Opened must not create a relay product payload");
        }
    }
    if (!relaySource.InjectMediaFrameForTest(
            makeAxentFrame(0x1003, 1, 6000, true, 71)) ||
        !relaySource.WaitForConsumedFramesForTest(5, 1000ms) ||
        !waitForActiveSource(relayCoordinator, CastSource::Hid, 1000ms) ||
        !waitForPayloadCount(relayPayloadMutex, relayPayloads, 3, 1000ms)) {
        return fail("different-ID relay first keyframe should reactivate HID");
    }
    {
        std::lock_guard<std::mutex> lock(relayPayloadMutex);
        if (relayPayloads.size() != 3 ||
            relayPayloads.back().stream.key.streamId != 0x1003 ||
            relayPayloads.back().stream.key.generation != 71) {
            return fail("different-ID relay keyframe should deliver the cached new generation");
        }
    }
    if (relaySource.FlowControlState().at("productStopLatched") != false) {
        return fail("different-ID relay first keyframe should clear terminal product gating");
    }

    const auto relayTerminalStart = std::chrono::steady_clock::now();
    if (!relaySource.InjectMediaStreamEventForTest(makeClosedStreamEvent(
            0x1003, 71, axent::MediaKind::Video, axent::MediaCodec::H264)) ||
        !waitForFlowCounter(relaySource,
            "mediaLifecycleTerminalActions",
            2,
            1000ms) ||
        !waitForActiveSource(relayCoordinator, CastSource::None, 1000ms)) {
        return fail("relay mode standalone Closed should terminal-close and release HID");
    }
    if (std::chrono::steady_clock::now() - relayTerminalStart > 1s) {
        return fail("relay mode standalone Closed should terminate within one second");
    }
    const auto relayTerminalFlow = relaySource.FlowControlState();
    if (relayTerminalFlow.at("productStopLatched") != true ||
        relayTerminalFlow.at("productStopReason") != "media-source-closed") {
        return fail("relay mode standalone Closed should arm terminal product gating");
    }
    relaySource.Shutdown();
    if (relaySource.FlowControlState().at("mediaLease") != false) {
        return fail("relay mode shutdown should leave the media lease released");
    }
    return 0;
}
