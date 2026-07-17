#include "sources/EmbeddedAxentSource.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iomanip>
#include <iterator>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "Log.h"
#include "CastSourceCoordinator.h"
#include "axent/adapters/axtp_adapter.hpp"
#include "axent/control/control_contract.hpp"

#ifndef NEARCAST_VERSION
#define NEARCAST_VERSION L"unknown"
#endif

namespace nearcast::sources {

namespace {

constexpr char kProviderName[] = "axent-embedded";
constexpr char kClientId[] = "nearcast";
constexpr auto kMediaPollDelay = std::chrono::milliseconds(2);
constexpr auto kStatsTickInterval = std::chrono::seconds(1);
constexpr auto kSubscriptionPollDelay = std::chrono::milliseconds(250);
constexpr auto kProductStatsSummaryInterval = std::chrono::seconds(30);
constexpr std::size_t kRelayMaxFrames = 64;
constexpr std::size_t kSubscriptionMaxFrames = 2;
constexpr std::size_t kSubscriptionMaxBytes = 2 * 1024 * 1024;
constexpr std::uint64_t kAutoKeyFrameQueueLatencyMs = 300;
constexpr auto kAutoKeyFrameMinInterval = std::chrono::seconds(3);
constexpr auto kAutoKeyFrameFailureBackoff = std::chrono::seconds(10);
constexpr auto kAutoKeyFrameMinMissingAge = std::chrono::seconds(3);
constexpr auto kHotplugArrivalSettleDelay = std::chrono::milliseconds(250);
constexpr auto kReplacementStreamGap = std::chrono::milliseconds(1500);
constexpr std::int32_t kReplacementSequenceRollback = 8;
constexpr std::uint64_t kReplacementCursorRollbackUs = 250000;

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

std::uint64_t AgeSeconds(std::chrono::steady_clock::time_point eventTime,
                         std::chrono::steady_clock::time_point now)
{
    if (eventTime.time_since_epoch().count() == 0 || now < eventTime) {
        return 0;
    }
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(now - eventTime).count());
}

std::wstring UpperAscii(std::wstring_view value)
{
    std::wstring output(value);
    std::transform(output.begin(), output.end(), output.begin(), [](wchar_t ch) {
        return (ch >= L'a' && ch <= L'z') ? static_cast<wchar_t>(ch - L'a' + L'A') : ch;
    });
    return output;
}

std::wstring HidHotplugNeedle(std::uint32_t vid, std::uint32_t pid)
{
    std::wostringstream stream;
    stream << L"VID_" << std::uppercase << std::hex << std::setw(4) << std::setfill(L'0')
           << static_cast<unsigned>(vid & 0xffffU)
           << L"&PID_" << std::setw(4) << static_cast<unsigned>(pid & 0xffffU);
    return stream.str();
}

bool IsHidHotplugPath(std::wstring_view path, std::uint32_t vid, std::uint32_t pid)
{
    return UpperAscii(path).find(HidHotplugNeedle(vid, pid)) != std::wstring::npos;
}

std::string ShortOverlayText(std::string_view value, std::size_t maxLength = 44)
{
    if (value.size() <= maxLength) {
        return std::string(value);
    }
    if (maxLength <= 3) {
        return std::string(value.substr(0, maxLength));
    }
    std::string output(value.substr(0, maxLength - 3));
    output += "...";
    return output;
}

std::string FormatFixedCompact(double value, int precision)
{
    std::ostringstream stream;
    stream << std::fixed << std::setprecision(precision) << value;
    std::string output = stream.str();
    if (precision > 0) {
        while (!output.empty() && output.back() == '0') {
            output.pop_back();
        }
        if (!output.empty() && output.back() == '.') {
            output.pop_back();
        }
    }
    return output;
}

std::string FormatCompactCount(std::uint64_t value)
{
    if (value < 1000) {
        return std::to_string(value);
    }

    constexpr const char* kUnits[] = {"k", "M", "B", "T"};
    double scaled = static_cast<double>(value) / 1000.0;
    std::size_t unitIndex = 0;
    while (scaled >= 999.5 && unitIndex + 1 < std::size(kUnits)) {
        scaled /= 1000.0;
        ++unitIndex;
    }
    return FormatFixedCompact(scaled, scaled < 10.0 ? 1 : 0) + kUnits[unitIndex];
}

std::string FormatCompactSigned(double value, std::string_view suffix)
{
    if (!std::isfinite(value)) {
        return "n/a";
    }

    const bool negative = value < 0.0;
    double magnitude = std::fabs(value);
    constexpr const char* kUnits[] = {"", "k", "M", "B"};
    std::size_t unitIndex = 0;
    while (magnitude >= 999.5 && unitIndex + 1 < std::size(kUnits)) {
        magnitude /= 1000.0;
        ++unitIndex;
    }

    const int precision = unitIndex == 0 ? 0 : (magnitude < 10.0 ? 1 : 0);
    std::string output = negative ? "-" : "";
    output += FormatFixedCompact(magnitude, precision);
    output += kUnits[unitIndex];
    output += suffix;
    return output;
}

std::string FormatDurationMs(double milliseconds)
{
    if (!std::isfinite(milliseconds)) {
        return "n/a";
    }

    const bool negative = milliseconds < 0.0;
    double magnitude = std::fabs(milliseconds);
    std::string output = negative ? "-" : "";
    if (magnitude < 1000.0) {
        output += std::to_string(static_cast<std::int64_t>(magnitude + 0.5));
        output += "ms";
    } else if (magnitude < 60000.0) {
        const double seconds = magnitude / 1000.0;
        output += FormatFixedCompact(seconds, seconds < 10.0 ? 1 : 0);
        output += "s";
    } else if (magnitude < 3600000.0) {
        output += FormatFixedCompact(magnitude / 60000.0, 1);
        output += "m";
    } else {
        output += FormatFixedCompact(magnitude / 3600000.0, 1);
        output += "h";
    }
    return output;
}

std::string FormatDurationUs(std::int64_t microseconds)
{
    return FormatDurationMs(static_cast<double>(microseconds) / 1000.0);
}

constexpr GUID kGuidDeviceInterfaceHid = {
    0x4d1e55b2,
    0xf16f,
    0x11cf,
    {0x88, 0xcb, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30},
};

const char* MediaKindName(nearcast::media::EncodedMediaKind kind)
{
    return kind == nearcast::media::EncodedMediaKind::Audio ? "audio" : "video";
}

const char* DefaultSourceForKind(nearcast::media::EncodedMediaKind kind)
{
    return kind == nearcast::media::EncodedMediaKind::Audio
        ? "wireless_cast_audio"
        : "wireless_cast_video";
}

const char* StreamProfileForKind(nearcast::media::EncodedMediaKind kind)
{
    return kind == nearcast::media::EncodedMediaKind::Audio ? "media.audio" : "media.video";
}

nearcast::media::EncodedMediaDescriptor MakeEncodedMediaDescriptor(
    const AxentMediaPayload& payload,
    const HidAppOptions& options)
{
    nearcast::media::EncodedMediaDescriptor info;
    info.key = payload.stream.key;
    info.deviceId = payload.deviceId;
    info.kind = payload.kind;
    info.source = DefaultSourceForKind(payload.kind);
    info.codec = payload.codec.empty()
        ? (payload.kind == nearcast::media::EncodedMediaKind::Audio ? "aac" : "h264")
        : payload.codec;
    info.streamProfile = StreamProfileForKind(payload.kind);
    info.cursorUnit = "timestampUs";
    if (payload.kind == nearcast::media::EncodedMediaKind::Audio) {
        info.sampleRate = options.audioSampleRate == 0 ? 48000 : options.audioSampleRate;
        info.channels = options.audioChannels == 0 ? 1 : options.audioChannels;
    }
    return info;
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

bool IsTerminalMediaSourceState(std::string_view state)
{
    return state == "idle" || state == "stopped" || state == "unavailable" ||
        state == "failed";
}

axent::StreamKey ToAxentStreamKey(const nearcast::media::EncodedStreamKey& key)
{
    return {key.sessionId, key.streamId, key.generation};
}

bool ControlStatusAccepted(axent::ControlStatus status)
{
    return status == axent::ControlStatus::Ok || status == axent::ControlStatus::Accepted;
}

constexpr std::uint16_t AxentStatusCode(axent::control::ControlStatus status) noexcept
{
    return static_cast<std::uint16_t>(status.code);
}

axent::control::ControlStatus ProtocolStatusForHostStatus(axent::ControlStatus status) noexcept
{
    switch (status) {
    case axent::ControlStatus::Ok:
    case axent::ControlStatus::Accepted:
        return axent::control::ControlStatus::success();
    case axent::ControlStatus::NotFound:
        return axent::control::ControlStatus::not_supported();
    default:
        return axent::control::ControlStatus::unavailable();
    }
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

HidFlowMode ToHidFlowMode(MediaCoreFlowMode mode)
{
    switch (mode) {
    case MediaCoreFlowMode::Off:
        return HidFlowMode::Off;
    case MediaCoreFlowMode::Realtime:
        return HidFlowMode::Realtime;
    case MediaCoreFlowMode::Conservative:
    default:
        return HidFlowMode::Conservative;
    }
}

std::optional<HidFlowMode> HidFlowModeFromString(std::string_view value)
{
    if (value == "off") {
        return HidFlowMode::Off;
    }
    if (value == "conservative") {
        return HidFlowMode::Conservative;
    }
    if (value == "realtime") {
        return HidFlowMode::Realtime;
    }
    return std::nullopt;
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
    hostOptions.axtp.enable_video = options.enableVideo;
    hostOptions.axtp.enable_audio = options.enableAudio;
    hostOptions.axtp.audio_sample_rate = options.audioSampleRate;
    hostOptions.axtp.audio_channels = options.audioChannels;
    hostOptions.axtp.video_frame_rate = options.videoFrameRate;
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

nlohmann::json VideoStreamParamsStateJson(const axent::VideoStreamParamsState& state)
{
    nlohmann::json result = {
        {"state", axent::video_stream_params_phase_name(state.phase)},
        {"phase", axent::video_stream_params_phase_name(state.phase)},
        {"rollbackApplied", state.rollback_applied},
        {"changedFields", state.changed_fields},
    };
    if (!state.session_id.empty()) {
        result["sessionId"] = state.session_id;
    }
    if (!state.source.empty()) {
        result["source"] = state.source;
    }
    if (state.desired_frame_rate.has_value()) {
        result["desiredFrameRate"] = *state.desired_frame_rate;
    }
    if (state.effective_frame_rate.has_value()) {
        result["effectiveFrameRate"] = *state.effective_frame_rate;
    }
    if (!state.stream_profile.empty()) {
        result["streamProfile"] = state.stream_profile;
    }
    if (!state.reconfigure_id.empty()) {
        result["reconfigureId"] = state.reconfigure_id;
    }
    if (state.previous_stream_id.has_value()) {
        result["previousStreamId"] = *state.previous_stream_id;
    }
    if (state.active_stream_id.has_value()) {
        result["activeStreamId"] = *state.active_stream_id;
    }
    if (state.last_error.has_value()) {
        result["lastError"] = {
            {"code", state.last_error->code},
            {"message", state.last_error->message},
        };
    }
    return result;
}

nlohmann::json VideoStreamParamsResultJson(const axent::VideoStreamParamsResult& result)
{
    nlohmann::json body = {
        {"accepted", result.accepted},
        {"state", axent::video_stream_params_state_name(result.state.state)},
        {"sourceVideo", VideoStreamParamsStateJson(result.state)},
    };
    if (!result.state.session_id.empty()) {
        body["sessionId"] = result.state.session_id;
    }
    if (!result.state.reconfigure_id.empty()) {
        body["reconfigureId"] = result.state.reconfigure_id;
    }
    if (result.state.previous_stream_id.has_value()) {
        body["previousStreamId"] = *result.state.previous_stream_id;
    }
    if (result.state.active_stream_id.has_value()) {
        body["activeStreamId"] = *result.state.active_stream_id;
    }
    return body;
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

class EmbeddedAxentSource::MediaLifecycleGate final : public axent::IMediaStreamSink {
public:
    struct Action {
        std::uint64_t revision = 0;
        axent::MediaStreamEvent event;
        std::chrono::steady_clock::time_point not_before;
    };

    explicit MediaLifecycleGate(std::condition_variable& wake)
        : wake_(wake)
    {
    }

    void on_media_stream_event(axent::MediaStreamEvent event) override
    {
        bool queued = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (closed_) {
                return;
            }
            Slot* slot = slot_for_kind(event.descriptor.kind);
            if (slot == nullptr || event.descriptor.key.stream_id == 0 ||
                event.descriptor.key.generation == 0) {
                return;
            }

            slot->seen_lifecycle = true;
            if (event.kind == axent::MediaStreamEventKind::Opened) {
                if (slot->active.has_value() &&
                    slot->active->key == event.descriptor.key) {
                    return;
                }
                if (slot->active.has_value()) {
                    axent::MediaStreamEvent replaced{
                        axent::MediaStreamEventKind::Closed,
                        *slot->active,
                        event.reason,
                    };
                    queue_locked(std::move(replaced));
                    slot->active.reset();
                    slot->had_terminal = true;
                }

                const bool wait_for_owner = slot->had_terminal;
                slot->active = event.descriptor;
                const std::uint64_t revision = queue_locked(std::move(event));
                slot->available_after_revision = wait_for_owner ? revision : 0;
                queued = true;
            } else if (slot->active.has_value() &&
                       slot->active->key == event.descriptor.key) {
                queue_locked(std::move(event));
                slot->active.reset();
                slot->available_after_revision = 0;
                slot->had_terminal = true;
                queued = true;
            }
        }
        if (queued) {
            state_changed_.notify_all();
            wake_.notify_all();
        }
    }

    void on_media_stream_frame(axent::MediaFrame) override {}

    void on_media_delivery_event(axent::MediaDeliveryEvent event) override
    {
        if (event.kind == axent::MediaDeliveryEventKind::SubscriptionClosed) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                closed_ = true;
            }
            state_changed_.notify_all();
            wake_.notify_all();
        }
    }

    std::vector<Action> drain_actions()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<Action> actions;
        std::deque<Action> retained;
        const auto now = std::chrono::steady_clock::now();
        actions.reserve(pending_.size());
        for (std::size_t index = 0; index < pending_.size(); ++index) {
            if (action_ready_locked(index, now)) {
                actions.push_back(std::move(pending_[index]));
            } else {
                retained.push_back(std::move(pending_[index]));
            }
        }
        pending_.swap(retained);
        return actions;
    }

    void acknowledge(std::uint64_t revision)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            acknowledged_revision_ = std::max(acknowledged_revision_, revision);
        }
        state_changed_.notify_all();
    }

    void abort()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
        }
        state_changed_.notify_all();
        wake_.notify_all();
    }

    bool has_ready_actions() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto now = std::chrono::steady_clock::now();
        for (std::size_t index = 0; index < pending_.size(); ++index) {
            if (action_ready_locked(index, now)) {
                return true;
            }
        }
        return false;
    }

    bool accepts(const axent::MediaFrame& frame) const
    {
        return accepts(axent::stream_key(frame), frame.kind);
    }

    bool wait_until_ready(const axent::MediaFrame& frame)
    {
        const axent::StreamKey key = axent::stream_key(frame);
        std::unique_lock<std::mutex> lock(mutex_);
        const auto resolved = [this, &key, &frame]() {
            const Slot* slot = slot_for_kind(frame.kind);
            return closed_ || slot == nullptr || !slot->seen_lifecycle ||
                !slot->active.has_value() || slot->active->key != key ||
                slot->available_after_revision == 0 ||
                acknowledged_revision_ >= slot->available_after_revision;
        };
        state_changed_.wait(lock, resolved);
        if (closed_) {
            return false;
        }
        const Slot* slot = slot_for_kind(frame.kind);
        if (slot == nullptr || !slot->seen_lifecycle) {
            return true;
        }
        return slot->active.has_value() && slot->active->key == key &&
            (slot->available_after_revision == 0 ||
             acknowledged_revision_ >= slot->available_after_revision);
    }

    bool accepts(const axent::StreamKey& key, axent::MediaKind kind) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_) {
            return false;
        }
        const Slot* slot = slot_for_kind(kind);
        if (slot == nullptr || !slot->seen_lifecycle) {
            // Keep the compatibility facade usable for adapters and tests
            // which do not publish descriptor lifecycle provenance.
            return true;
        }
        if (!slot->active.has_value() ||
            slot->active->key != key) {
            return false;
        }
        return slot->available_after_revision == 0 ||
            acknowledged_revision_ >= slot->available_after_revision;
    }

