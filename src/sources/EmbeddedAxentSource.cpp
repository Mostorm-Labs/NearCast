#include "sources/EmbeddedAxentSource.h"

#include <cstdint>
#include <utility>

#include "core/protocol/generated/axtp_ids_generated.h"

namespace nearcast::sources {

namespace {

constexpr char kProviderName[] = "axent-embedded";
constexpr char kClientId[] = "nearcast";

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

} // namespace

EmbeddedAxentSource::EmbeddedAxentSource() = default;

EmbeddedAxentSource::~EmbeddedAxentSource()
{
    Shutdown();
}

HRESULT EmbeddedAxentSource::Initialize(const HidAppOptions&)
{
    StatusChangedCallback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (initialized_) {
            if (!LeaseAcquired(lease_)) {
                const HRESULT hr = AcquireMediaLease(host_, lease_);
                if (FAILED(hr)) {
                    return hr;
                }
            }
            callback = statusChanged_;
        } else {
            stopping_ = false;

            axent::AxentHostOptions hostOptions;
            hostOptions.enable_mock_adapter = true;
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

            initialized_ = true;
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
    const std::string reason = params.is_object() ? params.value("reason", "control-stop") : "control-stop";
    StatusChangedCallback callback;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (LeaseAcquired(lease_)) {
            host_.release_session(lease_.session_id, reason);
            lease_ = {};
        }
        callback = statusChanged_;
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
    StatusChangedCallback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ && !initialized_ && !LeaseAcquired(lease_) && !host_.running()) {
            cv_.notify_all();
            return;
        }

        stopping_ = true;
        if (LeaseAcquired(lease_)) {
            host_.release_session(lease_.session_id, "shutdown");
            lease_ = {};
        }
        host_.stop();
        initialized_ = false;
        callback = statusChanged_;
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
