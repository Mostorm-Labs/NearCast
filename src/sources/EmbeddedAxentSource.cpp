#include "sources/EmbeddedAxentSource.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "axent/adapters/axtp_adapter.hpp"
#include "core/protocol/generated/axtp_ids_generated.h"

namespace nearcast::sources {

namespace {

constexpr char kProviderName[] = "axent-embedded";
constexpr char kClientId[] = "nearcast";
constexpr auto kMediaPollDelay = std::chrono::milliseconds(2);

bool LeaseAcquired(const axent::SessionLease& lease)
{
    return lease.acquired && !lease.session_id.empty();
}

HRESULT AcquireMediaLease(axent::AxentHost& host, axent::SessionLease& lease)
{
    const auto devices = host.discover_devices();
    if (devices.empty()) {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }

    axent::SessionAcquireRequest request;
    request.client_id = kClientId;
    request.device_id = devices.front().id;
    request.media = true;
    lease = host.acquire_session(request);
    return LeaseAcquired(lease) ? S_OK : HRESULT_FROM_WIN32(ERROR_BUSY);
}

void StopMediaThread(std::thread& mediaThread)
{
    if (mediaThread.joinable()) {
        mediaThread.join();
    }
}

nearcast::media::H264FeedMode ToRenderFeedMode(HidH264FeedMode mode)
{
    return mode == HidH264FeedMode::AnnexBAccessUnit
        ? nearcast::media::H264FeedMode::AnnexBAccessUnit
        : nearcast::media::H264FeedMode::StreamChunk;
}

MediaCoreFlowMode ToMediaCoreFlowMode(HidFlowMode mode)
{
    switch (mode) {
    case HidFlowMode::Off:
        return MediaCoreFlowMode::Off;
    case HidFlowMode::Realtime:
        return MediaCoreFlowMode::Realtime;
    case HidFlowMode::Conservative:
    default:
        return MediaCoreFlowMode::Conservative;
    }
}

axent::AxentHostOptions DefaultHostOptions()
{
    axent::AxentHostOptions hostOptions;
    hostOptions.enable_mock_adapter = false;
    hostOptions.enable_axtp_adapter = true;
    hostOptions.axtp = axent::AxtpAdapter::na20_defaults();
    return hostOptions;
}

} // namespace

EmbeddedAxentSource::EmbeddedAxentSource() = default;

EmbeddedAxentSource::EmbeddedAxentSource(axent::AxentHostOptions options)
    : hostOptionsOverride_(std::move(options))
{
}

EmbeddedAxentSource::~EmbeddedAxentSource()
{
    Shutdown();
}

void EmbeddedAxentSource::SetMediaPayloadSinkForTest(MediaPayloadSink sink)
{
    std::lock_guard<std::mutex> lock(mutex_);
    mediaPayloadSink_ = std::move(sink);
}

void EmbeddedAxentSource::DisableMediaCoreForTest()
{
    std::lock_guard<std::mutex> lock(mutex_);
    startMediaCore_ = false;
}

bool EmbeddedAxentSource::InjectMediaFrameForTest(axent::MediaFrame frame)
{
    std::string sessionId;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!LeaseAcquired(lease_)) {
            return false;
        }
        sessionId = lease_.session_id;
    }
    return host_.publish_media_frame(sessionId, std::move(frame));
}

bool EmbeddedAxentSource::WaitForConsumedFramesForTest(std::uint64_t minimum,
                                                       std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, timeout, [this, minimum]() {
        return consumedFrames_ >= minimum || stopping_;
    }) && consumedFrames_ >= minimum;
}