private:
    struct Slot {
        bool seen_lifecycle = false;
        bool had_terminal = false;
        std::optional<axent::MediaStreamDescriptor> active;
        std::uint64_t available_after_revision = 0;
    };

    Slot* slot_for_kind(axent::MediaKind kind)
    {
        if (kind == axent::MediaKind::Video) {
            return &video_;
        }
        if (kind == axent::MediaKind::Audio) {
            return &audio_;
        }
        return nullptr;
    }

    const Slot* slot_for_kind(axent::MediaKind kind) const
    {
        if (kind == axent::MediaKind::Video) {
            return &video_;
        }
        if (kind == axent::MediaKind::Audio) {
            return &audio_;
        }
        return nullptr;
    }

    std::uint64_t queue_locked(axent::MediaStreamEvent event)
    {
        const std::uint64_t revision = ++last_revision_;
        const auto notBefore = event.kind == axent::MediaStreamEventKind::Closed
            ? std::chrono::steady_clock::now() + kTerminalCoalesceDelay
            : std::chrono::steady_clock::time_point{};
        pending_.push_back({revision, std::move(event), notBefore});
        return revision;
    }

    bool action_ready_locked(
        std::size_t index,
        std::chrono::steady_clock::time_point now) const
    {
        const auto& action = pending_[index];
        if (action.event.kind != axent::MediaStreamEventKind::Closed) {
            return true;
        }
        for (std::size_t candidate = index + 1;
             candidate < pending_.size();
             ++candidate) {
            const auto& next = pending_[candidate].event;
            if (next.kind != axent::MediaStreamEventKind::Opened ||
                next.descriptor.kind != action.event.descriptor.kind) {
                continue;
            }
            // Any following Opened of the same kind makes this Closed ready
            // so owner dispatch preserves Closed-before-Opened ordering. The
            // owner suppresses product teardown only for a same-ID generation
            // replacement; a different stream ID remains a real terminal.
            return true;
        }
        return now >= action.not_before;
    }

    static constexpr auto kTerminalCoalesceDelay = std::chrono::milliseconds(250);

    std::condition_variable& wake_;
    mutable std::mutex mutex_;
    std::condition_variable state_changed_;
    Slot video_;
    Slot audio_;
    std::deque<Action> pending_;
    std::uint64_t last_revision_ = 0;
    std::uint64_t acknowledged_revision_ = 0;
    bool closed_ = false;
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

bool EmbeddedAxentSource::InjectMediaStreamEventForTest(axent::MediaStreamEvent event)
{
    std::string sessionId;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!LeaseAcquired(lease_)) {
            return false;
        }
        sessionId = lease_.session_id;
    }
    return host_.publish_media_stream_event(sessionId, std::move(event));
}

bool EmbeddedAxentSource::WaitForConsumedFramesForTest(std::uint64_t minimum,
                                                       std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, timeout, [this, minimum]() {
        return consumedFrames_ >= minimum || stopping_;
    }) && consumedFrames_ >= minimum;
}

void EmbeddedAxentSource::RecordDeviceEventForTest(std::string kind, std::string reason)
{
    std::lock_guard<std::mutex> lock(mutex_);
    RecordDeviceEventLocked(kind, reason);
}

bool EmbeddedAxentSource::ProductModeLocked() const
{
    return !options_.debugUi;
}

void EmbeddedAxentSource::ArmProductStopLatchLocked(std::string_view reason)
{
    if (!ProductModeLocked()) {
        return;
    }
    const std::uint32_t currentVideoStreamId =
        openedVideoStreamId_ != 0 ? openedVideoStreamId_ : coordinatedVideoStreamId_;
    if (productStopLatch_) {
        if (productStopVideoStreamId_ == 0 && currentVideoStreamId != 0) {
            productStopVideoStreamId_ = currentVideoStreamId;
        }
        if (productStopAudioStreamId_ == 0 && openedAudioStreamId_ != 0) {
            productStopAudioStreamId_ = openedAudioStreamId_;
        }
        if (productStopReason_.empty()) {
            productStopReason_.assign(reason);
        }
        rendererWaitingForVideoStream_ = false;
        ResetOpenedMediaStreamsLocked();
        autoKeyFrameCatchUpPending_ = false;
        pendingAutoKeyFrameRequest_.reset();
        return;
    }
    productStopLatch_ = true;
    productStopLatchLogged_ = false;
    productStopReason_.assign(reason);
    productStopVideoStreamId_ = currentVideoStreamId;
    productStopAudioStreamId_ = openedAudioStreamId_;
    replacementVideoGenerationPending_ = false;
    replacementVideoGenerationReason_.clear();
    rendererWaitingForVideoStream_ = false;
    ResetOpenedMediaStreamsLocked();
    autoKeyFrameCatchUpPending_ = false;
    pendingAutoKeyFrameRequest_.reset();
    LogUtf8("Embedded Axent product stop latch armed reason=" + std::string(reason) +
        " videoStreamId=" + std::to_string(productStopVideoStreamId_) +
        " audioStreamId=" + std::to_string(productStopAudioStreamId_));
}

void EmbeddedAxentSource::ClearProductStopLatchLocked(std::string_view reason)
{
    if (!productStopLatch_) {
        return;
    }
    productStopLatch_ = false;
    productStopLatchLogged_ = false;
    productStopReason_.clear();
    productStopVideoStreamId_ = 0;
    productStopAudioStreamId_ = 0;
    replacementVideoGenerationPending_ = false;
    replacementVideoGenerationReason_.clear();
    rendererWaitingForVideoStream_ = options_.enableVideo;
    LogUtf8("Embedded Axent product stop latch cleared reason=" + std::string(reason));
}

void EmbeddedAxentSource::CloseProductCastingSession(std::string_view reason, bool armLatch)
{
    std::lock_guard<std::recursive_mutex> dispatchLock(mediaDispatchMutex_);
    CloseProductCastingSessionDispatchLocked(reason, armLatch);
}

void EmbeddedAxentSource::CloseProductCastingSessionDispatchLocked(
    std::string_view reason,
    bool armLatch)
{
    MediaCore* mediaCore = nullptr;
    CastSourceCoordinator* coordinator = nullptr;
    StatusChangedCallback callback;
    std::uint32_t videoStreamId = 0;
    std::uint32_t audioStreamId = 0;
    bool releaseSource = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        mediaCore = mediaCore_.get();
        videoStreamId = openedVideoStreamId_;
        audioStreamId = openedAudioStreamId_;
        if (armLatch) {
            ArmProductStopLatchLocked(reason);
        } else {
            ResetOpenedMediaStreamsLocked();
        }
        // Debug/diagnostic mode skips the product stop latch, but the closed
        // MediaCore stream IDs must still be invalidated. A same-ID reopen
        // otherwise looks already open and receives no new renderer open.
        if (!ProductModeLocked()) {
            ResetOpenedMediaStreamsLocked();
        }
        rendererWaitingForVideoStream_ = false;
        releaseSource = ProductModeLocked();
        coordinator = coordinator_;
        callback = statusChanged_;
    }

    if (mediaCore) {
        mediaCore->setRendererAutoStartEnabled(false);
        if (videoStreamId != 0) {
            mediaCore->closeStream(nearcast::media::EncodedMediaKind::Video, videoStreamId);
        }
        if (audioStreamId != 0) {
            mediaCore->closeStream(nearcast::media::EncodedMediaKind::Audio, audioStreamId);
        }
        mediaCore->flush();
        mediaCore->setMuted(true);
        mediaCore->closeWindow();
        mediaCore->setStatusText("Casting window closed. HID AXTP session remains open.");
    }
    if (releaseSource && coordinator) {
        coordinator->Release(CastSource::Hid, Widen(reason));
    }
    NotifyStatusChanged(std::move(callback));
}

