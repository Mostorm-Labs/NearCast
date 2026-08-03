#include "media/gstreamer/GStreamerAvBackend.h"

#include "media/gstreamer/GStreamerAudioCaps.h"
#include "media/gstreamer/GStreamerAudioTimeline.h"
#include "media/gstreamer/GStreamerAudioRecoveryPolicy.h"
#include "media/gstreamer/GStreamerCommandQueue.h"
#include "media/gstreamer/GStreamerH264Contract.h"
#include "media/gstreamer/GStreamerRuntime.h"
#include "media/gstreamer/GStreamerTimeline.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <cstring>
#include <iomanip>
#include <iterator>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

#ifndef NEARCAST_ENABLE_HID_GSTREAMER
#define NEARCAST_ENABLE_HID_GSTREAMER 0
#endif

#if NEARCAST_ENABLE_HID_GSTREAMER
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <gst/app/gstappsrc.h>
#include <gst/audio/audio.h>
#include <gst/audio/streamvolume.h>
#include <gst/d3d11/gstd3d11device.h>
#include <gst/d3d11/gstd3d11memory.h>
#include <gst/gst.h>
#include <gst/video/videooverlay.h>
#endif

namespace nearcast::media::gstreamer {
namespace {

std::uint64_t sourceTimestampUs(const EncodedMediaChunk& chunk)
{
    return chunk.sourceTimestampValid || chunk.sourceTimestampUs != 0
        ? chunk.sourceTimestampUs
        : chunk.cursor;
}

EncodedMediaChunk eventChunkMetadata(const EncodedMediaChunk& source)
{
    EncodedMediaChunk result;
    result.key = source.key;
    result.seqId = source.seqId;
    result.cursor = source.cursor;
    result.flags = source.flags;
    result.sourceTimestampUs = source.sourceTimestampUs;
    result.sourceTimestampValid = source.sourceTimestampValid;
    return result;
}

bool sameKey(const EncodedStreamKey& lhs, const EncodedStreamKey& rhs)
{
    return lhs.sessionId == rhs.sessionId && lhs.streamId == rhs.streamId &&
        lhs.generation == rhs.generation;
}

const char* kindName(EncodedMediaKind kind)
{
    return kind == EncodedMediaKind::Audio ? "audio" : "video";
}

constexpr std::uint64_t kAacSamplesPerRawBlock = 1024;

struct AdtsHeaderSnapshot {
    bool valid = false;
    std::uint32_t profile = 0;
    std::uint32_t samplingIndex = 0;
    std::uint32_t sampleRate = 0;
    std::uint32_t channelConfig = 0;
    std::uint32_t frameLength = 0;
    std::uint32_t rawBlocks = 0;
    bool protectionAbsent = true;
};

constexpr std::uint32_t adtsSampleRate(std::uint32_t index)
{
    constexpr std::uint32_t kRates[] = {
        96000, 88200, 64000, 48000, 44100, 32000,
        24000, 22050, 16000, 12000, 11025, 8000, 7350};
    return index < (sizeof(kRates) / sizeof(kRates[0])) ? kRates[index] : 0;
}

AdtsHeaderSnapshot inspectAdtsHeader(const EncodedMediaBytes& bytes)
{
    AdtsHeaderSnapshot result;
    if (bytes.size() < 7 || bytes[0] != 0xFF ||
        (bytes[1] & 0xF6) != 0xF0) {
        return result;
    }
    result.protectionAbsent = (bytes[1] & 0x01U) != 0;
    result.profile = ((bytes[2] >> 6U) & 0x03U) + 1U;
    result.samplingIndex = (bytes[2] >> 2U) & 0x0FU;
    result.sampleRate = adtsSampleRate(result.samplingIndex);
    result.channelConfig = ((static_cast<std::uint32_t>(bytes[2] & 0x01U) << 2U) |
                            ((bytes[3] >> 6U) & 0x03U));
    result.frameLength =
        (static_cast<std::uint32_t>(bytes[3] & 0x03U) << 11U) |
        (static_cast<std::uint32_t>(bytes[4]) << 3U) |
        ((static_cast<std::uint32_t>(bytes[5]) >> 5U) & 0x07U);
    result.rawBlocks = static_cast<std::uint32_t>(bytes[6] & 0x03U) + 1U;
    result.valid = result.sampleRate != 0 && result.frameLength >=
        (result.protectionAbsent ? 7U : 9U) &&
        result.frameLength <= bytes.size();
    return result;
}

std::string hexPrefix(const EncodedMediaBytes& bytes, std::size_t count = 32)
{
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    const auto limit = std::min(count, bytes.size());
    for (std::size_t index = 0; index < limit; ++index) {
        if (index != 0) {
            out << ' ';
        }
        out << std::setw(2) << static_cast<unsigned>(bytes[index]);
    }
    return out.str();
}

// HID AAC payloads are ADTS. A transport packet normally carries one frame,
// but it can concatenate multiple frames, and ADTS itself can declare more
// than one raw_data_block. Deriving duration from the packet prevents an
// otherwise silent clock drift while keeping the fixed NearCast contract of
// 1024 samples per raw block. aacparse remains responsible for validation.
std::uint64_t adtsSamplesInChunk(const EncodedMediaBytes& bytes)
{
    std::size_t offset = 0;
    std::uint64_t samples = 0;
    while (offset + 7 <= bytes.size()) {
        if (bytes[offset] != 0xFF || (bytes[offset + 1] & 0xF6) != 0xF0) {
            break;
        }
        const std::size_t frameLength =
            (static_cast<std::size_t>(bytes[offset + 3] & 0x03) << 11U) |
            (static_cast<std::size_t>(bytes[offset + 4]) << 3U) |
            (static_cast<std::size_t>(bytes[offset + 5] & 0xE0) >> 5U);
        const std::size_t headerLength = (bytes[offset + 1] & 0x01) != 0 ? 7U : 9U;
        if (frameLength < headerLength || frameLength > bytes.size() - offset) {
            break;
        }
        const auto rawBlocks = static_cast<std::uint64_t>(bytes[offset + 6] & 0x03) + 1ULL;
        samples += rawBlocks * kAacSamplesPerRawBlock;
        offset += frameLength;
    }
    return samples == 0 ? kAacSamplesPerRawBlock : samples;
}

#if NEARCAST_ENABLE_HID_GSTREAMER
struct DxgiAdapterSnapshot {
    std::uint32_t index = 0;
    std::int64_t luid = 0;
    std::string name;
    std::uint64_t dedicatedVideoBytes = 0;
    std::uint64_t sharedSystemBytes = 0;
    std::uint64_t budgetBytes = 0;
    std::uint64_t currentUsageBytes = 0;
};

std::int64_t luidValue(const LUID& luid)
{
    LARGE_INTEGER value{};
    value.HighPart = luid.HighPart;
    value.LowPart = luid.LowPart;
    return value.QuadPart;
}

std::string wideToUtf8(const wchar_t* value)
{
    if (value == nullptr || value[0] == L'\0') {
        return {};
    }
    const int required = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, nullptr, 0, nullptr, nullptr);
    if (required <= 1) {
        return {};
    }
    std::string result(static_cast<std::size_t>(required), '\0');
    if (WideCharToMultiByte(
            CP_UTF8,
            WC_ERR_INVALID_CHARS,
            value,
            -1,
            result.data(),
            required,
            nullptr,
            nullptr) == 0) {
        return {};
    }
    result.resize(static_cast<std::size_t>(required - 1));
    return result;
}

struct DefaultRenderEndpoint {
    std::string id;
    std::string friendlyName;
};

// Query the same eRender/eConsole endpoint used by the MF renderer.  The
// helper owns COM only for the duration of this control-thread query; failure
// is intentionally non-fatal because wasapisink can still perform its own
// role-based default-device selection.
std::optional<DefaultRenderEndpoint> queryDefaultRenderEndpoint()
{
    const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool shouldUninitialize = SUCCEEDED(initialized);
    auto finish = [shouldUninitialize]() {
        if (shouldUninitialize) {
            CoUninitialize();
        }
    };

    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(
            __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
            IID_PPV_ARGS(&enumerator)))) {
        finish();
        return std::nullopt;
    }
    Microsoft::WRL::ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(
            eRender, eConsole, &device))) {
        finish();
        return std::nullopt;
    }
    LPWSTR rawId = nullptr;
    if (FAILED(device->GetId(&rawId)) || rawId == nullptr) {
        if (rawId != nullptr) {
            CoTaskMemFree(rawId);
        }
        finish();
        return std::nullopt;
    }
    DefaultRenderEndpoint result;
    result.id = wideToUtf8(rawId);
    CoTaskMemFree(rawId);

    Microsoft::WRL::ComPtr<IPropertyStore> store;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store))) {
        PROPVARIANT value;
        PropVariantInit(&value);
        if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) &&
            value.vt == VT_LPWSTR && value.pwszVal != nullptr) {
            result.friendlyName = wideToUtf8(value.pwszVal);
        }
        PropVariantClear(&value);
    }
    finish();
    if (result.id.empty()) {
        return std::nullopt;
    }
    return result;
}

std::optional<DxgiAdapterSnapshot> findDxgiAdapter(std::int64_t wantedLuid)
{
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return std::nullopt;
    }
    for (UINT index = 0;; ++index) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        const HRESULT enumerated = factory->EnumAdapters1(index, &adapter);
        if (enumerated == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        if (FAILED(enumerated)) {
            return std::nullopt;
        }
        DXGI_ADAPTER_DESC1 description{};
        if (FAILED(adapter->GetDesc1(&description)) ||
            luidValue(description.AdapterLuid) != wantedLuid) {
            continue;
        }

        DxgiAdapterSnapshot result;
        result.index = index;
        result.luid = wantedLuid;
        result.name = wideToUtf8(description.Description);
        result.dedicatedVideoBytes = description.DedicatedVideoMemory;
        result.sharedSystemBytes = description.SharedSystemMemory;
        Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3;
        if (SUCCEEDED(adapter.As(&adapter3))) {
            DXGI_QUERY_VIDEO_MEMORY_INFO memory{};
            if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(
                    0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memory))) {
                result.budgetBytes = memory.Budget;
                result.currentUsageBytes = memory.CurrentUsage;
            }
        }
        return result;
    }
    return std::nullopt;
}

std::string formatAdapter(const DxgiAdapterSnapshot& adapter)
{
    std::ostringstream text;
    text << adapter.name
         << " index=" << adapter.index
         << " luid=0x" << std::hex << std::uppercase
         << static_cast<std::uint64_t>(adapter.luid) << std::dec
         << " dedicatedMiB=" << adapter.dedicatedVideoBytes / (1024ULL * 1024ULL)
         << " sharedMiB=" << adapter.sharedSystemBytes / (1024ULL * 1024ULL)
         << " budgetMiB=" << adapter.budgetBytes / (1024ULL * 1024ULL)
         << " usageMiB=" << adapter.currentUsageBytes / (1024ULL * 1024ULL);
    return text.str();
}
#endif

} // namespace

struct GStreamerAvBackend::Impl : std::enable_shared_from_this<GStreamerAvBackend::Impl> {
    enum class CommandKind {
        Open,
        Submit,
        Close,
        SetMuted,
        SetFps,
        SetAudioDelay,
        // A transport/device timestamp boundary only starts a new
        // sink-facing AAC timeline. It is not a WASAPI/device recovery.
        ReanchorAudio,
        ResetAudio,
    };

    // Format metadata is learned on the private control thread and published
    // as a tiny immutable code for the low-frequency PCM probes.  The probes
    // must not query pad caps or take the backend mutex on an audio streaming
    // task.
    enum class DiagnosticPcmFormat : std::uint8_t {
        Unknown = 0,
        F32LE = 1,
        S16LE = 2,
        S32LE = 3,
    };

    struct Command {
        CommandKind kind = CommandKind::Submit;
        EncodedMediaKind mediaKind = EncodedMediaKind::Video;
        EncodedMediaDescriptor descriptor;
        EncodedMediaChunk chunk;
        // Close commands carry the complete key that was active when the
        // close was requested.  A stream id can be reused by a replacement
        // generation, so using only streamId here could discard timestamps
        // belonging to the new stream.
        EncodedStreamKey streamKey;
        std::uint32_t streamId = 0;
        std::uint32_t value = 0;
        bool flag = false;
        bool appsrcDeferred = false;
        std::uint64_t recoveryToken = 0;
        std::string reason;
        std::chrono::steady_clock::time_point enqueuedAt{};
    };

    // Pad/sink callbacks run on GStreamer streaming threads.  Keep product
    // event observers on the private control thread so a callback cannot
    // synchronously tear down the pipeline from inside a sink callback.
    struct QueuedEvent {
        BackendEvent event;
    };

#if NEARCAST_ENABLE_HID_GSTREAMER
    struct PendingTimestamp {
        GstClockTime pts = 0;
        EncodedStreamKey key;
        std::uint32_t seqId = 0;
        std::uint64_t cursor = 0;
        EncodedMediaChunkFlag flags = EncodedMediaChunkFlag::None;
        // This is computed from the complete Annex-B AU, never inferred from
        // the transport KeyFrame bit.  Keeping it alongside the correlation
        // record lets the rate/sink diagnostics distinguish a true random
        // access point from an advisory flag without taking a streaming lock.
        bool safeIdr = false;
        std::uint64_t sourceTimestampUs = 0;
        bool sourceTimestampValid = false;
        std::chrono::steady_clock::time_point submittedAt{};
        std::chrono::steady_clock::time_point decodedAt{};

        EncodedMediaChunk eventChunk() const
        {
            EncodedMediaChunk result;
            result.key = key;
            result.seqId = seqId;
            result.cursor = cursor;
            result.flags = flags;
            result.sourceTimestampUs = sourceTimestampUs;
            result.sourceTimestampValid = sourceTimestampValid;
            return result;
        }
    };

    // The optional render-FPS limit is deliberately implemented as a small
    // post-decoder policy probe instead of Gst's videorate element.  Gst's
    // videorate has no keyframe-preservation contract and can discard a raw
    // surface for an equal/early PTS even when max-rate is effectively
    // unlimited.  A raw surface can be discarded safely only when its
    // encoded AU is known to be a non-IDR.  Unknown classification is always
    // passed through; this makes the safety bias explicit and keeps the
    // streaming callback non-blocking.
    enum class RenderFrameClass {
        Unknown,
        NonIdr,
        SafeIdr,
    };

    struct DiagnosticRateSample {
        std::chrono::steady_clock::time_point tick{};
        std::uint64_t input = 0;
        std::uint64_t submitted = 0;
        std::uint64_t decoded = 0;
        std::uint64_t sink = 0;
        std::uint64_t correlatedPresented = 0;
        std::uint64_t presented = 0;
        std::uint64_t audioInput = 0;
        std::uint64_t audioSubmitted = 0;
        std::uint64_t audioDecoded = 0;
        std::uint64_t audioSink = 0;
    };
#endif

    explicit Impl() = default;

    bool start(const AvBackendOptions& next, std::string& failureReason)
    {
        stop();
        {
            std::lock_guard<std::mutex> lock(mutex);
            options = next;
            epoch = next.pipelineEpoch == 0
                ? allocateRenderPipelineEpoch()
                : next.pipelineEpoch;
            stopRequested = false;
            eventStopRequested = false;
            ready = false;
            startSucceeded = false;
            fatal = false;
            failure.clear();
            commands.clear();
            commandBytes = 0;
            queuedEvents.clear();
            videoKey.reset();
            audioKey.reset();
            videoDescriptor.reset();
            audioDescriptor.reset();
            recoveryTokenCounter = 0;
#if NEARCAST_ENABLE_HID_GSTREAMER
            anchorValid = false;
            anchorResetPending = false;
            appliedVideoKey.reset();
            appliedAudioKey.reset();
            sourceAnchorUs = 0;
            gstAnchorRunningNs = 0;
            audioClockActive = false;
            audioClockSnapshot = {};
            audioAnchorValid = false;
            audioAnchorSourceUs = 0;
            audioAnchorRunningNs = 0;
            resetAudioPtsTimeline();
            audioDiscontinuityPending = false;
            audioRecoveryState = {};
            audioSinkDevice.clear();
            audioSinkDeviceName.clear();
            pipelinePlayingWatchdog.reset();
            audioSampleRate = 48000;
            audioTransportFormat = "adts";
            audioSinkFactory.clear();
            appliedAudioDelayMs = next.audioDelayMs;
            negotiatedVideoCapsRecorded = false;
            d3d11DeviceRecorded = false;
            sinkD3d11DeviceValidated = false;
            diagnosticD3d11Device.Reset();
            expectedAdapterLuid = 0;
            lastVideoSourceTimestampUs = 0;
            lastVideoDurationNs = 0;
            lastVideoTimestampValid = false;
            lastVideoPtsForOrdering = GST_CLOCK_TIME_NONE;
            lastVideoPtsOrderingValid = false;
            videoSpsSeen = false;
            videoPpsSeen = false;
            diagnosticDecodedBuffer = nullptr;
            diagnosticSinkBuffer = nullptr;
            diagnosticAudioDecodedPcmBuffer = nullptr;
            diagnosticAudioSinkPcmBuffer = nullptr;
            presentationNotifiedForStream = false;
            presentationEventPending.store(false, std::memory_order_relaxed);
            presentationEventCursor.store(0, std::memory_order_relaxed);
            presentationEventQueueAgeMs.store(0, std::memory_order_relaxed);
            diagnosticVideoInput.store(0, std::memory_order_relaxed);
            diagnosticVideoSubmitted.store(0, std::memory_order_relaxed);
            diagnosticVideoDecoded.store(0, std::memory_order_relaxed);
            diagnosticVideoSink.store(0, std::memory_order_relaxed);
            diagnosticVideoCorrelatedPresented.store(0, std::memory_order_relaxed);
            diagnosticVideoPresented.store(0, std::memory_order_relaxed);
            diagnosticVideoCorrelationDropped.store(0, std::memory_order_relaxed);
            diagnosticVideoInputKeyframes.store(0, std::memory_order_relaxed);
            diagnosticVideoSubmittedKeyframes.store(0, std::memory_order_relaxed);
            diagnosticVideoDecodedKeyframes.store(0, std::memory_order_relaxed);
            diagnosticVideoSinkKeyframes.store(0, std::memory_order_relaxed);
            diagnosticVideoPresentedKeyframes.store(0, std::memory_order_relaxed);
            diagnosticVideoRateKeyframeIn.store(0, std::memory_order_relaxed);
            diagnosticVideoRateKeyframeOut.store(0, std::memory_order_relaxed);
            diagnosticVideoRateKeyframeDropped.store(0, std::memory_order_relaxed);
            diagnosticVideoRateIn.store(0, std::memory_order_relaxed);
            diagnosticVideoRateOut.store(0, std::memory_order_relaxed);
            diagnosticVideoRateDropped.store(0, std::memory_order_relaxed);
            diagnosticVideoTimestampClamps.store(0, std::memory_order_relaxed);
            diagnosticVideoUnsafeDiscontinuities.store(0, std::memory_order_relaxed);
            diagnosticAudioInput.store(0, std::memory_order_relaxed);
            diagnosticAudioSubmitted.store(0, std::memory_order_relaxed);
            diagnosticAudioDecoded.store(0, std::memory_order_relaxed);
            diagnosticAudioSink.store(0, std::memory_order_relaxed);
            diagnosticAudioPcmBuffers.store(0, std::memory_order_relaxed);
            diagnosticAudioPcmBytes.store(0, std::memory_order_relaxed);
            diagnosticAudioPcmFrames.store(0, std::memory_order_relaxed);
            diagnosticAudioPcmNonZeroBuffers.store(0, std::memory_order_relaxed);
            diagnosticAudioPcmZeroBuffers.store(0, std::memory_order_relaxed);
            diagnosticAudioPcmMaxAbsMilli.store(0, std::memory_order_relaxed);
            diagnosticAudioPcmRmsMilli.store(0, std::memory_order_relaxed);
            diagnosticAudioPcmPeakMilli.store(0, std::memory_order_relaxed);
            diagnosticAudioSinkPcmSampledBuffers.store(0, std::memory_order_relaxed);
            diagnosticAudioSinkPcmNonZeroBuffers.store(0, std::memory_order_relaxed);
            diagnosticAudioSinkPcmZeroBuffers.store(0, std::memory_order_relaxed);
            diagnosticAudioSinkPcmMaxAbsMilli.store(0, std::memory_order_relaxed);
            diagnosticAudioSinkPcmRmsMilli.store(0, std::memory_order_relaxed);
            diagnosticAudioSinkPcmPeakMilli.store(0, std::memory_order_relaxed);
            diagnosticAudioPcmFormat.store(
                static_cast<std::uint8_t>(DiagnosticPcmFormat::Unknown),
                std::memory_order_relaxed);
            diagnosticAudioSinkPcmFormat.store(
                static_cast<std::uint8_t>(DiagnosticPcmFormat::Unknown),
                std::memory_order_relaxed);
            diagnosticAudioPcmChannels.store(0, std::memory_order_relaxed);
            diagnosticAudioSinkPcmChannels.store(0, std::memory_order_relaxed);
            diagnosticAudioPtsBackward.store(0, std::memory_order_relaxed);
            diagnosticAudioPtsDiscontinuities.store(0, std::memory_order_relaxed);
            diagnosticAudioDeviceTimestampJumps.store(0, std::memory_order_relaxed);
            diagnosticAudioTimelineReanchors.store(0, std::memory_order_relaxed);
            diagnosticAudioDevicePhaseErrorNs.store(0, std::memory_order_relaxed);
            diagnosticAudioBackpressure.store(0, std::memory_order_relaxed);
            diagnosticAudioInputLastTickUs.store(0, std::memory_order_relaxed);
            diagnosticAudioInputLastGapUs.store(0, std::memory_order_relaxed);
            diagnosticAudioInputMaxGapUs.store(0, std::memory_order_relaxed);
            diagnosticAudioSubmitLastTickUs.store(0, std::memory_order_relaxed);
            diagnosticAudioSubmitLastGapUs.store(0, std::memory_order_relaxed);
            diagnosticAudioSubmitMaxGapUs.store(0, std::memory_order_relaxed);
            diagnosticAudioDecodeLastTickUs.store(0, std::memory_order_relaxed);
            diagnosticAudioDecodeLastGapUs.store(0, std::memory_order_relaxed);
            diagnosticAudioDecodeMaxGapUs.store(0, std::memory_order_relaxed);
            diagnosticAudioSinkLastTickUs.store(0, std::memory_order_relaxed);
            diagnosticAudioSinkLastGapUs.store(0, std::memory_order_relaxed);
            diagnosticAudioSinkMaxGapUs.store(0, std::memory_order_relaxed);
            diagnosticAudioLastSourceTimestampUs.store(0, std::memory_order_relaxed);
            diagnosticAudioLastDevicePtsNs.store(0, std::memory_order_relaxed);
            diagnosticAudioLastPtsNs.store(0, std::memory_order_relaxed);
            diagnosticAudioLastDurationNs.store(0, std::memory_order_relaxed);
            diagnosticAudioLastPtsDeltaNs.store(0, std::memory_order_relaxed);
            diagnosticAudioLastPcmPtsNs.store(0, std::memory_order_relaxed);
            diagnosticAudioLastSinkPtsNs.store(0, std::memory_order_relaxed);
            diagnosticAudioLastPtsForOrdering.store(GST_CLOCK_TIME_NONE,
                                                    std::memory_order_relaxed);
            diagnosticAudioLastSourceTimestampForOrdering.store(
                0, std::memory_order_relaxed);
            diagnosticAudioLastSourceTimestampValid.store(false,
                                                           std::memory_order_relaxed);
            diagnosticAudioInputFirstLogged.store(false, std::memory_order_relaxed);
            diagnosticVideoQueueEnqueued.store(0, std::memory_order_relaxed);
            diagnosticVideoQueuePopped.store(0, std::memory_order_relaxed);
            diagnosticVideoQueueDeferred.store(0, std::memory_order_relaxed);
            diagnosticVideoQueueReordered.store(0, std::memory_order_relaxed);
            diagnosticVideoQueueLastEnqueueSeq.store(0, std::memory_order_relaxed);
            diagnosticVideoQueueLastEnqueueCursor.store(0, std::memory_order_relaxed);
            diagnosticVideoQueueLastPopSeq.store(0, std::memory_order_relaxed);
            diagnosticVideoQueueLastPopCursor.store(0, std::memory_order_relaxed);
            diagnosticVideoQueueLastDeferSeq.store(0, std::memory_order_relaxed);
            diagnosticVideoQueueLastDeferCursor.store(0, std::memory_order_relaxed);
            diagnosticLastVideoSourceTimestampUs.store(0, std::memory_order_relaxed);
            diagnosticLastVideoPtsNs.store(0, std::memory_order_relaxed);
            diagnosticLastVideoDurationNs.store(0, std::memory_order_relaxed);
            diagnosticLastSinkPtsNs.store(0, std::memory_order_relaxed);
            diagnosticLastPresentedPtsNs.store(0, std::memory_order_relaxed);
            diagnosticPipelineRunningTimeNs.store(0, std::memory_order_relaxed);
            videoPresentFps.store(next.maxVideoPresentFps, std::memory_order_relaxed);
            videoRateLastOutputPts.store(
                GST_CLOCK_TIME_NONE, std::memory_order_relaxed);
            safeIdrPtsWrite.store(0, std::memory_order_relaxed);
            for (auto& safePts : safeIdrPtsRing) {
                safePts.store(GST_CLOCK_TIME_NONE, std::memory_order_relaxed);
            }
            lastControlDiagnosticsAt = {};
            lastDiagnosticLogAt = {};
            // HID can deliver complete access units in short bursts, but the
            // decoded queue must stay a *presentation* queue, not become a
            // second encoded backlog.  A large non-leaky queue makes the
            // decoder/control thread wait behind sink clock scheduling; the
            // resulting old surfaces are exactly the multi-second latency
            // seen in the field.  Keep only a couple of decoded surfaces and
            // drop the oldest surface when Present is slower.  This is safe
            // after decode: surfaces do not carry H.264 reference state, and
            // the encoded appsrc remains shallow and non-leaky.
            decodedVideoQueueCapacity = std::max<std::size_t>(
                std::clamp<std::size_t>(
                    static_cast<std::size_t>(next.decodedVideoQueueDepth),
                    std::size_t{1}, std::size_t{kDecodedVideoBurstCapacity}),
                std::size_t{1});
            // maxVideoPresentFps is only a downstream render cap.  The
            // source encoder rate is supplied later by the typed Open
            // descriptor and must never silently default to 25 here.
            sourceVideoFrameRate = 0;
#endif
            statsSnapshot = {};
            statsSnapshot.compiledIn = NEARCAST_ENABLE_HID_GSTREAMER != 0;
            statsSnapshot.pipelineEpoch = epoch;
#if NEARCAST_ENABLE_HID_GSTREAMER
            statsSnapshot.decodedQueueCapacity = decodedVideoQueueCapacity;
            {
                std::lock_guard<std::mutex> diagnosticLock(diagnosticRateMutex);
                diagnosticRateSamples.clear();
            }
#endif
        }
        auto eventSelf = shared_from_this();
        eventThread = std::thread(
            [self = std::move(eventSelf)]() { self->eventThreadMain(); });
        auto controlSelf = shared_from_this();
        thread = std::thread(
            [self = std::move(controlSelf)]() { self->threadMain(); });
        std::unique_lock<std::mutex> lock(mutex);
        readyCv.wait(lock, [this]() { return ready; });
        if (!startSucceeded) {
            failureReason = failure.empty() ? "gstreamer-start-failed" : failure;
            lock.unlock();
            stop(false);
            return false;
        }
        return true;
    }

    void stop(bool detachIfCurrentThread = false)
    {
        // A product callback can release the public backend while it is
        // executing on either of the backend-owned threads.  The current
        // control thread cannot join itself; remember that case so we still
        // signal and drain the event dispatcher, but defer the final state
        // reset to threadMain() after ordered Gst teardown has completed.
        bool controlThreadIsCurrent = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopRequested = true;
            // Reject new input immediately.  The control thread will finish
            // its current Gst operation and then perform the ordered NULL
            // teardown below.
            runningFlag = false;
            commands.clear();
            commandBytes = 0;
        }
        cv.notify_all();
        if (thread.joinable()) {
            // A user callback is allowed to request session shutdown.  Such
            // a callback can run on the control thread, where joining the
            // current thread would deadlock (and std::thread::join throws).
            // Leave the join for the owning thread in that rare case; the
            // loop observes stopRequested and exits promptly.
            if (thread.get_id() != std::this_thread::get_id()) {
                thread.join();
            } else {
                controlThreadIsCurrent = true;
                if (detachIfCurrentThread) {
                    // The thread lambda retains a shared_ptr<Impl>, so it is
                    // safe for the public wrapper's destructor to detach here
                    // and let ordered pipeline teardown finish before the
                    // final Impl reference is released.
                    thread.detach();
                }
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            eventStopRequested = true;
            queuedEvents.clear();
        }
        eventCv.notify_all();
        if (eventThread.joinable()) {
            if (eventThread.get_id() != std::this_thread::get_id()) {
                eventThread.join();
            } else if (detachIfCurrentThread) {
                // eventThreadMain also retains Impl.  The callback that is
                // currently closing the session can release the wrapper; the
                // dispatcher returns immediately after the callback and then
                // drops the last shared reference safely.
                eventThread.detach();
            } else {
                // The event callback requested a non-detached stop from its
                // own dispatcher.  It will observe eventStopRequested after
                // returning from the callback; leave the joinable handle for
                // the owning thread/destructor to join later.
                return;
            }
        }
        if (controlThreadIsCurrent) {
            // The control thread is still executing its stop path.  Clearing
            // keys/descriptors here could make a late in-thread callback look
            // like a new stream before destroyPipeline() has removed all Gst
            // probes.  threadMain() publishes the stopped state when it exits.
            return;
        }
        std::lock_guard<std::mutex> lock(mutex);
        runningFlag = false;
        ready = false;
        startSucceeded = false;
        videoKey.reset();
        audioKey.reset();
        videoDescriptor.reset();
        audioDescriptor.reset();
    }

