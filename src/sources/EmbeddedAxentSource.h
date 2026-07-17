#pragma once

#include <windows.h>
#include <dbt.h>

#ifdef ERROR
#undef ERROR
#endif

#include "sources/AxentMediaBridge.h"
#include "sources/NearCastSource.h"
#include "airplay/AirPlayOverlayStatus.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "axent/host/axent_host.hpp"
#include "media/MediaCore.h"

class CastSourceCoordinator;

namespace nearcast::sources {

class EmbeddedAxentSource final : public INearCastSource {
public:
    using StatusChangedCallback = INearCastSource::StatusChangedCallback;
    using MediaPayloadSink = std::function<void(const AxentMediaPayload&)>;

    EmbeddedAxentSource();
    explicit EmbeddedAxentSource(axent::AxentHostOptions options);
    ~EmbeddedAxentSource() override;

    void SetMediaPayloadSinkForTest(MediaPayloadSink sink);
    void DisableMediaCoreForTest();
    bool InjectMediaFrameForTest(axent::MediaFrame frame);
    bool InjectMediaStreamEventForTest(axent::MediaStreamEvent event);
    bool WaitForConsumedFramesForTest(std::uint64_t minimum, std::chrono::milliseconds timeout);
    void RecordDeviceEventForTest(std::string kind, std::string reason);

    HRESULT Initialize(const HidAppOptions& options) override;
    void SetSourceCoordinator(CastSourceCoordinator* coordinator) override;
    void SetStatusChangedCallback(StatusChangedCallback callback) override;
    void SetAirPlayOverlayStatus(AirPlayOverlayStatus status);
    HRESULT ForceStopForPrivacy(std::wstring_view reason) override;
    nlohmann::json StatusSnapshot(bool includeSensitive) const override;
    nlohmann::json PinCodeConfig(bool includeSensitive) const override;
    nlohmann::json FlowControlState() const override;
    nlohmann::json SetRenderFpsFromControl(nlohmann::json params) override;
    nlohmann::json SetVideoStreamParamsFromControl(nlohmann::json params) override;
    nlohmann::json SetFlowPolicyFromControl(nlohmann::json params) override;
    nlohmann::json SetAudioDelayFromControl(nlohmann::json params) override;
    nlohmann::json SetWindowStateFromControl(nlohmann::json params) override;
    nlohmann::json RequestKeyFrameFromControl(nlohmann::json params) override;
    nlohmann::json StopSessionFromControl(nlohmann::json params) override;
    int Run() override;
    void Shutdown() override;

private:
    class MediaSubscriptionSink;
    class MediaLifecycleGate;
    struct OverlayRates {
        bool valid = false;
        std::uint64_t windowMs = 0;
        std::uint64_t consumedPerSec = 0;
        std::uint64_t bridgeVideoPerSec = 0;
        std::uint64_t bridgeAudioPerSec = 0;
        std::uint64_t coreVideoInPerSec = 0;
        std::uint64_t coreAudioInPerSec = 0;
        std::uint64_t coreVideoOutPerSec = 0;
        std::uint64_t coreAudioOutPerSec = 0;
    };
    struct PendingKeyFrameRequest {
        std::string sessionId;
        std::uint32_t streamId = 0;
        std::string reason;
        bool automatic = false;
    };
    struct DeviceHealthSnapshot {
        std::uint64_t plugArrivals = 0;
        std::uint64_t plugRemovals = 0;
        std::uint64_t hotplugArrivals = 0;
        std::uint64_t hotplugRemovals = 0;
        std::uint64_t disconnectCleanups = 0;
        std::uint64_t openFailures = 0;
        std::uint64_t openSuccesses = 0;
        std::uint64_t reconnects = 0;
        std::uint64_t readErrors = 0;
        std::uint64_t writeErrors = 0;
        std::uint64_t readTimeouts = 0;
        std::uint64_t droppedReportIds = 0;
        std::chrono::steady_clock::time_point lastPlugArrivalTime;
        std::chrono::steady_clock::time_point lastPlugRemovalTime;
        std::chrono::steady_clock::time_point lastEventTime;
        std::string lastEventKind;
        std::string lastEventReason;
    };
    struct VideoStreamObservation {
        bool valid = false;
        std::uint32_t streamId = 0;
        std::uint32_t sequenceId = 0;
        std::uint64_t cursor = 0;
        std::string sessionId;
        std::string deviceId;
        std::chrono::steady_clock::time_point arrivalTime;
    };