bool EmbeddedAxentSource::HandleRendererRequests()
{
    MediaCore* mediaCore = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        mediaCore = mediaCore_.get();
    }
    if (!mediaCore) {
        return false;
    }
    if (mediaCore->consumeEndSessionRequested()) {
        LogUtf8("Embedded Axent renderer requested product session end");
        CloseProductCastingSession("renderer-end", true);
        return true;
    }
    if (mediaCore->consumeStopCastingRequested()) {
        LogUtf8("Embedded Axent renderer requested product casting stop");
        CloseProductCastingSession("renderer-stop", true);
        return true;
    }
    return false;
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
            hotplugExpectedPresent_ = true;
            ++hotplugEventEpoch_;
            hotplugReconnectRequested_ = false;
            hotplugReconnectReason_.clear();
            hotplugReconnectEpoch_ = 0;
            nextHotplugReconnectAttempt_ = {};
            hotplugWaitingForArrival_ = false;
            hotplugDisconnectRequested_ = false;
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
                productStopLatch_ = false;
                productStopLatchLogged_ = false;
                productStopReason_.clear();
                productStopVideoStreamId_ = 0;
                productStopAudioStreamId_ = 0;
                hasLastRuntimeStats_ = false;
                lastConsumedFrames_ = consumedFrames_;
                lastBridgeStats_ = {};
                lastRelayStats_ = {};
                lastSubscriptionStats_ = {};
                lastTransportDiagnostics_ = {};
                lastCoreStats_ = {};
                overlayRates_ = {};
                LogRuntimeStatsLocked(std::chrono::steady_clock::now());
                mediaThread_ = std::thread(&EmbeddedAxentSource::MediaLoop, this);
            }
            callback = statusChanged_;
        } else {
            stopping_ = false;
            options_ = options;
            hotplugExpectedPresent_ = true;
            ++hotplugEventEpoch_;
            hotplugReconnectRequested_ = false;
            hotplugReconnectReason_.clear();
            hotplugReconnectEpoch_ = 0;
            nextHotplugReconnectAttempt_ = {};
            hotplugWaitingForArrival_ = false;
            hotplugDisconnectRequested_ = false;
            productStopLatch_ = false;
            productStopLatchLogged_ = false;
            productStopReason_.clear();
            productStopVideoStreamId_ = 0;
            productStopAudioStreamId_ = 0;
            hasLastRuntimeStats_ = false;
            overlayRates_ = {};
            nextProductStatsSummary_ = {};

            axent::AxentHostOptions hostOptions =
                hostOptionsOverride_.has_value() ? *hostOptionsOverride_ : HostOptionsFromAppOptions(options);
            if (options.videoFrameRate.has_value()) {
                hostOptions.axtp.video_frame_rate = options.videoFrameRate;
            }
            activeHostOptions_ = hostOptions;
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

void EmbeddedAxentSource::SetAirPlayOverlayStatus(AirPlayOverlayStatus status)
{
    std::lock_guard<std::mutex> lock(mutex_);
    airPlayOverlayStatus_ = std::move(status);
    UpdateStatsOverlayLocked();
}

HRESULT EmbeddedAxentSource::ForceStopForPrivacy(std::wstring_view reason)
{
    std::string reasonText = Narrow(std::wstring(reason));
    if (reasonText.empty()) {
        reasonText = "privacy-preempt";
    }
    LogUtf8("Embedded Axent privacy preempt reason=" + reasonText);
    CloseProductCastingSession(reasonText, true);
    return S_OK;
}

nlohmann::json EmbeddedAxentSource::StatusSnapshot(bool) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const bool acquired = LeaseAcquired(lease_);
    const bool productSuppressed = ProductModeLocked() && productStopLatch_;
    const bool videoActive = deliveredVideoStreamKey_.has_value();
    const bool audioActive = deliveredAudioStreamKey_.has_value();
    const bool rendering = acquired && !productSuppressed &&
        (videoActive || (!options_.enableVideo && audioActive));
    const char* receiverPhase = !initialized_ ? "stopped" : (rendering ? "rendering" : (acquired ? "ready" : "idle"));
    const char* sessionState = rendering ? "casting" : (acquired ? "ready" : "idle");
    const std::uint32_t activeStreams = rendering
        ? ((videoActive ? 1U : 0U) + (audioActive ? 1U : 0U))
        : 0U;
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

nlohmann::json EmbeddedAxentSource::SetRenderFpsFromControl(nlohmann::json params)
{
    constexpr std::uint32_t kMaxRuntimeRenderFps = 240;
    const auto fps = JsonU32Strict(params, "fps");
    if (!fps.has_value() || *fps > kMaxRuntimeRenderFps) {
        return {
            {"accepted", false},
            {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
            {"reason", "fps must be an integer in range 0..240"},
        };
    }

    StatusChangedCallback callback;
    nlohmann::json response;
    std::uint32_t previous = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        previous = mediaCore_ ? mediaCore_->maxVideoPresentFps() : options_.renderFpsCap;
        options_.renderFpsCap = *fps;
        if (mediaCore_) {
            mediaCore_->setMaxVideoPresentFps(*fps);
        }
        callback = statusChanged_;
        response = FlowControlStateLocked();
        response["accepted"] = true;
        response["previousTargetRenderFps"] = previous;
    }

    LogUtf8("Embedded Axent flow-control render fps changed previous=" +
        std::to_string(previous) + " targetRenderFps=" + std::to_string(*fps));
    NotifyStatusChanged(std::move(callback));
    return response;
}

nlohmann::json EmbeddedAxentSource::SetVideoStreamParamsFromControl(nlohmann::json params)
{
    constexpr std::uint32_t kMediaBitrateUnsupported = 0x0806;
    if (!params.is_object()) {
        return {
            {"accepted", false},
            {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
            {"reason", "params must be an object"},
        };
    }

    if (params.contains("bitrateKbps")) {
        return {
            {"accepted", false},
            {"statusCode", kMediaBitrateUnsupported},
            {"reason", "bitrateKbps is not supported by this NearCast release"},
        };
    }

    bool resetFrameRate = false;
    if (params.contains("resetFields")) {
        if (!params["resetFields"].is_array()) {
            return {
                {"accepted", false},
                {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
                {"reason", "resetFields must be an array of field names"},
            };
        }
        for (const auto& field : params["resetFields"]) {
            if (!field.is_string()) {
                return {
                    {"accepted", false},
                    {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
                    {"reason", "resetFields entries must be strings"},
                };
            }
            const std::string name = field.get<std::string>();
            if (name == "bitrateKbps") {
                return {
                    {"accepted", false},
                    {"statusCode", kMediaBitrateUnsupported},
                    {"reason", "bitrateKbps is not supported by this NearCast release"},
                };
            }
            if (name != "frameRate") {
                return {
                    {"accepted", false},
                    {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
                    {"reason", "resetFields only supports frameRate"},
                };
            }
            resetFrameRate = true;
        }
    }

    std::optional<std::uint32_t> frameRate;
    if (params.contains("frameRate")) {
        frameRate = JsonU32Strict(params, "frameRate");
        if (!frameRate.has_value() || *frameRate == 0) {
            return {
                {"accepted", false},
                {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
                {"reason", "frameRate must be an integer in range 1..4294967295"},
            };
        }
    }
    if (frameRate.has_value() && resetFrameRate) {
        return {
            {"accepted", false},
            {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
            {"reason", "frameRate cannot be set and reset in the same request"},
        };
    }
    if (!frameRate.has_value() && !resetFrameRate) {
        return {
            {"accepted", false},
            {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
            {"reason", "frameRate or resetFields=[frameRate] is required"},
        };
    }

    std::string sessionId;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!LeaseAcquired(lease_)) {
            return {
                {"accepted", false},
                {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_state())},
                {"reason", "no active HID media session"},
            };
        }
        sessionId = lease_.session_id;
        if (params.contains("sessionId")) {
            if (!params["sessionId"].is_string() ||
                params["sessionId"].get<std::string>() != sessionId) {
                return {
                    {"accepted", false},
                    {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_state())},
                    {"reason", "sessionId does not match the active HID session"},
                };
            }
        }
    }

    axent::VideoStreamParamsRequest request;
    request.frame_rate = frameRate;
    request.reset_frame_rate = resetFrameRate;
    const axent::VideoStreamParamsResult result =
        host_.set_video_stream_params(sessionId, request);

    StatusChangedCallback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (lease_.session_id == sessionId) {
            videoStreamParamsState_ = result.state;
            callback = statusChanged_;
        }
    }
    NotifyStatusChanged(std::move(callback));

    nlohmann::json body = VideoStreamParamsResultJson(result);
    body["statusCode"] = result.status_code;
    return body;
}

nlohmann::json EmbeddedAxentSource::SetFlowPolicyFromControl(nlohmann::json params)
{
    constexpr std::uint32_t kMaxRuntimeRenderFps = 240;
    constexpr std::uint32_t kMaxVideoFrames = 4096;
    constexpr std::uint32_t kMaxLatencyMs = 60000;
    constexpr std::uint32_t kMaxRecoveryMs = 5000;

    StatusChangedCallback callback;
    nlohmann::json response;
    MediaCoreOptions previousOptions;
    MediaCoreOptions nextOptions;
    std::uint32_t previousFps = 0;
    std::uint32_t nextFps = 0;
    std::uint32_t previousEffectiveMaxVideoFrames = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (mediaCore_) {
            nextOptions = mediaCore_->flowOptions();
            previousFps = mediaCore_->maxVideoPresentFps();
            previousEffectiveMaxVideoFrames = mediaCore_->maxVideoFrames();
        } else {
            nextOptions.flowMode = ToMediaCoreFlowMode(options_.flowMode);
            nextOptions.avSyncMode = ToMediaCoreAvSyncMode(options_.avSyncMode);
            nextOptions.maxVideoFrames = options_.maxVideoFrames;
            nextOptions.maxQueueLatencyMs = options_.maxQueueLatencyMs;
            nextOptions.catchUpRecoveryBufferMs = options_.catchUpRecoveryBufferMs;
            previousFps = options_.renderFpsCap;
            previousEffectiveMaxVideoFrames = options_.maxVideoFrames;
        }
        previousOptions = nextOptions;
        nextFps = previousFps;

        if (params.contains("mode")) {
            if (!params["mode"].is_string()) {
                return {
                    {"accepted", false},
                    {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
                    {"reason", "mode must be off, conservative, or realtime"},
                };
            }
            const auto mode = HidFlowModeFromString(params["mode"].get<std::string>());
            if (!mode.has_value()) {
                return {
                    {"accepted", false},
                    {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
                    {"reason", "mode must be off, conservative, or realtime"},
                };
            }
            nextOptions.flowMode = ToMediaCoreFlowMode(*mode);
        }

        auto applyU32 = [&](const char* key,
                            std::uint32_t maxValue,
                            std::uint32_t& target) -> std::optional<nlohmann::json> {
            const auto value = JsonU32Strict(params, key);
            if (!value.has_value()) {
                return std::nullopt;
            }
            if (*value > maxValue) {
                return nlohmann::json{
                    {"accepted", false},
                    {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
                    {"reason", std::string(key) + " is out of range"},
                };
            }
            target = *value;
            return std::nullopt;
        };

        if (auto error = applyU32("targetRenderFps", kMaxRuntimeRenderFps, nextFps)) {
            return *error;
        }
        if (auto error = applyU32("fps", kMaxRuntimeRenderFps, nextFps)) {
            return *error;
        }
        if (auto error = applyU32("videoQueueLimitFrames", kMaxVideoFrames, nextOptions.maxVideoFrames)) {
            return *error;
        }
        if (auto error = applyU32("maxVideoFrames", kMaxVideoFrames, nextOptions.maxVideoFrames)) {
            return *error;
        }
        if (auto error = applyU32("catchUpTriggerMs", kMaxLatencyMs, nextOptions.maxQueueLatencyMs)) {
            return *error;
        }
        if (auto error = applyU32("maxQueueLatencyMs", kMaxLatencyMs, nextOptions.maxQueueLatencyMs)) {
            return *error;
        }
        if (auto error = applyU32("catchUpRecoveryBufferMs", kMaxRecoveryMs, nextOptions.catchUpRecoveryBufferMs)) {
            return *error;
        }

        options_.flowMode = ToHidFlowMode(nextOptions.flowMode);
        options_.renderFpsCap = nextFps;
        options_.maxVideoFrames = nextOptions.maxVideoFrames;
        options_.maxQueueLatencyMs = nextOptions.maxQueueLatencyMs;
        options_.catchUpRecoveryBufferMs = nextOptions.catchUpRecoveryBufferMs;
        if (mediaCore_) {
            mediaCore_->setMaxVideoPresentFps(nextFps);
            mediaCore_->updateFlowOptions(nextOptions);
        }

        callback = statusChanged_;
        response = FlowControlStateLocked();
        response["accepted"] = true;
        response["previousMode"] = FlowModeName(previousOptions.flowMode);
        response["previousTargetRenderFps"] = previousFps;
        response["previousVideoQueueLimitFrames"] = previousEffectiveMaxVideoFrames;
        response["previousMaxQueueLatencyMs"] = previousOptions.maxQueueLatencyMs;
        response["previousCatchUpRecoveryBufferMs"] = previousOptions.catchUpRecoveryBufferMs;
    }

    LogUtf8("Embedded Axent flow policy changed previousMode=" +
        std::string(FlowModeName(previousOptions.flowMode)) +
        " mode=" + FlowModeName(nextOptions.flowMode) +
        " previousTargetRenderFps=" + std::to_string(previousFps) +
        " targetRenderFps=" + std::to_string(nextFps) +
        " configuredMaxVideoFrames=" + std::to_string(nextOptions.maxVideoFrames) +
        " maxQueueLatencyMs=" + std::to_string(nextOptions.maxQueueLatencyMs) +
        " catchUpRecoveryBufferMs=" + std::to_string(nextOptions.catchUpRecoveryBufferMs));
    NotifyStatusChanged(std::move(callback));
    return response;
}

nlohmann::json EmbeddedAxentSource::SetAudioDelayFromControl(nlohmann::json params)
{
    constexpr std::uint32_t kMaxAudioDelayMs = 1000;
    if (!params.is_object() || !params.contains("audioDelayMs")) {
        return {
            {"accepted", false},
            {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
            {"reason", "audioDelayMs must be an integer in range 0..1000"},
        };
    }

    const auto delayMs = JsonU32Strict(params, "audioDelayMs");
    if (!delayMs.has_value() || *delayMs > kMaxAudioDelayMs) {
        return {
            {"accepted", false},
            {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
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
            {"statusCode", AxentStatusCode(axent::control::ControlStatus::invalid_argument())},
            {"reason", "alwaysOnTop must be a boolean; true raises the HID render window once"},
        };
    }

    const bool requestRaise = params["alwaysOnTop"].get<bool>();
    nlohmann::json response;
    bool accepted = true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (requestRaise && !mediaCore_) {
            accepted = false;
        }
        if (requestRaise && mediaCore_) {
            mediaCore_->raiseWindowOnce();
        }
        const bool hasWindow = mediaCore_ ? mediaCore_->hasVideoWindow() : false;
        response = {
            {"accepted", accepted},
            {"source", "hid"},
            {"action", requestRaise ? "raise-once" : "none"},
            {"statusCode", accepted
                ? AxentStatusCode(axent::control::ControlStatus::success())
                : AxentStatusCode(axent::control::ControlStatus::unavailable())},
            {"hasWindow", hasWindow},
            {"visible", hasWindow},
            {"mode", options_.debugUi ? "windowed" : "fullscreen"},
            {"fullscreen", !options_.debugUi && hasWindow},
            {"alwaysOnTop", false},
        };
    }

    if (requestRaise && accepted) {
        LogUtf8("Embedded Axent window raise-once requested from control plane");
    }
    return response;
}

nlohmann::json EmbeddedAxentSource::RequestKeyFrameFromControl(nlohmann::json params)
{
    if (!params.is_object()) {
        params = nlohmann::json::object();
    }
    std::optional<PendingKeyFrameRequest> request;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        request = BuildKeyFrameRequestLocked(params, false);
    }
    if (!request.has_value()) {
        return {
            {"accepted", false},
            {"statusCode", AxentStatusCode(axent::control::ControlStatus::stream_not_open())},
            {"provider", kProviderName},
            {"reason", "video stream is not open"},
        };
    }
    return SendKeyFrameRequest(*request, std::move(params));
}

nlohmann::json EmbeddedAxentSource::StopSessionFromControl(nlohmann::json params)
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex_);
    const std::string reason = params.is_object() ? params.value("reason", "control-stop") : "control-stop";
    LogUtf8("Embedded Axent control stop reason=" + reason);
    CloseProductCastingSession(reason, true);
    return {
        {"accepted", true},
        {"statusCode", AxentStatusCode(axent::control::ControlStatus::success())},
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
    std::unique_lock<std::recursive_mutex> dispatchLock(mediaDispatchMutex_);
    StatusChangedCallback callback;
    std::thread mediaThread;
    axent::MediaStreamSubscriptionPtr lifecycleSubscription;
    axent::VideoStreamParamsSubscriptionPtr videoParamsSubscription;
    std::shared_ptr<MediaLifecycleGate> lifecycleGate;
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
        lifecycleSubscription = std::move(mediaLifecycleSubscription_);
        videoParamsSubscription = std::move(videoStreamParamsSubscription_);
        videoStreamParamsState_ = {};
        lifecycleGate = std::move(mediaLifecycleGate_);
        shouldCleanupMedia = true;
        productStopLatch_ = false;
        productStopLatchLogged_ = false;
        productStopReason_.clear();
        productStopVideoStreamId_ = 0;
        productStopAudioStreamId_ = 0;
    }

    if (lifecycleGate) {
        lifecycleGate->abort();
    }
    // Axent cancellation joins legacy callbacks. They may need the dispatch
    // mutex to observe this invalidated epoch, so never hold it across release.
    dispatchLock.unlock();
    videoParamsSubscription.reset();
    if (!sessionId.empty()) {
        host_.release_session(sessionId, "shutdown");
    }
    if (stopHost) {
        host_.stop();
    }
    StopMediaThread(mediaThread);
    lifecycleSubscription.reset();
    lifecycleGate.reset();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shouldCleanupMedia) {
            mediaSubscription_.reset();
            mediaConsumer_.reset();
            if (mediaCore_) {
                mediaCore_->stop();
                mediaCore_.reset();
            }
            rendererWaitingForVideoStream_ = false;
            ResetOpenedMediaStreamsLocked();
            ResetKeyFrameRequestStateLocked();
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

LRESULT CALLBACK EmbeddedAxentSource::HotplugWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }

    auto* self = reinterpret_cast<EmbeddedAxentSource*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && message == WM_DEVICECHANGE) {
        self->HandleHotplugMessage(wParam, lParam);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void EmbeddedAxentSource::HandleHotplugMessage(WPARAM wParam, LPARAM lParam)
{
    if (wParam != DBT_DEVICEARRIVAL && wParam != DBT_DEVICEREMOVECOMPLETE) {
        return;
    }
    const auto* header = reinterpret_cast<const DEV_BROADCAST_HDR*>(lParam);
    if (!header || header->dbch_devicetype != DBT_DEVTYP_DEVICEINTERFACE) {
        return;
    }

    const auto* device = reinterpret_cast<const DEV_BROADCAST_DEVICEINTERFACE_W*>(header);
    const std::wstring path(device->dbcc_name);
    std::uint32_t vid = 0;
    std::uint32_t pid = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        vid = options_.vid;
        pid = options_.pid;
    }
    if (!IsHidHotplugPath(path, vid, pid)) {
        return;
    }

    const bool arrival = wParam == DBT_DEVICEARRIVAL;
    Log::Write(L"Embedded Axent HID hotplug %s path=%s",
        arrival ? L"arrival" : L"remove",
        path.c_str());
    {
        std::lock_guard<std::mutex> lock(mutex_);
        RecordDeviceEventLocked(arrival ? "arrival" : "remove",
                                arrival ? "device-arrival" : "device-remove");
        if (arrival) {
            const bool newlyPresent = !hotplugExpectedPresent_;
            const bool shouldSchedule = newlyPresent ||
                hotplugWaitingForArrival_ || hotplugDisconnectRequested_;
            hotplugExpectedPresent_ = true;
            if (newlyPresent) {
                ++hotplugEventEpoch_;
            }
            if (shouldSchedule) {
                RequestHotplugReconnectLocked("device-arrival");
            }
        } else {
            hotplugExpectedPresent_ = false;
            ++hotplugEventEpoch_;
            hotplugReconnectRequested_ = false;
            hotplugReconnectReason_.clear();
            hotplugReconnectEpoch_ = 0;
            nextHotplugReconnectAttempt_ = {};
            RequestHotplugDisconnectLocked("device-remove");
        }
    }
}

bool EmbeddedAxentSource::CreateHotplugWindow()
{
    if (hotplugWindow_) {
        return true;
    }

    HINSTANCE instance = GetModuleHandleW(nullptr);
    constexpr const wchar_t* kClassName = L"NearCastEmbeddedAxentHotplugWindow";
    WNDCLASSW wc{};
    wc.lpfnWndProc = &EmbeddedAxentSource::HotplugWndProc;
    wc.hInstance = instance;
    wc.lpszClassName = kClassName;

    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        Log::Write(L"Embedded Axent hotplug window class registration failed error=%lu", GetLastError());
        return false;
    }

    hotplugWindow_ = CreateWindowExW(
        0,
        kClassName,
        L"",
        0,
        0,
        0,
        0,
        0,
        HWND_MESSAGE,
        nullptr,
        instance,
        this);
    if (!hotplugWindow_) {
        Log::Write(L"Embedded Axent hotplug message window creation failed error=%lu", GetLastError());
        return false;
    }
    hotplugWindowThreadId_ = GetCurrentThreadId();

    DEV_BROADCAST_DEVICEINTERFACE_W filter{};
    filter.dbcc_size = sizeof(filter);
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    filter.dbcc_classguid = kGuidDeviceInterfaceHid;
    hotplugNotification_ = RegisterDeviceNotificationW(
        hotplugWindow_,
        &filter,
        DEVICE_NOTIFY_WINDOW_HANDLE);
    if (!hotplugNotification_) {
        Log::Write(L"Embedded Axent hotplug notification registration failed error=%lu", GetLastError());
        DestroyWindow(hotplugWindow_);
        hotplugWindow_ = nullptr;
        hotplugWindowThreadId_ = 0;
        return false;
    }

    Log::Write(L"Embedded Axent HID hotplug listener registered.");
    return true;
}

void EmbeddedAxentSource::DestroyHotplugWindow()
{
    if (hotplugNotification_) {
        UnregisterDeviceNotification(hotplugNotification_);
        hotplugNotification_ = nullptr;
    }
    if (hotplugWindow_) {
        if (hotplugWindowThreadId_ == GetCurrentThreadId()) {
            DestroyWindow(hotplugWindow_);
        } else {
            PostMessageW(hotplugWindow_, WM_CLOSE, 0, 0);
        }
        hotplugWindow_ = nullptr;
        hotplugWindowThreadId_ = 0;
    }
}

void EmbeddedAxentSource::PumpHotplugMessages()
{
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

void EmbeddedAxentSource::RecordDeviceEventLocked(std::string_view kind,
                                                  std::string_view reason,
                                                  std::uint64_t count,
                                                  bool updateLast)
{
    const auto now = std::chrono::steady_clock::now();
    if (kind == "arrival") {
        deviceHealth_.hotplugArrivals += count;
        if (count != 0) {
            RecordPhysicalHotplugLocked(deviceHealth_.lastPlugArrivalTime, deviceHealth_.plugArrivals, now);
        }
    } else if (kind == "remove") {
        deviceHealth_.hotplugRemovals += count;
        if (count != 0) {
            RecordPhysicalHotplugLocked(deviceHealth_.lastPlugRemovalTime, deviceHealth_.plugRemovals, now);
        }
    } else if (kind == "disconnect") {
        deviceHealth_.disconnectCleanups += count;
    } else if (kind == "open-failed") {
        deviceHealth_.openFailures += count;
    } else if (kind == "open-ok") {
        deviceHealth_.openSuccesses += count;
    } else if (kind == "reconnect") {
        deviceHealth_.reconnects += count;
    } else if (kind == "read-error") {
        deviceHealth_.readErrors += count;
    } else if (kind == "write-error") {
        deviceHealth_.writeErrors += count;
    } else if (kind == "read-timeout") {
        deviceHealth_.readTimeouts += count;
    } else if (kind == "report-id") {
        deviceHealth_.droppedReportIds += count;
    }
    if (updateLast) {
        deviceHealth_.lastEventTime = now;
        deviceHealth_.lastEventKind.assign(kind);
        deviceHealth_.lastEventReason.assign(reason);
    }
}

void EmbeddedAxentSource::RecordPhysicalHotplugLocked(
    std::chrono::steady_clock::time_point& lastTime,
    std::uint64_t& counter,
    std::chrono::steady_clock::time_point now)
{
    constexpr auto kPhysicalHotplugCoalesceWindow = std::chrono::seconds(2);
    const bool firstEvent = lastTime.time_since_epoch().count() == 0;
    if (firstEvent || now - lastTime > kPhysicalHotplugCoalesceWindow) {
        ++counter;
    }
    lastTime = now;
}

void EmbeddedAxentSource::RecordTransportHealthDeltasLocked(
    const axent::TransportDiagnostics& current,
    const axent::TransportDiagnostics& previous)
{
    const auto readErrorDelta = DeltaCounter(current.read_errors, previous.read_errors);
    const auto writeErrorDelta = DeltaCounter(current.write_errors, previous.write_errors);
    const auto droppedReportDelta = DeltaCounter(current.dropped_reports, previous.dropped_reports);
    if (readErrorDelta != 0) {
        RecordDeviceEventLocked("read-error", "transport-diagnostics", readErrorDelta);
    }
    if (writeErrorDelta != 0) {
        RecordDeviceEventLocked("write-error", "transport-diagnostics", writeErrorDelta);
    }
    if (droppedReportDelta != 0) {
        RecordDeviceEventLocked("report-id", "transport-diagnostics", droppedReportDelta);
    }
}

EmbeddedAxentSource::DeviceHealthSnapshot EmbeddedAxentSource::DeviceHealthLocked() const
{
    return deviceHealth_;
}

void EmbeddedAxentSource::RequestHotplugDisconnectLocked(std::string_view reason)
{
    if (stopping_ || !initialized_) {
        return;
    }
    if (hotplugDisconnectRequested_ || hotplugWaitingForArrival_) {
        return;
    }
    hotplugDisconnectRequested_ = true;
    hotplugDisconnectReason_.assign(reason);
    LogUtf8("Embedded Axent hotplug disconnect cleanup requested reason=" + std::string(reason));
}

void EmbeddedAxentSource::RequestHotplugReconnectLocked(std::string_view reason)
{
    if (stopping_ || !initialized_) {
        return;
    }
    if (!hotplugExpectedPresent_ || hotplugReconnectRequested_) {
        return;
    }
    hotplugReconnectRequested_ = true;
    hotplugReconnectReason_.assign(reason);
    hotplugReconnectEpoch_ = hotplugEventEpoch_;
    nextHotplugReconnectAttempt_ = std::chrono::steady_clock::now() +
        kHotplugArrivalSettleDelay;
    LogUtf8("Embedded Axent hotplug reconnect requested reason=" + std::string(reason) +
        " settleMs=" + std::to_string(
            std::chrono::duration_cast<std::chrono::milliseconds>(kHotplugArrivalSettleDelay).count()));
}

bool EmbeddedAxentSource::HandleHotplugRequests()
{
    std::optional<std::string> disconnectReason;
    std::optional<std::string> reconnectReason;
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || !initialized_) {
            return false;
        }
        if (hotplugDisconnectRequested_) {
            disconnectReason = hotplugDisconnectReason_.empty()
                ? std::string("device-remove")
                : hotplugDisconnectReason_;
            hotplugDisconnectRequested_ = false;
            hotplugDisconnectReason_.clear();
        } else if (hotplugReconnectRequested_ && hotplugExpectedPresent_ &&
                   hotplugReconnectEpoch_ == hotplugEventEpoch_ &&
                   (nextHotplugReconnectAttempt_.time_since_epoch().count() == 0 ||
                    now >= nextHotplugReconnectAttempt_)) {
            reconnectReason = hotplugReconnectReason_.empty()
                ? std::string("device-arrival")
                : hotplugReconnectReason_;
        } else if (hotplugReconnectRequested_ &&
                   (!hotplugExpectedPresent_ ||
                    hotplugReconnectEpoch_ != hotplugEventEpoch_)) {
            hotplugReconnectRequested_ = false;
            hotplugReconnectReason_.clear();
            hotplugReconnectEpoch_ = 0;
            nextHotplugReconnectAttempt_ = {};
        }
    }

    if (disconnectReason.has_value()) {
        CleanupHotplugDisconnect(*disconnectReason);
        return true;
    }

    if (reconnectReason.has_value()) {
        const bool reconnected = TryHotplugReconnect(*reconnectReason);
        std::lock_guard<std::mutex> lock(mutex_);
        if (reconnected) {
            if (hotplugExpectedPresent_ &&
                hotplugReconnectEpoch_ == hotplugEventEpoch_) {
                hotplugReconnectRequested_ = false;
                hotplugReconnectReason_.clear();
                hotplugReconnectEpoch_ = 0;
                hotplugWaitingForArrival_ = false;
                nextHotplugReconnectAttempt_ = {};
            }
        } else if (!stopping_ && initialized_) {
            if (hotplugExpectedPresent_ &&
                hotplugReconnectEpoch_ == hotplugEventEpoch_) {
                hotplugWaitingForArrival_ = true;
                nextHotplugReconnectAttempt_ = std::chrono::steady_clock::now() +
                    std::chrono::seconds(1);
            } else {
                hotplugReconnectRequested_ = false;
                hotplugReconnectReason_.clear();
                hotplugReconnectEpoch_ = 0;
                nextHotplugReconnectAttempt_ = {};
            }
        }
        return true;
    }

    return false;
}