    bool running() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return runningFlag && !fatal;
    }

    void openStream(const EncodedMediaDescriptor& descriptor)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!runningFlag || fatal || stopRequested) {
            return;
        }
        if (descriptor.kind == EncodedMediaKind::Video) {
            videoKey = descriptor.key;
            videoDescriptor = descriptor;
        } else {
            audioKey = descriptor.key;
            audioDescriptor = descriptor;
        }
        Command command;
        command.kind = CommandKind::Open;
        command.mediaKind = descriptor.kind;
        command.descriptor = descriptor;
        enqueueCommandLocked(std::move(command));
    }

    SubmitResult submit(EncodedMediaKind kind, const EncodedMediaChunk& chunk)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!runningFlag || fatal || stopRequested) {
            return SubmitResult::Stopped;
        }
        const auto& active = kind == EncodedMediaKind::Video ? videoKey : audioKey;
        if (!active.has_value()) {
            return SubmitResult::Stale;
        }
        if (!sameKey(*active, chunk.key)) {
            return SubmitResult::Stale;
        }
        // Keep a small command-queue reserve for encoded video.  Audio is
        // intentionally allowed to wait on its own appsrc, but it must not
        // consume every control-queue slot while the WASAPI branch is slow;
        // otherwise a healthy video AU cannot even reach the decoder.  The
        // reserve is admission control only and never drops an accepted AU.
        const auto bytes = static_cast<std::uint64_t>(chunk.data.size());
        const bool countOverflow = commands.size() >= kMaxCommandCount;
        const bool byteOverflow = commandBytes > kMaxCommandBytes ||
            bytes > kMaxCommandBytes - std::min(commandBytes, kMaxCommandBytes);
        const auto audioCountLimit = kMaxCommandCount > kVideoCommandReserveSlots
            ? kMaxCommandCount - kVideoCommandReserveSlots
            : std::size_t{1};
        const auto audioByteLimit = kMaxCommandBytes > kVideoCommandReserveBytes
            ? kMaxCommandBytes - kVideoCommandReserveBytes
            : kMaxCommandBytes;
        const bool audioReserveExhausted = kind == EncodedMediaKind::Audio &&
            (commands.size() >= audioCountLimit ||
             commandBytes > audioByteLimit ||
             bytes > audioByteLimit - std::min(commandBytes, audioByteLimit));
        // A recovery IDR is a new encoded epoch within the same generation.
        // The MediaCore fence has already marked it discontinuous only after
        // SPS/PPS/type-5 validation, so older deferred video commands may be
        // removed before admitting that recovery point.
        const bool recoveryIdr = kind == EncodedMediaKind::Video &&
            hasFlag(chunk.flags, EncodedMediaChunkFlag::Discontinuity) &&
            h264AccessUnitContainsIdr(chunk.data);
        if (recoveryIdr) {
            eraseQueuedVideoSubmitsLocked(chunk.key);
        }
        // A clocked video backend must not become a second multi-second FIFO.
        // Once a few AUs are waiting for the control thread, let MediaCore
        // retain the exact frame and apply its safe-IDR catch-up policy
        // instead of accepting more work here. Audio keeps its independent
        // one-second admission budget and can use the remaining slots.
        if (kind == EncodedMediaKind::Video && !recoveryIdr &&
            pendingVideoSubmitCountLocked() >= kMaxPendingVideoCommands) {
            ++statsSnapshot.appsrcBackpressure;
            return SubmitResult::WouldBlock;
        }
        if (countOverflow || byteOverflow || audioReserveExhausted) {
            ++statsSnapshot.appsrcBackpressure;
#if NEARCAST_ENABLE_HID_GSTREAMER
            if (kind == EncodedMediaKind::Audio) {
                diagnosticAudioBackpressure.fetch_add(1, std::memory_order_relaxed);
            }
#endif
            return SubmitResult::WouldBlock;
        }
        Command command;
        command.kind = CommandKind::Submit;
        command.mediaKind = kind;
        command.chunk = chunk;
        command.enqueuedAt = std::chrono::steady_clock::now();
        commandBytes += command.chunk.data.size();
        enqueueCommandLocked(std::move(command));
#if NEARCAST_ENABLE_HID_GSTREAMER
        if (kind == EncodedMediaKind::Video) {
            diagnosticVideoQueueEnqueued.fetch_add(1, std::memory_order_relaxed);
            diagnosticVideoQueueLastEnqueueSeq.store(
                chunk.seqId, std::memory_order_relaxed);
            diagnosticVideoQueueLastEnqueueCursor.store(
                chunk.cursor, std::memory_order_relaxed);
            diagnosticVideoInput.fetch_add(1, std::memory_order_relaxed);
            if (h264AccessUnitContainsIdr(chunk.data)) {
                diagnosticVideoInputKeyframes.fetch_add(
                    1, std::memory_order_relaxed);
            }
        } else {
            diagnosticAudioInput.fetch_add(1, std::memory_order_relaxed);
            recordDiagnosticGap(
                diagnosticAudioInputLastTickUs,
                diagnosticAudioInputLastGapUs,
                diagnosticAudioInputMaxGapUs);
            const bool first = !diagnosticAudioInputFirstLogged.exchange(
                true, std::memory_order_acq_rel);
            if (first && options.mediaDiagnostics) {
                const auto header = inspectAdtsHeader(chunk.data);
                std::ostringstream audioLog;
                audioLog << "HID Gst first audio AU seq=" << chunk.seqId
                         << " bytes=" << chunk.data.size()
                         << " sourceUs=" << sourceTimestampUs(chunk)
                         << " hex=" << hexPrefix(chunk.data);
                if (header.valid) {
                    audioLog << " adtsProfile=" << header.profile
                             << " sampleIndex=" << header.samplingIndex
                             << " rate=" << header.sampleRate
                             << " channelConfig=" << header.channelConfig
                             << " frameLength=" << header.frameLength
                             << " rawBlocks=" << header.rawBlocks
                             << " protectionAbsent="
                             << (header.protectionAbsent ? "true" : "false");
                } else {
                    audioLog << " adtsHeader=invalid";
                }
                log(audioLog.str());
            }
        }
#endif
        return SubmitResult::Submitted;
    }

    void closeStream(EncodedMediaKind kind, const EncodedStreamKey& streamKey)
    {
        std::lock_guard<std::mutex> lock(mutex);
        auto& active = kind == EncodedMediaKind::Video ? videoKey : audioKey;
        if (!active.has_value() || !sameKey(*active, streamKey)) {
            return;
        }
        active.reset();
        if (kind == EncodedMediaKind::Video) {
            videoDescriptor.reset();
        } else {
            audioDescriptor.reset();
        }
        // Product preemption and generation replacement must stop old media
        // promptly.  Close used to sit behind every already-queued Submit,
        // allowing those buffers to reach appsrc before the control thread
        // finally flushed the branch.  Remove pending buffers for the closed
        // key at the public lifecycle fence; an in-flight push can finish,
        // but the immediately-following Close command flushes that one as
        // well.  No encoded buffer from this key can remain behind Close.
        for (auto it = commands.begin(); it != commands.end();) {
            if (it->kind == CommandKind::Submit &&
                it->mediaKind == kind &&
                sameKey(it->chunk.key, streamKey)) {
                commandBytes -= std::min<std::uint64_t>(
                    commandBytes, it->chunk.data.size());
                it = commands.erase(it);
            } else {
                ++it;
            }
        }
        if (!runningFlag || fatal || stopRequested) {
            return;
        }
        Command command;
        command.kind = CommandKind::Close;
        command.mediaKind = kind;
        command.streamKey = streamKey;
        command.streamId = streamKey.streamId;
        enqueueCommandLocked(std::move(command));
    }

    void closeStream(EncodedMediaKind kind, std::uint32_t streamId)
    {
        std::optional<EncodedStreamKey> activeKey;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto& active = kind == EncodedMediaKind::Video ? videoKey : audioKey;
            if (active.has_value() && active->streamId == streamId) {
                activeKey = active;
            }
        }
        if (activeKey.has_value()) {
            closeStream(kind, *activeKey);
        }
    }

    void setMuted(bool muted)
    {
        std::lock_guard<std::mutex> lock(mutex);
        options.startMuted = muted;
        if (runningFlag && !fatal && !stopRequested) {
            Command command;
            command.kind = CommandKind::SetMuted;
            command.flag = muted;
            enqueueCommandLocked(std::move(command));
        }
    }

    void setFps(std::uint32_t fps)
    {
        std::lock_guard<std::mutex> lock(mutex);
        options.maxVideoPresentFps = fps;
        if (runningFlag && !fatal && !stopRequested) {
            Command command;
            command.kind = CommandKind::SetFps;
            command.value = fps;
            enqueueCommandLocked(std::move(command));
        }
    }

    void setAudioDelay(std::uint32_t delayMs)
    {
        std::lock_guard<std::mutex> lock(mutex);
        options.audioDelayMs = delayMs;
        if (runningFlag && !fatal && !stopRequested) {
            Command command;
            command.kind = CommandKind::SetAudioDelay;
            command.value = delayMs;
            enqueueCommandLocked(std::move(command));
        }
    }

    void resetAudioPipeline(std::uint32_t streamId, std::string_view reason)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!runningFlag || fatal || stopRequested || !audioKey.has_value() ||
            audioKey->streamId != streamId) {
            return;
        }
        if (!shouldReanchorAudioBranch(reason)) {
            // Arrival gaps are a transport scheduling observation, not an
            // audio-device failure.  AudioPtsTimeline keeps a continuous
            // sample-duration PTS and the next burst can be submitted without
            // flushing the parser, decoder, appsrc or WASAPI preroll state.
            // The MF backend still receives the historical reset request; this
            // guard is intentionally local to the clocked Gst backend.
            if (options.mediaDiagnostics) {
                log("HID Gst audio timeline boundary observed reason=arrival-gap; branch kept continuous");
            }
            return;
        }
        // Every MediaCore timeline boundary is a branch-local soft re-anchor.
        // Arrival gaps and cursor mismatches are not WASAPI failures, but
        // leaving the old PTS domain alive after a long gap makes resumed AAC
        // buffers arrive seconds late. Re-anchor/flush only the AAC branch;
        // do not recreate the endpoint, change the shared clock, or touch
        // video.
        if (reason == "arrival-gap" || reason == "cursor-mismatch" ||
            reason == "explicit" || reason == "sequence-gap") {
            Command command;
            command.kind = CommandKind::ReanchorAudio;
            command.mediaKind = EncodedMediaKind::Audio;
            command.streamKey = *audioKey;
            command.streamId = streamId;
            command.recoveryToken = ++recoveryTokenCounter;
            command.reason = std::string(reason);
            enqueueCommandLocked(std::move(command));
            return;
        }
        Command command;
        command.kind = CommandKind::ResetAudio;
        command.mediaKind = EncodedMediaKind::Audio;
        command.streamKey = *audioKey;
        command.streamId = streamId;
        command.recoveryToken = ++recoveryTokenCounter;
        command.reason = std::string(reason);
        enqueueCommandLocked(std::move(command));
    }

    AvBackendStats stats() const
    {
        AvBackendStats result;
        {
            std::lock_guard<std::mutex> lock(mutex);
            result = statsSnapshot;
#if NEARCAST_ENABLE_HID_GSTREAMER
            result.audioSinkFactory = audioSinkFactory;
            result.audioSinkDevice = audioSinkDevice;
            result.audioSinkDeviceName = audioSinkDeviceName;
#endif
            result.running = runningFlag && !fatal;
            result.fatalError = fatal;
            result.queuedBuffers = commands.size();
            result.queuedBytes = commandBytes;
#if NEARCAST_ENABLE_HID_GSTREAMER
            result.decodedQueueDepth = statsSnapshot.decodedQueueDepth;
            result.decodedQueueCapacity = decodedVideoQueueCapacity;
#else
            result.decodedQueueDepth = 0;
            result.decodedQueueCapacity = 0;
#endif
        }
#if NEARCAST_ENABLE_HID_GSTREAMER
        const auto now = std::chrono::steady_clock::now();
        DiagnosticRateSample current;
        current.tick = now;
        current.input = diagnosticVideoInput.load(std::memory_order_relaxed);
        current.submitted = diagnosticVideoSubmitted.load(std::memory_order_relaxed);
        current.decoded = diagnosticVideoDecoded.load(std::memory_order_relaxed);
        current.sink = diagnosticVideoSink.load(std::memory_order_relaxed);
        current.correlatedPresented =
            diagnosticVideoCorrelatedPresented.load(std::memory_order_relaxed);
        current.presented = diagnosticVideoPresented.load(std::memory_order_relaxed);
        current.audioInput = diagnosticAudioInput.load(std::memory_order_relaxed);
        current.audioSubmitted = diagnosticAudioSubmitted.load(std::memory_order_relaxed);
        current.audioDecoded = diagnosticAudioDecoded.load(std::memory_order_relaxed);
        current.audioSink = diagnosticAudioSink.load(std::memory_order_relaxed);
        result.videoInput = current.input;
        result.videoSubmitted = current.submitted;
        result.videoDecoded = current.decoded;
        result.videoSink = current.sink;
        result.videoCorrelatedPresented = current.correlatedPresented;
        result.videoPresented = current.presented;
        result.videoCorrelationDropped =
            diagnosticVideoCorrelationDropped.load(std::memory_order_relaxed);
        result.videoInputKeyframes =
            diagnosticVideoInputKeyframes.load(std::memory_order_relaxed);
        result.videoSubmittedKeyframes =
            diagnosticVideoSubmittedKeyframes.load(std::memory_order_relaxed);
        result.videoDecodedKeyframes =
            diagnosticVideoDecodedKeyframes.load(std::memory_order_relaxed);
        result.videoSinkKeyframes =
            diagnosticVideoSinkKeyframes.load(std::memory_order_relaxed);
        result.videoPresentedKeyframes =
            diagnosticVideoPresentedKeyframes.load(std::memory_order_relaxed);
        result.videoRateKeyframeIn =
            diagnosticVideoRateKeyframeIn.load(std::memory_order_relaxed);
        result.videoRateKeyframeOut =
            diagnosticVideoRateKeyframeOut.load(std::memory_order_relaxed);
        result.videoRateKeyframeDropped =
            diagnosticVideoRateKeyframeDropped.load(std::memory_order_relaxed);
        result.videoTimestampClamps =
            diagnosticVideoTimestampClamps.load(std::memory_order_relaxed);
        result.videoUnsafeDiscontinuities =
            diagnosticVideoUnsafeDiscontinuities.load(std::memory_order_relaxed);
        result.audioInput = current.audioInput;
        result.audioSubmitted = current.audioSubmitted;
        result.audioDecoded = current.audioDecoded;
        result.audioSink = current.audioSink;
        result.audioPcmBuffers = diagnosticAudioPcmBuffers.load(std::memory_order_relaxed);
        result.audioPcmBytes = diagnosticAudioPcmBytes.load(std::memory_order_relaxed);
        result.audioPcmFrames = diagnosticAudioPcmFrames.load(std::memory_order_relaxed);
        result.audioPcmNonZeroBuffers =
            diagnosticAudioPcmNonZeroBuffers.load(std::memory_order_relaxed);
        result.audioPcmZeroBuffers =
            diagnosticAudioPcmZeroBuffers.load(std::memory_order_relaxed);
        result.audioPcmMaxAbsMilli =
            diagnosticAudioPcmMaxAbsMilli.load(std::memory_order_relaxed);
        result.audioPcmRmsMilli =
            diagnosticAudioPcmRmsMilli.load(std::memory_order_relaxed);
        result.audioPcmPeakMilli =
            diagnosticAudioPcmPeakMilli.load(std::memory_order_relaxed);
        result.audioSinkPcmSampledBuffers =
            diagnosticAudioSinkPcmSampledBuffers.load(std::memory_order_relaxed);
        result.audioSinkPcmNonZeroBuffers =
            diagnosticAudioSinkPcmNonZeroBuffers.load(std::memory_order_relaxed);
        result.audioSinkPcmZeroBuffers =
            diagnosticAudioSinkPcmZeroBuffers.load(std::memory_order_relaxed);
        result.audioSinkPcmMaxAbsMilli =
            diagnosticAudioSinkPcmMaxAbsMilli.load(std::memory_order_relaxed);
        result.audioSinkPcmRmsMilli =
            diagnosticAudioSinkPcmRmsMilli.load(std::memory_order_relaxed);
        result.audioSinkPcmPeakMilli =
            diagnosticAudioSinkPcmPeakMilli.load(std::memory_order_relaxed);
        result.audioPtsBackward =
            diagnosticAudioPtsBackward.load(std::memory_order_relaxed);
        result.audioPtsDiscontinuities =
            diagnosticAudioPtsDiscontinuities.load(std::memory_order_relaxed);
        result.audioDeviceTimestampJumps =
            diagnosticAudioDeviceTimestampJumps.load(std::memory_order_relaxed);
        result.audioTimelineReanchors =
            diagnosticAudioTimelineReanchors.load(std::memory_order_relaxed);
        result.audioDevicePhaseErrorNs =
            diagnosticAudioDevicePhaseErrorNs.load(std::memory_order_relaxed);
        result.lastAudioSourceTimestampUs =
            diagnosticAudioLastSourceTimestampUs.load(std::memory_order_relaxed);
        result.lastAudioDevicePtsNs =
            diagnosticAudioLastDevicePtsNs.load(std::memory_order_relaxed);
        result.lastAudioPtsNs =
            diagnosticAudioLastPtsNs.load(std::memory_order_relaxed);
        result.lastAudioDurationNs =
            diagnosticAudioLastDurationNs.load(std::memory_order_relaxed);
        result.lastAudioPtsDeltaNs =
            diagnosticAudioLastPtsDeltaNs.load(std::memory_order_relaxed);
        result.lastAudioPcmPtsNs =
            diagnosticAudioLastPcmPtsNs.load(std::memory_order_relaxed);
        result.lastAudioSinkPtsNs =
            diagnosticAudioLastSinkPtsNs.load(std::memory_order_relaxed);
        result.audioBackpressure = diagnosticAudioBackpressure.load(
            std::memory_order_relaxed);
        result.audioInputLastGapUs = diagnosticAudioInputLastGapUs.load(
            std::memory_order_relaxed);
        result.audioInputMaxGapUs = diagnosticAudioInputMaxGapUs.load(
            std::memory_order_relaxed);
        result.audioSubmitLastGapUs = diagnosticAudioSubmitLastGapUs.load(
            std::memory_order_relaxed);
        result.audioSubmitMaxGapUs = diagnosticAudioSubmitMaxGapUs.load(
            std::memory_order_relaxed);
        result.audioDecodeLastGapUs = diagnosticAudioDecodeLastGapUs.load(
            std::memory_order_relaxed);
        result.audioDecodeMaxGapUs = diagnosticAudioDecodeMaxGapUs.load(
            std::memory_order_relaxed);
        result.audioSinkLastGapUs = diagnosticAudioSinkLastGapUs.load(
            std::memory_order_relaxed);
        result.audioSinkMaxGapUs = diagnosticAudioSinkMaxGapUs.load(
            std::memory_order_relaxed);
        result.lastVideoSourceTimestampUs =
            diagnosticLastVideoSourceTimestampUs.load(std::memory_order_relaxed);
        result.lastVideoPtsNs =
            diagnosticLastVideoPtsNs.load(std::memory_order_relaxed);
        result.lastVideoDurationNs =
            diagnosticLastVideoDurationNs.load(std::memory_order_relaxed);
        result.lastSinkPtsNs =
            diagnosticLastSinkPtsNs.load(std::memory_order_relaxed);
        result.lastPresentedPtsNs =
            diagnosticLastPresentedPtsNs.load(std::memory_order_relaxed);
        result.pipelineRunningTimeNs =
            diagnosticPipelineRunningTimeNs.load(std::memory_order_relaxed);

        const auto signedDistance = [](std::uint64_t lhs, std::uint64_t rhs) {
            constexpr auto kMax = static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max());
            if (lhs >= rhs) {
                return static_cast<std::int64_t>(std::min(lhs - rhs, kMax));
            }
            const auto magnitude = std::min(rhs - lhs, kMax);
            return -static_cast<std::int64_t>(magnitude);
        };
        result.videoPtsAheadNs = signedDistance(
            result.lastVideoPtsNs, result.pipelineRunningTimeNs);
        result.sinkPtsAheadNs = signedDistance(
            result.lastSinkPtsNs, result.pipelineRunningTimeNs);

        {
            // Status/overlay readers own this small history. Gst streaming
            // callbacks never acquire diagnosticRateMutex and therefore
            // cannot be delayed by rate calculation or JSON/log formatting.
            std::lock_guard<std::mutex> diagnosticLock(diagnosticRateMutex);
            constexpr auto kSampleStep = std::chrono::milliseconds(250);
            constexpr auto kRateWindow = std::chrono::seconds(5);
            if (diagnosticRateSamples.empty() ||
                now - diagnosticRateSamples.back().tick >= kSampleStep) {
                diagnosticRateSamples.push_back(current);
            } else {
                diagnosticRateSamples.back() = current;
            }
            const auto cutoff = now - kRateWindow;
            while (diagnosticRateSamples.size() > 2 &&
                   diagnosticRateSamples[1].tick <= cutoff) {
                diagnosticRateSamples.pop_front();
            }
            while (diagnosticRateSamples.size() > 64) {
                diagnosticRateSamples.pop_front();
            }
            if (diagnosticRateSamples.size() >= 2) {
                const auto& baseline = diagnosticRateSamples.front();
                const auto elapsedMs = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        now - baseline.tick).count());
                if (elapsedMs >= 500) {
                    const auto rate = [elapsedMs](std::uint64_t value,
                                                  std::uint64_t previous) {
                        const auto delta = value >= previous ? value - previous : 0;
                        return static_cast<double>(delta) * 1000.0 /
                            static_cast<double>(elapsedMs);
                    };
                    result.inputFps = rate(current.input, baseline.input);
                    result.submitFps = rate(current.submitted, baseline.submitted);
                    result.decodeFps = rate(current.decoded, baseline.decoded);
                    result.sinkFps = rate(current.sink, baseline.sink);
                    result.correlatedPresentFps = rate(
                        current.correlatedPresented, baseline.correlatedPresented);
                    result.presentFps = rate(current.presented, baseline.presented);
                    result.audioInputFps = rate(current.audioInput, baseline.audioInput);
                    result.audioSubmitFps = rate(
                        current.audioSubmitted, baseline.audioSubmitted);
                    result.audioDecodeFps = rate(current.audioDecoded, baseline.audioDecoded);
                    result.audioSinkFps = rate(current.audioSink, baseline.audioSink);
                    result.videoRatesValid = true;
                    result.audioRatesValid = true;
                }
            }
        }
#endif
        return result;
    }

    AudioPlaybackClockStats audioPlaybackClockStats() const
    {
        std::lock_guard<std::mutex> lock(mutex);
#if NEARCAST_ENABLE_HID_GSTREAMER
        return audioClockSnapshot;
#else
        return {};
#endif
    }

private:
    void enqueueCommandLocked(Command command)
    {
        commands.push_back(std::move(command));
        cv.notify_one();
    }

    std::size_t pendingVideoSubmitCountLocked() const
    {
        return static_cast<std::size_t>(std::count_if(
            commands.begin(), commands.end(), [](const Command& queued) {
                return queued.kind == CommandKind::Submit &&
                    queued.mediaKind == EncodedMediaKind::Video;
            }));
    }

    void eraseQueuedVideoSubmitsLocked(const EncodedStreamKey& key)
    {
        for (auto it = commands.begin(); it != commands.end();) {
            if (it->kind == CommandKind::Submit &&
                it->mediaKind == EncodedMediaKind::Video &&
                sameKey(it->chunk.key, key)) {
                commandBytes -= std::min<std::uint64_t>(
                    commandBytes, it->chunk.data.size());
                it = commands.erase(it);
            } else {
                ++it;
            }
        }
    }

    void eraseQueuedAudioSubmitsLocked(const EncodedStreamKey& key)
    {
        for (auto it = commands.begin(); it != commands.end();) {
            if (it->kind == CommandKind::Submit &&
                it->mediaKind == EncodedMediaKind::Audio &&
                sameKey(it->chunk.key, key)) {
                commandBytes -= std::min<std::uint64_t>(
                    commandBytes, it->chunk.data.size());
                it = commands.erase(it);
            } else {
                ++it;
            }
        }
    }

    // A failed appsrc push is a per-media backpressure condition.  Requeue a
    // deferred AU before the next Submit of the same kind so that timestamps
    // cannot be delivered out of order, while the control loop may still
    // service the other A/V branch.  Lifecycle commands are deliberately not
    // moved behind this helper: threadMain() gives Open/Close/Reset/controls
    // priority and therefore lets a generation fence overtake a stale AU.
    bool requeueDeferredCommandLocked(Command command)
    {
        const auto mediaKind = command.mediaKind;
        return RequeueWouldBlockPreservingKind(
            commands,
            std::move(command),
            mediaKind,
            [](const Command& queued) {
                return queued.kind == CommandKind::Submit;
            },
            [](const Command& queued) {
                return queued.mediaKind;
            });
    }

    // Select the next command without allowing a blocked Submit from one
    // branch to monopolize the private control thread.  The first lifecycle
    // command always wins (it is a generation/branch fence).  Within each
    // media kind, the *first* Submit is a FIFO fence: never skip a deferred
    // AAC AU and submit a later AAC AU, because that creates PTS/ADTS order
    // inversions and can make the decoder/sink appear silent.  If one branch
    // is blocked, service the other branch's first Submit.
    std::deque<Command>::iterator nextCommandLocked()
    {
        const auto lifecycle = std::find_if(
            commands.begin(), commands.end(), [](const Command& queued) {
                return queued.kind != CommandKind::Submit;
            });
        if (lifecycle != commands.end()) {
            return lifecycle;
        }
        const auto firstAudio = std::find_if(
            commands.begin(), commands.end(), [](const Command& queued) {
                return queued.kind == CommandKind::Submit &&
                    queued.mediaKind == EncodedMediaKind::Audio;
            });
        const auto firstVideo = std::find_if(
            commands.begin(), commands.end(), [](const Command& queued) {
                return queued.kind == CommandKind::Submit &&
                    queued.mediaKind == EncodedMediaKind::Video;
            });
        if (firstAudio != commands.end() && !firstAudio->appsrcDeferred) {
            return firstAudio;
        }
        if (firstVideo != commands.end() && !firstVideo->appsrcDeferred) {
            return firstVideo;
        }
        if (firstAudio != commands.end()) {
            return firstAudio;
        }
        if (firstVideo != commands.end()) {
            return firstVideo;
        }
        return commands.begin();
    }

    std::uint64_t nextRecoveryToken()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return ++recoveryTokenCounter;
    }

    void setReady(bool succeeded, std::string reason = {})
    {
        std::lock_guard<std::mutex> lock(mutex);
        // stop() may race startup while the runtime/plugin probe is running.
        // Never publish a successful backend after the owner has requested
        // shutdown; doing so lets start() return a live object whose thread
        // is already on its way out.
        startSucceeded = succeeded && !stopRequested;
        ready = true;
        runningFlag = startSucceeded;
        failure = std::move(reason);
        statsSnapshot.running = startSucceeded;
        statsSnapshot.failureReason = failure;
        readyCv.notify_all();
    }

    void log(std::string_view message) const
    {
        if (options.log) {
            options.log(message);
        }
    }

