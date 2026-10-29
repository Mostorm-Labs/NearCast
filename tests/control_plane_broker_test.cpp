#include <cassert>
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "control/ControlPlane.h"
#include "axent/host/axent_host.hpp"
#include "axent/core/adapter.hpp"
#include "core/control_operation_internal.hpp"

namespace {

nearcast::control::ControlPlaneResult Dispatch(
    std::vector<nearcast::control::ControlPlaneMethodBinding>& bindings,
    std::uint32_t methodId,
    const char* methodName,
    const char* body)
{
    static std::uint32_t requestId = 12000;
    const auto binding = std::find_if(
        bindings.begin(),
        bindings.end(),
        [methodId, methodName](const nearcast::control::ControlPlaneMethodBinding& candidate) {
            return candidate.route.protocolId.has_value() &&
                *candidate.route.protocolId == methodId && candidate.route.name == methodName;
        });
    assert(binding != bindings.end());
    return binding->handler(axent::control::ControlRequest{
        ++requestId,
        methodName,
        nlohmann::json::parse(body),
    });
}

nlohmann::json Body(const nearcast::control::ControlPlaneResult& result)
{
    return result.body.is_null() ? nlohmann::json::object() : result.body;
}

struct BrokerAdapterState {
    std::vector<axent::AdapterControlRequest> requests;
    std::shared_ptr<axent::ControlOperationSource> pending;
};

class BrokerEndpointAdapter final : public axent::Adapter {
public:
    explicit BrokerEndpointAdapter(std::shared_ptr<BrokerAdapterState> state)
        : state_(std::move(state)) {}
    axent::AdapterMetadata metadata() const override { return {"axtp", "broker-test", true, ""}; }
    std::vector<axent::Capability> capabilities() const override { return {}; }
    std::vector<axent::DeviceSnapshot> discover() override {
        auto make = [](const char* id, const char* endpoint) {
            axent::DeviceSnapshot d;
            d.id = id; d.adapter = "axtp"; d.endpoint_id = endpoint;
            d.endpoint_delivery_mode = axent::EndpointDeliveryMode::NativeRelay;
            d.connection.online = true; return d;
        };
        return {make("device-a", "endpoint/device-a"), make("device-b", "endpoint/device-b")};
    }
    axent::ControlResult call(const std::string&, const std::string&, const nlohmann::json&) override {
        return {axent::ControlStatus::Ok, nlohmann::json::object()};
    }
    axent::ControlOperationPtr call_async(const std::string&, const std::string&, const nlohmann::json&, axent::ControlCallOptions = {}) override {
        return axent::make_completed_control_operation({axent::ControlStatus::Ok, nlohmann::json::object()});
    }
    axent::ControlOperationPtr call_async(const axent::AdapterControlRequest& request, axent::ControlCallOptions = {}) override {
        auto source = std::make_shared<axent::ControlOperationSource>();
        state_->requests.push_back(request);
        if (state_->pending == nullptr) state_->pending = source;
        else source->complete({axent::ControlStatus::Ok, {{"accepted", true}}});
        return source->operation();
    }
    axent::ControlResult start_firmware_update(const std::string&, const std::string&) override {
        return {axent::ControlStatus::Unavailable, nlohmann::json::object()};
    }
private:
    std::shared_ptr<BrokerAdapterState> state_;
};

} // namespace

