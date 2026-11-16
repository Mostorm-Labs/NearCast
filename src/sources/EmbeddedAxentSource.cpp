#include "sources/EmbeddedAxentSource.h"
#include "nearcast-build-version.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <iomanip>
#include <iterator>
#include <limits>
#include <map>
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
#include "verification/PresentationEvidenceRecorder.h"
#include "media/gstreamer/presentation/PresentationWinGstCapabilities.h"
#if defined(NEARCAST_ENABLE_HID_GSTREAMER)
#include "media/gstreamer/GStreamerRuntime.h"
#endif

#ifndef NEARCAST_VERSION
#define NEARCAST_VERSION L"unknown"
#endif
#ifndef NEARCAST_UXPLAY_GIT_SHA
#define NEARCAST_UXPLAY_GIT_SHA L"unknown"
#endif
#ifndef NEARCAST_AXENT_GIT_SHA
#define NEARCAST_AXENT_GIT_SHA L"unknown"
#endif
#ifndef NEARCAST_AXTP_RUNTIME_GIT_SHA
#define NEARCAST_AXTP_RUNTIME_GIT_SHA L"unknown"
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
// The callback staging queue is deliberately separate from both the Axent
// subscription queue and MediaCore's decode queue.  It must be large enough
// to absorb a scheduler handoff, but never become an unbounded second latency
// buffer if the media loop is stopped or a lifecycle transition is pending.
constexpr std::size_t kCallbackMediaMaxFrames = 64;
constexpr std::size_t kCallbackMediaMaxBytes = 8 * 1024 * 1024;
constexpr auto kAutoKeyFrameMinInterval = std::chrono::seconds(3);
constexpr auto kAutoKeyFrameFailureBackoff = std::chrono::seconds(10);
constexpr auto kAutoKeyFrameRequestTtl = std::chrono::seconds(1);
constexpr auto kAutoKeyFrameRequestTimeout = std::chrono::seconds(1);
constexpr auto kAutoKeyFramePollDelay = std::chrono::milliseconds(20);
constexpr auto kHotplugArrivalSettleDelay = std::chrono::milliseconds(250);
constexpr auto kReplacementStreamGap = std::chrono::milliseconds(1500);
constexpr std::int32_t kReplacementSequenceRollback = 8;
constexpr std::uint64_t kReplacementCursorRollbackUs = 250000;
// RequestActivate can take the time needed to stop an active AirPlay
// renderer.  Media callbacks are serialized while that request is in flight,
// so audio AUs accumulated behind the video activation fence are stale by
// approximately that wall-clock duration.  Keep no historical audio tail on
// the HID resume path; the next AU at/after this cursor is the live point.
constexpr std::uint64_t kAirPlayHandoffAudioCursorToleranceUs = 50000;

std::optional<nearcast::media::gstreamer::presentation::PresentationExecutionProfile>
ConfiguredPresentationExecutionProfile()
{
    const char* value = std::getenv("NEARCAST_HID_PRESENTATION_PROFILE");
    return nearcast::media::gstreamer::presentation::ParsePresentationExecutionProfile(
        value == nullptr ? std::string_view{} : std::string_view(value));
}

std::optional<std::uint32_t> ConfiguredUnifiedPresentationCapacity()
{
    const char* value = std::getenv("NEARCAST_HID_PRESENTATION_CAPACITY");
    return nearcast::media::gstreamer::presentation::ParseUnifiedPresentationCapacity(
        value == nullptr ? std::string_view{} : std::string_view(value));
}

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

const char* AxentMediaCodecName(axent::MediaCodec codec)
{
    switch (codec) {
    case axent::MediaCodec::H264:
        return "h264";
    case axent::MediaCodec::H265:
        return "h265";
    case axent::MediaCodec::Aac:
        return "aac";
    case axent::MediaCodec::Pcm:
        return "pcm";
    case axent::MediaCodec::Opaque:
        return "opaque";
    case axent::MediaCodec::Unknown:
    default:
        return "";
    }
}

bool DescriptorMatchesPayload(const axent::MediaStreamDescriptor& descriptor,
                              const AxentMediaPayload& payload)
{
    const auto* descriptorCodec = AxentMediaCodecName(descriptor.codec);
    return (descriptor.key.session_id.empty() ||
            descriptor.key.session_id == payload.stream.key.sessionId) &&
        descriptor.key.stream_id == payload.stream.key.streamId &&
        descriptor.key.generation == payload.stream.key.generation &&
        ((descriptor.kind == axent::MediaKind::Audio) ==
         (payload.kind == nearcast::media::EncodedMediaKind::Audio)) &&
        (descriptor.kind == axent::MediaKind::Audio
            ? (*descriptorCodec == '\0' || payload.codec.empty() ||
               payload.codec == descriptorCodec)
            : (*descriptorCodec != '\0' && payload.codec == descriptorCodec));
}

nearcast::media::EncodedMediaDescriptor MakeEncodedMediaDescriptor(
    const AxentMediaPayload& payload,
    const HidAppOptions& options,
    const axent::MediaStreamDescriptor* lifecycleDescriptor = nullptr)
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

    // The lifecycle descriptor is the authoritative, JSON-free stream
    // contract.  Payload-derived values below are retained only for legacy
    // adapters which do not publish lifecycle events.
    if (lifecycleDescriptor != nullptr &&
        DescriptorMatchesPayload(*lifecycleDescriptor, payload)) {
        info.deviceId = lifecycleDescriptor->device_id.empty()
            ? payload.deviceId
            : lifecycleDescriptor->device_id;
        info.source = lifecycleDescriptor->source.empty()
            ? DefaultSourceForKind(payload.kind)
            : lifecycleDescriptor->source;
        info.transportFormat = lifecycleDescriptor->transport_format;
        info.alignment = lifecycleDescriptor->alignment;
        info.streamProfile = lifecycleDescriptor->stream_profile.empty()
            ? StreamProfileForKind(payload.kind)
            : lifecycleDescriptor->stream_profile;
        info.cursorUnit = lifecycleDescriptor->cursor_unit.empty()
            ? "timestampUs"
            : lifecycleDescriptor->cursor_unit;
        const auto* codecName = AxentMediaCodecName(lifecycleDescriptor->codec);
        if (*codecName != '\0') {
            info.codec = codecName;
        }
        info.sampleRate = lifecycleDescriptor->sample_rate;
        info.channels = lifecycleDescriptor->channels;
        info.width = lifecycleDescriptor->width;
        info.height = lifecycleDescriptor->height;
        info.frameRate = lifecycleDescriptor->frame_rate;
        info.reorderDepth = lifecycleDescriptor->reorder_depth;
    }
    if (payload.kind == nearcast::media::EncodedMediaKind::Audio) {
        if (info.sampleRate == 0) {
            info.sampleRate = options.audioSampleRate == 0 ? 48000 : options.audioSampleRate;
        }
        if (info.channels == 0) {
            info.channels = options.audioChannels == 0 ? 1 : options.audioChannels;
        }
    }

    return info;
}

nearcast::media::EncodedMediaDescriptor MakeEncodedMediaDescriptor(
    const axent::MediaStreamDescriptor& descriptor,
    const HidAppOptions& options)
{
    AxentMediaPayload payload;
    payload.kind = descriptor.kind == axent::MediaKind::Audio
        ? nearcast::media::EncodedMediaKind::Audio
        : nearcast::media::EncodedMediaKind::Video;
    payload.stream.key = {
        descriptor.key.session_id,
        descriptor.key.stream_id,
        descriptor.key.generation,
    };
    payload.codec = AxentMediaCodecName(descriptor.codec);
    payload.deviceId = descriptor.device_id;
    return MakeEncodedMediaDescriptor(payload, options, &descriptor);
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

nearcast::media::EncodedStreamKey ToEncodedStreamKey(const axent::StreamKey& key)
{
    return {key.session_id, key.stream_id, key.generation};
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
    case axent::ControlStatus::NotSupported:
        return axent::control::ControlStatus::not_supported();
    default:
        return axent::control::ControlStatus::unavailable();
    }
}

std::vector<axent::DeviceSnapshot> RefreshInventorySnapshots(
    axent::AxentHost& host,
    const axent::AxentHostOptions& hostOptions)
{
    // The embedded production host has one configured AXTP adapter. Refresh
    // that adapter so candidate ordering and HID selector filtering come from
    // Axent. The mock-only branch preserves the existing source test fixture.
    return hostOptions.enable_axtp_adapter
        ? host.refresh_devices()
        : host.discover_devices();
}

std::string EligibleInventoryAdapter(const axent::AxentHostOptions& hostOptions)
{
    return hostOptions.enable_axtp_adapter ? "axtp" : "mock";
}

void ConfigureAndRefreshInventory(AxentDeviceInventory& inventory,
                                  axent::AxentHost& host,
                                  const axent::AxentHostOptions& hostOptions,
                                  const HidAppOptions& appOptions)
{
    inventory.SetSelectionFilePath(appOptions.selectedDeviceEndpointPath.empty()
        ? AxentDeviceInventory::DefaultSelectionFilePath()
        : std::filesystem::path(appOptions.selectedDeviceEndpointPath));
    inventory.SetEligibleAdapter(EligibleInventoryAdapter(hostOptions));
    inventory.Reconcile(RefreshInventorySnapshots(host, hostOptions));
}

HRESULT AcquireMediaLease(axent::AxentHost& host,
                          const std::optional<DeviceMediaLeaseRequest>& request,
                          axent::SessionLease& lease)
{
    if (!request.has_value()) {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }

    lease = host.acquire_session(request->request);
    return LeaseAcquired(lease) ? S_OK : HRESULT_FROM_WIN32(ERROR_BUSY);
}

std::vector<HidReceiverProjectionRequest> CaptureUnifiedReceiverRequests(
    const AxentDeviceInventory& inventory,
    std::string_view clientId)
{
    std::vector<HidReceiverProjectionRequest> requests;
    for (const auto& entry : inventory.contexts()) {
        const auto& context = entry.second;
        if (!context.online || !context.eligible || context.ambiguous) continue;
        HidReceiverProjectionRequest request;
        request.inventoryKey = context.key;
        request.acquire.client_id.assign(clientId);
        request.acquire.device_id = context.snapshot.id;
        request.acquire.media = true;
        request.receiverGeneration = std::max<std::uint64_t>(
            std::uint64_t{1}, context.online_generation);
        requests.push_back(std::move(request));
    }
    return requests;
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

void ApplyFlowModeProfile(MediaCoreFlowMode mode, MediaCoreOptions& options)
{
    options.flowMode = mode;
    switch (mode) {
    case MediaCoreFlowMode::Realtime:
        options.initialBufferMs = 40;
        options.maxQueueLatencyMs = 250;
        options.catchUpRecoveryBufferMs = 15;
        options.decodedVideoQueueDepth = 1;
        break;
    case MediaCoreFlowMode::Off:
        options.initialBufferMs = 120;
        options.maxQueueLatencyMs = 0;
        options.catchUpRecoveryBufferMs = 20;
        options.decodedVideoQueueDepth = 2;
        break;
    case MediaCoreFlowMode::Conservative:
    default:
        options.initialBufferMs = 120;
        options.maxQueueLatencyMs = 500;
        options.catchUpRecoveryBufferMs = 20;
        options.decodedVideoQueueDepth = 2;
        break;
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
    switch (options.videoCodec) {
    case HidVideoCodecPreference::H264:
        hostOptions.axtp.video_codec_preferences = {axent::MediaCodec::H264};
        break;
    case HidVideoCodecPreference::H265:
        hostOptions.axtp.video_codec_preferences = {axent::MediaCodec::H265};
        break;
    default:
        hostOptions.axtp.video_codec_preferences = {axent::MediaCodec::H265};
        break;
    }
    if (options.videoCodec == HidVideoCodecPreference::H265) {
        // Current NT10 firmware accepts the H.264 control-plane open
        // contract but emits the H.265 media payload. Keep the requested
        // product decoder codec explicit while applying this compatibility
        // bypass only to the H.265/GStreamer path.
        hostOptions.axtp.video_open_codec_override = axent::MediaCodec::H264;
        hostOptions.axtp.video_decode_codec_override = axent::MediaCodec::H265;
    }
    switch (options.sessionProbeMode) {
    case HidSessionProbeMode::ControlHeartbeat:
        hostOptions.axtp.session_probe_mode = axent::SessionProbeMode::ControlHeartbeat;
        break;
    case HidSessionProbeMode::LegacyRpc:
        hostOptions.axtp.session_probe_mode = axent::SessionProbeMode::LegacyRpc;
        break;
    case HidSessionProbeMode::Auto:
    default:
        hostOptions.axtp.session_probe_mode = axent::SessionProbeMode::Auto;
        break;
    }
    hostOptions.axtp.requested_heartbeat_interval_ms = options.sessionProbeIntervalMs;
    hostOptions.axtp.session_health_probe_interval_ms = options.sessionProbeIntervalMs;
    hostOptions.axtp.session_health_probe_timeout_ms = options.sessionProbeTimeoutMs;
    hostOptions.axtp.session_health_failure_threshold = options.sessionProbeFailureThreshold;
    return hostOptions;
}

bool ValidateHidVideoCodecRuntime(const HidAppOptions& options, std::string& reason)
{
    if (options.videoCodec != HidVideoCodecPreference::H265) return true;
    if (options.renderBackend != nearcast::media::RenderBackend::GstreamerD3d11) {
        reason = "h265-requires-gstreamer-backend";
        return false;
    }
#if defined(NEARCAST_ENABLE_HID_GSTREAMER)
    nearcast::media::gstreamer::ProbeRequirement requirement;
    requirement.videoCodec = "h265";
    requirement.requireVideo = true;
    requirement.requireD3d11 = true;
    const auto probe = nearcast::media::gstreamer::ProbeGStreamerRuntime(requirement);
    if (probe.ok()) return true;
    reason = probe.failureReason.empty() ? "h265-decoder-unavailable" : probe.failureReason;
    return false;
#else
    reason = "h265-build-disabled";
    return false;
#endif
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
    enum class FrameDisposition {
        Accepted,
        PendingOwnerAck,
        Stale,
    };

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
        std::unique_lock<std::mutex> lock(mutex_);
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
        return classify(axent::stream_key(frame), frame.kind) ==
            FrameDisposition::Accepted;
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
        return classify(key, kind) == FrameDisposition::Accepted;
    }

    FrameDisposition classify(const axent::StreamKey& key,
                              axent::MediaKind kind) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_) {
            return FrameDisposition::Stale;
        }
        const Slot* slot = slot_for_kind(kind);
        if (slot == nullptr || !slot->seen_lifecycle) {
            // Keep the compatibility facade usable for adapters and tests
            // which do not publish descriptor lifecycle provenance.
            return FrameDisposition::Accepted;
        }
        if (!slot->active.has_value() ||
            slot->active->key != key) {
            return FrameDisposition::Stale;
        }
        if (slot->available_after_revision != 0 &&
            acknowledged_revision_ < slot->available_after_revision) {
            return FrameDisposition::PendingOwnerAck;
        }
        return FrameDisposition::Accepted;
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

const char* EmbeddedAxentSource::HandoffStateName(HandoffState state)
{
    switch (state) {
    case HandoffState::Stable: return "Stable";
    case HandoffState::PreemptingAirPlay: return "PreemptingAirPlay";
    case HandoffState::DrainingOldEpoch: return "DrainingOldEpoch";
    case HandoffState::HandoffReady: return "HandoffReady";
    case HandoffState::WaitingBoundary: return "WaitingBoundary";
    case HandoffState::ResettingBranches: return "ResettingBranches";
    case HandoffState::WaitingIDR: return "WaitingIDR";
    case HandoffState::WaitingAudio: return "WaitingAudio";
    case HandoffState::Active: return "Active";
    case HandoffState::Failed: return "Failed";
    }
    return "Unknown";
}

void EmbeddedAxentSource::ReapFinishedHandoffThread()
{
    std::thread completed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (handoffThread_.joinable() && handoffThreadFinished_) {
            completed = std::move(handoffThread_);
        }
    }
    // Joining a completed worker is bounded and happens before
    // PushMediaPayload acquires mediaDispatchMutex_. Never join a live
    // AirPlay teardown from that mutex.
    if (completed.joinable()) {
        completed.join();
    }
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

void EmbeddedAxentSource::ArmMediaPayloadDrainBarrierForTest()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        mediaPayloadDrainBarrierArmedForTest_ = true;
        mediaPayloadDrainBarrierReachedForTest_ = false;
        mediaPayloadDrainBarrierReleasedForTest_ = false;
    }
    cv_.notify_all();
}

bool EmbeddedAxentSource::WaitForMediaPayloadDrainBarrierForTest(
    std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, timeout, [this]() {
        return mediaPayloadDrainBarrierReachedForTest_ || stopping_;
    }) && mediaPayloadDrainBarrierReachedForTest_;
}

void EmbeddedAxentSource::ReleaseMediaPayloadDrainBarrierForTest()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        mediaPayloadDrainBarrierReleasedForTest_ = true;
    }
    cv_.notify_all();
}

void EmbeddedAxentSource::ArmLeaseAcquireBarrierForTest()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        leaseAcquireBarrierArmedForTest_ = true;
        leaseAcquireBarrierReachedForTest_ = false;
        leaseAcquireBarrierReleasedForTest_ = false;
        shutdownCommitReachedForTest_ = false;
    }
    cv_.notify_all();
}

bool EmbeddedAxentSource::WaitForLeaseAcquireBarrierForTest(
    std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, timeout, [this]() {
        return leaseAcquireBarrierReachedForTest_ || stopping_;
    }) && leaseAcquireBarrierReachedForTest_;
}

void EmbeddedAxentSource::ReleaseLeaseAcquireBarrierForTest()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        leaseAcquireBarrierReleasedForTest_ = true;
    }
    cv_.notify_all();
}

bool EmbeddedAxentSource::WaitForShutdownCommitForTest(
    std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, timeout, [this]() {
        return shutdownCommitReachedForTest_;
    });
}

void EmbeddedAxentSource::ArmControlDispatchBarrierForTest()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        controlDispatchBarrierArmedForTest_ = true;
        controlDispatchBarrierReachedForTest_ = false;
        controlDispatchBarrierReleasedForTest_ = false;
    }
    cv_.notify_all();
}

bool EmbeddedAxentSource::WaitForControlDispatchBarrierForTest(
    std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, timeout, [this]() {
        return controlDispatchBarrierReachedForTest_ || stopping_;
    }) && controlDispatchBarrierReachedForTest_;
}

void EmbeddedAxentSource::ReleaseControlDispatchBarrierForTest()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        controlDispatchBarrierReleasedForTest_ = true;
    }
    cv_.notify_all();
}

bool EmbeddedAxentSource::QueueAutoKeyFrameRequestForTest(VideoKeyFrameRequest request)
{
    std::lock_guard<std::mutex> lock(mutex_);
    return QueueAutoKeyFrameRequestLocked(request);
}

void EmbeddedAxentSource::RecordDeviceEventForTest(std::string kind, std::string reason)
{
    std::lock_guard<std::mutex> lock(mutex_);
    RecordDeviceEventLocked(kind, reason);
}

#ifdef NEARCAST_MEDIA_CORE_TESTING
nearcast::media::EncodedMediaDescriptor
EmbeddedAxentSource::MakeEncodedMediaDescriptorForTest(
    const AxentMediaPayload& payload,
    const axent::MediaStreamDescriptor& lifecycleDescriptor) const
{
    return MakeEncodedMediaDescriptor(payload, options_, &lifecycleDescriptor);
}

void EmbeddedAxentSource::SetUnifiedReceiverProviderForTest(
    std::shared_ptr<HidReceiverProvider> provider)
{
    std::lock_guard<std::mutex> lock(mutex_);
    unifiedReceiverProvider_ = std::move(provider);
}

bool EmbeddedAxentSource::RequestRendererBackendFatalForTest()
{
    std::shared_ptr<MediaCore> mediaCore;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        mediaCore = mediaCore_;
    }
    if (!mediaCore) {
        return false;
    }
    mediaCore->requestBackendFatalForTest();
    cv_.notify_all();
    return true;
}
#endif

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
        pendingLifecycleKeyFrameRequest_.reset();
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
    pendingLifecycleKeyFrameRequest_.reset();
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
    std::shared_ptr<nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime>
        unifiedPresentation;
    std::shared_ptr<HidReceiverProvider> unifiedReceiverProvider;
    CastSourceCoordinator* coordinator = nullptr;
    StatusChangedCallback callback;
    axent::ControlOperationPtr keyFrameOperation;
    std::uint32_t videoStreamId = 0;
    std::uint32_t audioStreamId = 0;
    std::optional<nearcast::media::EncodedStreamKey> videoStreamKey;
    std::optional<nearcast::media::EncodedStreamKey> audioStreamKey;
    bool releaseSource = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        mediaCore = mediaCore_.get();
        unifiedPresentation = unifiedPresentation_;
        unifiedReceiverProvider = unifiedReceiverProvider_;
        videoStreamId = openedVideoStreamId_;
        audioStreamId = openedAudioStreamId_;
        if (deliveredVideoStreamKey_.has_value()) {
            videoStreamKey = ToEncodedStreamKey(*deliveredVideoStreamKey_);
        } else if (unifiedPresentation && cachedVideoDescriptor_.has_value()) {
            // Unified opens from lifecycle, before the first payload is
            // delivered.  A stop in that interval must still detach the exact
            // generation instead of leaving a primed branch behind.
            videoStreamKey = ToEncodedStreamKey(cachedVideoDescriptor_->key);
        } else if (cachedVideoDescriptor_.has_value() &&
                   cachedVideoDescriptor_->key.stream_id == videoStreamId) {
            videoStreamKey = ToEncodedStreamKey(cachedVideoDescriptor_->key);
        }
        if (deliveredAudioStreamKey_.has_value()) {
            audioStreamKey = ToEncodedStreamKey(*deliveredAudioStreamKey_);
        } else if (unifiedPresentation && cachedAudioDescriptor_.has_value()) {
            audioStreamKey = ToEncodedStreamKey(cachedAudioDescriptor_->key);
        } else if (cachedAudioDescriptor_.has_value() &&
                   cachedAudioDescriptor_->key.stream_id == audioStreamId) {
            audioStreamKey = ToEncodedStreamKey(cachedAudioDescriptor_->key);
        }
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
        ++sourceEpoch_;
        pendingAutoKeyFrameRequest_.reset();
        pendingLifecycleKeyFrameRequest_.reset();
        submittingAutoKeyFrameRequest_.reset();
        keyFrameOperation = TakeInFlightKeyFrameRequestLocked();
        ++autoKeyFrameWakeGeneration_;
        pendingMediaPayloads_.clear();
        pendingMediaPayloadBytes_ = 0;
        pendingMediaPayloadDiscontinuity_ = false;
        pendingMediaPayloadBlockedOnLifecycle_ = false;
        rendererWaitingForVideoStream_ = false;
        releaseSource = ProductModeLocked();
        coordinator = coordinator_;
        callback = statusChanged_;
    }

    if (keyFrameOperation) {
        keyFrameOperation->cancel();
    }
    if (mediaCore) {
        // Product teardown mutes HID while AirPlay may take ownership. Keep
        // the HID-side choice so the next HID generation does not inherit
        // that teardown mute.
        const bool muteStateBeforeStop = mediaCore->isMuted();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            hidMuteState_ = muteStateBeforeStop;
        }
        mediaCore->setRendererAutoStartEnabled(false);
        if (videoStreamKey.has_value()) {
            mediaCore->closeStream(
                nearcast::media::EncodedMediaKind::Video, *videoStreamKey);
        } else if (videoStreamId != 0) {
            mediaCore->closeStream(nearcast::media::EncodedMediaKind::Video, videoStreamId);
        }
        if (audioStreamKey.has_value()) {
            mediaCore->closeStream(
                nearcast::media::EncodedMediaKind::Audio, *audioStreamKey);
        } else if (audioStreamId != 0) {
            mediaCore->closeStream(nearcast::media::EncodedMediaKind::Audio, audioStreamId);
        }
        mediaCore->flush();
        mediaCore->setMuted(true);
        mediaCore->closeWindow();
        mediaCore->setStatusText("Casting window closed. HID AXTP session remains open.");
    }
    if (unifiedReceiverProvider) {
        if (!unifiedReceiverProvider->QuiescePresentation()) {
            LogUtf8("Embedded Axent failed to quiesce every Unified HID projection");
        }
    } else if (unifiedPresentation) {
        if (videoStreamKey.has_value()) {
            unifiedPresentation->CloseStream(
                nearcast::media::EncodedMediaKind::Video, *videoStreamKey);
        }
        if (audioStreamKey.has_value()) {
            unifiedPresentation->CloseStream(
                nearcast::media::EncodedMediaKind::Audio, *audioStreamKey);
        }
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
    if (mediaCore->consumeBackendFatalRequested()) {
        LogUtf8("Embedded Axent renderer backend fatal; rebuilding physical media session");
        RestartMediaPathAfterRendererFatal("renderer-fatal");
        return true;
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

void EmbeddedAxentSource::RestartMediaPathAfterRendererFatal(std::string_view reason)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Preserve the renderer failure as the reconnect reason.  The common
        // cleanup path otherwise labels a still-present device as a generic
        // hotplug arrival, which hides why the lease/backend was rebuilt. The
        // replacement MediaCore reuses the configured CLI backend; only its
        // normal startup probe/start failure may fall back to MF.
        RequestHotplugReconnectLocked(reason);
    }
    CleanupHotplugDisconnect(std::string(reason));
}