#if NEARCAST_ENABLE_HID_GSTREAMER
    static std::uint64_t diagnosticTickUs()
    {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<
            std::chrono::microseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    static void recordDiagnosticGap(
        std::atomic<std::uint64_t>& lastTick,
        std::atomic<std::uint64_t>& lastGap,
        std::atomic<std::uint64_t>& maxGap)
    {
        const auto now = diagnosticTickUs();
        const auto previous = lastTick.exchange(now, std::memory_order_relaxed);
        if (previous == 0 || now <= previous) {
            return;
        }
        const auto gap = now - previous;
        lastGap.store(gap, std::memory_order_relaxed);
        auto observed = maxGap.load(std::memory_order_relaxed);
        while (observed < gap && !maxGap.compare_exchange_weak(
            observed, gap, std::memory_order_relaxed, std::memory_order_relaxed)) {
        }
    }

    static std::string capsText(GstPad* pad)
    {
        if (pad == nullptr) {
            return {};
        }
        GstCaps* caps = gst_pad_get_current_caps(pad);
        if (caps == nullptr) {
            return {};
        }
        gchar* text = gst_caps_to_string(caps);
        const std::string result = text == nullptr ? std::string{} : std::string(text);
        if (text != nullptr) {
            g_free(text);
        }
        gst_caps_unref(caps);
        return result;
    }

    static bool capsAudioRate(
        GstPad* pad,
        std::uint32_t& rate,
        std::uint32_t& channels,
        std::string& format)
    {
        if (pad == nullptr) {
            return false;
        }
        GstCaps* caps = gst_pad_get_current_caps(pad);
        if (caps == nullptr || gst_caps_is_empty(caps)) {
            if (caps != nullptr) {
                gst_caps_unref(caps);
            }
            return false;
        }
        const GstStructure* structure = gst_caps_get_structure(caps, 0);
        gint parsedRate = 0;
        gint parsedChannels = 0;
        const bool valid = structure != nullptr &&
            gst_structure_get_int(structure, "rate", &parsedRate) &&
            parsedRate > 0;
        if (valid) {
            rate = static_cast<std::uint32_t>(parsedRate);
            if (gst_structure_get_int(structure, "channels", &parsedChannels) &&
                parsedChannels > 0) {
                channels = static_cast<std::uint32_t>(parsedChannels);
            }
            const gchar* value = gst_structure_get_string(structure, "format");
            format = value == nullptr ? std::string{} : std::string(value);
        }
        gst_caps_unref(caps);
        return valid;
    }
#endif

#if NEARCAST_ENABLE_HID_GSTREAMER
    static std::string stateName(GstState state)
    {
        switch (state) {
        case GST_STATE_NULL: return "NULL";
        case GST_STATE_READY: return "READY";
        case GST_STATE_PAUSED: return "PAUSED";
        case GST_STATE_PLAYING: return "PLAYING";
        default: return "UNKNOWN";
        }
    }

    static bool hasProperty(GObject* object, const char* property)
    {
        return object != nullptr && property != nullptr &&
            g_object_class_find_property(
                G_OBJECT_GET_CLASS(object), property) != nullptr;
    }

    static bool hasSignal(GObject* object, const char* signal)
    {
        return object != nullptr && signal != nullptr &&
            g_signal_lookup(signal, G_OBJECT_TYPE(object)) != 0;
    }

    static void setBooleanIfPresent(
        GObject* object, const char* property, gboolean value)
    {
        if (hasProperty(object, property)) {
            g_object_set(object, property, value, nullptr);
        }
    }

    bool makeElement(GstElement*& result, const char* factory, const char* name)
    {
        result = gst_element_factory_make(factory, name);
        if (result == nullptr) {
            failure = std::string("missing-element:") + factory;
            return false;
        }
        return true;
    }

    bool configureAudioSink(GstElement* sink)
    {
        if (sink == nullptr) {
            failure = "audio-sink-null";
            return false;
        }
        // Resolve the endpoint on the control thread while the sink is still
        // in NULL/READY.  This pins Gst to the same eConsole render endpoint
        // as MF and also makes endpoint routing visible in diagnostics.  The
        // query is best effort; retaining role-based selection is safer than
        // failing a session when another process temporarily owns the MM
        // device enumerator.
        const auto endpoint = queryDefaultRenderEndpoint();
        {
            std::lock_guard<std::mutex> lock(mutex);
            audioSinkDevice = endpoint.has_value() ? endpoint->id : std::string{};
            audioSinkDeviceName = endpoint.has_value()
                ? endpoint->friendlyName : std::string{};
        }
        if (endpoint.has_value() && hasProperty(G_OBJECT(sink), "device")) {
            g_object_set(sink, "device", endpoint->id.c_str(), nullptr);
        }
        // The shared-pipeline clock contract depends on wasapisink not
        // exporting its endpoint clock.  This property has existed since
        // the Windows sink's first public releases, but make the requirement
        // explicit so an incompatible/custom sink fails at the session
        // boundary instead of silently changing the A/V clock.
        if (!hasProperty(G_OBJECT(sink), "provide-clock") ||
            !hasProperty(G_OBJECT(sink), "sync") ||
            !hasProperty(G_OBJECT(sink), "ts-offset")) {
            failure = "audio-sink-clock-properties-missing";
            return false;
        }
        // Keep sink configuration in one place so a device reopen has exactly
        // the same clocking, delay and mute semantics as the initial branch.
        // In particular, do not set a new pipeline clock or touch base-time
        // here; the replacement is synced to the existing parent pipeline.
        // The HID A/V bundle owns one explicit pipeline clock.  Do not let a
        // WASAPI endpoint become the provider: replacing an audio sink after
        // DEVICE_INVALIDATED/CLOCK_LOST would otherwise swap the pipeline
        // clock object and invalidate the video timeline.
        g_object_set(
            sink,
            "sync", TRUE,
            "provide-clock", FALSE,
            "qos", FALSE,
            "max-lateness", static_cast<gint64>(-1),
            "ts-offset",
            static_cast<gint64>(appliedAudioDelayMs) * GST_MSECOND,
            nullptr);
        // Keep the endpoint/session state explicit.  The legacy wasapisink
        // exposes mute but not volume; wasapi2sink exposes both and is
        // preferred when available.  Without this, a previously persisted
        // per-session Windows volume can leave a healthy Gst pipeline silent
        // even though decoded PCM and GstBaseSink::rendered keep growing.
        applyAudioMuteState("configure", sink);
        // Match the existing MF renderer's eConsole endpoint selection.  The
        // property is only writable in NULL/READY, which is exactly where
        // this function is called for a newly-created sink.
        if (hasProperty(G_OBJECT(sink), "role")) {
            g_object_set(sink, "role", 0, nullptr); // console
        }
        // WASAPI can take an appreciable amount of time to open an endpoint
        // and preroll.  Leaving GstBaseSink::async enabled makes the *whole*
        // shared A/V pipeline remain PAUSED while that happens; video then
        // fills MediaCore/appsrc and appears frozen even though the decoder is
        // healthy.  The pipeline owns the clock, so it is safe to publish the
        // sink state synchronously and let the audio branch catch up on its
        // own clock.  Guard the property for vendor sink builds that omit it.
        setBooleanIfPresent(G_OBJECT(sink), "async", FALSE);
        return true;
    }

    // WASAPI sinks may create their Windows audio session only when they
    // transition to PLAYING.  Applying mute/volume while the element is still
    // NULL/READY can therefore update the Gst properties without updating the
    // real session.  The UI mute button happens to apply the same properties
    // after PLAYING and wakes such a session up.  Re-apply the product state on
    // the private control thread after state changes/open fences so a default
    // unmuted HID session is audible from its first packet.  This helper is
    // intentionally control-plane-only; it is never called from a streaming
    // callback or the MediaCore worker.
    void applyAudioMuteState(
        std::string_view reason, GstElement* sinkOverride = nullptr)
    {
        GstElement* sink = sinkOverride != nullptr ? sinkOverride : audioSink;
        if (!options.enableAudio || (sink == nullptr && audioVolume == nullptr)) {
            return;
        }
        bool muted = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            muted = options.startMuted;
        }
        const auto volume = muted ? 0.0 : 1.0;
        if (audioVolume != nullptr && hasProperty(G_OBJECT(audioVolume), "volume")) {
            g_object_set(audioVolume, "volume", volume, nullptr);
        }
        if (sink != nullptr) {
            setBooleanIfPresent(G_OBJECT(sink), "mute", muted);
            if (hasProperty(G_OBJECT(sink), "volume")) {
                g_object_set(sink, "volume", volume, nullptr);
            }
            // Use the public stream-volume contract as well as the GObject
            // properties.  wasapi2sink creates/attaches its Windows audio
            // session lazily; on some plugin builds a property write made
            // before that attachment is cached but does not wake the actual
            // session.  GstStreamVolume is the sink's supported control path
            // and is safe here because this helper is confined to the
            // private Gst control thread (never a streaming callback).
            if (GST_IS_STREAM_VOLUME(sink)) {
                auto* streamVolume = GST_STREAM_VOLUME(sink);
                gst_stream_volume_set_volume(
                    streamVolume, GST_STREAM_VOLUME_FORMAT_LINEAR, volume);
                gst_stream_volume_set_mute(streamVolume, muted);
            }
        }
        if (options.mediaDiagnostics) {
            std::ostringstream text;
            text << "HID Gst audio mute state applied reason=" << reason
                 << " requested=" << (muted ? "muted" : "unmuted");
            log(text.str());
        }
    }

    std::string audioMessageSource(GstMessage* message) const
    {
        if (message == nullptr) {
            return {};
        }
        GstObject* source = GST_MESSAGE_SRC(message);
        if (source == nullptr) {
            return {};
        }
        std::string result;
        const auto* name = GST_OBJECT_NAME(source);
        if (name != nullptr) {
            result = name;
        }
        gchar* path = gst_object_get_path_string(source);
        if (path != nullptr) {
            if (!result.empty()) {
                result.push_back(' ');
            }
            result.append(path);
            g_free(path);
        }
        return result;
    }

    // Reopen only the WASAPI sink after an audio endpoint loss.  This method
    // is called by pollBus(), which runs on the private Gst control thread;
    // no other thread is allowed to mutate these elements.  The rest of the
    // pipeline remains PLAYING, so its selected clock and base-time are kept
    // intact and the video branch is never flushed or stopped.
    bool recoverAudioBranch(std::string_view reason, std::uint64_t recoveryToken)
    {
        if (!options.enableAudio || pipeline == nullptr || audioSink == nullptr ||
            audioVolume == nullptr ||
            !audioRecoveryState.begin()) {
            failure = "audio-branch-recovery-not-available";
            return false;
        }

        const auto baseTimeBefore = gst_element_get_base_time(pipeline);
        GstClock* clockBefore = gst_pipeline_get_clock(GST_PIPELINE(pipeline));
        auto finish = [this, clockBefore]() {
            if (clockBefore != nullptr) {
                gst_object_unref(clockBefore);
            }
            audioRecoveryState.complete();
        };

        // Clear codec/device state before removing the sink.  A flush event is
        // branch-local and does not send EOS through the shared pipeline.
        flushAudioBranch();
        GstElement* oldSink = audioSink;
        const auto stateChange = gst_element_set_state(oldSink, GST_STATE_NULL);
        if (stateChange == GST_STATE_CHANGE_FAILURE) {
            failure = "audio-sink-null-transition-failed";
            finish();
            return false;
        }
        // Do not wait for a Windows endpoint to finish its NULL transition.
        // This control thread also owns both appsrc branches; the historical
        // two-second wait here produced an apparent video freeze/0-fps window
        // during an otherwise recoverable audio reopen.  Removing an element
        // after requesting NULL is safe; Gst will complete the pending
        // transition while the replacement is synced with its parent.
        const auto settled = gst_element_get_state(oldSink, nullptr, nullptr, 0);
        if (settled == GST_STATE_CHANGE_FAILURE) {
            failure = "audio-sink-null-transition-timeout";
            finish();
            return false;
        }

        gst_element_unlink(audioVolume, oldSink);
        gst_bin_remove(GST_BIN(pipeline), oldSink);
        audioSink = nullptr;

        GstElement* replacement = gst_element_factory_make(
            audioSinkFactory.empty() ? "wasapisink" : audioSinkFactory.c_str(),
            "hid-audio-sink");
        if (replacement == nullptr || !configureAudioSink(replacement)) {
            if (replacement != nullptr) {
                gst_object_unref(replacement);
            }
            failure = "audio-sink-recreate-failed";
            finish();
            return false;
        }
        gst_bin_add(GST_BIN(pipeline), replacement);
        audioSink = replacement;
        if (!gst_element_link(audioVolume, audioSink)) {
            gst_element_set_state(audioSink, GST_STATE_NULL);
            gst_bin_remove(GST_BIN(pipeline), audioSink);
            audioSink = nullptr;
            failure = "audio-sink-relink-failed";
            finish();
            return false;
        }
        if (!gst_element_sync_state_with_parent(audioSink)) {
            gst_element_set_state(audioSink, GST_STATE_NULL);
            gst_element_unlink(audioVolume, audioSink);
            gst_bin_remove(GST_BIN(pipeline), audioSink);
            audioSink = nullptr;
            failure = "audio-sink-sync-state-failed";
            finish();
            return false;
        }
        // A replacement sink creates a fresh Windows audio session.  Restore
        // the current product mute state after it is synchronized with the
        // PLAYING parent, just as for initial startup.
        applyAudioMuteState("audio-sink-recovery");

        // Dynamic branch replacement must not silently select a new clock or
        // move the running-time origin.  GStreamer keeps both values when the
        // parent pipeline is left in PLAYING; verify that invariant and fail
        // the session if an element unexpectedly changed it.
        const auto baseTimeAfter = gst_element_get_base_time(pipeline);
        GstClock* clockAfter = gst_pipeline_get_clock(GST_PIPELINE(pipeline));
        const AudioBranchClockSnapshot clockSnapshotBefore{
            reinterpret_cast<std::uintptr_t>(clockBefore), baseTimeBefore};
        const AudioBranchClockSnapshot clockSnapshotAfter{
            reinterpret_cast<std::uintptr_t>(clockAfter), baseTimeAfter};
        const bool sameClock = audioBranchPreservesSharedClock(
            clockSnapshotBefore, clockSnapshotAfter);
        if (clockAfter != nullptr) {
            gst_object_unref(clockAfter);
        }
        if (!sameClock) {
            failure = "audio-branch-changed-shared-clock";
            finish();
            return false;
        }

        // A replacement WASAPI sink must never leave the parent pipeline in
        // PAUSED.  GstBaseSink async/preroll behavior on some Windows audio
        // devices can otherwise hold the shared pipeline there indefinitely,
        // which backpressures video and looks like a frozen/zero-FPS decoder.
        // Restore PLAYING on this control thread while retaining the existing
        // clock and base-time validated above.
        if (gst_element_set_state(pipeline, GST_STATE_PLAYING) ==
            GST_STATE_CHANGE_FAILURE) {
            failure = "audio-branch-pipeline-playing-failed";
            finish();
            return false;
        }
        // Never wait for a Windows endpoint state transition here.  This is
        // the same control thread that feeds both appsrc branches; a blocking
        // get_state would stop video submissions and manufacture the exact
        // zero-FPS failure this recovery is meant to prevent.  The periodic
        // PLAYING watchdog validates completion and ends a genuinely stuck
        // session after a bounded interval.
        GstState pipelineState = GST_STATE_NULL;
        GstState pipelinePending = GST_STATE_VOID_PENDING;
        if (gst_element_get_state(
                pipeline, &pipelineState, &pipelinePending, 0) ==
            GST_STATE_CHANGE_FAILURE) {
            failure = "audio-branch-pipeline-state-failed";
            finish();
            return false;
        }
        pipelinePlayingWatchdog.reset();

        {
            std::lock_guard<std::mutex> lock(mutex);
            audioDiscontinuityPending = true;
            audioClockActive = false;
            audioClockSnapshot = {};
            audioClockSnapshot.sampleRate = audioSampleRate;
            audioAnchorValid = false;
            audioAnchorSourceUs = 0;
            audioAnchorRunningNs = 0;
            resetAudioPtsTimeline();
        }
        flushAudioBranch();
        EncodedMediaChunk eventChunk;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (appliedAudioKey.has_value()) {
                eventChunk.key = *appliedAudioKey;
            } else if (audioKey.has_value()) {
                eventChunk.key = *audioKey;
            }
        }
        finish();
        emitEvent(
            BackendEventKind::RecoveryComplete,
            eventChunk,
            std::string("audio-sink-recovered:") + std::string(reason),
            {},
            recoveryToken);
        return true;
    }

    // AAC-ELD support is not implied by the presence of a factory named
    // avdec_aac (nor by aacparse).  Select a decoder only when its sink pad
    // advertises MPEG-4 raw AAC, which is the caps form emitted by aacparse
    // for ADTS/LOAS/AAC-ELD input.  The first real stream caps still remain
    // authoritative; a negotiation error is reported as a session-fatal Gst
    // error rather than silently mixing MF audio with Gst video.
    std::string selectAudioDecoderFactory()
    {
        static constexpr const char* kCandidates[] = {
            "fdkaacdec", "faad", "avdec_aac"};
        GstCaps* expected = gst_caps_new_simple(
            "audio/mpeg",
            "mpegversion", G_TYPE_INT, 4,
            "stream-format", G_TYPE_STRING, "raw",
            nullptr);
        if (expected == nullptr) {
            return {};
        }
        std::string selected;
        for (const auto* candidate : kCandidates) {
            GstElement* decoder = gst_element_factory_make(candidate, nullptr);
            if (decoder == nullptr) {
                continue;
            }
            GstPad* sinkPad = gst_element_get_static_pad(decoder, "sink");
            GstCaps* sinkCaps = sinkPad != nullptr
                ? gst_pad_query_caps(sinkPad, nullptr)
                : nullptr;
            const bool compatible = sinkCaps != nullptr &&
                gst_caps_can_intersect(expected, sinkCaps);
            if (sinkCaps != nullptr) {
                gst_caps_unref(sinkCaps);
            }
            if (sinkPad != nullptr) {
                gst_object_unref(sinkPad);
            }
            gst_object_unref(decoder);
            if (compatible) {
                selected = candidate;
                break;
            }
        }
        gst_caps_unref(expected);
        return selected;
    }

    std::string selectAudioSinkFactory()
    {
        // Prefer wasapi2sink when it is present.  The legacy wasapisink can
        // report rendered/non-zero PCM while its Windows per-session stream
        // remains inaudible (and it does not expose a writable session volume
        // property).  wasapi2sink exposes the same clock/sync contract plus
        // explicit mute/volume control.  Keep the legacy factory as a
        // compatibility fallback for packages that do not ship wasapi2.
        static constexpr const char* kCandidates[] = {
            "wasapi2sink", "wasapisink"};
        for (const auto* candidate : kCandidates) {
            GstElement* sink = gst_element_factory_make(candidate, nullptr);
            if (sink == nullptr) {
                continue;
            }
            const bool compatible = hasProperty(G_OBJECT(sink), "sync") &&
                hasProperty(G_OBJECT(sink), "provide-clock") &&
                hasProperty(G_OBJECT(sink), "ts-offset") &&
                hasProperty(G_OBJECT(sink), "mute");
            gst_object_unref(sink);
            if (compatible) {
                return candidate;
            }
        }
        return {};
    }

    bool buildPipeline()
    {
        if (options.enableVideo && options.videoWindow == nullptr) {
            // GstVideoOverlay must target the existing HID child window.  A
            // null handle would make d3d11videosink create/own an implicit
            // window and would also make later lazy-window recreation race
            // pipeline startup, so fail the opt-in session and let the host
            // select its MF fallback.
            failure = "video-window-missing";
            return false;
        }
        ProbeRequirement requirement;
        requirement.requireVideo = options.enableVideo;
        requirement.requireAudio = options.enableAudio;
        requirement.requireD3d11 = options.enableVideo;
        std::string audioDecoderFactory;
        if (options.enableAudio) {
            audioDecoderFactory = selectAudioDecoderFactory();
            if (audioDecoderFactory.empty()) {
                failure = "aac-eld-decoder-no-raw-capability";
                return false;
            }
            audioSinkFactory = selectAudioSinkFactory();
            if (audioSinkFactory.empty()) {
                failure = "audio-sink-no-compatible-factory";
                return false;
            }
            requirement.audioElements = {
                "aacparse", "audioconvert", "audioresample", "capsfilter",
                "volume",
                audioSinkFactory};
            requirement.audioElements.push_back(audioDecoderFactory);
        }
        const auto report = ProbeGStreamerRuntime(requirement);
        if (!report.ok()) {
            failure = report.failureReason.empty() ? "gstreamer-probe-failed" : report.failureReason;
            statsSnapshot.gstreamerVersion = report.version;
            return false;
        }
        statsSnapshot.gstreamerVersion = report.version;

        pipeline = gst_pipeline_new("nearcast-hid-av");
        if (pipeline == nullptr) {
            failure = "pipeline-create-failed";
            return false;
        }

        // Pin the session to a stable process/system clock before any branch
        // reaches READY.  The clock and base-time therefore survive an audio
        // endpoint reopen and remain common to both A/V branches.  The
        // explicit clock is intentionally not exposed through the public
        // backend contract; all cross-thread callers observe only snapshots.
        GstClock* sharedClock = gst_system_clock_obtain();
        if (sharedClock == nullptr) {
            failure = "pipeline-clock-create-failed";
            return false;
        }
        gst_pipeline_use_clock(GST_PIPELINE(pipeline), sharedClock);
        gst_object_unref(sharedClock);

        if (options.enableVideo) {
            if (!makeElement(videoSrc, "appsrc", "hid-video-src") ||
                !makeElement(videoParse, "h264parse", "hid-video-parse") ||
                !makeElement(videoDec, "d3d11h264dec", "hid-video-dec") ||
                !makeElement(videoRate, "identity", "hid-video-render-cap") ||
                !makeElement(videoQueue, "queue", "hid-video-queue") ||
                !makeElement(videoConvert, "d3d11convert", "hid-video-convert") ||
                !makeElement(videoSink, "d3d11videosink", "hid-video-sink")) {
                return false;
            }
            if (!hasProperty(G_OBJECT(videoDec), "adapter-luid")) {
                failure = "d3d11-decoder-adapter-property-missing";
                return false;
            }
            if (!hasProperty(G_OBJECT(videoConvert), "adapter") ||
                !hasProperty(G_OBJECT(videoSink), "adapter")) {
                failure = "d3d11-adapter-selection-property-missing";
                return false;
            }
            // Presented-event accounting and the existing HID HWND lifecycle
            // are part of the backend contract.  GStreamer 1.22 introduced
            // both the opt-in property and signal; reject older/custom sinks
            // explicitly so they cannot render invisibly while reporting no
            // Presented cursor.
            if (!hasProperty(G_OBJECT(videoSink), "emit-present") ||
                !hasSignal(G_OBJECT(videoSink), "present")) {
                failure = "d3d11-sink-present-signal-unavailable";
                return false;
            }
            // d3d11h264dec factories are adapter-specific. Resolve its LUID
            // before READY and pin convert/sink to the corresponding DXGI
            // adapter index so a hybrid-GPU system cannot silently introduce
            // a cross-adapter copy or a second D3D11 device. Failure is a
            // startup-boundary MF fallback, before either media branch runs.
            gint64 decoderAdapterLuid = 0;
            g_object_get(videoDec, "adapter-luid", &decoderAdapterLuid, nullptr);
            const auto decoderAdapter = findDxgiAdapter(decoderAdapterLuid);
            if (!decoderAdapter.has_value()) {
                failure = "d3d11-decoder-adapter-not-found";
                return false;
            }
            g_object_set(videoConvert,
                         "adapter", static_cast<gint>(decoderAdapter->index), nullptr);
            g_object_set(videoSink,
                         "adapter", static_cast<gint>(decoderAdapter->index), nullptr);
            expectedAdapterLuid = decoderAdapter->luid;
            statsSnapshot.gpuAdapter = formatAdapter(*decoderAdapter);
            statsSnapshot.gpuAdapterLuid = decoderAdapter->luid;
            statsSnapshot.gpuMemoryBudgetBytes = decoderAdapter->budgetBytes;
            statsSnapshot.gpuMemoryUsageBytes = decoderAdapter->currentUsageBytes;
            g_object_set(videoSrc,
                         "is-live", TRUE,
                         "format", GST_FORMAT_TIME,
                         "block", FALSE,
                         "max-bytes", static_cast<guint64>(kVideoAppSrcMaxBytes),
                         "max-buffers", static_cast<guint64>(kVideoAppSrcMaxBuffers),
                         "do-timestamp", FALSE,
                         nullptr);
            // appsrc's leaky-type property is available in the supported
            // 1.22+ line.  Keep the guard for vendor builds that expose only
            // the older enum/property spelling; the default remains
            // non-leaky, which is the required encoded-ingress behavior.
            if (hasProperty(G_OBJECT(videoSrc), "leaky-type")) {
                g_object_set(videoSrc, "leaky-type", GST_APP_LEAKY_TYPE_NONE, nullptr);
            } else if (hasProperty(G_OBJECT(videoSrc), "leaky")) {
                g_object_set(videoSrc, "leaky", GST_APP_LEAKY_TYPE_NONE, nullptr);
            }
            g_object_set(videoParse, "disable-passthrough", TRUE, nullptr);
            g_object_set(videoQueue,
                         "max-size-buffers",
                         static_cast<guint>(decodedVideoQueueCapacity),
                         "max-size-bytes", static_cast<guint>(0),
                         "max-size-time", static_cast<guint64>(kDecodedVideoBurstWindow),
                         // Leaky downstream is deliberate here.  It bounds
                         // Present latency without dropping encoded IDRs or
                         // stalling the shared control thread while the sink
                         // waits on an old PTS.
                         "leaky", 2,
                         nullptr);
            // The identity element is intentionally only a scheduling point.
            // The render-FPS policy is installed on its sink pad below.  This
            // avoids videorate's implicit duplicate/early-PTS drops and lets
            // the policy preserve every verified IDR.  The optional
            // geometry/navigation properties are guarded for older 1.22
            // vendor builds.
            g_object_set(videoSink, "sync", TRUE, "qos", FALSE,
                         "max-lateness", static_cast<gint64>(-1),
                         "emit-present", TRUE, nullptr);
            // A live video branch must not hold the shared pipeline in
            // PAUSED while an unrelated audio sink is opening.  Present is
            // still clock-synchronised by `sync`; `async=false` only removes
            // the preroll barrier during state changes.
            setBooleanIfPresent(G_OBJECT(videoSink), "async", FALSE);
            setBooleanIfPresent(G_OBJECT(videoSink), "redraw-on-update", FALSE);
            setBooleanIfPresent(G_OBJECT(videoSink), "enable-navigation-events", FALSE);
            if (hasProperty(G_OBJECT(videoSink), "fullscreen-toggle-mode")) {
                g_object_set(videoSink, "fullscreen-toggle-mode", 0, nullptr);
            }
            if (options.videoWindow != nullptr && GST_IS_VIDEO_OVERLAY(videoSink)) {
                gst_video_overlay_set_window_handle(
                    GST_VIDEO_OVERLAY(videoSink),
                    static_cast<guintptr>(reinterpret_cast<std::uintptr_t>(options.videoWindow)));
            }
            GstCaps* inputCaps = gst_caps_new_simple(
                "video/x-h264",
                "stream-format", G_TYPE_STRING, "byte-stream",
                "alignment", G_TYPE_STRING, "au",
                nullptr);
            gst_app_src_set_caps(GST_APP_SRC(videoSrc), inputCaps);
            gst_caps_unref(inputCaps);
            rawCaps = gst_caps_from_string("video/x-raw(memory:D3D11Memory)");
            GstElement* rawFilter = gst_element_factory_make("capsfilter", "hid-video-raw-caps");
            if (rawFilter == nullptr || rawCaps == nullptr) {
                if (rawFilter != nullptr) gst_object_unref(rawFilter);
                failure = "video-caps-filter-failed";
                return false;
            }
            g_object_set(rawFilter, "caps", rawCaps, nullptr);
            gst_bin_add_many(GST_BIN(pipeline), videoSrc, videoParse, videoDec, rawFilter,
                             videoRate, videoQueue, videoConvert, videoSink, nullptr);
            if (!gst_element_link_many(videoSrc, videoParse, videoDec, rawFilter,
                                       videoRate, videoQueue, videoConvert, videoSink, nullptr)) {
                failure = "video-link-failed";
                return false;
            }
            presentHandlerId = g_signal_connect(
                videoSink, "present", G_CALLBACK(&Impl::onPresent), this);
            if (presentHandlerId == 0) {
                failure = "video-present-signal-connect-failed";
                return false;
            }
            GstPad* decodedPad = gst_element_get_static_pad(videoDec, "src");
            if (decodedPad == nullptr) {
                failure = "video-decoder-src-pad-missing";
                return false;
            }
            decodedPadRef = decodedPad;
            decodedProbeId = gst_pad_add_probe(
                decodedPadRef, GST_PAD_PROBE_TYPE_BUFFER,
                &Impl::onDecodedProbe, this, nullptr);
            if (decodedProbeId == 0) {
                failure = "video-decoder-probe-failed";
                return false;
            }
            GstPad* sinkPad = gst_element_get_static_pad(videoSink, "sink");
            if (sinkPad == nullptr) {
                failure = "video-sink-pad-missing";
                return false;
            }
            sinkPadRef = sinkPad;
            sinkProbeId = gst_pad_add_probe(
                sinkPadRef, GST_PAD_PROBE_TYPE_BUFFER,
                &Impl::onSinkProbe, this, nullptr);
            if (sinkProbeId == 0) {
                failure = "video-sink-probe-failed";
                return false;
            }
            GstPad* rateSinkPad = gst_element_get_static_pad(videoRate, "sink");
            GstPad* rateSrcPad = gst_element_get_static_pad(videoRate, "src");
            if (rateSinkPad == nullptr || rateSrcPad == nullptr) {
                if (rateSinkPad != nullptr) {
                    gst_object_unref(rateSinkPad);
                }
                if (rateSrcPad != nullptr) {
                    gst_object_unref(rateSrcPad);
                }
                failure = "video-rate-pad-missing";
                return false;
            }
            videoRateInputProbeId = gst_pad_add_probe(
                rateSinkPad, GST_PAD_PROBE_TYPE_BUFFER,
                &Impl::onVideoRateInputProbe, this, nullptr);
            videoRateOutputProbeId = gst_pad_add_probe(
                rateSrcPad, GST_PAD_PROBE_TYPE_BUFFER,
                &Impl::onVideoRateOutputProbe, this, nullptr);
            gst_object_unref(rateSinkPad);
            gst_object_unref(rateSrcPad);
            if (videoRateInputProbeId == 0 || videoRateOutputProbeId == 0) {
                failure = "video-rate-probe-failed";
                return false;
            }
        }

        if (options.enableAudio) {
            if (!makeElement(audioSrc, "appsrc", "hid-audio-src") ||
                !makeElement(audioQueue, "queue", "hid-audio-queue") ||
                !makeElement(audioParse, "aacparse", "hid-audio-parse") ||
                !makeElement(audioConvert, "audioconvert", "hid-audio-convert") ||
                !makeElement(audioResample, "audioresample", "hid-audio-resample") ||
                !makeElement(audioOutputConvert, "audioconvert", "hid-audio-output-convert") ||
                !makeElement(audioOutputCaps, "capsfilter", "hid-audio-output-caps") ||
                !makeElement(audioVolume, "volume", "hid-audio-volume") ||
                !makeElement(audioSink, audioSinkFactory.c_str(), "hid-audio-sink")) {
                return false;
            }
            if (!makeElement(
                    audioDec, audioDecoderFactory.c_str(), "hid-audio-dec")) {
                return false;
            }
            g_object_set(audioSrc,
                         "is-live", TRUE,
                         "format", GST_FORMAT_TIME,
                         "block", FALSE,
                         "max-bytes", static_cast<guint64>(kAudioAppSrcMaxBytes),
                         "max-buffers", static_cast<guint64>(kAudioAppSrcMaxBuffers),
                         "do-timestamp", FALSE,
                         nullptr);
            // HID audio can arrive in short transport bursts followed by a
            // several-hundred-millisecond USB/HID quiet period.  Keep the
            // encoded ingress non-leaky, but allow roughly one second of AAC
            // to accumulate so the WASAPI sink can continue through that
            // source-side quiet period.  This is only an admission bound;
            // video retains its own reserve in the shared command queue.
            if (hasProperty(G_OBJECT(audioSrc), "max-time")) {
                g_object_set(audioSrc, "max-time", static_cast<guint64>(GST_SECOND), nullptr);
            }
            if (hasProperty(G_OBJECT(audioSrc), "leaky-type")) {
                g_object_set(audioSrc, "leaky-type", GST_APP_LEAKY_TYPE_NONE, nullptr);
            } else if (hasProperty(G_OBJECT(audioSrc), "leaky")) {
                g_object_set(audioSrc, "leaky", GST_APP_LEAKY_TYPE_NONE, nullptr);
            }
            g_object_set(audioQueue,
                         "max-size-buffers", static_cast<guint>(kAudioQueueMaxBuffers),
                         "max-size-bytes", static_cast<guint>(0),
                         "max-size-time", static_cast<guint64>(kAudioQueueMaxTime),
                         nullptr);
            // Do not use queue::min-threshold-time as a permanent jitter
            // buffer.  queue re-arms that threshold every time its level
            // falls below the value, so a bursty HID source repeatedly parks
            // the decoder/sink and then releases a burst of late buffers.
            // The WASAPI sink owns its bounded device buffer; keeping this
            // queue threshold at the default (zero) lets it pace continuously
            // without blocking the video branch.
            g_object_set(audioVolume, "volume", options.startMuted ? 0.0 : 1.0, nullptr);
            // Keep the endpoint-facing format deterministic.  The AAC
            // decoder exposes F32 non-interleaved on this machine and
            // wasapi2sink otherwise negotiates S24LE; that path reports
            // rendered buffers but is not audible on the Hamedal endpoint.
            // Convert once at the branch boundary and feed both WASAPI sink
            // implementations the same 48 kHz, stereo, interleaved float
            // contract.  This is a caps/format choice only; the device AAC
            // timestamp remains the playout clock.
            GstCaps* outputCaps = gst_caps_new_simple(
                "audio/x-raw",
                "format", G_TYPE_STRING, "F32LE",
                "rate", G_TYPE_INT, 48000,
                "channels", G_TYPE_INT, 2,
                "layout", G_TYPE_STRING, "interleaved",
                nullptr);
            if (outputCaps == nullptr) {
                failure = "audio-output-caps-create-failed";
                return false;
            }
            g_object_set(audioOutputCaps, "caps", outputCaps, nullptr);
            gst_caps_unref(outputCaps);
            // The branch contract requests F32LE stereo at the sink.  Seed
            // the probe metadata before PLAYING so the first diagnostic
            // sample is interpreted correctly; the control-thread caps query
            // below replaces the decoded-side value if the selected decoder
            // negotiates S16/S32 instead.
            diagnosticAudioSinkPcmFormat.store(
                static_cast<std::uint8_t>(DiagnosticPcmFormat::F32LE),
                std::memory_order_relaxed);
            diagnosticAudioSinkPcmChannels.store(2, std::memory_order_relaxed);
            diagnosticAudioPcmFormat.store(
                static_cast<std::uint8_t>(DiagnosticPcmFormat::F32LE),
                std::memory_order_relaxed);
            diagnosticAudioPcmChannels.store(1, std::memory_order_relaxed);
            if (!configureAudioSink(audioSink)) {
                return false;
            }
            GstCaps* audioCaps = gst_caps_new_simple(
                "audio/mpeg",
                "mpegversion", G_TYPE_INT, 4,
                "stream-format", G_TYPE_STRING, "adts",
                "rate", G_TYPE_INT, 48000,
                "channels", G_TYPE_INT, 1,
                nullptr);
            gst_app_src_set_caps(GST_APP_SRC(audioSrc), audioCaps);
            gst_caps_unref(audioCaps);
            gst_bin_add_many(GST_BIN(pipeline), audioSrc, audioQueue, audioParse, audioDec,
                             audioConvert, audioResample, audioOutputConvert,
                             audioOutputCaps, audioVolume, audioSink, nullptr);
            if (!gst_element_link_many(audioSrc, audioQueue, audioParse, audioDec,
                                       audioConvert, audioResample, audioOutputConvert,
                                       audioOutputCaps, audioVolume, audioSink,
                                       nullptr)) {
                failure = "audio-link-failed";
                return false;
            }
            // These probes only update relaxed counters and timestamp
            // snapshots. They never take the backend mutex, query a sink
            // property, or format diagnostics on the audio streaming task.
            audioDecodedPadRef = gst_element_get_static_pad(audioConvert, "src");
            if (audioDecodedPadRef == nullptr) {
                failure = "audio-decoded-pad-missing";
                return false;
            }
            audioDecodedProbeId = gst_pad_add_probe(
                audioDecodedPadRef, GST_PAD_PROBE_TYPE_BUFFER,
                &Impl::onAudioDecodedProbe, this, nullptr);
            if (audioDecodedProbeId == 0) {
                failure = "audio-decoded-probe-failed";
                return false;
            }
            audioSinkPadRef = gst_element_get_static_pad(audioSink, "sink");
            if (audioSinkPadRef == nullptr) {
                failure = "audio-sink-pad-missing";
                return false;
            }
            audioSinkProbeId = gst_pad_add_probe(
                audioSinkPadRef, GST_PAD_PROBE_TYPE_BUFFER,
                &Impl::onAudioSinkProbe, this, nullptr);
            if (audioSinkProbeId == 0) {
                failure = "audio-sink-probe-failed";
                return false;
            }
        }

        // Apply the configured downstream cap before the pipeline enters
        // PLAYING.  The cap only governs decoded/raw delivery; encoded input
        // still reaches the decoder at the source rate.
        if (options.enableVideo) {
            applyFps(options.maxVideoPresentFps);
        }

        bus = gst_element_get_bus(pipeline);
        if (bus == nullptr) {
            failure = "pipeline-bus-failed";
            return false;
        }
        if (gst_element_set_state(pipeline, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE) {
            failure = "pipeline-ready-failed";
            return false;
        }
        if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
            failure = "pipeline-playing-failed";
            return false;
        }
        GstState currentState = GST_STATE_NULL;
        GstState pendingState = GST_STATE_VOID_PENDING;
        const auto settled = gst_element_get_state(
            pipeline, &currentState, &pendingState, 5 * GST_SECOND);
        const bool liveNoPreroll = settled == GST_STATE_CHANGE_NO_PREROLL &&
            currentState >= GST_STATE_PAUSED;
        const bool liveAsyncPlaying = settled == GST_STATE_CHANGE_ASYNC &&
            currentState >= GST_STATE_PAUSED && pendingState == GST_STATE_PLAYING;
        if (settled == GST_STATE_CHANGE_FAILURE ||
            (currentState != GST_STATE_PLAYING && !liveNoPreroll && !liveAsyncPlaying)) {
            failure = settled == GST_STATE_CHANGE_ASYNC
                ? std::string("pipeline-playing-timeout:current=") + stateName(currentState) +
                    ",pending=" + stateName(pendingState)
                : std::string("pipeline-playing-not-reached:current=") + stateName(currentState) +
                    ",pending=" + stateName(pendingState);
            return false;
        }
        // Some WASAPI sink implementations create the endpoint session only
        // during the READY->PLAYING transition.  Re-apply the requested state
        // after that transition so an explicitly unmuted HID session cannot
        // remain silent until the user presses the overlay mute button.
        applyAudioMuteState("pipeline-playing");
        // Keep sourceVideoFrameRate unset until the lifecycle Open arrives;
        // maxVideoPresentFps is independent and may be zero (uncapped).
        sourceVideoFrameRate = 0;
        statsSnapshot.pipelineState = currentState == GST_STATE_PLAYING
            ? "PLAYING"
            : "PLAYING-PENDING";
        // Do not claim zero-copy based on requested caps alone. The decoder
        // src-pad probe records the actually negotiated caps/memory feature
        // on the first decoded buffer.
        statsSnapshot.memoryType = options.enableVideo ? "pending" : "none";
        return true;
    }

    void destroyPipeline()
    {
        if (pipeline != nullptr) {
            gst_element_set_state(pipeline, GST_STATE_NULL);
            // Wait for every streaming task to leave the pipeline before
            // disconnecting callbacks and releasing their userData.  A
            // bounded wait here would permit a late pad/sink callback to
            // dereference this Impl after the pipeline is released (UAF), so
            // teardown deliberately favors the ordered, blocking transition.
            gst_element_get_state(pipeline, nullptr, nullptr, GST_CLOCK_TIME_NONE);
        }

        // gst_bin_add_many() takes ownership of each element that was added
        // to the pipeline.  A startup failure can nevertheless happen while
        // makeElement() is still constructing a branch, leaving some member
        // pointers owning standalone (parentless) elements.  Unref those
        // objects here before releasing the bin; parented elements remain
        // owned by the pipeline and are released by its final unref.  Without
        // this distinction every partial Gst startup followed by MF fallback
        // leaked one or more decoder/sink objects.
        auto releaseUnparented = [](GstElement*& element) {
            if (element == nullptr) {
                return;
            }
            if (GST_OBJECT_PARENT(element) == nullptr) {
                gst_object_unref(element);
                element = nullptr;
            }
        };
        releaseUnparented(videoSrc);
        releaseUnparented(videoParse);
        releaseUnparented(videoDec);
        releaseUnparented(videoRate);
        releaseUnparented(videoQueue);
        releaseUnparented(videoConvert);
        releaseUnparented(videoSink);
        releaseUnparented(audioSrc);
        releaseUnparented(audioQueue);
        releaseUnparented(audioParse);
        releaseUnparented(audioDec);
        releaseUnparented(audioConvert);
        releaseUnparented(audioResample);
        releaseUnparented(audioOutputConvert);
        releaseUnparented(audioOutputCaps);
        releaseUnparented(audioVolume);
        releaseUnparented(audioSink);
        if (decodedPadRef != nullptr) {
            if (decodedProbeId != 0) {
                gst_pad_remove_probe(decodedPadRef, decodedProbeId);
                decodedProbeId = 0;
            }
            gst_object_unref(decodedPadRef);
            decodedPadRef = nullptr;
        }
        if (sinkPadRef != nullptr) {
            if (sinkProbeId != 0) {
                gst_pad_remove_probe(sinkPadRef, sinkProbeId);
                sinkProbeId = 0;
            }
            gst_object_unref(sinkPadRef);
            sinkPadRef = nullptr;
        }
        if (audioDecodedPadRef != nullptr) {
            if (audioDecodedProbeId != 0) {
                gst_pad_remove_probe(audioDecodedPadRef, audioDecodedProbeId);
                audioDecodedProbeId = 0;
            }
            gst_object_unref(audioDecodedPadRef);
            audioDecodedPadRef = nullptr;
        }
        if (audioSinkPadRef != nullptr) {
            if (audioSinkProbeId != 0) {
                gst_pad_remove_probe(audioSinkPadRef, audioSinkProbeId);
                audioSinkProbeId = 0;
            }
            gst_object_unref(audioSinkPadRef);
            audioSinkPadRef = nullptr;
        }
        // The render-cap probes are installed on borrowed static-pad refs.
        // Remove them before the pipeline drops its element references so a
        // late streaming callback cannot observe a half-destroyed Impl.
        if (videoRate != nullptr) {
            GstPad* rateSinkPad = gst_element_get_static_pad(videoRate, "sink");
            GstPad* rateSrcPad = gst_element_get_static_pad(videoRate, "src");
            if (rateSinkPad != nullptr) {
                if (videoRateInputProbeId != 0) {
                    gst_pad_remove_probe(rateSinkPad, videoRateInputProbeId);
                    videoRateInputProbeId = 0;
                }
                gst_object_unref(rateSinkPad);
            }
            if (rateSrcPad != nullptr) {
                if (videoRateOutputProbeId != 0) {
                    gst_pad_remove_probe(rateSrcPad, videoRateOutputProbeId);
                    videoRateOutputProbeId = 0;
                }
                gst_object_unref(rateSrcPad);
            }
        }
        if (videoSink != nullptr && presentHandlerId != 0) {
            g_signal_handler_disconnect(videoSink, presentHandlerId);
            presentHandlerId = 0;
        }
        if (bus != nullptr) {
            gst_object_unref(bus);
            bus = nullptr;
        }
        if (pipeline != nullptr) {
            // gst_bin_add_many() takes ownership of the elements it adopts,
            // but buildPipeline() can fail while a later element is still a
            // standalone object (for example when an optional decoder or a
            // pad probe is unavailable).  Release only objects which have no
            // parent; parented elements are released by the pipeline below.
            // This keeps every startup-probe failure leak-free without
            // risking a double unref of an element owned by the bin.
            const auto releaseIfUnparented = [](GstElement*& element) {
                if (element == nullptr) {
                    return;
                }
                GstObject* parent = gst_object_get_parent(GST_OBJECT(element));
                if (parent != nullptr) {
                    gst_object_unref(parent);
                } else {
                    gst_object_unref(element);
                }
                element = nullptr;
            };
            releaseIfUnparented(videoSrc);
            releaseIfUnparented(videoParse);
            releaseIfUnparented(videoDec);
            releaseIfUnparented(videoRate);
            releaseIfUnparented(videoQueue);
            releaseIfUnparented(videoConvert);
            releaseIfUnparented(videoSink);
            releaseIfUnparented(audioSrc);
            releaseIfUnparented(audioQueue);
            releaseIfUnparented(audioParse);
            releaseIfUnparented(audioDec);
            releaseIfUnparented(audioConvert);
            releaseIfUnparented(audioResample);
            releaseIfUnparented(audioOutputConvert);
            releaseIfUnparented(audioOutputCaps);
            releaseIfUnparented(audioVolume);
            releaseIfUnparented(audioSink);
            gst_object_unref(pipeline);
            pipeline = nullptr;
        }
        // If pipeline creation itself failed, the standalone-element cleanup
        // above is skipped; release those objects here as well.  In the
        // normal path all pointers were already cleared by the parent-aware
        // helper, so this is a no-op.
        const auto releaseStandalone = [](GstElement*& element) {
            if (element != nullptr) {
                gst_object_unref(element);
                element = nullptr;
            }
        };
        releaseStandalone(videoSrc);
        releaseStandalone(videoParse);
        releaseStandalone(videoDec);
        releaseStandalone(videoRate);
        releaseStandalone(videoQueue);
        releaseStandalone(videoConvert);
        releaseStandalone(videoSink);
        releaseStandalone(audioSrc);
        releaseStandalone(audioQueue);
        releaseStandalone(audioParse);
        releaseStandalone(audioDec);
        releaseStandalone(audioConvert);
        releaseStandalone(audioResample);
        releaseStandalone(audioOutputConvert);
        releaseStandalone(audioOutputCaps);
        releaseStandalone(audioVolume);
        releaseStandalone(audioSink);
        if (rawCaps != nullptr) {
            gst_caps_unref(rawCaps);
            rawCaps = nullptr;
        }
        if (diagnosticDecodedBuffer != nullptr) {
            gst_buffer_unref(diagnosticDecodedBuffer);
            diagnosticDecodedBuffer = nullptr;
        }
        if (diagnosticSinkBuffer != nullptr) {
            gst_buffer_unref(diagnosticSinkBuffer);
            diagnosticSinkBuffer = nullptr;
        }
        if (diagnosticAudioDecodedPcmBuffer != nullptr) {
            gst_buffer_unref(diagnosticAudioDecodedPcmBuffer);
            diagnosticAudioDecodedPcmBuffer = nullptr;
        }
        if (diagnosticAudioSinkPcmBuffer != nullptr) {
            gst_buffer_unref(diagnosticAudioSinkPcmBuffer);
            diagnosticAudioSinkPcmBuffer = nullptr;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            pendingTimestamps.clear();
            presentReady.clear();
            anchorValid = false;
            anchorResetPending = false;
            appliedVideoKey.reset();
            appliedAudioKey.reset();
            sourceAnchorUs = 0;
            gstAnchorRunningNs = 0;
            audioClockActive = false;
            audioClockSnapshot = {};
            audioAnchorValid = false;
            audioAnchorSourceUs = 0;
            audioAnchorRunningNs = 0;
            resetAudioPtsTimeline();
            audioDiscontinuityPending = false;
            audioRecoveryState = {};
            pipelinePlayingWatchdog.reset();
            audioSampleRate = 48000;
            audioTransportFormat = "adts";
            negotiatedVideoCapsRecorded = false;
            d3d11DeviceRecorded = false;
            sinkD3d11DeviceValidated = false;
            diagnosticD3d11Device.Reset();
            expectedAdapterLuid = 0;
            statsSnapshot.decodedQueueDepth = 0;
            lastVideoSourceTimestampUs = 0;
            lastVideoDurationNs = 0;
            lastVideoTimestampValid = false;
            lastVideoPtsForOrdering = GST_CLOCK_TIME_NONE;
            lastVideoPtsOrderingValid = false;
            videoSpsSeen = false;
            videoPpsSeen = false;
        }
    }

    void threadMain()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            controlThreadId = std::this_thread::get_id();
        }
        if (!ConfigureGStreamerRuntime()) {
            setReady(false, LastGStreamerProbe().failureReason.empty()
                ? "gstreamer-runtime-unavailable"
                : LastGStreamerProbe().failureReason);
            std::lock_guard<std::mutex> lock(mutex);
            controlThreadId = {};
            return;
        }

        // Keep HID's event sources isolated from UxPlay and from the process
        // default context.  All Gst object creation/state/signal work remains
        // serialized on this control thread; non-blocking iterations also
        // service any source an element attaches to the thread-default
        // context without requiring a second GLib loop thread.
        mainContext = g_main_context_new();
        if (mainContext == nullptr) {
            setReady(false, "gstreamer-main-context-create-failed");
            std::lock_guard<std::mutex> lock(mutex);
            controlThreadId = {};
            return;
        }
        g_main_context_push_thread_default(mainContext);
        if (!buildPipeline()) {
            const auto reason = failure.empty() ? "gstreamer-pipeline-create-failed" : failure;
            // buildPipeline only touches Gst state on this control thread;
            // clean it before publishing startup failure.
            destroyPipeline();
            g_main_context_pop_thread_default(mainContext);
            g_main_context_unref(mainContext);
            mainContext = nullptr;
            setReady(false, reason);
            std::lock_guard<std::mutex> lock(mutex);
            controlThreadId = {};
            return;
        }
        setReady(true);
        for (;;) {
            Command command;
            bool haveCommand = false;
            {
                std::unique_lock<std::mutex> lock(mutex);
                if (commands.empty() && !stopRequested) {
                    lock.unlock();
                    pollBus();
                    lock.lock();
                    if (commands.empty() && !stopRequested) {
                        cv.wait_for(lock, std::chrono::milliseconds(5));
                    }
                }
                if (stopRequested) {
                    break;
                }
                if (!commands.empty()) {
                    // A deferred Submit is kept at the head of its own
                    // media-kind FIFO, but an opposite-kind Submit may run
                    // while it is blocked. Lifecycle commands are selected
                    // first so Close/Open fences cannot be trapped behind a
                    // full appsrc.
                    auto next = nextCommandLocked();
                    command = std::move(*next);
                    commands.erase(next);
                    haveCommand = true;
#if NEARCAST_ENABLE_HID_GSTREAMER
                    if (command.kind == CommandKind::Submit &&
                        command.mediaKind == EncodedMediaKind::Video) {
                        diagnosticVideoQueuePopped.fetch_add(
                            1, std::memory_order_relaxed);
                        diagnosticVideoQueueLastPopSeq.store(
                            command.chunk.seqId, std::memory_order_relaxed);
                        diagnosticVideoQueueLastPopCursor.store(
                            command.chunk.cursor, std::memory_order_relaxed);
                    }
#endif
                }
            }
            if (haveCommand) {
                const bool wasSubmit = command.kind == CommandKind::Submit;
                const auto submittedBytes = command.chunk.data.size();
                auto deferred = processCommand(std::move(command));
                std::unique_lock<std::mutex> lock(mutex);
                bool requeued = false;
                if (deferred.has_value() && !stopRequested && !fatal) {
                    const auto& active = deferred->mediaKind == EncodedMediaKind::Video
                        ? videoKey
                        : audioKey;
                    // A close/open can overtake an appsrc retry at the public
                    // ingress fence. Do not let a stale blocked AU prevent its
                    // Close command from reaching the control thread.
                    if (active.has_value() && sameKey(*active, deferred->chunk.key)) {
                        if (!deferred->appsrcDeferred) {
                            ++statsSnapshot.appsrcBackpressure;
                            deferred->appsrcDeferred = true;
                        }
                        // Keep a blocked branch from starving the other A/V
                        // branch, while preserving FIFO within the blocked
                        // branch. Requeue before the next same-kind Submit;
                        // nextCommandLocked() then services the opposite
                        // branch until this appsrc can accept the AU.
                        const auto deferredKind = deferred->mediaKind;
                        const auto deferredSeq = deferred->chunk.seqId;
                        const auto deferredCursor = deferred->chunk.cursor;
                        const bool reordered = requeueDeferredCommandLocked(
                            std::move(*deferred));
#if NEARCAST_ENABLE_HID_GSTREAMER
                        if (deferredKind == EncodedMediaKind::Video) {
                            diagnosticVideoQueueDeferred.fetch_add(
                                1, std::memory_order_relaxed);
                            diagnosticVideoQueueLastDeferSeq.store(
                                deferredSeq, std::memory_order_relaxed);
                            diagnosticVideoQueueLastDeferCursor.store(
                                deferredCursor, std::memory_order_relaxed);
                            if (reordered) {
                                diagnosticVideoQueueReordered.fetch_add(
                                    1, std::memory_order_relaxed);
                            }
                        }
#endif
                        requeued = true;
                        const auto hasLifecycleCommand = [this]() {
                            return std::any_of(
                                commands.begin(), commands.end(),
                                [](const Command& queued) {
                                    return queued.kind != CommandKind::Submit;
                                });
                        };
                        // If every queued item is currently backpressured,
                        // yield a bounded interval instead of repeatedly
                        // polling appsrc and contending with the streaming
                        // task. A newly queued Open/Close/Set command wakes
                        // this wait immediately and still wins the fence.
                        if (!hasLifecycleCommand()) {
                            cv.wait_for(lock, std::chrono::milliseconds(2), [this]() {
                                return stopRequested || fatal || std::any_of(
                                    commands.begin(), commands.end(),
                                    [](const Command& queued) {
                                        return queued.kind != CommandKind::Submit;
                                    });
                            });
                        }
                    }
                }
                if (wasSubmit && !requeued) {
                    commandBytes -= std::min<std::uint64_t>(
                        commandBytes, submittedBytes);
                }
            }
            // A live Gst source (notably WASAPI notifications) can remain
            // ready continuously.  Draining the private context with an
            // unbounded `while (iteration)` lets that source starve Submit,
            // Open/Close and appsrc retry commands, which in turn surfaces as
            // permanent MediaCore WouldBlock.  Service a bounded batch and
            // return to the command queue on every turn.
            for (unsigned iteration = 0; iteration < 32; ++iteration) {
                if (!g_main_context_pending(mainContext) ||
                    !g_main_context_iteration(mainContext, FALSE)) {
                    break;
                }
            }
            drainPresentationEvent();
            updateDecodedQueueSnapshot();
            logDiagnosticsIfDue();
            updateAudioClockSnapshot();
            pollBus();
        }
        destroyPipeline();
        // Best-effort bounded drain during teardown; Gst state is already
        // NULL, so no callback should be allowed to monopolise shutdown.
        for (unsigned iteration = 0; iteration < 32; ++iteration) {
            if (!g_main_context_pending(mainContext) ||
                !g_main_context_iteration(mainContext, FALSE)) {
                break;
            }
        }
        g_main_context_pop_thread_default(mainContext);
        g_main_context_unref(mainContext);
        mainContext = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex);
            runningFlag = false;
            statsSnapshot.running = false;
            statsSnapshot.pipelineState = "NULL";
            controlThreadId = {};
        }
    }

    std::optional<Command> processCommand(Command command)
    {
        switch (command.kind) {
        case CommandKind::Open:
            applyOpen(command.descriptor);
            break;
        case CommandKind::Submit:
            if (!processSubmit(command)) {
                return std::optional<Command>{std::move(command)};
            }
            break;
        case CommandKind::Close:
            applyClose(command.mediaKind, command.streamKey);
            break;
        case CommandKind::SetMuted:
            // setMuted() publishes the desired product state under `mutex`
            // before enqueueing this command.  Do not write options here:
            // this control-thread dispatch can race a UI toggle and would
            // turn a harmless command reorder into a data race/stale mute.
            applyAudioMuteState("command");
            break;
        case CommandKind::SetFps:
            applyFps(command.value);
            break;
        case CommandKind::SetAudioDelay:
            appliedAudioDelayMs = command.value;
            if (audioSink != nullptr) {
                g_object_set(audioSink, "ts-offset",
                             static_cast<gint64>(command.value) * GST_MSECOND, nullptr);
            }
            break;
        case CommandKind::ReanchorAudio:
            applyAudioReanchor(command);
            break;
        case CommandKind::ResetAudio:
            applyAudioReset(command);
            break;
        }
        return std::nullopt;
    }

    void applyAudioReanchor(const Command& command)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!audioKey.has_value() ||
                !sameKey(*audioKey, command.streamKey)) {
                return;
            }

            // Fence the old playback-clock snapshot and sample-count domain.
            // The next retained AAC AU establishes a fresh local anchor
            // against the current Gst running time. This is deliberately
            // separate from sink recovery: no endpoint recreation and no
            // shared-pipeline state transition occur here.
            audioDiscontinuityPending = true;
            audioClockActive = false;
            audioClockSnapshot = {};
            audioClockSnapshot.sampleRate = audioSampleRate;
            audioAnchorValid = false;
            audioAnchorSourceUs = 0;
            audioAnchorRunningNs = 0;
            resetAudioPtsTimeline();
            // A soft boundary must not be followed by AAC commands admitted
            // before that boundary. Drop those encoded AUs at the control
            // queue fence; the next device packet establishes the fresh
            // sink-facing sample timeline.
            eraseQueuedAudioSubmitsLocked(command.streamKey);
        }

        // Clear already queued encoded buffers before the new segment starts.
        // This is a branch-local appsrc flush (not endpoint recovery), so it
        // cannot block or reset the independent video branch. Without it,
        // old late PTS values can remain ahead of the newly re-anchored first
        // packet and keep WASAPI silent until they age out.
        flushAudioBranch();

        if (options.mediaDiagnostics) {
            log(std::string("HID Gst audio timeline re-anchored reason=") +
                (command.reason.empty() ? "boundary" : command.reason));
        }
    }

    void applyAudioReset(const Command& command)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!audioKey.has_value() ||
                !sameKey(*audioKey, command.streamKey)) {
                return;
            }
            audioDiscontinuityPending = true;
            audioClockActive = false;
            audioClockSnapshot = {};
            audioClockSnapshot.sampleRate = audioSampleRate;
            audioAnchorValid = false;
            audioAnchorSourceUs = 0;
            audioAnchorRunningNs = 0;
            eraseQueuedAudioSubmitsLocked(command.streamKey);
        }
        // Flush only the AAC branch.  The video branch, shared pipeline
        // clock and source anchor remain intact; the next audio buffer is
        // marked DISCONT so parser/decoder state starts a fresh segment.
        flushAudioBranch();
        EncodedMediaChunk eventChunk;
        eventChunk.key = command.streamKey;
        emitEvent(
            BackendEventKind::RecoveryComplete,
            eventChunk,
            command.reason.empty() ? "audio-branch-reset" : command.reason,
            {},
            command.recoveryToken);
    }

    void applyOpen(const EncodedMediaDescriptor& descriptor)
    {
        const bool appliesVideo = descriptor.kind == EncodedMediaKind::Video &&
            videoSrc != nullptr;
        const bool appliesAudio = descriptor.kind == EncodedMediaKind::Audio &&
            audioSrc != nullptr;
        if (!appliesVideo && !appliesAudio) {
            return;
        }
        AudioInputCapsSpec audioCapsSpec;
        if (appliesAudio) {
            audioCapsSpec = ResolveAudioInputCaps(descriptor);
            if (!audioCapsSpec) {
                EncodedMediaChunk eventChunk;
                eventChunk.key = descriptor.key;
                markFatal(audioCapsSpec.failureReason, &eventChunk);
                return;
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (anchorResetPending) {
                anchorValid = false;
                sourceAnchorUs = 0;
                gstAnchorRunningNs = 0;
                anchorResetPending = false;
            }
            if (appliesVideo) {
                appliedVideoKey = descriptor.key;
            } else {
                appliedAudioKey = descriptor.key;
            }
        }
        if (appliesVideo) {
            flushVideoBranch();
            clearSafeIdrPts();
            // Drop any encoded/present bookkeeping from a previous
            // generation before accepting the replacement stream.  This is
            // a fence for diagnostics only; the appsrc itself remains live
            // so the shared audio branch is not restarted.
            {
                std::lock_guard<std::mutex> lock(mutex);
                pendingTimestamps.erase(
                    std::remove_if(pendingTimestamps.begin(), pendingTimestamps.end(),
                                   [&descriptor](const PendingTimestamp& item) {
                                       return !sameKey(item.key, descriptor.key);
                                   }),
                    pendingTimestamps.end());
                presentReady.erase(
                    std::remove_if(presentReady.begin(), presentReady.end(),
                                   [&descriptor](const PendingTimestamp& item) {
                                       return !sameKey(item.key, descriptor.key);
                                   }),
                    presentReady.end());
                lastVideoSourceTimestampUs = 0;
                lastVideoDurationNs = 0;
                lastVideoTimestampValid = false;
                lastVideoPtsForOrdering = GST_CLOCK_TIME_NONE;
                lastVideoPtsOrderingValid = false;
                videoSpsSeen = false;
                videoPpsSeen = false;
                presentationNotifiedForStream = false;
                presentationEventPending.store(false, std::memory_order_relaxed);
                presentationEventCursor.store(0, std::memory_order_relaxed);
                presentationEventQueueAgeMs.store(0, std::memory_order_relaxed);
            }
            GstCaps* caps = gst_caps_new_simple(
                "video/x-h264", "stream-format", G_TYPE_STRING, "byte-stream",
                "alignment", G_TYPE_STRING, "au", nullptr);
            // The AXTP lifecycle descriptor already carries the negotiated
            // encoder rate.  Propagate it into appsrc caps so h264parse and
            // d3d11h264dec do not fall back to the stream's legacy 25fps
            // default when the source was opened at 30fps.  This is only
            // caps metadata; per-buffer PTS/DURATION still come from the
            // device sampling timestamps.
            const bool validSourceRate = descriptor.frameRate != 0 &&
                descriptor.frameRate <= static_cast<std::uint32_t>(G_MAXINT);
            if (validSourceRate) {
                gst_caps_set_simple(
                    caps,
                    // Use the function form instead of GST_TYPE_FRACTION:
                    // the latter is an imported data symbol and conflicts
                    // with NearCast's delay-loaded GStreamer DLL.
                    "framerate", gst_fraction_get_type(),
                    static_cast<gint>(descriptor.frameRate), 1,
                    nullptr);
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                sourceVideoFrameRate = validSourceRate ? descriptor.frameRate : 0;
            }
            gst_app_src_set_caps(GST_APP_SRC(videoSrc), caps);
            gst_caps_unref(caps);
        } else if (appliesAudio) {
            flushAudioBranch();
            const auto rate = audioCapsSpec.sampleRate;
            const auto channels = audioCapsSpec.channels;
            GstCaps* caps = gst_caps_new_simple(
                audioCapsSpec.mediaType.c_str(),
                "mpegversion", G_TYPE_INT, audioCapsSpec.mpegVersion,
                "stream-format", G_TYPE_STRING, audioCapsSpec.streamFormat.c_str(),
                "rate", G_TYPE_INT, static_cast<gint>(rate),
                "channels", G_TYPE_INT, static_cast<gint>(channels), nullptr);
            gst_app_src_set_caps(GST_APP_SRC(audioSrc), caps);
            gst_caps_unref(caps);
            {
                std::lock_guard<std::mutex> lock(mutex);
                audioSampleRate = rate;
                audioTransportFormat = audioCapsSpec.streamFormat;
                audioClockActive = false;
                audioClockSnapshot = {};
                audioClockSnapshot.sampleRate = rate;
                audioAnchorValid = false;
                audioAnchorSourceUs = 0;
                audioAnchorRunningNs = 0;
                resetAudioPtsTimeline();
                audioDiscontinuityPending = true;
            }
            // The audio Open is the first lifecycle fence after the sink has
            // reached PLAYING.  Re-apply here as well because wasapi2sink can
            // lazily instantiate its session when the first caps arrive.
            applyAudioMuteState("audio-open");
        }
    }

    void applyClose(EncodedMediaKind kind, const EncodedStreamKey& closedKey)
    {
        // Do not send EOS: that would stop the shared pipeline and silently
        // kill the other A/V branch. A new Open changes caps and the complete
        // stream-key fence discards queued buffers from the old generation.
        if (kind == EncodedMediaKind::Video) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!appliedVideoKey.has_value() ||
                    !sameKey(*appliedVideoKey, closedKey)) {
                    return;
                }
                appliedVideoKey.reset();
            }
            flushVideoBranch();
            clearSafeIdrPts();
            std::lock_guard<std::mutex> lock(mutex);
            pendingTimestamps.erase(
                std::remove_if(pendingTimestamps.begin(), pendingTimestamps.end(),
                               [&closedKey](const PendingTimestamp& item) {
                                   return sameKey(item.key, closedKey);
                }),
                pendingTimestamps.end());
            presentReady.erase(
                std::remove_if(presentReady.begin(), presentReady.end(),
                               [&closedKey](const PendingTimestamp& item) {
                                   return sameKey(item.key, closedKey);
                }),
                presentReady.end());

            // Commands may already be queued behind this Close command.  Do
            // not let an old generation reach appsrc after the close fence.
            for (auto it = commands.begin(); it != commands.end();) {
                if (it->kind == CommandKind::Submit &&
                    it->mediaKind == EncodedMediaKind::Video &&
                    sameKey(it->chunk.key, closedKey)) {
                    commandBytes -= std::min<std::uint64_t>(
                        commandBytes, it->chunk.data.size());
                    it = commands.erase(it);
                } else {
                    ++it;
                }
            }
            queuedEvents.erase(
                std::remove_if(queuedEvents.begin(), queuedEvents.end(),
                               [&closedKey](const QueuedEvent& item) {
                                   return item.event.kind != BackendEventKind::Error &&
                                       sameKey(item.event.streamKey, closedKey);
                               }),
                queuedEvents.end());
            lastVideoSourceTimestampUs = 0;
            lastVideoDurationNs = 0;
            lastVideoTimestampValid = false;
            lastVideoPtsForOrdering = GST_CLOCK_TIME_NONE;
            lastVideoPtsOrderingValid = false;
            videoSpsSeen = false;
            videoPpsSeen = false;
            presentationNotifiedForStream = false;
            presentationEventPending.store(false, std::memory_order_relaxed);
            presentationEventCursor.store(0, std::memory_order_relaxed);
            presentationEventQueueAgeMs.store(0, std::memory_order_relaxed);
            if (!appliedVideoKey.has_value() && !appliedAudioKey.has_value()) {
                anchorResetPending = true;
            }
        } else {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!appliedAudioKey.has_value() ||
                    !sameKey(*appliedAudioKey, closedKey)) {
                    return;
                }
                appliedAudioKey.reset();
            }
            flushAudioBranch();
            std::lock_guard<std::mutex> lock(mutex);
            audioClockActive = false;
            audioClockSnapshot = {};
            audioClockSnapshot.sampleRate = audioSampleRate;
            audioAnchorValid = false;
            audioAnchorSourceUs = 0;
            audioAnchorRunningNs = 0;
            resetAudioPtsTimeline();
            audioDiscontinuityPending = false;
            for (auto it = commands.begin(); it != commands.end();) {
                if (it->kind == CommandKind::Submit &&
                    it->mediaKind == EncodedMediaKind::Audio &&
                    sameKey(it->chunk.key, closedKey)) {
                    commandBytes -= std::min<std::uint64_t>(
                        commandBytes, it->chunk.data.size());
                    it = commands.erase(it);
                } else {
                    ++it;
                }
            }
            queuedEvents.erase(
                std::remove_if(queuedEvents.begin(), queuedEvents.end(),
                               [&closedKey](const QueuedEvent& item) {
                                   return item.event.kind != BackendEventKind::Error &&
                                       sameKey(item.event.streamKey, closedKey);
                }),
                queuedEvents.end());
            if (!appliedVideoKey.has_value() && !appliedAudioKey.has_value()) {
                anchorResetPending = true;
            }
        }
    }

    void flushVideoBranch()
    {
        flushBranch(videoSrc);
    }

    void flushAudioBranch()
    {
        flushBranch(audioSrc);
    }

    static void flushBranch(GstElement* source)
    {
        if (source == nullptr) {
            return;
        }
        // Send the flush through GstAppSrc itself, rather than pushing it only
        // on the borrowed src pad.  Appsrc owns a private encoded-buffer
        // queue; a pad-only FLUSH_START/STOP reaches downstream elements but
        // does not call gst_app_src_flush_queued(), leaving that queue full
        // forever after an audio/video timeline reset.  The element event
        // handler both clears the private queue and forwards the branch-local
        // flush downstream.  No pipeline state/base-time change is made, so
        // the other A/V branch and the shared clock continue uninterrupted.
        gst_element_send_event(source, gst_event_new_flush_start());
        gst_element_send_event(source, gst_event_new_flush_stop(FALSE));
    }

    void applyFps(std::uint32_t fps)
    {
        // This value is read by the raw-surface probe from a streaming thread,
        // so publish it atomically and reset only the local pacing cursor.
        // No Gst object mutation is needed for a cap change, which avoids a
        // renegotiation and keeps cast.setRenderFps out of the decode path.
        videoPresentFps.store(fps, std::memory_order_relaxed);
        videoRateLastOutputPts.store(GST_CLOCK_TIME_NONE, std::memory_order_relaxed);
    }

    // Gst objects are owned by the control thread. Keep the public audio
    // clock API as a value snapshot so MediaCore workers never query a
    // GstClock or touch the pipeline from another thread.
    void updateAudioClockSnapshot()
    {
        if (!options.enableAudio || !audioClockActive || pipeline == nullptr ||
            !anchorValid || !audioAnchorValid) {
            std::lock_guard<std::mutex> lock(mutex);
            audioClockSnapshot = {};
            audioClockSnapshot.sampleRate = audioSampleRate;
            return;
        }

        GstClock* clock = gst_pipeline_get_clock(GST_PIPELINE(pipeline));
        if (clock == nullptr) {
            std::lock_guard<std::mutex> lock(mutex);
            audioClockSnapshot.valid = false;
            audioClockSnapshot.sampleRate = audioSampleRate;
            return;
        }
        const auto base = gst_element_get_base_time(pipeline);
        const auto now = gst_clock_get_time(clock);
        gst_object_unref(clock);
        if (now < base || now - base < audioAnchorRunningNs) {
            std::lock_guard<std::mutex> lock(mutex);
            audioClockSnapshot.valid = false;
            audioClockSnapshot.sampleRate = audioSampleRate;
            return;
        }

        const auto rawElapsedNs = now - base - audioAnchorRunningNs;
        const auto audioDelayNs = static_cast<std::uint64_t>(appliedAudioDelayMs) *
            static_cast<std::uint64_t>(GST_MSECOND);
        // wasapisink's positive ts-offset delays audible playback. Reflect
        // that delay in the audio-master estimate instead of reporting audio
        // ahead of what the endpoint can actually have presented.
        const auto elapsedNs = rawElapsedNs > audioDelayNs
            ? rawElapsedNs - audioDelayNs
            : 0;
        const auto maxValue = std::numeric_limits<std::uint64_t>::max();
        const auto rate = audioSampleRate == 0 ? 48000U : audioSampleRate;
        const auto rate64 = static_cast<std::uint64_t>(rate);
        const auto elapsedFrames = elapsedNs > maxValue / rate64
            ? maxValue
            : (elapsedNs * rate64) / GST_SECOND;

        std::lock_guard<std::mutex> lock(mutex);
        audioClockSnapshot.valid = true;
        audioClockSnapshot.anchorValid = true;
        audioClockSnapshot.anchorCursorUs = audioAnchorSourceUs;
        audioClockSnapshot.submittedFrames = elapsedFrames;
        audioClockSnapshot.paddingFrames = 0;
        audioClockSnapshot.playedFramesEstimate = elapsedFrames;
        audioClockSnapshot.sampleRate = rate;
    }

    void sampleD3d11DeviceHealth()
    {
        // Called only by the private control thread at the same low cadence
        // as the other Gst diagnostics. Never put this device query in the
        // d3d11videosink "present" callback: that signal can be emitted
        // while the sink holds D3D11 synchronization needed for rendering.
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        {
            std::lock_guard<std::mutex> lock(mutex);
            device = diagnosticD3d11Device;
        }
        if (device == nullptr) {
            return;
        }
        const HRESULT removedReason = device->GetDeviceRemovedReason();
        if (removedReason == S_OK) {
            return;
        }
        std::ostringstream text;
        text << "0x" << std::hex << std::uppercase
             << static_cast<std::uint32_t>(removedReason);
        {
            std::lock_guard<std::mutex> lock(mutex);
            statsSnapshot.deviceRemovedReason = text.str();
        }
        markFatal("d3d11-device-removed");
    }

    void updateDecodedQueueSnapshot()
    {
        const auto sampleNow = std::chrono::steady_clock::now();
        constexpr auto kControlSampleInterval = std::chrono::milliseconds(250);
        if (lastControlDiagnosticsAt.time_since_epoch().count() != 0 &&
            sampleNow - lastControlDiagnosticsAt < kControlSampleInterval) {
            return;
        }
        lastControlDiagnosticsAt = sampleNow;
        sampleD3d11DeviceHealth();

        // All GObject/DXGI diagnostics are serialized here on the private
        // control thread. Streaming probes only retain one bounded GstBuffer
        // with try_to_lock and therefore cannot stall decode/present.
        if (videoDec != nullptr && !negotiatedVideoCapsRecorded) {
            GstPad* decodedPad = gst_element_get_static_pad(videoDec, "src");
            if (decodedPad != nullptr) {
                recordNegotiatedVideoCaps(this, decodedPad);
                gst_object_unref(decodedPad);
            }
        }
        GstBuffer* decodedDiagnostic = nullptr;
        GstBuffer* sinkDiagnostic = nullptr;
        GstBuffer* decodedAudioDiagnostic = nullptr;
        GstBuffer* sinkAudioDiagnostic = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex);
            decodedDiagnostic = diagnosticDecodedBuffer;
            diagnosticDecodedBuffer = nullptr;
            sinkDiagnostic = diagnosticSinkBuffer;
            diagnosticSinkBuffer = nullptr;
            decodedAudioDiagnostic = diagnosticAudioDecodedPcmBuffer;
            diagnosticAudioDecodedPcmBuffer = nullptr;
            sinkAudioDiagnostic = diagnosticAudioSinkPcmBuffer;
            diagnosticAudioSinkPcmBuffer = nullptr;
        }
        if (decodedDiagnostic != nullptr) {
            const bool valid = recordD3d11DeviceDiagnostics(this, decodedDiagnostic);
            gst_buffer_unref(decodedDiagnostic);
            if (!valid) {
                markFatal("d3d11-memory-or-adapter-mismatch");
            }
        }
        if (sinkDiagnostic != nullptr) {
            const bool valid = validateSinkD3d11Buffer(this, sinkDiagnostic);
            gst_buffer_unref(sinkDiagnostic);
            if (!valid) {
                markFatal("d3d11-sink-memory-or-adapter-mismatch");
            }
        }
        if (decodedAudioDiagnostic != nullptr) {
            recordAudioPcmDiagnosticBuffer(this, decodedAudioDiagnostic, false);
            gst_buffer_unref(decodedAudioDiagnostic);
        }
        if (sinkAudioDiagnostic != nullptr) {
            recordAudioPcmDiagnosticBuffer(this, sinkAudioDiagnostic, true);
            gst_buffer_unref(sinkAudioDiagnostic);
        }

        guint currentBuffers = 0;
        if (videoQueue != nullptr) {
            // Read the queue element only on the private control thread.  A
            // correlation deque also contains decoded buffers which the
            // optional render-cap probe may discard before the bounded queue,
            // so its size is not a valid decoded-queue depth.
            g_object_get(
                videoQueue, "current-level-buffers", &currentBuffers, nullptr);
        }
        std::uint64_t videoLevelBuffers = 0;
        std::uint64_t videoLevelBytes = 0;
        std::uint64_t audioLevelBuffers = 0;
        std::uint64_t audioLevelBytes = 0;
        std::uint64_t audioQueueBuffers = 0;
        std::uint64_t audioQueueBytes = 0;
        std::uint64_t audioQueueTimeNs = 0;
        if (videoSrc != nullptr && GST_IS_APP_SRC(videoSrc)) {
            videoLevelBuffers = gst_app_src_get_current_level_buffers(
                GST_APP_SRC(videoSrc));
            videoLevelBytes = gst_app_src_get_current_level_bytes(
                GST_APP_SRC(videoSrc));
        }
        if (audioSrc != nullptr && GST_IS_APP_SRC(audioSrc)) {
            audioLevelBuffers = gst_app_src_get_current_level_buffers(
                GST_APP_SRC(audioSrc));
            audioLevelBytes = gst_app_src_get_current_level_bytes(
                GST_APP_SRC(audioSrc));
        }
        if (audioQueue != nullptr) {
            guint queueBuffers = 0;
            guint queueBytes = 0;
            guint64 queueTime = 0;
            g_object_get(
                audioQueue,
                "current-level-buffers", &queueBuffers,
                "current-level-bytes", &queueBytes,
                "current-level-time", &queueTime,
                nullptr);
            audioQueueBuffers = queueBuffers;
            audioQueueBytes = queueBytes;
            audioQueueTimeNs = queueTime;
        }

        // Negotiated caps are queried only from this private control thread.
        // They answer the 48 kHz/44.1 kHz question directly while keeping
        // the decoder and sink callbacks free of GObject work.
        std::string audioInputCaps;
        std::string audioPcmCaps;
        std::uint32_t audioInputRate = 0;
        std::uint32_t audioPcmRate = 0;
        std::uint32_t audioPcmChannels = 0;
        std::string audioPcmFormat;
        std::uint32_t decodedPcmRate = 0;
        std::uint32_t decodedPcmChannels = 0;
        std::string decodedPcmFormat;
        if (audioSrc != nullptr) {
            GstPad* srcPad = gst_element_get_static_pad(audioSrc, "src");
            if (srcPad != nullptr) {
                audioInputCaps = capsText(srcPad);
                gst_object_unref(srcPad);
            }
        }
        if (audioSinkPadRef != nullptr) {
            audioPcmCaps = capsText(audioSinkPadRef);
            capsAudioRate(
                audioSinkPadRef,
                audioPcmRate,
                audioPcmChannels,
                audioPcmFormat);
        }
        if (audioDecodedPadRef != nullptr) {
            capsAudioRate(
                audioDecodedPadRef,
                decodedPcmRate,
                decodedPcmChannels,
                decodedPcmFormat);
        }
        if (audioParse != nullptr) {
            GstPad* parsePad = gst_element_get_static_pad(audioParse, "src");
            if (parsePad != nullptr) {
                std::uint32_t ignoredChannels = 0;
                std::string ignoredFormat;
                capsAudioRate(
                    parsePad, audioInputRate, ignoredChannels, ignoredFormat);
                if (audioInputCaps.empty()) {
                    audioInputCaps = capsText(parsePad);
                }
                gst_object_unref(parsePad);
            }
        }
        if (audioInputRate == 0) {
            std::lock_guard<std::mutex> activeLock(mutex);
            audioInputRate = audioSampleRate;
        }
        if (!decodedPcmFormat.empty()) {
            diagnosticAudioPcmFormat.store(
                static_cast<std::uint8_t>(
                    diagnosticPcmFormatFromCaps(decodedPcmFormat)),
                std::memory_order_relaxed);
            diagnosticAudioPcmChannels.store(
                decodedPcmChannels, std::memory_order_relaxed);
        }
        if (!audioPcmFormat.empty()) {
            diagnosticAudioSinkPcmFormat.store(
                static_cast<std::uint8_t>(
                    diagnosticPcmFormatFromCaps(audioPcmFormat)),
                std::memory_order_relaxed);
            diagnosticAudioSinkPcmChannels.store(
                audioPcmChannels, std::memory_order_relaxed);
        }
        std::string decoderFactory;
        if (audioDec != nullptr) {
            GstElementFactory* factory = gst_element_get_factory(audioDec);
            if (factory != nullptr) {
                const gchar* name = gst_plugin_feature_get_name(
                    GST_PLUGIN_FEATURE(factory));
                if (name != nullptr) {
                    decoderFactory = name;
                }
            }
        }

        // The render-cap element is identity; its counters are maintained by
        // the non-blocking pad probes rather than by GObject properties.
        const auto videoRateIn = diagnosticVideoRateIn.load(
            std::memory_order_relaxed);
        const auto videoRateOut = diagnosticVideoRateOut.load(
            std::memory_order_relaxed);
        const auto videoRateDropped = diagnosticVideoRateDropped.load(
            std::memory_order_relaxed);

        guint64 sinkRendered = 0;
        guint64 sinkDropped = 0;
        if (videoSink != nullptr && hasProperty(G_OBJECT(videoSink), "stats")) {
            GstStructure* sinkStats = nullptr;
            g_object_get(videoSink, "stats", &sinkStats, nullptr);
            if (sinkStats != nullptr) {
                gst_structure_get_uint64(sinkStats, "rendered", &sinkRendered);
                gst_structure_get_uint64(sinkStats, "dropped", &sinkDropped);
                gst_structure_free(sinkStats);
            }
        }

        // A pad probe can observe a buffer even when GstBaseSink later drops
        // it, or when the WASAPI ringbuffer has not rendered it yet.  Sample
        // the audio sink's own counters on this control thread so the
        // diagnostic overlay/log can tell those cases apart.  No GObject work
        // is performed from an audio streaming callback.
        guint64 audioSinkRendered = 0;
        guint64 audioSinkDropped = 0;
        bool audioSinkStatsValid = false;
        gboolean audioSinkSync = TRUE;
        gboolean audioSinkProvideClock = FALSE;
        gint64 audioSinkBufferTimeUs = 0;
        gint64 audioSinkLatencyTimeUs = 0;
        gboolean audioSinkMute = FALSE;
        bool audioSinkMuteValid = false;
        gdouble audioSinkVolume = 1.0;
        bool audioSinkVolumeValid = false;
        gdouble audioVolume = 1.0;
        bool audioVolumeValid = false;
        if (audioSink != nullptr) {
            if (hasProperty(G_OBJECT(audioSink), "stats")) {
                GstStructure* audioStats = nullptr;
                g_object_get(audioSink, "stats", &audioStats, nullptr);
                if (audioStats != nullptr) {
                    audioSinkStatsValid =
                        gst_structure_get_uint64(audioStats, "rendered", &audioSinkRendered) ||
                        gst_structure_get_uint64(audioStats, "dropped", &audioSinkDropped);
                    // The two fields are independent; the first expression
                    // above intentionally only tests availability. Read both
                    // again so a sink exposing one field still reports the
                    // other accurately.
                    (void)gst_structure_get_uint64(
                        audioStats, "rendered", &audioSinkRendered);
                    (void)gst_structure_get_uint64(
                        audioStats, "dropped", &audioSinkDropped);
                    gst_structure_free(audioStats);
                }
            }
            if (hasProperty(G_OBJECT(audioSink), "sync")) {
                g_object_get(audioSink, "sync", &audioSinkSync, nullptr);
            }
            if (hasProperty(G_OBJECT(audioSink), "provide-clock")) {
                g_object_get(
                    audioSink, "provide-clock", &audioSinkProvideClock, nullptr);
            }
            if (hasProperty(G_OBJECT(audioSink), "buffer-time")) {
                g_object_get(
                    audioSink, "buffer-time", &audioSinkBufferTimeUs, nullptr);
            }
            if (hasProperty(G_OBJECT(audioSink), "latency-time")) {
                g_object_get(
                    audioSink, "latency-time", &audioSinkLatencyTimeUs, nullptr);
            }
            if (hasProperty(G_OBJECT(audioSink), "mute")) {
                g_object_get(audioSink, "mute", &audioSinkMute, nullptr);
                audioSinkMuteValid = true;
            }
            if (hasProperty(G_OBJECT(audioSink), "volume")) {
                g_object_get(audioSink, "volume", &audioSinkVolume, nullptr);
                audioSinkVolumeValid = true;
            }
        }
        if (this->audioVolume != nullptr &&
            hasProperty(G_OBJECT(this->audioVolume), "volume")) {
            g_object_get(this->audioVolume, "volume", &audioVolume, nullptr);
            audioVolumeValid = true;
        }

        GstState currentState = GST_STATE_NULL;
        GstState pendingState = GST_STATE_VOID_PENDING;
        std::string pipelineState = "NULL";
        bool pipelineStateFailure = false;
        if (pipeline != nullptr) {
            const auto observed = gst_element_get_state(
                pipeline, &currentState, &pendingState, 0);
            bool hasActiveStream = false;
            bool hasMediaInput = false;
            bool canRestorePipeline = false;
            {
                std::lock_guard<std::mutex> activeLock(mutex);
                hasActiveStream = appliedVideoKey.has_value() ||
                    appliedAudioKey.has_value();
                hasMediaInput = statsSnapshot.submitted != 0 ||
                    diagnosticVideoInput.load(std::memory_order_relaxed) != 0;
                canRestorePipeline = !stopRequested && !fatal;
            }
            const bool activeMedia = hasActiveStream && hasMediaInput &&
                canRestorePipeline;
            const auto action = pipelinePlayingWatchdog.observe(
                activeMedia, currentState == GST_STATE_PLAYING, sampleNow);
            if (observed == GST_STATE_CHANGE_FAILURE ||
                action == PipelinePlayingAction::FailSession) {
                pipelineStateFailure = true;
            } else if (action == PipelinePlayingAction::RequestPlaying) {
                // This is deliberately fire-and-observe: diagnostics and
                // state recovery must never sleep the appsrc control thread.
                pipelineStateFailure = gst_element_set_state(
                    pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE;
                if (!pipelineStateFailure) {
                    gst_element_get_state(
                        pipeline, &currentState, &pendingState, 0);
                }
            }
            pipelineState = stateName(currentState);
            if (pendingState != GST_STATE_VOID_PENDING &&
                pendingState != currentState) {
                pipelineState.append("->").append(stateName(pendingState));
            }
        }
        if (pipelineStateFailure) {
            markFatal("pipeline-stuck-paused");
            return;
        }
        const auto runningTime = currentPipelineRunningTime();
        diagnosticPipelineRunningTimeNs.store(
            runningTime.value_or(0), std::memory_order_relaxed);

        std::lock_guard<std::mutex> lock(mutex);
        statsSnapshot.decodedQueueDepth = currentBuffers;
        statsSnapshot.videoAppsrcLevelBuffers = videoLevelBuffers;
        statsSnapshot.videoAppsrcLevelBytes = videoLevelBytes;
        statsSnapshot.audioAppsrcLevelBuffers = audioLevelBuffers;
        statsSnapshot.audioAppsrcLevelBytes = audioLevelBytes;
        statsSnapshot.audioQueueLevelBuffers = audioQueueBuffers;
        statsSnapshot.audioQueueLevelBytes = audioQueueBytes;
        statsSnapshot.audioQueueLevelTimeNs = audioQueueTimeNs;
        if (!audioInputCaps.empty()) {
            statsSnapshot.audioCaps = std::move(audioInputCaps);
        }
        if (!audioPcmCaps.empty()) {
            statsSnapshot.audioPcmCaps = std::move(audioPcmCaps);
        }
        if (!decoderFactory.empty()) {
            statsSnapshot.audioDecoderFactory = std::move(decoderFactory);
        }
        statsSnapshot.audioInputSampleRate = audioInputRate;
        statsSnapshot.audioPcmSampleRate = audioPcmRate;
        statsSnapshot.audioPcmChannels = audioPcmChannels;
        statsSnapshot.audioPcmFormat = std::move(audioPcmFormat);
        statsSnapshot.videoRateIn = videoRateIn;
        statsSnapshot.videoRateOut = videoRateOut;
        statsSnapshot.videoRateDropped = videoRateDropped;
        statsSnapshot.videoSinkRendered = sinkRendered;
        statsSnapshot.videoSinkDropped = sinkDropped;
        statsSnapshot.audioSinkRendered = audioSinkRendered;
        statsSnapshot.audioSinkDropped = audioSinkDropped;
        statsSnapshot.audioSinkStatsValid = audioSinkStatsValid;
        statsSnapshot.audioSinkSync = audioSinkSync != FALSE;
        statsSnapshot.audioSinkProvideClock = audioSinkProvideClock != FALSE;
        statsSnapshot.audioSinkBufferTimeUs = audioSinkBufferTimeUs;
        statsSnapshot.audioSinkLatencyTimeUs = audioSinkLatencyTimeUs;
        statsSnapshot.audioSinkMuteValid = audioSinkMuteValid;
        statsSnapshot.audioSinkMute = audioSinkMute != FALSE;
        statsSnapshot.audioSinkVolumeValid = audioSinkVolumeValid;
        statsSnapshot.audioSinkVolume = audioSinkVolume;
        if (audioVolumeValid) {
            statsSnapshot.audioVolume = audioVolume;
            statsSnapshot.audioMuted = audioVolume <= 0.000001;
        }
        statsSnapshot.pendingTimestampDepth = pendingTimestamps.size();
        statsSnapshot.presentReadyDepth = presentReady.size();
        statsSnapshot.pipelineState = std::move(pipelineState);
    }

    void logDiagnosticsIfDue()
    {
        if (!options.mediaDiagnostics) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        constexpr auto kLogInterval = std::chrono::seconds(5);
        if (lastDiagnosticLogAt.time_since_epoch().count() != 0 &&
            now - lastDiagnosticLogAt < kLogInterval) {
            return;
        }
        lastDiagnosticLogAt = now;
        const auto snapshot = stats();
        std::ostringstream line;
        line << std::fixed << std::setprecision(2)
             << "HID Gst video pipeline window inputFps=" << snapshot.inputFps
             << " submitFps=" << snapshot.submitFps
             << " decodeFps=" << snapshot.decodeFps
             << " sinkFps=" << snapshot.sinkFps
             << " presentSignalFps=" << snapshot.presentFps
             << " correlatedPresentFps=" << snapshot.correlatedPresentFps
             << " submitted/input=" << snapshot.videoSubmitted << "/"
             << snapshot.videoInput
             << " decoded/sink=" << snapshot.videoDecoded << "/"
             << snapshot.videoSink
             << " presentSignal/correlated=" << snapshot.videoPresented << "/"
             << snapshot.videoCorrelatedPresented
             << " renderCap(in/out/drop)=" << snapshot.videoRateIn << "/"
             << snapshot.videoRateOut << "/" << snapshot.videoRateDropped
             << " idr(input/submitted/decoded/sink/presented)="
             << snapshot.videoInputKeyframes << "/"
             << snapshot.videoSubmittedKeyframes << "/"
             << snapshot.videoDecodedKeyframes << "/"
             << snapshot.videoSinkKeyframes << "/"
             << snapshot.videoPresentedKeyframes
             << " renderCapIdr(in/out/drop)="
             << snapshot.videoRateKeyframeIn << "/"
             << snapshot.videoRateKeyframeOut << "/"
             << snapshot.videoRateKeyframeDropped
             << " tsClamp=" << snapshot.videoTimestampClamps
             << " unsafeDiscont=" << snapshot.videoUnsafeDiscontinuities
              << " sink(rendered/dropped)=" << snapshot.videoSinkRendered << "/"
              << snapshot.videoSinkDropped
              << " cmdVideo(enq/pop/defer/reorder)="
              << diagnosticVideoQueueEnqueued.load(std::memory_order_relaxed)
              << "/" << diagnosticVideoQueuePopped.load(std::memory_order_relaxed)
              << "/" << diagnosticVideoQueueDeferred.load(std::memory_order_relaxed)
              << "/" << diagnosticVideoQueueReordered.load(std::memory_order_relaxed)
              << " cmdVideoLast(enq/pop/defer seq)="
              << diagnosticVideoQueueLastEnqueueSeq.load(std::memory_order_relaxed)
              << "/" << diagnosticVideoQueueLastPopSeq.load(std::memory_order_relaxed)
              << "/" << diagnosticVideoQueueLastDeferSeq.load(std::memory_order_relaxed)
              << " cursor="
              << diagnosticVideoQueueLastEnqueueCursor.load(std::memory_order_relaxed)
              << "/" << diagnosticVideoQueueLastPopCursor.load(std::memory_order_relaxed)
              << "/" << diagnosticVideoQueueLastDeferCursor.load(std::memory_order_relaxed)
              << " appsrc(V/A buffers)=" << snapshot.videoAppsrcLevelBuffers << "/"
             << snapshot.audioAppsrcLevelBuffers
             << " pending/presentReady=" << snapshot.pendingTimestampDepth << "/"
             << snapshot.presentReadyDepth
             << " backpressure=" << snapshot.appsrcBackpressure
              << " correlationDrop=" << snapshot.videoCorrelationDropped
              << " srcTsUs=" << snapshot.lastVideoSourceTimestampUs
              << " ptsNs=" << snapshot.lastVideoPtsNs
              << " runNs=" << snapshot.pipelineRunningTimeNs
              << " ptsAheadMs=" << (snapshot.videoPtsAheadNs / 1000000.0)
             << " sinkPtsAheadMs=" << (snapshot.sinkPtsAheadNs / 1000000.0)
             << " audio(input/submitted/decoded/sink)="
             << snapshot.audioInput << "/" << snapshot.audioSubmitted << "/"
             << snapshot.audioDecoded << "/" << snapshot.audioSink
              << " audioPcm(sampled/bytes/frames/nonzero/zero/maxMilli/rmsMilli/peakMilli)="
              << snapshot.audioPcmBuffers << "/" << snapshot.audioPcmBytes << "/"
              << snapshot.audioPcmFrames << "/" << snapshot.audioPcmNonZeroBuffers
              << "/" << snapshot.audioPcmZeroBuffers << "/"
              << snapshot.audioPcmMaxAbsMilli << "/"
              << snapshot.audioPcmRmsMilli << "/"
              << snapshot.audioPcmPeakMilli
              << " audioFps(in/submit/decode/sink)=" << snapshot.audioInputFps << "/"
              << snapshot.audioSubmitFps << "/" << snapshot.audioDecodeFps << "/"
              << snapshot.audioSinkFps
              << " audioRate(input/pcm/ch/format)="
              << snapshot.audioInputSampleRate << "/"
              << snapshot.audioPcmSampleRate << "/"
              << snapshot.audioPcmChannels << "/"
              << (snapshot.audioPcmFormat.empty()
                    ? "<unknown>" : snapshot.audioPcmFormat)
              << " audioQueue(appsrc/decoded/timeMs)="
              << snapshot.audioAppsrcLevelBuffers << "/"
              << snapshot.audioQueueLevelBuffers << "/"
              << (snapshot.audioQueueLevelTimeNs / 1000000ULL)
              << " audioGapMs(last in/submit/decode/sink)="
              << (snapshot.audioInputLastGapUs / 1000.0) << "/"
              << (snapshot.audioSubmitLastGapUs / 1000.0) << "/"
              << (snapshot.audioDecodeLastGapUs / 1000.0) << "/"
              << (snapshot.audioSinkLastGapUs / 1000.0)
              << " audioGapMs(max in/submit/decode/sink)="
              << (snapshot.audioInputMaxGapUs / 1000.0) << "/"
              << (snapshot.audioSubmitMaxGapUs / 1000.0) << "/"
              << (snapshot.audioDecodeMaxGapUs / 1000.0) << "/"
              << (snapshot.audioSinkMaxGapUs / 1000.0)
              << " audioDecoder=" << (snapshot.audioDecoderFactory.empty()
                    ? "<unknown>" : snapshot.audioDecoderFactory)
              << " audioSink(factory/rendered/dropped/valid)="
              << snapshot.audioSinkFactory << "/"
              << snapshot.audioSinkRendered << "/" << snapshot.audioSinkDropped << "/"
              << (snapshot.audioSinkStatsValid ? 1 : 0)
              << " device=" << (snapshot.audioSinkDevice.empty()
                  ? "<role-default>" : snapshot.audioSinkDevice)
              << " deviceName=" << (snapshot.audioSinkDeviceName.empty()
                  ? "<unknown>" : snapshot.audioSinkDeviceName)
              << " sinkPcm(sampled/nonzero/zero/maxMilli/rmsMilli/peakMilli)="
              << snapshot.audioSinkPcmSampledBuffers << "/"
              << snapshot.audioSinkPcmNonZeroBuffers << "/"
              << snapshot.audioSinkPcmZeroBuffers << "/"
              << snapshot.audioSinkPcmMaxAbsMilli << "/"
              << snapshot.audioSinkPcmRmsMilli << "/"
              << snapshot.audioSinkPcmPeakMilli
              << " timeline(gap/reanchor)="
              << snapshot.audioDeviceTimestampJumps << "/"
              << snapshot.audioTimelineReanchors
              << " mute/volume=" << (snapshot.audioMuted ? 1 : 0) << "/"
              << snapshot.audioVolume
              << " ptsLagMs="
              << ((snapshot.lastAudioSinkPtsNs != 0 &&
                   snapshot.pipelineRunningTimeNs >= snapshot.lastAudioSinkPtsNs)
                      ? static_cast<double>(snapshot.pipelineRunningTimeNs -
                                            snapshot.lastAudioSinkPtsNs) /
                            1000000.0
                      : 0.0)
              << " audioBackpressure=" << snapshot.audioBackpressure
             << " stageMs=" << snapshot.sourceToSubmitMs << "/"
              << snapshot.submitToDecodeMs << "/" << snapshot.decodeToPresentMs
              << " state=" << snapshot.pipelineState;
        log(line.str());
    }

    std::optional<GstClockTime> currentPipelineRunningTime() const
    {
        if (pipeline == nullptr) {
            return std::nullopt;
        }
        GstClock* clock = gst_pipeline_get_clock(GST_PIPELINE(pipeline));
        if (clock == nullptr) {
            return std::nullopt;
        }
        const auto base = gst_element_get_base_time(pipeline);
        const auto now = gst_clock_get_time(clock);
        gst_object_unref(clock);
        if (base == GST_CLOCK_TIME_NONE || now < base) {
            return std::nullopt;
        }
        return now - base;
    }

    bool reanchorDiscontinuousSourceTimeline(
        EncodedMediaKind kind,
        const EncodedMediaChunk& chunk,
        bool safeVideoIdr)
    {
        if (!hasFlag(chunk.flags, EncodedMediaChunkFlag::Discontinuity)) {
            return false;
        }
        // Audio discontinuities are branch-local ingress boundaries (for
        // example, a bounded audio queue drop).  They must not move the
        // shared source->running-time anchor or reset the video PTS ordering
        // cursor: doing so makes a healthy video branch appear to jump
        // backwards whenever AAC backpressure causes a local reset.  The
        // audio branch is flushed/marked DISCONT by applyAudioReset and the
        // next audio packet is mapped on the existing device clock.
        if (kind == EncodedMediaKind::Audio) {
            return false;
        }
        if (kind == EncodedMediaKind::Video && !safeVideoIdr) {
            // A transport DISCONT can be attached to the first retained P
            // frame after local loss. Flushing there destroys the decoder's
            // reference chain and is a common source of green/garbled output.
            // MediaCore carries recovery DISCONT to a complete, configured
            // type-5 AU; keep that fence here as a second backend-side guard.
            diagnosticVideoUnsafeDiscontinuities.fetch_add(
                1, std::memory_order_relaxed);
            return false;
        }

        const auto runningTime = currentPipelineRunningTime();
        SourceTimelineMappingSnapshot mapping;
        mapping.anchorValid = anchorValid;
        mapping.sourceAnchorUs = sourceAnchorUs;
        mapping.gstAnchorRunningNs = gstAnchorRunningNs;
        mapping.pipelineRunningTimeValid = runningTime.has_value();
        mapping.pipelineRunningTimeNs = runningTime.value_or(0);
        if (!sourceTimelineDiscontinuityNeedsReanchor(
                mapping, sourceTimestampUs(chunk))) {
            return false;
        }

        bool audioBranchAlreadyReset = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            anchorValid = false;
            anchorResetPending = false;
            sourceAnchorUs = 0;
            gstAnchorRunningNs = 0;

            // A changed shared mapping invalidates MediaCore's view of the
            // Gst audio clock even when video detected the jump first.  The
            // next successfully submitted audio packet republishes a snapshot
            // against the new anchor.
            audioClockActive = false;
            audioClockSnapshot = {};
            audioClockSnapshot.sampleRate = audioSampleRate;
            audioAnchorValid = false;
            audioAnchorSourceUs = 0;
            audioAnchorRunningNs = 0;
            resetAudioPtsTimeline();

            // These queues correlate encoded input with asynchronous decode /
            // present callbacks by PTS.  A shared re-anchor makes every old
            // correlation unsafe, including when audio detected the jump
            // first.  Clearing the bookkeeping does not flush the Gst video
            // branch or disturb its H.264 reference state; late old callbacks
            // simply have no matching NearCast event metadata.
            const auto invalidatedCorrelationCount =
                pendingTimestamps.size() + presentReady.size();
            diagnosticVideoCorrelationDropped.fetch_add(
                invalidatedCorrelationCount, std::memory_order_relaxed);
            pendingTimestamps.clear();
            presentReady.clear();
            lastVideoSourceTimestampUs = 0;
            lastVideoDurationNs = 0;
            lastVideoTimestampValid = false;
            lastVideoPtsForOrdering = GST_CLOCK_TIME_NONE;
            lastVideoPtsOrderingValid = false;

            if (kind == EncodedMediaKind::Video) {
                // AAC frames are independently decodable.  Do not flush its
                // branch, but make its first buffer on the new shared mapping
                // explicit to the parser and sink.
                audioDiscontinuityPending = true;
            } else {
                // MediaCore normally queues ResetAudio immediately before an
                // explicit audio discontinuity. Avoid sending the same branch
                // a redundant second flush while still supporting direct
                // backend callers which submit DISCONT on their own.
                audioBranchAlreadyReset = audioDiscontinuityPending;
                audioDiscontinuityPending = true;
            }
        }

        // Flush only the branch whose explicit source discontinuity proved
        // the old mapping invalid.  In particular, an audio-first clock reset
        // must not discard H.264 reference state before MediaCore supplies a
        // safe video IDR.
        if (kind == EncodedMediaKind::Video) {
            flushVideoBranch();
        } else if (!audioBranchAlreadyReset) {
            flushAudioBranch();
        }
        return true;
    }

    // The device timestamp is the authoritative A/V sampling clock, but an
    // AAC transport packet is not guaranteed to arrive at exactly one AAC
    // frame period.  In particular, HID reports can be coalesced and then
    // delivered in a burst. Feeding those short-term arrival/cursor jitters
    // directly to a clocked WASAPI sink makes it repeatedly wait for future
    // PTS values or play overlapping buffers. Keep one continuous sample
    // timeline for playback and use the mapped device timestamp as a slowly
    // tracked phase reference. All state here is owned by the private Gst
    // control thread; no streaming callback touches it.
    void resetAudioPtsTimeline()
    {
        audioPtsTimeline.reset();
        lastAudioPtsClockSampleAt = {};
        diagnosticAudioLastPtsForOrdering.store(
            GST_CLOCK_TIME_NONE, std::memory_order_relaxed);
        diagnosticAudioLastSourceTimestampForOrdering.store(
            0, std::memory_order_relaxed);
        diagnosticAudioLastSourceTimestampValid.store(
            false, std::memory_order_relaxed);
        diagnosticAudioLastDevicePtsNs.store(0, std::memory_order_relaxed);
        diagnosticAudioDevicePhaseErrorNs.store(0, std::memory_order_relaxed);
    }

    AudioPtsTimelineStep audioPtsFor(
        GstClockTime mappedDevicePts,
        std::uint64_t samples,
        bool branchReset)
    {
        // Normally the sample-count timeline needs no clock query.  Take one
        // only at a branch start or when the device cursor itself jumps: in
        // the latter case it lets AudioPtsTimeline move a stale/future packet
        // back to a bounded live playout point without putting any wait in a
        // streaming callback or in the video path.
        std::optional<GstClockTime> running;
        const auto now = std::chrono::steady_clock::now();
        const bool periodicClockSample =
            lastAudioPtsClockSampleAt.time_since_epoch().count() == 0 ||
            now - lastAudioPtsClockSampleAt >= std::chrono::milliseconds(100);
        if (branchReset || !audioPtsTimeline.valid() || periodicClockSample) {
            running = currentPipelineRunningTime();
            if (running.has_value()) {
                lastAudioPtsClockSampleAt = now;
            }
        }
        const auto step = audioPtsTimeline.push(
            mappedDevicePts,
            samples,
            audioSampleRate,
            branchReset,
            running.has_value() ? *running : AudioPtsTimeline::kNoTimestamp);
        diagnosticAudioLastDevicePtsNs.store(
            mappedDevicePts == GST_CLOCK_TIME_NONE ? 0 : mappedDevicePts,
            std::memory_order_relaxed);
        diagnosticAudioDevicePhaseErrorNs.store(
            step.devicePhaseErrorNs, std::memory_order_relaxed);
        if (step.largePhaseError) {
            diagnosticAudioDeviceTimestampJumps.fetch_add(
                1, std::memory_order_relaxed);
        }
        if (step.playoutReanchored) {
            diagnosticAudioTimelineReanchors.fetch_add(
                1, std::memory_order_relaxed);
        }
        return step;
    }

    GstClockTime ptsFor(const EncodedMediaChunk& chunk, bool videoOrdering)
    {
        const auto timestamp = sourceTimestampUs(chunk);
        if (!anchorValid) {
            // PTS is pipeline running-time, never the process-wide monotonic
            // clock returned by gst_util_get_timestamp().  A pipeline can
            // transiently have no selected clock while entering PLAYING; in
            // that case anchor near running-time zero and let subsequent
            // buffers keep the same source-clock mapping.
            const auto running = currentPipelineRunningTime().value_or(0);
            sourceAnchorUs = timestamp;
            gstAnchorRunningNs = running + kGstreamerPlayoutLeadNs;
            anchorValid = true;
            if (options.mediaDiagnostics) {
                std::ostringstream anchorLog;
                anchorLog << "HID Gst source anchor sourceUs=" << timestamp
                          << " runningNs=" << running
                          << " anchorRunningNs=" << gstAnchorRunningNs;
                log(anchorLog.str());
            }
        }
        auto mapped = static_cast<GstClockTime>(sourceTimestampToRunningTimeNs(
            sourceAnchorUs,
            gstAnchorRunningNs,
            timestamp,
            GST_CLOCK_TIME_NONE - 1));
        if (videoOrdering) {
            // The render-cap probe requires strictly ordered PTS for its
            // interval calculation. Device timestamps can repeat or briefly
            // arrive out of order during a HID burst.  Keep the local PTS
            // monotonic, but advance it by only one nanosecond on a backward
            // sample.  Advancing by a whole frame duration here is tempting,
            // but it manufactures future PTS every time the source clock
            // jitters backwards; after a few such samples the sink waits
            // seconds ahead of the pipeline and the encoded appsrc stalls.
            if (lastVideoPtsOrderingValid &&
                mapped <= lastVideoPtsForOrdering) {
                constexpr GstClockTime step = 1;
                constexpr GstClockTime maxValid = GST_CLOCK_TIME_NONE - 1;
                mapped = lastVideoPtsForOrdering > maxValid - step
                    ? maxValid
                    : lastVideoPtsForOrdering + step;
                diagnosticVideoTimestampClamps.fetch_add(
                    1, std::memory_order_relaxed);
                if (options.mediaDiagnostics) {
                    const auto clampCount = diagnosticVideoTimestampClamps.load(
                        std::memory_order_relaxed);
                    if (clampCount <= 5) {
                        std::ostringstream clampLog;
                        clampLog << "HID Gst source PTS clamp count=" << clampCount
                                 << " sourceUs=" << timestamp
                                 << " anchorUs=" << sourceAnchorUs
                                 << " mappedNs=" << mapped
                                 << " previousNs=" << lastVideoPtsForOrdering
                                 << " durationNs=" << step;
                        log(clampLog.str());
                    }
                }
            }
            lastVideoPtsForOrdering = mapped;
            lastVideoPtsOrderingValid = true;
        }
        return mapped;
    }

    GstClockTime videoDurationFor(const EncodedMediaChunk& chunk)
    {
        const auto configuredRate = sourceVideoFrameRate;
        const auto fallbackRate = configuredRate == 0 ? 25ULL :
            static_cast<std::uint64_t>(configuredRate);
        const auto defaultDurationNs = GST_SECOND / std::max<std::uint64_t>(1, fallbackRate);
        constexpr std::uint64_t kMinFrameDeltaUs = 1000ULL;
        constexpr std::uint64_t kMaxFrameDeltaUs = 1000000ULL;
        const auto timestamp = sourceTimestampUs(chunk);
        std::uint64_t durationNs = defaultDurationNs;
        const bool discontinuity = hasFlag(
            chunk.flags, EncodedMediaChunkFlag::Discontinuity);
        if (!discontinuity && lastVideoTimestampValid &&
            timestamp > lastVideoSourceTimestampUs) {
            const auto deltaUs = timestamp - lastVideoSourceTimestampUs;
            if (deltaUs >= kMinFrameDeltaUs && deltaUs <= kMaxFrameDeltaUs) {
                durationNs = deltaUs * 1000ULL;
            }
        }
        lastVideoSourceTimestampUs = timestamp;
        lastVideoDurationNs = durationNs;
        lastVideoTimestampValid = true;
        return static_cast<GstClockTime>(durationNs);
    }

    void rememberSafeIdrPts(GstClockTime pts)
    {
        if (pts == GST_CLOCK_TIME_NONE) {
            return;
        }
        const auto slot = safeIdrPtsWrite.fetch_add(
            1, std::memory_order_relaxed) % safeIdrPtsRing.size();
        safeIdrPtsRing[slot].store(pts, std::memory_order_relaxed);
    }

    void clearSafeIdrPts()
    {
        safeIdrPtsWrite.store(0, std::memory_order_relaxed);
        videoRateLastOutputPts.store(GST_CLOCK_TIME_NONE, std::memory_order_relaxed);
        for (auto& safePts : safeIdrPtsRing) {
            safePts.store(GST_CLOCK_TIME_NONE, std::memory_order_relaxed);
        }
    }

    bool safeIdrPtsWasSubmitted(GstClockTime pts) const
    {
        if (pts == GST_CLOCK_TIME_NONE) {
            return false;
        }
        for (const auto& safePts : safeIdrPtsRing) {
            if (safePts.load(std::memory_order_relaxed) == pts) {
                return true;
            }
        }
        return false;
    }

    static RenderFrameClass classifyRawBuffer(Impl* self, GstBuffer* buffer)
    {
        if (self == nullptr || buffer == nullptr) {
            return RenderFrameClass::Unknown;
        }
        const auto pts = GST_BUFFER_PTS(buffer);
        // This lock-free fast path is populated before the corresponding
        // encoded AU is handed to appsrc.  A false negative is harmless (the
        // caller passes Unknown); a false positive would require a duplicate
        // device PTS, which ptsFor() has already corrected.
        if (self->safeIdrPtsWasSubmitted(pts)) {
            return RenderFrameClass::SafeIdr;
        }

        // Correlation is useful for classifying ordinary P frames, but it is
        // strictly best-effort on the streaming thread.  Never wait for the
        // control/status mutex: contention makes the frame Unknown and hence
        // pass-through rather than risking an IDR drop.
        if (pts != GST_CLOCK_TIME_NONE) {
            std::unique_lock<std::mutex> lock(self->mutex, std::try_to_lock);
            if (lock.owns_lock()) {
                const auto found = std::find_if(
                    self->pendingTimestamps.begin(), self->pendingTimestamps.end(),
                    [pts](const PendingTimestamp& item) { return item.pts == pts; });
                if (found != self->pendingTimestamps.end()) {
                    return found->safeIdr
                        ? RenderFrameClass::SafeIdr
                        : RenderFrameClass::NonIdr;
                }
            }
        }
        return RenderFrameClass::Unknown;
    }

    bool appSrcWouldBlock(GstElement* source, std::size_t incomingBytes) const
    {
        if (source == nullptr || !GST_IS_APP_SRC(source)) {
            return false;
        }
        const auto capacity = source == audioSrc
            ? kAudioAppSrcMaxBytes
            : kVideoAppSrcMaxBytes;
        const auto bufferCapacity = source == audioSrc
            ? kAudioAppSrcMaxBuffers
            : kVideoAppSrcMaxBuffers;
        const auto current = static_cast<std::uint64_t>(
            gst_app_src_get_current_level_bytes(GST_APP_SRC(source)));
        const auto currentBuffers = static_cast<std::uint64_t>(
            gst_app_src_get_current_level_buffers(GST_APP_SRC(source)));
        const auto incoming = static_cast<std::uint64_t>(incomingBytes);
        // max-bytes only blocks push-buffer when block=TRUE.  HID keeps
        // block=FALSE so teardown cannot deadlock; enforce the same bound
        // explicitly before pushing. Permit one oversized AU only when the
        // appsrc is empty so malformed/legacy input cannot livelock forever;
        // the outer command queue still caps that AU at kMaxCommandBytes.
        return currentBuffers >= bufferCapacity ||
            (current != 0 &&
             (current >= capacity || incoming > capacity - current));
    }

    bool processSubmit(Command& command)
    {
        bool updateAudioClock = false;
        GstElement* source = command.mediaKind == EncodedMediaKind::Video ? videoSrc : audioSrc;
        if (source == nullptr || command.chunk.data.empty()) {
            std::lock_guard<std::mutex> lock(mutex);
            ++statsSnapshot.dropped;
            return true;
        }
        {
            // The public ingress fence rejects a stale generation before it
            // reaches this thread, but a Submit may already have been popped
            // when a replacement Open/Close is published.  Do not let that
            // in-flight command enter the new generation's appsrc.  A
            // missing applied key is retained for compatibility with the
            // Open-before-first-payload ordering used by legacy callers.
            std::lock_guard<std::mutex> lock(mutex);
            const auto& applied = command.mediaKind == EncodedMediaKind::Video
                ? appliedVideoKey
                : appliedAudioKey;
            if (applied.has_value() && !sameKey(*applied, command.chunk.key)) {
                ++statsSnapshot.dropped;
                return true;
            }
            if (stopRequested || fatal) {
                return true;
            }
        }
        if (appSrcWouldBlock(source, command.chunk.data.size())) {
#if NEARCAST_ENABLE_HID_GSTREAMER
            if (command.mediaKind == EncodedMediaKind::Audio) {
                diagnosticAudioBackpressure.fetch_add(1, std::memory_order_relaxed);
            }
#endif
            return false;
        }
        if (command.mediaKind == EncodedMediaKind::Video &&
            h264AccessUnitContainsBSlice(command.chunk.data)) {
            // This opt-in backend assigns DTS=PTS and promises no reorder
            // queue in its first release.  The current fixed Axent contract
            // has no reorderDepth field, so a detected B slice is a clean
            // session-fatal compatibility result; NearCast rebuilds the next
            // session on MF instead of presenting frames out of order.
            markFatal("h264-b-frames-unsupported", &command.chunk);
            return true;
        }
        // DISCONT alone may describe a local ingress drop while the device
        // sampling clock remains continuous.  Only reset an invalid mapping,
        // and do so before ptsFor() assigns this buffer its new running-time.
        // MediaCore marks only a complete, configured type-5 AU as KeyFrame;
        // retain that fence here so a stray P-frame DISCONT cannot flush the
        // hardware decoder's reference chain.  The NAL inspection remains
        // authoritative: a missing advisory transport bit must not make a
        // real IDR disposable.
        bool videoContainsIdr = false;
        bool safeVideoIdr = command.mediaKind != EncodedMediaKind::Video;
        if (command.mediaKind == EncodedMediaKind::Video) {
            const bool completeAccessUnit = hasFlag(
                command.chunk.flags, EncodedMediaChunkFlag::EndOfFrame);
            videoSpsSeen = videoSpsSeen ||
                h264AccessUnitContainsSps(command.chunk.data);
            videoPpsSeen = videoPpsSeen ||
                h264AccessUnitContainsPps(command.chunk.data);
            videoContainsIdr = h264AccessUnitContainsIdr(command.chunk.data);
            safeVideoIdr = completeAccessUnit && videoContainsIdr &&
                videoSpsSeen && videoPpsSeen;
        }
        reanchorDiscontinuousSourceTimeline(
            command.mediaKind, command.chunk, safeVideoIdr);
        // Only an explicit branch lifecycle/reset command starts a new
        // sink-facing audio segment. MediaCore's ordinary packet
        // Discontinuity annotation remains an observation and must not make
        // the clocked sink re-preroll on every HID burst.
        const bool audioBranchReset = command.mediaKind == EncodedMediaKind::Audio &&
            audioDiscontinuityPending;
        GstBuffer* buffer = gst_buffer_new_allocate(nullptr, command.chunk.data.size(), nullptr);
        if (buffer == nullptr) {
            markFatal("buffer-alloc-failed", &command.chunk);
            return true;
        }
        gst_buffer_fill(buffer, 0, command.chunk.data.data(), command.chunk.data.size());
        const auto mappedDevicePts = ptsFor(
            command.chunk, command.mediaKind == EncodedMediaKind::Video);
        GstClockTime pts = mappedDevicePts;
        if (command.mediaKind == EncodedMediaKind::Video && safeVideoIdr) {
            // Publish the random-access PTS before pushing into appsrc.  The
            // hardware decoder may run synchronously far enough to invoke the
            // raw-surface probe before gst_app_src_push_buffer() returns.
            rememberSafeIdrPts(pts);
        }
        GST_BUFFER_PTS(buffer) = pts;
        GST_BUFFER_DTS(buffer) = pts;
        if (command.mediaKind == EncodedMediaKind::Audio) {
            const auto samples = audioTransportFormat == "adts"
                ? adtsSamplesInChunk(command.chunk.data)
                : kAacSamplesPerRawBlock;
            const auto audioTimelineStep = audioPtsFor(
                mappedDevicePts, samples, audioBranchReset);
            const auto continuousDuration = static_cast<GstClockTime>(
                audioTimelineStep.durationNs);
            // Keep the original device-clock mapping available for
            // diagnostics/A-V observation, but feed the sink a continuous
            // sample-duration timeline. This prevents 1--2ms cursor jitter
            // from becoming audible gaps/overlaps.
            pts = static_cast<GstClockTime>(audioTimelineStep.ptsNs);
            GST_BUFFER_PTS(buffer) = pts;
            GST_BUFFER_DTS(buffer) = pts;
            if (audioTransportFormat == "adts") {
                GST_BUFFER_DURATION(buffer) = continuousDuration;
            } else {
                // LOAS duration cannot be inferred with the ADTS header
                // parser. The fixed NearCast AAC contract is one 1024-sample
                // raw block per packet, so retain the same continuous
                // duration; the device-mapped PTS is retained separately for
                // phase diagnostics.
                GST_BUFFER_DURATION(buffer) = continuousDuration;
            }
            const auto duration = GST_BUFFER_DURATION(buffer);
            const auto previousPts = diagnosticAudioLastPtsForOrdering.exchange(
                pts, std::memory_order_acq_rel);
            if (previousPts != GST_CLOCK_TIME_NONE) {
                if (pts <= previousPts) {
                    diagnosticAudioPtsBackward.fetch_add(1, std::memory_order_relaxed);
                    diagnosticAudioLastPtsDeltaNs.store(0, std::memory_order_relaxed);
                } else {
                    const auto delta = pts - previousPts;
                    diagnosticAudioLastPtsDeltaNs.store(
                        delta, std::memory_order_relaxed);
                    if (duration != GST_CLOCK_TIME_NONE &&
                        (delta > duration * 3ULL / 2ULL ||
                         delta < std::max<GstClockTime>(1, duration / 2ULL))) {
                        diagnosticAudioPtsDiscontinuities.fetch_add(
                            1, std::memory_order_relaxed);
                    }
                }
            }
            diagnosticAudioLastSourceTimestampUs.store(
                sourceTimestampUs(command.chunk), std::memory_order_relaxed);
            diagnosticAudioLastDevicePtsNs.store(
                mappedDevicePts == GST_CLOCK_TIME_NONE ? 0 : mappedDevicePts,
                std::memory_order_relaxed);
            diagnosticAudioLastPtsNs.store(pts, std::memory_order_relaxed);
            diagnosticAudioLastDurationNs.store(
                duration == GST_CLOCK_TIME_NONE ? 0 : duration,
                std::memory_order_relaxed);
            // The packet flag may describe a MediaCore ingress observation
            // that intentionally does not reset the Gst audio branch. Count
            // it as a PTS discontinuity only when this packet is actually
            // starting the explicit branch segment above.
            if (audioBranchReset && hasFlag(
                    command.chunk.flags,
                    EncodedMediaChunkFlag::Discontinuity)) {
                diagnosticAudioPtsDiscontinuities.fetch_add(
                    1, std::memory_order_relaxed);
            }
        } else {
            // Render FPS is a downstream drop cap. It must not rewrite the
            // encoded timing; derive duration from the device's monotonic
            // timestamp_us sequence and use the descriptor frame rate only
            // for the first/invalid delta (with the legacy 25fps fallback
            // when the peer did not publish a rate).
            GST_BUFFER_DURATION(buffer) = videoDurationFor(command.chunk);
            if (!videoContainsIdr) {
                GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT);
            }
            diagnosticLastVideoSourceTimestampUs.store(
                sourceTimestampUs(command.chunk), std::memory_order_relaxed);
            diagnosticLastVideoPtsNs.store(pts, std::memory_order_relaxed);
            diagnosticLastVideoDurationNs.store(
                GST_BUFFER_DURATION(buffer) == GST_CLOCK_TIME_NONE
                    ? 0 : GST_BUFFER_DURATION(buffer),
                std::memory_order_relaxed);
        }
        const bool videoDiscontinuity = command.mediaKind == EncodedMediaKind::Video &&
            hasFlag(command.chunk.flags, EncodedMediaChunkFlag::Discontinuity) &&
            safeVideoIdr;
        // Audio timestamps are sampled from the device clock and remain the
        // authoritative phase reference for the AAC branch.  The sink-facing
        // PTS is a continuous sample timeline. MediaCore may annotate a
        // packet with Discontinuity when its local ingress/timeline checker
        // observes a sequence or cursor gap.  That is an accounting boundary,
        // not an audio-device failure: turning every such annotation into a
        // Gst DISCONT event makes aacparse/decoder re-preroll and can feed
        // back into appsrc backpressure, starving the independent video
        // branch.  Only an explicit branch lifecycle/recovery command sets
        // audioDiscontinuityPending and is allowed to start a new Gst
        // segment.  The encoded packet flag is intentionally retained for
        // MediaCore/MF diagnostics and is not discarded from the DTO.
        if (videoDiscontinuity ||
            (command.mediaKind == EncodedMediaKind::Audio &&
             audioDiscontinuityPending)) {
            GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DISCONT);
            if (command.mediaKind == EncodedMediaKind::Audio) {
                audioDiscontinuityPending = false;
            }
        }
        if (hasFlag(command.chunk.flags, EncodedMediaChunkFlag::Config)) {
            GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_HEADER);
        }
        if (command.mediaKind == EncodedMediaKind::Video) {
            std::lock_guard<std::mutex> lock(mutex);
            if (stopRequested || fatal) {
                gst_buffer_unref(buffer);
                return true;
            }
            PendingTimestamp pending;
            pending.pts = pts;
            pending.key = command.chunk.key;
            pending.seqId = command.chunk.seqId;
            pending.cursor = command.chunk.cursor;
            pending.flags = command.chunk.flags;
            pending.safeIdr = safeVideoIdr;
            pending.sourceTimestampUs = command.chunk.sourceTimestampUs;
            pending.sourceTimestampValid = command.chunk.sourceTimestampValid;
            // This timestamp represents the backend handoff, not time spent
            // waiting in NearCast's ingress/control queue. Keeping those two
            // stages separate makes submitToDecode actionable under appsrc
            // backpressure.
            pending.submittedAt = std::chrono::steady_clock::now();
            pendingTimestamps.push_back(std::move(pending));
            while (pendingTimestamps.size() > 64) {
                // This is only presentation bookkeeping; the encoded buffer
                // has already been submitted.  Keep this separate from the
                // backend's real decoded/presented drop count: evicting a
                // timestamp mapping cannot remove a GstBuffer and must not
                // make the control-plane `dropped` metric claim that a video
                // frame was discarded.
                pendingTimestamps.pop_front();
                diagnosticVideoCorrelationDropped.fetch_add(
                    1, std::memory_order_relaxed);
            }
        }
        const auto flow = gst_app_src_push_buffer(GST_APP_SRC(source), buffer);
        if (flow != GST_FLOW_OK) {
            bool stopping = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                stopping = stopRequested || fatal;
                if (command.mediaKind == EncodedMediaKind::Video) {
                    auto found = std::find_if(
                        pendingTimestamps.begin(), pendingTimestamps.end(),
                        [&command, pts](const PendingTimestamp& item) {
                            return item.pts == pts &&
                                item.seqId == command.chunk.seqId &&
                                sameKey(item.key, command.chunk.key);
                        });
                    if (found != pendingTimestamps.end()) {
                        pendingTimestamps.erase(found);
                    }
                }
            }
            if (!stopping) {
                markFatal(std::string("appsrc-flow-error:") +
                              std::to_string(static_cast<int>(flow)),
                          &command.chunk);
            }
            return true;
        }
