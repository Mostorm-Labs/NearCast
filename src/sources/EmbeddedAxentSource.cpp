#include "sources/EmbeddedAxentSource.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "Log.h"
#include "axent/adapters/axtp_adapter.hpp"
#include "core/protocol/generated/axtp_ids_generated.h"

namespace nearcast::sources {

namespace {

constexpr char kProviderName[] = "axent-embedded";
constexpr char kClientId[] = "nearcast";
constexpr auto kMediaPollDelay = std::chrono::milliseconds(2);
constexpr auto kStatsTickInterval = std::chrono::seconds(1);
constexpr auto kProductStatsSummaryInterval = std::chrono::seconds(30);
constexpr std::size_t kRelayMaxFrames = 64;
constexpr std::size_t kSubscriptionMaxFrames = 2;
constexpr std::size_t kSubscriptionMaxBytes = 2 * 1024 * 1024;

std::wstring Widen(std::string_view value)
{
    if (value.empty()) {
        return {};
    }

    const int required = MultiByteToWideChar(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (required <= 0) {
        return std::wstring(value.begin(), value.end());
    }

    std::wstring output(static_cast<std::size_t>(required), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), output.data(), required);
    return output;
}

void LogUtf8(std::string_view line,
             Log::LogLevel level = Log::LogLevel::Info,
             Log::LogCategory category = Log::LogCategory::Hid)
{
    if (!Log::Enabled(level, category)) {
        return;
    }
    const std::wstring wide = Widen(line);
    Log::Write(level, category, L"%s", wide.c_str());
}

std::uint64_t DeltaCounter(std::uint64_t current, std::uint64_t previous)
{
    return current >= previous ? current - previous : current;
}

std::uint64_t PerSecond(std::uint64_t delta, double elapsedSeconds)
{
    if (elapsedSeconds <= 0.0) {
        return 0;
    }
    return static_cast<std::uint64_t>((static_cast<double>(delta) / elapsedSeconds) + 0.5);
}

const char* FlowModeName(MediaCoreFlowMode mode)
{
    switch (mode) {
    case MediaCoreFlowMode::Off:
        return "off";
    case MediaCoreFlowMode::Realtime:
        return "realtime";
    case MediaCoreFlowMode::Conservative:
    default:
        return "conservative";
    }
}

const char* MediaDeliveryModeName(HidMediaDeliveryMode mode)
{
    switch (mode) {
    case HidMediaDeliveryMode::Push:
        return "push";
    case HidMediaDeliveryMode::PushAsync:
        return "push-async";
    case HidMediaDeliveryMode::Relay:
        return "relay";
    case HidMediaDeliveryMode::Auto:
        return "auto";
    default:
        return "push";
    }
}

const char* SubscriptionDispatchName(HidMediaDeliveryMode mode, bool hasSubscription)
{
    if (!hasSubscription) {
        return "none";
    }
    return mode == HidMediaDeliveryMode::PushAsync ? "async-queued" : "direct";
}

const char* DropModeName(bool hasSubscription, bool hasConsumer, HidMediaDeliveryMode mode)
{
    if (hasSubscription) {
        return mode == HidMediaDeliveryMode::PushAsync ? "push-async-latest+media-core" : "push-direct+media-core";
    }
    if (hasConsumer) {
        return "relay-bounded+media-core";
    }
    return "off";
}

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

MediaCoreAvSyncMode ToMediaCoreAvSyncMode(HidAvSyncMode mode)
{
    return mode == HidAvSyncMode::AudioMaster
        ? MediaCoreAvSyncMode::AudioMaster
        : MediaCoreAvSyncMode::Independent;
}

const char* MediaCoreAvSyncModeName(MediaCoreAvSyncMode mode)
{
    switch (mode) {
    case MediaCoreAvSyncMode::AudioMaster:
        return "audio-master";
    case MediaCoreAvSyncMode::Independent:
    default:
        return "independent";
    }
}

const char* HidSilentAudioPolicyName(HidSilentAudioPolicy policy)
{
    switch (policy) {
    case HidSilentAudioPolicy::Recover:
        return "recover";
    case HidSilentAudioPolicy::Observe:
    default:
        return "observe";
    }
}

std::string Narrow(const std::wstring& value)
{
    if (value.empty()) {
        return {};
    }

    const int required = WideCharToMultiByte(
        CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        return {};
    }

    std::string output(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), output.data(), required, nullptr, nullptr);
    return output;
}

axent::AxentHostOptions DefaultHostOptions()
{
    axent::AxentHostOptions hostOptions;
    hostOptions.enable_mock_adapter = false;
    hostOptions.enable_axtp_adapter = true;
    hostOptions.axtp = axent::AxtpAdapter::na20_defaults();
    return hostOptions;
}

axent::AxentHostOptions HostOptionsFromAppOptions(const HidAppOptions& options)
{
    axent::AxentHostOptions hostOptions = DefaultHostOptions();
    auto& selector = hostOptions.axtp.selector;
    selector.vendor_id = static_cast<std::uint16_t>(options.vid);
    selector.product_id = static_cast<std::uint16_t>(options.pid);
    selector.usage_page = static_cast<std::uint16_t>(options.usagePage);
    selector.usage = static_cast<std::uint16_t>(options.usage);
    selector.report_id = static_cast<std::uint8_t>(options.reportId);
    selector.input_report_size = options.inputReportSize;
    selector.output_report_size = options.outputReportSize;
    selector.read_buffer_size = options.readBufferSize;
    selector.max_reports_per_poll = options.maxReportsPerPoll;
    selector.path = Narrow(options.path);
    selector.serial_number = Narrow(options.serial);
    return hostOptions;
}

std::optional<std::uint32_t> JsonU32Strict(const nlohmann::json& body, const char* key)
{
    if (!body.is_object() || !body.contains(key)) {
        return std::nullopt;
    }
    const auto& value = body[key];
    if (value.is_number_unsigned()) {
        const auto raw = value.get<std::uint64_t>();
        if (raw <= static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max())) {
            return static_cast<std::uint32_t>(raw);
        }
        return std::nullopt;
    }
    if (value.is_number_integer()) {
        const auto raw = value.get<std::int64_t>();
        if (raw >= 0 && raw <= static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max())) {
            return static_cast<std::uint32_t>(raw);
        }
    }
    return std::nullopt;
}

} // namespace