HRESULT EmbeddedAxentSource::Initialize(const HidAppOptions& options)
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex_);
    StatusChangedCallback callback;
    std::thread staleMediaThread;
    std::thread staleStatsThread;
    std::shared_ptr<MediaCore> failedMediaCore;
    bool waitingForDevice = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (initialized_ && mediaThread_.joinable() && !mediaConsumer_ && !mediaSubscription_) {
            staleMediaThread = std::move(mediaThread_);
            statsThreadStopRequested_ = true;
            staleStatsThread = std::move(statsThread_);
        }
    }
    cv_.notify_all();
    StopMediaThread(staleMediaThread);
    StopMediaThread(staleStatsThread);

    {
        std::unique_lock<std::mutex> lock(mutex_);
        shutdownCommitReachedForTest_ = false;
        if (initialized_) {
            options_ = options;
            hidMuteState_ = options.startMuted;
            hotplugExpectedPresent_ = true;
            ++hotplugEventEpoch_;
            hotplugReconnectRequested_ = false;
            hotplugReconnectReason_.clear();
            hotplugReconnectEpoch_ = 0;
            nextHotplugReconnectAttempt_ = {};
            hotplugWaitingForArrival_ = false;
            hotplugDisconnectRequested_ = false;
            pendingHotplugSelectionKey_.reset();
            if (!LeaseAcquired(lease_) && !unifiedReceiverProvider_) {
                const auto& hostOptions = activeHostOptions_.has_value()
                    ? *activeHostOptions_
                    : (hostOptionsOverride_.has_value()
                        ? *hostOptionsOverride_
                        : HostOptionsFromAppOptions(options));
                ConfigureAndRefreshInventory(
                    deviceInventory_, host_, hostOptions, options);
                const auto leaseRequest =
                    deviceInventory_.CaptureMediaLeaseRequest(kClientId);
                const HRESULT hr = AcquireMediaLease(
                    host_, leaseRequest, lease_);
                if (FAILED(hr)) {
                    const std::string affectedKey = leaseRequest.has_value()
                        ? leaseRequest->inventory_key
                        : deviceInventory_.selected_key();
                    deviceInventory_.RecordEvent(
                        affectedKey, DeviceDiagnosticEvent::LeaseOpenFailure,
                        "initialize-acquire-failed");
                    if (hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
                        // Re-initialization can race an unplugged device just
                        // like the first initialization. Keep the host and
                        // hotplug worker alive instead of exposing a transient
                        // "device not found" failure to the application.
                        lease_ = {};
                        leaseInventoryKey_.clear();
                        hotplugExpectedPresent_ = false;
                        hotplugWaitingForArrival_ = true;
                        stopping_ = false;
                        mediaThread_ = std::thread(&EmbeddedAxentSource::MediaLoop, this);
                        StartStatsThreadLocked();
                        LogUtf8("Embedded Axent HID receiver reinitialized: waiting-for-device");
                    } else {
                        return hr;
                    }
                } else {
                    leaseInventoryKey_ = leaseRequest->inventory_key;
                    deviceInventory_.RecordEvent(
                        leaseInventoryKey_, DeviceDiagnosticEvent::SessionAcquire,
                        "initialize-acquire");
                }
                if (!hotplugWaitingForArrival_) {
                    std::string failureReason;
                    if (!StartMediaPathLocked(options, failureReason, failedMediaCore)) {
                        const std::string sessionId = lease_.session_id;
                        const std::string inventoryKey = leaseInventoryKey_;
                        lease_ = {};
                        leaseInventoryKey_.clear();
                        deviceInventory_.RecordEvent(
                            inventoryKey, DeviceDiagnosticEvent::LeaseOpenFailure,
                            failureReason.empty() ? "initialize-media-path-failed" : failureReason);
                        deviceInventory_.RecordEvent(
                            inventoryKey, DeviceDiagnosticEvent::SessionRelease,
                            "initialize-media-path-release");
                        lock.unlock();
                        if (failedMediaCore) {
                            failedMediaCore->stop();
                            failedMediaCore.reset();
                        }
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
                    mediaThread_ = std::thread(&EmbeddedAxentSource::MediaLoop, this);
                    StartStatsThreadLocked();
                }
            }
            callback = statusChanged_;
        } else {
            stopping_ = false;
            options_ = options;
            hidMuteState_ = options.startMuted;
            hotplugExpectedPresent_ = true;
            ++hotplugEventEpoch_;
            hotplugReconnectRequested_ = false;
            hotplugReconnectReason_.clear();
            hotplugReconnectEpoch_ = 0;
            nextHotplugReconnectAttempt_ = {};
            hotplugWaitingForArrival_ = false;
            hotplugDisconnectRequested_ = false;
            pendingHotplugSelectionKey_.reset();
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
            if (!hostOptionsOverride_.has_value()) {
                std::string codecFailure;
                if (!ValidateHidVideoCodecRuntime(options, codecFailure)) {
                    LogUtf8("HID video codec startup rejected requested=" +
                        std::string(options.videoCodec == HidVideoCodecPreference::H264
                            ? "h264" : "h265") + " reason=" + codecFailure);
                    stopping_ = true;
                    return E_NOTIMPL;
                }
            }
            if (options.videoFrameRate.has_value()) {
                hostOptions.axtp.video_frame_rate = options.videoFrameRate;
            }
            activeHostOptions_ = hostOptions;
            if (!host_.start(hostOptions)) {
                stopping_ = true;
                return E_FAIL;
            }

            ConfigureAndRefreshInventory(
                deviceInventory_, host_, hostOptions, options);
            const auto leaseRequest =
                deviceInventory_.CaptureMediaLeaseRequest(kClientId);
            const HRESULT hr = AcquireMediaLease(
                host_, leaseRequest, lease_);
            if (FAILED(hr)) {
                const std::string affectedKey = leaseRequest.has_value()
                    ? leaseRequest->inventory_key
                    : deviceInventory_.selected_key();
                deviceInventory_.RecordEvent(
                    affectedKey, DeviceDiagnosticEvent::LeaseOpenFailure,
                    "initialize-acquire-failed");
                if (hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
                    // A missing HID at process startup is a normal idle state
                    // when source=all is used.  Keep the Axent host alive and
                    // start MediaLoop so it can register the device-interface
                    // notification window.  The existing hotplug reconnect
                    // path will acquire the lease and create MediaCore after
                    // the device arrives; AirPlay remains independent.
                    lease_ = {};
                    leaseInventoryKey_.clear();
                    hotplugExpectedPresent_ = false;
                    hotplugWaitingForArrival_ = true;
                    initialized_ = true;
                    mediaThread_ = std::thread(&EmbeddedAxentSource::MediaLoop, this);
                    StartStatsThreadLocked();
                    LogUtf8("Embedded Axent HID receiver initialized: waiting-for-device");
                    callback = statusChanged_;
                    waitingForDevice = true;
                    // Do not stop the host or report an initialization error.
                    // The idle MediaLoop owns hotplug monitoring and will
                    // transition this source to an active media lease.
                } else {
                    host_.stop();
                    stopping_ = true;
                    return hr;
                }
            } else {
                leaseInventoryKey_ = leaseRequest->inventory_key;
                deviceInventory_.RecordEvent(
                    leaseInventoryKey_, DeviceDiagnosticEvent::SessionAcquire,
                    "initialize-acquire");
            }

            if (!waitingForDevice) {
                std::string failureReason;
                if (!StartMediaPathLocked(options, failureReason, failedMediaCore)) {
                    const std::string sessionId = lease_.session_id;
                    const std::string inventoryKey = leaseInventoryKey_;
                    lease_ = {};
                    leaseInventoryKey_.clear();
                    deviceInventory_.RecordEvent(
                        inventoryKey, DeviceDiagnosticEvent::LeaseOpenFailure,
                        failureReason.empty() ? "initialize-media-path-failed" : failureReason);
                    deviceInventory_.RecordEvent(
                        inventoryKey, DeviceDiagnosticEvent::SessionRelease,
                        "initialize-media-path-release");
                    stopping_ = true;
                    lock.unlock();
                    if (failedMediaCore) {
                        failedMediaCore->stop();
                        failedMediaCore.reset();
                    }
                    host_.release_session(sessionId, failureReason);
                    host_.stop();
                    return E_FAIL;
                }

                initialized_ = true;
                mediaThread_ = std::thread(&EmbeddedAxentSource::MediaLoop, this);
                StartStatsThreadLocked();
                callback = statusChanged_;
            }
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
    {
        std::lock_guard<std::mutex> lock(mutex_);
        airPlayOverlayStatus_ = std::move(status);
    }
    UpdateStatsOverlay();
}

DeviceSelectionResult EmbeddedAxentSource::SelectDeviceByInventoryKey(
    std::string_view key)
{
    StatusChangedCallback callback;
    DeviceSelectionResult result;
    bool handoffRequested = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string previousLeaseOwner = leaseInventoryKey_;
        result = deviceInventory_.Select(key);
        if (result.selected) {
            pendingHotplugSelectionKey_.reset();
            callback = statusChanged_;
            // Selection is a product lifecycle boundary, not just an
            // inventory projection.  Ask the existing media worker to tear
            // down the old selected owner and reacquire the newly selected
            // online target.  Keep all host/lease operations off this caller
            // (which may be the ControlPlane endpoint worker) to avoid lock
            // inversion and preserve the single renderer path.
            if (initialized_ && !stopping_ && !unifiedReceiverProvider_ &&
                result.key != previousLeaseOwner) {
                hotplugReconnectRequested_ = false;
                hotplugReconnectReason_.clear();
                hotplugReconnectEpoch_ = 0;
                nextHotplugReconnectAttempt_ = {};
                hotplugExpectedPresent_ = true;
                ++hotplugEventEpoch_;
                if (LeaseAcquired(lease_)) {
                    hotplugWaitingForArrival_ = false;
                    RequestHotplugDisconnectLocked("explicit-selection");
                } else {
                    hotplugWaitingForArrival_ = true;
                    RequestHotplugReconnectLocked("explicit-selection");
                }
                handoffRequested = true;
            }
        }
    }
    if (handoffRequested) {
        cv_.notify_all();
    }
    NotifyStatusChanged(std::move(callback));
    return result;
}

std::vector<DeviceContext> EmbeddedAxentSource::DeviceInventorySnapshot() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DeviceContext> result;
    result.reserve(deviceInventory_.contexts().size());
    for (const auto& [key, context] : deviceInventory_.contexts()) {
        (void)key;
        result.push_back(context);
    }
    return result;
}

DeviceInventoryStatus EmbeddedAxentSource::DeviceInventoryState() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return deviceInventory_.status();
}

std::string EmbeddedAxentSource::ControlSourceEndpoint() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return options_.sourceEndpointId;
}

std::optional<std::string> EmbeddedAxentSource::ResolveControlEndpoint(
    std::string_view endpoint) const
{
    if (endpoint.empty()) {
        return std::nullopt;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::optional<std::string> resolved;
    for (const auto& [key, context] : deviceInventory_.contexts()) {
        (void)key;
        if (context.snapshot.endpoint_id != endpoint || !context.online ||
            !context.eligible || context.ambiguous) {
            continue;
        }
        if (resolved.has_value()) {
            return std::nullopt;
        }
        resolved = context.snapshot.endpoint_id;
    }
    return resolved;
}

std::optional<std::string> EmbeddedAxentSource::SelectedControlEndpoint() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto selected = deviceInventory_.selected_key();
    if (selected.empty()) {
        return std::nullopt;
    }
    const auto* context = deviceInventory_.Find(selected);
    if (context == nullptr || !context->online || !context->eligible ||
        context->ambiguous || context->snapshot.endpoint_id.empty()) {
        return std::nullopt;
    }
    return context->snapshot.endpoint_id;
}

axent::AxentHost* EmbeddedAxentSource::ControlHost() noexcept
{
    return &host_;
}

HRESULT EmbeddedAxentSource::ForceStopForPrivacy(std::wstring_view reason)
{
    std::string reasonText = Narrow(std::wstring(reason));
    if (reasonText.empty()) {
        reasonText = "privacy-preempt";
    }
    LogUtf8("Embedded Axent privacy preempt reason=" + reasonText);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || !initialized_) {
            return S_OK;
        }
        privacyStopReason_ = std::move(reasonText);
        privacyStopRequested_ = true;
    }
    cv_.notify_all();
    return S_OK;
}

bool EmbeddedAxentSource::HandlePrivacyStopRequest()
{
    std::string reason;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!privacyStopRequested_ || stopping_ || !initialized_) {
            return false;
        }
        privacyStopRequested_ = false;
        reason = privacyStopReason_.empty() ? "privacy-preempt" : std::move(privacyStopReason_);
        privacyStopReason_.clear();
    }
    CloseProductCastingSession(reason, true);
    return true;
}