void EmbeddedAxentSource::CleanupHotplugDisconnect(std::string reason)
{
    std::unique_lock<std::recursive_mutex> dispatchLock(mediaDispatchMutex_);
    axent::MediaSubscriptionPtr subscription;
    axent::MediaStreamSubscriptionPtr lifecycleSubscription;
    axent::VideoStreamParamsSubscriptionPtr videoParamsSubscription;
    std::shared_ptr<MediaLifecycleGate> lifecycleGate;
    std::unique_ptr<axent::MediaConsumer> consumer;
    std::unique_ptr<MediaCore> mediaCore;
    std::string sessionId;
    CastSourceCoordinator* coordinator = nullptr;
    StatusChangedCallback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        RecordDeviceEventLocked("disconnect", reason);
        hotplugWaitingForArrival_ = true;
        if (!hotplugExpectedPresent_) {
            hotplugReconnectRequested_ = false;
            hotplugReconnectReason_.clear();
            hotplugReconnectEpoch_ = 0;
            nextHotplugReconnectAttempt_ = {};
        } else if (!hotplugReconnectRequested_ ||
                   hotplugReconnectEpoch_ != hotplugEventEpoch_) {
            RequestHotplugReconnectLocked("device-arrival");
        }
        if (LeaseAcquired(lease_)) {
            sessionId = lease_.session_id;
            lease_ = {};
        }
        subscription = std::move(mediaSubscription_);
        lifecycleSubscription = std::move(mediaLifecycleSubscription_);
        videoParamsSubscription = std::move(videoStreamParamsSubscription_);
        videoStreamParamsState_ = {};
        lifecycleGate = std::move(mediaLifecycleGate_);
        consumer = std::move(mediaConsumer_);
        mediaCore = std::move(mediaCore_);
        rendererWaitingForVideoStream_ = false;
        productStopLatch_ = false;
        productStopLatchLogged_ = false;
        productStopReason_.clear();
        productStopVideoStreamId_ = 0;
        productStopAudioStreamId_ = 0;
        ResetOpenedMediaStreamsLocked();
        ResetKeyFrameRequestStateLocked();
        hasLastRuntimeStats_ = false;
        lastConsumedFrames_ = consumedFrames_;
        lastBridgeStats_ = {};
        lastRelayStats_ = {};
        lastSubscriptionStats_ = {};
        lastTransportDiagnostics_ = {};
        lastCoreStats_ = {};
        overlayRates_ = {};
        coordinator = coordinator_;
        callback = statusChanged_;
    }

    LogUtf8("Embedded Axent cleaning hotplug session reason=" + reason);
    if (lifecycleGate) {
        lifecycleGate->abort();
    }
    // Cancellation waits for legacy callbacks. Release the dispatch barrier
    // after invalidating the path, before asking Axent to join those callbacks.
    dispatchLock.unlock();
    videoParamsSubscription.reset();
    if (!sessionId.empty()) {
        host_.release_session(sessionId, reason);
    }
    subscription.reset();
    lifecycleSubscription.reset();
    lifecycleGate.reset();
    consumer.reset();
    if (mediaCore) {
        mediaCore->stop();
    }
    if (host_.running()) {
        host_.stop();
    }
    if (coordinator) {
        coordinator->Release(CastSource::Hid, Widen(reason));
    }
    NotifyStatusChanged(std::move(callback));
}