HRESULT EmbeddedAxentSource::Initialize(const HidAppOptions& options)
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex_);
    StatusChangedCallback callback;
    std::thread staleMediaThread;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (initialized_ && mediaThread_.joinable() && !mediaConsumer_) {
            staleMediaThread = std::move(mediaThread_);
        }
    }
    StopMediaThread(staleMediaThread);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (initialized_) {
            if (!LeaseAcquired(lease_)) {
                const HRESULT hr = AcquireMediaLease(host_, lease_);
                if (FAILED(hr)) {
                    return hr;
                }
                axent::MediaRelayOptions relayOptions;
                relayOptions.max_frames = 64;
                mediaConsumer_ = host_.create_media_consumer(lease_.session_id, relayOptions);
                if (!mediaConsumer_) {
                    host_.release_session(lease_.session_id, "media-consumer-unavailable");
                    lease_ = {};
                    return E_FAIL;
                }
                if (!mediaCore_ && !StartMediaCoreLocked(options)) {
                    StopMediaLoopLocked();
                    host_.release_session(lease_.session_id, "media-core-start-failed");
                    lease_ = {};
                    return E_FAIL;
                }
                stopping_ = false;
                mediaThread_ = std::thread(&EmbeddedAxentSource::MediaLoop, this);
            }
            callback = statusChanged_;
        } else {
            stopping_ = false;

            axent::AxentHostOptions hostOptions =
                hostOptionsOverride_.has_value() ? *hostOptionsOverride_ : DefaultHostOptions();
            if (!host_.start(hostOptions)) {
                stopping_ = true;
                return E_FAIL;
            }

            const HRESULT hr = AcquireMediaLease(host_, lease_);
            if (FAILED(hr)) {
                host_.stop();
                stopping_ = true;
                return hr;
            }

            axent::MediaRelayOptions relayOptions;
            relayOptions.max_frames = 64;
            mediaConsumer_ = host_.create_media_consumer(lease_.session_id, relayOptions);
            if (!mediaConsumer_) {
                host_.release_session(lease_.session_id, "media-consumer-unavailable");
                lease_ = {};
                host_.stop();
                stopping_ = true;
                return E_FAIL;
            }

            if (!StartMediaCoreLocked(options)) {
                StopMediaLoopLocked();
                host_.release_session(lease_.session_id, "media-core-start-failed");
                lease_ = {};
                host_.stop();
                stopping_ = true;
                return E_FAIL;
            }

            initialized_ = true;
            mediaThread_ = std::thread(&EmbeddedAxentSource::MediaLoop, this);
            callback = statusChanged_;
        }
    }

    NotifyStatusChanged(std::move(callback));
    return S_OK;
}

void EmbeddedAxentSource::SetSourceCoordinator(CastSourceCoordinator* coordinator)
{
    std::lock_guard<std::mutex> lock(mutex_);
    coordinator_ = coordinator;
}

void EmbeddedAxentSource::SetStatusChangedCallback(StatusChangedCallback callback)
{
    std::lock_guard<std::mutex> lock(mutex_);
    statusChanged_ = std::move(callback);
}

HRESULT EmbeddedAxentSource::ForceStopForPrivacy(std::wstring_view)
{
    Shutdown();
    return S_OK;
}

nlohmann::json EmbeddedAxentSource::StatusSnapshot(bool) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const bool acquired = LeaseAcquired(lease_);
    const char* state = initialized_ ? "ready" : "stopped";
    const auto flow = FlowControlStateLocked();

    return {
        {"receiver", {
            {"role", "receiver"},
            {"protocols", nlohmann::json::array({"hid"})},
            {"state", initialized_ ? "ready" : "disabled"},
            {"receiverPhase", state},
        }},
        {"session", {
            {"protocol", "hid"},
            {"provider", kProviderName},
            {"sessionId", acquired ? nlohmann::json(lease_.session_id) : nlohmann::json(nullptr)},
            {"receiverPhase", state},
            {"sessionState", state},
            {"activeStreams", 0},
        }},
        {"pinCode", PinCodeConfig(false)},
        {"audio", {
            {"enabled", false},
            {"muted", true},
            {"effectivePlayback", false},
        }},
        {"window", {
            {"hasWindow", false},
            {"visible", false},
            {"mode", "hidden"},
            {"fullscreen", false},
            {"alwaysOnTop", false},
        }},
        {"backend", {
            {"backendType", kProviderName},
            {"state", state},
            {"connected", acquired},
            {"deviceId", lease_.device_id},
        }},
        {"flowControl", flow},
    };
}

nlohmann::json EmbeddedAxentSource::PinCodeConfig(bool) const
{
    return {
        {"supported", false},
        {"notApplicable", true},
        {"protocol", "hid"},
        {"provider", kProviderName},
        {"required", false},
        {"visible", false},
        {"pinCode", nullptr},
        {"redacted", false},
    };
}