nlohmann::json EmbeddedAxentSource::StatusSnapshot(bool) const
{
    for (;;) {
        HidAppOptions options;
        std::string sessionId;
        std::string deviceId;
        std::string leaseInventoryKey;
        std::uint64_t sourceEpoch = 0;
        std::shared_ptr<MediaCore> mediaCore;
        bool initialized = false;
        bool acquired = false;
        bool rendering = false;
        std::uint32_t activeStreams = 0;
        DeviceInventoryStatus inventoryStatus;
        std::vector<DeviceContext> inventoryContexts;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            options = options_;
            sessionId = lease_.session_id;
            deviceId = lease_.device_id;
            leaseInventoryKey = leaseInventoryKey_;
            sourceEpoch = sourceEpoch_;
            mediaCore = mediaCore_;
            initialized = initialized_;
            acquired = LeaseAcquired(lease_);
            const bool productSuppressed = ProductModeLocked() && productStopLatch_;
            const bool videoActive = deliveredVideoStreamKey_.has_value();
            const bool audioActive = deliveredAudioStreamKey_.has_value();
            rendering = acquired && !productSuppressed &&
                (videoActive || (!options.enableVideo && audioActive));
            activeStreams = rendering
                ? ((videoActive ? 1U : 0U) + (audioActive ? 1U : 0U))
                : 0U;
            inventoryStatus = deviceInventory_.status();
            inventoryContexts.reserve(deviceInventory_.contexts().size());
            for (const auto& [key, context] : deviceInventory_.contexts()) {
                (void)key;
                inventoryContexts.push_back(context);
            }
        }

        const bool muted = mediaCore ? mediaCore->isMuted() : options.startMuted;
        const auto audioDelayMs = mediaCore ? mediaCore->audioDelayMs() : options.audioDelayMs;
        const bool hasWindow = mediaCore && mediaCore->hasVideoWindow();
        const bool hostRunning = host_.running();
        const auto transport = host_.transport_diagnostics();
        const auto flow = FlowControlState();

        std::lock_guard<std::mutex> lock(mutex_);
        if (sourceEpoch_ != sourceEpoch || lease_.session_id != sessionId ||
            leaseInventoryKey_ != leaseInventoryKey ||
            deviceInventory_.selected_key() != inventoryStatus.selected_key ||
            mediaCore_.get() != mediaCore.get()) {
            continue;
        }
        const char* receiverPhase = !initialized ? "stopped" :
            (rendering ? "rendering" : (acquired ? "ready" : "idle"));
        const char* sessionState = rendering ? "casting" : (acquired ? "ready" : "idle");
        nlohmann::json inventoryDevices = nlohmann::json::array();
        for (const auto& context : inventoryContexts) {
            inventoryDevices.push_back({
                {"key", context.key},
                {"endpointId", context.snapshot.endpoint_id.empty()
                    ? nlohmann::json(nullptr)
                    : nlohmann::json(context.snapshot.endpoint_id)},
                {"providerDeviceId", context.snapshot.id},
                {"adapter", context.snapshot.adapter},
                {"online", context.online},
                {"stableIdentity", context.stable_identity},
                {"eligible", context.eligible},
                {"ambiguous", context.ambiguous},
                {"selected", context.selected},
                {"selectionReason", context.selection_reason},
                {"leaseActive", context.lease_active},
                {"reconnectPending", context.reconnect_pending},
                {"mediaActive", context.media_active},
                {"mediaStreams", context.media_streams},
                {"sessionId", context.session_id.empty()
                    ? nlohmann::json(nullptr) : nlohmann::json(context.session_id)},
                {"ownerIdentity", context.owner_identity.empty()
                    ? nlohmann::json(nullptr) : nlohmann::json(context.owner_identity)},
                {"lastControlRequest", context.last_control_request.empty()
                    ? nlohmann::json(nullptr) : nlohmann::json(context.last_control_request)},
                {"lastControlResult", context.last_control_result.empty()
                    ? nlohmann::json(nullptr) : nlohmann::json(context.last_control_result)},
                {"diagnostics", {
                    {"refreshCount", context.diagnostics.refresh_count},
                    {"onlineTransitions", context.diagnostics.online_transitions},
                    {"offlineTransitions", context.diagnostics.offline_transitions},
                    {"reconnectAttempts", context.diagnostics.reconnect_attempts},
                    {"reconnectSuccesses", context.diagnostics.reconnect_successes},
                    {"sessionAcquires", context.diagnostics.session_acquires},
                    {"sessionReleases", context.diagnostics.session_releases},
                    {"mediaStarts", context.diagnostics.media_starts},
                    {"mediaStops", context.diagnostics.media_stops},
                    {"controlRequests", context.diagnostics.control_requests},
                    {"diagnosticEvents", context.diagnostics.diagnostic_events},
                    {"transportErrors", context.diagnostics.transport_errors},
                    {"arrivalEvents", context.diagnostics.arrival_events},
                    {"offlineEvents", context.diagnostics.offline_events},
                    {"selectionEvents", context.diagnostics.selection_events},
                    {"openFailures", context.diagnostics.open_failures},
                    {"readErrors", context.diagnostics.read_errors},
                    {"writeErrors", context.diagnostics.write_errors},
                    {"readTimeouts", context.diagnostics.read_timeouts},
                    {"droppedReports", context.diagnostics.dropped_reports},
                    {"staleLeaseRejections", context.diagnostics.stale_lease_rejections},
                    {"lastError", context.diagnostics.last_error},
                    {"history", context.diagnostics.history},
                }},
            });
        }
        return {
        {"receiver", {
            {"role", "receiver"},
            {"protocols", nlohmann::json::array({"hid"})},
            {"state", initialized ? "ready" : "disabled"},
            {"receiverPhase", receiverPhase},
        }},
        {"session", {
            {"protocol", "hid"},
            {"provider", kProviderName},
            {"sessionId", acquired ? nlohmann::json(sessionId) : nlohmann::json(nullptr)},
            {"deviceId", acquired ? nlohmann::json(deviceId) : nlohmann::json(nullptr)},
            {"inventoryKey", acquired && !leaseInventoryKey.empty()
                ? nlohmann::json(leaseInventoryKey)
                : nlohmann::json(nullptr)},
            {"receiverPhase", receiverPhase},
            {"sessionState", sessionState},
            {"activeStreams", activeStreams},
        }},
        {"pinCode", PinCodeConfig(false)},
        {"audio", {
            {"enabled", options.enableAudio},
            {"muted", muted},
            {"effectivePlayback", options.enableAudio && !muted},
            {"audioDelayMs", audioDelayMs},
            {"supportsAudioDelay", true},
            {"defaultAudioDelayMs", 0},
            {"maxAudioDelayMs", 1000},
        }},
        {"window", {
            {"hasWindow", hasWindow},
            {"visible", hasWindow},
            {"mode", options.debugUi ? "windowed" : "fullscreen"},
            {"fullscreen", !options.debugUi && hasWindow},
            {"alwaysOnTop", false},
        }},
        {"backend", {
            {"backendType", kProviderName},
            {"state", receiverPhase},
            {"connected", acquired},
            {"deviceId", deviceId},
            {"sessionId", acquired ? nlohmann::json(sessionId) : nlohmann::json(nullptr)},
            {"hostRunning", hostRunning},
            {"transportOpen", transport.open},
        }},
        {"deviceInventory", {
            {"selectedKey", inventoryStatus.selected_key.empty()
                ? nlohmann::json(nullptr)
                : nlohmann::json(inventoryStatus.selected_key)},
            {"selectionReason", inventoryStatus.selection_reason},
            {"persistenceDiagnostic", inventoryStatus.persistence_diagnostic},
            {"activeLeaseKey", acquired && !leaseInventoryKey.empty()
                ? nlohmann::json(leaseInventoryKey)
                : nlohmann::json(nullptr)},
            {"selectionPending", acquired && !leaseInventoryKey.empty() &&
                leaseInventoryKey != inventoryStatus.selected_key},
            {"pendingSelectionKey", pendingHotplugSelectionKey_.has_value()
                ? nlohmann::json(*pendingHotplugSelectionKey_)
                : nlohmann::json(nullptr)},
            {"devices", std::move(inventoryDevices)},
        }},
        {"flowControl", flow},
    };
    }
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
    for (;;) {
        std::shared_ptr<axent::MediaConsumer> mediaConsumer;
        axent::MediaSubscriptionPtr mediaSubscription;
        std::shared_ptr<MediaCore> mediaCore;
        std::uint64_t sourceEpoch = 0;
        std::string sessionId;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            mediaConsumer = mediaConsumer_;
            mediaSubscription = mediaSubscription_;
            mediaCore = mediaCore_;
            sourceEpoch = sourceEpoch_;
            sessionId = lease_.session_id;
        }

        const auto bridgeStats = bridge_.Stats();
        const auto relayStats = mediaConsumer ? mediaConsumer->stats() : axent::MediaRelayStats{};
        const auto subscriptionStats = mediaSubscription
            ? mediaSubscription->stats()
            : axent::MediaDeliveryStats{};
        const auto transport = host_.transport_diagnostics();
        MediaCoreStats coreStats;
        MediaCoreOptions coreOptions;
        std::uint32_t targetRenderFps = 0;
        std::uint32_t effectiveVideoQueueLimit = 0;
        if (mediaCore) {
            coreStats = mediaCore->stats();
            coreOptions = mediaCore->flowOptions();
            targetRenderFps = mediaCore->maxVideoPresentFps();
            effectiveVideoQueueLimit = mediaCore->maxVideoFrames();
        }

        std::lock_guard<std::mutex> lock(mutex_);
        if (sourceEpoch_ != sourceEpoch || lease_.session_id != sessionId ||
            mediaConsumer_.get() != mediaConsumer.get() ||
            mediaSubscription_.get() != mediaSubscription.get() || mediaCore_.get() != mediaCore.get()) {
            continue;
        }
        if (!mediaCore) {
            ApplyFlowModeProfile(ToMediaCoreFlowMode(options_.flowMode), coreOptions);
            coreOptions.initialBufferMs = options_.initialBufferMs;
            coreOptions.maxVideoFrames = options_.maxVideoFrames;
            coreOptions.maxQueueLatencyMs = options_.maxQueueLatencyMs;
            coreOptions.catchUpRecoveryBufferMs = options_.catchUpRecoveryBufferMs;
            targetRenderFps = options_.renderFpsCap;
            effectiveVideoQueueLimit = options_.maxVideoFrames;
        }
        return FlowControlStateSnapshotLocked(
            bridgeStats, relayStats, subscriptionStats, transport, coreStats,
            coreOptions, targetRenderFps, effectiveVideoQueueLimit);
    }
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

    std::uint32_t previous = 0;
    StatusChangedCallback callback;
    for (;;) {
        std::shared_ptr<MediaCore> mediaCore;
        std::uint64_t sourceEpoch = 0;
        std::string sessionId;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            mediaCore = mediaCore_;
            sourceEpoch = sourceEpoch_;
            sessionId = lease_.session_id;
            previous = options_.renderFpsCap;
        }
        if (mediaCore) {
            previous = mediaCore->maxVideoPresentFps();
            mediaCore->setMaxVideoPresentFps(*fps);
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (sourceEpoch_ != sourceEpoch || lease_.session_id != sessionId ||
            mediaCore_.get() != mediaCore.get()) {
            continue;
        }
        options_.renderFpsCap = *fps;
        callback = statusChanged_;
        break;
    }

    nlohmann::json response = FlowControlState();
    response["accepted"] = true;
    response["previousTargetRenderFps"] = previous;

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
    constexpr std::uint32_t kMaxInitialBufferMs = 5000;

    MediaCoreOptions previousOptions;
    MediaCoreOptions nextOptions;
    std::uint32_t previousFps = 0;
    std::uint32_t nextFps = 0;
    std::uint32_t previousEffectiveMaxVideoFrames = 0;
    StatusChangedCallback callback;
    for (;;) {
        HidAppOptions options;
        std::shared_ptr<MediaCore> mediaCore;
        std::uint64_t sourceEpoch = 0;
        std::string sessionId;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            options = options_;
            mediaCore = mediaCore_;
            sourceEpoch = sourceEpoch_;
            sessionId = lease_.session_id;
        }
        if (mediaCore) {
            nextOptions = mediaCore->flowOptions();
            previousFps = mediaCore->maxVideoPresentFps();
            previousEffectiveMaxVideoFrames = mediaCore->maxVideoFrames();
        } else {
            ApplyFlowModeProfile(ToMediaCoreFlowMode(options.flowMode), nextOptions);
            nextOptions.avSyncMode = ToMediaCoreAvSyncMode(options.avSyncMode);
            nextOptions.initialBufferMs = options.initialBufferMs;
            nextOptions.maxVideoFrames = options.maxVideoFrames;
            nextOptions.maxQueueLatencyMs = options.maxQueueLatencyMs;
            nextOptions.catchUpRecoveryBufferMs = options.catchUpRecoveryBufferMs;
            previousFps = options.renderFpsCap;
            previousEffectiveMaxVideoFrames = options.maxVideoFrames;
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
            ApplyFlowModeProfile(ToMediaCoreFlowMode(*mode), nextOptions);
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
        if (auto error = applyU32("initialBufferMs", kMaxInitialBufferMs, nextOptions.initialBufferMs)) {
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

        if (mediaCore) {
            mediaCore->setMaxVideoPresentFps(nextFps);
            mediaCore->updateFlowOptions(nextOptions);
        }

        std::lock_guard<std::mutex> lock(mutex_);
        if (sourceEpoch_ != sourceEpoch || lease_.session_id != sessionId ||
            mediaCore_.get() != mediaCore.get()) {
            continue;
        }
        options_.flowMode = ToHidFlowMode(nextOptions.flowMode);
        options_.renderFpsCap = nextFps;
        options_.initialBufferMs = nextOptions.initialBufferMs;
        options_.maxVideoFrames = nextOptions.maxVideoFrames;
        options_.maxQueueLatencyMs = nextOptions.maxQueueLatencyMs;
        options_.catchUpRecoveryBufferMs = nextOptions.catchUpRecoveryBufferMs;
        callback = statusChanged_;
        break;
    }

    nlohmann::json response = FlowControlState();
    response["accepted"] = true;
    response["previousMode"] = FlowModeName(previousOptions.flowMode);
    response["previousTargetRenderFps"] = previousFps;
    response["previousVideoQueueLimitFrames"] = previousEffectiveMaxVideoFrames;
    response["previousInitialBufferMs"] = previousOptions.initialBufferMs;
    response["previousMaxQueueLatencyMs"] = previousOptions.maxQueueLatencyMs;
    response["previousCatchUpRecoveryBufferMs"] = previousOptions.catchUpRecoveryBufferMs;

    LogUtf8("Embedded Axent flow policy changed previousMode=" +
        std::string(FlowModeName(previousOptions.flowMode)) +
        " mode=" + FlowModeName(nextOptions.flowMode) +
        " previousTargetRenderFps=" + std::to_string(previousFps) +
        " targetRenderFps=" + std::to_string(nextFps) +
        " configuredMaxVideoFrames=" + std::to_string(nextOptions.maxVideoFrames) +
        " initialBufferMs=" + std::to_string(nextOptions.initialBufferMs) +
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
    // Renderer/WASAPI access is deliberately outside mutex_.  A delay change
    // can reset the audio endpoint and briefly wait for its worker; holding
    // the source lock here would stop the media callback from feeding both
    // streams.  The shared MediaCore handle keeps the object alive while the
    // operation is in progress, and the epoch/object check fences a teardown
    // racing this control request.
    for (;;) {
        std::shared_ptr<MediaCore> mediaCore;
        HidAppOptions options;
        std::uint64_t sourceEpoch = 0;
        std::string sessionId;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            mediaCore = mediaCore_;
            options = options_;
            sourceEpoch = sourceEpoch_;
            sessionId = lease_.session_id;
        }

        previous = mediaCore ? mediaCore->audioDelayMs() : options.audioDelayMs;
        if (mediaCore) {
            mediaCore->setAudioDelayMs(*delayMs);
        }
        const bool muted = mediaCore ? mediaCore->isMuted() : options.startMuted;
        const auto effectiveDelay = mediaCore ? mediaCore->audioDelayMs() : *delayMs;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (sourceEpoch_ != sourceEpoch || lease_.session_id != sessionId ||
                mediaCore_.get() != mediaCore.get()) {
                continue;
            }
            options_.audioDelayMs = *delayMs;
            callback = statusChanged_;
            response = {
                {"accepted", true},
                {"enabled", options_.enableAudio},
                {"muted", muted},
                {"effectivePlayback", options_.enableAudio && !muted},
                {"audioDelayMs", effectiveDelay},
                {"previousAudioDelayMs", previous},
                {"supportsAudioDelay", true},
                {"defaultAudioDelayMs", 0},
                {"maxAudioDelayMs", kMaxAudioDelayMs},
            };
            break;
        }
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
    // Window operations can cross the renderer/UI thread.  Keep them out of
    // the source mutex for the same reason as media stats and validate the
    // stream/session epoch before publishing the response.
    for (;;) {
        std::shared_ptr<MediaCore> mediaCore;
        HidAppOptions options;
        std::uint64_t sourceEpoch = 0;
        std::string sessionId;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            mediaCore = mediaCore_;
            options = options_;
            sourceEpoch = sourceEpoch_;
            sessionId = lease_.session_id;
        }
        accepted = !requestRaise || static_cast<bool>(mediaCore);
        if (requestRaise && mediaCore) {
            mediaCore->raiseWindowOnce();
        }
        const bool hasWindow = mediaCore ? mediaCore->hasVideoWindow() : false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (sourceEpoch_ != sourceEpoch || lease_.session_id != sessionId ||
                mediaCore_.get() != mediaCore.get()) {
                continue;
            }
            response = {
                {"accepted", accepted},
                {"source", "hid"},
                {"action", requestRaise ? "raise-once" : "none"},
                {"statusCode", accepted
                    ? AxentStatusCode(axent::control::ControlStatus::success())
                    : AxentStatusCode(axent::control::ControlStatus::unavailable())},
                {"hasWindow", hasWindow},
                {"visible", hasWindow},
                {"mode", options.debugUi ? "windowed" : "fullscreen"},
                {"fullscreen", !options.debugUi && hasWindow},
                {"alwaysOnTop", false},
            };
            break;
        }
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
    std::thread statsThread;
    std::thread handoffThread;
    axent::MediaStreamSubscriptionPtr lifecycleSubscription;
    axent::VideoStreamParamsSubscriptionPtr videoParamsSubscription;
    axent::ControlOperationPtr keyFrameOperation;
    std::shared_ptr<MediaLifecycleGate> lifecycleGate;
    axent::MediaSubscriptionPtr mediaSubscription;
    std::shared_ptr<axent::MediaConsumer> mediaConsumer;
    std::shared_ptr<MediaCore> mediaCore;
    std::shared_ptr<nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime>
        unifiedPresentation;
    std::shared_ptr<HidReceiverProvider> unifiedReceiverProvider;
    std::string sessionId;
    bool stopHost = false;
    bool shouldCleanupMedia = false;
    bool alreadyStopped = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Do not query AxentHost while holding the source mutex.  The host
        // status accessor takes its own session/pump mutex, and callbacks can
        // take the locks in the opposite order during teardown.
        alreadyStopped = stopping_ && !initialized_ && !LeaseAcquired(lease_) &&
            !mediaThread_.joinable() && !statsThread_.joinable() && !mediaCore_ &&
            !unifiedPresentation_ && !unifiedReceiverProvider_ && !mediaConsumer_ &&
            !mediaSubscription_ && !mediaLifecycleSubscription_ &&
            !videoStreamParamsSubscription_;

        stopping_ = true;
        ++sourceEpoch_;
        ++handoffEpoch_;
        pendingHotplugSelectionKey_.reset();
        handoffState_ = HandoffState::Failed;
        handoffReplayInProgress_ = false;
        handoffThread = std::move(handoffThread_);
        handoffThreadFinished_ = true;
        activatingVideoStreamId_ = 0;
        handoffPendingVideo_.clear();
        handoffVideoReady_ = false;
        handoffAudioReady_ = false;
        handoffLatestVideoCursor_ = 0;
        handoffBoundaryCursor_ = 0;
        statusNotificationPending_ = false;
        pendingAutoKeyFrameRequest_.reset();
        pendingLifecycleKeyFrameRequest_.reset();
        submittingAutoKeyFrameRequest_.reset();
        keyFrameOperation = TakeInFlightKeyFrameRequestLocked();
        ++autoKeyFrameWakeGeneration_;
        pendingMediaPayloads_.clear();
        pendingMediaPayloadBytes_ = 0;
        pendingMediaPayloadDiscontinuity_ = false;
        pendingMediaPayloadBlockedOnLifecycle_ = false;
        unifiedReceiverProvider = std::move(unifiedReceiverProvider_);
        if (LeaseAcquired(lease_)) {
            if (!unifiedReceiverProvider) sessionId = lease_.session_id;
            const std::string ownerKey = leaseInventoryKey_;
            deviceInventory_.RecordEvent(
                leaseInventoryKey_, DeviceDiagnosticEvent::SessionRelease,
                "shutdown");
            deviceInventory_.ProjectLeaseState(ownerKey, {}, false, false, false, 0);
            lease_ = {};
            leaseInventoryKey_.clear();
            reconnectOwnerKey_.clear();
        } else if (!reconnectOwnerKey_.empty()) {
            deviceInventory_.ProjectLeaseState(
                reconnectOwnerKey_, {}, false, false, false, 0);
            reconnectOwnerKey_.clear();
        }
        // Publish the committed stopping/projection state before the media
        // worker is allowed past its test acquire barrier.  The test waits
        // for this acknowledgement, then explicitly releases that barrier.
        if (leaseAcquireBarrierArmedForTest_) {
            shutdownCommitReachedForTest_ = true;
            cv_.notify_all();
        }
        StopMediaLoopLocked();
        statsThreadStopRequested_ = true;
        initialized_ = false;
        callback = statusChanged_;
        mediaThread = std::move(mediaThread_);
        statsThread = std::move(statsThread_);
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

    if (alreadyStopped && !host_.running()) {
        cv_.notify_all();
        return;
    }

    if (lifecycleGate) {
        lifecycleGate->abort();
    }
    cv_.notify_all();
    // Axent cancellation joins legacy callbacks. They may need the dispatch
    // mutex to observe this invalidated epoch, so never hold it across release.
    dispatchLock.unlock();
    if (handoffThread.joinable()) {
        handoffThread.join();
    }
    // This is intentionally sampled after releasing both source and dispatch
    // locks; AxentHost::running() takes the host mutex.
    stopHost = host_.running();
    videoParamsSubscription.reset();
    if (keyFrameOperation) {
        keyFrameOperation->cancel();
    }
    StopMediaThread(statsThread);
    // MediaLoop is the only NearCast submitter of automatic control work.
    // Join it before releasing the Axent lease/host so a call_async handoff
    // cannot race session teardown.  The Axent async contract guarantees the
    // submit itself is bounded and never waits for an active client RPC.
    StopMediaThread(mediaThread);
    if (unifiedReceiverProvider) {
        unifiedReceiverProvider->Stop();
    }
    if (!sessionId.empty()) {
        host_.release_session(sessionId, "shutdown");
    }
    if (stopHost) {
        host_.stop();
    }
    lifecycleSubscription.reset();
    lifecycleGate.reset();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shouldCleanupMedia) {
            mediaSubscription = std::move(mediaSubscription_);
            mediaConsumer = std::move(mediaConsumer_);
            mediaCore = std::move(mediaCore_);
            unifiedPresentation = std::move(unifiedPresentation_);
            rendererWaitingForVideoStream_ = false;
            ResetOpenedMediaStreamsLocked();
            ResetKeyFrameRequestSessionStateLocked();
        }
        hasLastRuntimeStats_ = false;
        lastConsumedFrames_ = 0;
        lastBridgeStats_ = {};
        lastRelayStats_ = {};
        lastSubscriptionStats_ = {};
        lastTransportDiagnostics_ = {};
        lastCoreStats_ = {};
    }

    // Media subscriptions and MediaCore can join callback, renderer, or
    // audio threads during teardown.  They must not do so while mutex_ is
    // held, or a callback that needs source state can deadlock shutdown.
    mediaSubscription.reset();
    mediaConsumer.reset();
    if (mediaCore) {
        mediaCore->stop();
        mediaCore.reset();
    }
    if (unifiedPresentation) {
        unifiedPresentation->Stop();
        unifiedPresentation.reset();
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

    axent::AxentHostOptions hostOptions;
    std::string selectedBeforeRefresh;
    std::string leaseOwnerBeforeRefresh;
    std::uint64_t onlineTransitionGenerationBeforeRefresh = 0;
    bool refreshInventory = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!stopping_ && initialized_) {
            hostOptions = activeHostOptions_.has_value()
                ? *activeHostOptions_
                : (hostOptionsOverride_.has_value()
                    ? *hostOptionsOverride_
                    : HostOptionsFromAppOptions(options_));
            refreshInventory = true;
            selectedBeforeRefresh = deviceInventory_.selected_key();
            leaseOwnerBeforeRefresh = leaseInventoryKey_;
            onlineTransitionGenerationBeforeRefresh =
                deviceInventory_.online_transition_generation();
        }
    }
    std::vector<axent::DeviceSnapshot> refreshedSnapshots;
    bool authoritativeRefresh = false;
    if (refreshInventory && host_.running()) {
        refreshedSnapshots = RefreshInventorySnapshots(host_, hostOptions);
        authoritativeRefresh = host_.running();
    }
    std::shared_ptr<HidReceiverProvider> unifiedReceiverProvider;
    std::vector<HidReceiverProjectionRequest> unifiedRequests;
    StatusChangedCallback unifiedCallback;
    if (authoritativeRefresh) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!stopping_ && initialized_ && unifiedReceiverProvider_) {
                deviceInventory_.Reconcile(refreshedSnapshots);
                unifiedReceiverProvider = unifiedReceiverProvider_;
                unifiedRequests = CaptureUnifiedReceiverRequests(deviceInventory_, kClientId);
                RecordDeviceEventLocked(arrival ? "arrival" : "remove",
                                        arrival ? "device-arrival" : "device-remove");
                unifiedCallback = statusChanged_;
            }
        }
        if (unifiedReceiverProvider) {
            (void)unifiedReceiverProvider->Reconcile(unifiedRequests);
            unifiedReceiverProvider->DrainRetentionRequests();
            const auto snapshot = unifiedReceiverProvider->Snapshot();
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (unifiedReceiverProvider_ == unifiedReceiverProvider) {
                    for (const auto& entry : deviceInventory_.contexts()) {
                        const auto projection = std::find_if(
                            snapshot.projections.begin(), snapshot.projections.end(),
                            [&](const auto& candidate) {
                                return candidate.inventoryKey == entry.first;
                            });
                        deviceInventory_.ProjectLeaseState(
                            entry.first,
                            projection == snapshot.projections.end()
                                ? std::string{} : projection->axentSessionId,
                            projection != snapshot.projections.end(), false,
                            projection != snapshot.projections.end(), 0);
                    }
                    const auto selected = std::find_if(
                        snapshot.projections.begin(), snapshot.projections.end(),
                        [&](const auto& candidate) {
                            return candidate.inventoryKey == deviceInventory_.selected_key();
                        });
                    const auto active = selected != snapshot.projections.end()
                        ? selected : snapshot.projections.begin();
                    if (active != snapshot.projections.end()) {
                        lease_ = {true, active->axentSessionId, active->deviceId,
                                  kClientId, true, "", axent::ControlStatus::Ok};
                        leaseInventoryKey_ = active->inventoryKey;
                    } else {
                        lease_ = {};
                        leaseInventoryKey_.clear();
                    }
                }
            }
            cv_.notify_all();
            NotifyStatusChanged(std::move(unifiedCallback));
            return;
        }
    }
    std::optional<std::string> immediateSelection;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (authoritativeRefresh && !stopping_ && initialized_) {
            deviceInventory_.Reconcile(refreshedSnapshots);
            const auto selectedInventoryKey = deviceInventory_.selected_key();
            const auto* selectedInventory = selectedInventoryKey.empty()
                ? nullptr : deviceInventory_.Find(selectedInventoryKey);
            const bool selectedInventoryOnline = selectedInventory != nullptr &&
                selectedInventory->online && selectedInventory->eligible &&
                !selectedInventory->ambiguous;
            auto candidate = deviceInventory_.NewestEligibleOnlineKeySince(
                onlineTransitionGenerationBeforeRefresh);
            if (!selectedInventoryOnline) {
                candidate = deviceInventory_.NewestEligibleOnlineKey();
            }
            if (candidate.has_value()) {
                if (*candidate == selectedInventoryKey) {
                    // The selected endpoint came back.  Any deferred target
                    // belongs to the previous physical session and must not
                    // override the endpoint that just reappeared.
                    pendingHotplugSelectionKey_.reset();
                } else if (HidCastActiveLocked()) {
                    pendingHotplugSelectionKey_ = *candidate;
                    LogUtf8("Embedded Axent deferred hotplug selection key=" +
                        *candidate + " reason=active-cast");
                } else {
                    pendingHotplugSelectionKey_.reset();
                    immediateSelection = std::move(candidate);
                }
            }
        }
        RecordDeviceEventLocked(arrival ? "arrival" : "remove",
                                arrival ? "device-arrival" : "device-remove");
        const auto selectedKey = !leaseOwnerBeforeRefresh.empty()
            ? leaseOwnerBeforeRefresh
            : (!selectedBeforeRefresh.empty()
                ? selectedBeforeRefresh
                : deviceInventory_.selected_key());
        const auto* selected = selectedKey.empty()
            ? nullptr : deviceInventory_.Find(selectedKey);
        // Hotplug notifications identify a physical interface, not an
        // inventory endpoint.  Reconcile the authoritative snapshot first,
        // then attribute lifecycle work only to the selected context. An
        // unselected device must never tear down the active media lease.
        const bool selectedOnline = selected != nullptr && selected->online &&
            selected->eligible && !selected->ambiguous;
        const bool ownerChangedState = !leaseOwnerBeforeRefresh.empty() &&
            !selectedOnline;
        if (arrival) {
            const bool newlyPresent = !hotplugExpectedPresent_ && selectedOnline;
            hotplugExpectedPresent_ = selectedOnline;
            if (newlyPresent) {
                ++hotplugEventEpoch_;
            }
            if (selectedOnline && (newlyPresent || hotplugWaitingForArrival_ ||
                                   hotplugDisconnectRequested_)) {
                RequestHotplugReconnectLocked("device-arrival");
            }
        } else {
            const bool selectedWasPresent = hotplugExpectedPresent_;
            hotplugExpectedPresent_ = selectedOnline;
            if ((selectedWasPresent && !selectedOnline) || ownerChangedState) {
                ++hotplugEventEpoch_;
                hotplugReconnectRequested_ = false;
                hotplugReconnectReason_.clear();
                hotplugReconnectEpoch_ = 0;
                nextHotplugReconnectAttempt_ = {};
                RequestHotplugDisconnectLocked("device-remove");
            }
        }
    }
    if (immediateSelection.has_value()) {
        const auto result = SelectDeviceByInventoryKey(*immediateSelection);
        if (!result.selected) {
            LogUtf8("Embedded Axent hotplug selection rejected key=" +
                *immediateSelection + " reason=" + result.reason);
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
    const auto heartbeatTimeoutDelta =
        DeltaCounter(current.heartbeat_timeouts, previous.heartbeat_timeouts);
    if (readErrorDelta != 0) {
        RecordDeviceEventLocked("read-error", "transport-diagnostics", readErrorDelta);
    }
    if (writeErrorDelta != 0) {
        RecordDeviceEventLocked("write-error", "transport-diagnostics", writeErrorDelta);
    }
    if (droppedReportDelta != 0) {
        RecordDeviceEventLocked("report-id", "transport-diagnostics", droppedReportDelta);
    }
    if (heartbeatTimeoutDelta != 0) {
        RecordDeviceEventLocked(
            "read-timeout", "transport-diagnostics", heartbeatTimeoutDelta);
    }
    deviceInventory_.RecordTransportDiagnostics(
        leaseInventoryKey_, current, previous);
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

bool EmbeddedAxentSource::HidCastActiveLocked() const
{
    if (productStopLatch_) {
        return false;
    }
    return deliveredVideoStreamKey_.has_value() ||
        deliveredAudioStreamKey_.has_value() ||
        cachedVideoDescriptor_.has_value() ||
        cachedAudioDescriptor_.has_value() ||
        openedVideoStreamId_ != 0 ||
        openedAudioStreamId_ != 0 ||
        coordinatedVideoStreamId_ != 0;
}

bool EmbeddedAxentSource::HandleHotplugRequests()
{
    std::optional<std::string> disconnectReason;
    std::optional<std::string> reconnectReason;
    std::optional<std::string> pendingSelection;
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
        } else if (pendingHotplugSelectionKey_.has_value() &&
                   !HidCastActiveLocked()) {
            const auto* candidate = deviceInventory_.Find(
                *pendingHotplugSelectionKey_);
            if (candidate != nullptr && candidate->online && candidate->eligible &&
                !candidate->ambiguous &&
                *pendingHotplugSelectionKey_ != deviceInventory_.selected_key()) {
                pendingSelection = std::move(pendingHotplugSelectionKey_);
                pendingHotplugSelectionKey_.reset();
            } else {
                pendingHotplugSelectionKey_.reset();
            }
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

    if (pendingSelection.has_value()) {
        const auto result = SelectDeviceByInventoryKey(*pendingSelection);
        if (!result.selected) {
            LogUtf8("Embedded Axent deferred hotplug selection rejected key=" +
                *pendingSelection + " reason=" + result.reason);
        }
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
    std::thread statsThread;
    std::thread handoffThread;
    axent::MediaSubscriptionPtr subscription;
    axent::MediaStreamSubscriptionPtr lifecycleSubscription;
    axent::VideoStreamParamsSubscriptionPtr videoParamsSubscription;
    std::shared_ptr<MediaLifecycleGate> lifecycleGate;
    std::shared_ptr<axent::MediaConsumer> consumer;
    std::shared_ptr<MediaCore> mediaCore;
    std::shared_ptr<nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime>
        unifiedPresentation;
    std::shared_ptr<HidReceiverProvider> unifiedReceiverProvider;
    axent::ControlOperationPtr keyFrameOperation;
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
        unifiedReceiverProvider = std::move(unifiedReceiverProvider_);
        if (LeaseAcquired(lease_)) {
            if (!unifiedReceiverProvider) sessionId = lease_.session_id;
            const std::string ownerKey = leaseInventoryKey_;
            deviceInventory_.RecordEvent(
                leaseInventoryKey_, DeviceDiagnosticEvent::SessionRelease,
                reason);
            deviceInventory_.ProjectLeaseState(ownerKey, {}, false, true, false, 0);
            reconnectOwnerKey_ = ownerKey;
            lease_ = {};
            leaseInventoryKey_.clear();
        }
        subscription = std::move(mediaSubscription_);
        lifecycleSubscription = std::move(mediaLifecycleSubscription_);
        videoParamsSubscription = std::move(videoStreamParamsSubscription_);
        videoStreamParamsState_ = {};
        lifecycleGate = std::move(mediaLifecycleGate_);
        consumer = std::move(mediaConsumer_);
        mediaCore = std::move(mediaCore_);
        unifiedPresentation = std::move(unifiedPresentation_);
        statsThreadStopRequested_ = true;
        statsThread = std::move(statsThread_);
        // Invalidate and join a pending AirPlay→HID worker as part of the
        // physical-session boundary. Otherwise it can publish a boundary
        // into the old MediaCore while reconnect is already constructing a
        // replacement session, and its joinable handle would block the next
        // handoff forever.
        ++handoffEpoch_;
        handoffState_ = HandoffState::Failed;
        handoffReplayInProgress_ = false;
        handoffThread = std::move(handoffThread_);
        handoffThreadFinished_ = true;
        activatingVideoStreamId_ = 0;
        handoffPendingVideo_.clear();
        handoffVideoReady_ = false;
        handoffAudioReady_ = false;
        handoffLatestVideoCursor_ = 0;
        handoffBoundaryCursor_ = 0;
        rendererWaitingForVideoStream_ = false;
        productStopLatch_ = false;
        productStopLatchLogged_ = false;
        productStopReason_.clear();
        productStopVideoStreamId_ = 0;
        productStopAudioStreamId_ = 0;
        ResetOpenedMediaStreamsLocked();
        // A physical detach invalidates lifecycle descriptors as well.  Keep
        // stale descriptors from making the cleared session look active and
        // blocking the next hotplug selection.
        cachedVideoDescriptor_.reset();
        cachedAudioDescriptor_.reset();
        keyFrameOperation = TakeInFlightKeyFrameRequestLocked();
        ResetKeyFrameRequestSessionStateLocked();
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
    cv_.notify_all();
    // Cancellation waits for legacy callbacks. Release the dispatch barrier
    // after invalidating the path, before asking Axent to join those callbacks.
    dispatchLock.unlock();
    videoParamsSubscription.reset();
    if (keyFrameOperation) {
        keyFrameOperation->cancel();
    }
    StopMediaThread(statsThread);
    if (handoffThread.joinable()) {
        handoffThread.join();
    }
    if (unifiedReceiverProvider) {
        unifiedReceiverProvider->Stop();
    }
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
    if (unifiedPresentation) {
        unifiedPresentation->Stop();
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
        deviceInventory_.RecordEvent(
            deviceInventory_.selected_key(),
            DeviceDiagnosticEvent::ReconnectAttempt, reason);
    }

    LogUtf8("Embedded Axent reconnecting hotplug session reason=" + reason);
    // Hotplug recovery must not mutate host lifecycle. Host start/stop is
    // owned by startup and final Shutdown; recovery only refreshes inventory
    // and reacquires the selected context on the already-running host.
    if (!host_.running()) {
        std::lock_guard<std::mutex> lock(mutex_);
        RecordDeviceEventLocked("open-failed", "host-start:" + reason);
        deviceInventory_.RecordEvent(
            deviceInventory_.selected_key(),
            DeviceDiagnosticEvent::LeaseOpenFailure,
            "host-start:" + reason);
        LogUtf8("Embedded Axent hotplug host restart failed reason=" + reason);
        return false;
    }

    std::optional<DeviceMediaLeaseRequest> leaseRequest;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ConfigureAndRefreshInventory(
            deviceInventory_, host_, hostOptions, options);
        leaseRequest = deviceInventory_.CaptureMediaLeaseRequest(kClientId);
        if (leaseRequest.has_value()) {
            if (!reconnectOwnerKey_.empty() &&
                reconnectOwnerKey_ != leaseRequest->inventory_key) {
                const auto* previousOwner =
                    deviceInventory_.Find(reconnectOwnerKey_);
                if (previousOwner != nullptr) {
                    deviceInventory_.ProjectLeaseState(
                        reconnectOwnerKey_, previousOwner->session_id,
                        previousOwner->lease_active, false,
                        previousOwner->media_active,
                        previousOwner->media_streams);
                }
            }
            reconnectOwnerKey_ = leaseRequest->inventory_key;
            deviceInventory_.ProjectLeaseState(
                leaseRequest->inventory_key, {}, false, true, false, 0);
        }
    }
    WaitAtLeaseAcquireBarrierForTest();
    axent::SessionLease lease;
    const HRESULT acquireHr = AcquireMediaLease(host_, leaseRequest, lease);
    if (FAILED(acquireHr)) {
        std::ostringstream hrText;
        hrText << "0x" << std::hex << std::uppercase
               << static_cast<unsigned long>(static_cast<std::uint32_t>(acquireHr));
        std::lock_guard<std::mutex> lock(mutex_);
        RecordDeviceEventLocked("open-failed", "acquire:" + reason);
        deviceInventory_.RecordEvent(
            leaseRequest.has_value() ? leaseRequest->inventory_key
                                     : deviceInventory_.selected_key(),
            DeviceDiagnosticEvent::LeaseOpenFailure,
            "acquire:" + reason);
        if (leaseRequest.has_value()) {
            deviceInventory_.ProjectLeaseState(
                leaseRequest->inventory_key, {}, false, false, false, 0);
            reconnectOwnerKey_.clear();
        }
        LogUtf8("Embedded Axent hotplug acquire failed reason=" + reason +
            " hr=" + hrText.str());
        return false;
    }

    std::string failureReason;
    std::string releaseSessionId;
    StatusChangedCallback callback;
    std::shared_ptr<MediaCore> failedMediaCore;
    bool staleLease = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || !initialized_) {
            releaseSessionId = lease.session_id;
        } else if (!leaseRequest.has_value() ||
                   !deviceInventory_.IsMediaLeaseRequestCurrent(*leaseRequest)) {
            releaseSessionId = lease.session_id;
            staleLease = true;
            failureReason = "stale-inventory-selection";
            if (leaseRequest.has_value()) {
                deviceInventory_.RecordEvent(
                    leaseRequest->inventory_key,
                    DeviceDiagnosticEvent::SessionAcquire,
                    "stale-lease-acquired");
                deviceInventory_.RecordEvent(
                    leaseRequest->inventory_key,
                    DeviceDiagnosticEvent::StaleLeaseRejected,
                    failureReason);
                deviceInventory_.RecordEvent(
                    leaseRequest->inventory_key,
                    DeviceDiagnosticEvent::SessionRelease,
                    failureReason);
                deviceInventory_.ProjectLeaseState(
                    leaseRequest->inventory_key, {}, false, false, false, 0);
                reconnectOwnerKey_.clear();
            }
            hotplugWaitingForArrival_ = true;
        } else {
            lease_ = lease;
            leaseInventoryKey_ = leaseRequest->inventory_key;
            deviceInventory_.RecordEvent(
                leaseInventoryKey_, DeviceDiagnosticEvent::SessionAcquire,
                "reconnect-acquire");
            stopping_ = false;
            if (!StartMediaPathLocked(options, failureReason, failedMediaCore)) {
                releaseSessionId = lease_.session_id;
                deviceInventory_.RecordEvent(
                    leaseInventoryKey_, DeviceDiagnosticEvent::LeaseOpenFailure,
                    failureReason.empty() ? "reconnect-media-path-failed" : failureReason);
                deviceInventory_.RecordEvent(
                    leaseInventoryKey_, DeviceDiagnosticEvent::SessionRelease,
                    failureReason.empty() ? "reconnect-media-path-release" : failureReason);
                lease_ = {};
                leaseInventoryKey_.clear();
                deviceInventory_.ProjectLeaseState(
                    leaseRequest->inventory_key, {}, false, false, false, 0);
                stopping_ = false;
                hotplugWaitingForArrival_ = true;
            } else {
                RecordDeviceEventLocked("open-ok", reason);
                deviceInventory_.RecordEvent(
                    leaseInventoryKey_, DeviceDiagnosticEvent::ReconnectSuccess,
                    reason);
                reconnectOwnerKey_.clear();
                hotplugWaitingForArrival_ = false;
                hasLastRuntimeStats_ = false;
                lastConsumedFrames_ = consumedFrames_;
                lastBridgeStats_ = {};
                lastRelayStats_ = {};
                lastSubscriptionStats_ = {};
                lastTransportDiagnostics_ = {};
                lastCoreStats_ = {};
                overlayRates_ = {};
                StartStatsThreadLocked();
                callback = statusChanged_;
            }
        }
    }

    if (!releaseSessionId.empty()) {
        if (failedMediaCore) {
            failedMediaCore->stop();
            failedMediaCore.reset();
        }
        host_.release_session(releaseSessionId, failureReason.empty() ? reason : failureReason);
        std::lock_guard<std::mutex> lock(mutex_);
        if (!staleLease) {
            RecordDeviceEventLocked("open-failed", failureReason.empty() ? "start-path:" + reason : failureReason);
            LogUtf8("Embedded Axent hotplug media path failed reason=" +
                (failureReason.empty() ? reason : failureReason));
        } else {
            LogUtf8("Embedded Axent rejected stale hotplug lease inventoryKey=" +
                (leaseRequest.has_value() ? leaseRequest->inventory_key : std::string{}));
        }
        return false;
    }

    LogUtf8("Embedded Axent hotplug session reconnect completed reason=" + reason +
        "; waiting for media stream frames");
    NotifyStatusChanged(std::move(callback));
    return true;
}

