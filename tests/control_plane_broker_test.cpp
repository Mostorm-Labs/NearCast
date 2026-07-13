#include <cassert>
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "control/ControlPlane.h"
#include "control/FlowControlDiagnostics.h"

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
            return candidate.route.protocolId == methodId && candidate.route.name == methodName;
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

} // namespace

int main()
{
    using ControlStatus = nearcast::control::ControlStatus;

    {
        nlohmann::json disabledRaw = {
            {"mediaLifecycleShadowEnabled", false},
            {"mediaLifecycleShadowOpenedEvents", 1},
        };
        nlohmann::json disabledResult = nlohmann::json::object();
        nearcast::control::detail::CopyMediaLifecycleShadowFlowFields(
            disabledRaw,
            disabledResult);
        assert(disabledResult.empty());

        nlohmann::json enabledRaw = nlohmann::json::object();
        std::uint64_t value = 0;
        for (const auto field : nearcast::control::detail::kMediaLifecycleShadowFlowFields) {
            enabledRaw[std::string(field)] = ++value;
        }
        enabledRaw["mediaLifecycleShadowEnabled"] = true;
        enabledRaw["mediaLifecycleShadowFutureCounter"] = 1000;
        enabledRaw["unrelatedInternalField"] = 2000;

        nlohmann::json enabledResult = nlohmann::json::object();
        nearcast::control::detail::CopyMediaLifecycleShadowFlowFields(
            enabledRaw,
            enabledResult);
        assert(enabledResult.size() ==
               nearcast::control::detail::kMediaLifecycleShadowFlowFields.size());
        for (const auto field : nearcast::control::detail::kMediaLifecycleShadowFlowFields) {
            assert(enabledResult.at(field) == enabledRaw.at(field));
        }
        assert(!enabledResult.contains("mediaLifecycleShadowFutureCounter"));
        assert(!enabledResult.contains("unrelatedInternalField"));
    }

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
    assert(nearcast::control::kCastGetStatusRoute.protocolId == 0x1612);
    assert(nearcast::control::kCastSetAudioDelayRoute.protocolId == 0x1613);
    assert(nearcast::control::kCastSubscribeEventsRoute.protocolId == 0x7F23);
    assert(nearcast::control::kCastSubscribeEventsRoute.allowPrivate);
    assert(std::none_of(
        bindings.begin(),
        bindings.end(),
        [](const nearcast::control::ControlPlaneMethodBinding& binding) {
            return binding.route.name == "cast.requestKeyFrame";
        }));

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