bool EmbeddedAxentSource::TryHotplugReconnect(std::string reason)
{
    axent::AxentHostOptions hostOptions;
    HidAppOptions options;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || !initialized_) {
            return false;
        }
        hostOptions = activeHostOptions_.has_value()
            ? *activeHostOptions_
            : (hostOptionsOverride_.has_value() ? *hostOptionsOverride_ : HostOptionsFromAppOptions(options_));
        options = options_;
        RecordDeviceEventLocked("reconnect", reason);
    }

    LogUtf8("Embedded Axent reconnecting hotplug session reason=" + reason);
    if (host_.running()) {
        host_.stop();
    }
    if (!host_.start(hostOptions)) {
        std::lock_guard<std::mutex> lock(mutex_);
        RecordDeviceEventLocked("open-failed", "host-start:" + reason);
        LogUtf8("Embedded Axent hotplug host restart failed reason=" + reason);
        return false;
    }

    axent::SessionLease lease;
    const HRESULT acquireHr = AcquireMediaLease(host_, lease);
    if (FAILED(acquireHr)) {
        host_.stop();
        std::ostringstream hrText;
        hrText << "0x" << std::hex << std::uppercase
               << static_cast<unsigned long>(static_cast<std::uint32_t>(acquireHr));
        std::lock_guard<std::mutex> lock(mutex_);
        RecordDeviceEventLocked("open-failed", "acquire:" + reason);
        LogUtf8("Embedded Axent hotplug acquire failed reason=" + reason +
            " hr=" + hrText.str());
        return false;
    }

    std::string failureReason;
    std::string releaseSessionId;
    StatusChangedCallback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || !initialized_) {
            releaseSessionId = lease.session_id;
        } else {
            lease_ = lease;
            stopping_ = false;
            if (!StartMediaPathLocked(options, failureReason)) {
                releaseSessionId = lease_.session_id;
                lease_ = {};
                stopping_ = false;
                hotplugWaitingForArrival_ = true;
            } else {
                RecordDeviceEventLocked("open-ok", reason);
                hotplugWaitingForArrival_ = false;
                hasLastRuntimeStats_ = false;
                lastConsumedFrames_ = consumedFrames_;
                lastBridgeStats_ = {};
                lastRelayStats_ = {};
                lastSubscriptionStats_ = {};
                lastTransportDiagnostics_ = {};
                lastCoreStats_ = {};
                overlayRates_ = {};
                LogRuntimeStatsLocked(std::chrono::steady_clock::now());
                callback = statusChanged_;
            }
        }
    }

    if (!releaseSessionId.empty()) {
        host_.release_session(releaseSessionId, failureReason.empty() ? reason : failureReason);
        host_.stop();
        std::lock_guard<std::mutex> lock(mutex_);
        RecordDeviceEventLocked("open-failed", failureReason.empty() ? "start-path:" + reason : failureReason);
        LogUtf8("Embedded Axent hotplug media path failed reason=" +
            (failureReason.empty() ? reason : failureReason));
        return false;
    }

    LogUtf8("Embedded Axent hotplug session reconnect completed reason=" + reason +
        "; waiting for media stream frames");
    NotifyStatusChanged(std::move(callback));
    return true;
}

nlohmann::json EmbeddedAxentSource::FlowControlStateLocked() const
{
    const auto bridgeStats = bridge_.Stats();
    const axent::MediaRelayStats relayStats = mediaConsumer_ ? mediaConsumer_->stats() : axent::MediaRelayStats{};
    const axent::MediaDeliveryStats subscriptionStats =
        mediaSubscription_ ? mediaSubscription_->stats() : axent::MediaDeliveryStats{};
    const axent::TransportDiagnostics transport = host_.transport_diagnostics();
    const auto deviceHealth = DeviceHealthLocked();
    const auto now = std::chrono::steady_clock::now();
    const std::uint64_t hidReadErrors = std::max(deviceHealth.readErrors, transport.read_errors);
    const std::uint64_t hidWriteErrors = std::max(deviceHealth.writeErrors, transport.write_errors);
    const std::uint64_t hidDroppedReportIds = std::max(deviceHealth.droppedReportIds, transport.dropped_reports);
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
    const bool hasMediaSourceEvent = transport.last_media_source_event_id != 0 ||
        !transport.last_media_source_event_name.empty();
    return {
        {"supported", true},
        {"source", "hid"},
        {"provider", kProviderName},
        {"sourceVideo", VideoStreamParamsStateJson(videoStreamParamsState_)},
        {"mode", FlowModeName(coreOptions.flowMode)},
        {"mediaLease", LeaseAcquired(lease_)},
        {"configuredDeliveryMode", MediaDeliveryModeName(options_.mediaDeliveryMode)},
        {"deliveryMode", deliveryMode},
        {"subscriptionDispatch", subscriptionDispatch},
        {"rendererWaitingForVideoStream", rendererWaitingForVideoStream_},
        {"productStopLatched", productStopLatch_},
        {"productStopReason", productStopLatch_ ? nlohmann::json(productStopReason_) : nlohmann::json(nullptr)},
        {"productStopVideoStreamId", productStopVideoStreamId_},
        {"productStopAudioStreamId", productStopAudioStreamId_},
        {"dropMode", DropModeName(mediaSubscription_ != nullptr, mediaConsumer_ != nullptr, options_.mediaDeliveryMode)},
        {"openedVideoStreamId", openedVideoStreamId_},
        {"openedAudioStreamId", openedAudioStreamId_},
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
        {"keyframeRequestCount", autoKeyFrameRequests_ + controlKeyFrameRequests_},
        {"autoKeyFrameRequests", autoKeyFrameRequests_},
        {"controlKeyFrameRequests", controlKeyFrameRequests_},
        {"keyFrameRequestFailures", keyFrameRequestFailures_},
        {"autoKeyFrameUnsupported", autoKeyFrameUnsupported_},
        {"autoKeyFrameCatchUpPending", autoKeyFrameCatchUpPending_},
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
        {"mediaLifecycleGateAvailable", mediaLifecycleGate_ != nullptr &&
            mediaLifecycleSubscription_ != nullptr},
        {"mediaLifecycleTerminalActions", mediaLifecycleTerminalActions_},
        {"mediaLifecycleReplacementActions", mediaLifecycleReplacementActions_},
        {"mediaLifecycleStaleFrameDrops", mediaLifecycleStaleFrameDrops_},
        {"mediaLifecycleVideoOpened", mediaLifecycleVideoOpened_},
        {"mediaLifecycleAudioOpened", mediaLifecycleAudioOpened_},
        {"mediaLifecycleVideoClosed", mediaLifecycleVideoClosed_},
        {"mediaLifecycleAudioClosed", mediaLifecycleAudioClosed_},
        {"mediaLifecycleAwaitingVideoKeyFrame", videoResumeStreamKey_.has_value()},
        {"consumedFrames", consumedFrames_},
        {"bridgeVideoFrames", bridgeStats.videoFrames},
        {"bridgeAudioFrames", bridgeStats.audioFrames},
        {"bridgeUnsupportedKindDrops", bridgeStats.unsupportedKindDrops},
        {"bridgeUnsupportedCodecDrops", bridgeStats.unsupportedCodecDrops},
        {"hidConnected", transport.open},
        {"hidQueuedReports", transport.queued_reports},
        {"hidReadReports", transport.read_reports},
        {"hidWriteReports", transport.write_reports},
        {"hidPlugArrivals", deviceHealth.plugArrivals},
        {"hidPlugRemovals", deviceHealth.plugRemovals},
        {"hidHotplugArrivals", deviceHealth.hotplugArrivals},
        {"hidHotplugRemovals", deviceHealth.hotplugRemovals},
        {"hidDisconnectCleanups", deviceHealth.disconnectCleanups},
        {"hidOpenFailures", deviceHealth.openFailures},
        {"hidOpenSuccesses", deviceHealth.openSuccesses},
        {"hidReconnects", deviceHealth.reconnects},
        {"hidReadErrors", hidReadErrors},
        {"hidWriteErrors", hidWriteErrors},
        {"hidReadTimeouts", deviceHealth.readTimeouts},
        {"hidDroppedReportIds", hidDroppedReportIds},
        {"hidLastDeviceEvent", deviceHealth.lastEventKind.empty() ? nlohmann::json(nullptr) : nlohmann::json(deviceHealth.lastEventKind)},
        {"hidLastDeviceReason", deviceHealth.lastEventReason.empty() ? nlohmann::json(nullptr) : nlohmann::json(deviceHealth.lastEventReason)},
        {"hidLastDeviceEventAgeSec", AgeSeconds(deviceHealth.lastEventTime, now)},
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
        {"transportLastError", transport.last_error.empty() ? nlohmann::json(nullptr) : nlohmann::json(transport.last_error)},
        {"transportLastMediaSourceEventId", hasMediaSourceEvent
            ? nlohmann::json(transport.last_media_source_event_id)
            : nlohmann::json(nullptr)},
        {"transportLastMediaSourceEventName", transport.last_media_source_event_name},
        {"transportLastMediaSourceEventSource", transport.last_media_source_event_source},
        {"transportLastMediaSourceEventState", transport.last_media_source_event_state},
        {"transportLastMediaSourceEventReason", transport.last_media_source_event_reason},
        {"transportLastMediaSourceEventHasActiveStreamId",
            transport.last_media_source_event_has_active_stream_id},
        {"transportLastMediaSourceEventActiveStreamId",
            transport.last_media_source_event_has_active_stream_id
                ? nlohmann::json(transport.last_media_source_event_active_stream_id)
                : nlohmann::json(nullptr)},
        {"transportActiveVideoStreamId", transport.active_video_stream_id},
        {"transportActiveAudioStreamId", transport.active_audio_stream_id},
        {"transportActiveMediaStreams", transport.active_media_streams},
    };
}

void EmbeddedAxentSource::MediaLoop()
{
    const bool hotplugRegistered = CreateHotplugWindow();
    auto nextStatsTick = std::chrono::steady_clock::now() + kStatsTickInterval;
    for (;;) {
        if (hotplugRegistered) {
            PumpHotplugMessages();
        }
        HandlePendingMediaLifecycleActions();
        const bool handledHotplug = HandleHotplugRequests();
        if (handledHotplug) {
            std::this_thread::sleep_for(kMediaPollDelay);
            continue;
        }
        if (HandleRendererRequests()) {
            std::this_thread::sleep_for(kMediaPollDelay);
            continue;
        }
        axent::MediaConsumer* consumer = nullptr;
        bool subscriptionActive = false;
        bool hotplugWaiting = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            hotplugWaiting = hotplugWaitingForArrival_ || hotplugReconnectRequested_;
            if (stopping_ || (!mediaConsumer_ && !mediaSubscription_ && !hotplugWaiting)) {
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
            FlushPendingKeyFrameRequest();
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait_for(lock, kSubscriptionPollDelay, [this]() {
                return stopping_ ||
                    (mediaLifecycleGate_ && mediaLifecycleGate_->has_ready_actions());
            });
            continue;
        }

        if (consumer == nullptr) {
            if (!hotplugWaiting) {
                break;
            }
            std::this_thread::sleep_for(kStatsTickInterval / 4);
            continue;
        }

        auto frame = consumer->read();
        if (!frame.has_value()) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= nextStatsTick) {
                std::lock_guard<std::mutex> lock(mutex_);
                LogRuntimeStatsLocked(now);
                nextStatsTick = now + kStatsTickInterval;
            }
            FlushPendingKeyFrameRequest();
            std::this_thread::sleep_for(kMediaPollDelay);
            continue;
        }

        // Relay delivery and lifecycle action handling share this worker, so
        // reconcile an Opened/Closed that raced the read before classifying
        // the frame. Push delivery performs the equivalent wait in its
        // independent callback thread.
        HandlePendingMediaLifecycleActions();

        std::optional<AxentMediaPayload> payload;
        std::shared_ptr<MediaLifecycleGate> lifecycleGate;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            lifecycleGate = mediaLifecycleGate_;
            payload = bridge_.Convert(*frame);
        }
        if (!payload.has_value()) {
            continue;
        }
        if (!lifecycleGate || lifecycleGate->accepts(*frame)) {
            PushMediaPayload(*payload, lifecycleGate);
        } else {
            std::lock_guard<std::mutex> lock(mutex_);
            ++mediaLifecycleStaleFrameDrops_;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++consumedFrames_;
            const auto now = std::chrono::steady_clock::now();
            if (now >= nextStatsTick) {
                LogRuntimeStatsLocked(now);
                nextStatsTick = now + kStatsTickInterval;
            }
        }
        FlushPendingKeyFrameRequest();
        cv_.notify_all();
    }

    DestroyHotplugWindow();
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
    productStopLatch_ = false;
    productStopLatchLogged_ = false;
    productStopReason_.clear();
    productStopVideoStreamId_ = 0;
    productStopAudioStreamId_ = 0;
    cachedVideoDescriptor_.reset();
    cachedAudioDescriptor_.reset();
    deliveredVideoStreamKey_.reset();
    deliveredAudioStreamKey_.reset();
    videoResumeStreamKey_.reset();
    mediaLifecycleTerminalActions_ = 0;
    mediaLifecycleReplacementActions_ = 0;
    mediaLifecycleStaleFrameDrops_ = 0;
    mediaLifecycleVideoOpened_ = 0;
    mediaLifecycleAudioOpened_ = 0;
    mediaLifecycleVideoClosed_ = 0;
    mediaLifecycleAudioClosed_ = 0;
    videoStreamParamsSubscription_.reset();
    videoStreamParamsState_ = {};
    if (!StartMediaCoreLocked(options)) {
        StopMediaLoopLocked();
        mediaSubscription_.reset();
        mediaConsumer_.reset();
        failureReason = "media-core-start-failed";
        return false;
    }

    axent::MediaSubscriptionOptions subscriptionOptions;
    subscriptionOptions.delivery_mode = axent::MediaDeliveryMode::LatestDecodable;
    subscriptionOptions.dispatch = options.mediaDeliveryMode == HidMediaDeliveryMode::PushAsync
        ? axent::MediaSubscriptionDispatch::AsyncQueued
        : axent::MediaSubscriptionDispatch::Direct;
    subscriptionOptions.max_frames = kSubscriptionMaxFrames;
    subscriptionOptions.max_bytes = kSubscriptionMaxBytes;

    const bool tryPush = options.mediaDeliveryMode == HidMediaDeliveryMode::Push ||
        options.mediaDeliveryMode == HidMediaDeliveryMode::PushAsync ||
        options.mediaDeliveryMode == HidMediaDeliveryMode::Auto;
    if (tryPush) {
        mediaSubscription_ = host_.subscribe_media(
            lease_.session_id,
            std::make_shared<MediaSubscriptionSink>(*this),
            subscriptionOptions);
        if (mediaSubscription_) {
            mediaConsumer_.reset();
            StartMediaLifecycleGateLocked(subscriptionOptions);
            StartVideoStreamParamsSubscriptionLocked();
            if (mediaCore_) {
                mediaCore_->setStatusText("Embedded Axent session ready. Waiting for media stream...");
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
            rendererWaitingForVideoStream_ = false;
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
        rendererWaitingForVideoStream_ = false;
        failureReason = "media-consumer-unavailable";
        return false;
    }
    if (mediaCore_) {
        mediaCore_->setStatusText("Embedded Axent session ready. Waiting for media stream...");
    }
    StartMediaLifecycleGateLocked(subscriptionOptions);
    StartVideoStreamParamsSubscriptionLocked();
    return true;
}

void EmbeddedAxentSource::StartVideoStreamParamsSubscriptionLocked()
{
    videoStreamParamsSubscription_.reset();
    videoStreamParamsState_ = host_.video_stream_params_state(lease_.session_id);
    const std::string sessionId = lease_.session_id;
    videoStreamParamsSubscription_ = host_.subscribe_video_stream_params(
        sessionId,
        [this, sessionId](const axent::VideoStreamParamsState& state) {
            StatusChangedCallback callback;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (stopping_ || lease_.session_id != sessionId) {
                    return;
                }
                videoStreamParamsState_ = state;
                callback = statusChanged_;
            }
            NotifyStatusChanged(std::move(callback));
        });
    if (!videoStreamParamsSubscription_) {
        LogUtf8("Embedded Axent video stream parameter state subscription unavailable",
            Log::LogLevel::Warn);
    }
}