    void NotifyStatusChanged(StatusChangedCallback callback) const;
    nlohmann::json FlowControlStateLocked() const;
    nlohmann::json UnsupportedControlResult(const char* reason) const;
    std::optional<PendingKeyFrameRequest> BuildKeyFrameRequestLocked(nlohmann::json params,
                                                                     bool automatic) const;
    nlohmann::json SendKeyFrameRequest(PendingKeyFrameRequest request,
                                       nlohmann::json params = nlohmann::json::object());
    void CompleteKeyFrameRequestLocked(const PendingKeyFrameRequest& request,
                                       const axent::ControlResult& result);
    void MaybeQueueAutoKeyFrameRequestLocked(const MediaCoreStats& coreStats,
                                             std::chrono::steady_clock::time_point now);
    void FlushPendingKeyFrameRequest();
    void MediaLoop();
    void StopMediaLoopLocked();
    bool StartMediaPathLocked(const HidAppOptions& options, std::string& failureReason);
    void StartVideoStreamParamsSubscriptionLocked();
    void StartMediaLifecycleGateLocked(
        const axent::MediaSubscriptionOptions& subscriptionOptions);
    void HandlePendingMediaLifecycleActions();
    void HandleMediaLifecycleOpened(
        const axent::MediaStreamDescriptor& descriptor,
        axent::MediaStreamEventReason reason);
    void HandleMediaLifecycleClosed(
        const axent::MediaStreamDescriptor& descriptor,
        axent::MediaStreamEventReason reason);
    bool StartMediaCoreLocked(const HidAppOptions& options);
    bool ProductModeLocked() const;
    void ArmProductStopLatchLocked(std::string_view reason);
    void ClearProductStopLatchLocked(std::string_view reason);
    bool HandleRendererRequests();
    void CloseProductCastingSession(std::string_view reason, bool armLatch);
    bool HandleHotplugRequests();
    void RequestHotplugDisconnectLocked(std::string_view reason);
    void RequestHotplugReconnectLocked(std::string_view reason);
    void CloseProductCastingSessionDispatchLocked(std::string_view reason, bool armLatch);
    void CleanupHotplugDisconnect(std::string reason);
    bool TryHotplugReconnect(std::string reason);
    void HandleMediaFrame(axent::MediaFrame frame);
    void HandleMediaEvent(axent::MediaEvent event);
    bool AuthorizeMediaPayload(const AxentMediaPayload& payload);
    void PushMediaPayload(
        const AxentMediaPayload& payload,
        const std::shared_ptr<MediaLifecycleGate>& expectedGate);
    void ResetOpenedMediaStreamsLocked();
    void ResetKeyFrameRequestStateLocked();
    void UpdateStatsOverlayLocked() const;
    void LogRuntimeStatsLocked(std::chrono::steady_clock::time_point now);
    static LRESULT CALLBACK HotplugWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    void HandleHotplugMessage(WPARAM wParam, LPARAM lParam);
    bool CreateHotplugWindow();
    void DestroyHotplugWindow();
    void PumpHotplugMessages();
    void RecordDeviceEventLocked(std::string_view kind,
                                 std::string_view reason,
                                 std::uint64_t count = 1,
                                 bool updateLast = true);
    void RecordPhysicalHotplugLocked(std::chrono::steady_clock::time_point& lastTime,
                                     std::uint64_t& counter,
                                     std::chrono::steady_clock::time_point now);
    void RecordTransportHealthDeltasLocked(const axent::TransportDiagnostics& current,
                                           const axent::TransportDiagnostics& previous);
    DeviceHealthSnapshot DeviceHealthLocked() const;