nlohmann::json EmbeddedAxentSource::FlowControlStateSnapshotLocked(
    const AxentMediaBridgeStats& bridgeStats,
    const axent::MediaRelayStats& relayStats,
    const axent::MediaDeliveryStats& subscriptionStats,
    const axent::TransportDiagnostics& transport,
    const MediaCoreStats& coreStats,
    const MediaCoreOptions& coreOptions,
    std::uint32_t targetRenderFps,
    std::uint32_t effectiveVideoQueueLimit) const
{
    const auto deviceHealth = DeviceHealthLocked();
    const auto now = std::chrono::steady_clock::now();
    const std::uint64_t hidReadErrors = std::max(deviceHealth.readErrors, transport.read_errors);
    const std::uint64_t hidWriteErrors = std::max(deviceHealth.writeErrors, transport.write_errors);
    const std::uint64_t hidDroppedReportIds = std::max(deviceHealth.droppedReportIds, transport.dropped_reports);
    const char* deliveryMode = mediaSubscription_ ? "push" : (mediaConsumer_ ? "relay" : "off");
    const char* subscriptionDispatch =
        SubscriptionDispatchName(options_.mediaDeliveryMode, mediaSubscription_ != nullptr);
    const auto droppedFrames = coreStats.videoQueueDropped + coreStats.videoLateDropped;
    const bool hasMediaSourceEvent = transport.last_media_source_event_id != 0 ||
        !transport.last_media_source_event_name.empty();
    const char* configuredVideoCodec = options_.videoCodec == HidVideoCodecPreference::H264
        ? "h264" : "h265";
    const char* negotiatedVideoCodec = cachedVideoDescriptor_.has_value()
        ? AxentMediaCodecName(cachedVideoDescriptor_->codec) : "";
    const auto requestedVideoCodec = transport.requested_video_codec.empty()
        ? std::string(configuredVideoCodec) : transport.requested_video_codec;
    nlohmann::json runtimeVideoCodecs = nlohmann::json::array();
    if (activeHostOptions_.has_value()) {
        for (const auto codec : activeHostOptions_->axtp.video_codec_preferences) {
            const auto* name = AxentMediaCodecName(codec);
            if (*name != '\0') runtimeVideoCodecs.push_back(name);
        }
    }
    const auto timingJson = [](const MediaTimingPercentiles& timing) {
        return nlohmann::json{
            {"samples", timing.samples},
            {"p50", timing.p50},
            {"p95", timing.p95},
            {"p99", timing.p99},
        };
    };
    const auto unifiedSnapshot = unifiedPresentation_
        ? std::optional(unifiedPresentation_->Snapshot())
        : std::nullopt;
    return {
        {"supported", true},
        {"source", "hid"},
        {"provider", kProviderName},
        {"presentationExecutionProfile",
         nearcast::media::gstreamer::presentation::PresentationExecutionProfileName(
             presentationExecutionProfile_)},
        {"presentationOwner", !startMediaCore_
             ? "disabled-for-test"
             : (unifiedPresentation_ ? "unified-presentation" : "legacy-media-core")},
        {"presentationSessionCount", unifiedSnapshot
             ? nlohmann::json(unifiedSnapshot->sessionCount)
             : nlohmann::json(0)},
        {"presentedSessionId", unifiedSnapshot && unifiedSnapshot->presentedSession
             ? nlohmann::json(unifiedSnapshot->presentedSession->id)
             : nlohmann::json(nullptr)},
        {"presentedSessionGeneration", unifiedSnapshot && unifiedSnapshot->presentedSession
             ? nlohmann::json(unifiedSnapshot->presentedSession->generation)
             : nlohmann::json(nullptr)},
        {"sourceVideo", VideoStreamParamsStateJson(videoStreamParamsState_)},
        {"mode", FlowModeName(coreOptions.flowMode)},
        {"mediaLease", LeaseAcquired(lease_)},
        {"configuredDeliveryMode", MediaDeliveryModeName(options_.mediaDeliveryMode)},
        {"deliveryMode", deliveryMode},
        {"subscriptionDispatch", subscriptionDispatch},
        {"configuredRenderBackend", coreStats.configuredRenderBackend},
        {"configuredVideoCodec", configuredVideoCodec},
        {"requestedVideoCodec", requestedVideoCodec},
        {"negotiatedVideoCodec", *negotiatedVideoCodec == '\0'
            ? nlohmann::json(nullptr) : nlohmann::json(negotiatedVideoCodec)},
        {"deviceVideoCodecs", transport.device_video_codecs},
        {"runtimeVideoCodecs", std::move(runtimeVideoCodecs)},
        {"videoOpenRequestCodec", transport.video_open_request_codec.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(transport.video_open_request_codec)},
        {"videoDecodeCodec", transport.video_decode_codec.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(transport.video_decode_codec)},
        {"videoCodecDecodeBypassed", transport.video_codec_decode_bypassed},
        {"videoCodecCapabilitiesBypassed", transport.video_codec_capabilities_bypassed},
        {"videoCapabilitiesLastStatus", transport.video_capabilities_last_status.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(transport.video_capabilities_last_status)},
        {"videoCapabilitiesLastError", transport.video_capabilities_last_error.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(transport.video_capabilities_last_error)},
        {"videoOpenStreamAttempts", transport.video_open_stream_attempts},
        {"videoOpenLastStatus", transport.video_open_last_status.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(transport.video_open_last_status)},
        {"videoOpenLastError", transport.video_open_last_error.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(transport.video_open_last_error)},
        {"videoOpenLastRequest", transport.video_open_last_request.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(transport.video_open_last_request)},
        {"videoCodecFallbackReason", transport.video_codec_fallback_reason.empty()
            ? nlohmann::json(nullptr)
            : nlohmann::json(transport.video_codec_fallback_reason)},
        {"effectiveRenderBackend", coreStats.effectiveRenderBackend},
        {"fallbackReason", coreStats.fallbackReason.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(coreStats.fallbackReason)},
        {"fallbackCount", coreStats.fallbackCount},
        {"fallbackEpoch", coreStats.fallbackEpoch},
        {"pipelineState", coreStats.pipelineState.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(coreStats.pipelineState)},
        {"videoPipelineState", coreStats.videoPipelineState.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(coreStats.videoPipelineState)},
        {"effectiveVideoCodec", coreStats.videoCodec.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(coreStats.videoCodec)},
        {"videoParser", coreStats.effectiveRenderBackend == "gstreamer-d3d11" &&
                coreStats.videoCodec == "h265"
            ? nlohmann::json("h265parse")
            : coreStats.effectiveRenderBackend == "gstreamer-d3d11" &&
                    coreStats.videoCodec == "h264"
                ? nlohmann::json("h264parse") : nlohmann::json(nullptr)},
        {"videoDecoder", coreStats.effectiveRenderBackend == "gstreamer-d3d11" &&
                coreStats.videoCodec == "h265"
            ? nlohmann::json("d3d11h265dec")
            : coreStats.effectiveRenderBackend == "gstreamer-d3d11" &&
                    coreStats.videoCodec == "h264"
                ? nlohmann::json("d3d11h264dec") : nlohmann::json(nullptr)},
        {"audioPipelineState", coreStats.audioPipelineState.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(coreStats.audioPipelineState)},
        // Product handoffEpoch and the Gst branch fence are different
        // domains. Keep the backend values explicitly prefixed so a stale
        // callback can be correlated without overwriting product state.
        {"backendSessionSerial", coreStats.backendSessionSerial},
        {"backendHandoffEpoch", coreStats.backendHandoffEpoch},
        {"gstreamerPlayoutDelayMs", coreStats.gstreamerPlayoutDelayMs},
        {"pipelineCaps", coreStats.pipelineCaps.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(coreStats.pipelineCaps)},
        {"pipelineMemoryType", coreStats.pipelineMemoryType.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(coreStats.pipelineMemoryType)},
        {"pipelineGpuAdapter", coreStats.pipelineGpuAdapter.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(coreStats.pipelineGpuAdapter)},
        {"pipelineGpuAdapterLuid", coreStats.pipelineGpuAdapterLuid},
        {"gpuMemoryBudgetBytes", coreStats.gpuMemoryBudgetBytes},
        {"gpuMemoryUsageBytes", coreStats.gpuMemoryUsageBytes},
        {"deviceRemovedReason", coreStats.deviceRemovedReason.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(coreStats.deviceRemovedReason)},
        {"gstreamerVersion", coreStats.gstreamerVersion.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(coreStats.gstreamerVersion)},
        {"appsrcBackpressure", coreStats.appsrcBackpressure},
        {"submitted", coreStats.backendSubmitted},
        {"decoded", coreStats.backendDecoded},
        {"rendered", coreStats.rendered},
        {"dropped", coreStats.dropped},
        {"backendDropped", coreStats.dropped},
        {"videoInput", coreStats.backendVideoInput},
        {"videoSubmitted", coreStats.backendVideoSubmitted},
        {"videoDecoded", coreStats.backendVideoDecoded},
        {"videoSink", coreStats.backendVideoSink},
        {"videoCorrelatedPresented", coreStats.backendVideoCorrelatedPresented},
        {"videoPresentSignals", coreStats.backendVideoPresented},
        {"videoSinkRendered", coreStats.backendVideoSinkRendered},
        {"videoSinkDropped", coreStats.backendVideoSinkDropped},
        {"videoCorrelationDropped", coreStats.backendVideoCorrelationDropped},
        {"videoInputKeyframes", coreStats.backendVideoInputKeyframes},
        {"videoSubmittedKeyframes", coreStats.backendVideoSubmittedKeyframes},
        {"videoDecodedKeyframes", coreStats.backendVideoDecodedKeyframes},
        {"videoSinkKeyframes", coreStats.backendVideoSinkKeyframes},
        {"videoPresentedKeyframes", coreStats.backendVideoPresentedKeyframes},
        {"videoTimestampClamps", coreStats.backendVideoTimestampClamps},
        {"videoUnsafeDiscontinuities", coreStats.backendVideoUnsafeDiscontinuities},
        {"qos", coreStats.qos},
        {"backendQueuedBuffers", coreStats.backendQueuedBuffers},
        {"backendQueuedBytes", coreStats.backendQueuedBytes},
        {"videoAppsrcLevelBuffers", coreStats.videoAppsrcLevelBuffers},
        {"videoAppsrcLevelBytes", coreStats.videoAppsrcLevelBytes},
        {"audioAppsrcLevelBuffers", coreStats.audioAppsrcLevelBuffers},
        {"audioAppsrcLevelBytes", coreStats.audioAppsrcLevelBytes},
        {"audioAppsrcQueueMs", coreStats.audioAppsrcQueueMs},
        {"audioInput", coreStats.backendAudioInput},
        {"audioSubmitted", coreStats.backendAudioSubmitted},
        {"audioDecoded", coreStats.backendAudioDecoded},
        {"audioSink", coreStats.backendAudioSink},
        {"audioInputFps", coreStats.backendAudioRatesValid
            ? nlohmann::json(coreStats.audioInputFps) : nlohmann::json(nullptr)},
        {"audioSubmitFps", coreStats.backendAudioRatesValid
            ? nlohmann::json(coreStats.audioSubmitFps) : nlohmann::json(nullptr)},
        {"audioDecodeFps", coreStats.backendAudioRatesValid
            ? nlohmann::json(coreStats.audioDecodeFps) : nlohmann::json(nullptr)},
        {"audioSinkFps", coreStats.backendAudioRatesValid
            ? nlohmann::json(coreStats.audioSinkFps) : nlohmann::json(nullptr)},
        {"audioBackpressure", coreStats.audioBackpressure},
        {"audioQueueLevelBuffers", coreStats.audioQueueLevelBuffers},
        {"audioQueueLevelBytes", coreStats.audioQueueLevelBytes},
        {"audioQueueLevelTimeNs", coreStats.audioQueueLevelTimeNs},
        {"audioGstQueueMs", coreStats.audioGstQueueMs},
        {"audioSinkRendered", coreStats.audioSinkRendered},
        {"audioSinkDropped", coreStats.audioSinkDropped},
        {"audioSinkStatsValid", coreStats.audioSinkStatsValid},
        {"audioPtsMonotonicClamps", coreStats.audioPtsMonotonicClamps},
        {"audioRecoveryAction", coreStats.audioRecoveryAction},
        {"audioSegmentId", coreStats.audioSegmentId},
        {"audioSegmentFirstCursorUs", coreStats.audioSegmentFirstCursorUs},
        {"audioSegmentFirstSamples", coreStats.audioSegmentFirstSamples},
        {"audioDeviceTimestampJumps", coreStats.audioDeviceTimestampJumps},
        {"audioTimelineReanchors", coreStats.audioTimelineReanchors},
        {"audioDevicePhaseErrorNs", coreStats.audioDevicePhaseErrorNs},
        {"audioClockState", coreStats.audioClockState},
        {"audioGapReason", coreStats.audioGapReason},
        {"audioPhaseErrorMs", coreStats.audioPhaseErrorMs},
        {"audioSourcePhaseDebtMs", coreStats.audioSourcePhaseDebtMs},
        {"audioPlayoutQueueMs", coreStats.audioPlayoutQueueMs},
        {"audioSinkStallMs", coreStats.audioSinkStallMs},
        {"audioRateEstimatePpm", coreStats.audioRateEstimatePpm},
        {"audioRateCorrectionPpm", coreStats.audioRateCorrectionPpm},
        {"audioRephaseCount", coreStats.audioRephaseCount},
        {"audioCatchupCount", coreStats.audioCatchupCount},
        {"audioCatchupDroppedAu", coreStats.audioCatchupDroppedAu},
        {"audioLastPacketAgeMs", coreStats.audioLastPacketAgeMs},
        {"audioFeederQueueMs", coreStats.audioFeederQueueMs},
        {"lastBackendAudioPtsNs", coreStats.lastBackendAudioPtsNs},
        {"lastBackendAudioSinkPtsNs", coreStats.lastBackendAudioSinkPtsNs},
        {"pendingTimestampDepth", coreStats.pendingTimestampDepth},
        {"presentReadyDepth", coreStats.presentReadyDepth},
        {"lastBackendVideoSourceTimestampUs", coreStats.lastBackendVideoSourceTimestampUs},
        {"lastBackendVideoPtsNs", coreStats.lastBackendVideoPtsNs},
        {"lastBackendVideoDurationNs", coreStats.lastBackendVideoDurationNs},
        {"lastBackendSinkPtsNs", coreStats.lastBackendSinkPtsNs},
        {"lastBackendPresentedPtsNs", coreStats.lastBackendPresentedPtsNs},
        {"lastPresentedVideoMediaUs", coreStats.hasPresentedVideoMedia
            ? nlohmann::json(coreStats.lastPresentedVideoMediaUs) : nlohmann::json(nullptr)},
        {"pipelineRunningTimeNs", coreStats.pipelineRunningTimeNs},
        {"videoPtsAheadNs", coreStats.videoPtsAheadNs},
        {"sinkPtsAheadNs", coreStats.sinkPtsAheadNs},
        {"sourceToSubmitMs", coreStats.sourceToSubmitMs},
        {"submitToDecodeMs", coreStats.submitToDecodeMs},
        {"decodeToPresentMs", coreStats.decodeToPresentMs},
        {"rendererWaitingForVideoStream", rendererWaitingForVideoStream_},
        {"productStopLatched", productStopLatch_},
        {"productStopReason", productStopLatch_ ? nlohmann::json(productStopReason_) : nlohmann::json(nullptr)},
        {"productStopVideoStreamId", productStopVideoStreamId_},
        {"productStopAudioStreamId", productStopAudioStreamId_},
        {"dropMode", DropModeName(mediaSubscription_ != nullptr, mediaConsumer_ != nullptr, options_.mediaDeliveryMode)},
        {"openedVideoStreamId", openedVideoStreamId_},
        {"openedAudioStreamId", openedAudioStreamId_},
        {"targetRenderFps", targetRenderFps},
        {"inputFps", coreStats.backendVideoRatesValid
            ? nlohmann::json(coreStats.inputFps) : nlohmann::json(nullptr)},
        {"submitFps", coreStats.backendVideoRatesValid
            ? nlohmann::json(coreStats.submitFps) : nlohmann::json(nullptr)},
        {"decodeFps", coreStats.backendVideoRatesValid
            ? nlohmann::json(coreStats.decodeFps) : nlohmann::json(nullptr)},
        {"sinkFps", coreStats.backendVideoRatesValid
            ? nlohmann::json(coreStats.sinkFps) : nlohmann::json(nullptr)},
        {"correlatedRenderFps", coreStats.backendVideoRatesValid
            ? nlohmann::json(coreStats.correlatedRenderFps) : nlohmann::json(nullptr)},
        {"renderFps", coreStats.backendVideoRatesValid
            ? nlohmann::json(coreStats.renderFps) : nlohmann::json(nullptr)},
        {"overlayEnabled", options_.enableOverlay},
        {"videoQueueFrames", coreStats.currentVideoQueueFrames},
        {"videoQueueBytes", coreStats.currentVideoQueueBytes},
        {"videoQueueDepth", coreStats.maxVideoQueueFrames},
        {"videoQueueLimitFrames", effectiveVideoQueueLimit},
        {"maxObservedVideoQueueFrames", coreStats.maxVideoQueueFrames},
        {"initialBufferMs", coreOptions.initialBufferMs},
        {"maxQueueLatencyMs", coreOptions.maxQueueLatencyMs},
        {"catchUpRecoveryBufferMs", coreOptions.catchUpRecoveryBufferMs},
        {"queueLatencyMs", coreStats.queueLatencyMs},
        {"frontQueueAgeMs", coreStats.frontQueueAgeMs},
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
        {"videoRecoveryState", videoRecoveryStateName(coreStats.recoveryState)},
        {"lastRecoveryReason", coreStats.lastRecoveryReason.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(coreStats.lastRecoveryReason)},
        {"videoSequenceGaps", coreStats.videoSequenceGaps},
        {"videoSequenceDrops", coreStats.videoSequenceDrops},
        {"explicitDiscontinuities", coreStats.explicitDiscontinuities},
        {"videoTimestampDiscontinuities", coreStats.videoTimestampDiscontinuities},
        {"eofCompletedFrames", coreStats.eofCompletedFrames},
        {"recoveryRequests", coreStats.recoveryRequests},
        {"decoderFlushRecoveries", coreStats.decoderFlushRecoveries},
        {"decoderRecreateFallbacks", coreStats.decoderRecreateFallbacks},
        {"decodedQueueDepth", coreStats.decodedQueueDepth},
        {"decodedQueueCapacity", coreStats.decodedQueueCapacity},
        {"decodedFramesDropped", coreStats.decodedFramesDropped},
        {"presentBusyDrops", coreStats.presentBusyDrops},
        {"codecApiLowLatencyEnabled", coreStats.codecApiLowLatencyEnabled},
        {"mfLowLatencyEnabled", coreStats.mfLowLatencyEnabled},
        {"auAssemblyMs", timingJson(coreStats.auAssemblyMs)},
        {"queueLatencyWindowMs", timingJson(coreStats.queueLatencyWindowMs)},
        {"decodeMs", timingJson(coreStats.decodeMs)},
        {"presentCallMs", timingJson(coreStats.presentCallMs)},
        {"presentIntervalMs", timingJson(coreStats.presentIntervalMs)},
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
        {"autoKeyFrameRequestPending", pendingAutoKeyFrameRequest_.has_value()},
        {"autoKeyFrameRequestInFlight", inFlightAutoKeyFrameRequest_.has_value()},
        {"autoKeyFrameRequestTimeouts", autoKeyFrameRequestTimeouts_},
        {"autoKeyFrameRequestCancellations", autoKeyFrameRequestCancellations_},
        {"autoKeyFrameRequestDeduplicated", autoKeyFrameRequestDeduplicated_},
        {"autoKeyFrameRequestExpired", autoKeyFrameRequestExpired_},
        {"autoKeyFrameUnsupported", autoKeyFrameUnsupported_},
        {"autoKeyFrameCatchUpPending", autoKeyFrameCatchUpPending_},
        {"callbackMediaQueueFrames", pendingMediaPayloads_.size()},
        {"callbackMediaQueueBytes", pendingMediaPayloadBytes_},
        {"callbackMediaQueueHighWaterFrames", pendingMediaPayloadHighWaterFrames_},
        {"callbackMediaQueueHighWaterBytes", pendingMediaPayloadHighWaterBytes_},
        {"callbackMediaQueueDrops", pendingMediaPayloadDrops_},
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
        {"audioIngressFrames", coreStats.currentAudioIngressFrames},
        {"audioIngressBytes", coreStats.currentAudioIngressBytes},
        {"audioCoreQueueMs", coreStats.audioCoreQueueMs},
        {"audioIngressMaxFrames", coreStats.maxAudioIngressFrames},
        {"audioIngressMaxBytes", coreStats.maxAudioIngressBytes},
        {"audioIngressDrops", coreStats.audioIngressDrops},
        {"audioIngressDroppedBytes", coreStats.audioIngressDroppedBytes},
        {"audioTimelineResets", coreStats.audioTimelineResets},
        {"audioSequenceDrops", coreStats.audioSequenceDrops},
        {"audioSequenceGaps", coreStats.audioSequenceGaps},
        {"audioCursorDiscontinuities", coreStats.audioCursorDiscontinuities},
        {"lastAudioDiscontinuityReason", coreStats.lastAudioDiscontinuityReason.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(coreStats.lastAudioDiscontinuityReason)},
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
        {"inputAvDeltaUs", coreStats.hasInputAvDelta ? nlohmann::json(coreStats.inputAvDeltaUs) : nlohmann::json(nullptr)},
        {"mediaAvDeltaUs", coreStats.hasMediaAvDelta ? nlohmann::json(coreStats.mediaAvDeltaUs) : nlohmann::json(nullptr)},
        {"playoutAvDeltaUs", coreStats.hasPlayoutAvDelta ? nlohmann::json(coreStats.playoutAvDeltaUs) : nlohmann::json(nullptr)},
        {"audioBufferedMs", coreStats.hasAudioBuffered ? nlohmann::json(coreStats.audioBufferedMs) : nlohmann::json(nullptr)},
        {"audioSinkBufferTimeUs", coreStats.audioSinkStatsValid ? nlohmann::json(coreStats.audioSinkBufferTimeUs) : nlohmann::json(nullptr)},
        {"audioSinkLatencyTimeUs", coreStats.audioSinkStatsValid ? nlohmann::json(coreStats.audioSinkLatencyTimeUs) : nlohmann::json(nullptr)},
        {"audioClockDriftPpm", coreStats.audioClockStatsValid ? nlohmann::json(coreStats.audioClockDriftPpm) : nlohmann::json(nullptr)},
        {"audioClockStatsValid", coreStats.audioClockStatsValid},
        {"audioPlaybackClockValid", coreStats.audioPlaybackClockValid},
        {"audioMasterFallback", coreStats.audioMasterFallback},
        {"audioPlaybackMediaUs", coreStats.audioPlaybackClockValid ? nlohmann::json(coreStats.audioPlaybackMediaUs) : nlohmann::json(nullptr)},
        {"lastAudioMediaUs", coreStats.lastAudioMediaUs},
        {"lastVideoMediaUs", coreStats.lastVideoMediaUs},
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
        {"mediaLifecycleCodecMismatchDrops", mediaLifecycleCodecMismatchDrops_},
        {"videoCodecMismatchDrops", mediaLifecycleCodecMismatchDrops_},
        {"mediaLifecycleVideoOpened", mediaLifecycleVideoOpened_},
        {"mediaLifecycleAudioOpened", mediaLifecycleAudioOpened_},
        {"mediaLifecycleVideoClosed", mediaLifecycleVideoClosed_},
        {"mediaLifecycleAudioClosed", mediaLifecycleAudioClosed_},
        {"mediaLifecycleAwaitingVideoKeyFrame", videoResumeStreamKey_.has_value()},
        {"handoffEpoch", handoffEpoch_},
        {"handoffState", HandoffStateName(handoffState_)},
        {"handoffWaitMs", handoffWaitMs_},
        {"handoffDroppedAudioAu", handoffDroppedAudioAu_},
        {"handoffDroppedVideoAu", handoffDroppedVideoAu_},
        {"handoffResetVideoEpoch", handoffResetVideoEpoch_},
        {"handoffResetAudioEpoch", handoffResetAudioEpoch_},
        {"handoffFirstVideoCursor", handoffFirstVideoCursor_ == 0
            ? nlohmann::json(nullptr) : nlohmann::json(handoffFirstVideoCursor_)},
        {"handoffFirstAudioCursor", handoffFirstAudioCursor_ == 0
            ? nlohmann::json(nullptr) : nlohmann::json(handoffFirstAudioCursor_)},
        {"handoffLatestVideoCursor", handoffLatestVideoCursor_ == 0
            ? nlohmann::json(nullptr) : nlohmann::json(handoffLatestVideoCursor_)},
        {"handoffBoundaryCursor", handoffBoundaryCursor_ == 0
            ? nlohmann::json(nullptr) : nlohmann::json(handoffBoundaryCursor_)},
        {"mediaDispatchLockWaitMs",
            mediaDispatchLockWaitMs_.load(std::memory_order_relaxed)},
        {"mediaDispatchLockMaxWaitMs",
            mediaDispatchLockMaxWaitMs_.load(std::memory_order_relaxed)},
        {"handoffVideoReady", handoffVideoReady_},
        {"handoffAudioReady", handoffAudioReady_},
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
        {"transportReadBytes", transport.read_bytes},
        {"transportWriteBytes", transport.write_bytes},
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
        {"sessionProbeMode", axent::session_probe_mode_name(transport.effective_probe_mode)},
        {"sessionProbeRequestedMode", axent::session_probe_mode_name(transport.requested_probe_mode)},
        {"sessionProbeNegotiatedIntervalMs", transport.negotiated_heartbeat_interval_ms},
        {"heartbeatAttempts", transport.heartbeat_attempts},
        {"heartbeatAcks", transport.heartbeat_acks},
        {"heartbeatTimeouts", transport.heartbeat_timeouts},
        {"legacyProbeAttempts", transport.legacy_probe_attempts},
        {"legacyProbeSuccesses", transport.legacy_probe_successes},
        {"legacyProbeFallbacks", transport.legacy_fallbacks},
        {"legacyProbeFallbackReason", transport.legacy_fallback_reason.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(transport.legacy_fallback_reason)},
        {"videoConfigureAttempts", transport.video_retry.configure_attempts},
        {"videoConfigureLastError", transport.video_retry.last_error.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(transport.video_retry.last_error)},
        {"videoConfigureNextRetryMs", transport.video_retry.next_retry_in_ms},
        {"audioConfigureAttempts", transport.audio_retry.configure_attempts},
        {"audioConfigureLastError", transport.audio_retry.last_error.empty()
            ? nlohmann::json(nullptr) : nlohmann::json(transport.audio_retry.last_error)},
        {"audioConfigureNextRetryMs", transport.audio_retry.next_retry_in_ms},
    };
}

void EmbeddedAxentSource::StartStatsThreadLocked()
{
    if (statsThread_.joinable()) {
        return;
    }
    statsThreadStopRequested_ = false;
    statsThread_ = std::thread(&EmbeddedAxentSource::StatsLoop, this);
}

void EmbeddedAxentSource::StatsLoop()
{
    // Runtime/renderer diagnostics are deliberately collected away from the
    // media-drain worker. A transport snapshot may wait for the Axent pump
    // mutex and a renderer/WASAPI snapshot may briefly wait for its worker;
    // neither wait is allowed to turn into an ingress pause.
    auto next = std::chrono::steady_clock::now();
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (statsThreadStopRequested_) {
                return;
            }
            if (cv_.wait_until(lock, next, [this]() {
                    return statsThreadStopRequested_;
                })) {
                return;
            }
        }

        const auto now = std::chrono::steady_clock::now();
        LogRuntimeStats(now);
        // Schedule from completion rather than trying to catch up after a
        // slow diagnostic call. This avoids a tight retry loop competing with
        // media when one subsystem is temporarily slow.
        next = std::chrono::steady_clock::now() + kStatsTickInterval;
    }
}

void EmbeddedAxentSource::MediaLoop()
{
    const bool hotplugRegistered = CreateHotplugWindow();
    auto nextDeviceProbe = std::chrono::steady_clock::now();
    for (;;) {
        if (hotplugRegistered) {
            PumpHotplugMessages();
        }
        if (HandlePrivacyStopRequest()) {
            std::this_thread::sleep_for(kMediaPollDelay);
            continue;
        }
        HandlePendingMediaLifecycleActions();
        std::shared_ptr<HidReceiverProvider> unifiedReceiverProvider;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            unifiedReceiverProvider = unifiedReceiverProvider_;
        }
        if (unifiedReceiverProvider) {
            unifiedReceiverProvider->DrainRetentionRequests();
            const auto providerSnapshot = unifiedReceiverProvider->Snapshot();
            std::lock_guard<std::mutex> lock(mutex_);
            if (unifiedReceiverProvider_ == unifiedReceiverProvider) {
                for (const auto& entry : deviceInventory_.contexts()) {
                    const auto projection = std::find_if(
                        providerSnapshot.projections.begin(),
                        providerSnapshot.projections.end(), [&](const auto& candidate) {
                            return candidate.inventoryKey == entry.first;
                        });
                    deviceInventory_.ProjectLeaseState(
                        entry.first,
                        projection == providerSnapshot.projections.end()
                            ? std::string{} : projection->axentSessionId,
                        projection != providerSnapshot.projections.end(), false,
                        projection != providerSnapshot.projections.end(), 0);
                }
                const auto current = std::find_if(
                    providerSnapshot.projections.begin(),
                    providerSnapshot.projections.end(), [&](const auto& projection) {
                        return projection.axentSessionId == lease_.session_id;
                    });
                if (current == providerSnapshot.projections.end()) {
                    const auto selected = std::find_if(
                        providerSnapshot.projections.begin(),
                        providerSnapshot.projections.end(), [&](const auto& projection) {
                            return projection.inventoryKey == deviceInventory_.selected_key();
                        });
                    const auto active = selected != providerSnapshot.projections.end()
                        ? selected : providerSnapshot.projections.begin();
                    if (active == providerSnapshot.projections.end()) {
                        lease_ = {};
                        leaseInventoryKey_.clear();
                    } else {
                        lease_ = {true, active->axentSessionId, active->deviceId,
                                  kClientId, true, "", axent::ControlStatus::Ok};
                        leaseInventoryKey_ = active->inventoryKey;
                    }
                }
            }
        }
        WaitAtMediaPayloadDrainBarrierForTest();
        DrainPendingMediaPayloads();
        DrainPendingStatusNotification();
        PumpAutoKeyFrameRequest();
        const bool handledHotplug = HandleHotplugRequests();
        if (handledHotplug) {
            std::this_thread::sleep_for(kMediaPollDelay);
            continue;
        }

        // A device can be inserted between process startup and hotplug
        // window registration, or Windows can coalesce the interface arrival
        // notification while the USB stack is still enumerating.  Poll only
        // while the source is idle without a lease; the normal media path is
        // event-driven and never pays this discovery cost.
        bool probeForDevice = false;
        axent::AxentHostOptions probeHostOptions;
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            probeForDevice = hotplugWaitingForArrival_ &&
                !hotplugReconnectRequested_ &&
                !hotplugDisconnectRequested_ &&
                !LeaseAcquired(lease_) && now >= nextDeviceProbe;
            if (probeForDevice) {
                probeHostOptions = activeHostOptions_.has_value()
                    ? *activeHostOptions_
                    : (hostOptionsOverride_.has_value()
                        ? *hostOptionsOverride_
                        : HostOptionsFromAppOptions(options_));
            }
        }
        if (probeForDevice) {
            nextDeviceProbe = now + kStatsTickInterval;
            const auto devices = RefreshInventorySnapshots(host_, probeHostOptions);
            bool selectedOnline = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!stopping_ && initialized_) {
                    deviceInventory_.Reconcile(devices);
                    const auto selectedKey = deviceInventory_.selected_key();
                    const auto* selected = selectedKey.empty()
                        ? nullptr : deviceInventory_.Find(selectedKey);
                    selectedOnline = selected != nullptr && selected->online &&
                        selected->eligible && !selected->ambiguous;
                }
                if (selectedOnline && hotplugWaitingForArrival_ &&
                    !LeaseAcquired(lease_) && !hotplugReconnectRequested_) {
                    hotplugExpectedPresent_ = true;
                    ++hotplugEventEpoch_;
                    RequestHotplugReconnectLocked("device-probe");
                    LogUtf8("Embedded Axent HID device found by idle probe; reconnect scheduled");
                }
            }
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
            if (stopping_ || (!mediaConsumer_ && !mediaSubscription_ &&
                              !unifiedReceiverProvider_ && !hotplugWaiting)) {
                break;
            }
            subscriptionActive = unifiedReceiverProvider_ != nullptr ||
                mediaSubscription_ != nullptr;
            consumer = mediaConsumer_.get();
        }

        if (subscriptionActive) {
            std::unique_lock<std::mutex> lock(mutex_);
            const auto waitFor =
                (pendingLifecycleKeyFrameRequest_.has_value() ||
                 pendingAutoKeyFrameRequest_.has_value() ||
                 submittingAutoKeyFrameRequest_.has_value() ||
                 inFlightAutoKeyFrameRequest_.has_value())
                ? kAutoKeyFramePollDelay
                : kSubscriptionPollDelay;
            const auto keyFrameWakeGeneration = autoKeyFrameWakeGeneration_;
            cv_.wait_for(lock, waitFor, [this, keyFrameWakeGeneration]() {
                return stopping_ ||
                    (!pendingMediaPayloads_.empty() &&
                     !pendingMediaPayloadBlockedOnLifecycle_) ||
                    (mediaLifecycleGate_ && mediaLifecycleGate_->has_ready_actions()) ||
                    (mediaPayloadDrainBarrierArmedForTest_ &&
                     !mediaPayloadDrainBarrierReachedForTest_) ||
                    autoKeyFrameWakeGeneration_ != keyFrameWakeGeneration;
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
            std::this_thread::sleep_for(kMediaPollDelay);
            continue;
        }

        // Relay delivery and lifecycle action handling share this worker, so
        // reconcile an Opened/Closed that raced the read before classifying
        // the frame. Push delivery performs the equivalent owner reconciliation
        // after detaching its callback-staged batch below.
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
        }
        cv_.notify_all();
    }

    DestroyHotplugWindow();
    cv_.notify_all();
}

