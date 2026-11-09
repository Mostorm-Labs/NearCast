#pragma once

#include <windows.h>
#include <dbt.h>

#ifdef ERROR
#undef ERROR
#endif

#include "sources/AxentMediaBridge.h"
#include "sources/AxentDeviceInventory.h"
#include "sources/HidReceiverProvider.h"
#include "sources/NearCastSource.h"
#include "airplay/AirPlayOverlayStatus.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "axent/host/axent_host.hpp"
#include "media/MediaCore.h"
#include "media/gstreamer/presentation/HidUnifiedPresentationSession.h"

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
    void ArmMediaPayloadDrainBarrierForTest();
    bool WaitForMediaPayloadDrainBarrierForTest(std::chrono::milliseconds timeout);
    void ReleaseMediaPayloadDrainBarrierForTest();
    void ArmLeaseAcquireBarrierForTest();
    bool WaitForLeaseAcquireBarrierForTest(std::chrono::milliseconds timeout);
    void ReleaseLeaseAcquireBarrierForTest();
    bool WaitForShutdownCommitForTest(std::chrono::milliseconds timeout);
    void ArmControlDispatchBarrierForTest();
    bool WaitForControlDispatchBarrierForTest(std::chrono::milliseconds timeout);
    void ReleaseControlDispatchBarrierForTest();
    bool QueueAutoKeyFrameRequestForTest(VideoKeyFrameRequest request);
    void RecordDeviceEventForTest(std::string kind, std::string reason);
#ifdef NEARCAST_MEDIA_CORE_TESTING
    bool RequestRendererBackendFatalForTest();
    void SetUnifiedReceiverProviderForTest(
        std::shared_ptr<HidReceiverProvider> provider);
    // Expose only the descriptor-mapping contract to unit tests.  The
    // production conversion remains private and this seam does not add an
    // AXTP/wire field or change the public product ABI in normal builds.
    nearcast::media::EncodedMediaDescriptor MakeEncodedMediaDescriptorForTest(
        const AxentMediaPayload& payload,
        const axent::MediaStreamDescriptor& lifecycleDescriptor) const;