#if NEARCAST_ENABLE_HID_GSTREAMER
        if (command.mediaKind == EncodedMediaKind::Audio) {
            recordDiagnosticGap(
                diagnosticAudioSubmitLastTickUs,
                diagnosticAudioSubmitLastGapUs,
                diagnosticAudioSubmitMaxGapUs);
        }
#endif
        {
            std::lock_guard<std::mutex> lock(mutex);
            // EncodedMediaChunk carries the device-clock timestamp but not an
            // absolute receiver arrival time.  The measurable first stage is
            // therefore the bounded backend ingress wait, from Submit() to
            // the successful appsrc handoff.
            statsSnapshot.sourceToSubmitMs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - command.enqueuedAt).count());
            ++statsSnapshot.submitted;
            if (command.mediaKind == EncodedMediaKind::Video) {
                diagnosticVideoSubmitted.fetch_add(1, std::memory_order_relaxed);
                if (h264AccessUnitContainsIdr(command.chunk.data)) {
                    diagnosticVideoSubmittedKeyframes.fetch_add(
                        1, std::memory_order_relaxed);
                }
            }
            if (command.mediaKind == EncodedMediaKind::Audio) {
                diagnosticAudioSubmitted.fetch_add(1, std::memory_order_relaxed);
                // The audio playback-clock API is defined from the first
                // successfully submitted PCM timeline point.  The shared
                // source anchor may have been established by video, so using
                // sourceAnchorUs here would shift audio-master diagnostics by
                // the (perfectly valid) A/V start offset.  Keep an audio-local
                // source/running-time pair while still using the same
                // pipeline clock and common mapping for PTS.
                if (!audioAnchorValid) {
                    audioAnchorValid = true;
                    audioAnchorSourceUs = sourceTimestampUs(command.chunk);
                    audioAnchorRunningNs = pts;
                }
                audioClockActive = true;
                updateAudioClock = true;
            }
        }
        if (updateAudioClock) {
            updateAudioClockSnapshot();
        }
        return true;
    }

    void pollBus()
    {
        if (bus == nullptr) {
            return;
        }
        constexpr unsigned kMaxBusMessagesPerTurn = 32;
        for (unsigned busIndex = 0; busIndex < kMaxBusMessagesPerTurn; ++busIndex) {
            GstMessage* message = gst_bus_pop_filtered(
                bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_QOS |
                                                 GST_MESSAGE_EOS |
                                                 GST_MESSAGE_CLOCK_LOST));
            if (message == nullptr) {
                break;
            }
            if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
                const auto source = audioMessageSource(message);
                GError* error = nullptr;
                gchar* debug = nullptr;
                gst_message_parse_error(message, &error, &debug);
                std::string reason = "gstreamer-error";
                if (error != nullptr && error->message != nullptr) {
                    reason.append(":").append(error->message);
                }
                if (debug != nullptr) {
                    g_free(debug);
                }
                if (error != nullptr) {
                    g_error_free(error);
                }
                if (isRecoverableAudioSinkError(source, reason)) {
                    const auto recoveryToken = nextRecoveryToken();
                    if (!recoverAudioBranch(reason, recoveryToken)) {
                        markFatal(std::string("audio-branch-recovery-failed:") + reason);
                    }
                } else {
                    markFatal(reason);
                }
            } else if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_QOS) {
                std::lock_guard<std::mutex> lock(mutex);
                ++statsSnapshot.qos;
            } else if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS) {
                const auto source = audioMessageSource(message);
                if (isAudioSinkMessageSource(source)) {
                    const auto recoveryToken = nextRecoveryToken();
                    if (!recoverAudioBranch("audio-sink-eos", recoveryToken)) {
                        markFatal("audio-branch-recovery-failed:audio-sink-eos");
                    }
                } else {
                    markFatal("pipeline-eos");
                }
            } else if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_CLOCK_LOST) {
                // A WASAPI clock loss is handled as an audio-branch reopen.
                // Do not pause the shared pipeline: that would stall video
                // and can reset its running-time anchor on some sinks.
                const auto source = audioMessageSource(message);
                // Do not interpret a CLOCK_LOST emitted by the video branch or
                // the pipeline itself as a WASAPI endpoint loss merely because
                // audio is enabled.  Reopening the sink in that case can race
                // video and park the shared pipeline in PAUSED.
                if (isAudioSinkMessageSource(source)) {
                    const auto recoveryToken = nextRecoveryToken();
                    if (!recoverAudioBranch("audio-clock-lost", recoveryToken)) {
                        markFatal("audio-branch-recovery-failed:audio-clock-lost");
                    }
                }
            }
            gst_message_unref(message);
        }
    }

    void drainPresentationEvent()
    {
        if (!presentationEventPending.exchange(false, std::memory_order_acq_rel)) {
            return;
        }
        EncodedMediaChunk eventChunk;
        std::chrono::milliseconds queueAge{
            presentationEventQueueAgeMs.load(std::memory_order_relaxed)};
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (stopRequested || fatal || presentationNotifiedForStream ||
                !videoKey.has_value()) {
                return;
            }
            // The current key is the lifecycle fence.  The callback publishes
            // only cursor/age atomics, so constructing this small event here
            // cannot allocate or contend with the sink task.
            eventChunk.key = *videoKey;
            eventChunk.cursor = presentationEventCursor.load(
                std::memory_order_relaxed);
            presentationNotifiedForStream = true;
        }
        emitEvent(BackendEventKind::Presented, eventChunk, {}, queueAge);
    }

    void markFatal(std::string reason, const EncodedMediaChunk* chunk = nullptr)
    {
        std::string eventReason;
        EncodedMediaChunk eventChunk;
        bool shouldNotify = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (fatal) {
                return;
            }
            fatal = true;
            runningFlag = false;
            stopRequested = true;
            commands.clear();
            commandBytes = 0;
            statsSnapshot.fatalError = true;
            statsSnapshot.failureReason = reason;
            failure = std::move(reason);
            eventReason = failure;
            if (chunk != nullptr) {
                eventChunk = eventChunkMetadata(*chunk);
            } else if (videoKey.has_value()) {
                eventChunk.key = *videoKey;
            } else if (audioKey.has_value()) {
                eventChunk.key = *audioKey;
            }
            // A bus/pipeline error can be observed while start() is still
            // probing or settling PLAYING.  That is a synchronous startup
            // failure and must be returned to MediaRenderHost so it can take
            // the startup-boundary MF fallback.  Publishing an asynchronous
            // Error at the same time can race that fallback and incorrectly
            // terminate the newly-created MF session.  Enable fatal events
            // only after startup has been successfully published.
            shouldNotify = ready && startSucceeded;
        }
        cv.notify_all();
        if (shouldNotify) {
            emitEvent(
                BackendEventKind::Error, eventChunk, std::move(eventReason));
        }
    }

    void emitEvent(BackendEventKind kind,
                   const EncodedMediaChunk& chunk,
                   std::string reason,
                   std::chrono::milliseconds queueAge = {},
                   std::uint64_t recoveryToken = 0,
                   std::chrono::steady_clock::time_point observedAt =
                       std::chrono::steady_clock::now())
    {
        BackendEventCallback callback;
        std::uint64_t eventEpoch = 0;
        bool stopped = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            callback = options.eventCallback;
            eventEpoch = epoch;
            stopped = stopRequested;
            if (kind != BackendEventKind::Error) {
                const bool matchesVideo = videoKey.has_value() &&
                    sameKey(*videoKey, chunk.key);
                const bool matchesAudio = audioKey.has_value() &&
                    sameKey(*audioKey, chunk.key);
                // A pad callback can race a stream close/open. Do not enqueue
                // an event from an old generation after the active-key fence
                // has moved to its replacement.
                if (!matchesVideo && !matchesAudio) {
                    return;
                }
            }
        }
        if (!callback || (stopped && kind != BackendEventKind::Error)) {
            return;
        }
        BackendEvent event;
        event.kind = kind;
        event.pipelineEpoch = eventEpoch;
        event.streamKey = chunk.key;
        event.generation = chunk.key.generation;
        event.recoveryToken = recoveryToken;
        event.cursor = chunk.cursor;
        event.queueAge = queueAge;
        event.observedAt = observedAt;
        event.reason = std::move(reason);
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (eventStopRequested) {
                return;
            }
            constexpr std::size_t kMaxQueuedEvents = 256;
            if (queuedEvents.size() >= kMaxQueuedEvents) {
                queuedEvents.pop_front();
            }
            queuedEvents.push_back(QueuedEvent{std::move(event)});
        }
        eventCv.notify_one();
    }

    static void invokeEventCallback(BackendEventCallback callback, BackendEvent event)
    {
        if (!callback) {
            return;
        }
        try {
            callback(std::move(event));
        } catch (...) {
            // A product callback must not unwind through a GStreamer pad,
            // signal or control-thread trampoline.  Treat callback faults as
            // observer failures; the media pipeline remains owned here.
        }
    }

    void eventThreadMain()
    {
        for (;;) {
            QueuedEvent queued;
            BackendEventCallback callback;
            {
                std::unique_lock<std::mutex> lock(mutex);
                eventCv.wait(lock, [this]() {
                    return eventStopRequested || !queuedEvents.empty();
                });
                if (eventStopRequested && queuedEvents.empty()) {
                    return;
                }
                queued = std::move(queuedEvents.front());
                queuedEvents.pop_front();
                callback = options.eventCallback;
                if (queued.event.kind != BackendEventKind::Error) {
                    const bool matchesVideo = videoKey.has_value() &&
                        sameKey(*videoKey, queued.event.streamKey);
                    const bool matchesAudio = audioKey.has_value() &&
                        sameKey(*audioKey, queued.event.streamKey);
                    if (!matchesVideo && !matchesAudio) {
                        continue;
                    }
                }
            }
            invokeEventCallback(std::move(callback), std::move(queued.event));
        }
    }

    static void recordNegotiatedVideoCaps(Impl* self, GstPad* pad)
    {
        if (self == nullptr || pad == nullptr) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(self->mutex);
            if (self->negotiatedVideoCapsRecorded) {
                return;
            }
        }
        GstCaps* caps = gst_pad_get_current_caps(pad);
        if (caps == nullptr || gst_caps_is_empty(caps) || gst_caps_is_any(caps)) {
            if (caps != nullptr) {
                gst_caps_unref(caps);
            }
            return;
        }
        bool d3d11Memory = false;
        const auto capsSize = gst_caps_get_size(caps);
        for (guint index = 0; index < capsSize; ++index) {
            const GstCapsFeatures* features = gst_caps_get_features(caps, index);
            if (features != nullptr && gst_caps_features_contains(
                    features, "memory:D3D11Memory")) {
                d3d11Memory = true;
                break;
            }
        }
        gchar* capsTextRaw = gst_caps_to_string(caps);
        std::string capsText = capsTextRaw != nullptr ? capsTextRaw : "unknown";
        if (capsTextRaw != nullptr) {
            g_free(capsTextRaw);
        }
        gst_caps_unref(caps);
        std::lock_guard<std::mutex> lock(self->mutex);
        if (!self->negotiatedVideoCapsRecorded) {
            self->statsSnapshot.caps = std::move(capsText);
            self->statsSnapshot.memoryType = d3d11Memory
                ? "D3D11Memory"
                : "system-memory";
            self->negotiatedVideoCapsRecorded = true;
        }
    }

    static bool recordD3d11DeviceDiagnostics(Impl* self, GstBuffer* buffer)
    {
        if (self == nullptr || buffer == nullptr) {
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(self->mutex);
            if (self->d3d11DeviceRecorded) {
                return true;
            }
        }

        GstD3D11Device* gstDevice = nullptr;
        const auto memoryCount = gst_buffer_n_memory(buffer);
        for (guint index = 0; index < memoryCount; ++index) {
            GstMemory* memory = gst_buffer_peek_memory(buffer, index);
            if (memory != nullptr && gst_is_d3d11_memory(memory)) {
                gstDevice = GST_D3D11_MEMORY_CAST(memory)->device;
                break;
            }
        }
        if (gstDevice == nullptr) {
            std::lock_guard<std::mutex> lock(self->mutex);
            self->statsSnapshot.memoryType = "system-memory";
            self->d3d11DeviceRecorded = true;
            return false;
        }

        ID3D11Device* device = gst_d3d11_device_get_device_handle(gstDevice);
        if (device == nullptr) {
            return false;
        }
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC description{};
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) ||
            FAILED(dxgiDevice->GetAdapter(&adapter)) ||
            FAILED(adapter->GetDesc(&description))) {
            return false;
        }
        const auto actualLuid = luidValue(description.AdapterLuid);
        const auto snapshot = findDxgiAdapter(actualLuid);
        const HRESULT removedReason = device->GetDeviceRemovedReason();
        std::ostringstream removedText;
        removedText << "0x" << std::hex << std::uppercase
                    << static_cast<std::uint32_t>(removedReason);

        bool adapterMatches = false;
        {
            std::lock_guard<std::mutex> lock(self->mutex);
            adapterMatches = self->expectedAdapterLuid != 0 &&
                self->expectedAdapterLuid == actualLuid;
            self->statsSnapshot.gpuAdapterLuid = actualLuid;
            self->statsSnapshot.deviceRemovedReason = removedText.str();
            self->diagnosticD3d11Device = device;
            if (snapshot.has_value()) {
                self->statsSnapshot.gpuAdapter = formatAdapter(*snapshot);
                self->statsSnapshot.gpuMemoryBudgetBytes = snapshot->budgetBytes;
                self->statsSnapshot.gpuMemoryUsageBytes = snapshot->currentUsageBytes;
            }
            self->d3d11DeviceRecorded = true;
        }
        return adapterMatches && removedReason == S_OK;
    }

    // The decoder probe proves that the first decoded surface is D3D11-backed
    // on the expected adapter.  A later element is still allowed to negotiate
    // a system-memory conversion, though, so validate the actual buffer that
    // reaches d3d11videosink as well.  Failing here is preferable to silently
    // introducing a cross-adapter upload/copy that can reproduce the original
    // 12450H crash pattern under pressure.
    static bool validateSinkD3d11Buffer(Impl* self, GstBuffer* buffer)
    {
        if (self == nullptr || buffer == nullptr) {
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(self->mutex);
            if (self->sinkD3d11DeviceValidated) {
                return true;
            }
        }

        GstD3D11Device* gstDevice = nullptr;
        for (guint index = 0; index < gst_buffer_n_memory(buffer); ++index) {
            GstMemory* memory = gst_buffer_peek_memory(buffer, index);
            if (memory != nullptr && gst_is_d3d11_memory(memory)) {
                gstDevice = GST_D3D11_MEMORY_CAST(memory)->device;
                break;
            }
        }
        if (gstDevice == nullptr) {
            std::lock_guard<std::mutex> lock(self->mutex);
            self->statsSnapshot.memoryType = "system-memory";
            return false;
        }

        ID3D11Device* device = gst_d3d11_device_get_device_handle(gstDevice);
        if (device == nullptr) {
            return false;
        }
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC description{};
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) ||
            FAILED(dxgiDevice->GetAdapter(&adapter)) ||
            FAILED(adapter->GetDesc(&description))) {
            return false;
        }

        const auto actualLuid = luidValue(description.AdapterLuid);
        const auto removedReason = device->GetDeviceRemovedReason();
        const auto adapterSnapshot = findDxgiAdapter(actualLuid);
        {
            std::lock_guard<std::mutex> lock(self->mutex);
            self->statsSnapshot.memoryType = "D3D11Memory";
            self->statsSnapshot.gpuAdapterLuid = actualLuid;
            self->diagnosticD3d11Device = device;
            if (adapterSnapshot.has_value()) {
                self->statsSnapshot.gpuAdapter = formatAdapter(*adapterSnapshot);
                self->statsSnapshot.gpuMemoryBudgetBytes = adapterSnapshot->budgetBytes;
                self->statsSnapshot.gpuMemoryUsageBytes = adapterSnapshot->currentUsageBytes;
            }
            if (removedReason != S_OK) {
                std::ostringstream removedText;
                removedText << "0x" << std::hex << std::uppercase
                            << static_cast<std::uint32_t>(removedReason);
                self->statsSnapshot.deviceRemovedReason = removedText.str();
            }
            const bool valid = self->expectedAdapterLuid != 0 &&
                actualLuid == self->expectedAdapterLuid &&
                removedReason == S_OK;
            self->sinkD3d11DeviceValidated = valid;
            return valid;
        }
    }

    static void retainDiagnosticBuffer(Impl* self, GstBuffer* buffer, bool sink)
    {
        if (self == nullptr || buffer == nullptr) {
            return;
        }
        // This is the only operation a streaming probe performs for the
        // first-surface adapter diagnostic.  try_to_lock is intentional: a
        // missed sample merely delays diagnostics; it can never delay decode
        // or present. The control thread consumes and unreferences the held
        // buffer after leaving the streaming callback.
        std::unique_lock<std::mutex> lock(self->mutex, std::try_to_lock);
        if (!lock.owns_lock() || self->stopRequested || self->fatal) {
            return;
        }
        GstBuffer*& slot = sink
            ? self->diagnosticSinkBuffer
            : self->diagnosticDecodedBuffer;
        if (slot == nullptr) {
            slot = gst_buffer_ref(buffer);
        }
    }

    static GstPadProbeReturn onVideoRateInputProbe(
        GstPad*, GstPadProbeInfo* info, gpointer userData)
    {
        auto* self = static_cast<Impl*>(userData);
        if (self == nullptr || info == nullptr ||
            (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) == 0) {
            return GST_PAD_PROBE_OK;
        }
        auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        self->diagnosticVideoRateIn.fetch_add(1, std::memory_order_relaxed);

        // HID's default is uncapped.  In that mode this probe is a strict
        // pass-through and must not inspect correlation state at all: even a
        // try-lock/find over the bounded diagnostics deque adds needless work
        // to the decoder streaming task.  Counters remain available through
        // the relaxed atomics; no render decision is made here.
        if (self->videoPresentFps.load(std::memory_order_relaxed) == 0) {
            // The output-pad probe owns the `out` counter and pacing cursor.
            // Counting here as well made uncapped diagnostics report exactly
            // twice the decoded rate.
            return GST_PAD_PROBE_OK;
        }

        const auto frameClass = classifyRawBuffer(self, buffer);
        if (frameClass == RenderFrameClass::SafeIdr) {
            self->diagnosticVideoRateKeyframeIn.fetch_add(
                1, std::memory_order_relaxed);
            // A verified random-access surface is never subject to the
            // optional render cap.  Dropping it would make the diagnostics
            // look healthy while needlessly delaying visual recovery.
            self->videoRateLastOutputPts.store(
                GST_BUFFER_PTS(buffer), std::memory_order_relaxed);
            return GST_PAD_PROBE_OK;
        }

        const auto fps = self->videoPresentFps.load(std::memory_order_relaxed);
        if (fps == 0 || frameClass != RenderFrameClass::NonIdr ||
            buffer == nullptr || GST_BUFFER_PTS(buffer) == GST_CLOCK_TIME_NONE) {
            // Uncapped mode and unknown classification are both strict
            // pass-through paths.  In particular, lock contention or an
            // evicted correlation record can never turn an IDR into a drop.
            if (buffer != nullptr) {
                self->videoRateLastOutputPts.store(
                    GST_BUFFER_PTS(buffer), std::memory_order_relaxed);
            }
            return GST_PAD_PROBE_OK;
        }

        const auto pts = GST_BUFFER_PTS(buffer);
        const auto interval = std::max<GstClockTime>(
            1, GST_SECOND / static_cast<GstClockTime>(fps));
        const auto previous = self->videoRateLastOutputPts.load(
            std::memory_order_relaxed);
        const bool pass = previous == GST_CLOCK_TIME_NONE ||
            pts <= previous || pts - previous >= interval;
        if (pass) {
            self->videoRateLastOutputPts.store(pts, std::memory_order_relaxed);
            return GST_PAD_PROBE_OK;
        }
        self->diagnosticVideoRateDropped.fetch_add(1, std::memory_order_relaxed);
        return GST_PAD_PROBE_DROP;
    }

    static GstPadProbeReturn onVideoRateOutputProbe(
        GstPad*, GstPadProbeInfo* info, gpointer userData)
    {
        auto* self = static_cast<Impl*>(userData);
        if (self == nullptr || info == nullptr ||
            (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) == 0) {
            return GST_PAD_PROBE_OK;
        }
        auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        self->diagnosticVideoRateOut.fetch_add(1, std::memory_order_relaxed);
        if (self->videoPresentFps.load(std::memory_order_relaxed) == 0) {
            return GST_PAD_PROBE_OK;
        }
        if (classifyRawBuffer(self, buffer) == RenderFrameClass::SafeIdr) {
            self->diagnosticVideoRateKeyframeOut.fetch_add(
                1, std::memory_order_relaxed);
        }
        return GST_PAD_PROBE_OK;
    }

    static GstPadProbeReturn onDecodedProbe(
        GstPad* pad, GstPadProbeInfo* info, gpointer userData)
    {
        auto* self = static_cast<Impl*>(userData);
        if (self == nullptr || info == nullptr ||
            (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) == 0) {
            return GST_PAD_PROBE_OK;
        }
        auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        if (buffer == nullptr) {
            return GST_PAD_PROBE_OK;
        }
        // Caps/DXGI probing is deferred to updateDecodedQueueSnapshot(), which
        // runs on the private control thread. Never query GObject, DXGI or
        // GetDeviceRemovedReason from this streaming callback.
        retainDiagnosticBuffer(self, buffer, false);
        self->diagnosticVideoDecoded.fetch_add(1, std::memory_order_relaxed);
        const auto pts = GST_BUFFER_PTS(buffer);
        {
            std::unique_lock<std::mutex> lock(self->mutex, std::try_to_lock);
            if (!lock.owns_lock() || self->stopRequested || self->fatal) {
                return GST_PAD_PROBE_OK;
            }
            auto found = std::find_if(self->pendingTimestamps.begin(),
                                      self->pendingTimestamps.end(),
                                      [pts](const PendingTimestamp& item) {
                                          return item.pts == pts;
                                       });
            if (found != self->pendingTimestamps.end()) {
                if (found->safeIdr) {
                    self->diagnosticVideoDecodedKeyframes.fetch_add(
                        1, std::memory_order_relaxed);
                }
                const auto decodedAt = std::chrono::steady_clock::now();
                found->decodedAt = decodedAt;
                self->statsSnapshot.submitToDecodeMs =
                    static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                        decodedAt - found->submittedAt).count());
            }
            ++self->statsSnapshot.decoded;
        }
        return GST_PAD_PROBE_OK;
    }

    static DiagnosticPcmFormat diagnosticPcmFormatFromCaps(
        std::string_view format)
    {
        if (format == "F32LE") {
            return DiagnosticPcmFormat::F32LE;
        }
        if (format == "S16LE") {
            return DiagnosticPcmFormat::S16LE;
        }
        if (format == "S32LE") {
            return DiagnosticPcmFormat::S32LE;
        }
        return DiagnosticPcmFormat::Unknown;
    }

    struct DiagnosticPcmLevel {
        std::uint64_t frames = 0;
        bool nonZero = false;
        std::uint64_t peakMilli = 0;
        std::uint64_t rmsMilli = 0;
    };

    // Compute a bounded level sample from the already-mapped PCM buffer. This
    // runs only for one out of every 16 buffers when media diagnostics are on;
    // it performs no Gst/GObject calls, allocation, lock, or clock query.
    static DiagnosticPcmLevel measureDiagnosticPcm(
        const std::uint8_t* data,
        std::size_t bytes,
        DiagnosticPcmFormat format,
        std::uint32_t channels)
    {
        DiagnosticPcmLevel result;
        if (data == nullptr || bytes == 0) {
            return result;
        }
        std::size_t sampleWidth = 0;
        switch (format) {
        case DiagnosticPcmFormat::F32LE:
            sampleWidth = sizeof(float);
            break;
        case DiagnosticPcmFormat::S16LE:
            sampleWidth = sizeof(std::int16_t);
            break;
        case DiagnosticPcmFormat::S32LE:
            sampleWidth = sizeof(std::int32_t);
            break;
        case DiagnosticPcmFormat::Unknown:
            return result;
        }
        const auto sampleCount = bytes / sampleWidth;
        if (sampleCount == 0) {
            return result;
        }
        result.frames = channels == 0
            ? sampleCount
            : sampleCount / static_cast<std::size_t>(channels);
        double sumSquares = 0.0;
        std::size_t validSamples = 0;
        for (std::size_t index = 0; index < sampleCount; ++index) {
            const auto* sample = data + index * sampleWidth;
            double normalized = 0.0;
            if (format == DiagnosticPcmFormat::F32LE) {
                float value = 0.0F;
                std::memcpy(&value, sample, sizeof(value));
                if (!std::isfinite(value)) {
                    continue;
                }
                normalized = std::fabs(static_cast<double>(value));
            } else if (format == DiagnosticPcmFormat::S16LE) {
                std::int16_t value = 0;
                std::memcpy(&value, sample, sizeof(value));
                normalized = std::fabs(static_cast<double>(value)) / 32768.0;
            } else {
                std::int32_t value = 0;
                std::memcpy(&value, sample, sizeof(value));
                normalized = std::fabs(static_cast<double>(value)) / 2147483648.0;
            }
            if (!std::isfinite(normalized)) {
                continue;
            }
            normalized = std::min(1.0, normalized);
            if (normalized > 0.000001) {
                result.nonZero = true;
            }
            result.peakMilli = std::max(
                result.peakMilli,
                static_cast<std::uint64_t>(std::llround(normalized * 1000.0)));
            sumSquares += normalized * normalized;
            ++validSamples;
        }
        if (validSamples != 0) {
            result.rmsMilli = static_cast<std::uint64_t>(std::llround(
                std::sqrt(sumSquares / static_cast<double>(validSamples)) *
                1000.0));
        }
        return result;
    }

    static void updateDiagnosticPeak(
        std::atomic<std::uint64_t>& target, std::uint64_t value)
    {
        auto previous = target.load(std::memory_order_relaxed);
        while (previous < value && !target.compare_exchange_weak(
            previous, value, std::memory_order_relaxed,
            std::memory_order_relaxed)) {
        }
    }

    static bool retainAudioPcmDiagnosticBuffer(
        Impl* self, GstBuffer* buffer, bool sink)
    {
        if (self == nullptr || buffer == nullptr) {
            return false;
        }
        // Never map or inspect PCM on the streaming task. A try-lock and one
        // bounded GstBuffer ref are the only operations performed here; the
        // private control thread consumes the sample below.
        std::unique_lock<std::mutex> lock(self->mutex, std::try_to_lock);
        if (!lock.owns_lock() || self->stopRequested || self->fatal) {
            return false;
        }
        GstBuffer*& slot = sink
            ? self->diagnosticAudioSinkPcmBuffer
            : self->diagnosticAudioDecodedPcmBuffer;
        if (slot != nullptr) {
            return false;
        }
        slot = gst_buffer_ref(buffer);
        return slot != nullptr;
    }

    static void recordAudioPcmDiagnosticBuffer(
        Impl* self, GstBuffer* buffer, bool sink)
    {
        if (self == nullptr || buffer == nullptr) {
            return;
        }
        GstMapInfo map{};
        if (!gst_buffer_map(buffer, &map, GST_MAP_READ)) {
            return;
        }
        const auto sampleBytes = std::min<std::size_t>(
            static_cast<std::size_t>(map.size), 2048U);
        const auto formatCode = static_cast<DiagnosticPcmFormat>(
            (sink ? self->diagnosticAudioSinkPcmFormat
                  : self->diagnosticAudioPcmFormat).load(std::memory_order_relaxed));
        const auto channels = (sink ? self->diagnosticAudioSinkPcmChannels
                                    : self->diagnosticAudioPcmChannels)
                                  .load(std::memory_order_relaxed);
        const auto level = measureDiagnosticPcm(
            map.data, sampleBytes, formatCode, channels);
        gst_buffer_unmap(buffer, &map);
        if (sink) {
            self->diagnosticAudioSinkPcmSampledBuffers.fetch_add(
                1, std::memory_order_relaxed);
            self->diagnosticAudioSinkPcmRmsMilli.store(
                level.rmsMilli, std::memory_order_relaxed);
            self->diagnosticAudioSinkPcmPeakMilli.store(
                level.peakMilli, std::memory_order_relaxed);
            updateDiagnosticPeak(
                self->diagnosticAudioSinkPcmMaxAbsMilli, level.peakMilli);
            if (level.nonZero) {
                self->diagnosticAudioSinkPcmNonZeroBuffers.fetch_add(
                    1, std::memory_order_relaxed);
            } else {
                self->diagnosticAudioSinkPcmZeroBuffers.fetch_add(
                    1, std::memory_order_relaxed);
            }
        } else {
            self->diagnosticAudioPcmBuffers.fetch_add(
                1, std::memory_order_relaxed);
            self->diagnosticAudioPcmBytes.fetch_add(
                static_cast<std::uint64_t>(sampleBytes),
                std::memory_order_relaxed);
            self->diagnosticAudioPcmFrames.fetch_add(
                level.frames, std::memory_order_relaxed);
            self->diagnosticAudioPcmRmsMilli.store(
                level.rmsMilli, std::memory_order_relaxed);
            self->diagnosticAudioPcmPeakMilli.store(
                level.peakMilli, std::memory_order_relaxed);
            updateDiagnosticPeak(
                self->diagnosticAudioPcmMaxAbsMilli, level.peakMilli);
            if (level.nonZero) {
                self->diagnosticAudioPcmNonZeroBuffers.fetch_add(
                    1, std::memory_order_relaxed);
            } else {
                self->diagnosticAudioPcmZeroBuffers.fetch_add(
                    1, std::memory_order_relaxed);
            }
        }
    }

    static void recordAudioProbeBuffer(Impl* self, GstBuffer* buffer, bool sink)
    {
        if (self == nullptr || buffer == nullptr) {
            return;
        }
        const auto pts = GST_BUFFER_PTS(buffer);
        const auto ptsValue = pts == GST_CLOCK_TIME_NONE ? 0 : pts;
        if (sink) {
            Impl::recordDiagnosticGap(
                self->diagnosticAudioSinkLastTickUs,
                self->diagnosticAudioSinkLastGapUs,
                self->diagnosticAudioSinkMaxGapUs);
            const auto sinkIndex = self->diagnosticAudioSink.fetch_add(
                1, std::memory_order_relaxed);
            self->diagnosticAudioLastSinkPtsNs.store(
                ptsValue, std::memory_order_relaxed);
            // A pad probe is on the sink's streaming task.  Only inspect a
            // small sample when deep diagnostics are explicitly enabled;
            // the normal path performs one relaxed counter update and
            // returns immediately.  This keeps diagnostics from changing
            // audio scheduling or endpoint latency.
            if (!self->options.mediaDiagnostics || (sinkIndex & 0x0FULL) != 0) {
                return;
            }
        } else {
            Impl::recordDiagnosticGap(
                self->diagnosticAudioDecodeLastTickUs,
                self->diagnosticAudioDecodeLastGapUs,
                self->diagnosticAudioDecodeMaxGapUs);
            const auto decodedIndex = self->diagnosticAudioDecoded.fetch_add(
                1, std::memory_order_relaxed);
            self->diagnosticAudioLastPcmPtsNs.store(
                ptsValue, std::memory_order_relaxed);
            if (!self->options.mediaDiagnostics || (decodedIndex & 0x0FULL) != 0) {
                return;
            }
        }

        // Both probes are after the codec/volume stages, so the buffer is
        // PCM. Keep the actual map/level calculation on the private control
        // thread; the streaming callback only attempts a bounded handoff.
        (void)retainAudioPcmDiagnosticBuffer(self, buffer, sink);
    }

    static GstPadProbeReturn onAudioDecodedProbe(
        GstPad*, GstPadProbeInfo* info, gpointer userData)
    {
        if (info == nullptr ||
            (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) == 0) {
            return GST_PAD_PROBE_OK;
        }
        recordAudioProbeBuffer(
            static_cast<Impl*>(userData), GST_PAD_PROBE_INFO_BUFFER(info), false);
        return GST_PAD_PROBE_OK;
    }

    static GstPadProbeReturn onAudioSinkProbe(
        GstPad*, GstPadProbeInfo* info, gpointer userData)
    {
        if (info == nullptr ||
            (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) == 0) {
            return GST_PAD_PROBE_OK;
        }
        recordAudioProbeBuffer(
            static_cast<Impl*>(userData), GST_PAD_PROBE_INFO_BUFFER(info), true);
        return GST_PAD_PROBE_OK;
    }

    // The d3d11videosink "present" signal identifies the D3D11 device and
    // render target, not the GstBuffer that was presented.  Correlate the
    // signal with buffers that actually reached the sink pad instead of
    // popping the oldest decoded timestamp. This callback only maintains
    // bounded bookkeeping and relaxed counters; it never logs, formats
    // diagnostics, or dispatches a product callback.
    static GstPadProbeReturn onSinkProbe(
        GstPad*, GstPadProbeInfo* info, gpointer userData)
    {
        auto* self = static_cast<Impl*>(userData);
        if (self == nullptr || info == nullptr ||
            (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) == 0) {
            return GST_PAD_PROBE_OK;
        }
        auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        if (buffer == nullptr || GST_BUFFER_PTS(buffer) == GST_CLOCK_TIME_NONE) {
            return GST_PAD_PROBE_OK;
        }

        // Validate the actual sink memory on the control thread; retaining a
        // ref here is bounded to one buffer and never blocks the sink task.
        retainDiagnosticBuffer(self, buffer, true);

        const auto pts = GST_BUFFER_PTS(buffer);
        self->diagnosticVideoSink.fetch_add(1, std::memory_order_relaxed);
        self->diagnosticLastSinkPtsNs.store(pts, std::memory_order_relaxed);
        std::size_t droppedCount = 0;
        {
            std::unique_lock<std::mutex> lock(self->mutex, std::try_to_lock);
            if (!lock.owns_lock() || self->stopRequested || self->fatal) {
                return GST_PAD_PROBE_OK;
            }
            auto found = std::find_if(
                self->pendingTimestamps.begin(), self->pendingTimestamps.end(),
                [pts](const PendingTimestamp& item) { return item.pts == pts; });
            if (found == self->pendingTimestamps.end()) {
                return GST_PAD_PROBE_OK;
            }

            // With the HID contract's no-B-frame first version, timestamps
            // entering the sink are ordered. Anything older than the buffer
            // that made it this far was dropped by the render-cap probe or
            // queue.
            const auto olderCount = static_cast<std::size_t>(std::distance(
                self->pendingTimestamps.begin(), found));
            PendingTimestamp ready = std::move(*found);
            if (ready.safeIdr) {
                self->diagnosticVideoSinkKeyframes.fetch_add(
                    1, std::memory_order_relaxed);
            }
            for (std::size_t index = 0; index < olderCount; ++index) {
                self->pendingTimestamps.pop_front();
                ++droppedCount;
            }

            // The matching item is now at the front after removing older
            // timestamps; move it without copying the encoded AU.
            self->presentReady.push_back(std::move(ready));
            self->pendingTimestamps.pop_front();
            while (self->presentReady.size() > self->decodedVideoQueueCapacity) {
                self->presentReady.pop_front();
                ++droppedCount;
            }
        }
        if (droppedCount != 0) {
            self->diagnosticVideoCorrelationDropped.fetch_add(
                droppedCount, std::memory_order_relaxed);
        }
        return GST_PAD_PROBE_OK;
    }

    static void onPresent(
        GstElement*, GstObject*, gpointer, gpointer userData)
    {
        auto* self = static_cast<Impl*>(userData);
        if (self == nullptr) {
            return;
        }
        // Do not query GObject properties or call GetDeviceRemovedReason()
        // here: d3d11videosink emits this signal from its present path, where
        // such calls can contend with the D3D11 device lock. Adapter and
        // device-removed checks are sampled by the private control thread.
        self->diagnosticVideoPresented.fetch_add(1, std::memory_order_relaxed);
        std::chrono::milliseconds queueAge{0};
        std::chrono::steady_clock::time_point presentedAt{};
        {
            std::unique_lock<std::mutex> lock(self->mutex, std::try_to_lock);
            if (!lock.owns_lock() || self->stopRequested || self->fatal) {
                return;
            }
            if (!self->presentReady.empty()) {
                presentedAt = std::chrono::steady_clock::now();
                const auto& pending = self->presentReady.front();
                if (pending.safeIdr) {
                    self->diagnosticVideoPresentedKeyframes.fetch_add(
                        1, std::memory_order_relaxed);
                }
                const auto presentBase = pending.decodedAt.time_since_epoch().count() != 0
                    ? pending.decodedAt
                    : pending.submittedAt;
                queueAge = std::chrono::duration_cast<std::chrono::milliseconds>(
                    presentedAt - pending.submittedAt);
                self->statsSnapshot.decodeToPresentMs =
                    static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                        presentedAt - presentBase).count());
                self->diagnosticLastPresentedPtsNs.store(
                    pending.pts, std::memory_order_relaxed);
                self->presentationEventCursor.store(
                    pending.cursor, std::memory_order_relaxed);
                self->presentReady.pop_front();
                self->presentationEventQueueAgeMs.store(
                    static_cast<std::uint64_t>(queueAge.count()),
                    std::memory_order_relaxed);
                // The control thread constructs/enqueues the first Presented
                // event.  No event allocation or second mutex acquisition is
                // performed on this sink callback.
                self->presentationEventPending.store(
                    true, std::memory_order_release);
            }
            if (presentedAt.time_since_epoch().count() != 0) {
                ++self->statsSnapshot.presented;
                self->diagnosticVideoCorrelatedPresented.fetch_add(
                    1, std::memory_order_relaxed);
            }
        }
    }