nlohmann::json EmbeddedAxentSource::FlowControlState() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return FlowControlStateLocked();
}

nlohmann::json EmbeddedAxentSource::SetRenderFpsFromControl(nlohmann::json)
{
    return UnsupportedControlResult("embedded Axent source does not expose render FPS control");
}

nlohmann::json EmbeddedAxentSource::SetFlowPolicyFromControl(nlohmann::json)
{
    return UnsupportedControlResult("embedded Axent source does not expose flow policy control");
}

nlohmann::json EmbeddedAxentSource::RequestKeyFrameFromControl(nlohmann::json)
{
    return UnsupportedControlResult("embedded Axent source does not expose key frame requests");
}

nlohmann::json EmbeddedAxentSource::StopSessionFromControl(nlohmann::json params)
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex_);
    const std::string reason = params.is_object() ? params.value("reason", "control-stop") : "control-stop";
    StatusChangedCallback callback;
    std::thread mediaThread;
    std::string sessionId;
    bool shouldCleanupMedia = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (LeaseAcquired(lease_)) {
            sessionId = lease_.session_id;
            lease_ = {};
            StopMediaLoopLocked();
            mediaThread = std::move(mediaThread_);
            shouldCleanupMedia = true;
        }
        callback = statusChanged_;
    }

    if (!sessionId.empty()) {
        host_.release_session(sessionId, reason);
    }
    StopMediaThread(mediaThread);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shouldCleanupMedia) {
            mediaConsumer_.reset();
            if (mediaCore_) {
                mediaCore_->stop();
                mediaCore_.reset();
            }
        }
    }
    NotifyStatusChanged(std::move(callback));
    return {
        {"accepted", true},
        {"statusCode", static_cast<std::uint16_t>(axtp::ErrorCode::Success)},
        {"provider", kProviderName},
        {"reason", reason},
    };
}

int EmbeddedAxentSource::Run()
{
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [this]() { return stopping_; });
    return 0;
}

void EmbeddedAxentSource::Shutdown()
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex_);
    StatusChangedCallback callback;
    std::thread mediaThread;
    std::string sessionId;
    bool stopHost = false;
    bool shouldCleanupMedia = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ && !initialized_ && !LeaseAcquired(lease_) && !host_.running() &&
            !mediaThread_.joinable()) {
            cv_.notify_all();
            return;
        }

        stopping_ = true;
        if (LeaseAcquired(lease_)) {
            sessionId = lease_.session_id;
            lease_ = {};
        }
        StopMediaLoopLocked();
        stopHost = host_.running();
        initialized_ = false;
        callback = statusChanged_;
        mediaThread = std::move(mediaThread_);
        shouldCleanupMedia = true;
    }

    if (!sessionId.empty()) {
        host_.release_session(sessionId, "shutdown");
    }
    if (stopHost) {
        host_.stop();
    }
    StopMediaThread(mediaThread);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shouldCleanupMedia) {
            mediaConsumer_.reset();
            if (mediaCore_) {
                mediaCore_->stop();
                mediaCore_.reset();
            }
        }
    }

    cv_.notify_all();
    NotifyStatusChanged(std::move(callback));
}

void EmbeddedAxentSource::NotifyStatusChanged(StatusChangedCallback callback) const
{
    if (callback) {
        callback();
    }
}

nlohmann::json EmbeddedAxentSource::FlowControlStateLocked() const
{
    const auto bridgeStats = bridge_.Stats();
    return {
        {"supported", true},
        {"source", "hid"},
        {"provider", kProviderName},
        {"mode", "relay-bounded"},
        {"mediaLease", LeaseAcquired(lease_)},
        {"dropMode", "relay-bounded"},
        {"targetRenderFps", nullptr},
        {"inputFps", nullptr},
        {"renderFps", nullptr},
        {"videoQueueFrames", 0},
        {"videoQueueBytes", 0},
        {"videoQueueDepth", 0},
        {"videoQueueLimitFrames", 64},
        {"maxQueueLatencyMs", nullptr},
        {"catchUpRecoveryBufferMs", nullptr},
        {"queueLatencyMs", 0},
        {"frontLateMs", 0},
        {"queueSpanMs", 0},
        {"lateFrameThresholdMs", nullptr},
        {"droppedFrames", 0},
        {"queueDroppedFrames", 0},
        {"lateFrames", 0},
        {"bridgeVideoFrames", bridgeStats.videoFrames},
        {"bridgeAudioFrames", bridgeStats.audioFrames},
        {"bridgeUnsupportedKindDrops", bridgeStats.unsupportedKindDrops},
        {"bridgeUnsupportedCodecDrops", bridgeStats.unsupportedCodecDrops},
    };
}