int main()
{
    using ControlStatus = nearcast::control::ControlStatus;

    int statusCalls = 0;
    int sessionCalls = 0;
    int pinCalls = 0;
    int setNameCalls = 0;
    int stopCalls = 0;
    int setRenderFpsCalls = 0;
    int setVideoStreamParamsCalls = 0;
    int setFlowPolicyCalls = 0;
    int setAudioDelayCalls = 0;
    int setWindowStateCalls = 0;

    nearcast::control::ControlPlaneServices services;
    services.getStatus = [&](const nlohmann::json& params) {
        ++statusCalls;
        const bool includeSensitive = params.value("includeSensitive", false);
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"receiver", {{"role", "receiver"}, {"state", "ready"}, {"receiverPhase", "idle"}}},
                {"pinCode", {{"enabled", true}, {"hasPinCode", true}, {"pinCode", includeSensitive ? nlohmann::json("1234") : nlohmann::json(nullptr)}}},
                {"sampledAt", "2026-06-25T00:00:00Z"},
            },
        };
    };
    services.getSession = [&](const nlohmann::json&) {
        ++sessionCalls;
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"receiverState", "ready"},
                {"receiverPhase", "idle"},
            },
        };
    };
    services.getPinCodeConfig = [&](const nlohmann::json& params) {
        ++pinCalls;
        const bool includeSensitive = params.value("includeSensitive", false);
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"enabled", true},
                {"hasPinCode", true},
                {"pinCode", includeSensitive ? nlohmann::json("1234") : nlohmann::json(nullptr)},
                {"redacted", !includeSensitive},
            },
        };
    };
    services.getAirPlayName = [](const nlohmann::json&) {
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"displayName", "nearcast"},
                {"publishState", "published"},
            },
        };
    };
    services.setAirPlayName = [&](const nlohmann::json& params) {
        ++setNameCalls;
        if (!params.contains("displayName")) {
            throw std::invalid_argument("missing displayName");
        }
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"displayName", params.at("displayName")},
                {"publishState", "republished"},
            },
        };
    };
    services.getAudio = [](const nlohmann::json&) {
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"enabled", true},
                {"muted", true},
                {"effectivePlayback", false},
                {"audioDelayMs", 250},
                {"supportsAudioDelay", true},
                {"defaultAudioDelayMs", 250},
                {"maxAudioDelayMs", 1000},
            },
        };
    };
    services.getFlowControlState = [](const nlohmann::json&) {
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"targetRenderFps", nullptr},
                {"dropMode", "drop-late"},
                {"videoQueueFrames", 1},
                {"lateFrameThresholdMs", nullptr},
                {"overlayEnabled", false},
                {"hidConnected", true},
                {"hidPlugRemovals", 1},
                {"hidPlugArrivals", 1},
                {"hidReadTimeouts", 3},
                {"hidLastDeviceEvent", "open-ok"},
                {"audioDelayMs", 250},
                {"audioDelayBufferedMs", 250},
                {"audioDelayActualMs", 250},
                {"audioDelayQueueCapMs", 1250},
                {"audioDelayBacklogMs", 0},
                {"audioDelayTrimDrops", 0},
            },
        };
    };
    services.stopSession = [&](const nlohmann::json&) {
        ++stopCalls;
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"accepted", true},
                {"reason", "test"},
            },
        };
    };
    services.setRenderFps = [&](const nlohmann::json& params) {
        ++setRenderFpsCalls;
        assert(params.at("fps") == 10);
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"targetRenderFps", params.at("fps")},
                {"dropMode", "drop-late"},
                {"videoQueueFrames", 0},
                {"lateFrameThresholdMs", nullptr},
                {"overlayEnabled", false},
            },
        };
    };
    services.setVideoStreamParams = [&](const nlohmann::json& params) {
        ++setVideoStreamParamsCalls;
        assert(params.at("frameRate") == 15);
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"accepted", true},
                {"state", "pending"},
                {"sessionId", "hid-session-1"},
                {"reconfigureId", "vr-1"},
                {"previousStreamId", 4097},
                {"sourceVideo", {
                    {"sessionId", "hid-session-1"},
                    {"desiredFrameRate", 15},
                    {"state", "closing"},
                    {"phase", "closing"},
                }},
            },
        };
    };
    services.setFlowPolicy = [&](const nlohmann::json& params) {
        ++setFlowPolicyCalls;
        assert(params.at("mode") == "realtime");
        assert(params.at("maxQueueLatencyMs") == 500);
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"mode", params.at("mode")},
                {"targetRenderFps", 0},
                {"dropMode", "drop-late"},
                {"videoQueueFrames", 0},
                {"videoQueueLimitFrames", 16},
                {"maxQueueLatencyMs", params.at("maxQueueLatencyMs")},
                {"lateFrameThresholdMs", nullptr},
                {"overlayEnabled", false},
            },
        };
    };
    services.setAudio = [](const nlohmann::json&) {
        return nearcast::control::ControlPlaneResult{ControlStatus::not_supported(), nlohmann::json::object()};
    };
    services.setAudioDelay = [&](const nlohmann::json& params) {
        ++setAudioDelayCalls;
        assert(params.at("audioDelayMs") == 320);
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"enabled", true},
                {"muted", false},
                {"effectivePlayback", true},
                {"audioDelayMs", params.at("audioDelayMs")},
                {"supportsAudioDelay", true},
                {"defaultAudioDelayMs", 250},
                {"maxAudioDelayMs", 1000},
            },
        };
    };
    services.getWindowState = [](const nlohmann::json&) {
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"hasWindow", true},
                {"visible", true},
                {"mode", "fullscreen"},
                {"fullscreen", true},
                {"alwaysOnTop", false},
            },
        };
    };
    services.setWindowState = [&](const nlohmann::json& params) {
        ++setWindowStateCalls;
        assert(params.at("alwaysOnTop") == true);
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {
                {"accepted", true},
                {"hasWindow", true},
                {"visible", true},
                {"mode", "fullscreen"},
                {"fullscreen", true},
                {"alwaysOnTop", false},
            },
        };
    };
    services.getDevices = [](const nlohmann::json&) {
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(),
            {{"selectedKey", "endpoint/device-a"},
             {"devices", nlohmann::json::array({{{"key", "endpoint/device-a"}}})}}};
    };
    services.selectDevice = [](const nlohmann::json& params) {
        return nearcast::control::ControlPlaneResult{
            params.value("inventoryKey", "") == "endpoint/device-b"
                ? ControlStatus::success() : ControlStatus::not_found(),
            {{"selected", params.value("inventoryKey", "") == "endpoint/device-b"}}};
    };

    auto bindings = nearcast::control::BuildControlPlaneMethodBindings(std::move(services));
    assert(bindings.size() == nearcast::control::kControlPlaneMethodRoutes.size());
    for (std::size_t index = 0; index < bindings.size(); ++index) {
        assert(bindings[index].route.protocolId ==
               nearcast::control::kControlPlaneMethodRoutes[index].protocolId);
        assert(bindings[index].route.name ==
               nearcast::control::kControlPlaneMethodRoutes[index].name);
        assert(bindings[index].route.allowPrivate ==
               nearcast::control::kControlPlaneMethodRoutes[index].allowPrivate);
    }
    assert(*nearcast::control::kCastGetStatusRoute.protocolId == 0x1612);
    assert(*nearcast::control::kCastSetAudioDelayRoute.protocolId == 0x1613);
    assert(*nearcast::control::kCastSetVideoStreamParamsRoute.protocolId == 0x1614);
    assert(*nearcast::control::kCastSubscribeEventsRoute.protocolId == 0x7F23);
    assert(nearcast::control::kCastSubscribeEventsRoute.allowPrivate);
    assert(*nearcast::control::kCastGetDevicesRoute.protocolId == 0x7F24);
    assert(*nearcast::control::kCastSelectDeviceRoute.protocolId == 0x7F25);
    assert(nearcast::control::kCastGetDevicesRoute.allowPrivate);
    assert(nearcast::control::kCastSelectDeviceRoute.allowPrivate);
    assert(std::none_of(
        bindings.begin(),
        bindings.end(),
        [](const nearcast::control::ControlPlaneMethodBinding& binding) {
            return binding.route.name == "cast.requestKeyFrame";
        }));

    // Product cast handlers must retain installation Endpoint routing even
    // when no HID source exists.  A destination equal to the provisioned
    // Endpoint is accepted; every other non-empty destination is rejected.
    nearcast::control::ControlPlaneServices noHidServices;
    noHidServices.installationSourceEndpoint = []() {
        return std::string("installation/source-endpoint");
    };
    int noHidCalls = 0;
    noHidServices.getStatus = [&](const nlohmann::json&) {
        ++noHidCalls;
        return nearcast::control::ControlPlaneResult{
            ControlStatus::success(), nlohmann::json{{"ok", true}}};
    };
    auto noHidBindings =
        nearcast::control::BuildControlPlaneMethodBindings(std::move(noHidServices));
    auto wrongDestination = noHidBindings.front().handler(axent::control::ControlRequest{
        1, "cast.getSession", nlohmann::json::object(), "client/a", "other/destination"});
    assert(wrongDestination.status == ControlStatus::invalid_argument());
    assert(noHidCalls == 0);
    const auto statusBinding = std::find_if(
        noHidBindings.begin(), noHidBindings.end(), [](const auto& binding) {
            return binding.route.name == "cast.getStatus";
        });
    assert(statusBinding != noHidBindings.end());
    const auto correctDestination = statusBinding->handler(axent::control::ControlRequest{
        2, "cast.getStatus", nlohmann::json::object(), "client/a", "installation/source-endpoint"});
    assert(correctDestination.status == ControlStatus::success());
    assert(noHidCalls == 1);
    const auto wrongStatusDestination = statusBinding->handler(axent::control::ControlRequest{
        3, "cast.getStatus", nlohmann::json::object(), "client/a", "other/destination"});
    assert(wrongStatusDestination.status == ControlStatus::invalid_argument());
    assert(noHidCalls == 1);

    auto endpointBindings =
        nearcast::control::BuildControlPlaneEndpointBindings({});
    assert(endpointBindings.size() == 2);
    assert(endpointBindings[0].route.name == "device.getInfo");
    assert(endpointBindings[1].route.name == "video.requestKeyFrame");
    assert(!endpointBindings[0].route.protocolId.has_value());
    assert(!endpointBindings[1].route.protocolId.has_value());

    nearcast::control::ControlPlaneServices endpointServices;
    endpointServices.installationSourceEndpoint = []() {
        return std::string("installation/source");
    };
    endpointServices.selectedEndpoint = []() {
        return std::optional<std::string>("endpoint/mock-primary");
    };
    endpointServices.resolveEndpoint = [](std::string_view endpoint) {
        return endpoint == "endpoint/mock-primary"
            ? std::optional<std::string>(std::string(endpoint))
            : std::nullopt;
    };
    auto brokerState = std::make_shared<BrokerAdapterState>();
    axent::AxentHost host;
    axent::AxentHostOptions brokerOptions;
    brokerOptions.enable_mock_adapter = false;
    brokerOptions.enable_axtp_adapter = true;
    brokerOptions.axtp_adapter_factory = [brokerState](axent::AxtpAdapterConfig) {
        return std::make_unique<BrokerEndpointAdapter>(brokerState);
    };
    assert(host.start(brokerOptions));
    endpointServices.axentHost = [&host]() { return &host; };
    auto realEndpointBindings =
        nearcast::control::BuildControlPlaneEndpointBindings(endpointServices);
    const auto infoBinding = std::find_if(realEndpointBindings.begin(), realEndpointBindings.end(),
        [](const auto& binding) { return binding.route.name == "device.getInfo"; });
    assert(infoBinding != realEndpointBindings.end());
    auto operation = infoBinding->handler(axent::control::ControlRequest{
        7, "device.getInfo", nlohmann::json::object(), "", ""});
    assert(operation != nullptr);
    assert(brokerState->pending != nullptr);
    assert(brokerState->pending->complete({axent::ControlStatus::Ok, {{"deviceId", "device-a"}}}));
    const auto operationResult = operation->wait();
    assert(operationResult.status == axent::ControlStatus::Ok);
    assert(brokerState->requests.size() == 1);
    assert(brokerState->requests.front().device_id == "device-a");
    assert(brokerState->requests.front().source_endpoint_id == "installation/source");
    assert(brokerState->requests.front().destination_endpoint_id == "endpoint/device-a");
    assert(brokerState->requests.front().method == "device.getInfo");
    auto rejected = infoBinding->handler(axent::control::ControlRequest{
        8, "device.getInfo", nlohmann::json::object(), "client/a", "endpoint/unknown"});
    assert(rejected != nullptr);
    assert(rejected->wait().status == axent::ControlStatus::Unavailable);
    host.stop();

    auto status = Dispatch(bindings, nearcast::control::kCastGetStatus, "cast.getStatus", R"({})");
    assert(status.status == ControlStatus::success());
    assert(Body(status).at("pinCode").at("pinCode").is_null());

    auto sensitiveStatus = Dispatch(
        bindings,
        nearcast::control::kCastGetStatus,
        "cast.getStatus",
        R"({"includeSensitive":true})");
    assert(Body(sensitiveStatus).at("pinCode").at("pinCode") == "1234");

    auto session = Dispatch(
        bindings,
        nearcast::control::kCastGetSession,
        "cast.getSession",
        R"({})");
    assert(Body(session).at("receiverPhase") == "idle");

    auto pin = Dispatch(
        bindings,
        nearcast::control::kCastGetPinCodeConfig,
        "cast.getPinCodeConfig",
        R"({"includeSensitive":true})");
    assert(Body(pin).at("pinCode") == "1234");
    assert(Body(pin).at("redacted") == false);

    auto name = Dispatch(
        bindings,
        nearcast::control::kCastGetAirPlayName,
        "cast.getAirPlayName",
        R"({})");
    assert(Body(name).at("publishState") == "published");

    auto rename = Dispatch(
        bindings,
        nearcast::control::kCastSetAirPlayName,
        "cast.setAirPlayName",
        R"({"displayName":"NearCast Room","apply":"immediate"})");
    assert(rename.status == ControlStatus::success());
    assert(Body(rename).at("publishState") == "republished");

    auto badRename = Dispatch(
        bindings,
        nearcast::control::kCastSetAirPlayName,
        "cast.setAirPlayName",
        R"({})");
    assert(badRename.status == ControlStatus::invalid_argument());

    auto flow = Dispatch(
        bindings,
        nearcast::control::kCastGetFlowControlState,
        "cast.getFlowControlState",
        R"({})");
    assert(Body(flow).at("videoQueueFrames") == 1);
    assert(Body(flow).at("hidConnected") == true);
    assert(Body(flow).at("hidPlugRemovals") == 1);
    assert(Body(flow).at("hidPlugArrivals") == 1);
    assert(Body(flow).at("hidReadTimeouts") == 3);
    assert(Body(flow).at("hidLastDeviceEvent") == "open-ok");
    assert(Body(flow).at("audioDelayMs") == 250);
    assert(Body(flow).at("audioDelayBufferedMs") == 250);
    assert(Body(flow).at("audioDelayActualMs") == 250);
    assert(Body(flow).at("audioDelayQueueCapMs") == 1250);
    assert(Body(flow).at("audioDelayBacklogMs") == 0);
    assert(Body(flow).at("audioDelayTrimDrops") == 0);

    auto stop = Dispatch(
        bindings,
        nearcast::control::kCastStopSession,
        "cast.stopSession",
        R"({"reason":"test"})");
    assert(Body(stop).at("accepted") == true);

    auto setAudio = Dispatch(
        bindings,
        nearcast::control::kCastSetAudio,
        "cast.setAudio",
        R"({"enabled":true})");
    assert(setAudio.status == ControlStatus::not_supported());

    auto setAudioDelay = Dispatch(
        bindings,
        nearcast::control::kCastSetAudioDelay,
        "cast.setAudioDelay",
        R"({"audioDelayMs":320})");
    assert(setAudioDelay.status == ControlStatus::success());
    assert(Body(setAudioDelay).at("audioDelayMs") == 320);
    assert(Body(setAudioDelay).at("supportsAudioDelay") == true);

    auto windowState = Dispatch(
        bindings,
        nearcast::control::kCastGetWindowState,
        "cast.getWindowState",
        R"({})");
    assert(windowState.status == ControlStatus::success());
    assert(Body(windowState).at("hasWindow") == true);

    auto raiseWindow = Dispatch(
        bindings,
        nearcast::control::kCastSetWindowState,
        "cast.setWindowState",
        R"({"alwaysOnTop":true})");
    assert(raiseWindow.status == ControlStatus::success());
    assert(Body(raiseWindow).at("hasWindow") == true);
    assert(Body(raiseWindow).at("alwaysOnTop") == false);

    auto subscribe = Dispatch(
        bindings,
        nearcast::control::kCastSubscribeEvents,
        "cast.subscribeEvents",
        R"({})");
    const auto events = Body(subscribe).at("events");
    assert(std::find(events.begin(), events.end(), "cast.sessionStarted") != events.end());
    assert(std::find(events.begin(), events.end(), "cast.statusChanged") == events.end());

    auto fps = Dispatch(
        bindings,
        nearcast::control::kCastSetRenderFps,
        "cast.setRenderFps",
        R"({"fps":10})");
    assert(fps.status == ControlStatus::success());
    assert(Body(fps).at("targetRenderFps") == 10);

    auto flowPolicy = Dispatch(
        bindings,
        nearcast::control::kCastSetFlowPolicy,
        "cast.setFlowPolicy",
        R"({"mode":"realtime","maxQueueLatencyMs":500})");
    assert(flowPolicy.status == ControlStatus::success());
    assert(Body(flowPolicy).at("mode") == "realtime");
    assert(Body(flowPolicy).at("maxQueueLatencyMs") == 500);

    auto videoParams = Dispatch(
        bindings,
        nearcast::control::kCastSetVideoStreamParams,
        "cast.setVideoStreamParams",
        R"({"frameRate":15})");
    assert(videoParams.status == ControlStatus::success());
    assert(Body(videoParams).at("accepted") == true);
    assert(Body(videoParams).at("state") == "pending");
    assert(Body(videoParams).at("reconfigureId") == "vr-1");
    assert(Body(videoParams).at("sourceVideo").at("desiredFrameRate") == 15);

    const auto devices = Dispatch(bindings, nearcast::control::kCastGetDevices,
                                   "cast.getDevices", R"({})");
    assert(devices.status == ControlStatus::success());
    assert(Body(devices).at("selectedKey") == "endpoint/device-a");
    const auto selected = Dispatch(bindings, nearcast::control::kCastSelectDevice,
                                   "cast.selectDevice", R"({"inventoryKey":"endpoint/device-b"})");
    assert(selected.status == ControlStatus::success());
    assert(Body(selected).at("selected") == true);

    assert(statusCalls == 2);
    assert(sessionCalls == 1);
    assert(pinCalls == 1);
    assert(setNameCalls == 2);
    assert(stopCalls == 1);
    assert(setRenderFpsCalls == 1);
    assert(setVideoStreamParamsCalls == 1);
    assert(setFlowPolicyCalls == 1);
    assert(setAudioDelayCalls == 1);
    assert(setWindowStateCalls == 1);
    return 0;
}
