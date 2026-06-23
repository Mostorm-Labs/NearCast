#include <cassert>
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
    int pinCalls = 0;
    int setNameCalls = 0;
    int keyFrameCalls = 0;
    int stopCalls = 0;

    nearcast::control::ControlPlaneServices services;
    services.getStatus = [&](bool includeSensitive) {
        ++statusCalls;
        return nlohmann::json{
            {"receiver", {{"state", "ready"}}},
            {"pinCode", {{"pinCode", includeSensitive ? nlohmann::json("1234") : nlohmann::json(nullptr)}}},
        };
    };
    services.getPinCodeConfig = [&](bool includeSensitive) {
        ++pinCalls;
        return nlohmann::json{
            {"hasPinCode", true},
            {"pinCode", includeSensitive ? nlohmann::json("1234") : nlohmann::json(nullptr)},
            {"redacted", !includeSensitive},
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
    services.getFlowControlState = [](const nlohmann::json&) {
        return nearcast::control::ControlPlaneResult{
            axtp::ErrorCode::Success,
            {
                {"supported", true},
                {"videoQueueFrames", 1},
            },
        };
    };
    services.requestKeyFrame = [&](const nlohmann::json&) {
        ++keyFrameCalls;
        return nearcast::control::ControlPlaneResult{
            axtp::ErrorCode::Success,
            {
                {"accepted", true},
                {"statusCode", 0},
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

    nearcast::control::RegisterControlPlaneMethods(broker, std::move(services));
    assert(broker.registry().findMethodId("cast.getStatus").value() == nearcast::control::kCastGetStatus);

    auto status = Dispatch(broker, nearcast::control::kCastGetStatus, "cast.getStatus", R"({})");
    assert(status.rpc.statusCode == axtp::ErrorCode::Success);
    assert(Body(status).at("pinCode").at("pinCode").is_null());

    auto sensitiveStatus = Dispatch(
        broker,
        nearcast::control::kCastGetStatus,
        "cast.getStatus",
        R"({"includeSensitive":true})");
    assert(Body(sensitiveStatus).at("pinCode").at("pinCode") == "1234");

    auto pin = Dispatch(
        broker,
        nearcast::control::kCastGetPinCodeConfig,
        "cast.getPinCodeConfig",
        R"({"includeSensitive":true})");
    assert(Body(pin).at("pinCode") == "1234");
    assert(Body(pin).at("redacted") == false);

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

    auto keyFrame = Dispatch(
        broker,
        nearcast::control::kCastRequestKeyFrame,
        "cast.requestKeyFrame",
        R"({})");
    assert(Body(keyFrame).at("accepted") == true);

    auto stop = Dispatch(
        broker,
        nearcast::control::kCastStopSession,
        "cast.stopSession",
        R"({"reason":"test"})");
    assert(Body(stop).at("accepted") == true);

    auto fps = Dispatch(
        broker,
        nearcast::control::kCastSetRenderFps,
        "cast.setRenderFps",
        R"({"fps":10})");
    assert(Body(fps).at("supported") == false);

    assert(statusCalls == 2);
    assert(pinCalls == 1);
    assert(setNameCalls == 2);
    assert(keyFrameCalls == 1);
    assert(stopCalls == 1);
    return 0;
}