void EmbeddedAxentSource::MediaLoop()
{
    for (;;) {
        axent::MediaConsumer* consumer = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || !mediaConsumer_) {
                break;
            }
            consumer = mediaConsumer_.get();
        }

        auto frame = consumer->read();
        if (!frame.has_value()) {
            std::this_thread::sleep_for(kMediaPollDelay);
            continue;
        }

        std::optional<AxentMediaPayload> payload;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            payload = bridge_.Convert(*frame);
        }
        if (!payload.has_value()) {
            continue;
        }

        PushMediaPayload(*payload);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++consumedFrames_;
        }
        cv_.notify_all();
    }

    cv_.notify_all();
}

void EmbeddedAxentSource::StopMediaLoopLocked()
{
    stopping_ = true;
    cv_.notify_all();
}

bool EmbeddedAxentSource::StartMediaCoreLocked(const HidAppOptions& options)
{
    if (!startMediaCore_) {
        mediaCore_.reset();
        return true;
    }

    mediaCore_ = std::make_unique<MediaCore>();
    mediaCore_->setRendererAutoStartEnabled(true);

    nearcast::media::MediaRenderHostOptions renderOptions;
    renderOptions.backend = nearcast::media::RenderBackend::MfD3d11;
    renderOptions.h264FeedMode = ToRenderFeedMode(options.h264FeedMode);
    renderOptions.enableVideo = options.enableVideo;
    renderOptions.enableAudio = options.enableAudio;
    renderOptions.startMuted = options.startMuted;
    renderOptions.overlayEnabled = options.enableOverlay;
    renderOptions.overlayMode =
        options.debugUi ? nearcast::media::OverlayMode::Debug : nearcast::media::OverlayMode::Product;
    renderOptions.lazyVideoWindow = !options.debugUi;
    renderOptions.showStatsOverlay = true;
    renderOptions.showIdleStatusScreen = options.debugUi;
    renderOptions.startFullscreen = !options.debugUi;
    renderOptions.deferShowUntilFirstPresent = !options.debugUi;
    renderOptions.muteOnStreamOpen = true;
    renderOptions.allowSurfaceDoubleClickFullscreen = options.debugUi;
    renderOptions.traceMediaFrames = options.debugUi;
    renderOptions.maxVideoPresentFps = options.renderFpsCap;

    MediaCoreOptions coreOptions;
    coreOptions.maxVideoFrames = options.maxVideoFrames;
    coreOptions.flowMode = ToMediaCoreFlowMode(options.flowMode);
    coreOptions.maxQueueLatencyMs = options.maxQueueLatencyMs;
    coreOptions.catchUpRecoveryBufferMs = options.catchUpRecoveryBufferMs;
    if (!mediaCore_->start(renderOptions, coreOptions)) {
        mediaCore_.reset();
        return false;
    }
    mediaCore_->setStatusText("Embedded Axent receiver starting...");
    return true;
}

void EmbeddedAxentSource::PushMediaPayload(const AxentMediaPayload& payload)
{
    MediaPayloadSink sink;
    MediaCore* mediaCore = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sink = mediaPayloadSink_;
        mediaCore = mediaCore_.get();
    }

    if (mediaCore) {
        mediaCore->pushFrame(payload.kind, payload.stream);
    }
    if (sink) {
        sink(payload);
    }
}

nlohmann::json EmbeddedAxentSource::UnsupportedControlResult(const char* reason) const
{
    return {
        {"accepted", false},
        {"statusCode", static_cast<std::uint16_t>(axtp::ErrorCode::NotSupported)},
        {"provider", kProviderName},
        {"reason", reason},
    };
}

} // namespace nearcast::sources
