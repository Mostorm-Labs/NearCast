#include "hid/HidAxtpRuntimeHost.h"

#include "CastSourceCoordinator.h"
#include "Log.h"

#include <windows.h>
#include <dbt.h>

#ifdef ERROR
#undef ERROR
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <limits>
#include <mutex>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "media/MediaCore.h"
#include "core/protocol/generated/axtp_ids_generated.h"
#include "core/protocol/generated/registry_lookup.h"
#include "core/protocol/wire/websocket_json_rpc/outbound/json_rpc_encoder.hpp"
#include "core/runtime/broker/basic_broker.hpp"
#include "core/runtime/endpoint/axtp_endpoint.hpp"
#include "profiles/media/media_host.hpp"
#include "transports/hidapi/hid_transport.hpp"
#include "transports/websocket/ix/websocket_transport.hpp"
#include "json_rpc/websocket_json_rpc_adapter.hpp"

namespace {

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

    std::wstring output(static_cast<size_t>(required), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), output.data(), required);
    return output;
}

std::string Narrow(const std::wstring& value)
{
    if (value.empty()) {
        return {};
    }

    const int required = WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        std::string fallback;
        fallback.reserve(value.size());
        for (const wchar_t ch : value) {
            fallback.push_back(ch >= 0x20 && ch <= 0x7E ? static_cast<char>(ch) : '?');
        }
        return fallback;
    }

    std::string output(static_cast<size_t>(required), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), output.data(), required, nullptr, nullptr);
    return output;
}

void LogUtf8(
    std::string_view line,
    Log::LogLevel level = Log::LogLevel::Info,
    Log::LogCategory category = Log::LogCategory::Hid)
{
    if (!Log::Enabled(level, category)) {
        return;
    }
    const std::wstring wide = Widen(line);
    Log::Write(level, category, L"%s", wide.c_str());
}

const char* ErrorName(axtp::ErrorCode code)
{
    const auto* descriptor = axtp::RegistryLookup::errorByCode(code);
    return descriptor != nullptr ? descriptor->name : "UNKNOWN_ERROR";
}

std::uint32_t GenerateRandomSeed()
{
    std::random_device device;
    const auto high = static_cast<std::uint32_t>(device()) << 16U;
    const auto low = static_cast<std::uint32_t>(device()) & 0xFFFFU;
    const auto seed = high ^ low;
    return seed == 0 ? 0x12345678U : seed;
}

std::string BytesToString(const axtp::Bytes& bytes)
{
    return std::string(bytes.begin(), bytes.end());
}

axtp::Bytes BytesFromString(std::string_view text)
{
    return axtp::Bytes(text.begin(), text.end());
}

nlohmann::json JsonFromBytesOrObject(const axtp::Bytes& bytes)
{
    if (bytes.empty()) {
        return nlohmann::json::object();
    }
    try {
        auto parsed = nlohmann::json::parse(BytesToString(bytes));
        return parsed.is_object() ? parsed : nlohmann::json::object();
    } catch (const std::exception&) {
        return nlohmann::json::object();
    }
}