#endif

    HRESULT Initialize(const HidAppOptions& options) override;
    void SetSourceCoordinator(CastSourceCoordinator* coordinator) override;
    void SetStatusChangedCallback(StatusChangedCallback callback) override;
    void SetAirPlayOverlayStatus(AirPlayOverlayStatus status);
    DeviceSelectionResult SelectDeviceByInventoryKey(std::string_view key);
    std::vector<DeviceContext> DeviceInventorySnapshot() const;
    DeviceInventoryStatus DeviceInventoryState() const;
    std::string ControlSourceEndpoint() const;
    std::optional<std::string> ResolveControlEndpoint(std::string_view endpoint) const;
    std::optional<std::string> SelectedControlEndpoint() const;
    axent::AxentHost* ControlHost() noexcept;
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
        std::uint64_t streamGeneration = 0;
        std::uint64_t sourceEpoch = 0;
        std::uint64_t recoveryId = 0;
        std::string inventoryKey;
        std::string sourceEndpointId;
        std::string destinationEndpointId;
        std::string reason;
        bool automatic = false;
        std::chrono::steady_clock::time_point queuedAt;
        std::chrono::steady_clock::time_point expiresAt;
        // Lifecycle-opened requests are generation bootstrap work. They may
        // bypass the ordinary recovery backoff once product arbitration is
        // available, but still use the same async/fence machinery.
        bool lifecycle = false;
    };
    struct InFlightKeyFrameRequest {
        PendingKeyFrameRequest request;
        axent::ControlOperationPtr operation;
        std::chrono::steady_clock::time_point startedAt;
    };
    struct PendingMediaPayload {
        AxentMediaPayload payload;
        std::shared_ptr<MediaLifecycleGate> lifecycleGate;
        std::size_t bytes = 0;
    };
    enum class MediaPayloadPushResult {
        Processed,
        PendingOwnerAck,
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
    // Product-level handoff state. This deliberately lives above MediaCore
    // and the Gst renderers: a branch reset must never decide whether an
    // AirPlay source may be preempted, and the handoff worker must not touch
    // Gst objects.
    enum class HandoffState {
        Stable,
        PreemptingAirPlay,
        DrainingOldEpoch,
        HandoffReady,
        WaitingBoundary,
        ResettingBranches,
        WaitingIDR,
        WaitingAudio,
        Active,
        Failed,
    };

    void NotifyStatusChanged(StatusChangedCallback callback) const;
    nlohmann::json FlowControlStateSnapshotLocked(
        const AxentMediaBridgeStats& bridgeStats,
        const axent::MediaRelayStats& relayStats,
        const axent::MediaDeliveryStats& subscriptionStats,
        const axent::TransportDiagnostics& transport,
        const MediaCoreStats& coreStats,
        const MediaCoreOptions& coreOptions,
        std::uint32_t targetRenderFps,
        std::uint32_t effectiveVideoQueueLimit) const;
    nlohmann::json UnsupportedControlResult(const char* reason) const;
    std::optional<PendingKeyFrameRequest> BuildKeyFrameRequestLocked(nlohmann::json params,
                                                                     bool automatic) const;
    nlohmann::json SendKeyFrameRequest(PendingKeyFrameRequest request,
                                       nlohmann::json params = nlohmann::json::object());
    void CompleteKeyFrameRequestLocked(const PendingKeyFrameRequest& request,
                                       const axent::ControlResult& result);
    bool QueueAutoKeyFrameRequestLocked(const VideoKeyFrameRequest& request);
    bool KeyFrameRequestMatchesActiveStreamLocked(
        const PendingKeyFrameRequest& request) const;
    axent::ControlOperationPtr TakeInFlightKeyFrameRequestLocked();
    void PumpAutoKeyFrameRequest();
    void DrainPendingStatusNotification();
    void MediaLoop();
    void StatsLoop();
    void StartStatsThreadLocked();
    void StopMediaLoopLocked();
    bool StartMediaPathLocked(const HidAppOptions& options,
                              std::string& failureReason,
                              std::shared_ptr<MediaCore>& mediaCoreToStop);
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
    bool StartMediaCoreLocked(const HidAppOptions& options,
                              std::shared_ptr<MediaCore>& mediaCoreToStop);
    bool ProductModeLocked() const;
    void ArmProductStopLatchLocked(std::string_view reason);
    void ClearProductStopLatchLocked(std::string_view reason);
    bool HandleRendererRequests();
    void RestartMediaPathAfterRendererFatal(std::string_view reason);
    void CloseProductCastingSession(std::string_view reason, bool armLatch);
    bool HandlePrivacyStopRequest();
    bool HandleHotplugRequests();
    void RequestHotplugDisconnectLocked(std::string_view reason);
    void RequestHotplugReconnectLocked(std::string_view reason);
    bool HidCastActiveLocked() const;
    void CloseProductCastingSessionDispatchLocked(std::string_view reason, bool armLatch);
    void CleanupHotplugDisconnect(std::string reason);
    bool TryHotplugReconnect(std::string reason);
    void HandleMediaFrame(axent::MediaFrame frame);
    void HandleMediaEvent(axent::MediaEvent event);
    bool QueueMediaPayloadFromCallback(AxentMediaPayload payload,
                                       std::shared_ptr<MediaLifecycleGate> lifecycleGate);
    void WaitAtMediaPayloadDrainBarrierForTest();
    void WaitAtLeaseAcquireBarrierForTest();
    void WaitAtControlDispatchBarrierForTest();
    void DrainPendingMediaPayloads();
    bool AuthorizeMediaPayload(const AxentMediaPayload& payload);
    void ReapFinishedHandoffThread();
    static const char* HandoffStateName(HandoffState state);
    MediaPayloadPushResult PushMediaPayload(
        const AxentMediaPayload& payload,
        const std::shared_ptr<MediaLifecycleGate>& expectedGate);
    void ResetOpenedMediaStreamsLocked();
    // Reset latches that describe the currently acquired physical Axent
    // session.  Request counters intentionally span physical reconnects.
    void ResetKeyFrameRequestSessionStateLocked();
    void UpdateStatsOverlay() const;
    // Collect runtime/renderer snapshots without holding the source mutex.
    // Renderer and WASAPI statistics may briefly wait on their own workers;
    // keeping that wait out of mutex_ prevents the Axent media callback from
    // being back-pressured by diagnostics.
    void LogRuntimeStats(std::chrono::steady_clock::time_point now);
    struct RuntimeStatsSnapshotResult {
        std::string overlayText;
        std::string terminalEventLogText;
        std::string runtimeStatsLogText;
        bool runtimeStatsDebug = false;
    };
    std::string UpdateStatsOverlaySnapshotLocked(
        const AxentMediaBridgeStats& bridgeStats,
        const axent::MediaRelayStats& relayStats,
        const axent::MediaDeliveryStats& subscriptionStats,
        const axent::TransportDiagnostics& transport,
        const MediaCoreStats& coreStats,
        const MediaCoreOptions& coreOptions,
        std::uint32_t videoQueueLimitFrames,
        bool muted) const;
    RuntimeStatsSnapshotResult LogRuntimeStatsSnapshotLocked(
        std::chrono::steady_clock::time_point now,
        const AxentMediaBridgeStats& bridgeStats,
        const axent::MediaRelayStats& relayStats,
        const axent::MediaDeliveryStats& subscriptionStats,
        const axent::TransportDiagnostics& transport,
        const MediaCoreStats& coreStats,
        const MediaCoreOptions& coreOptions,
        std::uint32_t videoQueueLimitFrames,
        bool muted);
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
    // Cross-protocol arbitration must not synchronously enter the HID media
    // teardown path from the AirPlay supervisor thread.  The request is
    // consumed by MediaLoop, which owns the product session cleanup.
    bool privacyStopRequested_ = false;
    std::string privacyStopReason_;
    CastSourceCoordinator* coordinator_ = nullptr;
    StatusChangedCallback statusChanged_;
    bool statusNotificationPending_ = false;
    axent::AxentHost host_;
    axent::SessionLease lease_;
    std::string leaseInventoryKey_;
    AxentDeviceInventory deviceInventory_;
    AxentMediaBridge bridge_;
    std::optional<axent::AxentHostOptions> hostOptionsOverride_;
    std::optional<axent::AxentHostOptions> activeHostOptions_;
    HidAppOptions options_;
    // A playback-time Gst fatal ends only the current physical session.  The
    // replacement session reuses options_.renderBackend, so an explicit Gst
    // selection is retried and can fall back only through fresh startup.
    std::shared_ptr<MediaCore> mediaCore_;
    std::shared_ptr<nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime>
        unifiedPresentation_;
    std::shared_ptr<HidReceiverProvider> unifiedReceiverProvider_;
    nearcast::media::gstreamer::presentation::PresentationExecutionProfile
        presentationExecutionProfile_ = nearcast::media::gstreamer::presentation::
            PresentationExecutionProfile::LegacySplitSingleSession;
    // Keep HID mute state separate from AirPlay. Product teardown mutes the
    // HID renderer, so a later HID generation must restore this state.
    bool hidMuteState_ = false;
    std::shared_ptr<axent::MediaConsumer> mediaConsumer_;
    axent::MediaSubscriptionPtr mediaSubscription_;
    axent::MediaStreamSubscriptionPtr mediaLifecycleSubscription_;
    axent::VideoStreamParamsSubscriptionPtr videoStreamParamsSubscription_;
    axent::VideoStreamParamsState videoStreamParamsState_;
    std::shared_ptr<MediaLifecycleGate> mediaLifecycleGate_;
    std::thread mediaThread_;
    std::thread statsThread_;
    bool statsThreadStopRequested_ = false;
    MediaPayloadSink mediaPayloadSink_;
    std::uint64_t consumedFrames_ = 0;
    std::deque<PendingMediaPayload> pendingMediaPayloads_;
    std::size_t pendingMediaPayloadBytes_ = 0;
    std::uint64_t pendingMediaPayloadHighWaterFrames_ = 0;
    std::uint64_t pendingMediaPayloadHighWaterBytes_ = 0;
    std::uint64_t pendingMediaPayloadDrops_ = 0;
    bool pendingMediaPayloadDiscontinuity_ = false;
    bool pendingMediaPayloadBlockedOnLifecycle_ = false;
    // Armed only after HID wins arbitration from an active AirPlay session.
    // Audio callbacks are serialized behind that arbitration call; this
    // cursor fence prevents replaying the accumulated historical AAC tail.
    bool audioResumeTrimActive_ = false;
    std::uint64_t audioResumeCutoffCursorUs_ = 0;
    std::string audioResumeSessionId_;
    std::uint64_t audioResumeTrimDrops_ = 0;
    std::chrono::steady_clock::time_point audioResumeTrimReleaseAt_;
    bool mediaPayloadDrainBarrierArmedForTest_ = false;
    bool mediaPayloadDrainBarrierReachedForTest_ = false;
    bool mediaPayloadDrainBarrierReleasedForTest_ = false;
    bool leaseAcquireBarrierArmedForTest_ = false;
    bool leaseAcquireBarrierReachedForTest_ = false;
    bool leaseAcquireBarrierReleasedForTest_ = false;
    // Set only as an observable test acknowledgement after Shutdown commits
    // stopping and clears the reconnect owner projection.
    bool shutdownCommitReachedForTest_ = false;
    bool controlDispatchBarrierArmedForTest_ = false;
    bool controlDispatchBarrierReachedForTest_ = false;
    bool controlDispatchBarrierReleasedForTest_ = false;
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
    // AirPlay preemption is deliberately kept off mediaDispatchMutex_. The
    // worker owns only the coordinator call; it publishes the result through
    // mutex_ and is joined during shutdown or before a later handoff.
    std::thread handoffThread_;
    // Keep the product epoch non-zero from the first media session. The Gst
    // backend also starts at a non-zero epoch and advances its internal fence
    // on every boundary, so a first handoff cannot accidentally reuse the
    // epoch of buffers admitted during startup.
    std::uint64_t handoffEpoch_ = 1;
    bool handoffThreadFinished_ = true;
    HandoffState handoffState_ = HandoffState::Stable;
    std::chrono::steady_clock::time_point handoffStartedAt_{};
    std::uint64_t handoffWaitMs_ = 0;
    std::uint64_t handoffDroppedAudioAu_ = 0;
    std::uint64_t handoffDroppedVideoAu_ = 0;
    std::uint64_t handoffResetVideoEpoch_ = 0;
    std::uint64_t handoffResetAudioEpoch_ = 0;
    std::uint64_t handoffFirstVideoCursor_ = 0;
    std::uint64_t handoffFirstAudioCursor_ = 0;
    // Latest device media cursor observed while the old source is draining.
    // The triggering video AU can be seconds older than this value when
    // AirPlay teardown blocks; the boundary must anchor to the live cursor,
    // not to that stale trigger.
    std::uint64_t handoffLatestVideoCursor_ = 0;
    std::uint64_t handoffBoundaryCursor_ = 0;
    // Relaxed callback-side measurements.  These are diagnostics only and
    // must never require the source mutex or formatting in the media path.
    std::atomic<std::uint64_t> mediaDispatchLockWaitMs_{0};
    std::atomic<std::uint64_t> mediaDispatchLockMaxWaitMs_{0};
    // Video and audio become usable independently after a boundary. A source
    // that temporarily emits no AAC must not keep video in a keyframe-only
    // gate after its first safe IDR.
    bool handoffVideoReady_ = false;
    bool handoffAudioReady_ = false;
    bool handoffReplayInProgress_ = false;
    std::deque<AxentMediaPayload> handoffPendingVideo_;
    std::optional<axent::MediaStreamDescriptor> cachedVideoDescriptor_;
    std::optional<axent::MediaStreamDescriptor> cachedAudioDescriptor_;
    std::optional<axent::StreamKey> deliveredVideoStreamKey_;
    std::optional<axent::StreamKey> deliveredAudioStreamKey_;
    std::optional<axent::StreamKey> videoResumeStreamKey_;
    std::optional<axent::StreamKey> sessionRecoveryStreamKey_;
    std::uint64_t mediaLifecycleTerminalActions_ = 0;
    std::uint64_t mediaLifecycleReplacementActions_ = 0;
    std::uint64_t mediaLifecycleStaleFrameDrops_ = 0;
    std::uint64_t mediaLifecycleCodecMismatchDrops_ = 0;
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
    // A lifecycle Opened can arrive before the device emits its first AU
    // (notably after a hotplug or an AirPlay handoff). Keep one generation-
    // scoped request pending until the product arbitration slot is free; do
    // not make a keyframe while AirPlay is active, because that frame would be
    // intentionally suppressed and the device may not send another one.
    std::optional<VideoKeyFrameRequest> pendingLifecycleKeyFrameRequest_;
    std::optional<PendingKeyFrameRequest> submittingAutoKeyFrameRequest_;
    std::optional<InFlightKeyFrameRequest> inFlightAutoKeyFrameRequest_;
    std::uint64_t autoKeyFrameWakeGeneration_ = 0;
    std::uint64_t sourceEpoch_ = 0;
    std::chrono::steady_clock::time_point lastAutoKeyFrameRequest_;
    std::chrono::steady_clock::time_point suppressAutoKeyFrameUntil_;
    std::uint64_t lastAutoRecoveryId_ = 0;
    std::uint64_t autoKeyFrameRequests_ = 0;
    std::uint64_t controlKeyFrameRequests_ = 0;
    std::uint64_t keyFrameRequestFailures_ = 0;
    std::uint64_t autoKeyFrameRequestTimeouts_ = 0;
    std::uint64_t autoKeyFrameRequestCancellations_ = 0;
    std::uint64_t autoKeyFrameRequestDeduplicated_ = 0;
    std::uint64_t autoKeyFrameRequestExpired_ = 0;
    bool autoKeyFrameUnsupported_ = false;
    bool autoKeyFrameCatchUpPending_ = false;
    DeviceHealthSnapshot deviceHealth_;
    bool hotplugWaitingForArrival_ = false;
    bool hotplugExpectedPresent_ = true;
    std::uint64_t hotplugEventEpoch_ = 0;
    std::uint64_t hotplugReconnectEpoch_ = 0;
    bool hotplugDisconnectRequested_ = false;
    std::string hotplugDisconnectReason_;
    bool hotplugReconnectRequested_ = false;
    std::string hotplugReconnectReason_;
    std::string reconnectOwnerKey_;
    std::optional<std::string> pendingHotplugSelectionKey_;
    std::chrono::steady_clock::time_point nextHotplugReconnectAttempt_;
    HWND hotplugWindow_ = nullptr;
    HDEVNOTIFY hotplugNotification_ = nullptr;
    DWORD hotplugWindowThreadId_ = 0;
};

} // namespace nearcast::sources