#else
    void eventThreadMain()
    {
        std::unique_lock<std::mutex> lock(mutex);
        eventCv.wait(lock, [this]() { return eventStopRequested; });
    }

    void threadMain()
    {
        setReady(false, "build-disabled");
    }
#endif

    mutable std::mutex mutex;
    std::condition_variable cv;
    std::condition_variable eventCv;
    std::condition_variable readyCv;
    std::thread thread;
    std::thread eventThread;
    std::thread::id controlThreadId{};
    AvBackendOptions options;
    std::deque<Command> commands;
    std::deque<QueuedEvent> queuedEvents;
    std::uint64_t commandBytes = 0;
    bool stopRequested = false;
    bool eventStopRequested = false;
    bool ready = false;
    bool startSucceeded = false;
    bool runningFlag = false;
    bool fatal = false;
    std::string failure;
    std::uint64_t epoch = 0;
    std::optional<EncodedStreamKey> videoKey;
    std::optional<EncodedStreamKey> audioKey;
    std::optional<EncodedMediaDescriptor> videoDescriptor;
    std::optional<EncodedMediaDescriptor> audioDescriptor;
    std::uint64_t recoveryTokenCounter = 0;
    AvBackendStats statsSnapshot;

#if NEARCAST_ENABLE_HID_GSTREAMER
    GstElement* pipeline = nullptr;
    GMainContext* mainContext = nullptr;
    GstBus* bus = nullptr;
    GstElement* videoSrc = nullptr;
    GstElement* videoParse = nullptr;
    GstElement* videoDec = nullptr;
    GstElement* videoRate = nullptr;
    GstElement* videoQueue = nullptr;
    GstElement* videoConvert = nullptr;
    GstElement* videoSink = nullptr;
    GstElement* audioSrc = nullptr;
    GstElement* audioQueue = nullptr;
    GstElement* audioParse = nullptr;
    GstElement* audioDec = nullptr;
    GstElement* audioConvert = nullptr;
    GstElement* audioResample = nullptr;
    GstElement* audioOutputConvert = nullptr;
    GstElement* audioOutputCaps = nullptr;
    GstElement* audioVolume = nullptr;
    GstElement* audioSink = nullptr;
    std::string audioSinkFactory;
    std::string audioSinkDevice;
    std::string audioSinkDeviceName;
    GstCaps* rawCaps = nullptr;
    GstPad* decodedPadRef = nullptr;
    GstPad* sinkPadRef = nullptr;
    GstPad* audioDecodedPadRef = nullptr;
    GstPad* audioSinkPadRef = nullptr;
    gulong decodedProbeId = 0;
    gulong sinkProbeId = 0;
    gulong audioDecodedProbeId = 0;
    gulong audioSinkProbeId = 0;
    gulong videoRateInputProbeId = 0;
    gulong videoRateOutputProbeId = 0;
    gulong presentHandlerId = 0;
    std::deque<PendingTimestamp> pendingTimestamps;
    std::deque<PendingTimestamp> presentReady;
    // The existing HID HWND only needs the first actual present for a stream
    // to become visible. Subsequent cadence is taken from atomic backend
    // counters, so do not enqueue a product event from every sink callback.
    bool presentationNotifiedForStream = false;
    // Present callbacks only publish a small atomic notification. The control
    // thread turns it into the first Presented BackendEvent, so a mutex/queue
    // allocation can never stall the D3D11 sink task.
    std::atomic<bool> presentationEventPending{false};
    std::atomic<std::uint64_t> presentationEventCursor{0};
    std::atomic<std::uint64_t> presentationEventQueueAgeMs{0};
    bool anchorValid = false;
    bool anchorResetPending = false;
    // Keys applied by the control thread in command order. Public desired
    // keys can already point at a queued replacement Open and therefore are
    // not valid for deciding when a Close resets the shared source anchor.
    std::optional<EncodedStreamKey> appliedVideoKey;
    std::optional<EncodedStreamKey> appliedAudioKey;
    std::uint64_t sourceAnchorUs = 0;
    GstClockTime gstAnchorRunningNs = 0;
    bool audioClockActive = false;
    AudioPlaybackClockStats audioClockSnapshot;
    // Audio-master diagnostics are anchored at the first audio AU, not at
    // whichever branch happened to establish the shared A/V source anchor.
    // Both pairs still live on the same pipeline clock; this local pair only
    // preserves the documented "first PCM write" semantics when video starts
    // earlier (or later) than audio.
    bool audioAnchorValid = false;
    std::uint64_t audioAnchorSourceUs = 0;
    GstClockTime audioAnchorRunningNs = 0;
    // Continuous AAC playback timeline. Device-mapped PTS is the primary
    // sink-facing clock; the helper applies only bounded live-point correction
    // when a host queue has made a packet stale or implausibly future-dated.
    AudioPtsTimeline audioPtsTimeline;
    std::chrono::steady_clock::time_point lastAudioPtsClockSampleAt{};
    bool audioDiscontinuityPending = false;
    AudioBranchRecoveryState audioRecoveryState;
    PipelinePlayingWatchdog pipelinePlayingWatchdog;
    std::uint32_t audioSampleRate = 48000;
    std::string audioTransportFormat = "adts";
    std::uint32_t appliedAudioDelayMs = 0;
    // Source encoder rate copied from the lifecycle descriptor.  It is
    // distinct from the optional downstream render-cap policy.
    std::uint32_t sourceVideoFrameRate = 0;
    std::size_t decodedVideoQueueCapacity = 2;
    bool negotiatedVideoCapsRecorded = false;
    bool d3d11DeviceRecorded = false;
    bool sinkD3d11DeviceValidated = false;
    // Retained only after first-surface validation. The control thread uses
    // it for low-frequency device-removed checks so the present callback
    // never calls into D3D11 diagnostics.
    Microsoft::WRL::ComPtr<ID3D11Device> diagnosticD3d11Device;
    std::int64_t expectedAdapterLuid = 0;
    std::uint64_t lastVideoSourceTimestampUs = 0;
    std::uint64_t lastVideoDurationNs = 0;
    bool lastVideoTimestampValid = false;
    GstClockTime lastVideoPtsForOrdering = GST_CLOCK_TIME_NONE;
    bool lastVideoPtsOrderingValid = false;
    bool videoSpsSeen = false;
    bool videoPpsSeen = false;
    // First-surface diagnostics are captured by streaming probes with a
    // try-lock and consumed/released by the private control thread.  The
    // probes never perform DXGI queries or wait for this mutex.
    GstBuffer* diagnosticDecodedBuffer = nullptr;
    GstBuffer* diagnosticSinkBuffer = nullptr;
    // Audio level samples use the same bounded try-lock handoff, but remain
    // separate from the video adapter-validation buffers.  A held sample is
    // at most one decoded and one sink PCM buffer per control interval.
    GstBuffer* diagnosticAudioDecodedPcmBuffer = nullptr;
    GstBuffer* diagnosticAudioSinkPcmBuffer = nullptr;
    // Streaming callbacks update only these relaxed atomics for diagnostics.
    // Rate windows and log formatting are sampled elsewhere and never add a
    // lock or allocation to the decode/present hot paths.
    std::atomic<std::uint64_t> diagnosticVideoInput{0};
    std::atomic<std::uint64_t> diagnosticVideoSubmitted{0};
    std::atomic<std::uint64_t> diagnosticVideoDecoded{0};
    std::atomic<std::uint64_t> diagnosticVideoSink{0};
    std::atomic<std::uint64_t> diagnosticAudioInput{0};
    std::atomic<std::uint64_t> diagnosticAudioSubmitted{0};
    std::atomic<std::uint64_t> diagnosticAudioDecoded{0};
    std::atomic<std::uint64_t> diagnosticAudioSink{0};
    std::atomic<std::uint64_t> diagnosticAudioPcmBuffers{0};
    std::atomic<std::uint64_t> diagnosticAudioPcmBytes{0};
    std::atomic<std::uint64_t> diagnosticAudioPcmFrames{0};
    std::atomic<std::uint64_t> diagnosticAudioPcmNonZeroBuffers{0};
    std::atomic<std::uint64_t> diagnosticAudioPcmZeroBuffers{0};
    std::atomic<std::uint64_t> diagnosticAudioPcmMaxAbsMilli{0};
    std::atomic<std::uint64_t> diagnosticAudioPcmRmsMilli{0};
    std::atomic<std::uint64_t> diagnosticAudioPcmPeakMilli{0};
    std::atomic<std::uint64_t> diagnosticAudioSinkPcmSampledBuffers{0};
    std::atomic<std::uint64_t> diagnosticAudioSinkPcmNonZeroBuffers{0};
    std::atomic<std::uint64_t> diagnosticAudioSinkPcmZeroBuffers{0};
    std::atomic<std::uint64_t> diagnosticAudioSinkPcmMaxAbsMilli{0};
    std::atomic<std::uint64_t> diagnosticAudioSinkPcmRmsMilli{0};
    std::atomic<std::uint64_t> diagnosticAudioSinkPcmPeakMilli{0};
    std::atomic<std::uint8_t> diagnosticAudioPcmFormat{
        static_cast<std::uint8_t>(DiagnosticPcmFormat::Unknown)};
    std::atomic<std::uint8_t> diagnosticAudioSinkPcmFormat{
        static_cast<std::uint8_t>(DiagnosticPcmFormat::Unknown)};
    std::atomic<std::uint32_t> diagnosticAudioPcmChannels{0};
    std::atomic<std::uint32_t> diagnosticAudioSinkPcmChannels{0};
    std::atomic<std::uint64_t> diagnosticAudioPtsBackward{0};
    std::atomic<std::uint64_t> diagnosticAudioPtsDiscontinuities{0};
    std::atomic<std::uint64_t> diagnosticAudioDeviceTimestampJumps{0};
    std::atomic<std::uint64_t> diagnosticAudioTimelineReanchors{0};
    std::atomic<std::int64_t> diagnosticAudioDevicePhaseErrorNs{0};
    std::atomic<std::uint64_t> diagnosticAudioBackpressure{0};
    // Inter-arrival observations are intentionally lock-free.  They make a
    // source/worker/sink burst distinguishable from a true missing packet,
    // without doing clock/caps queries or formatting on any media callback.
    std::atomic<std::uint64_t> diagnosticAudioInputLastTickUs{0};
    std::atomic<std::uint64_t> diagnosticAudioInputLastGapUs{0};
    std::atomic<std::uint64_t> diagnosticAudioInputMaxGapUs{0};
    std::atomic<std::uint64_t> diagnosticAudioSubmitLastTickUs{0};
    std::atomic<std::uint64_t> diagnosticAudioSubmitLastGapUs{0};
    std::atomic<std::uint64_t> diagnosticAudioSubmitMaxGapUs{0};
    std::atomic<std::uint64_t> diagnosticAudioDecodeLastTickUs{0};
    std::atomic<std::uint64_t> diagnosticAudioDecodeLastGapUs{0};
    std::atomic<std::uint64_t> diagnosticAudioDecodeMaxGapUs{0};
    std::atomic<std::uint64_t> diagnosticAudioSinkLastTickUs{0};
    std::atomic<std::uint64_t> diagnosticAudioSinkLastGapUs{0};
    std::atomic<std::uint64_t> diagnosticAudioSinkMaxGapUs{0};
    std::atomic<std::uint64_t> diagnosticAudioLastSourceTimestampUs{0};
    std::atomic<std::uint64_t> diagnosticAudioLastDevicePtsNs{0};
    std::atomic<std::uint64_t> diagnosticAudioLastPtsNs{0};
    std::atomic<std::uint64_t> diagnosticAudioLastDurationNs{0};
    std::atomic<std::uint64_t> diagnosticAudioLastPtsDeltaNs{0};
    std::atomic<std::uint64_t> diagnosticAudioLastPcmPtsNs{0};
    std::atomic<std::uint64_t> diagnosticAudioLastSinkPtsNs{0};
    std::atomic<std::uint64_t> diagnosticAudioLastPtsForOrdering{GST_CLOCK_TIME_NONE};
    std::atomic<std::uint64_t> diagnosticAudioLastSourceTimestampForOrdering{0};
    std::atomic<bool> diagnosticAudioLastSourceTimestampValid{false};
    std::atomic<bool> diagnosticAudioInputFirstLogged{false};
    std::atomic<std::uint64_t> diagnosticVideoCorrelatedPresented{0};
    std::atomic<std::uint64_t> diagnosticVideoPresented{0};
    std::atomic<std::uint64_t> diagnosticVideoCorrelationDropped{0};
    std::atomic<std::uint64_t> diagnosticVideoInputKeyframes{0};
    std::atomic<std::uint64_t> diagnosticVideoSubmittedKeyframes{0};
    std::atomic<std::uint64_t> diagnosticVideoDecodedKeyframes{0};
    std::atomic<std::uint64_t> diagnosticVideoSinkKeyframes{0};
    std::atomic<std::uint64_t> diagnosticVideoPresentedKeyframes{0};
    std::atomic<std::uint64_t> diagnosticVideoRateKeyframeIn{0};
    std::atomic<std::uint64_t> diagnosticVideoRateKeyframeOut{0};
    std::atomic<std::uint64_t> diagnosticVideoRateKeyframeDropped{0};
    std::atomic<std::uint64_t> diagnosticVideoRateIn{0};
    std::atomic<std::uint64_t> diagnosticVideoRateOut{0};
    std::atomic<std::uint64_t> diagnosticVideoRateDropped{0};
    std::atomic<std::uint64_t> diagnosticVideoTimestampClamps{0};
    std::atomic<std::uint64_t> diagnosticVideoUnsafeDiscontinuities{0};
    // Queue-order diagnostics are relaxed atomics so submit/pop/defer paths
    // never wait for the control-plane formatter. They are sampled only by
    // the low-frequency diagnostics log.
    std::atomic<std::uint64_t> diagnosticVideoQueueEnqueued{0};
    std::atomic<std::uint64_t> diagnosticVideoQueuePopped{0};
    std::atomic<std::uint64_t> diagnosticVideoQueueDeferred{0};
    std::atomic<std::uint64_t> diagnosticVideoQueueReordered{0};
    std::atomic<std::uint32_t> diagnosticVideoQueueLastEnqueueSeq{0};
    std::atomic<std::uint64_t> diagnosticVideoQueueLastEnqueueCursor{0};
    std::atomic<std::uint32_t> diagnosticVideoQueueLastPopSeq{0};
    std::atomic<std::uint64_t> diagnosticVideoQueueLastPopCursor{0};
    std::atomic<std::uint32_t> diagnosticVideoQueueLastDeferSeq{0};
    std::atomic<std::uint64_t> diagnosticVideoQueueLastDeferCursor{0};
    std::atomic<std::uint64_t> diagnosticLastVideoSourceTimestampUs{0};
    std::atomic<std::uint64_t> diagnosticLastVideoPtsNs{0};
    std::atomic<std::uint64_t> diagnosticLastVideoDurationNs{0};
    std::atomic<std::uint64_t> diagnosticLastSinkPtsNs{0};
    std::atomic<std::uint64_t> diagnosticLastPresentedPtsNs{0};
    std::atomic<std::uint64_t> diagnosticPipelineRunningTimeNs{0};
    std::atomic<std::uint32_t> videoPresentFps{0};
    std::atomic<std::uint64_t> videoRateLastOutputPts{GST_CLOCK_TIME_NONE};
    static constexpr std::size_t kSafeIdrPtsSlots = 32;
    std::array<std::atomic<std::uint64_t>, kSafeIdrPtsSlots> safeIdrPtsRing{};
    std::atomic<std::uint32_t> safeIdrPtsWrite{0};
    mutable std::mutex diagnosticRateMutex;
    mutable std::deque<DiagnosticRateSample> diagnosticRateSamples;
    std::chrono::steady_clock::time_point lastControlDiagnosticsAt{};
    std::chrono::steady_clock::time_point lastDiagnosticLogAt{};
    // One 25fps HID burst is normally about 8 access units. Keep two bursts
    // (roughly 650ms) downstream of decode so a synced sink can present them
    // at their device-clock cadence without treating burst delivery as a
    // render stall.
    static constexpr std::size_t kDecodedVideoBurstCapacity = 16;
    static constexpr GstClockTime kDecodedVideoBurstWindow = 650 * GST_MSECOND;
    static constexpr std::uint64_t kVideoAppSrcMaxBytes = 8ULL * 1024ULL * 1024ULL;
    // AAC AUs are normally about 100-200 bytes and represent 1024 samples
    // (about 21.3ms at 48kHz).  Forty-eight buffers gives the audio branch
    // approximately one second of protection against the HID transport's
    // observed 0.6-0.7s ingress gaps.
    static constexpr std::uint64_t kAudioAppSrcMaxBytes = 4ULL * 1024ULL * 1024ULL;
    static constexpr std::uint64_t kVideoAppSrcMaxBuffers = 4;
    static constexpr std::uint64_t kAudioAppSrcMaxBuffers = 48;
    static constexpr std::uint64_t kAudioQueueMaxBuffers = 48;
    static constexpr GstClockTime kAudioQueueMaxTime = GST_SECOND;
    static constexpr std::uint64_t kMaxCommandBytes = 8ULL * 1024ULL * 1024ULL;
    static constexpr std::size_t kMaxCommandCount = 64;
    // Keep at most a few encoded video AUs in the backend command queue. The
    // remainder stays in MediaCore, where safe-IDR catch-up can discard old
    // P-frames without letting the Gst control thread accumulate seconds of
    // stale timestamps.
    static constexpr std::size_t kMaxPendingVideoCommands = 3;
    // Admission reserve for video while audio is waiting on WASAPI.
    static constexpr std::size_t kVideoCommandReserveSlots = 16;
    static constexpr std::uint64_t kVideoCommandReserveBytes = 4ULL * 1024ULL * 1024ULL;
