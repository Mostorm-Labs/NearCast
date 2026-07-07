#include <cassert>
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

#include "control/ControlPlane.h"

namespace {

axtp::Bytes BytesFromString(const std::string& text)
{
    return axtp::Bytes(text.begin(), text.end());
}

axtp::BrokerResult Dispatch(
    axtp::BasicBroker<>& broker,
    std::uint32_t methodId,
    const char* methodName,
    const char* body)
{
    static std::uint32_t requestId = 12000;

    axtp::BrokerTask task;
    task.type = axtp::BrokerTaskType::RpcRequest;
    task.rpc.encoding = axtp::RpcEncoding::Json;
    task.rpc.op = axtp::RpcOp::Request;
    task.rpc.requestId = ++requestId;
    task.rpc.methodOrEventId = methodId;
    task.rpc.bodyEncoding = axtp::RpcBodyEncoding::None;
    task.rpc.meta.sourceProtocol = axtp::SourceProtocol::JsonRpc;
    task.rpc.meta.jsonSid = "control-test";
    task.rpc.meta.jsonMethodOrEventName = methodName;
    task.rpc.body = BytesFromString(body);

    broker.submit(std::move(task));
    broker.poll(4);

    auto result = broker.pollResult();
    assert(result.has_value());
    return std::move(*result);
}

nlohmann::json Body(const axtp::BrokerResult& result)
{
    if (result.rpc.body.empty()) {
        return nlohmann::json::object();
    }
    return nlohmann::json::parse(std::string(result.rpc.body.begin(), result.rpc.body.end()));
}

} // namespace