void EmbeddedAxentSource::StartMediaLifecycleGateLocked(
    const axent::MediaSubscriptionOptions& subscriptionOptions)
{
    mediaLifecycleSubscription_.reset();
    mediaLifecycleGate_.reset();

    auto gate = std::make_shared<MediaLifecycleGate>(cv_);
    auto lifecycleOptions = subscriptionOptions;
    // Lifecycle ordering must be visible before an independently queued
    // legacy push callback can deliver frames from the new source state.
    lifecycleOptions.dispatch = axent::MediaSubscriptionDispatch::Direct;
    auto subscription = host_.subscribe_media_stream(
        lease_.session_id,
        gate,
        lifecycleOptions);
    mediaLifecycleGate_ = std::move(gate);
    mediaLifecycleSubscription_ = std::move(subscription);
    if (!mediaLifecycleSubscription_) {
        mediaLifecycleGate_.reset();
        LogUtf8("Embedded Axent media lifecycle gate unavailable; legacy media path remains active",
            Log::LogLevel::Warn);
        return;
    }

    LogUtf8("Embedded Axent media lifecycle gate enabled dispatch=direct");
}

bool EmbeddedAxentSource::StartMediaCoreLocked(const HidAppOptions& options)
{
    ResetOpenedMediaStreamsLocked();
    ResetKeyFrameRequestStateLocked();
    if (!startMediaCore_) {
        mediaCore_.reset();
        rendererWaitingForVideoStream_ = false;
        return true;
    }

    mediaCore_ = std::make_unique<MediaCore>([](std::string_view line) {
        LogUtf8(line, Log::LogLevel::Info, Log::LogCategory::Render);
    });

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
    renderOptions.lazyVideoWindow = true;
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
        rendererWaitingForVideoStream_ = false;
        return false;
    }
    mediaCore_->setRendererAutoStartEnabled(false);
    rendererWaitingForVideoStream_ = options.enableVideo;
    mediaCore_->setStatusText("Embedded Axent receiver starting...");
    UpdateStatsOverlayLocked();
    return true;
}

void EmbeddedAxentSource::HandlePendingMediaLifecycleActions()
{
    std::shared_ptr<MediaLifecycleGate> gate;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        gate = mediaLifecycleGate_;
    }
    if (!gate) {
        return;
    }

    auto actions = gate->drain_actions();
    for (std::size_t index = 0; index < actions.size(); ++index) {
        const auto& action = actions[index];
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const bool opened = action.event.kind == axent::MediaStreamEventKind::Opened;
            if (action.event.descriptor.kind == axent::MediaKind::Video) {
                if (opened) {
                    ++mediaLifecycleVideoOpened_;
                } else {
                    ++mediaLifecycleVideoClosed_;
                }
            } else if (action.event.descriptor.kind == axent::MediaKind::Audio) {
                if (opened) {
                    ++mediaLifecycleAudioOpened_;
                } else {
                    ++mediaLifecycleAudioClosed_;
                }
            }
        }
        bool replacementClose = false;
        if (action.event.kind == axent::MediaStreamEventKind::Closed) {
            for (std::size_t candidate = index + 1;
                 candidate < actions.size();
                 ++candidate) {
                const auto& next = actions[candidate].event;
                if (next.descriptor.kind != action.event.descriptor.kind) {
                    continue;
                }
                replacementClose = next.kind == axent::MediaStreamEventKind::Opened &&
                    next.descriptor.key.stream_id ==
                        action.event.descriptor.key.stream_id &&
                    next.descriptor.key != action.event.descriptor.key;
                break;
            }
        }

        if (!replacementClose) {
            if (action.event.kind == axent::MediaStreamEventKind::Opened) {
                HandleMediaLifecycleOpened(action.event.descriptor, action.event.reason);
            } else {
                HandleMediaLifecycleClosed(action.event.descriptor, action.event.reason);
            }
        }
        gate->acknowledge(action.revision);
    }
}

void EmbeddedAxentSource::HandleMediaLifecycleOpened(
    const axent::MediaStreamDescriptor& descriptor,
    axent::MediaStreamEventReason reason)
{
    std::lock_guard<std::recursive_mutex> dispatchLock(mediaDispatchMutex_);
    MediaCore* mediaCore = nullptr;
    std::optional<std::pair<nearcast::media::EncodedMediaKind, std::uint32_t>> streamToClose;
    bool replacement = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            return;
        }
        if (reason == axent::MediaStreamEventReason::SessionRecovery &&
            descriptor.kind == axent::MediaKind::Video) {
            sessionRecoveryStreamKey_ = descriptor.key;
            if (coordinator_ != nullptr &&
                coordinator_->ActiveSource() == CastSource::AirPlay) {
                LogUtf8("Embedded Axent keeping SessionRecovery in background while AirPlay is active");
            }
        }
        mediaCore = mediaCore_.get();
        if (descriptor.kind == axent::MediaKind::Video) {
            // A source stop closes MediaCore before the next generation is
            // opened. Re-arm the first-frame renderer gate so a same-ID
            // reopen is treated as a fresh product stream.
            rendererWaitingForVideoStream_ = options_.enableVideo;
            replacement = cachedVideoDescriptor_.has_value() &&
                cachedVideoDescriptor_->key != descriptor.key;
            if (replacement) {
                const std::uint32_t previousId = deliveredVideoStreamKey_.has_value()
                    ? deliveredVideoStreamKey_->stream_id
                    : openedVideoStreamId_;
                if (previousId != 0) {
                    streamToClose = std::make_pair(
                        nearcast::media::EncodedMediaKind::Video, previousId);
                }
                deliveredVideoStreamKey_.reset();
                openedVideoStreamId_ = 0;
                videoResumeStreamKey_ = descriptor.key;
                autoKeyFrameCatchUpPending_ = false;
                pendingAutoKeyFrameRequest_.reset();
                ++mediaLifecycleReplacementActions_;
            } else if (productStopLatch_) {
                videoResumeStreamKey_ = descriptor.key;
            }
            cachedVideoDescriptor_ = descriptor;
        } else if (descriptor.kind == axent::MediaKind::Audio) {
            replacement = cachedAudioDescriptor_.has_value() &&
                cachedAudioDescriptor_->key != descriptor.key;
            if (replacement) {
                const std::uint32_t previousId = deliveredAudioStreamKey_.has_value()
                    ? deliveredAudioStreamKey_->stream_id
                    : openedAudioStreamId_;
                if (previousId != 0) {
                    streamToClose = std::make_pair(
                        nearcast::media::EncodedMediaKind::Audio, previousId);
                }
                deliveredAudioStreamKey_.reset();
                openedAudioStreamId_ = 0;
                ++mediaLifecycleReplacementActions_;
            }
            cachedAudioDescriptor_ = descriptor;
        } else {
            return;
        }
    }

    if (mediaCore && streamToClose.has_value()) {
        mediaCore->closeStream(streamToClose->first, streamToClose->second);
    }
    LogUtf8(std::string("Embedded Axent media lifecycle Opened kind=") +
        (descriptor.kind == axent::MediaKind::Audio ? "audio" : "video") +
        " streamId=" + std::to_string(descriptor.key.stream_id) +
        " generation=" + std::to_string(descriptor.key.generation) +
        " replacement=" + (replacement ? "true" : "false"));
}

void EmbeddedAxentSource::HandleMediaLifecycleClosed(
    const axent::MediaStreamDescriptor& descriptor,
    axent::MediaStreamEventReason reason)
{
    std::lock_guard<std::recursive_mutex> dispatchLock(mediaDispatchMutex_);
    MediaCore* mediaCore = nullptr;
    StatusChangedCallback callback;
    std::uint32_t audioStreamId = 0;
    bool closeProduct = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            return;
        }
        if (reason == axent::MediaStreamEventReason::SessionRecovery &&
            descriptor.kind == axent::MediaKind::Video &&
            sessionRecoveryStreamKey_.has_value() &&
            *sessionRecoveryStreamKey_ == descriptor.key) {
            sessionRecoveryStreamKey_.reset();
        }
        if (descriptor.kind == axent::MediaKind::Video) {
            const bool awaitingReplacement = videoResumeStreamKey_.has_value() &&
                *videoResumeStreamKey_ == descriptor.key;
            if (cachedVideoDescriptor_.has_value() &&
                cachedVideoDescriptor_->key == descriptor.key) {
                cachedVideoDescriptor_.reset();
            }
            if (awaitingReplacement) {
                videoResumeStreamKey_.reset();
            }
            closeProduct = (deliveredVideoStreamKey_.has_value() &&
                *deliveredVideoStreamKey_ == descriptor.key) ||
                (awaitingReplacement && coordinatedVideoStreamId_ != 0);
            if (closeProduct) {
                deliveredVideoStreamKey_.reset();
                ++mediaLifecycleTerminalActions_;
            }
        } else if (descriptor.kind == axent::MediaKind::Audio) {
            if (cachedAudioDescriptor_.has_value() &&
                cachedAudioDescriptor_->key == descriptor.key) {
                cachedAudioDescriptor_.reset();
            }
            if (deliveredAudioStreamKey_.has_value() &&
                *deliveredAudioStreamKey_ == descriptor.key) {
                audioStreamId = deliveredAudioStreamKey_->stream_id;
                deliveredAudioStreamKey_.reset();
                openedAudioStreamId_ = 0;
                mediaCore = mediaCore_.get();
                callback = statusChanged_;
                ++mediaLifecycleTerminalActions_;
            }
        }
    }

    LogUtf8(std::string("Embedded Axent media lifecycle Closed kind=") +
        (descriptor.kind == axent::MediaKind::Audio ? "audio" : "video") +
        " streamId=" + std::to_string(descriptor.key.stream_id) +
        " generation=" + std::to_string(descriptor.key.generation) +
        " matchedProduct=" + ((closeProduct || audioStreamId != 0) ? "true" : "false"));

    if (closeProduct) {
        CloseProductCastingSessionDispatchLocked("media-source-closed", true);
        return;
    }
    if (mediaCore && audioStreamId != 0) {
        mediaCore->closeStream(nearcast::media::EncodedMediaKind::Audio, audioStreamId);
        NotifyStatusChanged(std::move(callback));
    }
}

void EmbeddedAxentSource::HandleMediaFrame(axent::MediaFrame frame)
{
    if (HandleRendererRequests()) {
        return;
    }

    // Push subscriptions deliver frames independently of the media-loop
    // worker.  Drain lifecycle actions before waiting on the frame gate so a
    // reopen generation can acknowledge its Closed -> Opened transition;
    // otherwise the first frame of a replacement stream can wait forever and
    // never reach MediaCore.
    HandlePendingMediaLifecycleActions();

    std::optional<AxentMediaPayload> payload;
    std::shared_ptr<MediaLifecycleGate> lifecycleGate;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || !mediaSubscription_) {
            return;
        }
        lifecycleGate = mediaLifecycleGate_;
        payload = bridge_.Convert(frame);
    }
    if (!payload.has_value()) {
        return;
    }

    if (!lifecycleGate || lifecycleGate->wait_until_ready(frame)) {
        PushMediaPayload(*payload, lifecycleGate);
    } else {
        std::lock_guard<std::mutex> lock(mutex_);
        ++mediaLifecycleStaleFrameDrops_;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++consumedFrames_;
        const auto now = std::chrono::steady_clock::now();
        if (!hasLastRuntimeStats_ ||
            now - lastRuntimeStatsTime_ >= kStatsTickInterval) {
            LogRuntimeStatsLocked(now);
        }
    }
    FlushPendingKeyFrameRequest();
    cv_.notify_all();
}

void EmbeddedAxentSource::HandleMediaEvent(axent::MediaEvent event)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (event.kind == axent::MediaEventKind::Dropped) {
            LogRuntimeStatsLocked(std::chrono::steady_clock::now());
        }
    }
    FlushPendingKeyFrameRequest();
    cv_.notify_all();
}