#else
    static constexpr std::uint64_t kMaxCommandBytes = 1;
    static constexpr std::size_t kMaxCommandCount = 1;
    static constexpr std::size_t kMaxPendingVideoCommands = 1;
    static constexpr std::size_t kVideoCommandReserveSlots = 0;
    static constexpr std::uint64_t kVideoCommandReserveBytes = 0;
#endif
};

GStreamerAvBackend::GStreamerAvBackend()
    : impl_(std::make_shared<Impl>())
{
}

GStreamerAvBackend::~GStreamerAvBackend()
{
    impl_->stop(true);
}

bool GStreamerAvBackend::start(const AvBackendOptions& options, std::string& failureReason)
{
    return impl_->start(options, failureReason);
}

void GStreamerAvBackend::stop()
{
    impl_->stop(false);
}

bool GStreamerAvBackend::running() const
{
    return impl_->running();
}

void GStreamerAvBackend::openStream(const EncodedMediaDescriptor& descriptor)
{
    impl_->openStream(descriptor);
}

SubmitResult GStreamerAvBackend::submit(EncodedMediaKind kind, const EncodedMediaChunk& chunk)
{
    return impl_->submit(kind, chunk);
}

void GStreamerAvBackend::closeStream(
    EncodedMediaKind kind, const EncodedStreamKey& streamKey)
{
    impl_->closeStream(kind, streamKey);
}

void GStreamerAvBackend::closeStream(EncodedMediaKind kind, std::uint32_t streamId)
{
    impl_->closeStream(kind, streamId);
}

void GStreamerAvBackend::setMuted(bool muted)
{
    impl_->setMuted(muted);
}

void GStreamerAvBackend::setMaxVideoPresentFps(std::uint32_t fps)
{
    impl_->setFps(fps);
}

void GStreamerAvBackend::setAudioDelayMs(std::uint32_t delayMs)
{
    impl_->setAudioDelay(delayMs);
}

void GStreamerAvBackend::resetAudioPipeline(
    std::uint32_t streamId, std::string_view reason)
{
    impl_->resetAudioPipeline(streamId, reason);
}

AudioPlaybackClockStats GStreamerAvBackend::audioPlaybackClockStats() const
{
    return impl_->audioPlaybackClockStats();
}

AvBackendStats GStreamerAvBackend::stats() const
{
    return impl_->stats();
}

} // namespace nearcast::media::gstreamer
