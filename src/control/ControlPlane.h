#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include <nlohmann/json.hpp>

#include "core/protocol/generated/axtp_ids_generated.h"
#include "core/runtime/broker/basic_broker.hpp"

namespace nearcast::control {

constexpr std::uint32_t kCastGetSession = static_cast<std::uint32_t>(axtp::MethodId::CastGetSession);
constexpr std::uint32_t kCastStopSession = static_cast<std::uint32_t>(axtp::MethodId::CastStopSession);
constexpr std::uint32_t kCastGetAirPlayName = static_cast<std::uint32_t>(axtp::MethodId::CastGetAirPlayName);
constexpr std::uint32_t kCastSetAirPlayName = static_cast<std::uint32_t>(axtp::MethodId::CastSetAirPlayName);
constexpr std::uint32_t kCastGetAudio = static_cast<std::uint32_t>(axtp::MethodId::CastGetAudio);
constexpr std::uint32_t kCastSetAudio = static_cast<std::uint32_t>(axtp::MethodId::CastSetAudio);
constexpr std::uint32_t kCastSetMuted = static_cast<std::uint32_t>(axtp::MethodId::CastSetMuted);
constexpr std::uint32_t kCastSetAudioDelay = static_cast<std::uint32_t>(axtp::MethodId::CastSetAudioDelay);
constexpr std::uint32_t kCastGetPinCodeConfig = static_cast<std::uint32_t>(axtp::MethodId::CastGetPinCodeConfig);
constexpr std::uint32_t kCastSetPinCodeConfig = static_cast<std::uint32_t>(axtp::MethodId::CastSetPinCodeConfig);
constexpr std::uint32_t kCastSetPinCode = static_cast<std::uint32_t>(axtp::MethodId::CastSetPinCode);
constexpr std::uint32_t kCastGetWindowState = static_cast<std::uint32_t>(axtp::MethodId::CastGetWindowState);
constexpr std::uint32_t kCastSetWindowState = static_cast<std::uint32_t>(axtp::MethodId::CastSetWindowState);
constexpr std::uint32_t kCastGetBackendStatus = static_cast<std::uint32_t>(axtp::MethodId::CastGetBackendStatus);
constexpr std::uint32_t kCastRestartBackend = static_cast<std::uint32_t>(axtp::MethodId::CastRestartBackend);
constexpr std::uint32_t kCastGetFlowControlState = static_cast<std::uint32_t>(axtp::MethodId::CastGetFlowControlState);
constexpr std::uint32_t kCastSetRenderFps = static_cast<std::uint32_t>(axtp::MethodId::CastSetRenderFps);
constexpr std::uint32_t kCastSetFlowPolicy = static_cast<std::uint32_t>(axtp::MethodId::CastSetFlowPolicy);
constexpr std::uint32_t kCastGetStatus = static_cast<std::uint32_t>(axtp::MethodId::CastGetStatus);

constexpr std::uint32_t kCastSubscribeEvents = 0x7F23;

constexpr std::uint32_t kCastSessionIncoming = static_cast<std::uint32_t>(axtp::EventId::CastSessionIncoming);
constexpr std::uint32_t kCastSessionStateChanged = static_cast<std::uint32_t>(axtp::EventId::CastSessionStateChanged);
constexpr std::uint32_t kCastSessionStarted = static_cast<std::uint32_t>(axtp::EventId::CastSessionStarted);
constexpr std::uint32_t kCastSessionStopped = static_cast<std::uint32_t>(axtp::EventId::CastSessionStopped);
constexpr std::uint32_t kCastSessionFailed = static_cast<std::uint32_t>(axtp::EventId::CastSessionFailed);
constexpr std::uint32_t kCastAudioChanged = static_cast<std::uint32_t>(axtp::EventId::CastAudioChanged);
constexpr std::uint32_t kCastPinCodeChanged = static_cast<std::uint32_t>(axtp::EventId::CastPinCodeChanged);
constexpr std::uint32_t kCastPinCodeRequired = static_cast<std::uint32_t>(axtp::EventId::CastPinCodeRequired);
constexpr std::uint32_t kCastPinCodeAuthFailed = static_cast<std::uint32_t>(axtp::EventId::CastPinCodeAuthFailed);
constexpr std::uint32_t kCastWindowChanged = static_cast<std::uint32_t>(axtp::EventId::CastWindowChanged);
constexpr std::uint32_t kCastBackendChanged = static_cast<std::uint32_t>(axtp::EventId::CastBackendChanged);
constexpr std::uint32_t kCastFlowControlChanged = static_cast<std::uint32_t>(axtp::EventId::CastFlowControlChanged);

struct ControlPlaneResult {
    axtp::ErrorCode statusCode = axtp::ErrorCode::Success;
    nlohmann::json body = nlohmann::json::object();
};

struct ControlPlaneServices {
    std::function<ControlPlaneResult(const nlohmann::json& params)> getSession;
    std::function<ControlPlaneResult(const nlohmann::json& params)> stopSession;
    std::function<ControlPlaneResult(const nlohmann::json& params)> getAirPlayName;
    std::function<ControlPlaneResult(const nlohmann::json& params)> setAirPlayName;
    std::function<ControlPlaneResult(const nlohmann::json& params)> getAudio;
    std::function<ControlPlaneResult(const nlohmann::json& params)> setAudio;
    std::function<ControlPlaneResult(const nlohmann::json& params)> setMuted;
    std::function<ControlPlaneResult(const nlohmann::json& params)> setAudioDelay;
    std::function<ControlPlaneResult(const nlohmann::json& params)> getPinCodeConfig;
    std::function<ControlPlaneResult(const nlohmann::json& params)> setPinCodeConfig;
    std::function<ControlPlaneResult(const nlohmann::json& params)> setPinCode;
    std::function<ControlPlaneResult(const nlohmann::json& params)> getWindowState;
    std::function<ControlPlaneResult(const nlohmann::json& params)> setWindowState;
    std::function<ControlPlaneResult(const nlohmann::json& params)> getBackendStatus;
    std::function<ControlPlaneResult(const nlohmann::json& params)> restartBackend;
    std::function<ControlPlaneResult(const nlohmann::json& params)> getFlowControlState;
    std::function<ControlPlaneResult(const nlohmann::json& params)> setRenderFps;
    std::function<ControlPlaneResult(const nlohmann::json& params)> setFlowPolicy;
    std::function<ControlPlaneResult(const nlohmann::json& params)> getStatus;
};

void RegisterControlPlaneMethods(axtp::BasicBroker<>& broker, ControlPlaneServices services);

class ControlPlane final {
public:
    ControlPlane();
    ~ControlPlane();

    ControlPlane(const ControlPlane&) = delete;
    ControlPlane& operator=(const ControlPlane&) = delete;

    HRESULT Start(std::uint16_t port, std::string bindAddress, ControlPlaneServices services);
    void Stop();
    void NotifyStatusChanged();
    void QueueEvent(std::uint32_t eventId, nlohmann::json data);
    std::uint16_t LocalPort() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nearcast::control