class EmbeddedAxentSource::MediaSubscriptionSink final : public axent::IMediaFrameSink {
public:
    explicit MediaSubscriptionSink(EmbeddedAxentSource& owner)
        : owner_(owner)
    {
    }

    void on_media_frame(axent::MediaFrame frame) override
    {
        owner_.HandleMediaFrame(std::move(frame));
    }

    void on_media_event(axent::MediaEvent event) override
    {
        owner_.HandleMediaEvent(event);
    }

private:
    EmbeddedAxentSource& owner_;
};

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
        if (initialized_ && mediaThread_.joinable() && !mediaConsumer_ && !mediaSubscription_) {
            staleMediaThread = std::move(mediaThread_);
        }
    }
    StopMediaThread(staleMediaThread);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (initialized_) {
            options_ = options;
            if (!LeaseAcquired(lease_)) {
                const HRESULT hr = AcquireMediaLease(host_, lease_);
                if (FAILED(hr)) {
                    return hr;
                }
                std::string failureReason;
                if (!StartMediaPathLocked(options, failureReason)) {
                    const std::string sessionId = lease_.session_id;
                    lease_ = {};
                    host_.release_session(sessionId, failureReason);
                    return E_FAIL;
                }
                stopping_ = false;
                hasLastRuntimeStats_ = false;
                lastConsumedFrames_ = consumedFrames_;
                lastBridgeStats_ = {};
                lastRelayStats_ = {};
                lastSubscriptionStats_ = {};
                lastTransportDiagnostics_ = {};
                lastCoreStats_ = {};
                LogRuntimeStatsLocked(std::chrono::steady_clock::now());
                mediaThread_ = std::thread(&EmbeddedAxentSource::MediaLoop, this);
            }
            callback = statusChanged_;
        } else {
            stopping_ = false;
            options_ = options;
            hasLastRuntimeStats_ = false;
            nextProductStatsSummary_ = {};

            axent::AxentHostOptions hostOptions =
                hostOptionsOverride_.has_value() ? *hostOptionsOverride_ : HostOptionsFromAppOptions(options);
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

            std::string failureReason;
            if (!StartMediaPathLocked(options, failureReason)) {
                const std::string sessionId = lease_.session_id;
                lease_ = {};
                host_.release_session(sessionId, failureReason);
                host_.stop();
                stopping_ = true;
                return E_FAIL;
            }

            initialized_ = true;
            LogRuntimeStatsLocked(std::chrono::steady_clock::now());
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
    const auto bridgeStats = bridge_.Stats();
    MediaCoreStats coreStats;
    if (mediaCore_) {
        coreStats = mediaCore_->stats();
    }
    const bool rendering = acquired &&
        (consumedFrames_ != 0 || coreStats.videoReceived != 0 || coreStats.audioReceived != 0);
    const char* receiverPhase = !initialized_ ? "stopped" : (rendering ? "rendering" : (acquired ? "ready" : "idle"));
    const char* sessionState = rendering ? "casting" : (acquired ? "ready" : "idle");
    const std::uint32_t activeStreams =
        (bridgeStats.videoFrames != 0 ? 1U : 0U) + (bridgeStats.audioFrames != 0 ? 1U : 0U);
    const auto flow = FlowControlStateLocked();
    const auto transport = host_.transport_diagnostics();

    return {
        {"receiver", {
            {"role", "receiver"},
            {"protocols", nlohmann::json::array({"hid"})},
            {"state", initialized_ ? "ready" : "disabled"},
            {"receiverPhase", receiverPhase},
        }},
        {"session", {
            {"protocol", "hid"},
            {"provider", kProviderName},
            {"sessionId", acquired ? nlohmann::json(lease_.session_id) : nlohmann::json(nullptr)},
            {"deviceId", acquired ? nlohmann::json(lease_.device_id) : nlohmann::json(nullptr)},
            {"receiverPhase", receiverPhase},
            {"sessionState", sessionState},
            {"activeStreams", activeStreams},
        }},
        {"pinCode", PinCodeConfig(false)},
        {"audio", {
            {"enabled", options_.enableAudio},
            {"muted", mediaCore_ ? mediaCore_->isMuted() : options_.startMuted},
            {"effectivePlayback", options_.enableAudio && !(mediaCore_ ? mediaCore_->isMuted() : options_.startMuted)},
            {"audioDelayMs", mediaCore_ ? mediaCore_->audioDelayMs() : options_.audioDelayMs},
            {"supportsAudioDelay", true},
            {"defaultAudioDelayMs", 0},
            {"maxAudioDelayMs", 1000},
            {"silentAudioPolicy", HidSilentAudioPolicyName(options_.silentAudioPolicy)},
        }},
        {"window", {
            {"hasWindow", mediaCore_ ? mediaCore_->hasVideoWindow() : false},
            {"visible", mediaCore_ ? mediaCore_->hasVideoWindow() : false},
            {"mode", options_.debugUi ? "windowed" : "fullscreen"},
            {"fullscreen", !options_.debugUi && mediaCore_ && mediaCore_->hasVideoWindow()},
            {"alwaysOnTop", false},
        }},
        {"backend", {
            {"backendType", kProviderName},
            {"state", receiverPhase},
            {"connected", acquired},
            {"deviceId", lease_.device_id},
            {"sessionId", acquired ? nlohmann::json(lease_.session_id) : nlohmann::json(nullptr)},
            {"hostRunning", host_.running()},
            {"transportOpen", transport.open},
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

nlohmann::json EmbeddedAxentSource::SetAudioDelayFromControl(nlohmann::json params)
{
    constexpr std::uint32_t kMaxAudioDelayMs = 1000;
    if (!params.is_object() || !params.contains("audioDelayMs")) {
        return {
            {"accepted", false},
            {"statusCode", static_cast<std::uint16_t>(axtp::ErrorCode::InvalidArgument)},
            {"reason", "audioDelayMs must be an integer in range 0..1000"},
        };
    }

    const auto delayMs = JsonU32Strict(params, "audioDelayMs");
    if (!delayMs.has_value() || *delayMs > kMaxAudioDelayMs) {
        return {
            {"accepted", false},
            {"statusCode", static_cast<std::uint16_t>(axtp::ErrorCode::InvalidArgument)},
            {"reason", "audioDelayMs must be an integer in range 0..1000"},
        };
    }

    StatusChangedCallback callback;
    nlohmann::json response;
    std::uint32_t previous = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        previous = mediaCore_ ? mediaCore_->audioDelayMs() : options_.audioDelayMs;
        options_.audioDelayMs = *delayMs;
        if (mediaCore_) {
            mediaCore_->setAudioDelayMs(*delayMs);
        }
        callback = statusChanged_;
        response = {
            {"accepted", true},
            {"enabled", options_.enableAudio},
            {"muted", mediaCore_ ? mediaCore_->isMuted() : options_.startMuted},
            {"effectivePlayback", options_.enableAudio && !(mediaCore_ ? mediaCore_->isMuted() : options_.startMuted)},
            {"audioDelayMs", mediaCore_ ? mediaCore_->audioDelayMs() : options_.audioDelayMs},
            {"previousAudioDelayMs", previous},
            {"supportsAudioDelay", true},
            {"defaultAudioDelayMs", 0},
            {"maxAudioDelayMs", kMaxAudioDelayMs},
            {"silentAudioPolicy", HidSilentAudioPolicyName(options_.silentAudioPolicy)},
        };
    }

    LogUtf8("Embedded Axent audio delay changed previous=" + std::to_string(previous) +
        " audioDelayMs=" + std::to_string(*delayMs));
    NotifyStatusChanged(std::move(callback));
    return response;
}

nlohmann::json EmbeddedAxentSource::SetWindowStateFromControl(nlohmann::json params)
{
    if (!params.is_object() || !params.contains("alwaysOnTop") || !params["alwaysOnTop"].is_boolean()) {
        return {
            {"accepted", false},
            {"statusCode", static_cast<std::uint16_t>(axtp::ErrorCode::InvalidArgument)},
            {"reason", "alwaysOnTop must be a boolean; true raises the HID render window once"},
        };
    }

    const bool requestRaise = params["alwaysOnTop"].get<bool>();
    StatusChangedCallback callback;
    nlohmann::json response;
    bool accepted = true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (requestRaise && !mediaCore_) {
            accepted = false;
        }
        if (requestRaise && mediaCore_) {
            mediaCore_->raiseWindowOnce();
            callback = statusChanged_;
        }
        const bool hasWindow = mediaCore_ ? mediaCore_->hasVideoWindow() : false;
        response = {
            {"accepted", accepted},
            {"source", "hid"},
            {"action", requestRaise ? "raise-once" : "none"},
            {"statusCode", accepted ? static_cast<std::uint16_t>(axtp::ErrorCode::Success)
                : static_cast<std::uint16_t>(axtp::ErrorCode::Unavailable)},
            {"hasWindow", hasWindow},
            {"visible", hasWindow},
            {"mode", options_.debugUi ? "windowed" : "fullscreen"},
            {"fullscreen", !options_.debugUi && hasWindow},
            {"alwaysOnTop", false},
        };
    }

    if (requestRaise && accepted) {
        LogUtf8("Embedded Axent window raise-once requested from control plane");
        NotifyStatusChanged(std::move(callback));
    }
    return response;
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
            mediaSubscription_.reset();
            mediaConsumer_.reset();
            if (mediaCore_) {
                mediaCore_->stop();
                mediaCore_.reset();
            }
        }
        hasLastRuntimeStats_ = false;
        lastConsumedFrames_ = 0;
        lastBridgeStats_ = {};
        lastRelayStats_ = {};
        lastSubscriptionStats_ = {};
        lastTransportDiagnostics_ = {};
        lastCoreStats_ = {};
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
            mediaSubscription_.reset();
            mediaConsumer_.reset();
            if (mediaCore_) {
                mediaCore_->stop();
                mediaCore_.reset();
            }
        }
        hasLastRuntimeStats_ = false;
        lastConsumedFrames_ = 0;
        lastBridgeStats_ = {};
        lastRelayStats_ = {};
        lastSubscriptionStats_ = {};
        lastTransportDiagnostics_ = {};
        lastCoreStats_ = {};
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
    const axent::MediaRelayStats relayStats = mediaConsumer_ ? mediaConsumer_->stats() : axent::MediaRelayStats{};
    const axent::MediaDeliveryStats subscriptionStats =
        mediaSubscription_ ? mediaSubscription_->stats() : axent::MediaDeliveryStats{};
    const axent::TransportDiagnostics transport = host_.transport_diagnostics();
    const char* deliveryMode = mediaSubscription_ ? "push" : (mediaConsumer_ ? "relay" : "off");
    const char* subscriptionDispatch =
        SubscriptionDispatchName(options_.mediaDeliveryMode, mediaSubscription_ != nullptr);
    MediaCoreStats coreStats;
    MediaCoreOptions coreOptions;
    std::uint32_t targetRenderFps = options_.renderFpsCap;
    std::uint32_t effectiveVideoQueueLimit = options_.maxVideoFrames;
    if (mediaCore_) {
        coreStats = mediaCore_->stats();
        coreOptions = mediaCore_->flowOptions();
        targetRenderFps = mediaCore_->maxVideoPresentFps();
        effectiveVideoQueueLimit = mediaCore_->maxVideoFrames();
    } else {
        coreOptions.flowMode = ToMediaCoreFlowMode(options_.flowMode);
        coreOptions.maxVideoFrames = options_.maxVideoFrames;
        coreOptions.maxQueueLatencyMs = options_.maxQueueLatencyMs;
        coreOptions.catchUpRecoveryBufferMs = options_.catchUpRecoveryBufferMs;
    }
    const auto droppedFrames = coreStats.videoQueueDropped + coreStats.videoLateDropped;
    return {
        {"supported", true},
        {"source", "hid"},
        {"provider", kProviderName},
        {"mode", FlowModeName(coreOptions.flowMode)},
        {"mediaLease", LeaseAcquired(lease_)},
        {"configuredDeliveryMode", MediaDeliveryModeName(options_.mediaDeliveryMode)},
        {"deliveryMode", deliveryMode},
        {"subscriptionDispatch", subscriptionDispatch},
        {"dropMode", DropModeName(mediaSubscription_ != nullptr, mediaConsumer_ != nullptr, options_.mediaDeliveryMode)},
        {"targetRenderFps", targetRenderFps},
        {"inputFps", nullptr},
        {"renderFps", nullptr},
        {"overlayEnabled", options_.enableOverlay},
        {"videoQueueFrames", coreStats.currentVideoQueueFrames},
        {"videoQueueBytes", coreStats.currentVideoQueueBytes},
        {"videoQueueDepth", coreStats.maxVideoQueueFrames},
        {"videoQueueLimitFrames", effectiveVideoQueueLimit},
        {"maxObservedVideoQueueFrames", coreStats.maxVideoQueueFrames},
        {"maxQueueLatencyMs", coreOptions.maxQueueLatencyMs},
        {"catchUpRecoveryBufferMs", coreOptions.catchUpRecoveryBufferMs},
        {"queueLatencyMs", coreStats.queueLatencyMs},
        {"frontLateMs", coreStats.frontLateMs},
        {"queueSpanMs", coreStats.queueSpanMs},
        {"lateFrameThresholdMs", nullptr},
        {"droppedFrames", droppedFrames},
        {"queueDroppedFrames", coreStats.videoQueueDropped},
        {"lateFrames", coreStats.videoLateDropped},
        {"resyncs", coreStats.videoResyncs},
        {"catchUps", coreStats.catchUps},
        {"lastCatchUpDroppedFrames", coreStats.lastCatchUpDroppedFrames},
        {"lastCatchUpDroppedBytes", coreStats.lastCatchUpDroppedBytes},
        {"lastCatchUpLateMs", coreStats.lastCatchUpLateMs},
        {"lastCatchUpQueueSpanMs", coreStats.lastCatchUpQueueSpanMs},
        {"waitingForVideoKeyframe", coreStats.waitingForVideoKeyframe},
        {"lateKeyframeRebases", coreStats.lateKeyframeRebases},
        {"videoKeyframes", coreStats.videoKeyframes},
        {"lastKeyframeIntervalMs", coreStats.lastKeyframeIntervalMs},
        {"maxKeyframeIntervalMs", coreStats.maxKeyframeIntervalMs},
        {"lastKeyframeBytes", coreStats.lastKeyframeBytes},
        {"maxKeyframeBytes", coreStats.maxKeyframeBytes},
        {"slowVideoDeliveries", coreStats.slowVideoDeliveries},
        {"lastVideoDeliveryMs", coreStats.lastVideoDeliveryMs},
        {"maxVideoDeliveryMs", coreStats.maxVideoDeliveryMs},
        {"lastLateDropMs", coreStats.lastLateDropMs},
        {"maxLateDropMs", coreStats.maxLateDropMs},
        {"lastLateKeyframeRebaseMs", coreStats.lastLateKeyframeRebaseMs},
        {"maxLateKeyframeRebaseMs", coreStats.maxLateKeyframeRebaseMs},
        {"lastLateDropQueueFrames", coreStats.lastLateDropQueueFrames},
        {"lastLateDropBytes", coreStats.lastLateDropBytes},
        {"lastLateDropCursor", coreStats.lastLateDropCursor},
        {"lastLateDropKeyframe", coreStats.lastLateDropKeyframe},
        {"mediaCoreVideoReceived", coreStats.videoReceived},
        {"mediaCoreAudioReceived", coreStats.audioReceived},
        {"mediaCoreVideoDelivered", coreStats.videoDelivered},
        {"mediaCoreAudioDelivered", coreStats.audioDelivered},
        {"lastVideoAgeMs", coreStats.lastVideoAgeMs},
        {"lastAudioAgeMs", coreStats.lastAudioAgeMs},
        {"lastVideoCursor", coreStats.hasVideoCursor ? nlohmann::json(coreStats.lastVideoCursor) : nlohmann::json(nullptr)},
        {"lastAudioCursor", coreStats.hasAudioCursor ? nlohmann::json(coreStats.lastAudioCursor) : nlohmann::json(nullptr)},
        {"avDeltaUs", coreStats.hasAvDelta ? nlohmann::json(coreStats.lastAvDeltaUs) : nlohmann::json(nullptr)},
        {"audioDelayMs", coreStats.audioDelayMs},
        {"audioDelayBufferedBytes", coreStats.audioDelayBufferedBytes},
        {"audioDelayBufferedMs", coreStats.audioDelayBufferedMs},
        {"audioDelayActualMs", coreStats.audioDelayActualMs},
        {"audioDelayTargetBytes", coreStats.audioDelayTargetBytes},
        {"audioDelayTargetMs", coreStats.audioDelayTargetMs},
        {"audioDelayBacklogBytes", coreStats.audioDelayBacklogBytes},
        {"audioDelayBacklogMs", coreStats.audioDelayBacklogMs},
        {"audioDelayMaxBufferedBytes", coreStats.audioDelayMaxBufferedBytes},
        {"audioDelayMaxBufferedMs", coreStats.audioDelayMaxBufferedMs},
        {"audioDelayQueueCapBytes", coreStats.audioDelayQueueCapBytes},
        {"audioDelayQueueCapMs", coreStats.audioDelayQueueCapMs},
        {"audioDelayMaxObservedBufferedBytes", coreStats.audioDelayMaxObservedBufferedBytes},
        {"audioDelayMaxObservedBufferedMs", coreStats.audioDelayMaxObservedBufferedMs},
        {"audioDelayTrimDrops", coreStats.audioDelayTrimDrops},
        {"audioDelayTrimmedBytes", coreStats.audioDelayTrimmedBytes},
        {"audioDelayPrimed", coreStats.audioDelayPrimed},
        {"audioDelayBacklogActive", coreStats.audioDelayBacklogActive},
        {"audioWasapiOverflowActive", coreStats.audioWasapiOverflowActive},
        {"audioWasapiOverflowDropsTotal", coreStats.audioWasapiOverflowDropsTotal},
        {"avSyncMode", MediaCoreAvSyncModeName(coreStats.avSyncMode)},
        {"latestPacketAvDeltaUs", coreStats.hasLatestPacketAvDelta ? nlohmann::json(coreStats.latestPacketAvDeltaUs) : nlohmann::json(nullptr)},
        {"mediaAvDeltaUs", coreStats.hasMediaAvDelta ? nlohmann::json(coreStats.mediaAvDeltaUs) : nlohmann::json(nullptr)},
        {"audioClockDriftPpm", coreStats.audioClockStatsValid ? nlohmann::json(coreStats.audioClockDriftPpm) : nlohmann::json(nullptr)},
        {"audioClockStatsValid", coreStats.audioClockStatsValid},
        {"audioPlaybackClockValid", coreStats.audioPlaybackClockValid},
        {"audioMasterFallback", coreStats.audioMasterFallback},
        {"audioPlaybackMediaUs", coreStats.audioPlaybackClockValid ? nlohmann::json(coreStats.audioPlaybackMediaUs) : nlohmann::json(nullptr)},
        {"lastAudioMediaUs", coreStats.lastAudioMediaUs},
        {"lastVideoMediaUs", coreStats.lastVideoMediaUs},
        {"silentAudioPolicy", HidSilentAudioPolicyName(options_.silentAudioPolicy)},
        {"relayPublishedFrames", relayStats.published_frames},
        {"relayReadFrames", relayStats.read_frames},
        {"relayDroppedFrames", relayStats.dropped_frames},
        {"relayDroppedBytes", relayStats.dropped_bytes},
        {"relayQueuedFrames", relayStats.queued_frames},
        {"relayQueuedBytes", relayStats.queued_bytes},
        {"relayQueueLimitFrames", kRelayMaxFrames},
        {"subscriptionReceivedFrames", subscriptionStats.received_frames},
        {"subscriptionDeliveredFrames", subscriptionStats.delivered_frames},
        {"subscriptionDroppedFrames", subscriptionStats.dropped_frames},
        {"subscriptionDroppedBytes", subscriptionStats.dropped_bytes},
        {"subscriptionQueuedFrames", subscriptionStats.queued_frames},
        {"subscriptionQueuedBytes", subscriptionStats.queued_bytes},
        {"subscriptionQueueLimitFrames", kSubscriptionMaxFrames},
        {"consumedFrames", consumedFrames_},
        {"bridgeVideoFrames", bridgeStats.videoFrames},
        {"bridgeAudioFrames", bridgeStats.audioFrames},
        {"bridgeUnsupportedKindDrops", bridgeStats.unsupportedKindDrops},
        {"bridgeUnsupportedCodecDrops", bridgeStats.unsupportedCodecDrops},
        {"hidConnected", transport.open},
        {"hidQueuedReports", transport.queued_reports},
        {"hidReadReports", transport.read_reports},
        {"hidWriteReports", transport.write_reports},
        {"hidReadErrors", transport.read_errors},
        {"hidWriteErrors", transport.write_errors},
        {"hidDroppedReportIds", transport.dropped_reports},
        {"hidLastDeviceEvent", transport.last_event},
        {"transportOpen", transport.open},
        {"transportQueuedReports", transport.queued_reports},
        {"transportReadReports", transport.read_reports},
        {"transportWriteReports", transport.write_reports},
        {"transportReadErrors", transport.read_errors},
        {"transportWriteErrors", transport.write_errors},
        {"transportDroppedReports", transport.dropped_reports},
        {"transportNegotiatedInputReportSize", transport.negotiated_input_report_size},
        {"transportNegotiatedOutputReportSize", transport.negotiated_output_report_size},
        {"transportReadBufferSize", transport.read_buffer_size},
        {"transportPreferredFrameSize", transport.preferred_frame_size},
        {"transportLastEvent", transport.last_event},
    };
}