    std::mutex lifecycleMutex_;
    std::recursive_mutex mediaDispatchMutex_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool initialized_ = false;
    bool stopping_ = false;
    CastSourceCoordinator* coordinator_ = nullptr;
    StatusChangedCallback statusChanged_;
    axent::AxentHost host_;
    axent::SessionLease lease_;
    AxentMediaBridge bridge_;
    std::optional<axent::AxentHostOptions> hostOptionsOverride_;
    std::optional<axent::AxentHostOptions> activeHostOptions_;
    HidAppOptions options_;
    std::unique_ptr<MediaCore> mediaCore_;
    std::unique_ptr<axent::MediaConsumer> mediaConsumer_;
    axent::MediaSubscriptionPtr mediaSubscription_;
    axent::MediaStreamSubscriptionPtr mediaLifecycleSubscription_;
    axent::VideoStreamParamsSubscriptionPtr videoStreamParamsSubscription_;
    axent::VideoStreamParamsState videoStreamParamsState_;
    std::shared_ptr<MediaLifecycleGate> mediaLifecycleGate_;
    std::thread mediaThread_;
    MediaPayloadSink mediaPayloadSink_;
    std::uint64_t consumedFrames_ = 0;
    bool hasLastRuntimeStats_ = false;
    std::chrono::steady_clock::time_point lastRuntimeStatsTime_;
    std::chrono::steady_clock::time_point nextProductStatsSummary_;
    std::uint64_t lastConsumedFrames_ = 0;
    AxentMediaBridgeStats lastBridgeStats_;
    axent::MediaRelayStats lastRelayStats_;
    axent::MediaDeliveryStats lastSubscriptionStats_;
    axent::TransportDiagnostics lastTransportDiagnostics_;
    MediaCoreStats lastCoreStats_;
    mutable OverlayRates overlayRates_;
    AirPlayOverlayStatus airPlayOverlayStatus_;
    bool startMediaCore_ = true;
    bool rendererWaitingForVideoStream_ = false;
    std::uint32_t openedVideoStreamId_ = 0;
    std::uint32_t openedAudioStreamId_ = 0;
    std::uint32_t coordinatedVideoStreamId_ = 0;
    std::uint32_t activatingVideoStreamId_ = 0;
    std::optional<axent::MediaStreamDescriptor> cachedVideoDescriptor_;
    std::optional<axent::MediaStreamDescriptor> cachedAudioDescriptor_;
    std::optional<axent::StreamKey> deliveredVideoStreamKey_;
    std::optional<axent::StreamKey> deliveredAudioStreamKey_;
    std::optional<axent::StreamKey> videoResumeStreamKey_;
    std::optional<axent::StreamKey> sessionRecoveryStreamKey_;
    std::uint64_t mediaLifecycleTerminalActions_ = 0;
    std::uint64_t mediaLifecycleReplacementActions_ = 0;
    std::uint64_t mediaLifecycleStaleFrameDrops_ = 0;
    std::uint64_t mediaLifecycleVideoOpened_ = 0;
    std::uint64_t mediaLifecycleAudioOpened_ = 0;
    std::uint64_t mediaLifecycleVideoClosed_ = 0;
    std::uint64_t mediaLifecycleAudioClosed_ = 0;
    bool productStopLatch_ = false;
    bool productStopLatchLogged_ = false;
    std::string productStopReason_;
    std::uint32_t productStopVideoStreamId_ = 0;
    std::uint32_t productStopAudioStreamId_ = 0;
    VideoStreamObservation lastVideoObservation_;
    bool replacementVideoGenerationPending_ = false;
    std::string replacementVideoGenerationReason_;
    std::optional<PendingKeyFrameRequest> pendingAutoKeyFrameRequest_;
    std::chrono::steady_clock::time_point lastAutoKeyFrameRequest_;
    std::chrono::steady_clock::time_point suppressAutoKeyFrameUntil_;
    std::uint64_t autoKeyFrameRequests_ = 0;
    std::uint64_t controlKeyFrameRequests_ = 0;
    std::uint64_t keyFrameRequestFailures_ = 0;
    std::uint64_t lastObservedKeyFrames_ = 0;
    std::chrono::steady_clock::time_point lastObservedKeyFrameTime_;
    bool autoKeyFrameUnsupported_ = false;
    bool autoKeyFrameCatchUpPending_ = false;
    bool hasObservedKeyFrameTime_ = false;
    DeviceHealthSnapshot deviceHealth_;
    bool hotplugWaitingForArrival_ = false;
    bool hotplugExpectedPresent_ = true;
    std::uint64_t hotplugEventEpoch_ = 0;
    std::uint64_t hotplugReconnectEpoch_ = 0;
    bool hotplugDisconnectRequested_ = false;
    std::string hotplugDisconnectReason_;
    bool hotplugReconnectRequested_ = false;
    std::string hotplugReconnectReason_;
    std::chrono::steady_clock::time_point nextHotplugReconnectAttempt_;
    HWND hotplugWindow_ = nullptr;
    HDEVNOTIFY hotplugNotification_ = nullptr;
    DWORD hotplugWindowThreadId_ = 0;
};

} // namespace nearcast::sources