void EmbeddedAxentSource::StopMediaLoopLocked()
{
    stopping_ = true;
    privacyStopRequested_ = false;
    privacyStopReason_.clear();
    mediaPayloadDrainBarrierReleasedForTest_ = true;
    cv_.notify_all();
}

bool EmbeddedAxentSource::StartMediaPathLocked(
    const HidAppOptions& options,
    std::string& failureReason,
    std::shared_ptr<MediaCore>& mediaCoreToStop)
{
    stopping_ = false;
    ++sourceEpoch_;
    ++handoffEpoch_;
    handoffState_ = HandoffState::Stable;
    handoffWaitMs_ = 0;
    handoffDroppedAudioAu_ = 0;
    handoffDroppedVideoAu_ = 0;
    handoffResetVideoEpoch_ = 0;
    handoffResetAudioEpoch_ = 0;
    handoffFirstVideoCursor_ = 0;
    handoffFirstAudioCursor_ = 0;
    handoffVideoReady_ = false;
    handoffAudioReady_ = false;
    handoffLatestVideoCursor_ = 0;
    handoffBoundaryCursor_ = 0;
    mediaDispatchLockWaitMs_.store(0, std::memory_order_relaxed);
    mediaDispatchLockMaxWaitMs_.store(0, std::memory_order_relaxed);
    handoffReplayInProgress_ = false;
    handoffPendingVideo_.clear();
    statusNotificationPending_ = false;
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
    mediaLifecycleCodecMismatchDrops_ = 0;
    mediaLifecycleVideoOpened_ = 0;
    mediaLifecycleAudioOpened_ = 0;
    mediaLifecycleVideoClosed_ = 0;
    mediaLifecycleAudioClosed_ = 0;
    pendingMediaPayloads_.clear();
    pendingMediaPayloadBytes_ = 0;
    pendingMediaPayloadHighWaterFrames_ = 0;
    pendingMediaPayloadHighWaterBytes_ = 0;
    pendingMediaPayloadDrops_ = 0;
    pendingMediaPayloadDiscontinuity_ = false;
    pendingMediaPayloadBlockedOnLifecycle_ = false;
    audioResumeTrimActive_ = false;
    audioResumeCutoffCursorUs_ = 0;
    audioResumeSessionId_.clear();
    audioResumeTrimDrops_ = 0;
    audioResumeTrimReleaseAt_ = {};
    mediaPayloadDrainBarrierArmedForTest_ = false;
    mediaPayloadDrainBarrierReachedForTest_ = false;
    mediaPayloadDrainBarrierReleasedForTest_ = false;
    videoStreamParamsSubscription_.reset();
    videoStreamParamsState_ = {};
    if (!StartMediaCoreLocked(options, mediaCoreToStop)) {
        StopMediaLoopLocked();
        mediaSubscription_.reset();
        mediaConsumer_.reset();
        failureReason = "media-core-start-failed";
        return false;
    }

    if (unifiedPresentation_) {
        HidReceiverProviderOptions providerOptions;
        providerOptions.defaultAudioSampleRate =
            options.audioSampleRate == 0 ? 48'000 : options.audioSampleRate;
        providerOptions.defaultAudioChannels =
            options.audioChannels == 0 ? 1 : options.audioChannels;
        providerOptions.authorizePayload = [this](const AxentMediaPayload& payload) {
            return AuthorizeMediaPayload(payload);
        };
        if (options.mediaDiagnostics) {
            struct TimingLogState {
                std::mutex mutex;
                std::map<std::string, std::uint64_t> last;
                std::size_t count = 0;
            };
            auto timingLog = std::make_shared<TimingLogState>();
            providerOptions.observeFrameTiming = [timingLog](const HidReceiverFrameTiming& t) {
                const bool audio = t.kind == nearcast::media::EncodedMediaKind::Audio;
                {
                    std::lock_guard<std::mutex> lock(timingLog->mutex);
                    // Bound log I/O; never write while holding a runtime/provider lock.
                    if (timingLog->count >= 10'000) return;
                    auto& last = timingLog->last[t.sessionId + (audio ? "/audio" : "/video")];
                    if (last != 0 && t.dispatchNs - last < 250'000'000 &&
                        t.submission.recovery == nearcast::media::gstreamer::presentation::
                            HidUnifiedRecoveryDirective::None) return;
                    last = t.dispatchNs;
                    ++timingLog->count;
                }
                nlohmann::json event = {
                    {"kind", audio ? "audio" : "video"}, {"session", t.sessionId},
                    {"trackGeneration", t.trackGeneration}, {"sequence", t.sequence},
                    {"sourceTimestampUs", t.sourceTimestampUs}, {"arrivalNs", t.arrivalNs},
                    {"dispatchNs", t.dispatchNs}, {"queueAgeMs", t.queueAgeMs},
                    {"submitDurationNs", t.submitDurationNs},
                    {"runtimeLockWaitNs", t.submission.runtimeLockWaitNs},
                    {"clockNowNs", t.submission.clockNowNs},
                    {"pipelineBaseTimeNs", t.submission.pipelineBaseTimeNs},
                    {"descriptorSampleRate", t.descriptorSampleRate},
                    {"adtsSampleRate", t.adtsSampleRate},
                    {"status", static_cast<int>(t.status)},
                    {"ingressDetail", t.submission.ingressDetail},
                    {"recovery", static_cast<int>(t.submission.recovery)}};
                if (t.submission.target) {
                    const auto& target = *t.submission.target;
                    event["targetClockTimeNs"] = target.targetClockTimeNs;
                    event["durationNs"] = target.durationNs;
                    event["mapperSegmentId"] = target.mapperSegmentId;
                    event["mappingRevision"] = target.mappingRevision;
                    event["discontinuity"] = target.discontinuity;
                }
                const auto stage = [](const nearcast::media::gstreamer::presentation::MediaStageProgress& s) {
                    return nlohmann::json{{"buffers", s.buffers}, {"gapBuffers", s.gapBuffers},
                        {"lastPtsNs", s.lastPtsNs == ~std::uint64_t{0} ? nlohmann::json(nullptr) : nlohmann::json(s.lastPtsNs)},
                        {"lastHostNs", s.lastHostNs}};
                };
                if (!audio && t.submission.branch) {
                    const auto& branch = *t.submission.branch;
                    event["videoDisplayAspectRatio"] = branch.videoDisplayAspectRatio > 0.0
                        ? nlohmann::json(branch.videoDisplayAspectRatio) : nlohmann::json(nullptr);
                    event["decodedVideoDisplayAspectRatio"] = branch.decodedVideoDisplayAspectRatio > 0.0
                        ? nlohmann::json(branch.decodedVideoDisplayAspectRatio) : nlohmann::json(nullptr);
                    if (branch.geometry) {
                        const auto& geometry = *branch.geometry;
                        event["videoLayout"] = {{"slot", geometry.slotId}, {"x", geometry.x},
                            {"y", geometry.y}, {"width", geometry.width}, {"height", geometry.height}};
                    }
                }
                if (audio && t.submission.branch && t.submission.pipeline) {
                    const auto& branch = *t.submission.branch;
                    const auto& pipeline = *t.submission.pipeline;
                    const auto& output = pipeline.audioOutput;
                    event["audioStages"] = {
                        {"enabled", pipeline.diagnosticsEnabled},
                        {"pipelineEpoch", pipeline.pipelineEpoch},
                        {"branchState", static_cast<int>(branch.state)},
                        {"audiblePolicy", branch.audible},
                        {"feederServices", branch.serviceCount},
                        {"queuedBuffers", branch.queuedBuffers},
                        {"wouldBlock", branch.wouldBlockCount},
                        {"decoded", stage(branch.decoded)}, {"branchPcm", stage(branch.branchPcm)},
                        {"mixed", stage(pipeline.mixed)}, {"sinkInput", stage(pipeline.sinkInput)},
                        {"output", {
                            {"statsValid", output.statsValid}, {"sampledHostNs", output.sampledHostNs},
                            {"rendered", output.rendered}, {"dropped", output.dropped},
                            {"deviceClockValid", output.deviceClockValid},
                            {"deviceInternalNs", output.deviceInternalNs},
                            {"deviceAdjustedNs", output.deviceAdjustedNs},
                            {"calibrationInternalNs", output.calibrationInternalNs},
                            {"calibrationExternalNs", output.calibrationExternalNs},
                            {"calibrationNumerator", output.calibrationNumerator},
                            {"calibrationDenominator", output.calibrationDenominator},
                            {"ringBufferValid", output.ringBufferValid},
                            {"samplesDone", output.samplesDone}, {"delaySamples", output.delaySamples}}}};
                }
                LogUtf8("Unified HID timing " + event.dump());
            };
        }
        auto provider = std::make_shared<HidReceiverProvider>(
            host_, unifiedPresentation_, providerOptions);
        const auto requests = CaptureUnifiedReceiverRequests(deviceInventory_, kClientId);
        const bool allOpened = provider->Reconcile(requests, lease_);
        const auto providerSnapshot = provider->Snapshot();
        if (providerSnapshot.activeProjectionCount == 0) {
            provider->Stop();
            unifiedPresentation_->Stop();
            unifiedPresentation_.reset();
            failureReason = "unified-receiver-provider-unavailable";
            return false;
        }
        unifiedReceiverProvider_ = std::move(provider);
        for (const auto& projection : providerSnapshot.projections) {
            deviceInventory_.ProjectLeaseState(
                projection.inventoryKey, projection.axentSessionId,
                true, false, true, 0);
        }
        const auto selectedProjection = std::find_if(
            providerSnapshot.projections.begin(), providerSnapshot.projections.end(),
            [&](const auto& projection) {
                return projection.inventoryKey == deviceInventory_.selected_key();
            });
        const auto compatibilityProjection =
            selectedProjection != providerSnapshot.projections.end()
            ? selectedProjection : providerSnapshot.projections.begin();
        lease_ = {true, compatibilityProjection->axentSessionId,
                  compatibilityProjection->deviceId, kClientId, true, "",
                  axent::ControlStatus::Ok};
        leaseInventoryKey_ = compatibilityProjection->inventoryKey;
        if (!allOpened) {
            LogUtf8("Embedded Axent Unified receiver collection started with partial device availability",
                    Log::LogLevel::Warn);
        }
        return true;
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
            deviceInventory_.ProjectLeaseState(
                leaseInventoryKey_, lease_.session_id, true, false, true, 0);
            return true;
        }

        if (options.mediaDeliveryMode == HidMediaDeliveryMode::Push ||
            options.mediaDeliveryMode == HidMediaDeliveryMode::PushAsync) {
            StopMediaLoopLocked();
            mediaCoreToStop = std::move(mediaCore_);
            if (unifiedPresentation_) {
                unifiedPresentation_->Stop();
                unifiedPresentation_.reset();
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
        mediaCoreToStop = std::move(mediaCore_);
        if (unifiedPresentation_) {
            unifiedPresentation_->Stop();
            unifiedPresentation_.reset();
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
    deviceInventory_.ProjectLeaseState(
        leaseInventoryKey_, lease_.session_id, true, false, true, 0);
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
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (stopping_ || lease_.session_id != sessionId) {
                    return;
                }
                videoStreamParamsState_ = state;
                statusNotificationPending_ = true;
            }
            cv_.notify_all();
        });
    if (!videoStreamParamsSubscription_) {
        LogUtf8("Embedded Axent video stream parameter state subscription unavailable",
            Log::LogLevel::Warn);
    }
}

void EmbeddedAxentSource::DrainPendingStatusNotification()
{
    StatusChangedCallback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!statusNotificationPending_ || stopping_) {
            return;
        }
        statusNotificationPending_ = false;
        callback = statusChanged_;
    }
    NotifyStatusChanged(std::move(callback));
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

bool EmbeddedAxentSource::StartMediaCoreLocked(
    const HidAppOptions& options,
    std::shared_ptr<MediaCore>& mediaCoreToStop)
{
    ResetOpenedMediaStreamsLocked();
    ResetKeyFrameRequestSessionStateLocked();
    const auto configuredProfile = ConfiguredPresentationExecutionProfile();
    if (!configuredProfile.has_value()) {
        LogUtf8("Embedded Axent rejected unknown NEARCAST_HID_PRESENTATION_PROFILE",
            Log::LogLevel::Error);
        return false;
    }
    presentationExecutionProfile_ = *configuredProfile;
    if (!startMediaCore_) {
        mediaCoreToStop = std::move(mediaCore_);
        unifiedPresentation_.reset();
        rendererWaitingForVideoStream_ = false;
        return true;
    }

    if (presentationExecutionProfile_ == nearcast::media::gstreamer::presentation::
            PresentationExecutionProfile::UnifiedPresentation) {
        if (options.renderBackend != nearcast::media::RenderBackend::GstreamerD3d11 ||
            unifiedPresentation_ || mediaCore_) {
            return false;
        }
        auto unified = std::make_shared<
            nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime>();
        nearcast::media::gstreamer::presentation::HidUnifiedPresentationOptions unifiedOptions;
        unifiedOptions.outputMode = nearcast::media::gstreamer::presentation::
            PresentationOutputMode::Product;
        unifiedOptions.enableVideo = options.enableVideo;
        unifiedOptions.enableAudio = options.enableAudio;
        unifiedOptions.mediaDiagnostics = options.mediaDiagnostics;
        unifiedOptions.presentationLeadMs = options.gstreamerPlayoutDelayMs;
        const auto configuredCapacity = ConfiguredUnifiedPresentationCapacity();
        if (!configuredCapacity) {
            LogUtf8("Embedded Axent rejected unknown NEARCAST_HID_PRESENTATION_CAPACITY",
                Log::LogLevel::Error);
            return false;
        }
        unifiedOptions.presentationCapacity = *configuredCapacity;
        unifiedOptions.videoBufferCapacity = 4;
        unifiedOptions.videoByteCapacity = 8U * 1024U * 1024U;
        unifiedOptions.audioBufferCapacity = 16;
        unifiedOptions.audioByteCapacity = 2U * 1024U * 1024U;
        if (!unified->Start(unifiedOptions)) {
            return false;
        }
        unifiedPresentation_ = std::move(unified);
        rendererWaitingForVideoStream_ = false;
        LogUtf8("Embedded Axent presentation profile=UnifiedPresentation "
                "receiverCollection=enabled capacity=" +
                std::to_string(unifiedOptions.presentationCapacity));
        return true;
    }

    auto mediaCore = std::make_shared<MediaCore>([](std::string_view line) {
        LogUtf8(line, Log::LogLevel::Info, Log::LogCategory::Render);
    });

    nearcast::media::MediaRenderHostOptions renderOptions;
    // MF remains the default, while the explicit HID CLI option selects the
    // opt-in GStreamer A/V bundle. Do not silently choose separate audio and
    // video backends here.
    renderOptions.backend = options.renderBackend;
    renderOptions.h264FeedMode = ToRenderFeedMode(options.h264FeedMode);
    renderOptions.enableVideo = options.enableVideo;
    renderOptions.enableAudio = options.enableAudio;
    renderOptions.startMuted = options.startMuted;
    renderOptions.videoCodec = options.videoCodec == HidVideoCodecPreference::H264
        ? "h264" : "h265";
    renderOptions.audioDelayMs = options.audioDelayMs;
    renderOptions.gstreamerPlayoutDelayMs = options.gstreamerPlayoutDelayMs;
    renderOptions.overlayEnabled = options.enableOverlay;
    renderOptions.overlayMode =
        options.debugUi ? nearcast::media::OverlayMode::Debug : nearcast::media::OverlayMode::Product;
    // GstVideoOverlay needs the existing HID child HWND before the pipeline
    // enters PLAYING. MF keeps the current lazy first-stream behavior.
    renderOptions.lazyVideoWindow =
        options.renderBackend != nearcast::media::RenderBackend::GstreamerD3d11;
    renderOptions.showStatsOverlay = true;
    renderOptions.showIdleStatusScreen = options.debugUi;
    renderOptions.startFullscreen = !options.debugUi;
    renderOptions.deferShowUntilFirstPresent = !options.debugUi;
    // Respect the explicit HID startup policy.  The old unconditional value
    // forced every newly opened stream back to mute, even when the user had
    // passed --hid-unmuted; the Gst branch then decoded non-zero PCM into a
    // volume=0 element until a UI toggle arrived.  A muted start still keeps
    // the historical product behavior, while an explicit unmuted start is
    // left audible across the stream-open lifecycle.
    renderOptions.muteOnStreamOpen = options.startMuted;
    renderOptions.allowSurfaceDoubleClickFullscreen = options.debugUi;
    renderOptions.traceMediaFrames = options.debugUi;
    renderOptions.mediaDiagnostics = options.mediaDiagnostics;
    renderOptions.decodedVideoQueueDepth =
        options.flowMode == HidFlowMode::Realtime ? 1U : 2U;
    renderOptions.maxVideoPresentFps = options.renderFpsCap;

    MediaCoreOptions coreOptions;
    coreOptions.initialBufferMs = options.initialBufferMs;
    coreOptions.maxVideoFrames = options.maxVideoFrames;
    coreOptions.flowMode = ToMediaCoreFlowMode(options.flowMode);
    coreOptions.avSyncMode = ToMediaCoreAvSyncMode(options.avSyncMode);
    coreOptions.maxQueueLatencyMs = options.maxQueueLatencyMs;
    coreOptions.catchUpRecoveryBufferMs = options.catchUpRecoveryBufferMs;
    coreOptions.decodedVideoQueueDepth = renderOptions.decodedVideoQueueDepth;
    if (!mediaCore->start(renderOptions, coreOptions)) {
        mediaCoreToStop = std::move(mediaCore);
        rendererWaitingForVideoStream_ = false;
        return false;
    }
    mediaCore->setRendererAutoStartEnabled(false);
    // MediaCore owns recovery policy; the product host only records the
    // resulting request. MediaLoop submits it asynchronously with all source
    // locks released.
    mediaCore->setVideoKeyFrameRequestHandler(
        [this](const VideoKeyFrameRequest& request) {
            std::lock_guard<std::mutex> lock(mutex_);
            (void)QueueAutoKeyFrameRequestLocked(request);
    });
    rendererWaitingForVideoStream_ = options.enableVideo;
    mediaCore->setStatusText("Embedded Axent receiver starting...");
    mediaCore_ = std::move(mediaCore);
    unifiedPresentation_.reset();
    LogUtf8("Embedded Axent presentation profile=LegacySplitSingleSession");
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
    if (!actions.empty()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pendingMediaPayloadBlockedOnLifecycle_ = false;
        }
        cv_.notify_all();
    }
}

void EmbeddedAxentSource::HandleMediaLifecycleOpened(
    const axent::MediaStreamDescriptor& descriptor,
    axent::MediaStreamEventReason reason)
{
    if (descriptor.kind == axent::MediaKind::Video) {
        nearcast::media::EncodedMediaDescriptor candidate;
        candidate.kind = nearcast::media::EncodedMediaKind::Video;
        candidate.codec = AxentMediaCodecName(descriptor.codec);
        candidate.transportFormat = descriptor.transport_format;
        candidate.alignment = descriptor.alignment;
        candidate.reorderDepth = descriptor.reorder_depth;
        if (!nearcast::media::ResolveVideoStreamContract(candidate).has_value()) {
            LogUtf8("Embedded Axent rejected video lifecycle contract streamId=" +
                std::to_string(descriptor.key.stream_id) +
                " codec=" + candidate.codec +
                " transport=" + descriptor.transport_format +
                " alignment=" + descriptor.alignment +
                " reorderDepth=" + std::to_string(descriptor.reorder_depth));
            return;
        }
    }
    std::lock_guard<std::recursive_mutex> dispatchLock(mediaDispatchMutex_);
    MediaCore* mediaCore = nullptr;
    std::shared_ptr<nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime>
        unifiedPresentation;
    axent::ControlOperationPtr keyFrameOperation;
    std::optional<std::pair<nearcast::media::EncodedMediaKind,
                            nearcast::media::EncodedStreamKey>> streamToClose;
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
        unifiedPresentation = unifiedPresentation_;
        if (descriptor.kind == axent::MediaKind::Video) {
            // A source stop closes MediaCore before the next generation is
            // opened. Re-arm the first-frame renderer gate so a same-ID
            // reopen is treated as a fresh product stream.
            rendererWaitingForVideoStream_ = options_.enableVideo;
            replacement = cachedVideoDescriptor_.has_value() &&
                (cachedVideoDescriptor_->key != descriptor.key ||
                 cachedVideoDescriptor_->codec != descriptor.codec);
            if (replacement) {
                ++sourceEpoch_;
                pendingAutoKeyFrameRequest_.reset();
                pendingLifecycleKeyFrameRequest_.reset();
                submittingAutoKeyFrameRequest_.reset();
                keyFrameOperation = TakeInFlightKeyFrameRequestLocked();
                ++autoKeyFrameWakeGeneration_;
                const auto previousKey = deliveredVideoStreamKey_.has_value()
                    ? *deliveredVideoStreamKey_
                    : cachedVideoDescriptor_->key;
                if (previousKey.stream_id != 0) {
                    streamToClose = std::make_pair(
                        nearcast::media::EncodedMediaKind::Video,
                        ToEncodedStreamKey(previousKey));
                }
                deliveredVideoStreamKey_.reset();
                openedVideoStreamId_ = 0;
                videoResumeStreamKey_ = descriptor.key;
                autoKeyFrameCatchUpPending_ = false;
                pendingAutoKeyFrameRequest_.reset();
                pendingLifecycleKeyFrameRequest_.reset();
                ++mediaLifecycleReplacementActions_;
            } else if (productStopLatch_) {
                videoResumeStreamKey_ = descriptor.key;
            }
            cachedVideoDescriptor_ = descriptor;
            if ((mediaCore != nullptr || unifiedPresentation != nullptr) &&
                options_.enableVideo &&
                options_.autoKeyframeOnDrop && LeaseAcquired(lease_)) {
                pendingLifecycleKeyFrameRequest_ = VideoKeyFrameRequest{
                    descriptor.key.stream_id,
                    0,
                    "lifecycle-opened"};
                ++autoKeyFrameWakeGeneration_;
                const bool airPlayActive = coordinator_ != nullptr &&
                    coordinator_->ActiveSource() == CastSource::AirPlay;
                LogUtf8("Embedded Axent lifecycle keyframe request " +
                    std::string(airPlayActive ? "deferred" : "queued") +
                    " streamId=" + std::to_string(descriptor.key.stream_id) +
                    " generation=" + std::to_string(descriptor.key.generation) +
                    " reason=lifecycle-opened" +
                    (airPlayActive ? " active=airplay" : ""));
            }
        } else if (descriptor.kind == axent::MediaKind::Audio) {
            replacement = cachedAudioDescriptor_.has_value() &&
                cachedAudioDescriptor_->key != descriptor.key;
            if (replacement) {
                const auto previousKey = deliveredAudioStreamKey_.has_value()
                    ? *deliveredAudioStreamKey_
                    : cachedAudioDescriptor_->key;
                if (previousKey.stream_id != 0) {
                    streamToClose = std::make_pair(
                        nearcast::media::EncodedMediaKind::Audio,
                        ToEncodedStreamKey(previousKey));
                }
                deliveredAudioStreamKey_.reset();
                openedAudioStreamId_ = 0;
                ++mediaLifecycleReplacementActions_;
            }
            cachedAudioDescriptor_ = descriptor;
        } else {
            return;
        }
        const std::uint32_t mediaStreams =
            static_cast<std::uint32_t>(cachedVideoDescriptor_.has_value()) +
            static_cast<std::uint32_t>(cachedAudioDescriptor_.has_value());
        deviceInventory_.ProjectLeaseState(
            leaseInventoryKey_, lease_.session_id, true, false, mediaStreams != 0, mediaStreams);
    }

    if (keyFrameOperation) {
        keyFrameOperation->cancel();
    }
    if (mediaCore && streamToClose.has_value()) {
        mediaCore->closeStream(streamToClose->first, streamToClose->second);
    }
    if (unifiedPresentation && streamToClose.has_value()) {
        unifiedPresentation->CloseStream(streamToClose->first, streamToClose->second);
    }
    if (unifiedPresentation &&
        !unifiedPresentation->OpenStream(MakeEncodedMediaDescriptor(descriptor, options_))) {
        LogUtf8("Embedded Axent failed to open Unified presentation branch streamId=" +
            std::to_string(descriptor.key.stream_id) +
            " generation=" + std::to_string(descriptor.key.generation),
            Log::LogLevel::Error);
    }
    if (mediaCore && descriptor.kind == axent::MediaKind::Video) {
        bool hidMuteState = false;
        bool gstreamerBackend = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            hidMuteState = hidMuteState_;
            gstreamerBackend = options_.renderBackend ==
                nearcast::media::RenderBackend::GstreamerD3d11;
        }
        // AirPlay and HID have independent mute state. A prior HID teardown
        // may have forced MediaCore muted; restore the HID choice when the
        // next video generation opens. Only the split Gst path needs this
        // handoff repair here; the legacy MF path keeps its existing stream
        // open mute semantics and must not block lifecycle draining on a
        // synchronous WASAPI operation.
        if (gstreamerBackend) {
            mediaCore->setMuted(hidMuteState);
            LogUtf8(std::string("Embedded Axent restored HID audio mute state=") +
                (hidMuteState ? "muted" : "unmuted") +
                " on video lifecycle open");
        }
    }
    LogUtf8(std::string("Embedded Axent media lifecycle Opened kind=") +
        (descriptor.kind == axent::MediaKind::Audio ? "audio" : "video") +
        " streamId=" + std::to_string(descriptor.key.stream_id) +
        " generation=" + std::to_string(descriptor.key.generation) +
        " codec=" + AxentMediaCodecName(descriptor.codec) +
        " replacement=" + (replacement ? "true" : "false"));
    if (descriptor.kind == axent::MediaKind::Video) {
        const auto transport = host_.transport_diagnostics();
        const auto requested = transport.requested_video_codec.empty()
            ? (options_.videoCodec == HidVideoCodecPreference::H264
                ? std::string{"h264"} : std::string{"h265"})
            : transport.requested_video_codec;
        LogUtf8("HID video codec negotiation: requested=" + requested +
            " effective=" + AxentMediaCodecName(descriptor.codec));
        if (transport.video_codec_decode_bypassed) {
            LogUtf8("HID video codec compatibility bypass: openRequest=" +
                transport.video_open_request_codec +
                " decode=" + transport.video_decode_codec);
        }
        if (!transport.video_codec_fallback_reason.empty()) {
            LogUtf8("HID video codec fallback: h265 -> " +
                std::string(AxentMediaCodecName(descriptor.codec)) +
                " reason=" + transport.video_codec_fallback_reason);
        }
    }
}