void EmbeddedAxentSource::MediaLoop()
{
    auto nextStatsTick = std::chrono::steady_clock::now() + kStatsTickInterval;
    for (;;) {
        axent::MediaConsumer* consumer = nullptr;
        bool subscriptionActive = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || (!mediaConsumer_ && !mediaSubscription_)) {
                break;
            }
            subscriptionActive = mediaSubscription_ != nullptr;
            consumer = mediaConsumer_.get();
        }

        if (subscriptionActive) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= nextStatsTick) {
                std::lock_guard<std::mutex> lock(mutex_);
                LogRuntimeStatsLocked(now);
                nextStatsTick = now + kStatsTickInterval;
            }
            std::this_thread::sleep_for(kStatsTickInterval / 4);
            continue;
        }

        if (consumer == nullptr) {
            break;
        }

        auto frame = consumer->read();
        if (!frame.has_value()) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= nextStatsTick) {
                std::lock_guard<std::mutex> lock(mutex_);
                LogRuntimeStatsLocked(now);
                nextStatsTick = now + kStatsTickInterval;
            }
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
            const auto now = std::chrono::steady_clock::now();
            if (now >= nextStatsTick) {
                LogRuntimeStatsLocked(now);
                nextStatsTick = now + kStatsTickInterval;
            }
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

