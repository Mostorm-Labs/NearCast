#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

#include <nlohmann/json.hpp>

#include "core/protocol/generated/axtp_ids_generated.h"
#include "core/runtime/broker/basic_broker.hpp"

namespace nearcast::control {

constexpr std::uint32_t kCastGetStatus = 0x7F20;
constexpr std::uint32_t kCastGetPinCodeConfig = 0x7F21;
constexpr std::uint32_t kCastSetAirPlayName = 0x7F22;
constexpr std::uint32_t kCastSubscribeEvents = 0x7F23;
constexpr std::uint32_t kCastGetFlowControlState = 0x7F24;
constexpr std::uint32_t kCastRequestKeyFrame = 0x7F25;
constexpr std::uint32_t kCastStopSession = 0x7F26;
constexpr std::uint32_t kCastSetRenderFps = 0x7F27;
constexpr std::uint32_t kCastSetFlowPolicy = 0x7F28;
constexpr std::uint32_t kCastStatusChanged = 0x7F60;

struct ControlPlaneResult {
    axtp::ErrorCode statusCode = axtp::ErrorCode::Success;
    nlohmann::json body = nlohmann::json::object();
};

struct ControlPlaneServices {
    std::function<nlohmann::json(bool includeSensitive)> getStatus;
    std::function<nlohmann::json(bool includeSensitive)> getPinCodeConfig;
    std::function<ControlPlaneResult(const nlohmann::json& params)> setAirPlayName;
    std::function<ControlPlaneResult(const nlohmann::json& params)> getFlowControlState;
    std::function<ControlPlaneResult(const nlohmann::json& params)> requestKeyFrame;
    std::function<ControlPlaneResult(const nlohmann::json& params)> stopSession;
};

void RegisterControlPlaneMethods(axtp::BasicBroker<>& broker, ControlPlaneServices services);

class ControlPlane final {
public:
    ControlPlane();
    ~ControlPlane();

    ControlPlane(const ControlPlane&) = delete;
    ControlPlane& operator=(const ControlPlane&) = delete;

    HRESULT Start(std::uint16_t port, ControlPlaneServices services);
    void Stop();
    void NotifyStatusChanged();
    std::uint16_t LocalPort() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nearcast::control
