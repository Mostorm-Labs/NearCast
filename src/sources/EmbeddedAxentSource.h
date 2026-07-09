#pragma once

#include <windows.h>

#ifdef ERROR
#undef ERROR
#endif

#include "sources/AxentMediaBridge.h"
#include "sources/NearCastSource.h"

#include <chrono>
#include <condition_variable>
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
    bool WaitForConsumedFramesForTest(std::uint64_t minimum, std::chrono::milliseconds timeout);

    HRESULT Initialize(const HidAppOptions& options) override;
    void SetSourceCoordinator(CastSourceCoordinator* coordinator) override;
    void SetStatusChangedCallback(StatusChangedCallback callback) override;
    HRESULT ForceStopForPrivacy(std::wstring_view reason) override;
    nlohmann::json StatusSnapshot(bool includeSensitive) const override;
    nlohmann::json PinCodeConfig(bool includeSensitive) const override;
    nlohmann::json FlowControlState() const override;
    nlohmann::json SetRenderFpsFromControl(nlohmann::json params) override;
    nlohmann::json SetFlowPolicyFromControl(nlohmann::json params) override;
    nlohmann::json SetAudioDelayFromControl(nlohmann::json params) override;
    nlohmann::json SetWindowStateFromControl(nlohmann::json params) override;
    nlohmann::json RequestKeyFrameFromControl(nlohmann::json params) override;
    nlohmann::json StopSessionFromControl(nlohmann::json params) override;
    int Run() override;
    void Shutdown() override;

private:
    class MediaSubscriptionSink;

    void NotifyStatusChanged(StatusChangedCallback callback) const;
    nlohmann::json FlowControlStateLocked() const;
    nlohmann::json UnsupportedControlResult(const char* reason) const;
    void MediaLoop();
    void StopMediaLoopLocked();
    bool StartMediaPathLocked(const HidAppOptions& options, std::string& failureReason);
    bool StartMediaCoreLocked(const HidAppOptions& options);
    void HandleMediaFrame(axent::MediaFrame frame);
    void HandleMediaEvent(axent::MediaEvent event);
    void PushMediaPayload(const AxentMediaPayload& payload);
    void UpdateStatsOverlayLocked() const;
    void LogRuntimeStatsLocked(std::chrono::steady_clock::time_point now);

    std::mutex lifecycleMutex_;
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
    HidAppOptions options_;
    std::unique_ptr<MediaCore> mediaCore_;
    std::unique_ptr<axent::MediaConsumer> mediaConsumer_;
    axent::MediaSubscriptionPtr mediaSubscription_;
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
    bool startMediaCore_ = true;
};

} // namespace nearcast::sources