bool EmbeddedAxentSource::StartMediaPathLocked(const HidAppOptions& options, std::string& failureReason)
{
    stopping_ = false;
    if (!StartMediaCoreLocked(options)) {
        StopMediaLoopLocked();
        mediaSubscription_.reset();
        mediaConsumer_.reset();
        failureReason = "media-core-start-failed";
        return false;
    }

    const bool tryPush = options.mediaDeliveryMode == HidMediaDeliveryMode::Push ||
        options.mediaDeliveryMode == HidMediaDeliveryMode::PushAsync ||
        options.mediaDeliveryMode == HidMediaDeliveryMode::Auto;
    if (tryPush) {
        axent::MediaSubscriptionOptions subscriptionOptions;
        subscriptionOptions.delivery_mode = axent::MediaDeliveryMode::LatestDecodable;
        subscriptionOptions.dispatch = options.mediaDeliveryMode == HidMediaDeliveryMode::PushAsync
            ? axent::MediaSubscriptionDispatch::AsyncQueued
            : axent::MediaSubscriptionDispatch::Direct;
        subscriptionOptions.max_frames = kSubscriptionMaxFrames;
        subscriptionOptions.max_bytes = kSubscriptionMaxBytes;
        mediaSubscription_ = host_.subscribe_media(
            lease_.session_id,
            std::make_shared<MediaSubscriptionSink>(*this),
            subscriptionOptions);
        if (mediaSubscription_) {
            mediaConsumer_.reset();
            if (mediaCore_) {
                mediaCore_->setStatusText("Embedded Axent receiver ready.");
            }
            return true;
        }

        if (options.mediaDeliveryMode == HidMediaDeliveryMode::Push ||
            options.mediaDeliveryMode == HidMediaDeliveryMode::PushAsync) {
            StopMediaLoopLocked();
            if (mediaCore_) {
                mediaCore_->stop();
                mediaCore_.reset();
            }
            failureReason = "media-subscription-unavailable";
            return false;
        }
    }

    axent::MediaRelayOptions relayOptions;
    relayOptions.max_frames = kRelayMaxFrames;
    mediaConsumer_ = host_.create_media_consumer(lease_.session_id, relayOptions);
    if (!mediaConsumer_) {
        StopMediaLoopLocked();
        if (mediaCore_) {
            mediaCore_->stop();
            mediaCore_.reset();
        }
        failureReason = "media-consumer-unavailable";
        return false;
    }
    if (mediaCore_) {
        mediaCore_->setStatusText("Embedded Axent receiver ready.");
    }
    return true;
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
    renderOptions.audioDelayMs = options.audioDelayMs;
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
    renderOptions.mediaDiagnostics = options.mediaDiagnostics;
    renderOptions.maxVideoPresentFps = options.renderFpsCap;

    MediaCoreOptions coreOptions;
    coreOptions.maxVideoFrames = options.maxVideoFrames;
    coreOptions.flowMode = ToMediaCoreFlowMode(options.flowMode);
    coreOptions.avSyncMode = ToMediaCoreAvSyncMode(options.avSyncMode);
    coreOptions.maxQueueLatencyMs = options.maxQueueLatencyMs;
    coreOptions.catchUpRecoveryBufferMs = options.catchUpRecoveryBufferMs;
    if (!mediaCore_->start(renderOptions, coreOptions)) {
        mediaCore_.reset();
        return false;
    }
    mediaCore_->setStatusText("Embedded Axent receiver starting...");
    UpdateStatsOverlayLocked();
    return true;
}

