#pragma once

#include "sources/AxentMediaBridge.h"
#include "sources/NearCastSource.h"

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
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
    nlohmann::json RequestKeyFrameFromControl(nlohmann::json params) override;
    nlohmann::json StopSessionFromControl(nlohmann::json params) override;
    int Run() override;
    void Shutdown() override;

private:
    void NotifyStatusChanged(StatusChangedCallback callback) const;
    nlohmann::json FlowControlStateLocked() const;
    nlohmann::json UnsupportedControlResult(const char* reason) const;
    void MediaLoop();
    void StopMediaLoopLocked();
    bool StartMediaCoreLocked(const HidAppOptions& options);
    void PushMediaPayload(const AxentMediaPayload& payload);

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
    std::unique_ptr<MediaCore> mediaCore_;
    std::unique_ptr<axent::MediaConsumer> mediaConsumer_;
    std::thread mediaThread_;
    MediaPayloadSink mediaPayloadSink_;
    std::uint64_t consumedFrames_ = 0;
    bool startMediaCore_ = true;
};

} // namespace nearcast::sources