bool EmbeddedAxentSource::AuthorizeMediaPayload(const AxentMediaPayload& payload)
{
    const bool isVideo =
        payload.kind == nearcast::media::EncodedMediaKind::Video &&
        payload.stream.key.streamId != 0;
    const std::uint32_t streamId = payload.stream.key.streamId;
    CastSourceCoordinator* coordinator = nullptr;
    bool productMode = false;
    bool requestActivation = false;
    const auto now = std::chrono::steady_clock::now();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || !LeaseAcquired(lease_)) {
            return false;
        }
        coordinator = coordinator_;
        productMode = ProductModeLocked();

        const axent::StreamKey payloadKey = ToAxentStreamKey(payload.stream.key);
        const bool sessionRecoveryFrame = isVideo &&
            sessionRecoveryStreamKey_.has_value() &&
            *sessionRecoveryStreamKey_ == payloadKey;
        if (sessionRecoveryFrame && coordinator != nullptr &&
            coordinator->ActiveSource() == CastSource::AirPlay) {
            // A silent-session recovery is transport maintenance, not a new
            // user source.  Keep the generation queued until AirPlay releases
            // the product arbitration slot; otherwise its first keyframe
            // would immediately preempt an active AirPlay session.
            return false;
        }
        if (sessionRecoveryFrame && payload.keyFrame) {
            sessionRecoveryStreamKey_.reset();
        }
        if (isVideo && videoResumeStreamKey_.has_value() &&
            (*videoResumeStreamKey_ != payloadKey || !payload.keyFrame)) {
            return false;
        }

        if (productMode && productStopLatch_) {
            if (videoResumeStreamKey_.has_value()) {
                const bool descriptorResume = isVideo &&
                    videoResumeStreamKey_.has_value() &&
                    *videoResumeStreamKey_ == payloadKey && payload.keyFrame;
                if (!descriptorResume) {
                    if (!productStopLatchLogged_) {
                        productStopLatchLogged_ = true;
                        LogUtf8("Embedded Axent descriptor lifecycle suppressing media while product stop is latched");
                    }
                    return false;
                }
                ClearProductStopLatchLocked("descriptor-video-generation");
            } else {
            if (cachedVideoDescriptor_.has_value()) {
                if (!productStopLatchLogged_) {
                    productStopLatchLogged_ = true;
                    LogUtf8("Embedded Axent descriptor lifecycle suppressing current video generation "
                        "while product stop is latched streamId=" +
                        std::to_string(cachedVideoDescriptor_->key.stream_id) +
                        " generation=" +
                        std::to_string(cachedVideoDescriptor_->key.generation));
                }
                return false;
            }
            bool newVideoStream = isVideo &&
                (productStopVideoStreamId_ == 0 || productStopVideoStreamId_ != streamId);
            std::uint64_t frameGapMs = 0;
            if (isVideo && !newVideoStream && lastVideoObservation_.valid &&
                lastVideoObservation_.streamId == streamId) {
                if (now >= lastVideoObservation_.arrivalTime) {
                    frameGapMs = static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            now - lastVideoObservation_.arrivalTime).count());
                }

                std::string generationReason;
                if (!payload.stream.key.sessionId.empty() &&
                    !lastVideoObservation_.sessionId.empty() &&
                    payload.stream.key.sessionId != lastVideoObservation_.sessionId) {
                    generationReason = "session-changed";
                } else if (!payload.deviceId.empty() && !lastVideoObservation_.deviceId.empty() &&
                           payload.deviceId != lastVideoObservation_.deviceId) {
                    generationReason = "device-changed";
                } else {
                    const auto sequenceDelta = static_cast<std::int32_t>(
                        payload.stream.seqId - lastVideoObservation_.sequenceId);
                    if (sequenceDelta <= -kReplacementSequenceRollback) {
                        generationReason = "sequence-reset";
                    } else if (lastVideoObservation_.cursor > payload.stream.cursor &&
                               lastVideoObservation_.cursor - payload.stream.cursor >=
                                   kReplacementCursorRollbackUs) {
                        generationReason = "cursor-reset";
                    } else if (now >= lastVideoObservation_.arrivalTime &&
                               now - lastVideoObservation_.arrivalTime >= kReplacementStreamGap) {
                        generationReason = "media-gap";
                    }
                }

                if (!generationReason.empty() && !replacementVideoGenerationPending_) {
                    replacementVideoGenerationPending_ = true;
                    replacementVideoGenerationReason_ = generationReason;
                    LogUtf8("Embedded Axent detected replacement HID stream generation reason=" +
                        generationReason +
                        " streamId=" + std::to_string(streamId) +
                        " seq=" + std::to_string(payload.stream.seqId) +
                        " cursor=" + std::to_string(payload.stream.cursor) +
                        " frameGapMs=" + std::to_string(frameGapMs) +
                        " keyFrame=" + (payload.keyFrame ? std::string("true") : std::string("false")));
                }
                newVideoStream = replacementVideoGenerationPending_ && payload.keyFrame;
            }

            if (isVideo) {
                lastVideoObservation_ = {
                    true,
                    streamId,
                    payload.stream.seqId,
                    payload.stream.cursor,
                    payload.stream.key.sessionId,
                    payload.deviceId,
                    now,
                };
            }
            if (!newVideoStream) {
                if (!productStopLatchLogged_) {
                    productStopLatchLogged_ = true;
                    LogUtf8("Embedded Axent product stop latch suppressing media reason=" +
                        (productStopReason_.empty() ? std::string("privacy-preempt") : productStopReason_) +
                        " streamId=" + std::to_string(streamId) +
                        (isVideo
                            ? " seq=" + std::to_string(payload.stream.seqId) +
                                " cursor=" + std::to_string(payload.stream.cursor)
                            : std::string()));
                }
                return false;
            }
            const std::string clearReason = replacementVideoGenerationPending_
                ? "replacement-video-generation-" + replacementVideoGenerationReason_
                : "new-video-stream";
            ClearProductStopLatchLocked(clearReason);
            }
        } else if (isVideo) {
            lastVideoObservation_ = {
                true,
                streamId,
                payload.stream.seqId,
                payload.stream.cursor,
                payload.stream.key.sessionId,
                payload.deviceId,
                now,
            };
        }

        if (activatingVideoStreamId_ != 0) {
            return false;
        }
        if (isVideo && coordinatedVideoStreamId_ != streamId) {
            activatingVideoStreamId_ = streamId;
            requestActivation = true;
        }
    }

    if (!requestActivation) {
        if (productMode && coordinator &&
            coordinator->ActiveSource() == CastSource::AirPlay) {
            return false;
        }
        return true;
    }

    LogUtf8("Embedded Axent requesting HID source activation streamId=" +
        std::to_string(streamId));
    const bool activated = !coordinator ||
        coordinator->RequestActivate(CastSource::Hid, L"embedded Axent video stream started");
    {
        std::lock_guard<std::mutex> lock(mutex_);
        activatingVideoStreamId_ = 0;
        if (stopping_) {
            return false;
        }
        coordinatedVideoStreamId_ = streamId;
        if (!activated) {
            ArmProductStopLatchLocked("arbitration-failure");
        }
    }

    if (!activated) {
        LogUtf8("Embedded Axent HID source activation rejected streamId=" +
            std::to_string(streamId));
    }
    return activated;
}

void EmbeddedAxentSource::PushMediaPayload(
    const AxentMediaPayload& payload,
    const std::shared_ptr<MediaLifecycleGate>& expectedGate)
{
    if (HandleRendererRequests()) {
        return;
    }
    std::lock_guard<std::recursive_mutex> dispatchLock(mediaDispatchMutex_);
    std::shared_ptr<MediaLifecycleGate> lifecycleGate;
    bool pathMatches = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        lifecycleGate = mediaLifecycleGate_;
        pathMatches = LeaseAcquired(lease_) &&
            payload.stream.key.sessionId == lease_.session_id &&
            (mediaSubscription_ != nullptr || mediaConsumer_ != nullptr) &&
            lifecycleGate == expectedGate;
    }
    const axent::StreamKey payloadKey = ToAxentStreamKey(payload.stream.key);
    const axent::MediaKind payloadKind =
        payload.kind == nearcast::media::EncodedMediaKind::Audio
            ? axent::MediaKind::Audio
            : axent::MediaKind::Video;
    if (!pathMatches ||
        (lifecycleGate && !lifecycleGate->accepts(payloadKey, payloadKind))) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++mediaLifecycleStaleFrameDrops_;
        return;
    }
    if (!AuthorizeMediaPayload(payload)) {
        return;
    }

    MediaPayloadSink sink;
    MediaCore* mediaCore = nullptr;
    std::optional<nearcast::media::EncodedMediaDescriptor> streamToOpen;
    std::optional<std::pair<nearcast::media::EncodedMediaKind, std::uint32_t>> streamToClose;
    bool enableRendererForVideoStream = false;
    bool requestCatchUpAfterPush = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sink = mediaPayloadSink_;
        mediaCore = mediaCore_.get();
        if (payload.kind == nearcast::media::EncodedMediaKind::Video) {
            deliveredVideoStreamKey_ = payloadKey;
            if (videoResumeStreamKey_.has_value() &&
                *videoResumeStreamKey_ == payloadKey && payload.keyFrame) {
                videoResumeStreamKey_.reset();
            }
        } else {
            deliveredAudioStreamKey_ = payloadKey;
        }
        if (mediaCore != nullptr && payload.stream.key.streamId != 0) {
            std::uint32_t& openedStreamId =
                payload.kind == nearcast::media::EncodedMediaKind::Audio
                    ? openedAudioStreamId_
                    : openedVideoStreamId_;
            if (openedStreamId != payload.stream.key.streamId) {
                if (openedStreamId != 0) {
                    streamToClose = std::make_pair(payload.kind, openedStreamId);
                }
                streamToOpen = MakeEncodedMediaDescriptor(payload, options_);
                openedStreamId = payload.stream.key.streamId;
                if (payload.kind == nearcast::media::EncodedMediaKind::Video &&
                    rendererWaitingForVideoStream_) {
                    rendererWaitingForVideoStream_ = false;
                    enableRendererForVideoStream = true;
                }
            }
        }
        if (payload.kind == nearcast::media::EncodedMediaKind::Video &&
            payload.keyFrame &&
            autoKeyFrameCatchUpPending_) {
            autoKeyFrameCatchUpPending_ = false;
            requestCatchUpAfterPush = true;
        }
    }

    if (mediaCore) {
        if (streamToClose.has_value()) {
            mediaCore->closeStream(streamToClose->first, streamToClose->second);
        }
        if (streamToOpen.has_value()) {
            if (enableRendererForVideoStream) {
                LogUtf8("Embedded Axent video stream detected; enabling MediaCore renderer auto-start");
                mediaCore->setRendererAutoStartEnabled(true);
            }
            LogUtf8(std::string("Embedded Axent opening MediaCore ") +
                MediaKindName(streamToOpen->kind) +
                " streamId=" + std::to_string(streamToOpen->key.streamId) +
                " codec=" + streamToOpen->codec);
            mediaCore->openStream(*streamToOpen);
        }
        mediaCore->pushFrame(payload.kind, payload.stream);
        if (requestCatchUpAfterPush) {
            mediaCore->requestCatchUp("embedded-auto-keyframe");
            LogUtf8("Embedded Axent requested MediaCore catch-up after keyframe");
        }
    }
    if (sink) {
        sink(payload);
    }
}

void EmbeddedAxentSource::ResetOpenedMediaStreamsLocked()
{
    openedVideoStreamId_ = 0;
    openedAudioStreamId_ = 0;
    coordinatedVideoStreamId_ = 0;
    activatingVideoStreamId_ = 0;
    deliveredVideoStreamKey_.reset();
    deliveredAudioStreamKey_.reset();
    videoResumeStreamKey_.reset();
    sessionRecoveryStreamKey_.reset();
}

void EmbeddedAxentSource::ResetKeyFrameRequestStateLocked()
{
    pendingAutoKeyFrameRequest_.reset();
    lastAutoKeyFrameRequest_ = {};
    suppressAutoKeyFrameUntil_ = {};
    autoKeyFrameRequests_ = 0;
    controlKeyFrameRequests_ = 0;
    keyFrameRequestFailures_ = 0;
    lastObservedKeyFrames_ = 0;
    lastObservedKeyFrameTime_ = {};
    autoKeyFrameUnsupported_ = false;
    autoKeyFrameCatchUpPending_ = false;
    hasObservedKeyFrameTime_ = false;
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
    const auto deviceHealth = DeviceHealthLocked();
    const auto now = std::chrono::steady_clock::now();
    const std::uint64_t hidReadErrors = std::max(deviceHealth.readErrors, transport.read_errors);
    const std::uint64_t hidWriteErrors = std::max(deviceHealth.writeErrors, transport.write_errors);
    const std::uint64_t hidDroppedReportIds = std::max(deviceHealth.droppedReportIds, transport.dropped_reports);
    const MediaCoreStats coreStats = mediaCore_->stats();
    const auto flowOptions = mediaCore_->flowOptions();
    const auto videoQueueLimitFrames = mediaCore_->maxVideoFrames();
    const std::string videoQueueLimitText = flowOptions.maxVideoFrames == 0
        ? std::string("auto(") + std::to_string(videoQueueLimitFrames) + ")"
        : std::to_string(videoQueueLimitFrames);
    constexpr std::string_view kOverlayDivider = "----------------";

    std::ostringstream status;
    status << "source fps ";
    if (overlayRates_.valid) {
        status << "v/a " << overlayRates_.bridgeVideoPerSec << "/"
               << overlayRates_.bridgeAudioPerSec << " fps";
    } else {
        status << "collecting 1s window";
    }
    status << "\n";
    status << "core fps ";
    if (overlayRates_.valid) {
        status << "in " << overlayRates_.coreVideoInPerSec << "/"
               << overlayRates_.coreAudioInPerSec
               << " out " << overlayRates_.coreVideoOutPerSec << "/"
               << overlayRates_.coreAudioOutPerSec;
    } else {
        status << "collecting";
    }
    status << "\n";
    status << "stream  reopen v/a "
           << (mediaLifecycleVideoOpened_ == 0 ? 0 : mediaLifecycleVideoOpened_ - 1)
           << "/"
           << (mediaLifecycleAudioOpened_ == 0 ? 0 : mediaLifecycleAudioOpened_ - 1)
           << " close v/a " << mediaLifecycleVideoClosed_
           << "/" << mediaLifecycleAudioClosed_ << "\n";
    status << "age     v/a " << coreStats.lastVideoAgeMs << "/"
            << coreStats.lastAudioAgeMs << " ms";
    if (coreStats.hasLatestPacketAvDelta) {
        status << " pktAv " << FormatDurationUs(coreStats.latestPacketAvDeltaUs);
    }
    status << "\n";
    status << "av      ";
    bool wroteAvDetail = false;
    if (coreStats.hasMediaAvDelta) {
        status << "media " << FormatDurationUs(coreStats.mediaAvDeltaUs);
        wroteAvDetail = true;
    }
    if (coreStats.audioClockStatsValid) {
        if (wroteAvDetail) {
            status << " ";
        }
        status << "drift " << FormatCompactSigned(coreStats.audioClockDriftPpm, "ppm");
        wroteAvDetail = true;
    }
    if (coreStats.audioMasterFallback) {
        if (wroteAvDetail) {
            status << " ";
        }
        status << "fallback";
        wroteAvDetail = true;
    }
    if (!wroteAvDetail) {
        status << "n/a";
    }
    status << "\n";
    status << "queue   " << coreStats.currentVideoQueueFrames << "/"
           << videoQueueLimitText << " frames "
           << (coreStats.currentVideoQueueBytes / 1024ULL) << "KB\n";
    status << "latency now/front/span " << coreStats.queueLatencyMs << "/"
           << coreStats.frontLateMs << "/" << coreStats.queueSpanMs << " ms\n";
    status << "drops   q/late/resync " << coreStats.videoQueueDropped << "/"
           << coreStats.videoLateDropped << "/" << coreStats.videoResyncs << "\n";
    status << "keyreq  a/c/f " << autoKeyFrameRequests_ << "/"
           << controlKeyFrameRequests_ << "/"
           << keyFrameRequestFailures_;
    if (autoKeyFrameUnsupported_) {
        status << " unsupported";
    }
    status << "\n";
    if (mediaSubscription_) {
        status << "push    q/drop " << FormatCompactCount(subscriptionStats.queued_frames)
               << "/" << FormatCompactCount(subscriptionStats.dropped_frames)
               << " recv/deliv " << FormatCompactCount(subscriptionStats.received_frames)
               << "/" << FormatCompactCount(subscriptionStats.delivered_frames) << "\n";
    }
    if (mediaConsumer_) {
        status << "relay   q/drop " << FormatCompactCount(relayStats.queued_frames)
               << "/" << FormatCompactCount(relayStats.dropped_frames)
               << " pub/read " << FormatCompactCount(relayStats.published_frames)
               << "/" << FormatCompactCount(relayStats.read_frames) << "\n";
    }
    status << "audio   " << (mediaCore_->isMuted() ? "muted" : "play")
           << " target " << coreStats.audioDelayMs << "ms\n";
    status << "audbuf  q/cap " << coreStats.audioDelayBufferedMs
           << "/" << coreStats.audioDelayQueueCapMs
           << "ms actual " << coreStats.audioDelayActualMs << "ms\n";
    status << "audbuf  backlog " << coreStats.audioDelayBacklogMs
           << "ms trim/drop " << coreStats.audioDelayTrimDrops
           << "/" << coreStats.audioWasapiOverflowDropsTotal << "\n";
    status << kOverlayDivider << "\n";
    status << "hid     open " << (transport.open ? "yes" : "no")
           << " queued " << transport.queued_reports
           << " err/drop " << (hidReadErrors + hidWriteErrors)
           << "/" << hidDroppedReportIds << "\n";
    status << "plug    rem/arr " << deviceHealth.plugRemovals
           << "/" << deviceHealth.plugArrivals << "\n";
    status << "iface   rem/arr " << deviceHealth.hotplugRemovals
           << "/" << deviceHealth.hotplugArrivals << "\n";
    status << "clean   " << deviceHealth.disconnectCleanups
           << " reconn " << deviceHealth.reconnects << "\n";
    status << "hiderr  r/w/t/id " << hidReadErrors << "/"
           << hidWriteErrors << "/" << deviceHealth.readTimeouts
           << "/" << hidDroppedReportIds << "\n";
    status << "device  " << (acquired ? lease_.device_id : std::string("<none>")) << "\n";
    status << "streams open v/a " << openedVideoStreamId_ << "/"
           << openedAudioStreamId_;
    if (!deviceHealth.lastEventKind.empty()) {
        status << "\nlast   " << deviceHealth.lastEventKind;
        if (!deviceHealth.lastEventReason.empty()) {
            status << " " << deviceHealth.lastEventReason;
        }
        status << " " << AgeSeconds(deviceHealth.lastEventTime, now) << "s";
    } else if (!transport.last_event.empty()) {
        status << "\nlast   " << ShortOverlayText(transport.last_event);
    }
    if (!transport.last_event.empty() && !deviceHealth.lastEventKind.empty()) {
        status << "\ntrnsp  " << ShortOverlayText(transport.last_event);
    }
    if (!transport.last_error.empty()) {
        status << "\nerr    " << ShortOverlayText(transport.last_error);
    }
    status << "\n" << kOverlayDivider << "\n";
    status << FormatAirPlayOverlayText(airPlayOverlayStatus_);
    status << "\n" << kOverlayDivider << "\n";
    status << "version " << Narrow(NEARCAST_VERSION);

    mediaCore_->setStatsOverlayExtraText(status.str());
}