void EmbeddedAxentSource::HandleMediaFrame(axent::MediaFrame frame)
{
    std::optional<AxentMediaPayload> payload;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || !mediaSubscription_) {
            return;
        }
        payload = bridge_.Convert(frame);
    }
    if (!payload.has_value()) {
        return;
    }

    PushMediaPayload(*payload);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++consumedFrames_;
        const auto now = std::chrono::steady_clock::now();
        if (!hasLastRuntimeStats_ ||
            now - lastRuntimeStatsTime_ >= kStatsTickInterval) {
            LogRuntimeStatsLocked(now);
        }
    }
    cv_.notify_all();
}

void EmbeddedAxentSource::HandleMediaEvent(axent::MediaEvent event)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (event.kind == axent::MediaEventKind::Dropped) {
        LogRuntimeStatsLocked(std::chrono::steady_clock::now());
    }
    cv_.notify_all();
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

void EmbeddedAxentSource::UpdateStatsOverlayLocked() const
{
    if (!mediaCore_) {
        return;
    }

    const bool acquired = LeaseAcquired(lease_);
    const auto bridgeStats = bridge_.Stats();
    const axent::MediaRelayStats relayStats = mediaConsumer_ ? mediaConsumer_->stats() : axent::MediaRelayStats{};
    const axent::MediaDeliveryStats subscriptionStats =
        mediaSubscription_ ? mediaSubscription_->stats() : axent::MediaDeliveryStats{};
    const axent::TransportDiagnostics transport = host_.transport_diagnostics();
    const MediaCoreStats coreStats = mediaCore_->stats();
    const char* deliveryMode = mediaSubscription_ ? "push" : (mediaConsumer_ ? "relay" : "off");
    const char* subscriptionDispatch =
        SubscriptionDispatchName(options_.mediaDeliveryMode, mediaSubscription_ != nullptr);

    std::ostringstream status;
    status << "Embedded Axent HID\n";
    status << "delivery: " << deliveryMode << " (configured "
           << MediaDeliveryModeName(options_.mediaDeliveryMode)
           << ", dispatch " << subscriptionDispatch << ")\n";
    status << "sid: " << (acquired ? lease_.session_id : std::string("<none>")) << "\n";
    status << "device: " << (acquired ? lease_.device_id : std::string("<none>")) << "\n";
    status << "bridge v/a: " << bridgeStats.videoFrames << "/" << bridgeStats.audioFrames
           << " drops kind/codec: " << bridgeStats.unsupportedKindDrops << "/"
           << bridgeStats.unsupportedCodecDrops << "\n";
    status << "push q: " << subscriptionStats.queued_frames << "/" << kSubscriptionMaxFrames
           << " recv/del/drop: " << subscriptionStats.received_frames << "/"
           << subscriptionStats.delivered_frames << "/" << subscriptionStats.dropped_frames << "\n";
    status << "relay q: " << relayStats.queued_frames << "/" << kRelayMaxFrames
           << " pub/read/drop: " << relayStats.published_frames << "/"
           << relayStats.read_frames << "/" << relayStats.dropped_frames << "\n";
    status << "core recv v/a: " << coreStats.videoReceived << "/" << coreStats.audioReceived
           << " deliver: " << coreStats.videoDelivered << "/" << coreStats.audioDelivered << "\n";
    status << "core drop q/late: " << coreStats.videoQueueDropped << "/"
           << coreStats.videoLateDropped << " resyncs: " << coreStats.videoResyncs << "\n";
    status << "queue: " << coreStats.currentVideoQueueFrames << " frames, "
           << coreStats.currentVideoQueueBytes << " bytes"
           << " lat q/f/s: " << coreStats.queueLatencyMs << "/"
           << coreStats.frontLateMs << "/" << coreStats.queueSpanMs << " ms\n";
    status << "last v/a age: " << coreStats.lastVideoAgeMs << "/"
           << coreStats.lastAudioAgeMs << " ms";
    if (coreStats.hasAvDelta) {
        status << " av: " << coreStats.lastAvDeltaUs << " us";
    }
    status << "\n";
    status << "audbuf q " << coreStats.audioDelayBufferedMs
           << "/" << coreStats.audioDelayQueueCapMs
           << " d " << coreStats.audioDelayMs
           << "/" << coreStats.audioDelayActualMs
           << " +" << coreStats.audioDelayBacklogMs
           << " trim " << coreStats.audioDelayTrimDrops << "\n";
    status << "sync: " << MediaCoreAvSyncModeName(coreStats.avSyncMode);
    if (coreStats.hasLatestPacketAvDelta) {
        status << " pktAv " << (coreStats.latestPacketAvDeltaUs / 1000) << " ms";
    }
    if (coreStats.hasMediaAvDelta) {
        status << " mediaAv " << (coreStats.mediaAvDeltaUs / 1000) << " ms";
    }
    if (coreStats.audioClockStatsValid) {
        status << " drift " << static_cast<std::int64_t>(coreStats.audioClockDriftPpm) << " ppm";
    }
    if (coreStats.audioMasterFallback) {
        status << " fallback";
    }
    status << "\n";
    status << "hid open/q/read/write/err/drop: "
           << (transport.open ? "true" : "false") << "/"
           << transport.queued_reports << "/"
           << transport.read_reports << "/"
           << transport.write_reports << "/"
           << (transport.read_errors + transport.write_errors) << "/"
           << transport.dropped_reports;
    if (!transport.last_event.empty()) {
        status << "\nlast: " << transport.last_event;
    }

    mediaCore_->setStatsOverlayExtraText(status.str());
}