int main()
{
    axtp::BasicBroker<> broker;

    int statusCalls = 0;
    int sessionCalls = 0;
    int pinCalls = 0;
    int setNameCalls = 0;
    int stopCalls = 0;
    int setRenderFpsCalls = 0;
    int setFlowPolicyCalls = 0;
    int setAudioDelayCalls = 0;
    int setWindowStateCalls = 0;

    nearcast::control::ControlPlaneServices services;
    services.getStatus = [&](const nlohmann::json& params) {
        ++statusCalls;
        const bool includeSensitive = params.value("includeSensitive", false);
        return nearcast::control::ControlPlaneResult{
            axtp::ErrorCode::Success,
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
            axtp::ErrorCode::Success,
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
            axtp::ErrorCode::Success,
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
            axtp::ErrorCode::Success,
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
            axtp::ErrorCode::Success,
            {
                {"displayName", params.at("displayName")},
                {"publishState", "republished"},
            },
        };
    };
    services.getAudio = [](const nlohmann::json&) {
        return nearcast::control::ControlPlaneResult{
            axtp::ErrorCode::Success,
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
            axtp::ErrorCode::Success,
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
            axtp::ErrorCode::Success,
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
            axtp::ErrorCode::Success,
            {
                {"targetRenderFps", params.at("fps")},
                {"dropMode", "drop-late"},
                {"videoQueueFrames", 0},
                {"lateFrameThresholdMs", nullptr},
                {"overlayEnabled", false},
            },
        };
    };
    services.setFlowPolicy = [&](const nlohmann::json& params) {
        ++setFlowPolicyCalls;
        assert(params.at("mode") == "realtime");
        assert(params.at("maxQueueLatencyMs") == 500);
        return nearcast::control::ControlPlaneResult{
            axtp::ErrorCode::Success,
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
        return nearcast::control::ControlPlaneResult{axtp::ErrorCode::NotSupported, nlohmann::json::object()};
    };
    services.setAudioDelay = [&](const nlohmann::json& params) {
        ++setAudioDelayCalls;
        assert(params.at("audioDelayMs") == 320);
        return nearcast::control::ControlPlaneResult{
            axtp::ErrorCode::Success,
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
            axtp::ErrorCode::Success,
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
            axtp::ErrorCode::Success,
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

    nearcast::control::RegisterControlPlaneMethods(broker, std::move(services));
    assert(broker.registry().findMethodId("cast.getStatus").value() == nearcast::control::kCastGetStatus);
    assert(broker.registry().findMethodId("cast.getStatus").value() == 0x1612);
    assert(broker.registry().findMethodId("cast.setAudioDelay").value() == nearcast::control::kCastSetAudioDelay);
    assert(broker.registry().findMethodId("cast.setAudioDelay").value() == 0x1613);
    assert(!broker.registry().findMethodId("cast.requestKeyFrame").has_value());

    auto status = Dispatch(broker, nearcast::control::kCastGetStatus, "cast.getStatus", R"({})");
    assert(status.rpc.statusCode == axtp::ErrorCode::Success);
    assert(Body(status).at("pinCode").at("pinCode").is_null());

    auto sensitiveStatus = Dispatch(
        broker,
        nearcast::control::kCastGetStatus,
        "cast.getStatus",
        R"({"includeSensitive":true})");
    assert(Body(sensitiveStatus).at("pinCode").at("pinCode") == "1234");

    auto session = Dispatch(
        broker,
        nearcast::control::kCastGetSession,
        "cast.getSession",
        R"({})");
    assert(Body(session).at("receiverPhase") == "idle");

    auto pin = Dispatch(
        broker,
        nearcast::control::kCastGetPinCodeConfig,
        "cast.getPinCodeConfig",
        R"({"includeSensitive":true})");
    assert(Body(pin).at("pinCode") == "1234");
    assert(Body(pin).at("redacted") == false);

    auto name = Dispatch(
        broker,
        nearcast::control::kCastGetAirPlayName,
        "cast.getAirPlayName",
        R"({})");
    assert(Body(name).at("publishState") == "published");

    auto rename = Dispatch(
        broker,
        nearcast::control::kCastSetAirPlayName,
        "cast.setAirPlayName",
        R"({"displayName":"NearCast Room","apply":"immediate"})");
    assert(rename.rpc.statusCode == axtp::ErrorCode::Success);
    assert(Body(rename).at("publishState") == "republished");

    auto badRename = Dispatch(
        broker,
        nearcast::control::kCastSetAirPlayName,
        "cast.setAirPlayName",
        R"({})");
    assert(badRename.rpc.statusCode == axtp::ErrorCode::InvalidArgument);

    auto flow = Dispatch(
        broker,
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
        broker,
        nearcast::control::kCastStopSession,
        "cast.stopSession",
        R"({"reason":"test"})");
    assert(Body(stop).at("accepted") == true);

    auto setAudio = Dispatch(
        broker,
        nearcast::control::kCastSetAudio,
        "cast.setAudio",
        R"({"enabled":true})");
    assert(setAudio.rpc.statusCode == axtp::ErrorCode::NotSupported);

    auto setAudioDelay = Dispatch(
        broker,
        nearcast::control::kCastSetAudioDelay,
        "cast.setAudioDelay",
        R"({"audioDelayMs":320})");
    assert(setAudioDelay.rpc.statusCode == axtp::ErrorCode::Success);
    assert(Body(setAudioDelay).at("audioDelayMs") == 320);
    assert(Body(setAudioDelay).at("supportsAudioDelay") == true);

    auto windowState = Dispatch(
        broker,
        nearcast::control::kCastGetWindowState,
        "cast.getWindowState",
        R"({})");
    assert(windowState.rpc.statusCode == axtp::ErrorCode::Success);
    assert(Body(windowState).at("hasWindow") == true);

    auto raiseWindow = Dispatch(
        broker,
        nearcast::control::kCastSetWindowState,
        "cast.setWindowState",
        R"({"alwaysOnTop":true})");
    assert(raiseWindow.rpc.statusCode == axtp::ErrorCode::Success);
    assert(Body(raiseWindow).at("hasWindow") == true);
    assert(Body(raiseWindow).at("alwaysOnTop") == false);

    auto subscribe = Dispatch(
        broker,
        nearcast::control::kCastSubscribeEvents,
        "cast.subscribeEvents",
        R"({})");
    const auto events = Body(subscribe).at("events");
    assert(std::find(events.begin(), events.end(), "cast.sessionStarted") != events.end());
    assert(std::find(events.begin(), events.end(), "cast.statusChanged") == events.end());

    auto fps = Dispatch(
        broker,
        nearcast::control::kCastSetRenderFps,
        "cast.setRenderFps",
        R"({"fps":10})");
    assert(fps.rpc.statusCode == axtp::ErrorCode::Success);
    assert(Body(fps).at("targetRenderFps") == 10);

    auto flowPolicy = Dispatch(
        broker,
        nearcast::control::kCastSetFlowPolicy,
        "cast.setFlowPolicy",
        R"({"mode":"realtime","maxQueueLatencyMs":500})");
    assert(flowPolicy.rpc.statusCode == axtp::ErrorCode::Success);
    assert(Body(flowPolicy).at("mode") == "realtime");
    assert(Body(flowPolicy).at("maxQueueLatencyMs") == 500);

    assert(statusCalls == 2);
    assert(sessionCalls == 1);
    assert(pinCalls == 1);
    assert(setNameCalls == 2);
    assert(stopCalls == 1);
    assert(setRenderFpsCalls == 1);
    assert(setFlowPolicyCalls == 1);
    assert(setAudioDelayCalls == 1);
    assert(setWindowStateCalls == 1);
    return 0;
}