void EmbeddedAxentSource::LogRuntimeStatsLocked(std::chrono::steady_clock::time_point now)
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
    if (mediaCore_) {
        coreStats = mediaCore_->stats();
    }
    if (coreStats.videoKeyframes != lastObservedKeyFrames_) {
        lastObservedKeyFrames_ = coreStats.videoKeyframes;
        lastObservedKeyFrameTime_ = now;
        hasObservedKeyFrameTime_ = coreStats.videoKeyframes != 0;
    }
    MaybeQueueAutoKeyFrameRequestLocked(coreStats, now);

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
        overlayRates_ = {};
        UpdateStatsOverlayLocked();
        return;
    }

    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        now - lastRuntimeStatsTime_).count();
    const double elapsedSeconds = static_cast<double>(std::max<std::int64_t>(1, elapsedMs)) / 1000.0;
    const auto consumedDelta = DeltaCounter(consumedFrames_, lastConsumedFrames_);
    const auto bridgeVideoDelta = DeltaCounter(bridgeStats.videoFrames, lastBridgeStats_.videoFrames);
    const auto bridgeAudioDelta = DeltaCounter(bridgeStats.audioFrames, lastBridgeStats_.audioFrames);
    const auto coreVideoInDelta = DeltaCounter(coreStats.videoReceived, lastCoreStats_.videoReceived);
    const auto coreAudioInDelta = DeltaCounter(coreStats.audioReceived, lastCoreStats_.audioReceived);
    const auto coreVideoOutDelta = DeltaCounter(coreStats.videoDelivered, lastCoreStats_.videoDelivered);
    const auto coreAudioOutDelta = DeltaCounter(coreStats.audioDelivered, lastCoreStats_.audioDelivered);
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
    const bool mediaSourceEventChanged =
        transport.last_media_source_event_id != lastTransportDiagnostics_.last_media_source_event_id ||
        transport.last_media_source_event_name != lastTransportDiagnostics_.last_media_source_event_name ||
        transport.last_media_source_event_source != lastTransportDiagnostics_.last_media_source_event_source ||
        transport.last_media_source_event_state != lastTransportDiagnostics_.last_media_source_event_state ||
        transport.last_media_source_event_reason != lastTransportDiagnostics_.last_media_source_event_reason ||
        transport.last_media_source_event_has_active_stream_id !=
            lastTransportDiagnostics_.last_media_source_event_has_active_stream_id ||
        transport.last_media_source_event_active_stream_id !=
            lastTransportDiagnostics_.last_media_source_event_active_stream_id;
    if (mediaSourceEventChanged &&
        (IsTerminalMediaSourceState(transport.last_media_source_event_state) ||
         transport.last_media_source_event_reason == "source_disconnected")) {
        std::ostringstream eventLine;
        eventLine << "Embedded Axent terminal media source event: id="
                  << transport.last_media_source_event_id
                  << " name=" << transport.last_media_source_event_name
                  << " source=" << transport.last_media_source_event_source
                  << " state=" << transport.last_media_source_event_state
                  << " reason=" << transport.last_media_source_event_reason;
        if (transport.last_media_source_event_has_active_stream_id) {
            eventLine << " activeStreamId="
                      << transport.last_media_source_event_active_stream_id;
        }
        LogUtf8(eventLine.str());
    }
    RecordTransportHealthDeltasLocked(transport, lastTransportDiagnostics_);
    const auto deviceHealth = DeviceHealthLocked();

    overlayRates_.valid = true;
    overlayRates_.windowMs = static_cast<std::uint64_t>(elapsedMs);
    overlayRates_.consumedPerSec = PerSecond(consumedDelta, elapsedSeconds);
    overlayRates_.bridgeVideoPerSec = PerSecond(bridgeVideoDelta, elapsedSeconds);
    overlayRates_.bridgeAudioPerSec = PerSecond(bridgeAudioDelta, elapsedSeconds);
    overlayRates_.coreVideoInPerSec = PerSecond(coreVideoInDelta, elapsedSeconds);
    overlayRates_.coreAudioInPerSec = PerSecond(coreAudioInDelta, elapsedSeconds);
    overlayRates_.coreVideoOutPerSec = PerSecond(coreVideoOutDelta, elapsedSeconds);
    overlayRates_.coreAudioOutPerSec = PerSecond(coreAudioOutDelta, elapsedSeconds);
    UpdateStatsOverlayLocked();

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
              << " hidPlugRem/Arr=" << deviceHealth.plugRemovals << "/"
              << deviceHealth.plugArrivals
              << " hidIfaceRem/Arr=" << deviceHealth.hotplugRemovals << "/"
              << deviceHealth.hotplugArrivals
              << " hidCleanups=" << deviceHealth.disconnectCleanups
              << " hidReconnects=" << deviceHealth.reconnects
              << " hidHealthErrR/W/T/Id=" << deviceHealth.readErrors << "/"
              << deviceHealth.writeErrors << "/" << deviceHealth.readTimeouts << "/"
              << deviceHealth.droppedReportIds
              << " hidStreamsV/A/Active=" << transport.active_video_stream_id << "/"
              << transport.active_audio_stream_id << "/" << transport.active_media_streams
             << " openedStreamsV/A=" << openedVideoStreamId_ << "/" << openedAudioStreamId_
             << " coreRecvV/A=" << coreStats.videoReceived << "/" << coreStats.audioReceived
             << " coreDeliverV/A=" << coreStats.videoDelivered << "/" << coreStats.audioDelivered
             << " coreDropQueue/Late=" << coreStats.videoQueueDropped << "/" << coreStats.videoLateDropped
             << " coreResyncs=" << coreStats.videoResyncs
             << " keyFrames=" << coreStats.videoKeyframes
             << " keyReqAuto/Ctrl/Fail=" << autoKeyFrameRequests_ << "/"
             << controlKeyFrameRequests_ << "/" << keyFrameRequestFailures_
             << " keyReqUnsupported=" << (autoKeyFrameUnsupported_ ? "true" : "false")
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
        if (!transport.last_error.empty()) {
            line << " hidLastError=" << transport.last_error;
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

std::optional<EmbeddedAxentSource::PendingKeyFrameRequest>
EmbeddedAxentSource::BuildKeyFrameRequestLocked(nlohmann::json params, bool automatic) const
{
    if (!LeaseAcquired(lease_)) {
        return std::nullopt;
    }

    PendingKeyFrameRequest request;
    request.sessionId = lease_.session_id;
    request.streamId = params.value("streamId", openedVideoStreamId_);
    request.reason = params.value("reason", automatic ? "queue-latency" : "manual");
    request.automatic = automatic;
    if (request.streamId == 0) {
        return std::nullopt;
    }
    return request;
}

nlohmann::json EmbeddedAxentSource::SendKeyFrameRequest(PendingKeyFrameRequest request,
                                                        nlohmann::json params)
{
    if (!params.is_object()) {
        params = nlohmann::json::object();
    }
    params["streamId"] = request.streamId;
    params["reason"] = request.reason;

    if (request.automatic) {
        std::lock_guard<std::mutex> lock(mutex_);
        autoKeyFrameCatchUpPending_ = true;
    }

    const auto result = host_.call(request.sessionId, "video.requestKeyFrame", params);
    const bool accepted = ControlStatusAccepted(result.status);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        CompleteKeyFrameRequestLocked(request, result);
    }

    LogUtf8(std::string("Embedded Axent keyframe request ")
        + (accepted ? "accepted" : "failed")
        + " reason=" + request.reason
        + " streamId=" + std::to_string(request.streamId)
        + " controlStatus=" + axent::control_status_name(result.status));

    return {
        {"accepted", accepted},
        {"statusCode", AxentStatusCode(ProtocolStatusForHostStatus(result.status))},
        {"provider", kProviderName},
        {"controlStatus", axent::control_status_name(result.status)},
        {"streamId", request.streamId},
        {"reason", request.reason},
        {"automatic", request.automatic},
        {"result", result.body},
    };
}

void EmbeddedAxentSource::CompleteKeyFrameRequestLocked(const PendingKeyFrameRequest& request,
                                                        const axent::ControlResult& result)
{
    const bool accepted = ControlStatusAccepted(result.status);
    if (request.automatic) {
        if (accepted) {
            ++autoKeyFrameRequests_;
        } else {
            ++keyFrameRequestFailures_;
            autoKeyFrameCatchUpPending_ = false;
            if (result.status == axent::ControlStatus::NotFound) {
                autoKeyFrameUnsupported_ = true;
            }
            suppressAutoKeyFrameUntil_ =
                std::chrono::steady_clock::now() + kAutoKeyFrameFailureBackoff;
        }
        return;
    }

    ++controlKeyFrameRequests_;
    if (!accepted) {
        ++keyFrameRequestFailures_;
    }
}

void EmbeddedAxentSource::MaybeQueueAutoKeyFrameRequestLocked(
    const MediaCoreStats& coreStats,
    std::chrono::steady_clock::time_point now)
{
    if (!options_.autoKeyframeOnDrop ||
        autoKeyFrameUnsupported_ ||
        pendingAutoKeyFrameRequest_.has_value() ||
        !LeaseAcquired(lease_) ||
        openedVideoStreamId_ == 0 ||
        coreStats.videoKeyframes == 0 ||
        coreStats.queueLatencyMs < kAutoKeyFrameQueueLatencyMs) {
        return;
    }

    if (coreStats.videoKeyframes != lastObservedKeyFrames_) {
        lastObservedKeyFrames_ = coreStats.videoKeyframes;
        lastObservedKeyFrameTime_ = now;
        hasObservedKeyFrameTime_ = true;
        return;
    }

    if (!hasObservedKeyFrameTime_ ||
        now - lastObservedKeyFrameTime_ < kAutoKeyFrameMinMissingAge) {
        return;
    }
    if (lastAutoKeyFrameRequest_.time_since_epoch().count() != 0 &&
        now - lastAutoKeyFrameRequest_ < kAutoKeyFrameMinInterval) {
        return;
    }
    if (suppressAutoKeyFrameUntil_.time_since_epoch().count() != 0 &&
        now < suppressAutoKeyFrameUntil_) {
        return;
    }

    pendingAutoKeyFrameRequest_ = PendingKeyFrameRequest{
        lease_.session_id,
        openedVideoStreamId_,
        "queue-latency",
        true,
    };
    lastAutoKeyFrameRequest_ = now;
}

void EmbeddedAxentSource::FlushPendingKeyFrameRequest()
{
    std::optional<PendingKeyFrameRequest> request;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        request = std::move(pendingAutoKeyFrameRequest_);
        pendingAutoKeyFrameRequest_.reset();
    }
    if (request.has_value()) {
        (void)SendKeyFrameRequest(*request);
    }
}

nlohmann::json EmbeddedAxentSource::UnsupportedControlResult(const char* reason) const
{
    return {
        {"accepted", false},
        {"statusCode", AxentStatusCode(axent::control::ControlStatus::not_supported())},
        {"provider", kProviderName},
        {"reason", reason},
    };
}

} // namespace nearcast::sources