void EmbeddedAxentSource::LogRuntimeStatsLocked(std::chrono::steady_clock::time_point now)
{
    UpdateStatsOverlayLocked();

    const auto bridgeStats = bridge_.Stats();
    const axent::MediaRelayStats relayStats = mediaConsumer_ ? mediaConsumer_->stats() : axent::MediaRelayStats{};
    const axent::MediaDeliveryStats subscriptionStats =
        mediaSubscription_ ? mediaSubscription_->stats() : axent::MediaDeliveryStats{};
    const axent::TransportDiagnostics transport = host_.transport_diagnostics();
    const char* deliveryMode = mediaSubscription_ ? "push" : (mediaConsumer_ ? "relay" : "off");
    const char* subscriptionDispatch =
        SubscriptionDispatchName(options_.mediaDeliveryMode, mediaSubscription_ != nullptr);
    MediaCoreStats coreStats;
    if (mediaCore_) {
        coreStats = mediaCore_->stats();
    }

    if (!hasLastRuntimeStats_) {
        hasLastRuntimeStats_ = true;
        lastRuntimeStatsTime_ = now;
        nextProductStatsSummary_ = now + kProductStatsSummaryInterval;
        lastConsumedFrames_ = consumedFrames_;
        lastBridgeStats_ = bridgeStats;
        lastRelayStats_ = relayStats;
        lastSubscriptionStats_ = subscriptionStats;
        lastTransportDiagnostics_ = transport;
        lastCoreStats_ = coreStats;
        return;
    }

    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        now - lastRuntimeStatsTime_).count();
    const double elapsedSeconds = static_cast<double>(std::max<std::int64_t>(1, elapsedMs)) / 1000.0;
    const auto consumedDelta = DeltaCounter(consumedFrames_, lastConsumedFrames_);
    const auto bridgeVideoDelta = DeltaCounter(bridgeStats.videoFrames, lastBridgeStats_.videoFrames);
    const auto bridgeAudioDelta = DeltaCounter(bridgeStats.audioFrames, lastBridgeStats_.audioFrames);
    const auto relayDropDelta = DeltaCounter(relayStats.dropped_frames, lastRelayStats_.dropped_frames);
    const auto subscriptionDropDelta =
        DeltaCounter(subscriptionStats.dropped_frames, lastSubscriptionStats_.dropped_frames);
    const auto coreDropDelta = DeltaCounter(
        coreStats.videoQueueDropped + coreStats.videoLateDropped,
        lastCoreStats_.videoQueueDropped + lastCoreStats_.videoLateDropped);
    const auto resyncDelta = DeltaCounter(coreStats.videoResyncs, lastCoreStats_.videoResyncs);
    const auto transportErrorDelta =
        DeltaCounter(transport.read_errors + transport.write_errors,
                     lastTransportDiagnostics_.read_errors + lastTransportDiagnostics_.write_errors);
    const auto transportDroppedDelta =
        DeltaCounter(transport.dropped_reports, lastTransportDiagnostics_.dropped_reports);
    const auto bridgeDropDelta =
        DeltaCounter(bridgeStats.unsupportedKindDrops + bridgeStats.unsupportedCodecDrops,
                     lastBridgeStats_.unsupportedKindDrops + lastBridgeStats_.unsupportedCodecDrops);

    const bool hasAnomaly = relayDropDelta != 0 ||
        subscriptionDropDelta != 0 ||
        coreDropDelta != 0 ||
        resyncDelta != 0 ||
        transportErrorDelta != 0 ||
        transportDroppedDelta != 0 ||
        bridgeDropDelta != 0;
    bool shouldLog = options_.debugUi || hasAnomaly || now >= nextProductStatsSummary_;
    const auto level = options_.debugUi ? Log::LogLevel::Debug : Log::LogLevel::Info;
    if (!Log::Enabled(level, Log::LogCategory::Hid)) {
        shouldLog = false;
    }

    if (shouldLog) {
        std::ostringstream line;
        line << "Embedded Axent runtime stats:"
             << " initialized=" << (initialized_ ? "true" : "false")
             << " lease=" << (LeaseAcquired(lease_) ? "true" : "false")
             << " device=" << (LeaseAcquired(lease_) ? lease_.device_id : std::string("<none>"))
             << " configuredDelivery=" << MediaDeliveryModeName(options_.mediaDeliveryMode)
             << " delivery=" << deliveryMode
             << " dispatch=" << subscriptionDispatch
             << " consumed/s=" << PerSecond(consumedDelta, elapsedSeconds)
             << " bridgeV/A/s=" << PerSecond(bridgeVideoDelta, elapsedSeconds) << "/"
             << PerSecond(bridgeAudioDelta, elapsedSeconds)
             << " bridgeDropKind/Codec=" << bridgeStats.unsupportedKindDrops << "/"
             << bridgeStats.unsupportedCodecDrops
             << " subRecv/Deliver/Drop=" << subscriptionStats.received_frames << "/"
             << subscriptionStats.delivered_frames << "/" << subscriptionStats.dropped_frames
             << " subQueued=" << subscriptionStats.queued_frames
             << " relayPub/Read/Drop=" << relayStats.published_frames << "/"
             << relayStats.read_frames << "/" << relayStats.dropped_frames
             << " relayQueued=" << relayStats.queued_frames
             << " hidOpen=" << (transport.open ? "true" : "false")
             << " hidQueued=" << transport.queued_reports
             << " hidReadReports=" << transport.read_reports
             << " hidWriteReports=" << transport.write_reports
             << " hidErrR/W=" << transport.read_errors << "/" << transport.write_errors
             << " hidDroppedReportIds=" << transport.dropped_reports
             << " coreRecvV/A=" << coreStats.videoReceived << "/" << coreStats.audioReceived
             << " coreDeliverV/A=" << coreStats.videoDelivered << "/" << coreStats.audioDelivered
             << " coreDropQueue/Late=" << coreStats.videoQueueDropped << "/" << coreStats.videoLateDropped
             << " coreResyncs=" << coreStats.videoResyncs
             << " queueFrames=" << coreStats.currentVideoQueueFrames
             << " queueBytes=" << coreStats.currentVideoQueueBytes
             << " queueLatencyMs=" << coreStats.queueLatencyMs
             << " frontLateMs=" << coreStats.frontLateMs
             << " queueSpanMs=" << coreStats.queueSpanMs
             << " lastVideoAgeMs=" << coreStats.lastVideoAgeMs
             << " lastAudioAgeMs=" << coreStats.lastAudioAgeMs
             << " audioDelayMs=" << coreStats.audioDelayMs
             << " audioDelayActualMs=" << coreStats.audioDelayActualMs
             << " audioDelayBufferedMs=" << coreStats.audioDelayBufferedMs
             << " audioDelayBacklogMs=" << coreStats.audioDelayBacklogMs
             << " audioDelayTrimDrops=" << coreStats.audioDelayTrimDrops
             << " avSyncMode=" << MediaCoreAvSyncModeName(coreStats.avSyncMode)
             << " audioMasterFallback=" << (coreStats.audioMasterFallback ? "true" : "false");
        if (coreStats.hasAvDelta) {
            line << " avDeltaUs=" << coreStats.lastAvDeltaUs;
        }
        if (coreStats.hasLatestPacketAvDelta) {
            line << " latestPacketAvDeltaUs=" << coreStats.latestPacketAvDeltaUs;
        }
        if (coreStats.hasMediaAvDelta) {
            line << " mediaAvDeltaUs=" << coreStats.mediaAvDeltaUs;
        }
        if (coreStats.audioClockStatsValid) {
            line << " audioClockDriftPpm=" << coreStats.audioClockDriftPpm;
        }
        if (!transport.last_event.empty()) {
            line << " hidLastEvent=" << transport.last_event;
        }
        LogUtf8(line.str(), level, Log::LogCategory::Hid);
        if (!options_.debugUi) {
            nextProductStatsSummary_ = now + kProductStatsSummaryInterval;
        }
    }

    lastRuntimeStatsTime_ = now;
    lastConsumedFrames_ = consumedFrames_;
    lastBridgeStats_ = bridgeStats;
    lastRelayStats_ = relayStats;
    lastSubscriptionStats_ = subscriptionStats;
    lastTransportDiagnostics_ = transport;
    lastCoreStats_ = coreStats;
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
