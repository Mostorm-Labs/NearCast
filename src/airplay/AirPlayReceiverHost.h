#pragma once

#include <windows.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include <nlohmann/json.hpp>

#include "airplay/AirPlayOverlayStatus.h"
#include "airplay/AirPlayOptions.h"
#include "airplay/AirPlayStartupSupervisor.h"

class CastSourceCoordinator;

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
class UxPlayRuntime;
#endif

class AirPlayReceiverHost {
public:
    using StatusChangedCallback = std::function<void()>;
    using ControlEventCallback = std::function<void(std::wstring_view eventName, nlohmann::json data)>;
    using RuntimeStartObserver = std::function<void(std::wstring_view displayName)>;

    AirPlayReceiverHost();
    ~AirPlayReceiverHost();

    HRESULT Initialize(const AirPlayAppOptions& options);
    void SetDependencyCallbacks(std::function<bool()> ensureDependency,
                                std::function<bool()> probeDependency);
#if defined(NEARCAST_AIRPLAY_HOST_TESTING)
    void SetRuntimeStartObserverForTesting(RuntimeStartObserver observer);
#endif
    void SetSourceCoordinator(CastSourceCoordinator* coordinator);
    void SetStatusChangedCallback(StatusChangedCallback callback);
    void SetControlEventCallback(ControlEventCallback callback);
    HRESULT ForceStopForPrivacy(std::wstring_view reason);
    AirPlayOverlayStatus OverlayStatusSnapshot() const;
    nlohmann::json StatusSnapshot(bool includeSensitive) const;
    nlohmann::json PinCodeConfig(bool includeSensitive) const;
    nlohmann::json FlowControlState() const;
    nlohmann::json StopSessionFromControl(nlohmann::json params);
    nlohmann::json SetAirPlayNameFromControl(nlohmann::json params);
    nlohmann::json SetWindowStateFromControl(nlohmann::json params);
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    void HandleUxPlayEvent(const std::wstring& eventName, const std::string& payloadJson);
    bool ShouldForwardUxPlayLog(int level, const char* message) const;
#endif
    int Run();
    void Shutdown();

private:
    HRESULT StartRuntimeLocked();
    void MarkRuntimeStoppedLocked();
    void NotifyStatusChanged() const;
    void QueueControlEvent(std::wstring_view eventName, nlohmann::json data);
    void QueueBackendChangedEvent();
    bool RuntimeRunningLocked() const;
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    struct PendingUxPlayEvent {
        std::wstring name;
        std::string payloadJson;
    };
    std::unique_ptr<UxPlayRuntime> TakeRuntimeForStopLocked();
    void DestroyRuntimeOutsideLock(std::unique_ptr<UxPlayRuntime> runtime);
    void ProcessUxPlayEvent(const PendingUxPlayEvent& event);
    HRESULT RequestStopCurrentSession(std::wstring_view reason, bool refreshDiscovery);
    HRESULT StopCurrentSessionOnRunThread(std::wstring_view reason, bool refreshDiscovery);
    bool ActiveSessionLocked() const;
#endif

    AirPlayAppOptions options_;
    CastSourceCoordinator* sourceCoordinator_ = nullptr;
    mutable std::mutex mutex_;
    StatusChangedCallback statusChanged_;
    ControlEventCallback controlEvent_;
    std::function<bool()> ensureDependency_;
    std::function<bool()> probeDependency_;
#if defined(NEARCAST_AIRPLAY_HOST_TESTING)
    RuntimeStartObserver runtimeStartObserver_;
#endif
    std::wstring receiverPhase_ = L"disabled";
    std::wstring sessionState_ = L"idle";
    std::wstring sessionId_;
    std::wstring sourceName_;
    std::wstring currentPinCode_;
    std::string registrationState_ = "stopped";
    std::string registeredServiceName_;
    std::uint16_t registeredServicePort_ = 0;
    int registrationErrorCode_ = 0;
    bool pinVisible_ = false;
    bool pinRequired_ = true;
    bool audioMuted_ = true;
    bool restartRequested_ = false;
    bool restartInProgress_ = false;
    bool restartCompleted_ = true;
    HRESULT restartResult_ = S_OK;
    std::wstring pendingAirPlayName_;
    bool privacyStopRequested_ = false;
    bool privacyStopCompleted_ = false;
    bool privacyStopAwaitingTeardown_ = false;
    bool privacyStopTeardownCompleted_ = false;
    bool privacyStopRefreshDiscovery_ = false;
    HRESULT privacyStopResult_ = S_OK;
    std::wstring privacyStopReason_;
    bool backendStartupPending_ = false;
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    std::deque<PendingUxPlayEvent> pendingUxPlayEvents_;
#endif
    std::condition_variable restartCv_;
    bool shutdownRequested_ = false;
    std::thread::id runThreadId_;
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    std::unique_ptr<UxPlayRuntime> runtime_;
#endif
    bool initialized_ = false;
};