void EmbeddedAxentSource::HandleMediaLifecycleClosed(
    const axent::MediaStreamDescriptor& descriptor,
    axent::MediaStreamEventReason reason)
{
    std::lock_guard<std::recursive_mutex> dispatchLock(mediaDispatchMutex_);
    MediaCore* mediaCore = nullptr;
    std::shared_ptr<nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime>
        unifiedPresentation;
    StatusChangedCallback callback;
    std::optional<nearcast::media::EncodedStreamKey> audioStreamKey;
    bool closeProduct = false;
    bool audioLifecycleMatched = false;
    bool unifiedLifecycleMatched = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            return;
        }
        unifiedPresentation = unifiedPresentation_;
        if (reason == axent::MediaStreamEventReason::SessionRecovery &&
            descriptor.kind == axent::MediaKind::Video &&
            sessionRecoveryStreamKey_.has_value() &&
            *sessionRecoveryStreamKey_ == descriptor.key) {
            sessionRecoveryStreamKey_.reset();
        }
        if (descriptor.kind == axent::MediaKind::Video) {
            const bool awaitingReplacement = videoResumeStreamKey_.has_value() &&
                *videoResumeStreamKey_ == descriptor.key;
            if (pendingLifecycleKeyFrameRequest_.has_value() &&
                pendingLifecycleKeyFrameRequest_->streamId == descriptor.key.stream_id) {
                pendingLifecycleKeyFrameRequest_.reset();
                ++autoKeyFrameWakeGeneration_;
            }
            if (cachedVideoDescriptor_.has_value() &&
                cachedVideoDescriptor_->key == descriptor.key) {
                cachedVideoDescriptor_.reset();
                unifiedLifecycleMatched = true;
            }
            if (awaitingReplacement) {
                videoResumeStreamKey_.reset();
            }
            closeProduct = (deliveredVideoStreamKey_.has_value() &&
                *deliveredVideoStreamKey_ == descriptor.key) ||
                (awaitingReplacement && coordinatedVideoStreamId_ != 0);
            if (closeProduct) {
                mediaCore = mediaCore_.get();
                unifiedPresentation = unifiedPresentation_;
                deliveredVideoStreamKey_.reset();
                ++mediaLifecycleTerminalActions_;
            }
        } else if (descriptor.kind == axent::MediaKind::Audio) {
            if (cachedAudioDescriptor_.has_value() &&
                cachedAudioDescriptor_->key == descriptor.key) {
                cachedAudioDescriptor_.reset();
                unifiedLifecycleMatched = true;
                // A stream may be closed before its first AU is delivered
                // (for example while the AirPlay handoff trim is active).
                // The exact descriptor lifecycle still needs a terminal ack.
                audioLifecycleMatched = true;
            }
            if (deliveredAudioStreamKey_.has_value() &&
                *deliveredAudioStreamKey_ == descriptor.key) {
                audioStreamKey = ToEncodedStreamKey(*deliveredAudioStreamKey_);
                deliveredAudioStreamKey_.reset();
                openedAudioStreamId_ = 0;
                mediaCore = mediaCore_.get();
                unifiedPresentation = unifiedPresentation_;
                callback = statusChanged_;
                audioLifecycleMatched = true;
            }
            if (audioLifecycleMatched) {
                ++mediaLifecycleTerminalActions_;
            }
        }
        const std::uint32_t mediaStreams =
            static_cast<std::uint32_t>(cachedVideoDescriptor_.has_value()) +
            static_cast<std::uint32_t>(cachedAudioDescriptor_.has_value());
        deviceInventory_.ProjectLeaseState(
            leaseInventoryKey_, lease_.session_id, LeaseAcquired(lease_), false,
            mediaStreams != 0, mediaStreams);
    }

    LogUtf8(std::string("Embedded Axent media lifecycle Closed kind=") +
        (descriptor.kind == axent::MediaKind::Audio ? "audio" : "video") +
        " streamId=" + std::to_string(descriptor.key.stream_id) +
        " generation=" + std::to_string(descriptor.key.generation) +
        " matchedProduct=" + ((closeProduct || audioStreamKey.has_value()) ? "true" : "false"));

    if (unifiedPresentation && unifiedLifecycleMatched) {
        unifiedPresentation->CloseStream(
            descriptor.kind == axent::MediaKind::Audio
                ? nearcast::media::EncodedMediaKind::Audio
                : nearcast::media::EncodedMediaKind::Video,
            ToEncodedStreamKey(descriptor.key));
    }

    if (closeProduct) {
        if (mediaCore) {
            mediaCore->closeStream(
                nearcast::media::EncodedMediaKind::Video,
                ToEncodedStreamKey(descriptor.key));
        }
        CloseProductCastingSessionDispatchLocked("media-source-closed", true);
        return;
    }
    if (mediaCore && audioStreamKey.has_value()) {
        mediaCore->closeStream(
            nearcast::media::EncodedMediaKind::Audio, *audioStreamKey);
        NotifyStatusChanged(std::move(callback));
    }
}

void EmbeddedAxentSource::HandleMediaFrame(axent::MediaFrame frame)
{
    std::shared_ptr<MediaLifecycleGate> lifecycleGate;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || !mediaSubscription_) {
            return;
        }
        lifecycleGate = mediaLifecycleGate_;
    }

    // Conversion inspects Annex-B data and allocates the NearCast-owned
    // payload.  It does not depend on source state, so keep that work out of
    // mutex_; QueueMediaPayloadFromCallback() revalidates the active path and
    // the captured lifecycle gate before accepting the result.
    auto payload = bridge_.Convert(frame);
    if (!payload.has_value()) {
        return;
    }

    // The Axent dispatcher callback must never wait for lifecycle
    // acknowledgement, call MediaCore, invoke a renderer callback, or issue a
    // control RPC.  Stage the converted payload and let MediaLoop reconcile
    // lifecycle first, then deliver the frame in FIFO order.
    (void)QueueMediaPayloadFromCallback(std::move(*payload), std::move(lifecycleGate));
    cv_.notify_all();
}

void EmbeddedAxentSource::HandleMediaEvent(axent::MediaEvent event)
{
    // Delivery events are diagnostic state only.  Do not synchronously query
    // transport or renderer state from the media dispatcher callback.
    (void)event;
    cv_.notify_all();
}

bool EmbeddedAxentSource::QueueMediaPayloadFromCallback(
    AxentMediaPayload payload,
    std::shared_ptr<MediaLifecycleGate> lifecycleGate)
{
    const auto bytes = payload.stream.data.size();
    if (bytes > kCallbackMediaMaxBytes) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++pendingMediaPayloadDrops_;
        if (payload.kind == nearcast::media::EncodedMediaKind::Video) {
            pendingMediaPayloadDiscontinuity_ = true;
        }
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_ || !mediaSubscription_) {
        return false;
    }

    while (!pendingMediaPayloads_.empty() &&
           (pendingMediaPayloads_.size() >= kCallbackMediaMaxFrames ||
            pendingMediaPayloadBytes_ + bytes > kCallbackMediaMaxBytes)) {
        // A frame waiting for lifecycle owner acknowledgement is the ordering
        // fence for everything behind it. Preserve that prefix and shed the
        // newest queued work instead of silently deleting the fence.
        if (pendingMediaPayloadBlockedOnLifecycle_ &&
            pendingMediaPayloads_.size() == 1) {
            break;
        }
        const auto& dropped = pendingMediaPayloadBlockedOnLifecycle_
            ? pendingMediaPayloads_.back()
            : pendingMediaPayloads_.front();
        pendingMediaPayloadBytes_ -= dropped.bytes;
        if (dropped.payload.kind == nearcast::media::EncodedMediaKind::Video) {
            pendingMediaPayloadDiscontinuity_ = true;
        }
        if (pendingMediaPayloadBlockedOnLifecycle_) {
            pendingMediaPayloads_.pop_back();
        } else {
            pendingMediaPayloads_.pop_front();
        }
        ++pendingMediaPayloadDrops_;
    }

    if (pendingMediaPayloads_.size() >= kCallbackMediaMaxFrames ||
        pendingMediaPayloadBytes_ + bytes > kCallbackMediaMaxBytes) {
        ++pendingMediaPayloadDrops_;
        if (payload.kind == nearcast::media::EncodedMediaKind::Video) {
            pendingMediaPayloadDiscontinuity_ = true;
        }
        return false;
    }

    if (pendingMediaPayloadDiscontinuity_ &&
        payload.kind == nearcast::media::EncodedMediaKind::Video) {
        payload.stream.flags |= nearcast::media::EncodedMediaChunkFlag::Discontinuity;
        pendingMediaPayloadDiscontinuity_ = false;
    }

    pendingMediaPayloadBytes_ += bytes;
    pendingMediaPayloads_.push_back(
        PendingMediaPayload{std::move(payload), std::move(lifecycleGate), bytes});
    pendingMediaPayloadHighWaterFrames_ = std::max<std::uint64_t>(
        pendingMediaPayloadHighWaterFrames_, pendingMediaPayloads_.size());
    pendingMediaPayloadHighWaterBytes_ = std::max<std::uint64_t>(
        pendingMediaPayloadHighWaterBytes_, pendingMediaPayloadBytes_);
    return true;
}

void EmbeddedAxentSource::WaitAtMediaPayloadDrainBarrierForTest()
{
    std::unique_lock<std::mutex> lock(mutex_);
    if (!mediaPayloadDrainBarrierArmedForTest_ ||
        mediaPayloadDrainBarrierReachedForTest_) {
        return;
    }

    mediaPayloadDrainBarrierReachedForTest_ = true;
    cv_.notify_all();
    cv_.wait(lock, [this]() {
        return stopping_ || mediaPayloadDrainBarrierReleasedForTest_;
    });
    mediaPayloadDrainBarrierArmedForTest_ = false;
    mediaPayloadDrainBarrierReachedForTest_ = false;
    mediaPayloadDrainBarrierReleasedForTest_ = false;
}

void EmbeddedAxentSource::WaitAtLeaseAcquireBarrierForTest()
{
    std::unique_lock<std::mutex> lock(mutex_);
    if (!leaseAcquireBarrierArmedForTest_ ||
        leaseAcquireBarrierReachedForTest_) {
        return;
    }

    leaseAcquireBarrierReachedForTest_ = true;
    cv_.notify_all();
    cv_.wait(lock, [this]() {
        // Once armed, this barrier is released only by the test.  Shutdown
        // may commit stopping/projection state while the reconnect worker is
        // still paused here; letting `stopping_` implicitly release would
        // erase that deterministic interleaving.
        return leaseAcquireBarrierReleasedForTest_;
    });
    leaseAcquireBarrierArmedForTest_ = false;
    leaseAcquireBarrierReachedForTest_ = false;
    leaseAcquireBarrierReleasedForTest_ = false;
}

void EmbeddedAxentSource::WaitAtControlDispatchBarrierForTest()
{
    std::unique_lock<std::mutex> lock(mutex_);
    if (!controlDispatchBarrierArmedForTest_ ||
        controlDispatchBarrierReachedForTest_) {
        return;
    }

    controlDispatchBarrierReachedForTest_ = true;
    cv_.notify_all();
    cv_.wait(lock, [this]() {
        return stopping_ || controlDispatchBarrierReleasedForTest_;
    });
    controlDispatchBarrierArmedForTest_ = false;
    controlDispatchBarrierReachedForTest_ = false;
    controlDispatchBarrierReleasedForTest_ = false;
}

void EmbeddedAxentSource::DrainPendingMediaPayloads()
{
    std::deque<PendingMediaPayload> pending;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        constexpr std::size_t kMaxBatch = 32;
        const auto count = std::min(kMaxBatch, pendingMediaPayloads_.size());
        for (std::size_t index = 0; index < count; ++index) {
            pendingMediaPayloadBytes_ -= pendingMediaPayloads_.front().bytes;
            pending.push_back(std::move(pendingMediaPayloads_.front()));
            pendingMediaPayloads_.pop_front();
        }
    }

    if (pending.empty()) {
        return;
    }

    // A direct lifecycle callback can enqueue Opened after MediaLoop's first
    // lifecycle snapshot but before its independently queued frame callback.
    // Once a payload is visible here, Axent's event-before-frame contract
    // guarantees that its lifecycle action is already in the gate. Re-scan
    // after detaching the batch so owner acknowledgement is established before
    // the frame is classified.
    HandlePendingMediaLifecycleActions();

    std::deque<PendingMediaPayload> retained;
    bool retainRemainder = false;
    bool processedAny = false;
    for (auto& item : pending) {
        if (retainRemainder) {
            retained.push_back(std::move(item));
            continue;
        }

        const axent::MediaKind kind =
            item.payload.kind == nearcast::media::EncodedMediaKind::Audio
                ? axent::MediaKind::Audio
                : axent::MediaKind::Video;
        const auto disposition = item.lifecycleGate
            ? item.lifecycleGate->classify(
                  ToAxentStreamKey(item.payload.stream.key), kind)
            : MediaLifecycleGate::FrameDisposition::Accepted;
        if (disposition == MediaLifecycleGate::FrameDisposition::PendingOwnerAck) {
            retainRemainder = true;
            retained.push_back(std::move(item));
            continue;
        }
        if (disposition == MediaLifecycleGate::FrameDisposition::Stale) {
            std::lock_guard<std::mutex> lock(mutex_);
            ++mediaLifecycleStaleFrameDrops_;
            ++consumedFrames_;
            processedAny = true;
            continue;
        }

        if (PushMediaPayload(item.payload, item.lifecycleGate) ==
            MediaPayloadPushResult::PendingOwnerAck) {
            retainRemainder = true;
            retained.push_back(std::move(item));
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++consumedFrames_;
            processedAny = true;
        }
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!retained.empty() && !stopping_ && mediaSubscription_) {
            std::size_t retainedBytes = 0;
            for (const auto& item : retained) {
                retainedBytes += item.bytes;
            }
            while (!pendingMediaPayloads_.empty() &&
                   (retained.size() + pendingMediaPayloads_.size() >
                        kCallbackMediaMaxFrames ||
                    retainedBytes + pendingMediaPayloadBytes_ >
                        kCallbackMediaMaxBytes)) {
                const auto& dropped = pendingMediaPayloads_.back();
                pendingMediaPayloadBytes_ -= dropped.bytes;
                if (dropped.payload.kind ==
                    nearcast::media::EncodedMediaKind::Video) {
                    pendingMediaPayloadDiscontinuity_ = true;
                }
                pendingMediaPayloads_.pop_back();
                ++pendingMediaPayloadDrops_;
            }
            for (auto item = retained.rbegin(); item != retained.rend(); ++item) {
                pendingMediaPayloadBytes_ += item->bytes;
                pendingMediaPayloads_.push_front(std::move(*item));
            }
            pendingMediaPayloadBlockedOnLifecycle_ = true;
            pendingMediaPayloadHighWaterFrames_ = std::max<std::uint64_t>(
                pendingMediaPayloadHighWaterFrames_, pendingMediaPayloads_.size());
            pendingMediaPayloadHighWaterBytes_ = std::max<std::uint64_t>(
                pendingMediaPayloadHighWaterBytes_, pendingMediaPayloadBytes_);
        } else {
            pendingMediaPayloadBlockedOnLifecycle_ = false;
        }
    }
    if (processedAny) {
        cv_.notify_all();
    }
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
    bool handoffFromAirPlay = false;
    bool activationWithoutPreempt = false;
    std::uint64_t activationCursorUs = 0;
    std::string activationSessionId;
    const auto payloadDeviceCursorUs =
        payload.stream.sourceTimestampValid
        ? payload.stream.sourceTimestampUs : payload.stream.cursor;
    const auto now = std::chrono::steady_clock::now();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || !LeaseAcquired(lease_)) {
            return false;
        }
        coordinator = coordinator_;
        productMode = ProductModeLocked();

        // A handoff has a product-level draining window that is independent
        // of the device stream generation.  Do not let media that arrived
        // while AirPlay teardown (or the branch boundary) was pending enter
        // MediaCore/Gst. Keep only a tiny safe-IDR window for video; audio is
        // always shed because seqId does not advance while NT10 is silent.
        const bool drainingHandoff =
            handoffState_ == HandoffState::PreemptingAirPlay ||
            handoffState_ == HandoffState::DrainingOldEpoch ||
            handoffState_ == HandoffState::WaitingBoundary ||
            handoffState_ == HandoffState::HandoffReady ||
            handoffState_ == HandoffState::ResettingBranches;
        if (drainingHandoff) {
            if (isVideo && payloadDeviceCursorUs != 0) {
                handoffLatestVideoCursor_ = std::max(
                    handoffLatestVideoCursor_, payloadDeviceCursorUs);
            }
            if (isVideo && payload.isKeyFrame()) {
                handoffPendingVideo_.push_back(payload);
                while (handoffPendingVideo_.size() > 2) {
                    handoffPendingVideo_.pop_front();
                }
                while (handoffPendingVideo_.size() > 1 &&
                       handoffPendingVideo_.back().stream.cursor >
                           handoffPendingVideo_.front().stream.cursor + 500'000ULL) {
                    handoffPendingVideo_.pop_front();
                }
            } else if (isVideo) {
                ++handoffDroppedVideoAu_;
            } else {
                ++handoffDroppedAudioAu_;
            }
            return false;
        }

        // Audio that was queued behind a blocking AirPlay teardown must not
        // be replayed after HID becomes active.  The trim fence is armed
        // below, once RequestActivate returns and its wall time is known.
        if (!isVideo && audioResumeTrimActive_ &&
            (audioResumeSessionId_.empty() ||
             audioResumeSessionId_ == payload.stream.key.sessionId) &&
            payload.stream.sourceTimestampValid) {
            const auto cursorUs = payload.stream.sourceTimestampUs;
            const auto nowForTrim = std::chrono::steady_clock::now();
            if (audioResumeTrimReleaseAt_.time_since_epoch().count() != 0 &&
                nowForTrim < audioResumeTrimReleaseAt_) {
                // While the serialized callback backlog is draining, A/V
                // cursors can advance together much faster than wall time.
                // Comparing them packet-by-packet would still admit the whole
                // historical audio tail and schedule it into the future.
                // Let video reach a safe live IDR first, then open audio once.
                ++audioResumeTrimDrops_;
                return false;
            }
            auto cutoffCursorUs = audioResumeCutoffCursorUs_;
            if (lastVideoObservation_.valid &&
                lastVideoObservation_.sessionId == payload.stream.key.sessionId &&
                lastVideoObservation_.cursor > kAirPlayHandoffAudioCursorToleranceUs) {
                cutoffCursorUs = std::max(
                    cutoffCursorUs,
                    lastVideoObservation_.cursor -
                        kAirPlayHandoffAudioCursorToleranceUs);
            }
            if (cursorUs + kAirPlayHandoffAudioCursorToleranceUs < cutoffCursorUs) {
                ++audioResumeTrimDrops_;
                return false;
            }
            audioResumeTrimActive_ = false;
            LogUtf8("Embedded Axent audio handoff trim complete dropped=" +
                std::to_string(audioResumeTrimDrops_) +
                " resumeCursor=" + std::to_string(cursorUs));
        }

        // Once the backend boundary has been queued, the first safe IDR and
        // first live AAC AU independently open the new product epoch. Audio
        // never gates video, and video never gates audio; the state is only a
        // diagnostic/rejection fence for old data.
        if (handoffState_ == HandoffState::WaitingIDR ||
            handoffState_ == HandoffState::WaitingAudio) {
            if (isVideo) {
                // Only the first video AU after a boundary must be a safe
                // IDR. Once video is ready, its P frames are independent of
                // audio readiness and must continue while NT10 is silent.
                if (!handoffVideoReady_ && !payload.isKeyFrame()) {
                    ++handoffDroppedVideoAu_;
                    return false;
                }
                if (!handoffVideoReady_) {
                    handoffFirstVideoCursor_ = payload.stream.cursor;
                    handoffVideoReady_ = true;
                }
                handoffState_ = handoffAudioReady_
                    ? HandoffState::Active : HandoffState::WaitingAudio;
            } else {
                if (!handoffAudioReady_) {
                    handoffFirstAudioCursor_ = payload.stream.cursor;
                    handoffAudioReady_ = true;
                }
                handoffState_ = (!options_.enableVideo || handoffVideoReady_)
                    ? HandoffState::Active : HandoffState::WaitingIDR;
            }
        }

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
        if (sessionRecoveryFrame && payload.isKeyFrame()) {
            sessionRecoveryStreamKey_.reset();
        }
        if (isVideo && videoResumeStreamKey_.has_value() &&
            (*videoResumeStreamKey_ != payloadKey || !payload.isKeyFrame())) {
            return false;
        }

        if (productMode && productStopLatch_) {
            if (unifiedReceiverProvider_ && coordinator != nullptr &&
                coordinator->ActiveSource() == CastSource::Hid) {
                // During CastSourceCoordinator's stop callback the old HID
                // owner remains published until this method returns.  The
                // provider quiesce barrier may already have completed, so a
                // concurrently queued replacement frame must not reopen a
                // Unified branch in that handoff window.
                return false;
            }
            if (videoResumeStreamKey_.has_value()) {
                const bool descriptorResume = isVideo &&
                    videoResumeStreamKey_.has_value() &&
                    *videoResumeStreamKey_ == payloadKey && payload.isKeyFrame();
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
                        " keyFrame=" + (payload.isKeyFrame() ? std::string("true") : std::string("false")));
                }
                newVideoStream = replacementVideoGenerationPending_ && payload.isKeyFrame();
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
            if (isVideo && payload.isKeyFrame()) {
                // Keep only the newest complete IDR candidate while the
                // asynchronous AirPlay teardown is in flight. Keep a tiny
                // adjacent-IDR window so a frame arriving immediately after
                // the trigger is not lost; discard older GOPs once their
                // cursor span exceeds the low-latency handoff budget.
                handoffPendingVideo_.push_back(payload);
                while (handoffPendingVideo_.size() > 2) {
                    handoffPendingVideo_.pop_front();
                }
                while (handoffPendingVideo_.size() > 1 &&
                       handoffPendingVideo_.back().stream.cursor >
                           handoffPendingVideo_.front().stream.cursor + 500'000ULL) {
                    handoffPendingVideo_.pop_front();
                }
            } else if (isVideo) {
                ++handoffDroppedVideoAu_;
            } else {
                ++handoffDroppedAudioAu_;
            }
            return false;
        }
        if (isVideo && coordinatedVideoStreamId_ != streamId) {
            const auto activeSource = coordinator != nullptr
                ? coordinator->ActiveSource() : CastSource::None;
            handoffFromAirPlay = activeSource == CastSource::AirPlay;
            const bool needsActivation = coordinator != nullptr &&
                activeSource != CastSource::Hid;
            activationCursorUs = payload.stream.sourceTimestampValid
                ? payload.stream.sourceTimestampUs : payload.stream.cursor;
            activationSessionId = payload.stream.key.sessionId;
            if (needsActivation) {
                requestActivation = true;
                if (handoffFromAirPlay) {
                    activatingVideoStreamId_ = streamId;
                    handoffState_ = HandoffState::PreemptingAirPlay;
                    handoffStartedAt_ = now;
                    handoffWaitMs_ = 0;
                    handoffFirstVideoCursor_ = 0;
                    handoffFirstAudioCursor_ = 0;
                    handoffVideoReady_ = false;
                    handoffAudioReady_ = false;
                    handoffLatestVideoCursor_ = 0;
                    handoffBoundaryCursor_ = 0;
                    handoffReplayInProgress_ = false;
                    if (payload.isKeyFrame()) {
                        handoffPendingVideo_.push_back(payload);
                    }
                    handoffLatestVideoCursor_ = payloadDeviceCursorUs;
                } else {
                    // With no active source there is no teardown to drain.
                    // Keep the standalone-HID fast path: admit this AU now
                    // and perform the short coordinator activation off the
                    // media-dispatch lock. If another source wins the race,
                    // the worker will fall through to normal arbitration.
                    activationWithoutPreempt = true;
                    coordinatedVideoStreamId_ = streamId;
                }
            } else {
                // No blocking AirPlay teardown is required. Preserve the
                // existing fast path for standalone HID and non-AirPlay
                // arbitration so the first payload is not sacrificed.
                coordinatedVideoStreamId_ = streamId;
            }
        }
    }

    if (!requestActivation) {
        if (productMode && coordinator &&
            coordinator->ActiveSource() == CastSource::AirPlay) {
            return false;
        }
        return true;
    }

    // The callback is serialized by mediaDispatchMutex_, so doing the
    // coordinator teardown inline stalls both audio and video ingestion. Move
    // only the potentially blocking arbitration call to a worker. The
    // triggering payload is intentionally dropped; the next safe IDR/AU is
    // admitted after the worker publishes the new handoff fence.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // ReapFinishedHandoffThread() runs before the dispatch mutex is
        // acquired. A live worker means another handoff is already draining;
        // never join it (or start a second worker) from this callback.
        if (handoffThread_.joinable()) {
            return false;
        }
        ++handoffEpoch_;
        const auto epoch = handoffEpoch_;
        handoffThreadFinished_ = false;
        LogUtf8("Embedded Axent HID activation queued streamId=" +
            std::to_string(streamId) + " handoffEpoch=" + std::to_string(epoch) +
            " async=1");
        handoffThread_ = std::thread(
            [this, coordinator, streamId, handoffFromAirPlay,
             activationWithoutPreempt,
             activationCursorUs, activationSessionId = std::move(activationSessionId),
             epoch]() mutable {
                auto markFinished = [this]() {
                    std::lock_guard<std::mutex> doneLock(mutex_);
                    handoffThreadFinished_ = true;
                    cv_.notify_all();
                };
                {
                    std::unique_lock<std::mutex> stateLock(mutex_);
                    if (stopping_ || handoffEpoch_ != epoch) {
                        stateLock.unlock();
                        markFinished();
                        return;
                    }
                    // The worker owns the potentially blocking coordinator
                    // call, while the product FSM explicitly records that
                    // old-epoch media is being drained.  This state is only
                    // diagnostic/rejection policy; it never touches Gst.
                    handoffState_ = HandoffState::DrainingOldEpoch;
                }
                const auto start = std::chrono::steady_clock::now();
                const bool activated = !coordinator ||
                    coordinator->RequestActivate(
                        CastSource::Hid, L"embedded Axent video stream started");
                const auto elapsedUs = static_cast<std::uint64_t>(std::max<std::int64_t>(
                    0, std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - start).count()));
                std::deque<AxentMediaPayload> pendingVideo;
                std::shared_ptr<MediaLifecycleGate> pendingGate;
                std::shared_ptr<MediaCore> boundaryMediaCore;
                std::unique_lock<std::mutex> lock(mutex_);
                if (stopping_ || handoffEpoch_ != epoch ||
                    (!activationWithoutPreempt && activatingVideoStreamId_ != streamId)) {
                    lock.unlock();
                    markFinished();
                    return;
                }
                if (!activated) {
                    activatingVideoStreamId_ = 0;
                    handoffState_ = HandoffState::Failed;
                    ArmProductStopLatchLocked("arbitration-failure");
                    lock.unlock();
                    markFinished();
                    return;
                }

                if (activationWithoutPreempt) {
                    // No old source or branch is being drained. The payload
                    // that triggered this lightweight activation was already
                    // admitted through the normal path, so do not rebuild
                    // Gst or discard the first audio AU.
                    handoffState_ = HandoffState::Active;
                    lock.unlock();
                    markFinished();
                    return;
                }

                // Keep the draining fence active until MediaCore has queued
                // both branch resets. New callbacks arriving in this window
                // are discarded/classified by AuthorizeMediaPayload.
                handoffState_ = HandoffState::HandoffReady;

                // The cursor that triggered the handoff belongs to the old
                // source snapshot.  AirPlay teardown can take seconds, while
                // NT10 continues advancing its media clock.  Anchor the new
                // A/V boundary to the latest live cursor we observed during
                // that wait (or to a monotonic wall-clock estimate when no
                // newer video AU made it through the callback).  Otherwise
                // the new branches inherit a stale phase and spend their
                // first seconds chasing history.
                const auto saturatingAdd = [](std::uint64_t value,
                                               std::uint64_t delta) {
                    return value > std::numeric_limits<std::uint64_t>::max() - delta
                        ? std::numeric_limits<std::uint64_t>::max()
                        : value + delta;
                };
                const auto estimatedLiveCursorUs = activationCursorUs != 0
                    ? saturatingAdd(activationCursorUs, elapsedUs)
                    : 0ULL;
                const auto boundaryCursorUs = std::max(
                    estimatedLiveCursorUs, handoffLatestVideoCursor_);
                handoffBoundaryCursor_ = boundaryCursorUs;

                if (handoffFromAirPlay && boundaryCursorUs != 0) {
                    const auto cutoff = boundaryCursorUs;
                    audioResumeTrimActive_ = true;
                    audioResumeCutoffCursorUs_ = cutoff;
                    audioResumeSessionId_ = std::move(activationSessionId);
                    audioResumeTrimDrops_ = 0;
                    // The worker itself is the settle boundary. Do not add a
                    // second fixed 750 ms mute after AirPlay has stopped.
                    audioResumeTrimReleaseAt_ = std::chrono::steady_clock::now();
                    LogUtf8("Embedded Axent audio handoff trim armed activationCursor=" +
                        std::to_string(activationCursorUs) +
                        " latestCursor=" + std::to_string(handoffLatestVideoCursor_) +
                        " boundaryCursor=" + std::to_string(cutoff) +
                        " elapsedMs=" + std::to_string(elapsedUs / 1000ULL));
                }
                if (activated && !handoffPendingVideo_.empty()) {
                    pendingVideo = std::move(handoffPendingVideo_);
                    pendingGate = mediaLifecycleGate_;
                }
                if (activated) {
                    boundaryMediaCore = mediaCore_;
                }
                LogUtf8("Embedded Axent HID activation result streamId=" +
                    std::to_string(streamId) + " handoffEpoch=" +
                    std::to_string(epoch) + " activated=" +
                    (activated ? "1" : "0"));
                handoffState_ = HandoffState::ResettingBranches;
                lock.unlock();
                if (boundaryMediaCore) {
                    boundaryMediaCore->beginBackendBoundary(
                        epoch, "airplay-to-hid", boundaryCursorUs);
                }

                {
                    std::unique_lock<std::mutex> boundaryLock(mutex_);
                    if (stopping_ || handoffEpoch_ != epoch) {
                        boundaryLock.unlock();
                        markFinished();
                        return;
                    }
                    // Keyframes may have arrived while the backend queued
                    // its boundary. Merge that post-activation window into
                    // the replay set, then clear the shared deque so no old
                    // candidate can leak into a later generation.
                    while (!handoffPendingVideo_.empty()) {
                        pendingVideo.push_back(std::move(handoffPendingVideo_.front()));
                        handoffPendingVideo_.pop_front();
                    }
                    if (!pendingVideo.empty() && !pendingGate) {
                        pendingGate = mediaLifecycleGate_;
                    }
                    while (pendingVideo.size() > 2) {
                        pendingVideo.pop_front();
                    }
                    activatingVideoStreamId_ = 0;
                    coordinatedVideoStreamId_ = streamId;
                    handoffState_ = HandoffState::WaitingIDR;
                    handoffResetVideoEpoch_ = epoch;
                    handoffResetAudioEpoch_ = epoch;
                    if (handoffStartedAt_.time_since_epoch().count() != 0) {
                        handoffWaitMs_ = static_cast<std::uint64_t>(std::max<std::int64_t>(
                            0, std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - handoffStartedAt_).count()));
                    }
                    handoffReplayInProgress_ = !pendingVideo.empty();
                }
                for (const auto& video : pendingVideo) {
                    PushMediaPayload(video, pendingGate);
                }
                {
                    std::lock_guard<std::mutex> doneLock(mutex_);
                    handoffReplayInProgress_ = false;
                    if (handoffEpoch_ == epoch && !stopping_) {
                        if (handoffVideoReady_) {
                            handoffState_ = handoffAudioReady_
                                ? HandoffState::Active : HandoffState::WaitingAudio;
                        } else {
                            handoffState_ = HandoffState::WaitingIDR;
                        }
                    }
                    handoffThreadFinished_ = true;
                }
                cv_.notify_all();
            });
    }
    // The no-preemption path admits the triggering AU immediately; the
    // worker only updates source arbitration in the background.
    return activationWithoutPreempt;
}

