#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "axent/control/control_contract.hpp"

namespace axent { class AxentHost; }

namespace nearcast::control {
struct UnifiedControlEvent;

struct ControlRouteDefinition {
    std::optional<std::uint32_t> protocolId;
    std::string_view name;
    bool allowPrivate = false;
};

inline constexpr ControlRouteDefinition kCastGetSessionRoute{0x1601, "cast.getSession"};
inline constexpr ControlRouteDefinition kCastStopSessionRoute{0x1602, "cast.stopSession"};
inline constexpr ControlRouteDefinition kCastGetAirPlayNameRoute{0x1603, "cast.getAirPlayName"};
inline constexpr ControlRouteDefinition kCastSetAirPlayNameRoute{0x1604, "cast.setAirPlayName"};
inline constexpr ControlRouteDefinition kCastGetAudioRoute{0x1605, "cast.getAudio"};
inline constexpr ControlRouteDefinition kCastSetAudioRoute{0x1606, "cast.setAudio"};
inline constexpr ControlRouteDefinition kCastSetMutedRoute{0x1607, "cast.setMuted"};
inline constexpr ControlRouteDefinition kCastGetPinCodeConfigRoute{0x1608, "cast.getPinCodeConfig"};
inline constexpr ControlRouteDefinition kCastSetPinCodeConfigRoute{0x1609, "cast.setPinCodeConfig"};
inline constexpr ControlRouteDefinition kCastSetPinCodeRoute{0x160A, "cast.setPinCode"};
inline constexpr ControlRouteDefinition kCastGetWindowStateRoute{0x160B, "cast.getWindowState"};
inline constexpr ControlRouteDefinition kCastSetWindowStateRoute{0x160C, "cast.setWindowState"};
inline constexpr ControlRouteDefinition kCastGetBackendStatusRoute{0x160D, "cast.getBackendStatus"};
inline constexpr ControlRouteDefinition kCastRestartBackendRoute{0x160E, "cast.restartBackend"};
inline constexpr ControlRouteDefinition kCastGetFlowControlStateRoute{0x160F, "cast.getFlowControlState"};
inline constexpr ControlRouteDefinition kCastSetRenderFpsRoute{0x1610, "cast.setRenderFps"};
inline constexpr ControlRouteDefinition kCastSetFlowPolicyRoute{0x1611, "cast.setFlowPolicy"};
inline constexpr ControlRouteDefinition kCastGetStatusRoute{0x1612, "cast.getStatus"};
inline constexpr ControlRouteDefinition kCastSetAudioDelayRoute{0x1613, "cast.setAudioDelay"};
inline constexpr ControlRouteDefinition kCastSetVideoStreamParamsRoute{0x1614, "cast.setVideoStreamParams"};
inline constexpr ControlRouteDefinition kCastSubscribeEventsRoute{0x7F23, "cast.subscribeEvents", true};
inline constexpr ControlRouteDefinition kCastGetDevicesRoute{0x7F24, "cast.getDevices", true};
inline constexpr ControlRouteDefinition kCastSelectDeviceRoute{0x7F25, "cast.selectDevice", true};
inline constexpr ControlRouteDefinition kCastGetReceiverSettingsRoute{std::nullopt, "cast.getReceiverSettings"};
inline constexpr ControlRouteDefinition kCastSetReceiverSettingsRoute{std::nullopt, "cast.setReceiverSettings"};
inline constexpr ControlRouteDefinition kCastRestoreReceiverSettingsRoute{std::nullopt, "cast.restoreReceiverSettings"};

inline constexpr ControlRouteDefinition kDeviceGetInfoRoute{std::nullopt, "device.getInfo"};
inline constexpr ControlRouteDefinition kVideoRequestKeyFrameRoute{std::nullopt, "video.requestKeyFrame"};

// IDs are resolved through the Axent generated-contract adapter.
inline constexpr std::array<ControlRouteDefinition,17> kUnifiedControlMethodRoutes={{{std::nullopt,"cast.getControlCapabilities"},
    {std::nullopt,"cast.stopPresentation"},{std::nullopt,"cast.setSessionAudioEnabled"},
    {std::nullopt,"cast.getControlOperation"},{std::nullopt,"cast.setPresentationSettings"},
    {std::nullopt,"cast.getWebCastBackendState"},{std::nullopt,"cast.setPresentationFocus"},
    {std::nullopt,"cast.getTouchbackState"},{std::nullopt,"cast.setTouchbackEnabled"},
    {std::nullopt,"cast.setTouchbackResolutionPreference"},
    {std::nullopt,"cast.getInputMode"},{std::nullopt,"cast.setInputMode"},
    {std::nullopt,"cast.getTouchbackMaster"},{std::nullopt,"cast.setTouchbackMaster"},
    kCastGetReceiverSettingsRoute,kCastSetReceiverSettingsRoute,kCastRestoreReceiverSettingsRoute}};

inline constexpr std::array<ControlRouteDefinition, 23> kControlPlaneMethodRoutes = {
    kCastGetSessionRoute,
    kCastStopSessionRoute,
    kCastGetAirPlayNameRoute,
    kCastSetAirPlayNameRoute,
    kCastGetAudioRoute,
    kCastSetAudioRoute,
    kCastSetMutedRoute,
    kCastGetPinCodeConfigRoute,
    kCastSetPinCodeConfigRoute,
    kCastSetPinCodeRoute,
    kCastGetWindowStateRoute,
    kCastSetWindowStateRoute,
    kCastGetBackendStatusRoute,
    kCastRestartBackendRoute,
    kCastGetFlowControlStateRoute,
    kCastSetRenderFpsRoute,
    kCastSetFlowPolicyRoute,
    kCastGetStatusRoute,
    kCastSetAudioDelayRoute,
    kCastSetVideoStreamParamsRoute,
    kCastSubscribeEventsRoute,
    kCastGetDevicesRoute,
    kCastSelectDeviceRoute,
};

inline constexpr ControlRouteDefinition kCastSessionIncomingRoute{0x1601, "cast.sessionIncoming"};
inline constexpr ControlRouteDefinition kCastSessionStateChangedRoute{0x1602, "cast.sessionStateChanged"};
inline constexpr ControlRouteDefinition kCastSessionStartedRoute{0x1603, "cast.sessionStarted"};
inline constexpr ControlRouteDefinition kCastSessionStoppedRoute{0x1604, "cast.sessionStopped"};
inline constexpr ControlRouteDefinition kCastSessionFailedRoute{0x1605, "cast.sessionFailed"};
inline constexpr ControlRouteDefinition kCastAudioChangedRoute{0x1606, "cast.audioChanged"};
inline constexpr ControlRouteDefinition kCastPinCodeChangedRoute{0x1607, "cast.pinCodeChanged"};
inline constexpr ControlRouteDefinition kCastPinCodeRequiredRoute{0x1608, "cast.pinCodeRequired"};
inline constexpr ControlRouteDefinition kCastPinCodeAuthFailedRoute{0x1609, "cast.pinCodeAuthFailed"};
inline constexpr ControlRouteDefinition kCastWindowChangedRoute{0x160A, "cast.windowChanged"};
inline constexpr ControlRouteDefinition kCastBackendChangedRoute{0x160B, "cast.backendChanged"};
inline constexpr ControlRouteDefinition kCastFlowControlChangedRoute{0x160C, "cast.flowControlChanged"};

inline constexpr std::array<ControlRouteDefinition, 12> kControlPlaneEventRoutes = {
    kCastSessionIncomingRoute,
    kCastSessionStateChangedRoute,
    kCastSessionStartedRoute,
    kCastSessionStoppedRoute,
    kCastSessionFailedRoute,
    kCastAudioChangedRoute,
    kCastPinCodeChangedRoute,
    kCastPinCodeRequiredRoute,
    kCastPinCodeAuthFailedRoute,
    kCastWindowChangedRoute,
    kCastBackendChangedRoute,
    kCastFlowControlChangedRoute,
};

inline constexpr std::uint32_t kCastGetSession = *kCastGetSessionRoute.protocolId;
inline constexpr std::uint32_t kCastStopSession = *kCastStopSessionRoute.protocolId;
inline constexpr std::uint32_t kCastGetAirPlayName = *kCastGetAirPlayNameRoute.protocolId;
inline constexpr std::uint32_t kCastSetAirPlayName = *kCastSetAirPlayNameRoute.protocolId;
inline constexpr std::uint32_t kCastGetAudio = *kCastGetAudioRoute.protocolId;
inline constexpr std::uint32_t kCastSetAudio = *kCastSetAudioRoute.protocolId;
inline constexpr std::uint32_t kCastSetMuted = *kCastSetMutedRoute.protocolId;
inline constexpr std::uint32_t kCastSetAudioDelay = *kCastSetAudioDelayRoute.protocolId;
inline constexpr std::uint32_t kCastSetVideoStreamParams = *kCastSetVideoStreamParamsRoute.protocolId;
inline constexpr std::uint32_t kCastGetPinCodeConfig = *kCastGetPinCodeConfigRoute.protocolId;
inline constexpr std::uint32_t kCastSetPinCodeConfig = *kCastSetPinCodeConfigRoute.protocolId;
inline constexpr std::uint32_t kCastSetPinCode = *kCastSetPinCodeRoute.protocolId;
inline constexpr std::uint32_t kCastGetWindowState = *kCastGetWindowStateRoute.protocolId;
inline constexpr std::uint32_t kCastSetWindowState = *kCastSetWindowStateRoute.protocolId;
inline constexpr std::uint32_t kCastGetBackendStatus = *kCastGetBackendStatusRoute.protocolId;
inline constexpr std::uint32_t kCastRestartBackend = *kCastRestartBackendRoute.protocolId;
inline constexpr std::uint32_t kCastGetFlowControlState = *kCastGetFlowControlStateRoute.protocolId;
inline constexpr std::uint32_t kCastSetRenderFps = *kCastSetRenderFpsRoute.protocolId;
inline constexpr std::uint32_t kCastSetFlowPolicy = *kCastSetFlowPolicyRoute.protocolId;
inline constexpr std::uint32_t kCastGetStatus = *kCastGetStatusRoute.protocolId;
inline constexpr std::uint32_t kCastSubscribeEvents = *kCastSubscribeEventsRoute.protocolId;
inline constexpr std::uint32_t kCastGetDevices = *kCastGetDevicesRoute.protocolId;
inline constexpr std::uint32_t kCastSelectDevice = *kCastSelectDeviceRoute.protocolId;

inline constexpr std::uint32_t kCastSessionIncoming = *kCastSessionIncomingRoute.protocolId;
inline constexpr std::uint32_t kCastSessionStateChanged = *kCastSessionStateChangedRoute.protocolId;
inline constexpr std::uint32_t kCastSessionStarted = *kCastSessionStartedRoute.protocolId;
inline constexpr std::uint32_t kCastSessionStopped = *kCastSessionStoppedRoute.protocolId;
inline constexpr std::uint32_t kCastSessionFailed = *kCastSessionFailedRoute.protocolId;
inline constexpr std::uint32_t kCastAudioChanged = *kCastAudioChangedRoute.protocolId;
inline constexpr std::uint32_t kCastPinCodeChanged = *kCastPinCodeChangedRoute.protocolId;
inline constexpr std::uint32_t kCastPinCodeRequired = *kCastPinCodeRequiredRoute.protocolId;
inline constexpr std::uint32_t kCastPinCodeAuthFailed = *kCastPinCodeAuthFailedRoute.protocolId;
inline constexpr std::uint32_t kCastWindowChanged = *kCastWindowChangedRoute.protocolId;
inline constexpr std::uint32_t kCastBackendChanged = *kCastBackendChangedRoute.protocolId;
inline constexpr std::uint32_t kCastFlowControlChanged = *kCastFlowControlChangedRoute.protocolId;

using ControlStatus = axent::control::ControlStatus;
using ControlPlaneResult = axent::control::ControlResult;

struct ControlPlaneServices {
    // Product-owned AXTP bridge. These callbacks deliberately expose only
    // Axent public types and remain valid while ControlPlane is running.
    std::function<std::string()> installationSourceEndpoint;
    std::function<std::optional<std::string>(std::string_view)> resolveEndpoint;
    std::function<axent::AxentHost*()> axentHost;
    std::function<std::optional<std::string>()> selectedEndpoint;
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
    std::function<ControlPlaneResult(const nlohmann::json& params)> setVideoStreamParams;
    std::function<ControlPlaneResult(const nlohmann::json& params)> setFlowPolicy;
    std::function<ControlPlaneResult(const nlohmann::json& params)> getStatus;
    std::function<ControlPlaneResult(const nlohmann::json& params)> getDevices;
    std::function<ControlPlaneResult(const nlohmann::json& params)> selectDevice;
    std::function<ControlPlaneResult(const std::string& method,const nlohmann::json& params)> unifiedControl;
    std::function<ControlPlaneResult(const nlohmann::json& params)> getLocalDeviceInfo;
    // Unified publishes independently scoped credential events on its owner lane.
    bool ownsPinCodeEvents = false;
};

struct ControlPlaneMethodBinding {
    ControlRouteDefinition route;
    axent::control::ControlHandler handler;
};

std::vector<ControlPlaneMethodBinding> BuildControlPlaneMethodBindings(ControlPlaneServices services);

struct ControlPlaneEndpointBinding {
    ControlRouteDefinition route;
    axent::control::EndpointControlHandler handler;
};

std::vector<ControlPlaneEndpointBinding> BuildControlPlaneEndpointBindings(
    ControlPlaneServices services);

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
    bool PublishUnifiedEvents(std::vector<UnifiedControlEvent> events);
    std::uint16_t LocalPort() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nearcast::control