std::uint32_t JsonU32Or(const nlohmann::json& body, const char* key, std::uint32_t fallback)
{
    if (!body.is_object() || !body.contains(key)) {
        return fallback;
    }
    const auto& value = body[key];
    if (value.is_number_unsigned()) {
        return value.get<std::uint32_t>();
    }
    if (value.is_number_integer()) {
        const auto signedValue = value.get<std::int64_t>();
        return signedValue > 0 ? static_cast<std::uint32_t>(signedValue) : fallback;
    }
    return fallback;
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

std::string JsonStringOr(const nlohmann::json& body, const char* key, std::string fallback)
{
    if (!body.is_object() || !body.contains(key) || !body[key].is_string()) {
        return fallback;
    }
    return body[key].get<std::string>();
}

bool IsActiveSourceState(const nlohmann::json& body)
{
    if (!body.is_object()) {
        return false;
    }
    const auto state = JsonStringOr(body, "state", "");
    if (state == "available" || state == "receiving" || state == "streaming") {
        return true;
    }
    if (body.contains("available") && body["available"].is_boolean()) {
        return body["available"].get<bool>();
    }
    return false;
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

const char* HidFlowModeName(HidFlowMode mode)
{
    switch (mode) {
    case HidFlowMode::Off:
        return "off";
    case HidFlowMode::Conservative:
        return "conservative";
    case HidFlowMode::Realtime:
        return "realtime";
    default:
        return "conservative";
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

const char* DefaultSourceForKind(axtp::mediahost::MediaKind kind)
{
    return kind == axtp::mediahost::MediaKind::Video ? "wireless_cast" : "wireless_cast_audio";
}

std::uint16_t SourceStateMethodIdForKind(axtp::mediahost::MediaKind kind)
{
    return static_cast<std::uint16_t>(kind == axtp::mediahost::MediaKind::Video
            ? axtp::MethodId::VideoGetStreamSourceState
            : axtp::MethodId::AudioGetStreamSourceState);
}

const char* SourceStateMethodNameForKind(axtp::mediahost::MediaKind kind)
{
    return kind == axtp::mediahost::MediaKind::Video
        ? "video.getStreamSourceState"
        : "audio.getStreamSourceState";
}

std::uint16_t CapabilitiesMethodIdForKind(axtp::mediahost::MediaKind kind)
{
    return static_cast<std::uint16_t>(kind == axtp::mediahost::MediaKind::Video
            ? axtp::MethodId::VideoGetStreamCapabilities
            : axtp::MethodId::AudioGetStreamCapabilities);
}

const char* CapabilitiesMethodNameForKind(axtp::mediahost::MediaKind kind)
{
    return kind == axtp::mediahost::MediaKind::Video
        ? "video.getStreamCapabilities"
        : "audio.getStreamCapabilities";
}

std::uint16_t SourceStateEventIdForKind(axtp::mediahost::MediaKind kind)
{
    return static_cast<std::uint16_t>(kind == axtp::mediahost::MediaKind::Video
            ? axtp::EventId::VideoStreamSourceStateChanged
            : axtp::EventId::AudioStreamSourceStateChanged);
}

const char* SourceStateEventNameForKind(axtp::mediahost::MediaKind kind)
{
    return kind == axtp::mediahost::MediaKind::Video
        ? "video.streamSourceStateChanged"
        : "audio.streamSourceStateChanged";
}

std::optional<axtp::mediahost::MediaKind> KindFromSourceStateEvent(std::uint16_t eventId)
{
    if (eventId == SourceStateEventIdForKind(axtp::mediahost::MediaKind::Video)) {
        return axtp::mediahost::MediaKind::Video;
    }
    if (eventId == SourceStateEventIdForKind(axtp::mediahost::MediaKind::Audio)) {
        return axtp::mediahost::MediaKind::Audio;
    }
    return std::nullopt;
}

// The deprecated 7010 provider predates NearCast's Axent-owned encoded-media
// contract. Keep this conversion local to the optional legacy target so the
// production provider never regains cpp-runtime media types.
class LegacyMediaSink final : public axtp::mediahost::IMediaStreamSink {
public:
    explicit LegacyMediaSink(MediaCore& mediaCore)
        : mediaCore_(mediaCore)
    {
    }

    void onStreamOpened(const axtp::mediahost::MediaStreamInfo& info) override
    {
        nearcast::media::EncodedMediaDescriptor descriptor;
        descriptor.key.streamId = info.streamId;
        descriptor.kind = ToKind(info.kind);
        descriptor.source = info.source;
        descriptor.codec = info.codec;
        descriptor.streamProfile = info.streamProfile;
        descriptor.cursorUnit = info.cursorUnit;
        descriptor.sampleRate = info.sampleRate;
        descriptor.channels = info.channels;
        descriptor.width = info.width;
        descriptor.height = info.height;
        if (info.metadata.is_object()) {
            descriptor.transportFormat = info.metadata.value("transportFormat", std::string{});
        }
        mediaCore_.openStream(descriptor);
    }

    void onStreamChunk(axtp::mediahost::MediaKind kind, const axtp::StreamPayload& stream) override
    {
        nearcast::media::EncodedMediaChunk chunk;
        chunk.key.streamId = stream.streamId;
        chunk.seqId = stream.seqId;
        chunk.cursor = stream.cursor;
        chunk.data.assign(stream.data.begin(), stream.data.end());
        mediaCore_.pushFrame(ToKind(kind), chunk);
    }

    void onStreamClosed(axtp::mediahost::MediaKind kind, std::uint32_t streamId) override
    {
        mediaCore_.closeStream(ToKind(kind), streamId);
    }

private:
    static nearcast::media::EncodedMediaKind ToKind(axtp::mediahost::MediaKind kind)
    {
        return kind == axtp::mediahost::MediaKind::Video
            ? nearcast::media::EncodedMediaKind::Video
            : nearcast::media::EncodedMediaKind::Audio;
    }

    MediaCore& mediaCore_;
};

struct AppReadyResult {
    bool ok = false;
    axtp::ErrorCode status = axtp::ErrorCode::RpcResponseTimeout;
    std::string stage;
    std::string sid;
    std::uint32_t randomSeed = 0;
};

enum class HidRuntimeState {
    Disconnected,
    DeviceWaiting,
    TransportConnecting,
    TransportOpening,
    TransportOpen,
    SessionOpening,
    SessionReady,
    SessionOpen,
    SourceWaiting,
    VideoOpening,
    VideoOpen,
    AudioOpening,
    AudioOpen,
    Rendering,
    Stopping,
    Stopped,
    Failed,
};

const char* StateName(HidRuntimeState state)
{
    switch (state) {
    case HidRuntimeState::Disconnected:
        return "disconnected";
    case HidRuntimeState::DeviceWaiting:
        return "device-waiting";
    case HidRuntimeState::TransportConnecting:
        return "transport-connecting";
    case HidRuntimeState::TransportOpening:
        return "transport-opening";
    case HidRuntimeState::TransportOpen:
        return "transport-open";
    case HidRuntimeState::SessionOpening:
        return "session-opening";
    case HidRuntimeState::SessionReady:
        return "session-ready";
    case HidRuntimeState::SessionOpen:
        return "session-open";
    case HidRuntimeState::SourceWaiting:
        return "source-waiting";
    case HidRuntimeState::VideoOpening:
        return "video-opening";
    case HidRuntimeState::VideoOpen:
        return "video-open";
    case HidRuntimeState::AudioOpening:
        return "audio-opening";
    case HidRuntimeState::AudioOpen:
        return "audio-open";
    case HidRuntimeState::Rendering:
        return "rendering";
    case HidRuntimeState::Stopping:
        return "stopping";
    case HidRuntimeState::Stopped:
        return "stopped";
    case HidRuntimeState::Failed:
        return "failed";
    }
    return "unknown";
}

std::uint64_t DeltaCounter(std::uint64_t current, std::uint64_t previous)
{
    return current >= previous ? current - previous : 0;
}

std::int64_t DeltaCursorUs(std::uint64_t current, std::uint64_t previous)
{
    constexpr auto kMax = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (current >= previous) {
        return static_cast<std::int64_t>(std::min(current - previous, kMax));
    }
    return -static_cast<std::int64_t>(std::min(previous - current, kMax));
}

double PerSecond(std::uint64_t delta, double elapsedSeconds)
{
    return elapsedSeconds > 0.0 ? static_cast<double>(delta) / elapsedSeconds : 0.0;
}

std::uint64_t AgeSeconds(
    std::chrono::steady_clock::time_point eventTime,
    std::chrono::steady_clock::time_point now)
{
    if (eventTime.time_since_epoch().count() == 0 || now < eventTime) {
        return 0;
    }
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(now - eventTime).count());
}

enum class SourceProbeMode {
    AllowPull,
    QueryOnly,
};

constexpr GUID kGuidDeviceInterfaceHid = {
    0x4d1e55b2,
    0xf16f,
    0x11cf,
    {0x88, 0xcb, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30},
};

constexpr auto kProductStatsSummaryInterval = std::chrono::minutes(5);
constexpr auto kProductStatsCheckInterval = std::chrono::seconds(5);
constexpr auto kIdleReadTimeoutSummaryInterval = std::chrono::minutes(5);
constexpr auto kAutoKeyFrameFailureBackoff = std::chrono::seconds(10);
constexpr auto kSilentAudioRecoveryGrace = std::chrono::seconds(8);
constexpr auto kSilentAudioRecoveryCooldown = std::chrono::seconds(20);

std::wstring UpperAscii(std::wstring_view value)
{
    std::wstring output(value);
    std::transform(output.begin(), output.end(), output.begin(), [](wchar_t ch) {
        return (ch >= L'a' && ch <= L'z') ? static_cast<wchar_t>(ch - L'a' + L'A') : ch;
    });
    return output;
}

bool IsNa20HotplugPath(std::wstring_view path)
{
    return UpperAscii(path).find(L"VID_0581&PID_2581") != std::wstring::npos;
}

bool StartsWith(std::string_view value, std::string_view prefix)
{
    return value.size() >= prefix.size() && value.substr(0, prefix.size()) == prefix;
}

bool IsRoutineStreamTrace(std::string_view line)
{
    return StartsWith(line, "video STREAM ") || StartsWith(line, "audio STREAM ");
}

std::string ShortOverlayText(std::string_view value, std::size_t maxLength = 36)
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

} // namespace

struct HidAxtpRuntimeHost::Impl {
    explicit Impl()
        : mediaCore([](std::string_view line) { LogUtf8(line); })
    {
    }

    struct RuntimeStatsSnapshot {
        bool valid = false;
        std::chrono::steady_clock::time_point time;
        axtp::HidTransportStats hid;
        axtp::mediahost::MediaStreamStats streams;
        MediaCoreStats core;
        std::uint64_t readTimeouts = 0;
        std::uint64_t traceReadErrors = 0;
        std::uint64_t traceWriteErrors = 0;
        std::uint64_t traceDroppedReportIds = 0;
        std::uint64_t autoKeyFrameFailures = 0;
    };

    struct RuntimeCursorWindowSnapshot {
        bool valid = false;
        std::chrono::steady_clock::time_point time;
        std::uint64_t videoCursor = 0;
        std::uint64_t audioCursor = 0;
        bool hasVideoCursor = false;
        bool hasAudioCursor = false;
    };

    static RuntimeCursorWindowSnapshot MakeRuntimeCursorWindowSnapshot(
        const RuntimeStatsSnapshot& snapshot)
    {
        return RuntimeCursorWindowSnapshot{
            true,
            snapshot.time,
            snapshot.core.lastVideoCursor,
            snapshot.core.lastAudioCursor,
            snapshot.core.hasVideoCursor,
            snapshot.core.hasAudioCursor,
        };
    }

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
        std::chrono::steady_clock::time_point lastPlugArrivalTime{};
        std::chrono::steady_clock::time_point lastPlugRemovalTime{};
        std::chrono::steady_clock::time_point lastEventTime{};
        std::string lastEventKind;
        std::string lastEventReason;
    };

    void SetState(HidRuntimeState next, std::string_view detail = {})
    {
        runtimeState = next;
        std::ostringstream line;
        line << "HID state=" << StateName(next);
        if (!detail.empty()) {
            line << " " << detail;
        }
        const auto text = line.str();
        LogUtf8(text);
        NotifyStatusChanged();
    }

    void RecordDeviceEvent(std::string_view kind, std::string_view reason, bool updateLast = true)
    {
        std::lock_guard<std::mutex> lock(deviceHealthMutex);
        const auto now = std::chrono::steady_clock::now();
        if (kind == "arrival") {
            ++deviceHealth.hotplugArrivals;
            RecordPhysicalHotplugLocked(deviceHealth.lastPlugArrivalTime, deviceHealth.plugArrivals, now);
        } else if (kind == "remove") {
            ++deviceHealth.hotplugRemovals;
            RecordPhysicalHotplugLocked(deviceHealth.lastPlugRemovalTime, deviceHealth.plugRemovals, now);
        } else if (kind == "disconnect") {
            ++deviceHealth.disconnectCleanups;
        } else if (kind == "open-failed") {
            ++deviceHealth.openFailures;
        } else if (kind == "open-ok") {
            ++deviceHealth.openSuccesses;
        } else if (kind == "reconnect") {
            ++deviceHealth.reconnects;
        } else if (kind == "read-error") {
            ++deviceHealth.readErrors;
        } else if (kind == "write-error") {
            ++deviceHealth.writeErrors;
        } else if (kind == "read-timeout") {
            ++deviceHealth.readTimeouts;
        } else if (kind == "report-id") {
            ++deviceHealth.droppedReportIds;
        }
        if (updateLast) {
            deviceHealth.lastEventTime = now;
            deviceHealth.lastEventKind.assign(kind);
            deviceHealth.lastEventReason.assign(reason);
        }
    }

    void RecordPhysicalHotplugLocked(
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

    DeviceHealthSnapshot CaptureDeviceHealth() const
    {
        std::lock_guard<std::mutex> lock(deviceHealthMutex);
        return deviceHealth;
    }

    void SetStatusChangedCallback(StatusChangedCallback callback)
    {
        statusChanged = std::move(callback);
    }

    void NotifyStatusChanged()
    {
        if (statusChanged) {
            statusChanged();
        }
    }

    std::size_t ActiveStreamCount() const
    {
        return registry ? registry->activeStreamCount() : 0;
    }

    bool ProductMode() const
    {
        return !options.debugUi;
    }

    HidFlowMode CurrentFlowMode() const
    {
        return static_cast<HidFlowMode>(flowModeValue.load(std::memory_order_relaxed));
    }

    void StoreFlowMode(HidFlowMode mode)
    {
        flowModeValue.store(static_cast<int>(mode), std::memory_order_relaxed);
    }

    void LogMediaTrace(std::string_view line) const
    {
        if (ProductMode() && IsRoutineStreamTrace(line)) {
            return;
        }
        const auto level = IsRoutineStreamTrace(line) ? Log::LogLevel::Debug : Log::LogLevel::Info;
        LogUtf8(line, level, Log::LogCategory::Media);
    }

    void ArmProductStopLatch(std::string_view reason)
    {
        productStopLatch = true;
        mediaCore.setRendererAutoStartEnabled(false);
        LogUtf8("HID product stop latch armed reason=" + std::string(reason));
    }

    void CloseProductCastingSession(std::string_view reason, bool waitForNextSourceState)
    {
        StopActiveStreams(reason);
        mediaCore.flush();
        mediaCore.setMuted(true);
        mediaCore.closeWindow();
        if (waitForNextSourceState && ProductMode()) {
            ArmProductStopLatch(reason);
        }
        if (sourceCoordinator && ProductMode()) {
            sourceCoordinator->Release(CastSource::Hid, Widen(reason));
        }
    }

    void CloseProductCastingSessionLocal(std::string_view reason, bool waitForNextSourceState)
    {
        if (pullCoordinator) {
            pullCoordinator->clearAll(reason);
        }
        CloseActiveStreamsLocal(reason);
        mediaCore.flush();
        mediaCore.setMuted(true);
        mediaCore.closeWindow();
        if (waitForNextSourceState && ProductMode()) {
            ArmProductStopLatch(reason);
        }
        if (sourceCoordinator && ProductMode()) {
            sourceCoordinator->Release(CastSource::Hid, Widen(reason));
        }
    }

    void BeginProductPrivacyStop(std::string_view reason)
    {
        if (pullCoordinator) {
            pullCoordinator->clearAll(reason);
        }
        mediaCore.flush();
        mediaCore.setMuted(true);
        if (ProductMode()) {
            ArmProductStopLatch(reason);
        }
        mediaCore.closeWindow();
        if (sourceCoordinator && ProductMode()) {
            sourceCoordinator->Release(CastSource::Hid, Widen(reason));
        }
        privacyProtocolCloseReason = std::string(reason);
        privacyProtocolClosePending = true;
    }

    HRESULT StopForPrivacyOnRunThread(std::wstring_view reason)
    {
        const std::wstring reasonText(reason);
        const std::string narrowReason = Narrow(reasonText);
        const std::string closeReason = narrowReason.empty() ? "privacy-preempt" : narrowReason;
        Log::Write(L"HID ForceStopForPrivacy executing on run loop reason=%s", reasonText.c_str());
        SetState(HidRuntimeState::Stopping, "privacy-preempt");
        if (ProductMode()) {
            BeginProductPrivacyStop(closeReason);
            SetState(HidRuntimeState::SessionOpen, "privacy preempted; protocol close pending");
            mediaCore.setStatusText("HID casting hidden for source privacy arbitration.");
            return S_OK;
        }
        CloseProductCastingSession(closeReason, true);
        SetState(HidRuntimeState::SessionOpen, "privacy preempted");
        mediaCore.setStatusText("HID casting stopped for source privacy arbitration.");
        return S_OK;
    }

    bool HandlePrivacyStopRequest()
    {
        std::wstring reason;
        {
            std::lock_guard<std::mutex> lock(privacyStopMutex);
            if (!privacyStopRequested) {
                return false;
            }
            reason = privacyStopReason;
            privacyStopRequested = false;
        }

        const HRESULT hr = StopForPrivacyOnRunThread(reason);
        {
            std::lock_guard<std::mutex> lock(privacyStopMutex);
            privacyStopResult = hr;
            privacyStopCompleted = true;
        }
        privacyStopCv.notify_all();
        return true;
    }

    bool HandlePrivacyProtocolClose()
    {
        if (!privacyProtocolClosePending) {
            return false;
        }
        privacyProtocolClosePending = false;
        const std::string reason = privacyProtocolCloseReason.empty()
            ? "privacy-preempt"
            : privacyProtocolCloseReason;
        privacyProtocolCloseReason.clear();
        LogUtf8("HID completing privacy protocol close reason=" + reason);
        StopActiveStreams(reason, true);
        mediaCore.flush();
        mediaCore.setMuted(true);
        mediaCore.closeWindow();
        SetState(HidRuntimeState::SessionOpen, "privacy protocol close complete");
        mediaCore.setStatusText("HID casting stopped for source privacy arbitration.");
        return true;
    }

    bool HandleControlKeyFrameRequest()
    {
        nlohmann::json params;
        {
            std::lock_guard<std::mutex> lock(controlCommandMutex);
            if (!controlKeyFrameRequested) {
                return false;
            }
            params = std::move(controlKeyFrameParams);
            controlKeyFrameRequested = false;
        }

        auto result = RequestKeyFrame(std::move(params));
        ++controlKeyFrameRequests;
        {
            std::lock_guard<std::mutex> lock(controlCommandMutex);
            controlKeyFrameResult = std::move(result);
            controlKeyFrameCompleted = true;
        }
        controlCommandCv.notify_all();
        NotifyStatusChanged();
        return true;
    }

    bool PrepareSourceActivation(const nlohmann::json& body, std::string_view origin, bool mayClearProductLatch)
    {
        if (!ProductMode() || !IsActiveSourceState(body)) {
            return true;
        }

        if (productStopLatch) {
            if (!mayClearProductLatch) {
                LogUtf8("HID product source state suppressed while waiting for a new device event origin=" +
                    std::string(origin) + " body=" + body.dump());
                return false;
            }
            productStopLatch = false;
            mediaCore.setRendererAutoStartEnabled(true);
            LogUtf8("HID product stop latch cleared by source state origin=" + std::string(origin));
        } else {
            mediaCore.setRendererAutoStartEnabled(true);
        }

        if (sourceCoordinator &&
            !sourceCoordinator->RequestActivate(CastSource::Hid, Widen("hid source state " + std::string(origin)))) {
            LogUtf8("HID source activation rejected by privacy coordinator origin=" + std::string(origin));
            CloseProductCastingSession("arbitration-failure", true);
            return false;
        }
        return true;
    }

    void CreateMediaSessionObjects()
    {
        broker = std::make_unique<axtp::BasicBroker<>>();

        axtp::mediahost::MediaHostOptions mediaOptions;
        mediaOptions.acceptVideo = options.enableVideo;
        mediaOptions.acceptAudio = options.enableAudio;
        mediaOptions.openMode = axtp::mediahost::OpenMode::ReceiverPull;
        mediaOptions.source = "wireless_cast";
        mediaOptions.audioFormat = "adts";
        mediaOptions.audioSampleRate = options.audioSampleRate;
        mediaOptions.audioChannels = options.audioChannels;
        mediaOptions.dumpDir = options.dumpDir;
        mediaOptions.streamSink = &legacyMediaSink;

        registry = std::make_unique<axtp::mediahost::MediaStreamRegistry>(
            mediaOptions, [this](std::string_view line) { LogMediaTrace(line); });
        pullCoordinator = std::make_unique<axtp::mediahost::MediaPullCoordinator>(
            *registry, "", std::chrono::milliseconds(options.timeoutMs),
            [this](std::string_view line) { LogMediaTrace(line); });
        closeCoordinator = std::make_unique<axtp::mediahost::MediaCloseCoordinator>(
            "", std::chrono::milliseconds(options.timeoutMs), [this](std::string_view line) { LogMediaTrace(line); });

        axtp::mediahost::installMediaHostHandlers(*broker, *registry);
        broker->registerEventHandler([this](const axtp::BrokerContext&, const axtp::RpcPayload& event) {
            std::ostringstream out;
            out << "HID event id=0x" << std::hex << std::uppercase << event.methodOrEventId;
            if (!event.meta.jsonMethodOrEventName.empty()) {
                out << " name=" << event.meta.jsonMethodOrEventName;
            }
            if (!event.body.empty()) {
                out << " body=" << BytesToString(event.body);
            }
            LogUtf8(out.str());
            HandlePullCoordinatorEvent(event);
            BroadcastWsEvent(event);
        });
    }

    void LogFailure(std::string_view stage, axtp::ErrorCode status, std::string_view detail = {})
    {
        std::ostringstream detailLine;
        detailLine << "stage=" << stage << " status=" << ErrorName(status)
                   << " activeStreams=" << ActiveStreamCount();
        if (!sid.empty()) {
            detailLine << " sid=" << sid;
        }
        if (!detail.empty()) {
            detailLine << " detail=" << detail;
        }
        SetState(HidRuntimeState::Failed, detailLine.str());
    }

    void LogHidDeviceCandidates() const
    {
        const auto devices = axtp::enumerateHidDevices(
            static_cast<std::uint16_t>(options.vid),
            static_cast<std::uint16_t>(options.pid));

        std::ostringstream header;
        header << "HID enumerate candidates count=" << devices.size()
               << " filterVid=" << axtp::mediahost::toHexU32(options.vid)
               << " filterPid=" << axtp::mediahost::toHexU32(options.pid)
               << " filterUsagePage=" << axtp::mediahost::toHexU32(options.usagePage)
               << " filterUsage=" << axtp::mediahost::toHexU32(options.usage);
        if (!options.path.empty()) {
            header << " requestedPath=" << Narrow(options.path);
        }
        if (!options.serial.empty()) {
            header << " requestedSerial=" << Narrow(options.serial);
        }
        LogUtf8(header.str());

        for (std::size_t index = 0; index < devices.size(); ++index) {
            const auto& device = devices[index];
            std::ostringstream line;
            line << "HID candidate[" << index << "]"
                 << " path=" << device.path
                 << " vid=" << axtp::mediahost::toHexU32(device.vendorId)
                 << " pid=" << axtp::mediahost::toHexU32(device.productId)
                 << " serial=" << device.serialNumber
                 << " manufacturer=" << device.manufacturer
                 << " product=" << device.product
                 << " usagePage=" << axtp::mediahost::toHexU32(device.usagePage)
                 << " usage=" << axtp::mediahost::toHexU32(device.usage)
                 << " interface=" << device.interfaceNumber
                 << " bus=" << device.busType;
            LogUtf8(line.str());
        }
    }

    void OnHidReportTrace(const axtp::HidReportTrace& trace)
    {
        std::lock_guard<std::mutex> traceLock(hidTraceMutex);
        switch (trace.kind) {
        case axtp::HidReportTraceKind::ReadTimeout: {
            RecordDeviceEvent("read-timeout", "hid-read-timeout", false);
            const auto total = traceReadTimeouts.fetch_add(1) + 1;
            const auto consecutive = consecutiveReadTimeouts.fetch_add(1) + 1;
            const auto now = std::chrono::steady_clock::now();
            if (!idleReadTimeoutActive) {
                idleReadTimeoutActive = true;
                lastIdleReadTimeoutSummary = now;
                std::ostringstream line;
                line << "HID idle read timeout started total=" << total
                     << " consecutive=" << consecutive
                     << " timeoutMs=" << trace.timeoutMs;
                LogUtf8(line.str());
            } else if (now - lastIdleReadTimeoutSummary >= kIdleReadTimeoutSummaryInterval) {
                lastIdleReadTimeoutSummary = now;
                std::ostringstream line;
                line << "HID idle read timeout summary total=" << total
                     << " consecutive=" << consecutive
                     << " timeoutMs=" << trace.timeoutMs;
                LogUtf8(line.str());
            }
            break;
        }
        case axtp::HidReportTraceKind::ReadError: {
            RecordDeviceEvent("read-error", trace.message.empty() ? "hid-read-error" : trace.message);
            consecutiveReadTimeouts.store(0);
            idleReadTimeoutActive = false;
            const auto total = traceReadErrors.fetch_add(1) + 1;
            if (total <= 5 || (total % 20) == 0) {
                std::ostringstream line;
                line << "HID trace read-error total=" << total
                     << " timeoutMs=" << trace.timeoutMs
                     << " message=" << trace.message;
                LogUtf8(line.str());
            }
            if (IsNa20ReconnectPending()) {
                LogUtf8("HID trace read-error folded into pending NA20 reconnect");
            } else {
                RequestNa20DisconnectCleanup("hid-read-error");
            }
            break;
        }
        case axtp::HidReportTraceKind::WriteError: {
            RecordDeviceEvent("write-error", trace.message.empty() ? "hid-write-error" : trace.message);
            const auto total = traceWriteErrors.fetch_add(1) + 1;
            if (total <= 5 || (total % 20) == 0) {
                std::ostringstream line;
                line << "HID trace write-error total=" << total
                     << " size=" << trace.size
                     << " message=" << trace.message;
                LogUtf8(line.str());
            }
            RequestNa20Reconnect("hid-write-error");
            break;
        }
        case axtp::HidReportTraceKind::DroppedReportId: {
            RecordDeviceEvent("report-id", "dropped-report-id");
            consecutiveReadTimeouts.store(0);
            idleReadTimeoutActive = false;
            const auto total = traceDroppedReportIds.fetch_add(1) + 1;
            if (total <= 10 || (total % 50) == 0) {
                std::ostringstream line;
                line << "HID trace dropped-report-id total=" << total
                     << " got=0x" << std::hex << std::uppercase << static_cast<unsigned int>(trace.reportId)
                     << " expected=0x" << static_cast<unsigned int>(trace.expectedReportId)
                     << std::dec << " size=" << trace.size;
                LogUtf8(line.str());
            }
            break;
        }
        case axtp::HidReportTraceKind::ReadReport:
        case axtp::HidReportTraceKind::AcceptedReport:
            LogIdleReadTimeoutRecovered();
            consecutiveReadTimeouts.store(0);
            break;
        case axtp::HidReportTraceKind::WriteFrame:
        case axtp::HidReportTraceKind::WriteReport:
            break;
        }
    }

    void LogIdleReadTimeoutRecovered()
    {
        if (!idleReadTimeoutActive) {
            return;
        }
        const auto consecutive = consecutiveReadTimeouts.load();
        const auto total = traceReadTimeouts.load();
        if (consecutive != 0) {
            std::ostringstream line;
            line << "HID idle read timeout recovered consecutive=" << consecutive
                 << " total=" << total;
            LogUtf8(line.str());
        }
        idleReadTimeoutActive = false;
    }

    void ResetProtocolSessionObjects()
    {
        endpoint.reset();
        closeCoordinator.reset();
        pullCoordinator.reset();
        registry.reset();
        broker.reset();
        sid.clear();
        preferredVideoMaxDataSize = 0;
        preferredAudioMaxDataSize = 0;
        lastObservedActiveStreams = 0;
        nextRequestId = 0x20000000U;
    }

    axtp::HidTransportOptions BuildHidTransportOptions()
    {
        axtp::HidTransportOptions hidOptions;
        hidOptions.vendorId = static_cast<std::uint16_t>(options.vid);
        hidOptions.productId = static_cast<std::uint16_t>(options.pid);
        hidOptions.usagePage = static_cast<std::uint16_t>(options.usagePage);
        hidOptions.usage = static_cast<std::uint16_t>(options.usage);
        hidOptions.devicePath = Narrow(options.path);
        hidOptions.serialNumber = Narrow(options.serial);
        hidOptions.reportId = static_cast<std::uint8_t>(options.reportId);
        hidOptions.inputReportSize = static_cast<size_t>(options.inputReportSize);
        hidOptions.outputReportSize = static_cast<size_t>(options.outputReportSize);
        hidOptions.readBufferSize = static_cast<size_t>(options.readBufferSize);
        hidOptions.maxReportsPerPoll = static_cast<size_t>(options.maxReportsPerPoll);
        hidOptions.useReadThread = true;
        hidOptions.readThreadTimeoutMs = 1000;
        hidOptions.reportTrace = [this](const axtp::HidReportTrace& trace) {
            OnHidReportTrace(trace);
        };
        return hidOptions;
    }

    void LogHidOpenOptions(const axtp::HidTransportOptions& hidOptions, std::string_view reason) const
    {
        const auto inputReportSizeText =
            hidOptions.inputReportSize == 0 ? std::string("auto") : std::to_string(hidOptions.inputReportSize);
        const auto outputReportSizeText =
            hidOptions.outputReportSize == 0 ? std::string("auto") : std::to_string(hidOptions.outputReportSize);
        std::ostringstream openLog;
        openLog << "Opening HID AXTP reason=" << reason
                << " path=" << hidOptions.devicePath
                << " vid=" << axtp::mediahost::toHexU32(options.vid)
                << " pid=" << axtp::mediahost::toHexU32(options.pid)
                << " usagePage=" << axtp::mediahost::toHexU32(options.usagePage)
                << " usage=" << axtp::mediahost::toHexU32(options.usage)
                << " reportId=0x" << std::hex << std::uppercase << options.reportId
                << std::dec
                << " inputReportSize=" << inputReportSizeText
                << " outputReportSize=" << outputReportSizeText
                << " readBufferSize=" << options.readBufferSize
                << " writeTimeoutMs=" << hidOptions.writeTimeoutMs;
        LogUtf8(openLog.str());
    }

    void RequestNa20DisconnectCleanup(std::string_view reason)
    {
        if (!initialized || shutdownStarted.load() || stopRequested.load()) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(deviceEventMutex);
            if (na20DisconnectRequested) {
                return;
            }
            na20DisconnectRequested = true;
            na20DisconnectReason = std::string(reason);
        }
        LogUtf8("HID NA20 disconnect cleanup requested reason=" + std::string(reason));
    }

    void RequestNa20Arrival(std::string_view reason)
    {
        if (shutdownStarted.load() || stopRequested.load()) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(deviceEventMutex);
            na20ArrivalRequested = true;
            na20ArrivalReason = std::string(reason);
        }
        LogUtf8("HID NA20 arrival requested reason=" + std::string(reason));
    }

    void RequestNa20Reconnect(std::string_view reason)
    {
        if (!initialized || shutdownStarted.load() || stopRequested.load()) {
            return;
        }
        bool clearedReadErrorDisconnect = false;
        {
            std::lock_guard<std::mutex> lock(deviceEventMutex);
            if (na20DisconnectRequested && na20DisconnectReason == "hid-read-error") {
                na20DisconnectRequested = false;
                na20DisconnectReason.clear();
                clearedReadErrorDisconnect = true;
            }
            if (na20ReconnectRequested) {
                return;
            }
            na20ReconnectRequested = true;
            na20ReconnectReason = std::string(reason);
        }
        if (clearedReadErrorDisconnect) {
            LogUtf8("HID NA20 reconnect superseded pending read-error cleanup");
        }
        LogUtf8("HID NA20 reconnect requested reason=" + std::string(reason));
    }

    bool IsNa20ReconnectPending()
    {
        std::lock_guard<std::mutex> lock(deviceEventMutex);
        return na20ReconnectRequested;
    }

    void CleanupNa20Session(std::string_view reason)
    {
        const std::string reasonText(reason);
        RecordDeviceEvent("disconnect", reasonText);
        LogUtf8("HID cleaning NA20 session reason=" + reasonText);
        SetState(HidRuntimeState::Stopping, "na20 disconnect reason=" + reasonText);

        if (ProductMode()) {
            CloseProductCastingSessionLocal(reasonText, true);
        } else {
            if (pullCoordinator) {
                pullCoordinator->clearAll(reasonText);
            }
            CloseActiveStreamsLocal(reasonText);
            mediaCore.flush();
            mediaCore.setMuted(true);
        }

        if (transport && transport->isOpen()) {
            transport->close();
        }
        transport.reset();
        ResetProtocolSessionObjects();
        lastRuntimeStats = {};
        lastRuntimeCursorWindowStats = {};
        hasLastAutoKeyFrameRequest = false;
        autoKeyFrameUnsupported = false;
        mediaCore.setStatusText("Waiting for NA20 HID device arrival...");
        if (ProductMode()) {
            mediaCore.setRendererAutoStartEnabled(false);
        }
        SetState(HidRuntimeState::DeviceWaiting, "reason=" + reasonText);
    }

    bool HandleNa20DisconnectRequest()
    {
        std::string reason;
        {
            std::lock_guard<std::mutex> lock(deviceEventMutex);
            if (!na20DisconnectRequested) {
                return false;
            }
            reason = na20DisconnectReason.empty() ? "na20-disconnected" : na20DisconnectReason;
            na20DisconnectRequested = false;
            na20DisconnectReason.clear();
        }
        CleanupNa20Session(reason);
        return true;
    }

    bool HandleNa20ReconnectRequest()
    {
        std::string reason;
        {
            std::lock_guard<std::mutex> lock(deviceEventMutex);
            if (!na20ReconnectRequested) {
                return false;
            }
            reason = na20ReconnectReason.empty() ? "na20-reconnect" : na20ReconnectReason;
            na20ReconnectRequested = false;
            na20ReconnectReason.clear();
        }

        RecordDeviceEvent("reconnect", reason);
        LogUtf8("HID reconnecting NA20 session reason=" + reason);
        SetState(HidRuntimeState::Stopping, "na20 reconnect reason=" + reason);

        if (pullCoordinator) {
            pullCoordinator->clearAll(reason);
        }
        CloseActiveStreamsLocal(reason);
        mediaCore.flush();
        mediaCore.setMuted(true);

        if (transport && transport->isOpen()) {
            transport->close();
        }
        transport.reset();
        ResetProtocolSessionObjects();
        lastRuntimeStats = {};
        lastRuntimeCursorWindowStats = {};
        hasLastAutoKeyFrameRequest = false;
        suppressAutoKeyFrameUntil = std::chrono::steady_clock::now() + kAutoKeyFrameFailureBackoff;
        autoKeyFrameUnsupported = false;
        mediaCore.setStatusText("Reconnecting NA20 HID session...");

        if (ProductMode()) {
            mediaCore.setRendererAutoStartEnabled(false);
        }

        if (!TryOpenNa20Session(reason, SourceProbeMode::AllowPull)) {
            LogUtf8("HID NA20 reconnect open failed reason=" + reason);
            return true;
        }

        LogUtf8("HID NA20 reconnect completed reason=" + reason);
        return true;
    }

    bool TryOpenNa20Session(std::string_view reason, SourceProbeMode probeMode)
    {
        if (shutdownStarted.load() || stopRequested.load()) {
            return false;
        }
        if (transport && transport->isOpen() && endpoint && broker) {
            return true;
        }

        const std::string reasonText(reason);
        SetState(HidRuntimeState::TransportConnecting, "reason=" + reasonText);
        LogHidDeviceCandidates();

        if (transport && transport->isOpen()) {
            transport->close();
        }
        transport.reset();
        ResetProtocolSessionObjects();
        CreateMediaSessionObjects();

        auto hidOptions = BuildHidTransportOptions();
        LogHidOpenOptions(hidOptions, reasonText);
        transport = std::make_unique<axtp::HidTransport>(hidOptions);
        transport->open();
        if (!transport->isOpen()) {
            RecordDeviceEvent("open-failed", reasonText);
            LogUtf8("HID NA20 open failed reason=" + reasonText + "; waiting for device arrival");
            transport.reset();
            ResetProtocolSessionObjects();
            mediaCore.setStatusText("Waiting for NA20 HID device arrival...");
            if (ProductMode()) {
                mediaCore.setRendererAutoStartEnabled(false);
            }
            SetState(HidRuntimeState::DeviceWaiting, "open failed reason=" + reasonText);
            return false;
        }
        const auto& activeHidOptions = transport->options();
        RecordDeviceEvent("open-ok", reasonText);
        {
            std::ostringstream negotiated;
            negotiated << "HID AXTP report size negotiated reason=" << reasonText
                       << " inputReportSize=" << activeHidOptions.inputReportSize
                       << " outputReportSize=" << activeHidOptions.outputReportSize
                       << " readBufferSize=" << activeHidOptions.readBufferSize
                       << " preferredFrameSize=" << transport->profile().preferredFrameSize;
            LogUtf8(negotiated.str());
        }
        endpoint = std::make_unique<axtp::AxtpEndpoint<axtp::BasicBroker<>>>(*broker);
        endpoint->attachTransport(*transport);
        SetState(HidRuntimeState::TransportOpen, "reason=" + reasonText);

        SetState(HidRuntimeState::SessionOpening, "app-ready reason=" + reasonText);
        const auto ready = EnsureAppReady();
        if (!ready.ok) {
            LogUtf8("HID APP_READY failed reason=" + reasonText +
                " stage=" + ready.stage + " status=" + ErrorName(ready.status));
            transport->close();
            transport.reset();
            ResetProtocolSessionObjects();
            mediaCore.setStatusText("Waiting for NA20 HID device arrival...");
            if (ProductMode()) {
                mediaCore.setRendererAutoStartEnabled(false);
            }
            SetState(HidRuntimeState::DeviceWaiting, "app-ready failed reason=" + reasonText);
            return false;
        }

        sid = ready.sid;
        closeCoordinator->setSid(sid);
        pullCoordinator->setSid(sid);
        RefreshPullOpenParamExtras();
        if (probeMode == SourceProbeMode::AllowPull) {
            productStopLatch = false;
            mediaCore.setRendererAutoStartEnabled(true);
        } else if (ProductMode()) {
            mediaCore.setRendererAutoStartEnabled(false);
        }
        mediaCore.setStatusText("HID AXTP session ready. Waiting for wireless cast source...");
        LogUtf8("HID APP_READY ok reason=" + reasonText + " sid=" + sid +
            " randomSeed=" + axtp::mediahost::toHexU32(ready.randomSeed) +
            " probeMode=" + (probeMode == SourceProbeMode::AllowPull ? "allow-pull" : "query-only"));
        SetState(HidRuntimeState::SessionReady, "sid=" + sid);
        SetState(HidRuntimeState::SourceWaiting,
            probeMode == SourceProbeMode::AllowPull
                ? "receiver-pull waiting for source state"
                : "query-only probe; waiting for device source event");
        ProbeInitialSourceStates(probeMode);
        return true;
    }

    bool HandleNa20ArrivalRequest()
    {
        std::string reason;
        {
            std::lock_guard<std::mutex> lock(deviceEventMutex);
            if (!na20ArrivalRequested) {
                return false;
            }
            reason = na20ArrivalReason.empty() ? "device-arrival" : na20ArrivalReason;
            na20ArrivalRequested = false;
            na20ArrivalReason.clear();
        }
        if (transport && transport->isOpen()) {
            LogUtf8("HID NA20 arrival ignored because session is already open reason=" + reason);
            return false;
        }
        return TryOpenNa20Session(reason, SourceProbeMode::QueryOnly);
    }

    static LRESULT CALLBACK HotplugWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        if (message == WM_NCCREATE) {
            auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }

        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self && message == WM_DEVICECHANGE) {
            self->HandleHotplugMessage(wParam, lParam);
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    void HandleHotplugMessage(WPARAM wParam, LPARAM lParam)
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
        if (!IsNa20HotplugPath(path)) {
            return;
        }

        const bool arrival = wParam == DBT_DEVICEARRIVAL;
        Log::Write(L"HID NA20 hotplug %s path=%s",
            arrival ? L"arrival" : L"remove",
            path.c_str());
        if (arrival) {
            RecordDeviceEvent("arrival", "device-arrival");
            RequestNa20Arrival("device-arrival");
        } else {
            RecordDeviceEvent("remove", "device-remove");
            RequestNa20DisconnectCleanup("device-remove");
        }
    }

    bool CreateHotplugWindow()
    {
        if (hotplugWindow) {
            return true;
        }

        HINSTANCE instance = GetModuleHandleW(nullptr);
        constexpr const wchar_t* kClassName = L"NearCastHidHotplugWindow";
        WNDCLASSW wc{};
        wc.lpfnWndProc = &Impl::HotplugWndProc;
        wc.hInstance = instance;
        wc.lpszClassName = kClassName;

        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            Log::Write(L"HID hotplug window class registration failed error=%lu", GetLastError());
            return false;
        }

        hotplugWindow = CreateWindowExW(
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
        if (!hotplugWindow) {
            Log::Write(L"HID hotplug message window creation failed error=%lu", GetLastError());
            return false;
        }
        hotplugWindowThreadId = GetCurrentThreadId();

        DEV_BROADCAST_DEVICEINTERFACE_W filter{};
        filter.dbcc_size = sizeof(filter);
        filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        filter.dbcc_classguid = kGuidDeviceInterfaceHid;
        hotplugNotification = RegisterDeviceNotificationW(
            hotplugWindow,
            &filter,
            DEVICE_NOTIFY_WINDOW_HANDLE);
        if (!hotplugNotification) {
            Log::Write(L"HID hotplug notification registration failed error=%lu", GetLastError());
            DestroyWindow(hotplugWindow);
            hotplugWindow = nullptr;
            hotplugWindowThreadId = 0;
            return false;
        }

        Log::Write(L"HID hotplug listener registered for NA20 VID_0581&PID_2581.");
        return true;
    }

    void DestroyHotplugWindow()
    {
        if (hotplugNotification) {
            UnregisterDeviceNotification(hotplugNotification);
            hotplugNotification = nullptr;
        }
        if (hotplugWindow) {
            if (hotplugWindowThreadId == GetCurrentThreadId()) {
                DestroyWindow(hotplugWindow);
            } else {
                PostMessageW(hotplugWindow, WM_CLOSE, 0, 0);
            }
            hotplugWindow = nullptr;
            hotplugWindowThreadId = 0;
        }
    }

    void PumpHotplugMessages()
    {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    RuntimeStatsSnapshot CaptureRuntimeStats(std::chrono::steady_clock::time_point now) const
    {
        RuntimeStatsSnapshot snapshot;
        snapshot.valid = true;
        snapshot.time = now;
        if (transport) {
            snapshot.hid = transport->stats();
        }
        if (registry) {
            snapshot.streams = registry->stats();
        }
        snapshot.core = mediaCore.stats();
        snapshot.readTimeouts = traceReadTimeouts.load();
        snapshot.traceReadErrors = traceReadErrors.load();
        snapshot.traceWriteErrors = traceWriteErrors.load();
        snapshot.traceDroppedReportIds = traceDroppedReportIds.load();
        snapshot.autoKeyFrameFailures = autoKeyFrameFailures;
        return snapshot;
    }

    nlohmann::json FlowControlState() const
    {
        const auto coreStats = mediaCore.stats();
        const auto flowOptions = mediaCore.flowOptions();
        const auto videoQueueLimitFrames = mediaCore.maxVideoFrames();
        axtp::mediahost::MediaStreamStats streamStats;
        if (registry) {
            streamStats = registry->stats();
        }
        axtp::HidTransportStats hidStats;
        if (transport) {
            hidStats = transport->stats();
        }
        const auto deviceHealth = CaptureDeviceHealth();
        const auto now = std::chrono::steady_clock::now();

        return {
            {"supported", true},
            {"source", "hid"},
            {"mode", HidFlowModeName(ToHidFlowMode(flowOptions.flowMode))},
            {"targetRenderFps", mediaCore.maxVideoPresentFps()},
            {"inputFps", nullptr},
            {"renderFps", nullptr},
            {"dropMode", "drop-late"},
            {"videoQueueFrames", coreStats.currentVideoQueueFrames},
            {"videoQueueBytes", coreStats.currentVideoQueueBytes},
            {"videoQueueDepth", coreStats.maxVideoQueueFrames},
            {"videoQueueLimitFrames", videoQueueLimitFrames},
            {"maxQueueLatencyMs", flowOptions.maxQueueLatencyMs},
            {"catchUpRecoveryBufferMs", flowOptions.catchUpRecoveryBufferMs},
            {"queueLatencyMs", coreStats.queueLatencyMs},
            {"frontLateMs", coreStats.frontLateMs},
            {"queueSpanMs", coreStats.queueSpanMs},
            {"maxObservedVideoQueueFrames", coreStats.maxVideoQueueFrames},
            {"lateFrameThresholdMs", nullptr},
            {"droppedFrames", coreStats.videoQueueDropped + coreStats.videoLateDropped},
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
            {"keyframeRequestCount", autoKeyFrameRequests + controlKeyFrameRequests},
            {"hidQueuedReports", hidStats.queuedReports},
            {"hidDrainMode", CurrentFlowMode() == HidFlowMode::Off ? "fixed" : "adaptive"},
            {"lastHidDrainPasses", lastHidDrainPasses},
            {"maxObservedHidDrainPasses", maxObservedHidDrainPasses},
            {"hidConnected", transport && transport->isOpen()},
            {"hidPlugArrivals", deviceHealth.plugArrivals},
            {"hidPlugRemovals", deviceHealth.plugRemovals},
            {"hidHotplugArrivals", deviceHealth.hotplugArrivals},
            {"hidHotplugRemovals", deviceHealth.hotplugRemovals},
            {"hidDisconnectCleanups", deviceHealth.disconnectCleanups},
            {"hidOpenFailures", deviceHealth.openFailures},
            {"hidOpenSuccesses", deviceHealth.openSuccesses},
            {"hidReconnects", deviceHealth.reconnects},
            {"hidReadErrors", deviceHealth.readErrors},
            {"hidWriteErrors", deviceHealth.writeErrors},
            {"hidReadTimeouts", deviceHealth.readTimeouts},
            {"hidDroppedReportIds", deviceHealth.droppedReportIds},
            {"hidLastDeviceEvent", deviceHealth.lastEventKind.empty() ? nullptr : nlohmann::json(deviceHealth.lastEventKind)},
            {"hidLastDeviceReason", deviceHealth.lastEventReason.empty() ? nullptr : nlohmann::json(deviceHealth.lastEventReason)},
            {"hidLastDeviceEventAgeSec", AgeSeconds(deviceHealth.lastEventTime, now)},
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
            {"silentAudioPolicy", HidSilentAudioPolicyName(options.silentAudioPolicy)},
            {"videoChunks", streamStats.videoChunks},
            {"audioChunks", streamStats.audioChunks},
            {"seqGaps", streamStats.seqGaps},
            {"unknownChunks", streamStats.unknownChunks},
        };
    }

    void UpdateFlowStatsOverlay(const MediaCoreStats& coreStats)
    {
        const auto flowOptions = mediaCore.flowOptions();
        const auto videoQueueLimitFrames = mediaCore.maxVideoFrames();
        const auto videoQueueLimitText = flowOptions.maxVideoFrames == 0
            ? std::string("auto(") + std::to_string(videoQueueLimitFrames) + ")"
            : std::to_string(videoQueueLimitFrames);
        const auto health = CaptureDeviceHealth();
        const auto now = std::chrono::steady_clock::now();
        std::ostringstream text;
        text << "queue  " << coreStats.currentVideoQueueFrames
             << "/" << videoQueueLimitText
             << " max " << coreStats.maxVideoQueueFrames
             << "\nlat    q/f/s " << coreStats.queueLatencyMs
             << "/" << coreStats.frontLateMs
             << "/" << coreStats.queueSpanMs << " ms"
             << "\ndrop   " << coreStats.videoQueueDropped
             << "/" << coreStats.videoLateDropped
             << " rs " << coreStats.videoResyncs
             << "\ncatch  " << coreStats.catchUps
             << " last " << coreStats.lastCatchUpDroppedFrames
             << "\nslow   " << coreStats.lastVideoDeliveryMs
             << "/" << coreStats.maxVideoDeliveryMs
             << " n " << coreStats.slowVideoDeliveries;
        if (transport) {
            text << "\nhid    q " << transport->stats().queuedReports
                 << " drain " << lastHidDrainPasses;
        }
        text << "\nsync   " << MediaCoreAvSyncModeName(coreStats.avSyncMode);
        if (coreStats.audioMasterFallback) {
            text << " fallback";
        }
        text << "\nlatest ";
        if (coreStats.hasLatestPacketAvDelta) {
            text << coreStats.latestPacketAvDeltaUs / 1000 << " ms";
        } else {
            text << "n/a";
        }
        text << "\nmedia  ";
        if (coreStats.hasMediaAvDelta) {
            text << coreStats.mediaAvDeltaUs / 1000 << " ms";
        } else {
            text << "n/a";
        }
        text << " drift ";
        if (coreStats.audioClockStatsValid) {
            text << static_cast<std::int64_t>(coreStats.audioClockDriftPpm) << " ppm";
        } else {
            text << "n/a";
        }
        text << "\nplay   " << (coreStats.audioPlaybackClockValid ? "ok" : "n/a");
        text << "\naudbuf q " << coreStats.audioDelayBufferedMs
             << "/" << coreStats.audioDelayQueueCapMs
             << " d " << coreStats.audioDelayMs
             << "/" << coreStats.audioDelayActualMs
             << " +" << coreStats.audioDelayBacklogMs
             << " trim " << coreStats.audioDelayTrimDrops;
        text << "\n--------------------"
             << "\ndev    " << ((transport && transport->isOpen()) ? "ok" : "lost")
             << "\nplug   " << health.plugRemovals
             << "/" << health.plugArrivals
             << "\niface  " << health.hotplugRemovals
             << "/" << health.hotplugArrivals
             << "\nclean  " << health.disconnectCleanups
             << "\nreconn " << health.reconnects
             << "\nhiderr r/w/t/id " << health.readErrors
             << "/" << health.writeErrors
             << "/" << health.readTimeouts
             << "/" << health.droppedReportIds;
        mediaCore.setStatsOverlayExtraText(text.str());
    }

    nlohmann::json SetRenderFpsFromControl(nlohmann::json params)
    {
        constexpr std::uint32_t kMaxRuntimeRenderFps = 240;
        const auto fps = JsonU32Strict(params, "fps");
        if (!fps.has_value() || *fps > kMaxRuntimeRenderFps) {
            return {
                {"accepted", false},
                {"statusCode", static_cast<std::uint16_t>(axtp::ErrorCode::InvalidArgument)},
                {"reason", "fps must be an integer in range 0..240"},
            };
        }

        const auto previous = mediaCore.maxVideoPresentFps();
        mediaCore.setMaxVideoPresentFps(*fps);
        LogUtf8("HID flow-control render fps changed previous=" + std::to_string(previous) +
            " targetRenderFps=" + std::to_string(*fps));
        NotifyStatusChanged();

        auto state = FlowControlState();
        state["accepted"] = true;
        state["previousTargetRenderFps"] = previous;
        return state;
    }

    nlohmann::json SetFlowPolicyFromControl(nlohmann::json params)
    {
        constexpr std::uint32_t kMaxRuntimeRenderFps = 240;
        constexpr std::uint32_t kMaxVideoFrames = 4096;
        constexpr std::uint32_t kMaxLatencyMs = 60000;
        constexpr std::uint32_t kMaxRecoveryMs = 5000;

        auto nextOptions = mediaCore.flowOptions();
        const auto previousOptions = nextOptions;
        const auto previousFps = mediaCore.maxVideoPresentFps();
        const auto previousEffectiveMaxVideoFrames = mediaCore.maxVideoFrames();
        std::uint32_t nextFps = previousFps;

        if (params.contains("mode")) {
            if (!params["mode"].is_string()) {
                return {
                    {"accepted", false},
                    {"statusCode", static_cast<std::uint16_t>(axtp::ErrorCode::InvalidArgument)},
                    {"reason", "mode must be off, conservative, or realtime"},
                };
            }
            const auto mode = HidFlowModeFromString(params["mode"].get<std::string>());
            if (!mode.has_value()) {
                return {
                    {"accepted", false},
                    {"statusCode", static_cast<std::uint16_t>(axtp::ErrorCode::InvalidArgument)},
                    {"reason", "mode must be off, conservative, or realtime"},
                };
            }
            nextOptions.flowMode = ToMediaCoreFlowMode(*mode);
        }

        auto applyU32 = [&](const char* key, std::uint32_t maxValue, std::uint32_t& target) -> std::optional<nlohmann::json> {
            const auto value = JsonU32Strict(params, key);
            if (!value.has_value()) {
                return std::nullopt;
            }
            if (*value > maxValue) {
                return nlohmann::json{
                    {"accepted", false},
                    {"statusCode", static_cast<std::uint16_t>(axtp::ErrorCode::InvalidArgument)},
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

        mediaCore.setMaxVideoPresentFps(nextFps);
        mediaCore.updateFlowOptions(nextOptions);
        StoreFlowMode(ToHidFlowMode(nextOptions.flowMode));

        LogUtf8("HID flow policy changed previousMode=" +
            std::string(HidFlowModeName(ToHidFlowMode(previousOptions.flowMode))) +
            " mode=" + HidFlowModeName(ToHidFlowMode(nextOptions.flowMode)) +
            " previousTargetRenderFps=" + std::to_string(previousFps) +
            " targetRenderFps=" + std::to_string(nextFps) +
            " configuredMaxVideoFrames=" + std::to_string(nextOptions.maxVideoFrames) +
            " maxQueueLatencyMs=" + std::to_string(nextOptions.maxQueueLatencyMs) +
            " catchUpRecoveryBufferMs=" + std::to_string(nextOptions.catchUpRecoveryBufferMs));
        NotifyStatusChanged();

        auto state = FlowControlState();
        state["accepted"] = true;
        state["previousMode"] = HidFlowModeName(ToHidFlowMode(previousOptions.flowMode));
        state["previousTargetRenderFps"] = previousFps;
        state["previousVideoQueueLimitFrames"] = previousEffectiveMaxVideoFrames;
        state["previousMaxQueueLatencyMs"] = previousOptions.maxQueueLatencyMs;
        state["previousCatchUpRecoveryBufferMs"] = previousOptions.catchUpRecoveryBufferMs;
        return state;
    }

    nlohmann::json StatusSnapshot(bool) const
    {
        const bool transportOpen = transport && transport->isOpen();
        const auto active = ActiveStreamCount();
        const char* state = StateName(runtimeState);
        const bool rendering = active > 0 || runtimeState == HidRuntimeState::Rendering;
        const bool hasVideoWindow = mediaCore.hasVideoWindow();
        const bool visibleWindow = options.debugUi ? hasVideoWindow : (rendering && hasVideoWindow);

        return {
            {"receiver", {
                {"role", "receiver"},
                {"protocols", nlohmann::json::array({"hid"})},
                {"state", initialized ? "ready" : "disabled"},
                {"receiverPhase", rendering ? "rendering" : state},
            }},
            {"session", {
                {"protocol", "hid"},
                {"sessionId", sid.empty() ? nullptr : nlohmann::json(sid)},
                {"receiverPhase", rendering ? "rendering" : state},
                {"sessionState", rendering ? "casting" : state},
                {"activeStreams", active},
            }},
            {"pinCode", PinCodeConfig(false)},
            {"audio", {
                {"enabled", options.enableAudio},
                {"muted", mediaCore.isMuted()},
                {"effectivePlayback", options.enableAudio && !mediaCore.isMuted()},
                {"audioDelayMs", mediaCore.audioDelayMs()},
                {"supportsAudioDelay", true},
                {"defaultAudioDelayMs", 0},
                {"maxAudioDelayMs", 1000},
                {"silentAudioPolicy", HidSilentAudioPolicyName(options.silentAudioPolicy)},
            }},
            {"window", {
                {"hasWindow", hasVideoWindow},
                {"visible", visibleWindow},
                {"mode", options.debugUi ? "windowed" : "fullscreen"},
                {"fullscreen", !options.debugUi && visibleWindow},
                {"alwaysOnTop", false},
            }},
            {"backend", {
                {"backendType", "hid-axtp"},
                {"state", state},
                {"connected", transportOpen},
                {"websocketPort", options.websocketPort},
            }},
            {"flowControl", FlowControlState()},
        };
    }

    nlohmann::json SetAudioDelayFromControl(nlohmann::json params)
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

        const auto previous = mediaCore.audioDelayMs();
        options.audioDelayMs = *delayMs;
        mediaCore.setAudioDelayMs(*delayMs);
        LogUtf8("HID audio delay changed previous=" + std::to_string(previous) +
            " audioDelayMs=" + std::to_string(*delayMs));
        NotifyStatusChanged();

        return {
            {"accepted", true},
            {"enabled", options.enableAudio},
            {"muted", mediaCore.isMuted()},
            {"effectivePlayback", options.enableAudio && !mediaCore.isMuted()},
            {"audioDelayMs", mediaCore.audioDelayMs()},
            {"previousAudioDelayMs", previous},
            {"supportsAudioDelay", true},
            {"defaultAudioDelayMs", 0},
            {"maxAudioDelayMs", kMaxAudioDelayMs},
            {"silentAudioPolicy", HidSilentAudioPolicyName(options.silentAudioPolicy)},
        };
    }

    nlohmann::json SetWindowStateFromControl(nlohmann::json params)
    {
        if (!params.is_object() || !params.contains("alwaysOnTop") || !params["alwaysOnTop"].is_boolean()) {
            return {
                {"accepted", false},
                {"statusCode", static_cast<std::uint16_t>(axtp::ErrorCode::InvalidArgument)},
                {"reason", "alwaysOnTop must be a boolean; true raises the HID render window once"},
            };
        }

        const bool requestRaise = params["alwaysOnTop"].get<bool>();
        if (requestRaise) {
            mediaCore.raiseWindowOnce();
            LogUtf8("HID window raise-once requested from control plane");
            NotifyStatusChanged();
        }

        const bool hasWindow = mediaCore.hasVideoWindow();
        return {
            {"accepted", true},
            {"source", "hid"},
            {"action", requestRaise ? "raise-once" : "none"},
            {"hasWindow", hasWindow},
            {"visible", hasWindow},
            {"mode", options.debugUi ? "windowed" : "fullscreen"},
            {"fullscreen", !options.debugUi && hasWindow},
            {"alwaysOnTop", false},
        };
    }

    nlohmann::json PinCodeConfig(bool) const
    {
        return {
            {"supported", false},
            {"notApplicable", true},
            {"protocol", "hid"},
            {"required", false},
            {"visible", false},
            {"pinCode", nullptr},
            {"redacted", false},
        };
    }

    void LogRuntimeStats(std::chrono::steady_clock::time_point now)
    {
        auto current = CaptureRuntimeStats(now);
        if (!lastRuntimeStats.valid) {
            lastRuntimeStats = current;
            lastRuntimeCursorWindowStats = MakeRuntimeCursorWindowSnapshot(current);
            nextProductStatsSummary = now + kProductStatsSummaryInterval;
            UpdateFlowStatsOverlay(current.core);
            return;
        }

        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            current.time - lastRuntimeStats.time).count();
        const double elapsedSeconds = static_cast<double>(std::max<std::int64_t>(1, elapsedMs)) / 1000.0;

        const auto videoDropDelta = DeltaCounter(
            current.core.videoQueueDropped + current.core.videoLateDropped,
            lastRuntimeStats.core.videoQueueDropped + lastRuntimeStats.core.videoLateDropped);
        const auto videoResyncDelta = DeltaCounter(current.core.videoResyncs, lastRuntimeStats.core.videoResyncs);
        const auto seqGapDelta = DeltaCounter(current.streams.seqGaps, lastRuntimeStats.streams.seqGaps);
        const auto unknownChunkDelta =
            DeltaCounter(current.streams.unknownChunks, lastRuntimeStats.streams.unknownChunks);
        const auto readErrorDelta = std::max(
            DeltaCounter(current.hid.readErrors, lastRuntimeStats.hid.readErrors),
            DeltaCounter(current.traceReadErrors, lastRuntimeStats.traceReadErrors));
        const auto writeErrorDelta =
            std::max(DeltaCounter(current.hid.writeErrors, lastRuntimeStats.hid.writeErrors),
                DeltaCounter(current.traceWriteErrors, lastRuntimeStats.traceWriteErrors));
        const auto droppedReportIdDelta = std::max(
            DeltaCounter(current.hid.droppedReportId, lastRuntimeStats.hid.droppedReportId),
            DeltaCounter(current.traceDroppedReportIds, lastRuntimeStats.traceDroppedReportIds));
        const auto autoKeyFrameFailureDelta =
            DeltaCounter(current.autoKeyFrameFailures, lastRuntimeStats.autoKeyFrameFailures);
        if (!lastRuntimeCursorWindowStats.valid) {
            lastRuntimeCursorWindowStats = MakeRuntimeCursorWindowSnapshot(current);
        }
        if ((current.core.hasVideoCursor && !lastRuntimeCursorWindowStats.hasVideoCursor) ||
            (current.core.hasAudioCursor && !lastRuntimeCursorWindowStats.hasAudioCursor)) {
            lastRuntimeCursorWindowStats = MakeRuntimeCursorWindowSnapshot(current);
        }
        const auto cursorWindowElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            current.time - lastRuntimeCursorWindowStats.time).count();
        const bool cursorWindowReady = cursorWindowElapsedMs >=
            std::chrono::duration_cast<std::chrono::milliseconds>(kProductStatsSummaryInterval).count();
        const auto wallDeltaUs = std::max<std::int64_t>(0, cursorWindowElapsedMs) * 1000;
        const bool hasVideoCursorDelta =
            current.core.hasVideoCursor && lastRuntimeCursorWindowStats.hasVideoCursor;
        const bool hasAudioCursorDelta =
            current.core.hasAudioCursor && lastRuntimeCursorWindowStats.hasAudioCursor;
        const auto videoCursorDeltaUs = hasVideoCursorDelta
            ? DeltaCursorUs(current.core.lastVideoCursor, lastRuntimeCursorWindowStats.videoCursor)
            : 0;
        const auto audioCursorDeltaUs = hasAudioCursorDelta
            ? DeltaCursorUs(current.core.lastAudioCursor, lastRuntimeCursorWindowStats.audioCursor)
            : 0;
        const bool hasAnomalyDelta =
            videoDropDelta > 0 ||
            videoResyncDelta > 0 ||
            seqGapDelta > 0 ||
            unknownChunkDelta > 0 ||
            readErrorDelta > 0 ||
            writeErrorDelta > 0 ||
            droppedReportIdDelta > 0 ||
            autoKeyFrameFailureDelta > 0;

        bool shouldLogStats = options.debugUi || hasAnomalyDelta || cursorWindowReady;
        if (!options.debugUi && now >= nextProductStatsSummary) {
            shouldLogStats = true;
            nextProductStatsSummary = now + kProductStatsSummaryInterval;
        }
        const auto statsLogLevel = options.debugUi ? Log::LogLevel::Debug : Log::LogLevel::Info;
        if (!Log::Enabled(statsLogLevel, Log::LogCategory::Hid)) {
            shouldLogStats = false;
        }

        if (!shouldLogStats) {
            UpdateFlowStatsOverlay(current.core);
            MaybeRequestDropBurstKeyFrame(videoDropDelta, now);
            MaybeRecoverSilentAudioStream(current, now);
            return;
        }

        std::ostringstream line;
        line << "HID runtime stats:"
             << " state=" << StateName(runtimeState)
             << " activeStreams=" << ActiveStreamCount()
             << " hidReadRps=" << PerSecond(DeltaCounter(current.hid.readReports, lastRuntimeStats.hid.readReports), elapsedSeconds)
             << " hidReadBps=" << PerSecond(DeltaCounter(current.hid.readBytes, lastRuntimeStats.hid.readBytes), elapsedSeconds)
             << " hidAcceptedRps=" << PerSecond(DeltaCounter(current.hid.acceptedReports, lastRuntimeStats.hid.acceptedReports), elapsedSeconds)
             << " hidQueued=" << current.hid.queuedReports
             << " hidDroppedReportId/s=" << PerSecond(DeltaCounter(current.hid.droppedReportId, lastRuntimeStats.hid.droppedReportId), elapsedSeconds)
             << " hidReadErr/s=" << PerSecond(DeltaCounter(current.hid.readErrors, lastRuntimeStats.hid.readErrors), elapsedSeconds)
             << " hidWriteErr/s=" << PerSecond(writeErrorDelta, elapsedSeconds)
             << " hidTimeout/s=" << PerSecond(DeltaCounter(current.readTimeouts, lastRuntimeStats.readTimeouts), elapsedSeconds)
             << " anomalyDelta drop/resync/seqGap/unknown/readErr/writeErr/reportId/keyframeFail="
             << videoDropDelta << "/"
             << videoResyncDelta << "/"
             << seqGapDelta << "/"
             << unknownChunkDelta << "/"
             << readErrorDelta << "/"
             << writeErrorDelta << "/"
             << droppedReportIdDelta << "/"
             << autoKeyFrameFailureDelta
             << " axtpVideoChunks/s=" << PerSecond(DeltaCounter(current.streams.videoChunks, lastRuntimeStats.streams.videoChunks), elapsedSeconds)
             << " axtpAudioChunks/s=" << PerSecond(DeltaCounter(current.streams.audioChunks, lastRuntimeStats.streams.audioChunks), elapsedSeconds)
             << " axtpVideoBps=" << PerSecond(DeltaCounter(current.streams.videoBytes, lastRuntimeStats.streams.videoBytes), elapsedSeconds)
             << " axtpAudioBps=" << PerSecond(DeltaCounter(current.streams.audioBytes, lastRuntimeStats.streams.audioBytes), elapsedSeconds)
             << " seqGaps/s=" << PerSecond(DeltaCounter(current.streams.seqGaps, lastRuntimeStats.streams.seqGaps), elapsedSeconds)
             << " unknownChunks/s=" << PerSecond(DeltaCounter(current.streams.unknownChunks, lastRuntimeStats.streams.unknownChunks), elapsedSeconds)
             << " coreRecvV/A=" << current.core.videoReceived << "/" << current.core.audioReceived
             << " coreDeliverV/A=" << current.core.videoDelivered << "/" << current.core.audioDelivered
             << " coreDropQueue/Late=" << current.core.videoQueueDropped << "/" << current.core.videoLateDropped
             << " coreResyncs=" << current.core.videoResyncs
             << " lateKeyframeRebases=" << current.core.lateKeyframeRebases
             << " keyframes=" << current.core.videoKeyframes
             << " last/maxKeyframeMs=" << current.core.lastKeyframeIntervalMs << "/" << current.core.maxKeyframeIntervalMs
             << " last/maxKeyframeBytes=" << current.core.lastKeyframeBytes << "/" << current.core.maxKeyframeBytes
             << " slowDeliveries=" << current.core.slowVideoDeliveries
             << " last/maxDeliveryMs=" << current.core.lastVideoDeliveryMs << "/" << current.core.maxVideoDeliveryMs
             << " last/maxLateDropMs=" << current.core.lastLateDropMs << "/" << current.core.maxLateDropMs
             << " last/maxLateKeyframeRebaseMs=" << current.core.lastLateKeyframeRebaseMs << "/" << current.core.maxLateKeyframeRebaseMs
             << " dropDelta=" << videoDropDelta
             << " queueFrames=" << current.core.currentVideoQueueFrames
             << " queueBytes=" << current.core.currentVideoQueueBytes
             << " maxQueueFrames=" << current.core.maxVideoQueueFrames
             << " maxQueueBytes=" << current.core.maxVideoQueueBytes
             << " lastVideoAgeMs=" << current.core.lastVideoAgeMs
             << " lastAudioAgeMs=" << current.core.lastAudioAgeMs;
        if (options.mediaDiagnostics && current.core.hasVideoCursor) {
            line << " lastVideoCursor=" << current.core.lastVideoCursor;
        }
        if (options.mediaDiagnostics && current.core.hasAudioCursor) {
            line << " lastAudioCursor=" << current.core.lastAudioCursor;
        }
        if (options.mediaDiagnostics && cursorWindowReady) {
            line << " wallDeltaUs=" << wallDeltaUs;
            if (hasVideoCursorDelta) {
                line << " videoCursorDeltaUs=" << videoCursorDeltaUs;
            }
            if (hasAudioCursorDelta) {
                line << " audioCursorDeltaUs=" << audioCursorDeltaUs;
            }
        }
        if (options.mediaDiagnostics && current.core.hasAvDelta) {
            line << " avDeltaUs=" << current.core.lastAvDeltaUs;
        }
        if (options.mediaDiagnostics && current.core.hasLatestPacketAvDelta) {
            line << " latestPacketAvDeltaUs=" << current.core.latestPacketAvDeltaUs;
        }
        if (options.mediaDiagnostics && current.core.hasMediaAvDelta) {
            line << " mediaAvDeltaUs=" << current.core.mediaAvDeltaUs;
        }
        if (options.mediaDiagnostics) {
            line << " avSyncMode=" << MediaCoreAvSyncModeName(current.core.avSyncMode)
                 << " audioClockStatsValid=" << (current.core.audioClockStatsValid ? "true" : "false")
                 << " audioPlaybackClockValid=" << (current.core.audioPlaybackClockValid ? "true" : "false")
                 << " audioMasterFallback=" << (current.core.audioMasterFallback ? "true" : "false");
            if (current.core.audioClockStatsValid) {
                line << " audioClockDriftPpm=" << current.core.audioClockDriftPpm;
            }
            if (current.core.audioPlaybackClockValid) {
                line << " audioPlaybackMediaUs=" << current.core.audioPlaybackMediaUs;
            }
        }
        line << " autoKeyframe=" << (options.autoKeyframeOnDrop ? "enabled" : "disabled");
        if (autoKeyFrameUnsupported) {
            line << "(unsupported)";
        }
        line << " autoKeyframeOk/Fail=" << autoKeyFrameRequests << "/" << autoKeyFrameFailures;
        LogUtf8(line.str(), statsLogLevel, Log::LogCategory::Hid);
        UpdateFlowStatsOverlay(current.core);

        MaybeRequestDropBurstKeyFrame(videoDropDelta, now);
        MaybeRecoverSilentAudioStream(current, now);
        if (cursorWindowReady) {
            lastRuntimeCursorWindowStats = MakeRuntimeCursorWindowSnapshot(current);
        }
        lastRuntimeStats = current;
    }

    void MaybeRequestDropBurstKeyFrame(std::uint64_t videoDropDelta, std::chrono::steady_clock::time_point now)
    {
        constexpr std::uint64_t kDropBurstThreshold = 5;
        constexpr auto kKeyFrameDebounce = std::chrono::milliseconds(1000);
        if (!options.autoKeyframeOnDrop || autoKeyFrameUnsupported ||
            videoDropDelta < kDropBurstThreshold) {
            return;
        }

        if (suppressAutoKeyFrameUntil.time_since_epoch().count() != 0 && now < suppressAutoKeyFrameUntil) {
            LogUtf8("HID auto keyframe skipped by failure backoff dropDelta=" + std::to_string(videoDropDelta));
            return;
        }

        if (hasLastAutoKeyFrameRequest && now - lastAutoKeyFrameRequest < kKeyFrameDebounce) {
            LogUtf8("HID auto keyframe skipped by debounce dropDelta=" + std::to_string(videoDropDelta));
            return;
        }

        hasLastAutoKeyFrameRequest = true;
        lastAutoKeyFrameRequest = now;

        const auto result = RequestKeyFrame(nlohmann::json{{"reason", "drop-burst"}});
        if (result.status == axtp::ErrorCode::Success) {
            ++autoKeyFrameRequests;
            LogUtf8("HID auto keyframe requested reason=drop-burst dropDelta=" + std::to_string(videoDropDelta));
        } else {
            ++autoKeyFrameFailures;
            if (result.status == axtp::ErrorCode::RpcMethodNotSupported ||
                result.status == axtp::ErrorCode::RpcMethodNotFound) {
                autoKeyFrameUnsupported = true;
                LogUtf8(std::string("HID auto keyframe disabled: video.requestKeyFrame unsupported status=") +
                    ErrorName(result.status));
                return;
            }
            LogUtf8("HID auto keyframe failed reason=drop-burst dropDelta=" +
                std::to_string(videoDropDelta) + " status=" + ErrorName(result.status));
            if (result.status == axtp::ErrorCode::RpcResponseTimeout ||
                result.status == axtp::ErrorCode::Timeout) {
                suppressAutoKeyFrameUntil = std::chrono::steady_clock::now() + kAutoKeyFrameFailureBackoff;
                LogUtf8("HID auto keyframe backoff armed reason=" +
                    std::string(ErrorName(result.status)) +
                    " durationMs=" +
                    std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                        kAutoKeyFrameFailureBackoff).count()));
            }
        }
    }

    std::optional<axtp::mediahost::ActiveMediaStream> ActiveStreamForKind(axtp::mediahost::MediaKind kind) const
    {
        if (!registry) {
            return std::nullopt;
        }
        for (const auto& stream : registry->activeStreamsSnapshot()) {
            if (stream.kind == kind) {
                return stream;
            }
        }
        return std::nullopt;
    }

    void ResetSilentAudioWatch(std::string_view reason)
    {
        if (silentAudioWatchActive) {
            LogUtf8("HID silent audio watchdog reset reason=" + std::string(reason));
        }
        silentAudioWatchActive = false;
        silentAudioStreamId = 0;
        silentAudioWatchStarted = {};
        silentAudioStartVideoChunks = 0;
        silentAudioStartAudioChunks = 0;
        silentAudioStartCoreAudioReceived = 0;
        silentAudioObserved = false;
    }

    void MaybeRecoverSilentAudioStream(
        const RuntimeStatsSnapshot& current,
        std::chrono::steady_clock::time_point now)
    {
        if (!ProductMode() || !options.enableAudio || !endpoint || !transport || !transport->isOpen()) {
            ResetSilentAudioWatch("not-active");
            return;
        }
        if (runtimeState != HidRuntimeState::Rendering) {
            ResetSilentAudioWatch("not-rendering");
            return;
        }

        const auto audioStream = ActiveStreamForKind(axtp::mediahost::MediaKind::Audio);
        if (!audioStream.has_value()) {
            ResetSilentAudioWatch("audio-stream-closed");
            return;
        }
        if (!ActiveStreamForKind(axtp::mediahost::MediaKind::Video).has_value()) {
            ResetSilentAudioWatch("video-stream-closed");
            return;
        }

        if (!silentAudioWatchActive || silentAudioStreamId != audioStream->streamId) {
            silentAudioWatchActive = true;
            silentAudioStreamId = audioStream->streamId;
            silentAudioWatchStarted = now;
            silentAudioStartVideoChunks = current.streams.videoChunks;
            silentAudioStartAudioChunks = current.streams.audioChunks;
            silentAudioStartCoreAudioReceived = current.core.audioReceived;
            LogUtf8("HID silent audio watchdog armed streamId=" +
                axtp::mediahost::toHexU32(audioStream->streamId));
            return;
        }

        if (current.streams.audioChunks > silentAudioStartAudioChunks ||
            current.core.audioReceived > silentAudioStartCoreAudioReceived) {
            ResetSilentAudioWatch("audio-flowing");
            return;
        }
        if (now - silentAudioWatchStarted < kSilentAudioRecoveryGrace) {
            return;
        }
        if (current.core.videoDelivered == 0) {
            return;
        }
        if (current.streams.videoChunks <= silentAudioStartVideoChunks) {
            return;
        }
        if (current.streams.audioChunks != silentAudioStartAudioChunks) {
            ResetSilentAudioWatch("audio-changed");
            return;
        }
        if (options.silentAudioPolicy == HidSilentAudioPolicy::Observe) {
            if (!silentAudioObserved) {
                silentAudioObserved = true;
                LogUtf8("HID silent audio observed without recovery streamId=" +
                    axtp::mediahost::toHexU32(audioStream->streamId) +
                    " videoChunks=" + std::to_string(current.streams.videoChunks) +
                    " audioChunks=" + std::to_string(current.streams.audioChunks) +
                    " policy=" + HidSilentAudioPolicyName(options.silentAudioPolicy));
            }
            return;
        }
        if (lastSilentAudioRecovery.time_since_epoch().count() != 0 &&
            now - lastSilentAudioRecovery < kSilentAudioRecoveryCooldown) {
            return;
        }

        lastSilentAudioRecovery = now;
        LogUtf8("HID silent audio watchdog reopening audio stream streamId=" +
            axtp::mediahost::toHexU32(audioStream->streamId) +
            " videoChunks=" + std::to_string(current.streams.videoChunks) +
            " audioChunks=" + std::to_string(current.streams.audioChunks) +
            " policy=" + HidSilentAudioPolicyName(options.silentAudioPolicy));

        const nlohmann::json closeParams{
            {"streamId", audioStream->streamId},
            {"peerRole", "transmitter"},
            {"reason", "silent-audio-recovery"},
        };
        const bool wasMuted = mediaCore.isMuted();
        const auto closeResult = CloseStream(axtp::mediahost::MediaKind::Audio, closeParams);
        LogUtf8(std::string("HID silent audio watchdog close status=") + ErrorName(closeResult.status));

        const auto openResult = OpenStream(
            axtp::mediahost::MediaKind::Audio,
            DefaultOpenParams(axtp::mediahost::MediaKind::Audio));
        std::ostringstream line;
        line << "HID silent audio watchdog reopen status=" << ErrorName(openResult.status);
        if (openResult.body.is_object() && openResult.body.contains("streamId")) {
            line << " streamId=" << axtp::mediahost::toHexU32(openResult.body.value("streamId", 0U));
        }
        mediaCore.setMuted(wasMuted);
        line << " restoredMuted=" << (wasMuted ? "true" : "false");
        LogUtf8(line.str());
        ResetSilentAudioWatch("reopen-attempted");
    }

    HRESULT Initialize(const HidAppOptions& nextOptions)
    {
        options = nextOptions;
        stopRequested.store(false);
        shutdownStarted.store(false);
        runtimeState = HidRuntimeState::Disconnected;
        lastRuntimeStats = {};
        lastRuntimeCursorWindowStats = {};
        traceReadTimeouts.store(0);
        traceReadErrors.store(0);
        traceWriteErrors.store(0);
        traceDroppedReportIds.store(0);
        consecutiveReadTimeouts.store(0);
        idleReadTimeoutActive = false;
        lastIdleReadTimeoutSummary = {};
        nextProductStatsSummary = {};
        autoKeyFrameRequests = 0;
        autoKeyFrameFailures = 0;
        autoKeyFrameUnsupported = false;
        hasLastAutoKeyFrameRequest = false;
        suppressAutoKeyFrameUntil = {};
        lastHidDrainPasses = 1;
        maxObservedHidDrainPasses = 1;
        lastHidBacklogCatchUp = {};
        {
            std::lock_guard<std::mutex> lock(deviceHealthMutex);
            deviceHealth = {};
        }
        StoreFlowMode(options.flowMode);
        ResetSilentAudioWatch("initialize");
        lastSilentAudioRecovery = {};
        lastObservedActiveStreams = 0;
        preferredVideoMaxDataSize = 0;
        preferredAudioMaxDataSize = 0;
        productStopLatch = false;
        mediaCore.setRendererAutoStartEnabled(true);

        if (options.path.empty() && (options.vid == 0 || options.pid == 0)) {
            Log::Write(L"HID mode requires --hid-path or both --hid-vid and --hid-pid.");
            LogFailure("argument-validation", axtp::ErrorCode::InvalidArgument, "missing HID path or VID/PID");
            return E_INVALIDARG;
        }

        SetState(HidRuntimeState::TransportOpening, "initializing renderer");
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
        if (!mediaCore.start(renderOptions, coreOptions)) {
            Log::Write(L"HID MediaCore failed to start.");
            LogFailure("media-render-start", axtp::ErrorCode::InternalError);
            return E_FAIL;
        }
        mediaCore.setStatusText("HID AXTP receiver starting...");

        if (options.websocketPort != 0) {
            StartWebSocket();
        }

        initialized = true;
        TryOpenNa20Session("initial", SourceProbeMode::AllowPull);
        return S_OK;
    }

    void SetSourceCoordinator(CastSourceCoordinator* coordinator)
    {
        sourceCoordinator = coordinator;
    }

    HRESULT ForceStopForPrivacy(std::wstring_view reason)
    {
        if (std::this_thread::get_id() == runThreadId) {
            return StopForPrivacyOnRunThread(reason);
        }

        {
            std::lock_guard<std::mutex> lock(privacyStopMutex);
            if (shutdownStarted.load()) {
                return S_OK;
            }
            privacyStopReason.assign(reason.data(), reason.size());
            privacyStopCompleted = false;
            privacyStopResult = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            privacyStopRequested = true;
        }

        privacyStopCv.notify_all();
        std::unique_lock<std::mutex> lock(privacyStopMutex);
        if (!privacyStopCv.wait_for(lock, std::chrono::seconds(8), [this]() {
                return privacyStopCompleted || shutdownStarted.load();
            })) {
            Log::Write(L"HID ForceStopForPrivacy timed out waiting for run loop.");
            privacyStopRequested = false;
            return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        }
        return privacyStopResult;
    }

    nlohmann::json RequestKeyFrameFromControl(nlohmann::json params)
    {
        if (std::this_thread::get_id() == runThreadId) {
            auto result = RequestKeyFrame(std::move(params));
            ++controlKeyFrameRequests;
            return {
                {"accepted", result.status == axtp::ErrorCode::Success},
                {"statusCode", static_cast<std::uint16_t>(result.status)},
                {"result", result.body},
            };
        }

        {
            std::lock_guard<std::mutex> lock(controlCommandMutex);
            if (shutdownStarted.load()) {
                return {
                    {"accepted", false},
                    {"statusCode", static_cast<std::uint16_t>(axtp::ErrorCode::Canceled)},
                    {"reason", "shutdown"},
                };
            }
            controlKeyFrameParams = std::move(params);
            controlKeyFrameCompleted = false;
            controlKeyFrameResult = {axtp::ErrorCode::Timeout, nlohmann::json::object()};
            controlKeyFrameRequested = true;
        }

        controlCommandCv.notify_all();
        std::unique_lock<std::mutex> lock(controlCommandMutex);
        if (!controlCommandCv.wait_for(lock, std::chrono::seconds(8), [this]() {
                return controlKeyFrameCompleted || shutdownStarted.load();
            })) {
            controlKeyFrameRequested = false;
            return {
                {"accepted", false},
                {"statusCode", static_cast<std::uint16_t>(axtp::ErrorCode::Timeout)},
                {"reason", "timeout"},
            };
        }

        return {
            {"accepted", controlKeyFrameResult.status == axtp::ErrorCode::Success},
            {"statusCode", static_cast<std::uint16_t>(controlKeyFrameResult.status)},
            {"result", controlKeyFrameResult.body},
        };
    }

    nlohmann::json StopSessionFromControl(nlohmann::json params)
    {
        const std::string reason = params.value("reason", "control-stop");
        const HRESULT hr = ForceStopForPrivacy(Widen(reason));
        return {
            {"accepted", SUCCEEDED(hr)},
            {"statusCode", SUCCEEDED(hr) ? 0 : static_cast<unsigned int>(hr)},
            {"reason", reason},
        };
    }

    int Run()
    {
        runThreadId = std::this_thread::get_id();
        if (CreateHotplugWindow() && (!transport || !transport->isOpen())) {
            TryOpenNa20Session("hotplug-listener-ready", SourceProbeMode::QueryOnly);
        }
        auto nextUiUpdate = std::chrono::steady_clock::now();
        const auto statsCheckInterval = options.debugUi ? std::chrono::seconds(1) : kProductStatsCheckInterval;
        auto nextStatsCheck = nextUiUpdate + statsCheckInterval;
        bool rendererClosedLogged = false;
        while (!stopRequested.load()) {
            const auto now = std::chrono::steady_clock::now();
            PumpHotplugMessages();
            if (HandlePrivacyStopRequest()) {
                continue;
            }
            HandlePrivacyProtocolClose();
            HandleControlKeyFrameRequest();
            HandleNa20DisconnectRequest();
            HandleNa20ReconnectRequest();
            HandleNa20ArrivalRequest();
            PollHidAdaptive();
            PollWebSocket();
            if (closeCoordinator && endpoint) {
                closeCoordinator->poll(*endpoint);
            }
            if (pullCoordinator && endpoint) {
                pullCoordinator->poll(*endpoint);
            }
            UpdateRuntimeStateFromStreams();

            if (!mediaCore.running()) {
                if (options.debugUi) {
                    Log::Write(L"HID MediaCore debug window closed; exiting NearCast.");
                    SetState(HidRuntimeState::Stopping, "debug window closed");
                    break;
                }
                if (!rendererClosedLogged) {
                    Log::Write(L"HID MediaCore window closed; HID session and WebSocket remain active.");
                    rendererClosedLogged = true;
                }
            } else {
                rendererClosedLogged = false;
            }

            if (mediaCore.consumeEndSessionRequested()) {
                SetState(HidRuntimeState::Stopping, "renderer-end");
                CloseProductCastingSession("renderer-end", true);
                SetState(HidRuntimeState::SessionOpen, "streams stopped; renderer closed");
                mediaCore.setStatusText("Casting window closed. HID AXTP session remains open.");
            }

            if (mediaCore.consumeStopCastingRequested()) {
                SetState(HidRuntimeState::Stopping, "renderer-stop");
                StopActiveStreams("renderer-stop");
                SetState(HidRuntimeState::SessionOpen, "streams stopped");
                mediaCore.setStatusText("Casting stopped. HID AXTP session remains open.");
            }

            if (mediaCore.consumeOpenStreamsRequested()) {
                OpenManualStreams("renderer-open");
            }

            if (now >= nextUiUpdate) {
                UpdateRendererStatus();
                nextUiUpdate = now + std::chrono::milliseconds(250);
            }
            if (now >= nextStatsCheck) {
                LogRuntimeStats(now);
                nextStatsCheck = now + statsCheckInterval;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        DestroyHotplugWindow();
        Shutdown();
        return 0;
    }

    void Shutdown()
    {
        if (shutdownStarted.exchange(true)) {
            return;
        }
        stopRequested.store(true);
        privacyStopCv.notify_all();
        controlCommandCv.notify_all();
        Log::Checkpoint(L"HidAxtpRuntimeHost::Shutdown");
        SetState(HidRuntimeState::Stopping, "shutdown");
        if (hotplugWindowThreadId == GetCurrentThreadId()) {
            DestroyHotplugWindow();
        }

        if (registry) {
            if (pullCoordinator) {
                pullCoordinator->clearAll("shutdown");
            }
            if (transport && transport->isOpen() && endpoint) {
                StopActiveStreams("shutdown");
            } else {
                CloseActiveStreamsLocal("shutdown-without-transport");
            }
        }

        if (wsTransport) {
            wsTransport->close();
        }
        wsAdapter.reset();
        wsEndpoint.reset();
        wsBroker.reset();
        wsTransport.reset();

        if (transport) {
            transport->close();
        }
        endpoint.reset();
        transport.reset();
        pullCoordinator.reset();
        closeCoordinator.reset();
        registry.reset();
        broker.reset();
        Log::Checkpoint(L"HID mediaCore.stop begin");
        mediaCore.stop();
        Log::Checkpoint(L"HID mediaCore.stop complete");
        SetState(HidRuntimeState::Stopped);
        initialized = false;
    }

    AppReadyResult EnsureAppReady()
    {
        AppReadyResult result;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(options.timeoutMs);
        const auto profile = transport->profile();
        endpoint->core().configure(profile);

        if (profile.wireMode == axtp::AxtpWireMode::FramedBinary) {
            result.stage = "control-open";
            constexpr std::uint16_t kControlId = 1;
            endpoint->sendControlOpen(kControlId);
            while (std::chrono::steady_clock::now() < deadline) {
                endpoint->poll(32);
                if (auto accept = endpoint->tryTakeControlNotice(axtp::ControlOpcode::Accept)) {
                    if (accept->controlId == kControlId &&
                        accept->statusCode == axtp::ErrorCode::Success &&
                        endpoint->core().controlSessionOpen()) {
                        break;
                    }
                    result.status = accept->statusCode == axtp::ErrorCode::Success
                        ? axtp::ErrorCode::ControlOpenRejected
                        : accept->statusCode;
                    return result;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (!endpoint->core().controlSessionOpen()) {
                result.status = axtp::ErrorCode::RpcResponseTimeout;
                return result;
            }
        }

        result.stage = "hello";
        bool gotHello = false;
        while (std::chrono::steady_clock::now() < deadline) {
            endpoint->poll(32);
            if (endpoint->tryTakeSessionRpc(axtp::RpcOp::Hello)) {
                gotHello = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!gotHello) {
            result.status = axtp::ErrorCode::RpcResponseTimeout;
            return result;
        }

        result.randomSeed = GenerateRandomSeed();
        result.stage = "identify";
        endpoint->sendRpcSession(axtp::JsonRpcEncoder::makeIdentify(result.randomSeed, ""));

        result.stage = "identified";
        while (std::chrono::steady_clock::now() < deadline) {
            endpoint->poll(32);
            if (auto identified = endpoint->tryTakeSessionRpc(axtp::RpcOp::Identified)) {
                result.sid = identified->meta.jsonSid;
                if (result.sid.empty()) {
                    result.status = axtp::ErrorCode::RpcPayloadInvalid;
                    return result;
                }
                result.ok = true;
                result.status = axtp::ErrorCode::Success;
                result.stage = "app-ready";
                return result;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        result.status = axtp::ErrorCode::RpcResponseTimeout;
        return result;
    }

    std::uint32_t PreferredMaxDataSize(axtp::mediahost::MediaKind kind) const
    {
        return kind == axtp::mediahost::MediaKind::Video ? preferredVideoMaxDataSize : preferredAudioMaxDataSize;
    }

    nlohmann::json OpenParamExtras(axtp::mediahost::MediaKind kind) const
    {
        nlohmann::json extras = nlohmann::json::object();
        if (!sid.empty()) {
            extras["castSessionId"] = sid;
            extras["syncGroupId"] = "nearcast-" + sid;
        }
        const auto maxDataSize = PreferredMaxDataSize(kind);
        if (maxDataSize != 0) {
            extras["maxDataSize"] = maxDataSize;
        }
        return extras;
    }

    void ApplyOpenParamExtras(axtp::mediahost::MediaKind kind, nlohmann::json& params) const
    {
        auto extras = OpenParamExtras(kind);
        for (auto it = extras.begin(); it != extras.end(); ++it) {
            params[it.key()] = it.value();
        }
    }

    void RefreshPullOpenParamExtras(axtp::mediahost::MediaKind kind)
    {
        if (pullCoordinator) {
            pullCoordinator->setOpenParamExtras(kind, OpenParamExtras(kind));
        }
    }

    void RefreshPullOpenParamExtras()
    {
        RefreshPullOpenParamExtras(axtp::mediahost::MediaKind::Video);
        RefreshPullOpenParamExtras(axtp::mediahost::MediaKind::Audio);
    }

    nlohmann::json DefaultOpenParams(axtp::mediahost::MediaKind kind) const
    {
        if (kind == axtp::mediahost::MediaKind::Video) {
            auto params = nlohmann::json{
                {"source", DefaultSourceForKind(kind)},
                {"peerRole", "transmitter"},
                {"codec", "h264"},
                {"streamProfile", "media.video"},
                {"cursorUnit", "timestampUs"},
            };
            ApplyOpenParamExtras(kind, params);
            return params;
        }

        auto params = nlohmann::json{
            {"source", DefaultSourceForKind(kind)},
            {"peerRole", "transmitter"},
            {"codec", "aac"},
            {"transportFormat", "adts"},
            {"sampleRate", options.audioSampleRate},
            {"channels", options.audioChannels},
            {"streamProfile", "media.audio"},
            {"cursorUnit", "timestampUs"},
        };
        ApplyOpenParamExtras(kind, params);
        return params;
    }

    std::uint32_t NextRequestId()
    {
        const auto id = nextRequestId++;
        if (nextRequestId == 0) {
            nextRequestId = 0x20000000U;
        }
        return id == 0 ? NextRequestId() : id;
    }

    axtp::RpcPayload MakeRequest(std::uint16_t methodId, const char* methodName, const nlohmann::json& params)
    {
        const auto text = params.dump();
        axtp::RpcPayload request;
        request.encoding = axtp::RpcEncoding::Json;
        request.op = axtp::RpcOp::Request;
        request.requestId = NextRequestId();
        request.methodOrEventId = methodId;
        request.statusCode = axtp::ErrorCode::Success;
        request.bodyEncoding = axtp::RpcBodyEncoding::None;
        request.meta.sourceProtocol = axtp::SourceProtocol::JsonRpc;
        request.meta.jsonSid = sid;
        request.meta.jsonMethodOrEventName = methodName;
        request.body = BytesFromString(text);
        return request;
    }

    std::optional<axtp::RpcPayload> SendRequestAndWait(axtp::RpcPayload request)
    {
        if (!endpoint) {
            return std::nullopt;
        }
        const auto requestId = request.requestId;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(options.timeoutMs);
        endpoint->sendRpcRequest(std::move(request));
        while (std::chrono::steady_clock::now() < deadline) {
            PollHidAdaptive();
            if (auto response = endpoint->tryTakeRpcResponse(requestId)) {
                return response;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return std::nullopt;
    }

    void HandlePullCoordinatorEvent(const axtp::RpcPayload& event)
    {
        if (!pullCoordinator) {
            return;
        }
        const auto kind = KindFromSourceStateEvent(event.methodOrEventId);
        if (!kind.has_value()) {
            pullCoordinator->handleEvent(event);
            return;
        }

        auto body = JsonFromBytesOrObject(event.body);
        if (!body.is_object()) {
            pullCoordinator->handleEvent(event);
            return;
        }

        if (!body.contains("source") || !body["source"].is_string() || body["source"].get<std::string>().empty()) {
            body["source"] = DefaultSourceForKind(*kind);
        }
        if (!PrepareSourceActivation(body, "device-event", true)) {
            return;
        }
        axtp::RpcPayload normalized = event;
        normalized.body = BytesFromString(body.dump());
        pullCoordinator->handleEvent(normalized);

        const auto state = JsonStringOr(body, "state", "");
        const auto reason = JsonStringOr(body, "reason", "");
        if (state == "idle" || state == "stopped" || state == "unavailable" || state == "failed" ||
            reason == "source_disconnected") {
            const auto closeReason = "source-" + (reason.empty() ? state : reason);
            if (ProductMode()) {
                CloseProductCastingSessionLocal(closeReason, true);
            } else {
                CloseActiveStreamsLocal(closeReason);
            }
        }
    }

    void QueuePullFromSourceState(axtp::mediahost::MediaKind kind, nlohmann::json body, std::string_view origin)
    {
        if (!pullCoordinator) {
            return;
        }
        if (!body.is_object()) {
            body = nlohmann::json::object();
        }
        if (!body.contains("source") || !body["source"].is_string() || body["source"].get<std::string>().empty()) {
            body["source"] = DefaultSourceForKind(kind);
        }
        if (!PrepareSourceActivation(body, origin, false)) {
            return;
        }

        axtp::RpcPayload event;
        event.encoding = axtp::RpcEncoding::Json;
        event.op = axtp::RpcOp::Event;
        event.methodOrEventId = SourceStateEventIdForKind(kind);
        event.statusCode = axtp::ErrorCode::Success;
        event.bodyEncoding = axtp::RpcBodyEncoding::None;
        event.meta.sourceProtocol = axtp::SourceProtocol::JsonRpc;
        event.meta.jsonSid = sid;
        event.meta.jsonMethodOrEventName = SourceStateEventNameForKind(kind);
        const auto text = body.dump();
        event.body = BytesFromString(text);

        LogUtf8(std::string("HID source state ") +
            axtp::mediahost::MediaStreamRegistry::kindName(kind) +
            " origin=" + std::string(origin) +
            " body=" + text);
        pullCoordinator->handleEvent(event);
    }

    void ProbeSourceState(axtp::mediahost::MediaKind kind, SourceProbeMode probeMode)
    {
        const auto source = std::string(DefaultSourceForKind(kind));
        auto response = SendRequestAndWait(MakeRequest(
            SourceStateMethodIdForKind(kind),
            SourceStateMethodNameForKind(kind),
            nlohmann::json{{"source", source}}));
        if (!response) {
            LogUtf8(std::string(SourceStateMethodNameForKind(kind)) + " initial query timed out");
            ProbeCapabilitiesSourceState(kind, source, probeMode);
            return;
        }
        if (response->statusCode != axtp::ErrorCode::Success) {
            LogUtf8(std::string(SourceStateMethodNameForKind(kind)) +
                " initial query failed status=" + ErrorName(response->statusCode));
            ProbeCapabilitiesSourceState(kind, source, probeMode);
            return;
        }

        auto body = JsonFromBytesOrObject(response->body);
        if (!body.is_object()) {
            body = nlohmann::json::object();
        }
        if (!body.contains("source") || !body["source"].is_string() || body["source"].get<std::string>().empty()) {
            body["source"] = source;
        }
        if (probeMode == SourceProbeMode::QueryOnly) {
            LogUtf8(std::string("HID source state query-only ") +
                axtp::mediahost::MediaStreamRegistry::kindName(kind) +
                " origin=initial-query body=" + body.dump());
            return;
        }
        QueuePullFromSourceState(kind, std::move(body), "initial-query");
    }

    void ApplyStreamCapabilities(axtp::mediahost::MediaKind kind, const nlohmann::json& capabilities)
    {
        if (!capabilities.is_object()) {
            return;
        }

        const auto preferredChunkSize = JsonU32Or(capabilities, "preferredChunkSize", 0);
        const auto maxChunkSize = JsonU32Or(capabilities, "maxChunkSize", 0);
        const auto maxDataSize = preferredChunkSize != 0 ? preferredChunkSize : maxChunkSize;
        if (maxDataSize != 0) {
            if (kind == axtp::mediahost::MediaKind::Video) {
                preferredVideoMaxDataSize = maxDataSize;
            } else {
                preferredAudioMaxDataSize = maxDataSize;
            }
            RefreshPullOpenParamExtras(kind);
        }

        std::ostringstream out;
        out << "HID "
            << axtp::mediahost::MediaStreamRegistry::kindName(kind)
            << " stream capabilities applied maxDataSize=" << PreferredMaxDataSize(kind)
            << " openExtras=" << OpenParamExtras(kind).dump();
        LogUtf8(out.str());
    }

    void ProbeCapabilitiesSourceState(
        axtp::mediahost::MediaKind kind,
        const std::string& source,
        SourceProbeMode probeMode)
    {
        auto response = SendRequestAndWait(MakeRequest(
            CapabilitiesMethodIdForKind(kind),
            CapabilitiesMethodNameForKind(kind),
            nlohmann::json::object()));
        if (!response) {
            LogUtf8(std::string(CapabilitiesMethodNameForKind(kind)) + " fallback query timed out");
            return;
        }
        if (response->statusCode != axtp::ErrorCode::Success) {
            LogUtf8(std::string(CapabilitiesMethodNameForKind(kind)) +
                " fallback query failed status=" + ErrorName(response->statusCode));
            return;
        }

        const auto capabilities = JsonFromBytesOrObject(response->body);
        ApplyStreamCapabilities(kind, capabilities);
        if (!capabilities.is_object() ||
            !capabilities.contains("sourceState") ||
            !capabilities["sourceState"].is_object()) {
            LogUtf8(std::string(CapabilitiesMethodNameForKind(kind)) +
                " fallback query returned no sourceState");
            return;
        }

        auto body = capabilities["sourceState"];
        if (!body.contains("source") || !body["source"].is_string() || body["source"].get<std::string>().empty()) {
            body["source"] = source;
        }
        if ((!body.contains("state") || !body["state"].is_string() || body["state"].get<std::string>().empty()) &&
            body.contains("available") &&
            body["available"].is_boolean()) {
            body["state"] = body["available"].get<bool>() ? "available" : "unavailable";
        }
        if (probeMode == SourceProbeMode::QueryOnly) {
            LogUtf8(std::string("HID source state query-only ") +
                axtp::mediahost::MediaStreamRegistry::kindName(kind) +
                " origin=capabilities-fallback body=" + body.dump());
            return;
        }
        QueuePullFromSourceState(kind, std::move(body), "capabilities-fallback");
    }

    void ProbeInitialSourceStates(SourceProbeMode probeMode)
    {
        if (options.enableVideo) {
            ProbeSourceState(axtp::mediahost::MediaKind::Video, probeMode);
        }
        if (options.enableAudio) {
            ProbeSourceState(axtp::mediahost::MediaKind::Audio, probeMode);
        }
    }

    void UpdateRuntimeStateFromStreams()
    {
        const auto active = ActiveStreamCount();
        if (active == lastObservedActiveStreams) {
            return;
        }
        lastObservedActiveStreams = active;
        if (active > 0) {
            SetState(HidRuntimeState::Rendering, "activeStreams=" + std::to_string(active));
            return;
        }
        if (runtimeState != HidRuntimeState::Stopping &&
            runtimeState != HidRuntimeState::Stopped &&
            runtimeState != HidRuntimeState::Failed) {
            SetState(HidRuntimeState::SourceWaiting, "no active streams");
        }
    }

    axtp::mediahost::OpenStreamResult OpenStream(axtp::mediahost::MediaKind kind, nlohmann::json params)
    {
        if (!endpoint || !registry || !transport || !transport->isOpen()) {
            return {axtp::ErrorCode::TransportDisconnected,
                    nlohmann::json{{"notReady", true}, {"state", StateName(runtimeState)}}};
        }
        const auto methodId = static_cast<std::uint16_t>(
            kind == axtp::mediahost::MediaKind::Video ? axtp::MethodId::VideoOpenStream : axtp::MethodId::AudioOpenStream);
        const char* methodName = kind == axtp::mediahost::MediaKind::Video ? "video.openStream" : "audio.openStream";
        auto response = SendRequestAndWait(MakeRequest(methodId, methodName, params));
        if (!response) {
            return {axtp::ErrorCode::RpcResponseTimeout, nlohmann::json::object()};
        }
        if (response->statusCode != axtp::ErrorCode::Success) {
            return {response->statusCode, JsonFromBytesOrObject(response->body)};
        }
        const auto responseText = BytesToString(response->body);
        auto result = registry->registerPulledOpen(kind, responseText);
        if (result.status == axtp::ErrorCode::Success) {
            BroadcastStreamEvent(kind, result.body, "streaming");
        }
        return result;
    }

    axtp::mediahost::OpenStreamResult CloseStream(axtp::mediahost::MediaKind kind, nlohmann::json params)
    {
        if (!endpoint || !registry || !transport || !transport->isOpen()) {
            return {axtp::ErrorCode::TransportDisconnected,
                    nlohmann::json{{"notReady", true}, {"state", StateName(runtimeState)}}};
        }
        if (!params.contains("streamId")) {
            for (const auto& stream : registry->activeStreamsSnapshot()) {
                if (stream.kind == kind) {
                    params["streamId"] = stream.streamId;
                    break;
                }
            }
        }
        if (!params.contains("streamId")) {
            return {axtp::ErrorCode::StreamNotOpen,
                    nlohmann::json{{"alreadyClosed", true}, {"state", "closed"}}};
        }
        if (!params.contains("peerRole")) {
            params["peerRole"] = "transmitter";
        }

        const auto methodId = static_cast<std::uint16_t>(
            kind == axtp::mediahost::MediaKind::Video ? axtp::MethodId::VideoCloseStream : axtp::MethodId::AudioCloseStream);
        const char* methodName = kind == axtp::mediahost::MediaKind::Video ? "video.closeStream" : "audio.closeStream";
        auto response = SendRequestAndWait(MakeRequest(methodId, methodName, params));
        auto local = registry->close(kind, params.dump());
        if (local.status == axtp::ErrorCode::Success) {
            BroadcastStreamEvent(kind, local.body, "closed");
        }
        if (!response) {
            LogUtf8(std::string(methodName) + " remote timeout; local stream close status=" + ErrorName(local.status));
            return {axtp::ErrorCode::RpcResponseTimeout, local.body};
        }
        if (response->statusCode != axtp::ErrorCode::Success) {
            LogUtf8(std::string(methodName) + " remote close status=" + ErrorName(response->statusCode) +
                "; local stream close status=" + ErrorName(local.status));
            return {response->statusCode, JsonFromBytesOrObject(response->body)};
        }
        return local;
    }

    axtp::mediahost::OpenStreamResult CloseStreamRemoteAfterLocal(
        axtp::mediahost::MediaKind kind,
        nlohmann::json params,
        const axtp::mediahost::OpenStreamResult& local)
    {
        if (!endpoint || !registry || !transport || !transport->isOpen()) {
            return {axtp::ErrorCode::TransportDisconnected,
                    nlohmann::json{{"notReady", true}, {"state", StateName(runtimeState)}}};
        }
        if (!params.contains("streamId")) {
            return {axtp::ErrorCode::StreamNotOpen,
                    nlohmann::json{{"alreadyClosed", true}, {"state", "closed"}}};
        }
        if (!params.contains("peerRole")) {
            params["peerRole"] = "transmitter";
        }

        const auto methodId = static_cast<std::uint16_t>(
            kind == axtp::mediahost::MediaKind::Video ? axtp::MethodId::VideoCloseStream : axtp::MethodId::AudioCloseStream);
        const char* methodName = kind == axtp::mediahost::MediaKind::Video ? "video.closeStream" : "audio.closeStream";
        auto response = SendRequestAndWait(MakeRequest(methodId, methodName, params));
        if (!response) {
            LogUtf8(std::string(methodName) + " remote timeout after local-first close; local stream close status=" +
                ErrorName(local.status));
            return {axtp::ErrorCode::RpcResponseTimeout, local.body};
        }
        if (response->statusCode != axtp::ErrorCode::Success) {
            LogUtf8(std::string(methodName) + " remote close status=" + ErrorName(response->statusCode) +
                " after local-first close; local stream close status=" + ErrorName(local.status));
            return {response->statusCode, JsonFromBytesOrObject(response->body)};
        }
        return local;
    }

    axtp::mediahost::OpenStreamResult RequestKeyFrame(nlohmann::json params)
    {
        if (!endpoint || !registry || !transport || !transport->isOpen()) {
            return {axtp::ErrorCode::TransportDisconnected,
                    nlohmann::json{{"notReady", true}, {"state", StateName(runtimeState)}}};
        }
        if (!params.contains("streamId")) {
            for (const auto& stream : registry->activeStreamsSnapshot()) {
                if (stream.kind == axtp::mediahost::MediaKind::Video) {
                    params["streamId"] = stream.streamId;
                    break;
                }
            }
        }
        if (!params.contains("streamId")) {
            return {axtp::ErrorCode::StreamNotOpen, nlohmann::json::object()};
        }
        if (!params.contains("reason")) {
            params["reason"] = "manual";
        }

        auto response = SendRequestAndWait(MakeRequest(
            static_cast<std::uint16_t>(axtp::MethodId::VideoRequestKeyFrame),
            "video.requestKeyFrame",
            params));
        if (!response) {
            return {axtp::ErrorCode::RpcResponseTimeout, nlohmann::json::object()};
        }
        return {response->statusCode, JsonFromBytesOrObject(response->body)};
    }

    axtp::mediahost::OpenStreamResult ForwardRpc(std::uint16_t methodId, const char* methodName, nlohmann::json params)
    {
        if (!endpoint || !transport || !transport->isOpen()) {
            return {axtp::ErrorCode::TransportDisconnected,
                    nlohmann::json{{"notReady", true}, {"state", StateName(runtimeState)}}};
        }
        auto response = SendRequestAndWait(MakeRequest(methodId, methodName, params));
        if (!response) {
            return {axtp::ErrorCode::RpcResponseTimeout, nlohmann::json::object()};
        }
        return {response->statusCode, JsonFromBytesOrObject(response->body)};
    }

    void StopActiveStreams(std::string_view reason, bool closeLocalBeforeRemote = false)
    {
        if (!registry) {
            LogUtf8("HID stop active streams ignored: registry is not ready reason=" + std::string(reason));
            return;
        }
        if (pullCoordinator) {
            pullCoordinator->clearAll(reason);
        }
        auto streams = registry->activeStreamsSnapshot();
        std::sort(streams.begin(), streams.end(), [](const auto& lhs, const auto& rhs) {
            return static_cast<int>(lhs.kind) > static_cast<int>(rhs.kind);
        });
        LogUtf8("HID stopping active streams count=" + std::to_string(streams.size()) +
            " reason=" + std::string(reason) +
            (closeLocalBeforeRemote ? " localFirst=true" : ""));
        if (closeLocalBeforeRemote) {
            struct LocalFirstClose {
                axtp::mediahost::MediaKind kind;
                std::uint32_t streamId;
                nlohmann::json params;
                axtp::mediahost::OpenStreamResult local;
            };
            std::vector<LocalFirstClose> localFirstCloses;
            localFirstCloses.reserve(streams.size());
            for (const auto& stream : streams) {
                nlohmann::json params{{"streamId", stream.streamId}, {"peerRole", "transmitter"}, {"reason", reason}};
                auto local = registry->close(stream.kind, params.dump());
                if (local.status == axtp::ErrorCode::Success) {
                    BroadcastStreamEvent(stream.kind, local.body, "closed");
                }
                LogUtf8(std::string("HID local-first close stream kind=") +
                    (stream.kind == axtp::mediahost::MediaKind::Video ? "video" : "audio") +
                    " streamId=" + axtp::mediahost::toHexU32(stream.streamId) +
                    " status=" + ErrorName(local.status));
                localFirstCloses.push_back(LocalFirstClose{
                    stream.kind,
                    stream.streamId,
                    std::move(params),
                    std::move(local),
                });
            }
            for (auto& close : localFirstCloses) {
                const auto result = CloseStreamRemoteAfterLocal(close.kind, std::move(close.params), close.local);
                LogUtf8(std::string("HID close stream kind=") +
                    (close.kind == axtp::mediahost::MediaKind::Video ? "video" : "audio") +
                    " streamId=" + axtp::mediahost::toHexU32(close.streamId) +
                    " status=" + ErrorName(result.status));
            }
            return;
        }

        for (const auto& stream : streams) {
            nlohmann::json params{{"streamId", stream.streamId}, {"peerRole", "transmitter"}, {"reason", reason}};
            const auto result = CloseStream(stream.kind, std::move(params));
            LogUtf8(std::string("HID close stream kind=") +
                (stream.kind == axtp::mediahost::MediaKind::Video ? "video" : "audio") +
                " streamId=" + axtp::mediahost::toHexU32(stream.streamId) +
                " status=" + ErrorName(result.status));
        }
    }

    void OpenManualStreams(std::string_view reason)
    {
        if (!endpoint || !registry) {
            LogUtf8("HID manual open ignored: runtime is not ready");
            mediaCore.setStatusText("HID runtime is not ready.");
            return;
        }

        if (pullCoordinator) {
            pullCoordinator->clearAll(reason);
        }

        LogUtf8("HID manual open streams requested reason=" + std::string(reason));
        mediaCore.setStatusText("Opening HID media streams...");

        bool requestedAny = false;
        bool failed = false;
        std::string lastFailure;

        auto openKind = [&](axtp::mediahost::MediaKind kind) -> bool {
            const std::string source = DefaultSourceForKind(kind);
            const std::string kindName = axtp::mediahost::MediaStreamRegistry::kindName(kind);
            if (registry->hasOpenStream(kind, source)) {
                LogUtf8("HID manual open skipped: " + kindName +
                    " stream already open source=" + source);
                return true;
            }

            requestedAny = true;
            auto result = OpenStream(kind, DefaultOpenParams(kind));
            std::ostringstream line;
            line << "HID manual open " << kindName
                 << " status=" << ErrorName(result.status);
            if (result.body.is_object() && result.body.contains("streamId")) {
                line << " streamId=" << axtp::mediahost::toHexU32(result.body.value("streamId", 0U));
            }
            if (result.body.is_object() && result.body.contains("state")) {
                line << " state=" << result.body.value("state", std::string());
            }
            LogUtf8(line.str());

            if (result.status != axtp::ErrorCode::Success) {
                failed = true;
                lastFailure = kindName + " open failed: " + ErrorName(result.status);
                return false;
            }
            return true;
        };

        bool videoOk = true;
        if (options.enableVideo) {
            videoOk = openKind(axtp::mediahost::MediaKind::Video);
        }

        if (options.enableAudio && (!options.enableVideo || videoOk)) {
            openKind(axtp::mediahost::MediaKind::Audio);
        } else if (options.enableAudio && !videoOk) {
            LogUtf8("HID manual open skipped audio because video open failed");
        }

        if (!requestedAny) {
            mediaCore.setStatusText("HID media streams are already open.");
            return;
        }
        if (failed) {
            mediaCore.setStatusText("Manual HID stream open failed: " + lastFailure);
            return;
        }

        mediaCore.setStatusText("HID media streams opened. Waiting for frames...");
    }

    void CloseActiveStreamsLocal(std::string_view reason)
    {
        if (!registry) {
            LogUtf8("HID local close active streams ignored: registry is not ready reason=" + std::string(reason));
            return;
        }
        auto streams = registry->activeStreamsSnapshot();
        std::sort(streams.begin(), streams.end(), [](const auto& lhs, const auto& rhs) {
            return static_cast<int>(lhs.kind) > static_cast<int>(rhs.kind);
        });
        LogUtf8("HID locally closing active streams count=" + std::to_string(streams.size()) +
            " reason=" + std::string(reason));
        for (const auto& stream : streams) {
            const nlohmann::json params{
                {"streamId", stream.streamId},
                {"peerRole", "transmitter"},
                {"reason", reason},
            };
            const auto local = registry->close(stream.kind, params.dump());
            if (local.status == axtp::ErrorCode::Success) {
                BroadcastStreamEvent(stream.kind, local.body, "closed");
            }
            LogUtf8(std::string("HID local close stream kind=") +
                (stream.kind == axtp::mediahost::MediaKind::Video ? "video" : "audio") +
                " streamId=" + axtp::mediahost::toHexU32(stream.streamId) +
                " status=" + ErrorName(local.status));
        }
    }

    void PollHid(std::size_t maxTasks)
    {
        if (endpoint) {
            endpoint->poll(maxTasks);
        }
    }

    void PollHidAdaptive()
    {
        std::size_t passes = 1;
        std::uint64_t queuedReports = 0;
        if (transport) {
            queuedReports = transport->stats().queuedReports;
        }

        const auto flowMode = CurrentFlowMode();
        if (flowMode != HidFlowMode::Off) {
            if (queuedReports >= 2048) {
                passes = 16;
            } else if (queuedReports >= 1024) {
                passes = 8;
            } else if (queuedReports >= 256) {
                passes = 4;
            }
        }

        lastHidDrainPasses = static_cast<std::uint32_t>(passes);
        maxObservedHidDrainPasses = std::max(maxObservedHidDrainPasses, lastHidDrainPasses);

        for (std::size_t pass = 0; pass < passes; ++pass) {
            PollHid(64);
        }

        if (flowMode == HidFlowMode::Off || queuedReports < 2048) {
            return;
        }

        const auto now = std::chrono::steady_clock::now();
        if (lastHidBacklogCatchUp.time_since_epoch().count() != 0 &&
            now - lastHidBacklogCatchUp < std::chrono::seconds(1)) {
            return;
        }
        lastHidBacklogCatchUp = now;
        mediaCore.requestCatchUp("hid-report-backlog");
        LogUtf8("HID adaptive drain requested catch-up queuedReports=" +
            std::to_string(queuedReports) +
            " passes=" + std::to_string(passes));
    }

    void StartWebSocket()
    {
        wsBroker = std::make_unique<axtp::BasicBroker<>>();
        RegisterWebSocketMethods();
        wsTransport = std::make_unique<axtp::WebSocketTransport>(static_cast<std::uint16_t>(options.websocketPort), "127.0.0.1");
        wsEndpoint = std::make_unique<axtp::AxtpEndpoint<axtp::BasicBroker<>>>(*wsBroker);
        wsEndpoint->attachTransport(*wsTransport);
        wsAdapter = std::make_unique<axtp::WebSocketJsonRpcAdapter>(*wsEndpoint, *wsTransport);
        wsTransport->bind(*wsAdapter);
        wsTransport->open();
        if (wsTransport->localPort() != 0) {
            Log::Write(L"HID AXTP WebSocket control listening on ws://127.0.0.1:%u/",
                static_cast<unsigned int>(wsTransport->localPort()));
        } else {
            Log::Write(L"HID AXTP WebSocket control failed to start on port %u.",
                static_cast<unsigned int>(options.websocketPort));
        }
    }

    void PollWebSocket()
    {
        if (wsAdapter && wsTransport) {
            wsAdapter->poll(*wsTransport);
        }
    }

    void RegisterWebSocketMethods()
    {
        axtp::mediahost::MediaControlCallbacks callbacks;
        callbacks.openStream = [this](axtp::mediahost::MediaKind kind, nlohmann::json params) {
            if (params.empty()) {
                params = DefaultOpenParams(kind);
            }
            return OpenStream(kind, std::move(params));
        };
        callbacks.closeStream = [this](axtp::mediahost::MediaKind kind, nlohmann::json params) {
            return CloseStream(kind, std::move(params));
        };
        callbacks.requestKeyFrame = [this](nlohmann::json params) {
            return RequestKeyFrame(std::move(params));
        };
        callbacks.forwardRpc = [this](std::uint16_t methodId, const char* methodName, nlohmann::json params) {
            return ForwardRpc(methodId, methodName, std::move(params));
        };
        axtp::mediahost::installMediaControlBridge(*wsBroker, std::move(callbacks));
    }

    void BroadcastWsEvent(const axtp::RpcPayload& event)
    {
        if (!wsAdapter) {
            return;
        }
        axtp::RpcPayload copy = event;
        wsAdapter->sendEvent(std::move(copy));
    }

    void BroadcastStreamEvent(axtp::mediahost::MediaKind kind, const nlohmann::json& body, std::string_view state)
    {
        if (!wsAdapter) {
            return;
        }
        axtp::RpcPayload event;
        event.encoding = axtp::RpcEncoding::Json;
        event.op = axtp::RpcOp::Event;
        event.methodOrEventId = static_cast<std::uint16_t>(
            kind == axtp::mediahost::MediaKind::Video ? axtp::EventId::VideoStreamStateChanged : axtp::EventId::AudioStreamStateChanged);
        event.bodyEncoding = axtp::RpcBodyEncoding::None;
        event.meta.sourceProtocol = axtp::SourceProtocol::JsonRpc;
        event.meta.jsonMethodOrEventName =
            kind == axtp::mediahost::MediaKind::Video ? "video.streamStateChanged" : "audio.streamStateChanged";

        nlohmann::json data = body.is_object() ? body : nlohmann::json::object();
        data["state"] = std::string(state);
        const auto text = data.dump();
        event.body = BytesFromString(text);
        wsAdapter->sendEvent(std::move(event));
        NotifyStatusChanged();
    }

    void UpdateRendererStatus()
    {
        if (!options.debugUi) {
            return;
        }
        if (!registry) {
            return;
        }
        const auto stats = registry->stats();
        std::ostringstream status;
        status << "HID AXTP Receiver\n"
               << "sid: " << sid << "\n"
               << "active streams: " << registry->activeStreamCount() << "\n"
               << "muted: " << (mediaCore.isMuted() ? "true" : "false") << "\n"
               << "video: " << stats.videoChunks << " chunks, " << stats.videoBytes << " bytes\n"
               << "audio: " << stats.audioChunks << " chunks, " << stats.audioBytes << " bytes\n"
               << "unknown: " << stats.unknownChunks << " seqGaps: " << stats.seqGaps
               << " duplicateSeq: " << stats.duplicateSeq << "\n";
        const auto coreStats = mediaCore.stats();
        status << "core delivered v/a: " << coreStats.videoDelivered << "/" << coreStats.audioDelivered
               << " dropped queue/late: " << coreStats.videoQueueDropped << "/" << coreStats.videoLateDropped
               << " resyncs: " << coreStats.videoResyncs
               << "\n";
        status << "queue: " << coreStats.currentVideoQueueFrames << " frames, "
               << coreStats.currentVideoQueueBytes << " bytes"
               << " maxFrames: " << coreStats.maxVideoQueueFrames
               << " age v/a: " << coreStats.lastVideoAgeMs << "/" << coreStats.lastAudioAgeMs
               << " ms\n";
        if (coreStats.hasLatestPacketAvDelta) {
            status << "latest a/v cursor delta: " << coreStats.latestPacketAvDeltaUs << " us\n";
        }
        if (coreStats.hasMediaAvDelta) {
            status << "media a/v delta: " << coreStats.mediaAvDeltaUs << " us\n";
        }
        status << "auto keyframe on drop: " << (options.autoKeyframeOnDrop ? "enabled" : "disabled");
        if (autoKeyFrameUnsupported) {
            status << " (unsupported)";
        }
        status << " ok/fail: " << autoKeyFrameRequests << "/" << autoKeyFrameFailures << "\n";
        if (wsTransport && wsTransport->localPort() != 0) {
            status << "ws: 127.0.0.1:" << wsTransport->localPort() << "\n";
        }
        mediaCore.setStatusText(status.str());
    }

    HidAppOptions options;
    bool initialized = false;
    HidRuntimeState runtimeState = HidRuntimeState::Disconnected;
    std::atomic_bool stopRequested{false};
    std::atomic_bool shutdownStarted{false};
    std::atomic<std::uint64_t> traceReadTimeouts{0};
    std::atomic<std::uint64_t> traceReadErrors{0};
    std::atomic<std::uint64_t> traceWriteErrors{0};
    std::atomic<std::uint64_t> traceDroppedReportIds{0};
    std::atomic<std::uint64_t> consecutiveReadTimeouts{0};
    RuntimeStatsSnapshot lastRuntimeStats;
    RuntimeCursorWindowSnapshot lastRuntimeCursorWindowStats;
    std::atomic<int> flowModeValue{static_cast<int>(HidFlowMode::Conservative)};
    std::mutex hidTraceMutex;
    bool idleReadTimeoutActive = false;
    std::chrono::steady_clock::time_point lastIdleReadTimeoutSummary;
    std::chrono::steady_clock::time_point nextProductStatsSummary;
    bool hasLastAutoKeyFrameRequest = false;
    std::chrono::steady_clock::time_point lastAutoKeyFrameRequest;
    std::chrono::steady_clock::time_point suppressAutoKeyFrameUntil;
    std::uint64_t autoKeyFrameRequests = 0;
    std::uint64_t autoKeyFrameFailures = 0;
    std::uint64_t controlKeyFrameRequests = 0;
    bool autoKeyFrameUnsupported = false;
    std::uint32_t nextRequestId = 0x20000000U;
    std::size_t lastObservedActiveStreams = 0;
    std::uint32_t preferredVideoMaxDataSize = 0;
    std::uint32_t preferredAudioMaxDataSize = 0;
    bool silentAudioWatchActive = false;
    std::uint32_t silentAudioStreamId = 0;
    std::chrono::steady_clock::time_point silentAudioWatchStarted;
    std::chrono::steady_clock::time_point lastSilentAudioRecovery;
    std::uint64_t silentAudioStartVideoChunks = 0;
    std::uint64_t silentAudioStartAudioChunks = 0;
    std::uint64_t silentAudioStartCoreAudioReceived = 0;
    bool silentAudioObserved = false;
    bool productStopLatch = false;
    std::uint32_t lastHidDrainPasses = 1;
    std::uint32_t maxObservedHidDrainPasses = 1;
    std::chrono::steady_clock::time_point lastHidBacklogCatchUp;
    mutable std::mutex deviceHealthMutex;
    DeviceHealthSnapshot deviceHealth;
    std::mutex deviceEventMutex;
    bool na20DisconnectRequested = false;
    std::string na20DisconnectReason;
    bool na20ReconnectRequested = false;
    std::string na20ReconnectReason;
    bool na20ArrivalRequested = false;
    std::string na20ArrivalReason;
    HWND hotplugWindow = nullptr;
    HDEVNOTIFY hotplugNotification = nullptr;
    DWORD hotplugWindowThreadId = 0;
    CastSourceCoordinator* sourceCoordinator = nullptr;
    std::mutex privacyStopMutex;
    std::condition_variable privacyStopCv;
    bool privacyStopRequested = false;
    bool privacyStopCompleted = false;
    HRESULT privacyStopResult = S_OK;
    std::wstring privacyStopReason;
    bool privacyProtocolClosePending = false;
    std::string privacyProtocolCloseReason;
    std::mutex controlCommandMutex;
    std::condition_variable controlCommandCv;
    bool controlKeyFrameRequested = false;
    bool controlKeyFrameCompleted = false;
    nlohmann::json controlKeyFrameParams;
    axtp::mediahost::OpenStreamResult controlKeyFrameResult;
    StatusChangedCallback statusChanged;
    std::thread::id runThreadId;
    std::string sid;

    MediaCore mediaCore;
    LegacyMediaSink legacyMediaSink{mediaCore};
    std::unique_ptr<axtp::BasicBroker<>> broker;
    std::unique_ptr<axtp::mediahost::MediaStreamRegistry> registry;
    std::unique_ptr<axtp::mediahost::MediaPullCoordinator> pullCoordinator;
    std::unique_ptr<axtp::mediahost::MediaCloseCoordinator> closeCoordinator;
    std::unique_ptr<axtp::HidTransport> transport;
    std::unique_ptr<axtp::AxtpEndpoint<axtp::BasicBroker<>>> endpoint;

    std::unique_ptr<axtp::BasicBroker<>> wsBroker;
    std::unique_ptr<axtp::WebSocketTransport> wsTransport;
    std::unique_ptr<axtp::AxtpEndpoint<axtp::BasicBroker<>>> wsEndpoint;
    std::unique_ptr<axtp::WebSocketJsonRpcAdapter> wsAdapter;
};

HidAxtpRuntimeHost::HidAxtpRuntimeHost()
    : impl_(new Impl())
{
}

HidAxtpRuntimeHost::~HidAxtpRuntimeHost()
{
    Shutdown();
    delete impl_;
    impl_ = nullptr;
}

HRESULT HidAxtpRuntimeHost::Initialize(const HidAppOptions& options)
{
    return impl_->Initialize(options);
}

void HidAxtpRuntimeHost::SetSourceCoordinator(CastSourceCoordinator* coordinator)
{
    impl_->SetSourceCoordinator(coordinator);
}

void HidAxtpRuntimeHost::SetStatusChangedCallback(StatusChangedCallback callback)
{
    impl_->SetStatusChangedCallback(std::move(callback));
}

HRESULT HidAxtpRuntimeHost::ForceStopForPrivacy(std::wstring_view reason)
{
    return impl_->ForceStopForPrivacy(reason);
}

nlohmann::json HidAxtpRuntimeHost::StatusSnapshot(bool includeSensitive) const
{
    return impl_->StatusSnapshot(includeSensitive);
}

nlohmann::json HidAxtpRuntimeHost::PinCodeConfig(bool includeSensitive) const
{
    return impl_->PinCodeConfig(includeSensitive);
}

nlohmann::json HidAxtpRuntimeHost::FlowControlState() const
{
    return impl_->FlowControlState();
}

nlohmann::json HidAxtpRuntimeHost::SetRenderFpsFromControl(nlohmann::json params)
{
    return impl_->SetRenderFpsFromControl(std::move(params));
}

nlohmann::json HidAxtpRuntimeHost::SetFlowPolicyFromControl(nlohmann::json params)
{
    return impl_->SetFlowPolicyFromControl(std::move(params));
}

nlohmann::json HidAxtpRuntimeHost::SetAudioDelayFromControl(nlohmann::json params)
{
    return impl_->SetAudioDelayFromControl(std::move(params));
}

nlohmann::json HidAxtpRuntimeHost::SetWindowStateFromControl(nlohmann::json params)
{
    return impl_->SetWindowStateFromControl(std::move(params));
}

nlohmann::json HidAxtpRuntimeHost::RequestKeyFrameFromControl(nlohmann::json params)
{
    return impl_->RequestKeyFrameFromControl(std::move(params));
}

nlohmann::json HidAxtpRuntimeHost::StopSessionFromControl(nlohmann::json params)
{
    return impl_->StopSessionFromControl(std::move(params));
}

int HidAxtpRuntimeHost::Run()
{
    return impl_->Run();
}

void HidAxtpRuntimeHost::Shutdown()
{
    if (impl_ != nullptr) {
        impl_->Shutdown();
    }
}