EmbeddedAxentSource::MediaPayloadPushResult EmbeddedAxentSource::PushMediaPayload(
    const AxentMediaPayload& payload,
    const std::shared_ptr<MediaLifecycleGate>& expectedGate)
{
    // A previous handoff worker may have finished between media callbacks.
    // Reap only completed workers, before taking the dispatch mutex; a live
    // RequestActivate/ AirPlay teardown must never block media dispatch.
    ReapFinishedHandoffThread();
    const auto dispatchWaitStart = std::chrono::steady_clock::now();
    std::unique_lock<std::recursive_mutex> dispatchLock(mediaDispatchMutex_);
    const auto dispatchWaitMs = static_cast<std::uint64_t>(std::max<std::int64_t>(
        0, std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - dispatchWaitStart).count()));
    mediaDispatchLockWaitMs_.store(dispatchWaitMs, std::memory_order_relaxed);
    auto observedMax = mediaDispatchLockMaxWaitMs_.load(std::memory_order_relaxed);
    while (observedMax < dispatchWaitMs &&
           !mediaDispatchLockMaxWaitMs_.compare_exchange_weak(
               observedMax, dispatchWaitMs, std::memory_order_relaxed,
               std::memory_order_relaxed)) {
    }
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
    if (!pathMatches) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++mediaLifecycleStaleFrameDrops_;
        return MediaPayloadPushResult::Processed;
    }
    if (lifecycleGate) {
        const auto disposition = lifecycleGate->classify(payloadKey, payloadKind);
        if (disposition == MediaLifecycleGate::FrameDisposition::PendingOwnerAck) {
            return MediaPayloadPushResult::PendingOwnerAck;
        }
        if (disposition == MediaLifecycleGate::FrameDisposition::Stale) {
            std::lock_guard<std::mutex> lock(mutex_);
            ++mediaLifecycleStaleFrameDrops_;
            return MediaPayloadPushResult::Processed;
        }
    }
    if (!AuthorizeMediaPayload(payload)) {
        return MediaPayloadPushResult::Processed;
    }

    MediaPayloadSink sink;
    MediaCore* mediaCore = nullptr;
    std::shared_ptr<nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime>
        unifiedPresentation;
    std::optional<nearcast::media::EncodedMediaDescriptor> streamToOpen;
    std::optional<std::pair<nearcast::media::EncodedMediaKind,
                            nearcast::media::EncodedStreamKey>> streamToClose;
    std::optional<std::pair<nearcast::media::EncodedMediaKind, std::uint32_t>>
        streamToCloseLegacy;
    std::optional<axent::MediaStreamDescriptor> lifecycleDescriptor;
    bool enableRendererForVideoStream = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sink = mediaPayloadSink_;
        mediaCore = mediaCore_.get();
        unifiedPresentation = unifiedPresentation_;
        // Capture the key that was active before publishing this payload.
        // A device may reuse a stream id for a new generation; overwriting
        // delivered*StreamKey_ before preparing the close command would make
        // the id-only compatibility overload close the replacement instead
        // of the old generation.
        const auto previousDeliveredVideoKey = deliveredVideoStreamKey_;
        const auto previousDeliveredAudioKey = deliveredAudioStreamKey_;
        if (payload.kind == nearcast::media::EncodedMediaKind::Video) {
            if (cachedVideoDescriptor_.has_value()) {
                if (!DescriptorMatchesPayload(*cachedVideoDescriptor_, payload)) {
                    ++mediaLifecycleCodecMismatchDrops_;
                    return MediaPayloadPushResult::Processed;
                }
                lifecycleDescriptor = cachedVideoDescriptor_;
            } else if (!payload.codec.empty() && payload.codec != "h264") {
                // A legacy stream without an Opened descriptor is only
                // compatible with the historical H.264 contract. Never infer
                // H.265 from payload bytes or an unknown lifecycle.
                ++mediaLifecycleCodecMismatchDrops_;
                return MediaPayloadPushResult::Processed;
            }
            // Validate the immutable descriptor before advancing any product
            // "opened/delivered" state.  A lifecycle event can be malformed
            // even though its codec/key matches the payload; accepting the
            // stream id first would then suppress every later open attempt
            // while MediaCore has no usable decoder contract.
            const auto candidateDescriptor = MakeEncodedMediaDescriptor(
                payload,
                options_,
                lifecycleDescriptor.has_value() ? &*lifecycleDescriptor : nullptr);
            if (!nearcast::media::ResolveVideoStreamContract(candidateDescriptor).has_value()) {
                ++mediaLifecycleCodecMismatchDrops_;
                LogUtf8("Embedded Axent rejected video payload contract before open streamId=" +
                    std::to_string(payload.stream.key.streamId) +
                    " generation=" + std::to_string(payload.stream.key.generation) +
                    " codec=" + candidateDescriptor.codec +
                    " transport=" + candidateDescriptor.transportFormat +
                    " alignment=" + candidateDescriptor.alignment +
                    " reorderDepth=" + std::to_string(candidateDescriptor.reorderDepth));
                return MediaPayloadPushResult::Processed;
            }
            deliveredVideoStreamKey_ = payloadKey;
            if (videoResumeStreamKey_.has_value() &&
                *videoResumeStreamKey_ == payloadKey && payload.isKeyFrame()) {
                videoResumeStreamKey_.reset();
            }
        } else {
            if (cachedAudioDescriptor_.has_value() &&
                DescriptorMatchesPayload(*cachedAudioDescriptor_, payload)) {
                lifecycleDescriptor = cachedAudioDescriptor_;
            }
            deliveredAudioStreamKey_ = payloadKey;
        }
        if (mediaCore != nullptr && payload.stream.key.streamId != 0) {
            std::uint32_t& openedStreamId =
                payload.kind == nearcast::media::EncodedMediaKind::Audio
                    ? openedAudioStreamId_
                    : openedVideoStreamId_;
            if (openedStreamId != payload.stream.key.streamId) {
                if (openedStreamId != 0) {
                    std::optional<nearcast::media::EncodedStreamKey> previousKey;
                    if (payload.kind == nearcast::media::EncodedMediaKind::Video) {
                        if (previousDeliveredVideoKey.has_value() &&
                            previousDeliveredVideoKey->stream_id == openedStreamId) {
                            previousKey = ToEncodedStreamKey(*previousDeliveredVideoKey);
                        } else if (cachedVideoDescriptor_.has_value() &&
                                   cachedVideoDescriptor_->key.stream_id == openedStreamId) {
                            previousKey = ToEncodedStreamKey(cachedVideoDescriptor_->key);
                        }
                    } else {
                        if (previousDeliveredAudioKey.has_value() &&
                            previousDeliveredAudioKey->stream_id == openedStreamId) {
                            previousKey = ToEncodedStreamKey(*previousDeliveredAudioKey);
                        } else if (cachedAudioDescriptor_.has_value() &&
                                   cachedAudioDescriptor_->key.stream_id == openedStreamId) {
                            previousKey = ToEncodedStreamKey(cachedAudioDescriptor_->key);
                        }
                    }
                    if (previousKey.has_value()) {
                        streamToClose = std::make_pair(payload.kind, *previousKey);
                    } else {
                        // Keep the old id-only behavior for legacy payloads
                        // that predate lifecycle descriptors and have not yet
                        // delivered a key. It is a last-resort compatibility
                        // path; all lifecycle-driven closes carry generation.
                        streamToCloseLegacy = std::make_pair(payload.kind, openedStreamId);
                    }
                }
                streamToOpen = MakeEncodedMediaDescriptor(
                    payload,
                    options_,
                    lifecycleDescriptor.has_value() ? &*lifecycleDescriptor : nullptr);
                openedStreamId = payload.stream.key.streamId;
                if (payload.kind == nearcast::media::EncodedMediaKind::Video &&
                    rendererWaitingForVideoStream_) {
                    rendererWaitingForVideoStream_ = false;
                    enableRendererForVideoStream = true;
                }
            }
        }
    }

    if (mediaCore) {
        if (streamToClose.has_value()) {
            mediaCore->closeStream(streamToClose->first, streamToClose->second);
        } else if (streamToCloseLegacy.has_value()) {
            mediaCore->closeStream(
                streamToCloseLegacy->first, streamToCloseLegacy->second);
        }
        if (streamToOpen.has_value()) {
            if (enableRendererForVideoStream) {
                LogUtf8("Embedded Axent video stream detected; enabling MediaCore renderer auto-start");
                mediaCore->setRendererAutoStartEnabled(true);
            }
            LogUtf8(std::string("Embedded Axent opening MediaCore ") +
                MediaKindName(streamToOpen->kind) +
                " streamId=" + std::to_string(streamToOpen->key.streamId) +
                " codec=" + streamToOpen->codec +
                (streamToOpen->kind == nearcast::media::EncodedMediaKind::Video
                    ? " frameRate=" + std::to_string(streamToOpen->frameRate)
                    : std::string{}));
            mediaCore->openStream(*streamToOpen);
        }
        mediaCore->pushFrame(payload.kind, payload.stream);
    }
    if (unifiedPresentation) {
        const auto route = unifiedPresentation->Submit(payload.kind, payload.stream);
        if (route != nearcast::media::gstreamer::presentation::HidUnifiedRouteStatus::Routed &&
            route != nearcast::media::gstreamer::presentation::
                HidUnifiedRouteStatus::AwaitingSafeKeyFrame) {
            LogUtf8("Embedded Axent Unified presentation rejected media streamId=" +
                std::to_string(payload.stream.key.streamId) +
                " generation=" + std::to_string(payload.stream.key.generation),
                Log::LogLevel::Warn);
        }
    }
    if (sink) {
        sink(payload);
    }
    return MediaPayloadPushResult::Processed;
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
    audioResumeTrimActive_ = false;
    audioResumeCutoffCursorUs_ = 0;
    audioResumeSessionId_.clear();
    audioResumeTrimDrops_ = 0;
    audioResumeTrimReleaseAt_ = {};
}

void EmbeddedAxentSource::ResetKeyFrameRequestSessionStateLocked()
{
    // StartMediaCoreLocked() is reached only while constructing a freshly
    // acquired physical Axent media path.  Capability and scheduling latches
    // from its predecessor must not suppress recovery requests in this
    // session, whereas the counters remain lifetime diagnostics.
    ++sourceEpoch_;
    pendingAutoKeyFrameRequest_.reset();
    pendingLifecycleKeyFrameRequest_.reset();
    submittingAutoKeyFrameRequest_.reset();
    inFlightAutoKeyFrameRequest_.reset();
    ++autoKeyFrameWakeGeneration_;
    lastAutoKeyFrameRequest_ = {};
    suppressAutoKeyFrameUntil_ = {};
    lastAutoRecoveryId_ = 0;
    autoKeyFrameUnsupported_ = false;
    autoKeyFrameCatchUpPending_ = false;
}

void EmbeddedAxentSource::UpdateStatsOverlay() const
{
    for (;;) {
        std::shared_ptr<axent::MediaConsumer> mediaConsumer;
        axent::MediaSubscriptionPtr mediaSubscription;
        std::shared_ptr<MediaCore> mediaCore;
        std::uint64_t sourceEpoch = 0;
        std::string sessionId;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            mediaConsumer = mediaConsumer_;
            mediaSubscription = mediaSubscription_;
            mediaCore = mediaCore_;
            sourceEpoch = sourceEpoch_;
            sessionId = lease_.session_id;
        }
        if (!mediaCore) {
            return;
        }

        const auto bridgeStats = bridge_.Stats();
        const auto relayStats = mediaConsumer ? mediaConsumer->stats() : axent::MediaRelayStats{};
        const auto subscriptionStats = mediaSubscription
            ? mediaSubscription->stats()
            : axent::MediaDeliveryStats{};
        const auto transport = host_.transport_diagnostics();
        const auto coreStats = mediaCore->stats();
        const auto coreOptions = mediaCore->flowOptions();
        const auto videoQueueLimitFrames = mediaCore->maxVideoFrames();
        const bool muted = mediaCore->isMuted();

        std::string overlayText;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (sourceEpoch_ != sourceEpoch || lease_.session_id != sessionId ||
                mediaConsumer_.get() != mediaConsumer.get() ||
                mediaSubscription_.get() != mediaSubscription.get() || mediaCore_.get() != mediaCore.get()) {
                continue;
            }
            overlayText = UpdateStatsOverlaySnapshotLocked(
                bridgeStats, relayStats, subscriptionStats, transport, coreStats,
                coreOptions, videoQueueLimitFrames, muted);
        }
        // Renderer/UI state is an external subsystem.  Apply the already
        // assembled text only after releasing EmbeddedAxentSource::mutex_ so
        // renderer callbacks cannot form a reverse lock order.
        if (!overlayText.empty()) {
            mediaCore->setStatsOverlayExtraText(std::move(overlayText));
        }
        return;
    }
}

std::string EmbeddedAxentSource::UpdateStatsOverlaySnapshotLocked(
    const AxentMediaBridgeStats& bridgeStats,
    const axent::MediaRelayStats& relayStats,
    const axent::MediaDeliveryStats& subscriptionStats,
    const axent::TransportDiagnostics& transport,
    const MediaCoreStats& coreStats,
    const MediaCoreOptions& coreOptions,
    std::uint32_t videoQueueLimitFrames,
    bool muted) const
{
    if (!mediaCore_) {
        return {};
    }

    const auto deviceHealth = DeviceHealthLocked();
    const std::uint64_t hidReadErrors = std::max(deviceHealth.readErrors, transport.read_errors);
    const std::uint64_t hidWriteErrors = std::max(deviceHealth.writeErrors, transport.write_errors);
    const std::uint64_t hidDroppedReportIds = std::max(deviceHealth.droppedReportIds, transport.dropped_reports);
    const std::string videoQueueLimitText = coreOptions.maxVideoFrames == 0
        ? std::string("auto(") + std::to_string(videoQueueLimitFrames) + ")"
        : std::to_string(videoQueueLimitFrames);
    std::ostringstream status;
    status << "backend cfg=" << coreStats.configuredRenderBackend
           << " eff=" << coreStats.effectiveRenderBackend;
    if (!coreStats.fallbackReason.empty()) {
        status << " fb=" << ShortOverlayText(coreStats.fallbackReason, 20);
    }
    status << "\n";
    status << "A/V cursor input/playout V-A "
           << (coreStats.hasInputAvDelta
                   ? FormatDurationUs(coreStats.inputAvDeltaUs) : "--") << "/"
           << (coreStats.hasPlayoutAvDelta
                   ? FormatDurationUs(coreStats.playoutAvDeltaUs) : "--") << "\n"
           << "A phase buffer/drift/error "
           << (coreStats.hasAudioBuffered
                   ? FormatDurationMs(static_cast<double>(coreStats.audioBufferedMs)) : "--");
    if (coreStats.audioClockStatsValid) {
        status << "/" << FormatCompactSigned(coreStats.audioClockDriftPpm, "ppm");
    } else if (coreStats.audioMasterFallback) {
        status << "/-- fallback";
    } else {
        status << "/--";
    }
    status << "/" << FormatCompactSigned(coreStats.audioPhaseErrorMs, "ms") << "\n"
           << "A PLL state/corr "
           << (coreStats.audioClockState.empty() ? "--" : coreStats.audioClockState)
           << "/" << FormatCompactSigned(coreStats.audioRateCorrectionPpm, "ppm") << "\n"
           << "A queue ms core/feeder/appsrc/gst "
           << coreStats.audioCoreQueueMs << "/"
           << coreStats.audioFeederQueueMs << "/"
           << coreStats.audioAppsrcQueueMs << "/"
           << coreStats.audioGstQueueMs
           << " gap=" << (coreStats.audioGapReason.empty() ? "--" : coreStats.audioGapReason)
           << "\n"
           << "A queue buf app/enc " << coreStats.audioAppsrcLevelBuffers << "/"
           << coreStats.audioQueueLevelBuffers
           << " bp/iDrop/sDrop=" << coreStats.audioBackpressure << "/"
           << coreStats.audioIngressDrops << "/"
           << coreStats.audioSinkDropped << "\n"
           << "A sink buf/lat "
           << (coreStats.audioSinkStatsValid
                   ? std::to_string(std::max<std::int64_t>(0, coreStats.audioSinkBufferTimeUs) / 1000)
                   : "--")
           << "/"
           << (coreStats.audioSinkStatsValid
                   ? std::to_string(std::max<std::int64_t>(0, coreStats.audioSinkLatencyTimeUs) / 1000)
                   : "--")
           << "ms mute/delay=" << (muted ? "on" : "off") << "/"
           << coreStats.audioDelayMs << "ms\n"
           << "A segment id/action " << coreStats.audioSegmentId << "/"
           << (coreStats.audioRecoveryAction.empty()
                   ? "--" : coreStats.audioRecoveryAction)
           << " catch/drop=" << coreStats.audioCatchupCount << "/"
           << coreStats.audioCatchupDroppedAu << "\n";
    const auto pipelineTotalMs = coreStats.sourceToSubmitMs +
        coreStats.submitToDecodeMs + coreStats.decodeToPresentMs;
    status << "V latency s>s/s>d/d>p " << coreStats.sourceToSubmitMs << "/"
           << coreStats.submitToDecodeMs << "/"
           << coreStats.decodeToPresentMs << "ms\n"
           << "V latency total " << pipelineTotalMs << "ms\n"
           << "V latency p95 decode/present/interval " << coreStats.decodeMs.p95 << "/"
           << coreStats.presentCallMs.p95 << "/" << coreStats.presentIntervalMs.p95 << "ms\n";
    status << "queue core frames/limit " << coreStats.currentVideoQueueFrames << "/"
           << videoQueueLimitText << " "
           << (coreStats.currentVideoQueueBytes / 1024ULL) << "KB\n"
           << "queue app/decoded/ready " << coreStats.backendQueuedBuffers << "/"
           << coreStats.decodedQueueDepth << "/" << coreStats.presentReadyDepth << "\n"
           << "queue age now/front/span " << coreStats.queueLatencyMs << "/"
           << coreStats.frontQueueAgeMs << "/" << coreStats.queueSpanMs << "ms\n"
           << "queue drops queued/late/resync " << coreStats.videoQueueDropped << "/"
           << coreStats.videoLateDropped << "/" << coreStats.videoResyncs << "\n";
    status << "keyframe request auto/control/fail " << autoKeyFrameRequests_ << "/"
           << controlKeyFrameRequests_ << "/" << keyFrameRequestFailures_;
    if (inFlightAutoKeyFrameRequest_.has_value()) {
        status << " inflight";
    } else if (pendingAutoKeyFrameRequest_.has_value()) {
        status << " pending";
    }
    if (autoKeyFrameUnsupported_) {
        status << " unsupported";
    }
    status << "\n";
    status << "stream reopen/close V="
           << (mediaLifecycleVideoOpened_ == 0 ? 0 : mediaLifecycleVideoOpened_ - 1)
           << "/"
           << (mediaLifecycleAudioOpened_ == 0 ? 0 : mediaLifecycleAudioOpened_ - 1)
           << " close=" << mediaLifecycleVideoClosed_
           << "/" << mediaLifecycleAudioClosed_ << "\n";
    status << "==== HID ====\n";
    status << "hid open/queued " << (transport.open ? "yes" : "no") << "/"
           << transport.queued_reports << "\n"
           << "hid errors r/w/drop " << hidReadErrors << "/" << hidWriteErrors << "/"
           << hidDroppedReportIds << "\n"
           << "hid cleanups/reconnects " << deviceHealth.disconnectCleanups << "/"
           << deviceHealth.reconnects << "\n"
           << "plug removals/arrivals " << deviceHealth.plugRemovals << "/"
           << deviceHealth.plugArrivals << " iface " << deviceHealth.hotplugRemovals << "/"
           << deviceHealth.hotplugArrivals << "\n";
    status << "push queue/drop " << FormatCompactCount(subscriptionStats.queued_frames)
           << "/" << FormatCompactCount(subscriptionStats.dropped_frames)
           << " recv/deliv " << FormatCompactCount(subscriptionStats.received_frames)
           << "/" << FormatCompactCount(subscriptionStats.delivered_frames) << "\n"
           << "relay queue/drop " << FormatCompactCount(relayStats.queued_frames)
           << "/" << FormatCompactCount(relayStats.dropped_frames)
           << " pub/read " << FormatCompactCount(relayStats.published_frames)
           << "/" << FormatCompactCount(relayStats.read_frames) << "\n";
    status << "==== AIRPLAY ====\n";
    std::string airPlayText = FormatAirPlayOverlayText(airPlayOverlayStatus_);
    status << airPlayText << "\n";
    status << "==== VERSION ====\n"
           << "NearCast " << Narrow(NEARCAST_VERSION) << "\n"
           << "UxPlay " << Narrow(NEARCAST_UXPLAY_GIT_SHA) << "\n"
           << "Axent " << Narrow(NEARCAST_AXENT_GIT_SHA) << "\n"
           << "AXTP runtime " << Narrow(NEARCAST_AXTP_RUNTIME_GIT_SHA);

    return status.str();
}

void EmbeddedAxentSource::LogRuntimeStats(std::chrono::steady_clock::time_point now)
{
    // Take only stable object pointers and the bridge snapshot while holding
    // the source mutex.  Shutdown joins the MediaLoop before destroying these
    // objects, so the pointers remain valid for this worker's collection
    // phase.  In particular, do not hold mutex_ while renderer/WASAPI or
    // transport diagnostics acquire their own locks.
    std::shared_ptr<axent::MediaConsumer> mediaConsumer;
    axent::MediaSubscriptionPtr mediaSubscription;
    std::shared_ptr<MediaCore> mediaCore;
    std::uint64_t sourceEpoch = 0;
    std::string sessionId;
    std::string deviceId;
    RuntimeStatsSnapshotResult snapshotResult;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        mediaConsumer = mediaConsumer_;
        mediaSubscription = mediaSubscription_;
        mediaCore = mediaCore_;
        sourceEpoch = sourceEpoch_;
        sessionId = lease_.session_id;
        deviceId = lease_.device_id;
    }

    const auto bridgeStats = bridge_.Stats();
    const auto relayStats = mediaConsumer
        ? mediaConsumer->stats()
        : axent::MediaRelayStats{};
    const auto subscriptionStats = mediaSubscription
        ? mediaSubscription->stats()
        : axent::MediaDeliveryStats{};
    const auto transport = deviceId.empty()
        ? axent::TransportDiagnostics{}
        : host_.transport_diagnostics(deviceId);
    MediaCoreStats coreStats;
    MediaCoreOptions coreOptions;
    std::uint32_t videoQueueLimitFrames = 0;
    bool muted = true;
    if (mediaCore != nullptr) {
        coreStats = mediaCore->stats();
        coreOptions = mediaCore->flowOptions();
        videoQueueLimitFrames = mediaCore->maxVideoFrames();
        muted = mediaCore->isMuted();
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (sourceEpoch_ != sourceEpoch || lease_.session_id != sessionId ||
            lease_.device_id != deviceId ||
            mediaConsumer_.get() != mediaConsumer.get() ||
            mediaSubscription_.get() != mediaSubscription.get() || mediaCore_.get() != mediaCore.get()) {
            return;
        }
        snapshotResult = LogRuntimeStatsSnapshotLocked(
            now,
            bridgeStats,
            relayStats,
            subscriptionStats,
            transport,
            coreStats,
            coreOptions,
            videoQueueLimitFrames,
            muted);
    }
    // Diagnostics sinks and renderer/UI state are external subsystems.  File
    // logging can block on I/O just like a renderer stats call can block on a
    // worker, so both handoffs happen only after releasing mutex_.
    if (!snapshotResult.terminalEventLogText.empty()) {
        LogUtf8(snapshotResult.terminalEventLogText);
    }
    if (!snapshotResult.runtimeStatsLogText.empty()) {
        LogUtf8(
            snapshotResult.runtimeStatsLogText,
            snapshotResult.runtimeStatsDebug ? Log::LogLevel::Debug : Log::LogLevel::Info,
            Log::LogCategory::Hid);
    }

    // The recorder is opt-in and diagnostics-only.  Its snapshot is assembled
    // exclusively from the stable copies above, and file I/O occurs here only
    // after mutex_ has been released.  Recording failure cannot affect media.
    static auto evidenceRecorder =
        nearcast::verification::PresentationEvidenceRecorder::FromEnvironment();
    if (evidenceRecorder.enabled()) {
        nearcast::verification::PresentationEvidenceSnapshot evidence;
        evidence.monotonicObservationUs =
            std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
        evidence.sourceEpoch = sourceEpoch;
        evidence.sessionId = sessionId;
        evidence.deviceId = deviceId;
        evidence.values = {
            {"backendSessionSerial", coreStats.backendSessionSerial},
            {"backendHandoffEpoch", coreStats.backendHandoffEpoch},
            {"configuredBackend", coreStats.configuredRenderBackend},
            {"effectiveBackend", coreStats.effectiveRenderBackend},
            {"videoCodec", coreStats.videoCodec},
            {"gstreamerVersion", coreStats.gstreamerVersion},
            {"playoutLeadMs", coreStats.gstreamerPlayoutDelayMs},
            {"pipelineState", coreStats.pipelineState},
            {"videoPipelineState", coreStats.videoPipelineState},
            {"audioPipelineState", coreStats.audioPipelineState},
            {"videoInputFrames", coreStats.backendVideoInput},
            {"videoSubmittedFrames", coreStats.backendVideoSubmitted},
            {"videoDecodedFrames", coreStats.backendVideoDecoded},
            {"videoSinkFrames", coreStats.backendVideoSink},
            {"videoPresentedFrames", coreStats.backendVideoPresented},
            {"videoInputFps", coreStats.backendVideoRatesValid
                ? nlohmann::json(coreStats.inputFps) : nlohmann::json(nullptr)},
            {"videoSubmitFps", coreStats.backendVideoRatesValid
                ? nlohmann::json(coreStats.submitFps) : nlohmann::json(nullptr)},
            {"videoDecodeFps", coreStats.backendVideoRatesValid
                ? nlohmann::json(coreStats.decodeFps) : nlohmann::json(nullptr)},
            {"videoSinkFps", coreStats.backendVideoRatesValid
                ? nlohmann::json(coreStats.sinkFps) : nlohmann::json(nullptr)},
            {"videoPresentFps", coreStats.backendVideoRatesValid
                ? nlohmann::json(coreStats.renderFps) : nlohmann::json(nullptr)},
            {"sourceToSubmitMs", coreStats.sourceToSubmitMs},
            {"submitToDecodeMs", coreStats.submitToDecodeMs},
            {"decodeToPresentMs", coreStats.decodeToPresentMs},
            {"videoQueueFrames", coreStats.currentVideoQueueFrames},
            {"videoQueueBytes", coreStats.currentVideoQueueBytes},
            {"videoQueueHighWaterFrames", coreStats.maxVideoQueueFrames},
            {"videoQueueHighWaterBytes", coreStats.maxVideoQueueBytes},
            {"videoBackpressure", coreStats.appsrcBackpressure},
            {"videoQueueDrops", coreStats.videoQueueDropped},
            {"videoLateDrops", coreStats.videoLateDropped},
            {"videoRecoveries", coreStats.recoveries},
            {"lastVideoSourceTimestampUs", coreStats.lastBackendVideoSourceTimestampUs},
            {"lastVideoSubmittedPtsNs", coreStats.lastBackendVideoPtsNs},
            {"lastVideoPresentedPtsNs", coreStats.lastBackendPresentedPtsNs},
            {"decodeLatency", {
                {"samples", coreStats.decodeMs.samples},
                {"p50Ms", coreStats.decodeMs.p50},
                {"p95Ms", coreStats.decodeMs.p95},
                {"p99Ms", coreStats.decodeMs.p99},
            }},
            {"presentLatency", {
                {"samples", coreStats.presentCallMs.samples},
                {"p50Ms", coreStats.presentCallMs.p50},
                {"p95Ms", coreStats.presentCallMs.p95},
                {"p99Ms", coreStats.presentCallMs.p99},
            }},
            {"presentInterval", {
                {"samples", coreStats.presentIntervalMs.samples},
                {"p50Ms", coreStats.presentIntervalMs.p50},
                {"p95Ms", coreStats.presentIntervalMs.p95},
                {"p99Ms", coreStats.presentIntervalMs.p99},
            }},
            {"lastVideoMediaUs", coreStats.lastVideoMediaUs},
            {"lastPresentedVideoMediaUs", coreStats.hasPresentedVideoMedia
                ? nlohmann::json(coreStats.lastPresentedVideoMediaUs) : nlohmann::json(nullptr)},
            {"lastAudioMediaUs", coreStats.lastAudioMediaUs},
            {"avDeltaUs", coreStats.hasAvDelta
                ? nlohmann::json(coreStats.lastAvDeltaUs) : nlohmann::json(nullptr)},
            {"playoutAvDeltaUs", coreStats.hasPlayoutAvDelta
                ? nlohmann::json(coreStats.playoutAvDeltaUs) : nlohmann::json(nullptr)},
            {"audioInputFrames", coreStats.backendAudioInput},
            {"audioSubmittedFrames", coreStats.backendAudioSubmitted},
            {"audioDecodedFrames", coreStats.backendAudioDecoded},
            {"audioSinkFrames", coreStats.backendAudioSink},
            {"audioInputFps", coreStats.backendAudioRatesValid
                ? nlohmann::json(coreStats.audioInputFps) : nlohmann::json(nullptr)},
            {"audioSubmitFps", coreStats.backendAudioRatesValid
                ? nlohmann::json(coreStats.audioSubmitFps) : nlohmann::json(nullptr)},
            {"audioDecodeFps", coreStats.backendAudioRatesValid
                ? nlohmann::json(coreStats.audioDecodeFps) : nlohmann::json(nullptr)},
            {"audioSinkFps", coreStats.backendAudioRatesValid
                ? nlohmann::json(coreStats.audioSinkFps) : nlohmann::json(nullptr)},
            {"audioSinkRendered", coreStats.audioSinkRendered},
            {"audioSinkDropped", coreStats.audioSinkDropped},
            {"audioCoreQueueMs", coreStats.audioCoreQueueMs},
            {"audioFeederQueueMs", coreStats.audioFeederQueueMs},
            {"audioAppsrcQueueMs", coreStats.audioAppsrcQueueMs},
            {"audioGstQueueMs", coreStats.audioGstQueueMs},
            {"audioPhaseDebtMs", coreStats.audioSourcePhaseDebtMs},
            {"audioPhaseErrorMs", coreStats.audioPhaseErrorMs},
            {"audioRateEstimatePpm", coreStats.audioRateEstimatePpm},
            {"audioRateCorrectionPpm", coreStats.audioRateCorrectionPpm},
            {"audioRephaseCount", coreStats.audioRephaseCount},
            {"audioCatchupCount", coreStats.audioCatchupCount},
            {"audioGapReason", coreStats.audioGapReason},
            {"audioRecoveryAction", coreStats.audioRecoveryAction},
            {"audioSegmentId", coreStats.audioSegmentId},
            {"audioSinkBufferTimeUs", coreStats.audioSinkStatsValid
                ? nlohmann::json(coreStats.audioSinkBufferTimeUs) : nlohmann::json(nullptr)},
            {"audioSinkLatencyTimeUs", coreStats.audioSinkStatsValid
                ? nlohmann::json(coreStats.audioSinkLatencyTimeUs) : nlohmann::json(nullptr)},
            {"pipelineMemoryType", coreStats.pipelineMemoryType},
            {"pipelineGpuAdapter", coreStats.pipelineGpuAdapter},
            {"pipelineGpuAdapterLuid", coreStats.pipelineGpuAdapterLuid},
            {"gpuMemoryBudgetBytes", coreStats.gpuMemoryBudgetBytes},
            {"gpuMemoryUsageBytes", coreStats.gpuMemoryUsageBytes},
            {"fallbackReason", coreStats.fallbackReason},
            {"deviceRemovedReason", coreStats.deviceRemovedReason},
            {"transportOpen", transport.open},
            {"activeVideoStreamId", transport.active_video_stream_id},
            {"activeAudioStreamId", transport.active_audio_stream_id},
            {"transportReadErrors", transport.read_errors},
            {"transportWriteErrors", transport.write_errors},
            {"transportDroppedReports", transport.dropped_reports},
            {"bridgeVideoFrames", bridgeStats.videoFrames},
            {"bridgeAudioFrames", bridgeStats.audioFrames},
        };
        (void)evidenceRecorder.Record(evidence);
    }
    if (mediaCore && !snapshotResult.overlayText.empty()) {
        mediaCore->setStatsOverlayExtraText(std::move(snapshotResult.overlayText));
    }
}

EmbeddedAxentSource::RuntimeStatsSnapshotResult
EmbeddedAxentSource::LogRuntimeStatsSnapshotLocked(
    std::chrono::steady_clock::time_point now,
    const AxentMediaBridgeStats& bridgeStats,
    const axent::MediaRelayStats& relayStats,
    const axent::MediaDeliveryStats& subscriptionStats,
    const axent::TransportDiagnostics& transport,
    const MediaCoreStats& coreStats,
    const MediaCoreOptions& coreOptions,
    std::uint32_t videoQueueLimitFrames,
    bool muted)
{
    RuntimeStatsSnapshotResult result;
    const char* deliveryMode = mediaSubscription_ ? "push" : (mediaConsumer_ ? "relay" : "off");
    const char* subscriptionDispatch =
        SubscriptionDispatchName(options_.mediaDeliveryMode, mediaSubscription_ != nullptr);
    // Key-frame requests are now generated by MediaCore's IDR recovery state
    // machine.  Do not infer a request from queue age/key-frame silence here:
    // that old heuristic caused duplicate RPCs and made queue span alone a
    // recovery trigger.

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
        result.overlayText = UpdateStatsOverlaySnapshotLocked(
            bridgeStats,
            relayStats,
            subscriptionStats,
            transport,
            coreStats,
            coreOptions,
            videoQueueLimitFrames,
            muted);
        return result;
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
        result.terminalEventLogText = eventLine.str();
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
    result.overlayText = UpdateStatsOverlaySnapshotLocked(
        bridgeStats,
        relayStats,
        subscriptionStats,
        transport,
        coreStats,
        coreOptions,
        videoQueueLimitFrames,
        muted);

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
        std::ostringstream deviceCodecList;
        for (std::size_t i = 0; i < transport.device_video_codecs.size(); ++i) {
            if (i != 0) deviceCodecList << ',';
            deviceCodecList << transport.device_video_codecs[i];
        }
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
             << " hidReadBytes=" << transport.read_bytes
             << " hidWriteBytes=" << transport.write_bytes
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
             << " probeMode=" << axent::session_probe_mode_name(transport.effective_probe_mode)
             << " probeIntervalMs=" << transport.negotiated_heartbeat_interval_ms
             << " heartbeatAttempt/Ack/Timeout=" << transport.heartbeat_attempts << "/"
             << transport.heartbeat_acks << "/" << transport.heartbeat_timeouts
             << " openedStreamsV/A=" << openedVideoStreamId_ << "/" << openedAudioStreamId_
             << " videoDeviceCaps=" << (deviceCodecList.str().empty()
                 ? std::string("<none>") : deviceCodecList.str())
             << " videoCodecReq/Neg=" << transport.requested_video_codec << "/"
             << transport.negotiated_video_codec
             << " videoOpenCodec=" << transport.video_open_request_codec
             << " videoDecodeCodec=" << transport.video_decode_codec
             << " videoDecodeBypass="
             << (transport.video_codec_decode_bypassed ? "true" : "false")
             << " videoCapsBypassed="
             << (transport.video_codec_capabilities_bypassed ? "true" : "false")
             << " videoCapsStatus=" << transport.video_capabilities_last_status
             << " videoCapsError=" << (transport.video_capabilities_last_error.empty()
                 ? std::string("<none>") : transport.video_capabilities_last_error)
             << " videoOpenAttempts=" << transport.video_open_stream_attempts
             << " videoOpenStatus=" << transport.video_open_last_status
             << " videoOpenError=" << (transport.video_open_last_error.empty()
                 ? std::string("<none>") : transport.video_open_last_error)
             << " videoOpenParams=" << (transport.video_open_last_request.empty()
                 ? std::string("<none>") : transport.video_open_last_request)
             << " coreRecvV/A=" << coreStats.videoReceived << "/" << coreStats.audioReceived
             << " coreDeliverV/A=" << coreStats.videoDelivered << "/" << coreStats.audioDelivered
             << " coreDropQueue/Late=" << coreStats.videoQueueDropped << "/" << coreStats.videoLateDropped
             << " coreResyncs=" << coreStats.videoResyncs
             << " keyFrames=" << coreStats.videoKeyframes
             << " keyReqAuto/Ctrl/Fail=" << autoKeyFrameRequests_ << "/"
             << controlKeyFrameRequests_ << "/" << keyFrameRequestFailures_
             << " keyReqPending/Inflight="
             << (pendingAutoKeyFrameRequest_.has_value() ? "true" : "false") << "/"
             << (inFlightAutoKeyFrameRequest_.has_value() ? "true" : "false")
             << " keyReqTimeout/Cancel/Dedupe/Expired="
             << autoKeyFrameRequestTimeouts_ << "/"
             << autoKeyFrameRequestCancellations_ << "/"
             << autoKeyFrameRequestDeduplicated_ << "/"
             << autoKeyFrameRequestExpired_
             << " keyReqUnsupported=" << (autoKeyFrameUnsupported_ ? "true" : "false")
             << " queueFrames=" << coreStats.currentVideoQueueFrames
             << " queueBytes=" << coreStats.currentVideoQueueBytes
             << " queueLatencyMs=" << coreStats.queueLatencyMs
             << " frontQueueAgeMs=" << coreStats.frontQueueAgeMs
             << " frontLateMs=" << coreStats.frontLateMs
             << " queueSpanMs=" << coreStats.queueSpanMs
             << " lastVideoAgeMs=" << coreStats.lastVideoAgeMs
             << " lastAudioAgeMs=" << coreStats.lastAudioAgeMs
             << " audioDelayMs=" << coreStats.audioDelayMs
             << " audioDelayActualMs=" << coreStats.audioDelayActualMs
             << " audioDelayBufferedMs=" << coreStats.audioDelayBufferedMs
             << " audioDelayBacklogMs=" << coreStats.audioDelayBacklogMs
             << " audioClockState=" << coreStats.audioClockState
             << " audioPhaseErrorMs=" << coreStats.audioPhaseErrorMs
             << " audioRateCorrectionPpm=" << coreStats.audioRateCorrectionPpm
             << " audioQueueMs=" << coreStats.audioCoreQueueMs << "/"
             << coreStats.audioFeederQueueMs << "/"
             << coreStats.audioAppsrcQueueMs << "/"
             << coreStats.audioGstQueueMs
             << " audioCatchupCount=" << coreStats.audioCatchupCount
             << " audioCatchupDroppedAu=" << coreStats.audioCatchupDroppedAu
             << " audioDelayTrimDrops=" << coreStats.audioDelayTrimDrops
             << " avSyncMode=" << MediaCoreAvSyncModeName(coreStats.avSyncMode)
             << " audioMasterFallback=" << (coreStats.audioMasterFallback ? "true" : "false");
        if (coreStats.hasAvDelta) {
            line << " avDeltaUs=" << coreStats.lastAvDeltaUs;
        }
        if (coreStats.hasLatestPacketAvDelta) {
            line << " latestPacketAvDeltaUs=" << coreStats.latestPacketAvDeltaUs;
        }
        if (coreStats.hasInputAvDelta) {
            line << " inputAvDeltaUs=" << coreStats.inputAvDeltaUs;
        }
        if (coreStats.hasMediaAvDelta) {
            line << " mediaAvDeltaUs=" << coreStats.mediaAvDeltaUs;
        }
        if (coreStats.hasPlayoutAvDelta) {
            line << " playoutAvDeltaUs=" << coreStats.playoutAvDeltaUs;
        }
        if (coreStats.hasAudioBuffered) {
            line << " audioBufferedMs=" << coreStats.audioBufferedMs;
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
        result.runtimeStatsLogText = line.str();
        result.runtimeStatsDebug = options_.debugUi;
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
    return result;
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
    if (cachedVideoDescriptor_.has_value() &&
        cachedVideoDescriptor_->key.stream_id == request.streamId) {
        request.streamGeneration = cachedVideoDescriptor_->key.generation;
    } else if (deliveredVideoStreamKey_.has_value() &&
               deliveredVideoStreamKey_->stream_id == request.streamId) {
        request.streamGeneration = deliveredVideoStreamKey_->generation;
    }
    request.sourceEpoch = sourceEpoch_;
    request.inventoryKey = leaseInventoryKey_;
    request.sourceEndpointId = options_.sourceEndpointId;
    if (const auto* context = deviceInventory_.Find(leaseInventoryKey_);
        context != nullptr) {
        request.destinationEndpointId = context->snapshot.endpoint_id;
    }
    request.reason = params.value("reason", automatic ? "queue-latency" : "manual");
    request.automatic = automatic;
    request.queuedAt = std::chrono::steady_clock::now();
    request.expiresAt = automatic
        ? request.queuedAt + kAutoKeyFrameRequestTtl
        : std::chrono::steady_clock::time_point{};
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
    if (request.automatic && request.recoveryId != 0) {
        params["recoveryId"] = request.recoveryId;
    }

    axent::ControlResult result;
    bool dispatched = false;
    if (!request.sourceEndpointId.empty() && !request.destinationEndpointId.empty()) {
        // Test-only handoff barrier: the request has already captured its
        // source/destination identity, but selection may change before the
        // ownership fence below admits the endpoint call.
        WaitAtControlDispatchBarrierForTest();
        axent::ControlOperationPtr operation;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto* owner = deviceInventory_.Find(request.inventoryKey);
            const bool current = !stopping_ && LeaseAcquired(lease_) &&
                request.sessionId == lease_.session_id &&
                request.sourceEpoch == sourceEpoch_ &&
                request.inventoryKey == leaseInventoryKey_ &&
                options_.sourceEndpointId == request.sourceEndpointId &&
                owner != nullptr && owner->snapshot.endpoint_id == request.destinationEndpointId;
            if (current) {
                deviceInventory_.ProjectControlDispatch(
                    request.inventoryKey, "video.requestKeyFrame");
                operation = host_.call_endpoint(
                    axent::EndpointControlRequest{
                        request.sourceEndpointId,
                        request.destinationEndpointId,
                        "video.requestKeyFrame",
                        params,
                    });
                dispatched = operation != nullptr;
            }
        }
        result = operation ? operation->wait()
                           : axent::ControlResult{
                                 axent::ControlStatus::Unavailable,
                                 nlohmann::json::object()};
    } else {
        // Legacy inventory entries have no endpoint identity and retain the
        // session/provider-local control path. Never fabricate an endpoint.
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!stopping_ && LeaseAcquired(lease_) &&
                request.sessionId == lease_.session_id &&
                request.sourceEpoch == sourceEpoch_ &&
                request.inventoryKey == leaseInventoryKey_) {
                deviceInventory_.ProjectControlDispatch(
                    request.inventoryKey, "video.requestKeyFrame");
                dispatched = true;
            }
        }
        if (!dispatched) {
            result = {axent::ControlStatus::Unavailable, nlohmann::json::object()};
        } else {
        result = host_.call(request.sessionId, "video.requestKeyFrame", params);
        }
    }
    const bool accepted = ControlStatusAccepted(result.status);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        CompleteKeyFrameRequestLocked(request, result);
        if (dispatched) {
            deviceInventory_.ProjectControlResult(
                request.inventoryKey,
                "video.requestKeyFrame",
                axent::control_status_name(result.status));
        }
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
            autoKeyFrameCatchUpPending_ =
                pendingAutoKeyFrameRequest_.has_value() ||
                submittingAutoKeyFrameRequest_.has_value() ||
                inFlightAutoKeyFrameRequest_.has_value();
            const auto errorText = result.body.is_object()
                ? result.body.value("error", std::string{})
                : std::string{};
            if (errorText.find("timeout") != std::string::npos) {
                ++autoKeyFrameRequestTimeouts_;
            }
            if (errorText.find("cancel") != std::string::npos) {
                ++autoKeyFrameRequestCancellations_;
            }
            const bool methodUnsupported =
                result.status == axent::ControlStatus::NotFound ||
                result.status == axent::ControlStatus::NotSupported ||
                result.status == axent::ControlStatus::Forbidden ||
                errorText.find("not supported") != std::string::npos ||
                errorText.find("method not found") != std::string::npos;
            if (methodUnsupported) {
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

bool EmbeddedAxentSource::QueueAutoKeyFrameRequestLocked(
    const VideoKeyFrameRequest& request)
{
    if (!options_.autoKeyframeOnDrop ||
        stopping_ ||
        autoKeyFrameUnsupported_ ||
        !LeaseAcquired(lease_) ||
        request.streamId == 0) {
        return false;
    }

    const auto now = std::chrono::steady_clock::now();
    if (suppressAutoKeyFrameUntil_.time_since_epoch().count() != 0 &&
        now < suppressAutoKeyFrameUntil_) {
        return false;
    }
    if (request.recoveryId != 0 &&
        (request.recoveryId == lastAutoRecoveryId_ ||
         (pendingAutoKeyFrameRequest_.has_value() &&
          pendingAutoKeyFrameRequest_->recoveryId == request.recoveryId) ||
         (submittingAutoKeyFrameRequest_.has_value() &&
          submittingAutoKeyFrameRequest_->recoveryId == request.recoveryId) ||
         (inFlightAutoKeyFrameRequest_.has_value() &&
          inFlightAutoKeyFrameRequest_->request.recoveryId == request.recoveryId))) {
        ++autoKeyFrameRequestDeduplicated_;
        return false;
    }

    std::uint64_t streamGeneration = 0;
    if (cachedVideoDescriptor_.has_value() &&
        cachedVideoDescriptor_->key.stream_id == request.streamId) {
        streamGeneration = cachedVideoDescriptor_->key.generation;
    } else if (deliveredVideoStreamKey_.has_value() &&
               deliveredVideoStreamKey_->stream_id == request.streamId) {
        streamGeneration = deliveredVideoStreamKey_->generation;
    }
    if (streamGeneration == 0) {
        return false;
    }

    pendingAutoKeyFrameRequest_ = PendingKeyFrameRequest{
        lease_.session_id,
        request.streamId,
        streamGeneration,
        sourceEpoch_,
        request.recoveryId,
        leaseInventoryKey_,
        options_.sourceEndpointId,
        [&]() {
            const auto* context = deviceInventory_.Find(leaseInventoryKey_);
            return context == nullptr ? std::string{} : context->snapshot.endpoint_id;
        }(),
        request.reason.empty() ? std::string("idr-recovery") : request.reason,
        true,
        now,
        now + kAutoKeyFrameRequestTtl,
        request.reason == "lifecycle-opened",
    };
    lastAutoRecoveryId_ = request.recoveryId;
    autoKeyFrameCatchUpPending_ = true;
    ++autoKeyFrameWakeGeneration_;
    cv_.notify_all();
    return true;
}

bool EmbeddedAxentSource::KeyFrameRequestMatchesActiveStreamLocked(
    const PendingKeyFrameRequest& request) const
{
    if (stopping_ || !LeaseAcquired(lease_) ||
        request.sessionId != lease_.session_id ||
        request.sourceEpoch != sourceEpoch_ ||
        request.inventoryKey != leaseInventoryKey_) {
        return false;
    }
    if (cachedVideoDescriptor_.has_value() &&
        cachedVideoDescriptor_->key.stream_id == request.streamId) {
        return request.streamGeneration != 0 &&
            cachedVideoDescriptor_->key.generation == request.streamGeneration;
    }
    if (deliveredVideoStreamKey_.has_value() &&
        deliveredVideoStreamKey_->stream_id == request.streamId) {
        return request.streamGeneration != 0 &&
            deliveredVideoStreamKey_->generation == request.streamGeneration;
    }
    return false;
}

axent::ControlOperationPtr EmbeddedAxentSource::TakeInFlightKeyFrameRequestLocked()
{
    if (!inFlightAutoKeyFrameRequest_.has_value()) {
        return {};
    }
    auto operation = std::move(inFlightAutoKeyFrameRequest_->operation);
    inFlightAutoKeyFrameRequest_.reset();
    ++autoKeyFrameRequestCancellations_;
    autoKeyFrameCatchUpPending_ =
        pendingAutoKeyFrameRequest_.has_value() ||
        submittingAutoKeyFrameRequest_.has_value();
    return operation;
}

void EmbeddedAxentSource::PumpAutoKeyFrameRequest()
{
    axent::ControlOperationPtr activeOperation;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (inFlightAutoKeyFrameRequest_.has_value()) {
            activeOperation = inFlightAutoKeyFrameRequest_->operation;
        }
    }

    if (activeOperation) {
        const auto completed = activeOperation->try_result();
        if (!completed.has_value()) {
            return;
        }

        std::optional<PendingKeyFrameRequest> completedRequest;
        bool current = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (inFlightAutoKeyFrameRequest_.has_value() &&
                inFlightAutoKeyFrameRequest_->operation == activeOperation) {
                completedRequest = inFlightAutoKeyFrameRequest_->request;
                current = KeyFrameRequestMatchesActiveStreamLocked(*completedRequest);
                inFlightAutoKeyFrameRequest_.reset();
                autoKeyFrameCatchUpPending_ = pendingAutoKeyFrameRequest_.has_value();
                if (current) {
                    CompleteKeyFrameRequestLocked(*completedRequest, *completed);
                    deviceInventory_.ProjectControlResult(
                        completedRequest->inventoryKey,
                        "video.requestKeyFrame",
                        axent::control_status_name(completed->status));
                }
            }
        }
        if (completedRequest.has_value()) {
            LogUtf8(std::string("Embedded Axent automatic keyframe request ")
                + (ControlStatusAccepted(completed->status) ? "accepted" : "failed")
                + " reason=" + completedRequest->reason
                + " streamId=" + std::to_string(completedRequest->streamId)
                + " generation=" + std::to_string(completedRequest->streamGeneration)
                + " recoveryId=" + std::to_string(completedRequest->recoveryId)
                + " current=" + (current ? "true" : "false")
                + " controlStatus=" + axent::control_status_name(completed->status));
        }
    }

    std::optional<PendingKeyFrameRequest> request;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pendingAutoKeyFrameRequest_.has_value() &&
            pendingLifecycleKeyFrameRequest_.has_value()) {
            const bool airPlayActive = coordinator_ != nullptr &&
                coordinator_->ActiveSource() == CastSource::AirPlay;
            if (!airPlayActive && !options_.autoKeyframeOnDrop) {
                pendingLifecycleKeyFrameRequest_.reset();
                ++autoKeyFrameWakeGeneration_;
            } else if (!airPlayActive && !autoKeyFrameUnsupported_ &&
                       QueueAutoKeyFrameRequestLocked(*pendingLifecycleKeyFrameRequest_)) {
                pendingLifecycleKeyFrameRequest_.reset();
                LogUtf8("Embedded Axent lifecycle keyframe request queued for dispatch");
            }
        }
        if (stopping_ || inFlightAutoKeyFrameRequest_.has_value() ||
            !pendingAutoKeyFrameRequest_.has_value()) {
            return;
        }

        const auto now = std::chrono::steady_clock::now();
        if (now >= pendingAutoKeyFrameRequest_->expiresAt) {
            pendingAutoKeyFrameRequest_.reset();
            autoKeyFrameCatchUpPending_ = false;
            ++autoKeyFrameRequestExpired_;
            return;
        }
        if (!KeyFrameRequestMatchesActiveStreamLocked(*pendingAutoKeyFrameRequest_)) {
            pendingAutoKeyFrameRequest_.reset();
            autoKeyFrameCatchUpPending_ = false;
            ++autoKeyFrameRequestCancellations_;
            return;
        }
        if (!pendingAutoKeyFrameRequest_->lifecycle &&
            (lastAutoKeyFrameRequest_.time_since_epoch().count() != 0 &&
             now - lastAutoKeyFrameRequest_ < kAutoKeyFrameMinInterval) ||
            (!pendingAutoKeyFrameRequest_->lifecycle &&
             suppressAutoKeyFrameUntil_.time_since_epoch().count() != 0 &&
             now < suppressAutoKeyFrameUntil_)) {
            return;
        }

        request = std::move(pendingAutoKeyFrameRequest_);
        pendingAutoKeyFrameRequest_.reset();
        submittingAutoKeyFrameRequest_ = *request;
        autoKeyFrameCatchUpPending_ = true;
    }

    nlohmann::json params{
        {"streamId", request->streamId},
        {"reason", request->reason},
    };
    if (request->recoveryId != 0) {
        params["recoveryId"] = request->recoveryId;
    }
    axent::ControlOperationPtr operation;
    {
        if (!request->sourceEndpointId.empty() &&
            !request->destinationEndpointId.empty()) {
            // Keep the captured endpoint request pending while tests switch
            // ownership; the lock-protected fence below then either submits
            // to the captured destination or drops it as stale.
            WaitAtControlDispatchBarrierForTest();
        }
        std::lock_guard<std::mutex> lock(mutex_);
        const auto* owner = deviceInventory_.Find(request->inventoryKey);
        const bool current = submittingAutoKeyFrameRequest_.has_value() &&
            KeyFrameRequestMatchesActiveStreamLocked(*request) &&
            request->sourceEndpointId == options_.sourceEndpointId &&
            (request->destinationEndpointId.empty() ||
             (owner != nullptr && owner->snapshot.endpoint_id == request->destinationEndpointId));
        if (current) {
            deviceInventory_.ProjectControlDispatch(
                request->inventoryKey, "video.requestKeyFrame");
            if (!request->sourceEndpointId.empty() && !request->destinationEndpointId.empty()) {
                operation = host_.call_endpoint(
                    axent::EndpointControlRequest{
                        request->sourceEndpointId,
                        request->destinationEndpointId,
                        "video.requestKeyFrame",
                        params,
                    },
                    axent::ControlCallOptions{kAutoKeyFrameRequestTimeout});
            } else {
                // Legacy inventory entries have no endpoint identity and retain the
                // session/provider-local control path. Never fabricate an endpoint.
                operation = host_.call_async(
                    request->sessionId,
                    "video.requestKeyFrame",
                    params,
                    axent::ControlCallOptions{kAutoKeyFrameRequestTimeout});
            }
        }
    }

    bool cancelOperation = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto completedNow = std::chrono::steady_clock::now();
        const bool ownsSubmission = submittingAutoKeyFrameRequest_.has_value() &&
            submittingAutoKeyFrameRequest_->sessionId == request->sessionId &&
            submittingAutoKeyFrameRequest_->streamId == request->streamId &&
            submittingAutoKeyFrameRequest_->streamGeneration == request->streamGeneration &&
            submittingAutoKeyFrameRequest_->sourceEpoch == request->sourceEpoch &&
            submittingAutoKeyFrameRequest_->recoveryId == request->recoveryId;
        if (ownsSubmission) {
            submittingAutoKeyFrameRequest_.reset();
        }
        const bool expired = completedNow >= request->expiresAt;
        const bool current = ownsSubmission &&
            KeyFrameRequestMatchesActiveStreamLocked(*request);
        if (!operation || expired || !current ||
            inFlightAutoKeyFrameRequest_.has_value()) {
            cancelOperation = operation != nullptr;
            autoKeyFrameCatchUpPending_ =
                pendingAutoKeyFrameRequest_.has_value() ||
                inFlightAutoKeyFrameRequest_.has_value();
            if (!operation && current && !expired) {
                ++keyFrameRequestFailures_;
                suppressAutoKeyFrameUntil_ =
                    completedNow + kAutoKeyFrameFailureBackoff;
            } else if (expired) {
                ++autoKeyFrameRequestExpired_;
            } else {
                ++autoKeyFrameRequestCancellations_;
            }
        } else {
            // The async boundary is now the actual acceptance point.  Start
            // the inter-request interval only after call_async() has returned;
            // a caller-side mutex wait must not consume the three-second
            // budget.
            lastAutoKeyFrameRequest_ = completedNow;
            inFlightAutoKeyFrameRequest_ = InFlightKeyFrameRequest{
                *request,
                operation,
                completedNow,
            };
            autoKeyFrameCatchUpPending_ = true;
        }
        ++autoKeyFrameWakeGeneration_;
    }
    if (cancelOperation) {
        operation->cancel();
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
