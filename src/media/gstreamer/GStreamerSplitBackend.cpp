#include "media/gstreamer/GStreamerAvBackend.h"

#include "media/gstreamer/GStreamerAudioCaps.h"
#include "media/gstreamer/GStreamerAudioRecoveryPolicy.h"
#include "media/gstreamer/GStreamerRuntime.h"
#include "media/gstreamer/HidGstAudioClockDiscipline.h"
#include "media/gstreamer/HidGstSessionClock.h"
#include "media/gstreamer/HidGstSplitPolicy.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>

#ifndef NEARCAST_ENABLE_HID_GSTREAMER
#define NEARCAST_ENABLE_HID_GSTREAMER 0
#endif

#if NEARCAST_ENABLE_HID_GSTREAMER
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <propkey.h>
#include <devpkey.h>
#include <dxgi1_4.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <gst/app/gstappsrc.h>
#include <gst/audio/gstaudiobasesink.h>
#include <gst/audio/streamvolume.h>
#include <gst/gst.h>
#include <gst/video/videooverlay.h>
#endif

namespace nearcast::media::gstreamer {
namespace {

constexpr std::size_t kCorrelationSlots = 256;
constexpr auto kStatusInterval = std::chrono::milliseconds(500);

double smoothedRate(double previous, double current, bool initialized)
{
    constexpr double kPreviousWeight = 0.70;
    return initialized
        ? previous * kPreviousWeight + current * (1.0 - kPreviousWeight)
        : current;
}

std::uint64_t sourceTimestampUs(const EncodedMediaChunk& chunk)
{
    return chunk.sourceTimestampValid || chunk.sourceTimestampUs != 0
        ? chunk.sourceTimestampUs
        : chunk.cursor;
}

bool sameKey(const EncodedStreamKey& lhs, const EncodedStreamKey& rhs)
{
    return lhs.sessionId == rhs.sessionId && lhs.streamId == rhs.streamId &&
        lhs.generation == rhs.generation;
}

std::uint64_t sessionHash(const EncodedStreamKey& key)
{
    return static_cast<std::uint64_t>(std::hash<std::string>{}(key.sessionId));
}

std::uint64_t steadyTickNs()
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::chrono::steady_clock::time_point steadyTimeFromTick(std::uint64_t tick)
{
    return std::chrono::steady_clock::time_point{std::chrono::nanoseconds(tick)};
}

void updateMaximum(std::atomic<std::uint64_t>& target, std::uint64_t value)
{
    auto observed = target.load(std::memory_order_relaxed);
    while (observed < value && !target.compare_exchange_weak(
        observed, value, std::memory_order_relaxed, std::memory_order_relaxed)) {
    }
}

void recordGap(
    std::atomic<std::uint64_t>& previousTick,
    std::atomic<std::uint64_t>& lastGapUs,
    std::atomic<std::uint64_t>& maxGapUs)
{
    const auto now = steadyTickNs();
    const auto previous = previousTick.exchange(now, std::memory_order_relaxed);
    if (previous == 0 || now <= previous) {
        return;
    }
    const auto gap = (now - previous) / 1000ULL;
    lastGapUs.store(gap, std::memory_order_relaxed);
    updateMaximum(maxGapUs, gap);
}

#if NEARCAST_ENABLE_HID_GSTREAMER

const char* stateName(GstState state)
{
    switch (state) {
    case GST_STATE_NULL: return "NULL";
    case GST_STATE_READY: return "READY";
    case GST_STATE_PAUSED: return "PAUSED";
    case GST_STATE_PLAYING: return "PLAYING";
    default: return "UNKNOWN";
    }
}

bool hasProperty(GObject* object, const char* property)
{
    return object != nullptr && property != nullptr &&
        g_object_class_find_property(G_OBJECT_GET_CLASS(object), property) != nullptr;
}

bool enumPropertySupports(GObject* object, const char* property, const char* nick)
{
    if (object == nullptr || property == nullptr || nick == nullptr) return false;
    auto* spec = g_object_class_find_property(G_OBJECT_GET_CLASS(object), property);
    if (spec == nullptr || !G_TYPE_IS_ENUM(G_PARAM_SPEC_VALUE_TYPE(spec))) return false;
    auto* enumClass = G_ENUM_CLASS(g_type_class_ref(G_PARAM_SPEC_VALUE_TYPE(spec)));
    if (enumClass == nullptr) return false;
    bool supported = false;
    for (guint index = 0; index < enumClass->n_values; ++index) {
        const auto& value = enumClass->values[index];
        if (value.value_nick != nullptr && std::string_view(value.value_nick) == nick) {
            supported = true;
            break;
        }
    }
    g_type_class_unref(enumClass);
    return supported;
}

bool hasSignal(GObject* object, const char* signal)
{
    return object != nullptr && signal != nullptr &&
        g_signal_lookup(signal, G_OBJECT_TYPE(object)) != 0;
}

void setBooleanIfPresent(GObject* object, const char* property, gboolean value)
{
    if (hasProperty(object, property)) {
        g_object_set(object, property, value, nullptr);
    }
}

std::string capsText(GstPad* pad)
{
    if (pad == nullptr) {
        return {};
    }
    GstCaps* caps = gst_pad_get_current_caps(pad);
    if (caps == nullptr) {
        return {};
    }
    gchar* raw = gst_caps_to_string(caps);
    std::string result = raw == nullptr ? std::string{} : std::string(raw);
    if (raw != nullptr) {
        g_free(raw);
    }
    gst_caps_unref(caps);
    return result;
}

std::string gstErrorText(GstMessage* message)
{
    if (message == nullptr) {
        return "unknown-gstreamer-error";
    }
    GError* error = nullptr;
    gchar* debug = nullptr;
    gst_message_parse_error(message, &error, &debug);
    std::ostringstream out;
    const auto* source = GST_MESSAGE_SRC(message);
    if (source != nullptr && GST_OBJECT_NAME(source) != nullptr) {
        out << GST_OBJECT_NAME(source) << ':';
    }
    out << (error != nullptr && error->message != nullptr
        ? error->message : "unknown-gstreamer-error");
    if (debug != nullptr && debug[0] != '\0') {
        out << " debug=" << debug;
    }
    if (error != nullptr) {
        g_error_free(error);
    }
    g_free(debug);
    return out.str();
}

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
            CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, result.data(), required,
            nullptr, nullptr) == 0) {
        return {};
    }
    result.resize(static_cast<std::size_t>(required - 1));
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
        const auto enumerated = factory->EnumAdapters1(index, &adapter);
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
    std::ostringstream out;
    out << adapter.name << " index=" << adapter.index << " luid=0x"
        << std::hex << std::uppercase << static_cast<std::uint64_t>(adapter.luid)
        << std::dec << " dedicatedMiB="
        << adapter.dedicatedVideoBytes / (1024ULL * 1024ULL)
        << " sharedMiB=" << adapter.sharedSystemBytes / (1024ULL * 1024ULL)
        << " budgetMiB=" << adapter.budgetBytes / (1024ULL * 1024ULL)
        << " usageMiB=" << adapter.currentUsageBytes / (1024ULL * 1024ULL);
    return out.str();
}

struct DefaultRenderEndpoint {
    std::string id;
    std::string friendlyName;
};

std::optional<DefaultRenderEndpoint> queryDefaultRenderEndpoint()
{
    const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitialize = SUCCEEDED(initialized);
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    Microsoft::WRL::ComPtr<IMMDevice> device;
    if (FAILED(CoCreateInstance(
            __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
            IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))) {
        if (uninitialize) CoUninitialize();
        return std::nullopt;
    }
    LPWSTR rawId = nullptr;
    if (FAILED(device->GetId(&rawId)) || rawId == nullptr) {
        if (rawId != nullptr) CoTaskMemFree(rawId);
        if (uninitialize) CoUninitialize();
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
    if (uninitialize) CoUninitialize();
    return result.id.empty() ? std::nullopt
                             : std::optional<DefaultRenderEndpoint>{std::move(result)};
}

class DefaultRenderEndpointNotifier final : public IMMNotificationClient {
public:
    DefaultRenderEndpointNotifier(
        std::atomic<std::uint64_t>& generation,
        std::condition_variable& wakeup)
        : generation_(generation), wakeup_(wakeup)
    {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override
    {
        if (object == nullptr) return E_POINTER;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMMNotificationClient)) {
            *object = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return refs_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const auto refs = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (refs == 0) delete this;
        return refs;
    }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(
        EDataFlow flow, ERole, LPCWSTR) override
    {
        if (flow == eRender) signal();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD newState) override
    {
        if ((newState & (DEVICE_STATE_DISABLED | DEVICE_STATE_NOTPRESENT |
                         DEVICE_STATE_UNPLUGGED)) != 0) {
            signal();
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override
    {
        signal();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(
        LPCWSTR, const PROPERTYKEY) override
    {
        return S_OK;
    }

private:
    void signal()
    {
        generation_.fetch_add(1, std::memory_order_release);
        wakeup_.notify_all();
    }

    std::atomic<ULONG> refs_{1};
    std::atomic<std::uint64_t>& generation_;
    std::condition_variable& wakeup_;
};

void releaseUnparented(GstElement*& element)
{
    if (element != nullptr && GST_OBJECT_PARENT(element) == nullptr) {
        gst_object_unref(element);
    }
    element = nullptr;
}

#endif

} // namespace

struct GStreamerAvBackend::Impl : std::enable_shared_from_this<GStreamerAvBackend::Impl> {
    struct QueuedEvent {
        BackendEvent event;
    };

#if NEARCAST_ENABLE_HID_GSTREAMER
    struct HidGstVideoRenderer;
    struct HidGstAudioRenderer;
#endif

    bool start(const AvBackendOptions& next, std::string& failureReason);
    void stop(bool detachEventThread);
    bool running() const;
    void openStream(const EncodedMediaDescriptor& descriptor);
    SubmitResult submit(EncodedMediaKind kind, const EncodedMediaChunk& chunk);
    void closeStream(EncodedMediaKind kind, const EncodedStreamKey& key);
    void closeStream(EncodedMediaKind kind, std::uint32_t streamId);
    void setMuted(bool muted);
    void setFps(std::uint32_t fps);
    void setAudioDelay(std::uint32_t delayMs);
    void resetAudio(std::uint32_t streamId, std::string_view reason);
    void beginBoundary(std::uint64_t boundaryEpoch,
                       std::string_view reason,
                       std::uint64_t cursorUs);
    void resetVideoBranch(std::uint64_t boundaryEpoch);
    void resetAudioBranch(std::uint64_t boundaryEpoch);
    void completeBoundary(std::uint64_t boundaryEpoch);
    bool audioRecoveryPending() const;
    bool audioCatchUpRequested() const;

    void markFatal(
        std::string reason,
        const EncodedStreamKey& key,
        std::uint64_t expectedSessionSerial = 0,
        std::uint64_t expectedHandoffEpoch = 0)
    {
        std::lock_guard<std::mutex> fenceLock(fatalFenceMutex);
        if ((expectedSessionSerial != 0 || expectedHandoffEpoch != 0) &&
            !hidGstFenceMatches(
                expectedSessionSerial,
                expectedHandoffEpoch,
                sessionSerial.load(std::memory_order_acquire),
                handoffEpoch.load(std::memory_order_acquire))) {
            return;
        }
        bool expected = false;
        if (!fatal.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            return;
        }
        runningFlag.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            failure = reason;
        }
        enqueueEvent(
            BackendEventKind::Error, key, 0, 0, std::move(reason), 0,
            std::chrono::steady_clock::now(), expectedSessionSerial,
            expectedHandoffEpoch);
    }

    void enqueueEvent(
        BackendEventKind kind,
        const EncodedStreamKey& key,
        std::uint64_t cursor,
        std::uint64_t queueAgeMs,
        std::string reason,
        std::uint64_t recoveryToken,
        std::chrono::steady_clock::time_point observedAt,
        std::uint64_t eventSessionSerial = 0,
        std::uint64_t eventHandoffEpoch = 0)
    {
        BackendEvent event;
        event.kind = kind;
        event.pipelineEpoch = epoch;
        event.handoffEpoch = eventHandoffEpoch != 0
            ? eventHandoffEpoch
            : handoffEpoch.load(std::memory_order_acquire);
        event.sessionSerial = eventSessionSerial != 0
            ? eventSessionSerial
            : sessionSerial.load(std::memory_order_acquire);
        event.streamKey = key;
        event.generation = key.generation;
        event.recoveryToken = recoveryToken;
        event.cursor = cursor;
        event.queueAge = std::chrono::milliseconds(queueAgeMs);
        event.observedAt = observedAt;
        event.reason = std::move(reason);
        {
            std::lock_guard<std::mutex> lock(eventMutex);
            if (eventStop && kind != BackendEventKind::Error) return;
            events.push_back(QueuedEvent{std::move(event)});
        }
        eventCv.notify_one();
    }

    void eventThreadMain()
    {
        for (;;) {
            QueuedEvent queued;
            {
                std::unique_lock<std::mutex> lock(eventMutex);
                eventCv.wait(lock, [this]() { return eventStop || !events.empty(); });
                if (events.empty() && eventStop) break;
                queued = std::move(events.front());
                events.pop_front();
            }
            // The event may have waited in the dispatcher while a boundary
            // advanced either fence.  Equality (rather than a monotonic
            // greater-than check) is required: an old event must never be
            // allowed to bootstrap or advance the replacement session.
            if (!hidGstFenceMatches(
                    queued.event.sessionSerial, queued.event.handoffEpoch,
                    sessionSerial.load(std::memory_order_acquire),
                    handoffEpoch.load(std::memory_order_acquire))) {
                continue;
            }
            if (options.eventCallback) options.eventCallback(std::move(queued.event));
        }
    }

    AudioPlaybackClockStats audioClockStats() const;
    AvBackendStats stats() const;

    void log(std::string_view line) const
    {
        if (options.log) options.log(line);
    }

    AvBackendOptions options;
    std::uint64_t epoch = 0;
    // A/V branches share the same GstSystemClock and a read-only session phase
    // map. Each branch still owns its pipeline base-time, queue and recovery;
    // only the device-cursor -> absolute-clock mapping is shared.
    // Sole session-level device-cursor -> GstSystemClock mapper.  Branches
    // keep their own anchor/recovery state, but never recreate this mapping.
    HidGstSessionClock sessionPhaseClock{300};
    std::atomic<std::uint64_t> latestVideoCursorUs{0};
    std::atomic<std::uint64_t> latestVideoTickNs{0};
    std::atomic<std::uint64_t> latestVideoSessionSerial{0};
    std::atomic<std::uint64_t> sessionSerial{1};
    std::atomic<std::uint64_t> handoffEpoch{1};
    std::atomic<std::uint64_t> lastProductBoundaryEpoch{0};
    std::atomic<bool> runningFlag{false};
    std::atomic<bool> fatal{false};
    mutable std::mutex stateMutex;
    // Serialize lifecycle transitions as one A/V operation. Submit remains
    // independent; renderer-side fence checks reject an AU racing a reset.
    mutable std::mutex lifecycleMutex;
    // Fatal callbacks run on private Gst control threads, so they must not
    // take lifecycleMutex (stop() holds it while joining those threads).
    // This mutex serializes the fatal fence check/CAS with fence mutations.
    mutable std::mutex fatalFenceMutex;
    std::optional<EncodedStreamKey> videoKey;
    std::optional<EncodedStreamKey> audioKey;
    std::string currentSession;
    // beginBoundary already creates the replacement session fence and queues
    // both branch resets. The first Open after that boundary must attach to
    // the existing fence instead of treating the temporarily empty key set as
    // another session and resetting both pipelines a second time.
    std::uint64_t boundaryOpenSerial = 0;
    std::string failure;

    mutable std::mutex eventMutex;
    std::condition_variable eventCv;
    std::deque<QueuedEvent> events;
    bool eventStop = true;
    std::thread eventThread;

    void resetSessionPhase(std::uint32_t delayMs, std::uint64_t serial)
    {
        sessionPhaseClock.reset(delayMs, serial);
    }

 #if NEARCAST_ENABLE_HID_GSTREAMER
    bool ensureSessionPhase(
        std::uint64_t sourceUs,
        std::uint64_t expectedSessionSerial,
        std::uint64_t expectedHandoffEpoch)
    {
        if (sharedClock == nullptr || expectedSessionSerial == 0 ||
            expectedHandoffEpoch == 0) {
            return false;
        }
        const auto currentSerial = sessionSerial.load(std::memory_order_acquire);
        const auto currentHandoff = handoffEpoch.load(std::memory_order_acquire);
        if (!hidGstFenceMatches(
                expectedSessionSerial, expectedHandoffEpoch,
                currentSerial, currentHandoff)) {
            return false;
        }
        // An already anchored mapper still belongs to one specific product
        // session.  Do not accept a branch admission that races a reset and
        // happens to observe the replacement mapper as already anchored.
        if (sessionPhaseClock.anchored() &&
            sessionPhaseClock.sessionSerial() != expectedSessionSerial) {
            return false;
        }
        if (sessionPhaseClock.anchored()) {
            return hidGstFenceMatches(
                expectedSessionSerial, expectedHandoffEpoch,
                sessionSerial.load(std::memory_order_acquire),
                handoffEpoch.load(std::memory_order_acquire));
        }
        const auto now = gst_clock_get_time(sharedClock);
        const auto absolute = sessionPhaseClock.absoluteTargetNs(
            sourceUs, now, expectedSessionSerial);
        if (absolute == HidGstSessionClock::kNoTime) return false;
        return hidGstFenceMatches(
            expectedSessionSerial, expectedHandoffEpoch,
            sessionSerial.load(std::memory_order_acquire),
            handoffEpoch.load(std::memory_order_acquire));
    }
 #endif

#if NEARCAST_ENABLE_HID_GSTREAMER
    GstClock* sharedClock = nullptr;
    std::shared_ptr<HidGstVideoRenderer> video;
    std::shared_ptr<HidGstAudioRenderer> audio;
#endif
};

#if NEARCAST_ENABLE_HID_GSTREAMER

struct GStreamerAvBackend::Impl::HidGstVideoRenderer final
    : std::enable_shared_from_this<GStreamerAvBackend::Impl::HidGstVideoRenderer> {
    enum class ControlKind {
        SessionReset, BoundaryReset, Open, Close, SetFps
    };
    struct Control {
        ControlKind kind = ControlKind::Open;
        EncodedMediaDescriptor descriptor;
        EncodedStreamKey key;
        std::string sessionId;
        std::uint32_t value = 0;
        std::uint64_t sessionSerial = 0;
        std::uint64_t handoffEpoch = 0;
        std::uint64_t boundaryEpoch = 0;
        std::string reason;
    };
    struct Submission {
        EncodedMediaChunk chunk;
        std::uint64_t enqueuedTickNs = 0;
        std::uint64_t sessionSerial = 0;
        std::uint64_t handoffEpoch = 0;
    };
    struct CorrelationSlot {
        std::atomic<std::uint64_t> pts{GST_CLOCK_TIME_NONE};
        std::atomic<std::uint64_t> sessionSerial{0};
        std::atomic<std::uint64_t> handoffEpoch{0};
        std::atomic<std::uint64_t> session{0};
        std::atomic<std::uint64_t> generation{0};
        std::atomic<std::uint64_t> streamId{0};
        std::atomic<std::uint64_t> cursor{0};
        std::atomic<std::uint64_t> submittedTickNs{0};
        std::atomic<std::uint64_t> decodedTickNs{0};
        std::atomic<bool> keyframe{false};
    };
    struct PresentSlot {
        std::atomic<std::uint64_t> sequence{0};
        std::atomic<std::uint64_t> sessionSerial{0};
        std::atomic<std::uint64_t> handoffEpoch{0};
        std::atomic<std::uint64_t> session{0};
        std::atomic<std::uint64_t> generation{0};
        std::atomic<std::uint64_t> streamId{0};
        std::atomic<std::uint64_t> cursor{0};
        std::atomic<std::uint64_t> pts{0};
        std::atomic<std::uint64_t> submittedTickNs{0};
        std::atomic<std::uint64_t> decodedTickNs{0};
        std::atomic<std::uint64_t> observedTickNs{0};
        std::atomic<bool> keyframe{false};
    };

    explicit HidGstVideoRenderer(Impl* ownerIn) : owner(ownerIn) {}
    ~HidGstVideoRenderer() { stop(); }

    bool start(std::string& reason)
    {
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            stopping = false;
            ready = false;
            started = false;
            startFailure.clear();
        }
        auto self = shared_from_this();
        worker = std::thread([self = std::move(self)]() { self->threadMain(); });
        std::unique_lock<std::mutex> lock(queueMutex);
        readyCv.wait(lock, [this]() { return ready; });
        if (!started) {
            reason = startFailure.empty() ? "video-pipeline-start-failed" : startFailure;
            lock.unlock();
            stop();
            return false;
        }
        return true;
    }

    void stop()
    {
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            stopping = true;
            started = false;
            controls.clear();
            submissions.clear();
            queuedBytes = 0;
        }
        queueCv.notify_all();
        if (worker.joinable() && worker.get_id() != std::this_thread::get_id()) {
            worker.join();
        }
    }

    void resetSession(std::string sessionId)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        const auto serial = owner->sessionSerial.load(std::memory_order_acquire);
        const auto handoff = owner->handoffEpoch.load(std::memory_order_acquire);
        purgeStaleLifecycleControlsLocked(serial, handoff);
        Control control;
        control.kind = ControlKind::SessionReset;
        control.sessionId = std::move(sessionId);
        control.sessionSerial = serial;
        control.handoffEpoch = handoff;
        controls.push_back(std::move(control));
        submissions.clear();
        queuedBytes = 0;
        admissionKey.reset();
        admissionSessionSerial = 0;
        admissionHandoffEpoch = 0;
        queueCv.notify_one();
    }

    void boundaryReset(std::uint64_t boundaryEpoch, std::uint64_t serial,
                       std::string reason)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        const auto handoff = owner->handoffEpoch.load(std::memory_order_acquire);
        purgeStaleLifecycleControlsLocked(serial, handoff);
        submissions.clear();
        queuedBytes = 0;
        admissionSessionSerial = serial;
        admissionHandoffEpoch = handoff;
        Control control;
        control.kind = ControlKind::BoundaryReset;
        control.boundaryEpoch = boundaryEpoch;
        control.sessionSerial = serial;
        control.handoffEpoch = admissionHandoffEpoch;
        control.reason = std::move(reason);
        controls.push_front(std::move(control));
        queueCv.notify_one();
    }

    void open(const EncodedMediaDescriptor& descriptor)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        admissionKey = descriptor.key;
        admissionSessionSerial = owner->sessionSerial.load(std::memory_order_acquire);
        admissionHandoffEpoch = owner->handoffEpoch.load(std::memory_order_acquire);
        submissions.erase(
            std::remove_if(submissions.begin(), submissions.end(),
                [&descriptor](const Submission& item) {
                    return !sameKey(item.chunk.key, descriptor.key);
                }), submissions.end());
        queuedBytes = 0;
        for (const auto& item : submissions) queuedBytes += item.chunk.data.size();
        Control control;
        control.kind = ControlKind::Open;
        control.descriptor = descriptor;
        control.sessionSerial = admissionSessionSerial;
        control.handoffEpoch = admissionHandoffEpoch;
        controls.push_back(std::move(control));
        queueCv.notify_one();
    }

    void close(const EncodedStreamKey& key)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        const auto serial = owner->sessionSerial.load(std::memory_order_acquire);
        const auto handoff = owner->handoffEpoch.load(std::memory_order_acquire);
        if (admissionKey.has_value() && sameKey(*admissionKey, key)) admissionKey.reset();
        admissionSessionSerial = 0;
        admissionHandoffEpoch = 0;
        for (auto it = submissions.begin(); it != submissions.end();) {
            if (sameKey(it->chunk.key, key)) {
                queuedBytes -= std::min<std::uint64_t>(queuedBytes, it->chunk.data.size());
                it = submissions.erase(it);
            } else {
                ++it;
            }
        }
        Control control;
        control.kind = ControlKind::Close;
        control.key = key;
        control.sessionSerial = serial;
        control.handoffEpoch = handoff;
        controls.push_back(std::move(control));
        queueCv.notify_one();
    }

    SubmitResult submit(const EncodedMediaChunk& chunk)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        if (stopping || !started) return SubmitResult::Stopped;
        if (!admissionKey.has_value() || !sameKey(*admissionKey, chunk.key)) {
            return SubmitResult::Stale;
        }
        if (chunk.data.empty()) return SubmitResult::Rejected;
        // Anchor the shared phase map only after this branch has admitted the
        // complete stream/fence.  An old callback must not seed a replacement
        // session's clock before the renderer can reject it.
        if (!hidGstFenceMatches(
                admissionSessionSerial, admissionHandoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) {
            return SubmitResult::Stale;
        }
        if (!owner->ensureSessionPhase(
                sourceTimestampUs(chunk), admissionSessionSerial,
                admissionHandoffEpoch)) {
            return SubmitResult::Stale;
        }
        const auto bytes = static_cast<std::uint64_t>(chunk.data.size());
        if (hidGstBranchQueueWouldBlock(
                submissions.size(), queuedBytes, bytes,
                kHidGstVideoQueueBuffers, kHidGstVideoQueueBytes)) {
            backpressure.fetch_add(1, std::memory_order_relaxed);
            return SubmitResult::WouldBlock;
        }
        submissions.push_back(Submission{
            chunk, steadyTickNs(), admissionSessionSerial, admissionHandoffEpoch});
        queuedBytes += bytes;
        input.fetch_add(1, std::memory_order_relaxed);
        if (hasFlag(chunk.flags, EncodedMediaChunkFlag::KeyFrame)) {
            inputKeyframes.fetch_add(1, std::memory_order_relaxed);
        }
        queueCv.notify_one();
        return SubmitResult::Submitted;
    }

    void setFps(std::uint32_t fps)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        Control control;
        control.kind = ControlKind::SetFps;
        control.value = fps;
        control.handoffEpoch = owner->handoffEpoch.load(std::memory_order_acquire);
        controls.push_back(std::move(control));
        queueCv.notify_one();
    }

    void fillStats(AvBackendStats& out) const
    {
        out.videoInput = input.load(std::memory_order_relaxed);
        out.videoSubmitted = submitted.load(std::memory_order_relaxed);
        out.videoDecoded = decoded.load(std::memory_order_relaxed);
        out.videoSink = sink.load(std::memory_order_relaxed);
        out.videoCorrelatedPresented = correlatedPresented.load(std::memory_order_relaxed);
        out.videoPresented = presented.load(std::memory_order_relaxed);
        out.videoInputKeyframes = inputKeyframes.load(std::memory_order_relaxed);
        out.videoSubmittedKeyframes = submittedKeyframes.load(std::memory_order_relaxed);
        out.videoDecodedKeyframes = decodedKeyframes.load(std::memory_order_relaxed);
        out.videoSinkKeyframes = sinkKeyframes.load(std::memory_order_relaxed);
        out.videoPresentedKeyframes = presentedKeyframes.load(std::memory_order_relaxed);
        out.videoTimestampClamps = timestampClamps.load(std::memory_order_relaxed);
        out.videoCorrelationDropped = correlationDropped.load(std::memory_order_relaxed);
        out.qos += qos.load(std::memory_order_relaxed);
        out.inputFps = inputRate.load(std::memory_order_relaxed);
        out.submitFps = submitRate.load(std::memory_order_relaxed);
        out.decodeFps = decodeRate.load(std::memory_order_relaxed);
        out.sinkFps = sinkRate.load(std::memory_order_relaxed);
        out.correlatedPresentFps = presentRate.load(std::memory_order_relaxed);
        out.presentFps = out.correlatedPresentFps;
        out.videoRatesValid = ratesValid.load(std::memory_order_relaxed);
        out.appsrcBackpressure += backpressure.load(std::memory_order_relaxed);
        out.videoAppsrcLevelBuffers = appsrcLevelBuffers.load(std::memory_order_relaxed);
        out.videoAppsrcLevelBytes = appsrcLevelBytes.load(std::memory_order_relaxed);
        out.lastVideoSourceTimestampUs = lastSourceUs.load(std::memory_order_relaxed);
        out.lastVideoPtsNs = lastPtsNs.load(std::memory_order_relaxed);
        out.lastVideoDurationNs = lastDurationNs.load(std::memory_order_relaxed);
        out.lastSinkPtsNs = lastSinkPtsNs.load(std::memory_order_relaxed);
        out.lastPresentedPtsNs = lastPresentedPtsNs.load(std::memory_order_relaxed);
        out.pipelineRunningTimeNs = runningTimeNs.load(std::memory_order_relaxed);
        out.videoPtsAheadNs = ptsAheadNs.load(std::memory_order_relaxed);
        out.sinkPtsAheadNs = sinkPtsAheadNs.load(std::memory_order_relaxed);
        out.sourceToSubmitMs = sourceToSubmitMs.load(std::memory_order_relaxed);
        out.submitToDecodeMs = submitToDecodeMs.load(std::memory_order_relaxed);
        out.decodeToPresentMs = decodeToPresentMs.load(std::memory_order_relaxed);
        out.decodedQueueDepth = 0;
        out.decodedQueueCapacity = 0;
        out.presentBusyDrops = 0;
        {
            std::lock_guard<std::mutex> lock(statsMutex);
            out.videoPipelineState = pipelineState;
            out.videoCodec = pipelineCodec;
            out.caps = negotiatedCaps;
            out.memoryType = memoryType;
            out.gpuAdapter = gpuAdapter;
            out.gpuAdapterLuid = gpuAdapterLuid;
            out.gpuMemoryBudgetBytes = gpuMemoryBudgetBytes;
            out.gpuMemoryUsageBytes = gpuMemoryUsageBytes;
        }
    }

    std::pair<std::uint64_t, std::uint64_t> queuedSnapshot() const
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        return {static_cast<std::uint64_t>(submissions.size()), queuedBytes};
    }

private:
    static bool isGlobalControl(ControlKind kind)
    {
        return kind == ControlKind::SetFps;
    }

    void purgeStaleLifecycleControlsLocked(
        std::uint64_t serial, std::uint64_t handoff)
    {
        controls.erase(
            std::remove_if(controls.begin(), controls.end(),
                [serial, handoff](const Control& control) {
                    if (isGlobalControl(control.kind)) return false;
                    return !hidGstFenceMatches(
                        control.sessionSerial, control.handoffEpoch,
                        serial, handoff);
                }),
            controls.end());
    }

    bool controlMayRun(const Control& control) const
    {
        const auto serial = owner->sessionSerial.load(std::memory_order_acquire);
        const auto handoff = owner->handoffEpoch.load(std::memory_order_acquire);
        return hidGstControlMayRun(
            isGlobalControl(control.kind)
                ? HidGstControlScope::Global
                : HidGstControlScope::Lifecycle,
            control.sessionSerial, control.handoffEpoch, serial, handoff);
    }

    bool makeElement(GstElement*& target, const char* factory, const char* name)
    {
        target = gst_element_factory_make(factory, name);
        if (target == nullptr) {
            startFailure = std::string("missing-element:") + factory;
            return false;
        }
        return true;
    }

    bool buildPipeline()
    {
        if (owner->options.videoWindow == nullptr) {
            startFailure = "video-window-missing";
            return false;
        }
        ProbeRequirement requirement;
        requirement.requireVideo = true;
        requirement.requireAudio = false;
        requirement.requireD3d11 = true;
        requirement.videoCodec = pipelineCodec;
        const auto probe = ProbeGStreamerRuntime(requirement);
        {
            std::lock_guard<std::mutex> lock(statsMutex);
            gstreamerVersion = probe.version;
        }
        if (!probe.ok()) {
            startFailure = probe.failureReason.empty()
                ? "gstreamer-video-probe-failed" : probe.failureReason;
            return false;
        }
        pipeline = gst_pipeline_new("nearcast-hid-video");
        const bool h265 = pipelineCodec == "h265" || pipelineCodec == "hevc";
        if (pipeline == nullptr ||
            !makeElement(appsrc, "appsrc", "hid-video-src") ||
            !makeElement(encodedQueue, "queue", "hid-video-encoded-queue") ||
            !makeElement(parser, h265 ? "h265parse" : "h264parse", "hid-video-parse") ||
            !makeElement(decoder, h265 ? "d3d11h265dec" : "d3d11h264dec", "hid-video-dec") ||
            !makeElement(rawFilter, "capsfilter", "hid-video-d3d11-caps") ||
            !makeElement(converter, "d3d11convert", "hid-video-convert") ||
            !makeElement(videoSink, "d3d11videosink", "hid-video-sink")) {
            if (startFailure.empty()) startFailure = "video-pipeline-create-failed";
            return false;
        }
        if (!hasProperty(G_OBJECT(decoder), "adapter-luid") ||
            !hasProperty(G_OBJECT(converter), "adapter") ||
            !hasProperty(G_OBJECT(videoSink), "adapter")) {
            startFailure = "d3d11-adapter-properties-missing";
            return false;
        }
        if (!hasProperty(G_OBJECT(videoSink), "emit-present") ||
            !hasSignal(G_OBJECT(videoSink), "present") ||
            !hasProperty(G_OBJECT(videoSink), "throttle-time")) {
            startFailure = "d3d11-sink-required-properties-missing";
            return false;
        }
        gint64 decoderLuid = 0;
        g_object_get(decoder, "adapter-luid", &decoderLuid, nullptr);
        const auto adapter = findDxgiAdapter(decoderLuid);
        if (!adapter.has_value()) {
            startFailure = "d3d11-decoder-adapter-not-found";
            return false;
        }
        g_object_set(converter, "adapter", static_cast<gint>(adapter->index), nullptr);
        g_object_set(videoSink, "adapter", static_cast<gint>(adapter->index), nullptr);
        {
            std::lock_guard<std::mutex> lock(statsMutex);
            gpuAdapter = formatAdapter(*adapter);
            gpuAdapterLuid = adapter->luid;
            gpuMemoryBudgetBytes = adapter->budgetBytes;
            gpuMemoryUsageBytes = adapter->currentUsageBytes;
        }

        gst_pipeline_use_clock(GST_PIPELINE(pipeline), owner->sharedClock);
        g_object_set(appsrc,
                     "is-live", TRUE,
                     "format", GST_FORMAT_TIME,
                     "block", FALSE,
                     "max-buffers", static_cast<guint64>(kHidGstVideoQueueBuffers),
                     "max-bytes", static_cast<guint64>(kHidGstVideoQueueBytes),
                     "do-timestamp", FALSE,
                     nullptr);
        if (hasProperty(G_OBJECT(appsrc), "leaky-type")) {
            g_object_set(appsrc, "leaky-type", GST_APP_LEAKY_TYPE_NONE, nullptr);
        }
        g_object_set(encodedQueue,
                     "max-size-buffers", static_cast<guint>(kHidGstVideoQueueBuffers),
                     "max-size-bytes", static_cast<guint>(kHidGstVideoQueueBytes),
                     "max-size-time", static_cast<guint64>(0),
                     "leaky", 0,
                     nullptr);
        g_object_set(parser, "disable-passthrough", TRUE, nullptr);
        g_object_set(videoSink,
                     "sync", TRUE,
                     "qos", FALSE,
                     "max-lateness", static_cast<gint64>(-1),
                     "throttle-time", static_cast<guint64>(0),
                     "emit-present", TRUE,
                     nullptr);
        setBooleanIfPresent(G_OBJECT(videoSink), "async", FALSE);
        setBooleanIfPresent(G_OBJECT(videoSink), "redraw-on-update", FALSE);
        setBooleanIfPresent(G_OBJECT(videoSink), "enable-navigation-events", FALSE);
        if (hasProperty(G_OBJECT(videoSink), "fullscreen-toggle-mode")) {
            g_object_set(videoSink, "fullscreen-toggle-mode", 0, nullptr);
        }
        if (!GST_IS_VIDEO_OVERLAY(videoSink)) {
            startFailure = "d3d11-sink-video-overlay-missing";
            return false;
        }
        gst_video_overlay_set_window_handle(
            GST_VIDEO_OVERLAY(videoSink),
            static_cast<guintptr>(reinterpret_cast<std::uintptr_t>(
                owner->options.videoWindow)));
        GstCaps* inputCaps = gst_caps_new_simple(
            h265 ? "video/x-h265" : "video/x-h264",
            "stream-format", G_TYPE_STRING, "byte-stream",
            "alignment", G_TYPE_STRING, "au",
            nullptr);
        gst_app_src_set_caps(GST_APP_SRC(appsrc), inputCaps);
        gst_caps_unref(inputCaps);
        GstCaps* d3dCaps = gst_caps_from_string("video/x-raw(memory:D3D11Memory)");
        if (d3dCaps == nullptr) {
            startFailure = "d3d11-memory-caps-create-failed";
            return false;
        }
        g_object_set(rawFilter, "caps", d3dCaps, nullptr);
        gst_caps_unref(d3dCaps);
        gst_bin_add_many(GST_BIN(pipeline), appsrc, encodedQueue, parser, decoder,
                         rawFilter, converter, videoSink, nullptr);
        if (!gst_element_link_many(appsrc, encodedQueue, parser, decoder,
                                   rawFilter, converter, videoSink, nullptr)) {
            startFailure = "video-pipeline-link-failed";
            return false;
        }
        decodedPad = gst_element_get_static_pad(decoder, "src");
        sinkPad = gst_element_get_static_pad(videoSink, "sink");
        if (decodedPad == nullptr || sinkPad == nullptr) {
            startFailure = "video-diagnostic-pad-missing";
            return false;
        }
        decodedProbe = gst_pad_add_probe(
            decodedPad, GST_PAD_PROBE_TYPE_BUFFER, &HidGstVideoRenderer::onDecoded, this, nullptr);
        sinkProbe = gst_pad_add_probe(
            sinkPad, GST_PAD_PROBE_TYPE_BUFFER, &HidGstVideoRenderer::onSink, this, nullptr);
        presentSignal = g_signal_connect(
            videoSink, "present", G_CALLBACK(&HidGstVideoRenderer::onPresent), this);
        if (decodedProbe == 0 || sinkProbe == 0 || presentSignal == 0) {
            startFailure = "video-callback-install-failed";
            return false;
        }
        bus = gst_element_get_bus(pipeline);
        if (bus == nullptr) {
            startFailure = "video-bus-create-failed";
            return false;
        }
        applyFps(owner->options.maxVideoPresentFps);
        if (gst_element_set_state(pipeline, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE ||
            gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
            startFailure = "video-pipeline-state-failed";
            return false;
        }
        GstState current = GST_STATE_NULL;
        GstState pending = GST_STATE_VOID_PENDING;
        const auto settled = gst_element_get_state(
            pipeline, &current, &pending, 5 * GST_SECOND);
        if (settled == GST_STATE_CHANGE_FAILURE ||
            (current < GST_STATE_PAUSED && pending != GST_STATE_PLAYING)) {
            startFailure = "video-pipeline-playing-not-reached";
            return false;
        }
        updateState();
        return true;
    }

    void destroyPipeline()
    {
        if (pipeline != nullptr) {
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_element_get_state(pipeline, nullptr, nullptr, 5 * GST_SECOND);
        }
        if (decodedPad != nullptr && decodedProbe != 0) {
            gst_pad_remove_probe(decodedPad, decodedProbe);
            decodedProbe = 0;
        }
        if (sinkPad != nullptr && sinkProbe != 0) {
            gst_pad_remove_probe(sinkPad, sinkProbe);
            sinkProbe = 0;
        }
        if (videoSink != nullptr && presentSignal != 0) {
            g_signal_handler_disconnect(videoSink, presentSignal);
            presentSignal = 0;
        }
        if (decodedPad != nullptr) { gst_object_unref(decodedPad); decodedPad = nullptr; }
        if (sinkPad != nullptr) { gst_object_unref(sinkPad); sinkPad = nullptr; }
        if (bus != nullptr) { gst_object_unref(bus); bus = nullptr; }
        releaseUnparented(appsrc);
        releaseUnparented(encodedQueue);
        releaseUnparented(parser);
        releaseUnparented(decoder);
        releaseUnparented(rawFilter);
        releaseUnparented(converter);
        releaseUnparented(videoSink);
        if (pipeline != nullptr) { gst_object_unref(pipeline); pipeline = nullptr; }
        appsrc = encodedQueue = parser = decoder = rawFilter = converter = videoSink = nullptr;
        std::lock_guard<std::mutex> lock(statsMutex);
        pipelineState = "NULL";
    }

    void threadMain()
    {
        mainContext = g_main_context_new();
        if (mainContext == nullptr) {
            publishReady(false, "video-main-context-create-failed");
            return;
        }
        g_main_context_push_thread_default(mainContext);
        // Build the selected codec branch before publishing backend readiness.
        // HID chooses the codec before MediaCore starts, so the first Open only
        // installs the lifecycle contract and cannot pay decoder/plugin setup
        // latency on the first media AU.
        pipelineCodec = owner->options.videoCodec == "h265" ||
                owner->options.videoCodec == "hevc"
            ? "h265" : "h264";
        if (!buildPipeline()) {
            const auto reason = startFailure.empty()
                ? "video-pipeline-build-failed" : startFailure;
            destroyPipeline();
            g_main_context_pop_thread_default(mainContext);
            g_main_context_unref(mainContext);
            mainContext = nullptr;
            publishReady(false, reason);
            return;
        }
        publishReady(true, {});
        auto nextStatus = std::chrono::steady_clock::now();
        for (;;) {
            if (owner->fatal.load(std::memory_order_acquire)) break;
            pollBus();
            drainDecodedEvents();
            drainPresentedEvents();
            while (g_main_context_iteration(mainContext, FALSE)) {}
            const auto now = std::chrono::steady_clock::now();
            if (now >= nextStatus) {
                updateState();
                nextStatus = now + kStatusInterval;
            }
            Control control;
            Submission submission;
            bool haveControl = false;
            bool haveSubmission = false;
            {
                std::unique_lock<std::mutex> lock(queueMutex);
                if (stopping) break;
                if (!controls.empty()) {
                    control = std::move(controls.front());
                    controls.pop_front();
                    haveControl = true;
                } else if (!submissions.empty() && !appsrcFull(submissions.front())) {
                    submission = std::move(submissions.front());
                    queuedBytes -= std::min<std::uint64_t>(
                        queuedBytes, submission.chunk.data.size());
                    submissions.pop_front();
                    haveSubmission = true;
                } else {
                    queueCv.wait_for(lock, std::chrono::milliseconds(3));
                }
            }
            if (haveControl && controlMayRun(control)) {
                process(control);
            }
            if (haveSubmission) push(std::move(submission));
        }
        destroyPipeline();
        g_main_context_pop_thread_default(mainContext);
        g_main_context_unref(mainContext);
        mainContext = nullptr;
    }

    void publishReady(bool success, std::string reason)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        started = success;
        ready = true;
        startFailure = std::move(reason);
        readyCv.notify_all();
    }

    bool appsrcFull(const Submission& incoming)
    {
        if (appsrc == nullptr) return false;
        const auto buffers = static_cast<std::uint64_t>(
            gst_app_src_get_current_level_buffers(GST_APP_SRC(appsrc)));
        const auto bytes = static_cast<std::uint64_t>(
            gst_app_src_get_current_level_bytes(GST_APP_SRC(appsrc)));
        appsrcLevelBuffers.store(buffers, std::memory_order_relaxed);
        appsrcLevelBytes.store(bytes, std::memory_order_relaxed);
        return hidGstBranchQueueWouldBlock(
            static_cast<std::size_t>(buffers), bytes,
            static_cast<std::uint64_t>(incoming.chunk.data.size()),
            kHidGstVideoQueueBuffers, kHidGstVideoQueueBytes);
    }

    bool resetPipelineForStreamBoundary()
    {
        // Codec-specific elements are created by the lifecycle Open command.
        // A boundary before the first Open is therefore a valid no-op.
        if (pipeline == nullptr) return true;
        owner->log("HID GStreamer video pipeline boundary reset begin");
        // A logical close/flush is not sufficient for d3d11h264dec: after an
        // AirPlay handoff the decoder can retain its old surface/reference
        // state and immediately refill the new generation with stale timing.
        // Keep all Gst calls on this renderer's control thread, and make the
        // boundary an actual NULL -> READY -> PLAYING transition.
        gst_element_set_state(pipeline, GST_STATE_NULL);
        const auto nullState = gst_element_get_state(
            pipeline, nullptr, nullptr, 5 * GST_SECOND);
        if (nullState == GST_STATE_CHANGE_FAILURE) {
            std::lock_guard<std::mutex> lock(statsMutex);
            pipelineState = "NULL-failed";
            return false;
        }
        const auto readyState = gst_element_set_state(pipeline, GST_STATE_READY);
        if (readyState == GST_STATE_CHANGE_FAILURE ||
            gst_element_get_state(pipeline, nullptr, nullptr, 5 * GST_SECOND) ==
                GST_STATE_CHANGE_FAILURE) {
            std::lock_guard<std::mutex> lock(statsMutex);
            pipelineState = "READY-failed";
            return false;
        }
        const auto playingState = gst_element_set_state(pipeline, GST_STATE_PLAYING);
        if (playingState == GST_STATE_CHANGE_FAILURE ||
            gst_element_get_state(pipeline, nullptr, nullptr, 5 * GST_SECOND) ==
                GST_STATE_CHANGE_FAILURE) {
            std::lock_guard<std::mutex> lock(statsMutex);
            pipelineState = "PLAYING-failed";
            return false;
        }
        owner->log("HID GStreamer video pipeline boundary reset complete state=PLAYING");
        return true;
    }

    void process(const Control& control)
    {
        // A Gst state transition can block for several seconds.  Recheck the
        // fence after every such transition before publishing applied state
        // or escalating an error; a newer boundary must win even when an old
        // control was already dequeued.
        if (!controlMayRun(control)) return;
        switch (control.kind) {
        case ControlKind::SessionReset:
        {
            const auto previousKey = appliedKey;
            const auto previousSessionSerial = appliedSessionSerial;
            const auto previousHandoffEpoch = appliedHandoffEpoch;
            const auto previousStreamResetRequired = streamResetRequired;
            appliedKey.reset();
            appliedSessionSerial = 0;
            appliedHandoffEpoch = 0;
            if (!resetPipelineForStreamBoundary()) {
                if (!controlMayRun(control)) {
                    appliedKey = previousKey;
                    appliedSessionSerial = previousSessionSerial;
                    appliedHandoffEpoch = previousHandoffEpoch;
                    streamResetRequired = previousStreamResetRequired;
                    return;
                }
                owner->markFatal(
                    "video-pipeline-session-reset-failed", EncodedStreamKey{},
                    control.sessionSerial, control.handoffEpoch);
                return;
            }
            if (!controlMayRun(control)) {
                appliedKey = previousKey;
                appliedSessionSerial = previousSessionSerial;
                appliedHandoffEpoch = previousHandoffEpoch;
                streamResetRequired = previousStreamResetRequired;
                return;
            }
            streamResetRequired = false;
            flush();
            clearTimeline();
            appliedSessionSerial = control.sessionSerial;
            appliedHandoffEpoch = control.handoffEpoch;
            break;
        }
        case ControlKind::BoundaryReset:
            if (!resetPipelineForStreamBoundary()) {
                if (!controlMayRun(control)) return;
                owner->markFatal("video-pipeline-boundary-reset-failed",
                                 appliedKey.value_or(EncodedStreamKey{}),
                                 control.sessionSerial, control.handoffEpoch);
                return;
            }
            if (!controlMayRun(control)) return;
            flush();
            clearTimeline();
            appliedSessionSerial = control.sessionSerial;
            appliedHandoffEpoch = control.handoffEpoch;
            streamResetRequired = false;
            owner->log("HID GStreamer video boundary epoch=" +
                std::to_string(control.boundaryEpoch) + " reason=" +
                control.reason);
            break;
        case ControlKind::Open:
        {
            const auto wantedCodec =
                control.descriptor.codec == "h265" || control.descriptor.codec == "hevc"
                    ? std::string{"h265"}
                    : control.descriptor.codec == "h264"
                        ? std::string{"h264"} : std::string{};
            if (wantedCodec.empty()) {
                owner->markFatal(
                    "video-codec-unsupported:" + control.descriptor.codec,
                    control.descriptor.key, control.sessionSerial,
                    control.handoffEpoch);
                return;
            }
            if (pipeline == nullptr || pipelineCodec != wantedCodec) {
                destroyPipeline();
                pipelineCodec = wantedCodec;
                startFailure.clear();
                if (!buildPipeline()) {
                    const auto reason = startFailure.empty()
                        ? "video-codec-pipeline-build-failed" : startFailure;
                    destroyPipeline();
                    owner->markFatal(reason, control.descriptor.key,
                                     control.sessionSerial, control.handoffEpoch);
                    return;
                }
                owner->log("HID video pipeline: codec=" + pipelineCodec +
                    " parser=" + (pipelineCodec == "h265" ? "h265parse" : "h264parse") +
                    " decoder=" + (pipelineCodec == "h265" ? "d3d11h265dec" : "d3d11h264dec"));
                streamResetRequired = false;
            }
            if (streamResetRequired) {
                if (!resetPipelineForStreamBoundary()) {
                    if (!controlMayRun(control)) {
                        streamResetRequired = true;
                        return;
                    }
                    owner->markFatal(
                        "video-pipeline-stream-reset-failed", control.descriptor.key,
                        control.sessionSerial, control.handoffEpoch);
                    return;
                }
                if (!controlMayRun(control)) return;
                streamResetRequired = false;
            }
            if (!controlMayRun(control)) return;
            flush();
            clearTimeline();
            appliedKey = control.descriptor.key;
            appliedSessionSerial = control.sessionSerial;
            appliedHandoffEpoch = control.handoffEpoch;
            descriptor = control.descriptor;
            if (!applyCaps(
                    control.descriptor, control.sessionSerial,
                    control.handoffEpoch)) {
                streamResetRequired = true;
                return;
            }
            if (!controlMayRun(control)) {
                streamResetRequired = true;
                return;
            }
            break;
        }
        case ControlKind::Close:
            if (appliedKey.has_value() && sameKey(*appliedKey, control.key)) {
                appliedKey.reset();
                appliedSessionSerial = 0;
                appliedHandoffEpoch = 0;
                streamResetRequired = true;
                flush();
                clearTimeline();
            }
            break;
        case ControlKind::SetFps:
            applyFps(control.value);
            break;
        }
    }

    bool applyCaps(
        const EncodedMediaDescriptor& value,
        std::uint64_t expectedSessionSerial = 0,
        std::uint64_t expectedHandoffEpoch = 0)
    {
        const auto fenceIsCurrent = [this, expectedSessionSerial,
                                     expectedHandoffEpoch]() {
            return hidGstFenceMatches(
                expectedSessionSerial, expectedHandoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire));
        };
        if (appsrc == nullptr || !fenceIsCurrent()) return false;
        const bool h265 = value.codec == "h265" || value.codec == "hevc";
        GstCaps* caps = gst_caps_new_simple(
            h265 ? "video/x-h265" : "video/x-h264",
            "stream-format", G_TYPE_STRING, "byte-stream",
            "alignment", G_TYPE_STRING, "au",
            nullptr);
        if (value.frameRate != 0 && value.frameRate <= G_MAXINT) {
            gst_caps_set_simple(
                caps, "framerate", gst_fraction_get_type(),
                static_cast<gint>(value.frameRate), 1, nullptr);
        }
        gst_app_src_set_caps(GST_APP_SRC(appsrc), caps);
        gst_caps_unref(caps);
        return fenceIsCurrent();
    }

    void applyFps(std::uint32_t fps)
    {
        if (videoSink == nullptr) return;
        const auto throttle = hidGstVideoThrottleTimeNs(fps);
        g_object_set(videoSink, "throttle-time", static_cast<guint64>(throttle), nullptr);
    }

    void flush()
    {
        if (appsrc == nullptr) return;
        if (bus != nullptr) gst_bus_set_flushing(bus, TRUE);
        gst_element_send_event(appsrc, gst_event_new_flush_start());
        gst_element_send_event(appsrc, gst_event_new_flush_stop(FALSE));
        if (bus != nullptr) gst_bus_set_flushing(bus, FALSE);
    }

    void clearTimeline()
    {
        forwardGapPending = false;
        branchAnchorValid = false;
        branchAnchorCursorUs = 0;
        branchAnchorTargetNs = 0;
        lastSourceValid = false;
        previousSourceUs = 0;
        previousPts = GST_CLOCK_TIME_NONE;
        for (auto& slot : correlations) {
            slot.pts.store(GST_CLOCK_TIME_NONE, std::memory_order_release);
        }
        correlationWrite = 0;
        sinkWrite.store(0, std::memory_order_relaxed);
        sinkRead.store(0, std::memory_order_relaxed);
        decodedEventWrite.store(0, std::memory_order_relaxed);
        decodedEventRead = 0;
        eventWrite.store(0, std::memory_order_relaxed);
        eventRead = 0;
        rateTick = {};
        lastRateInput = input.load(std::memory_order_relaxed);
        lastRateSubmitted = submitted.load(std::memory_order_relaxed);
        lastRateDecoded = decoded.load(std::memory_order_relaxed);
        lastRateSink = sink.load(std::memory_order_relaxed);
        lastRatePresented = presented.load(std::memory_order_relaxed);
        inputRate.store(0.0, std::memory_order_relaxed);
        submitRate.store(0.0, std::memory_order_relaxed);
        decodeRate.store(0.0, std::memory_order_relaxed);
        sinkRate.store(0.0, std::memory_order_relaxed);
        presentRate.store(0.0, std::memory_order_relaxed);
        ratesValid.store(false, std::memory_order_relaxed);
    }

    GstClockTime durationFor(std::uint64_t sourceUs)
    {
        if (lastSourceValid && sourceUs > previousSourceUs) {
            const auto deltaUs = sourceUs - previousSourceUs;
            if (deltaUs <= 500'000ULL) return deltaUs * 1000ULL;
        }
        const auto rate = descriptor.has_value() && descriptor->frameRate != 0
            ? descriptor->frameRate : 30U;
        return GST_SECOND / std::max<std::uint32_t>(1, rate);
    }

    void push(Submission submission)
    {
        if (!appliedKey.has_value() || !sameKey(*appliedKey, submission.chunk.key) ||
            submission.sessionSerial == 0 ||
            submission.sessionSerial != appliedSessionSerial ||
            submission.handoffEpoch == 0 ||
            submission.handoffEpoch != appliedHandoffEpoch ||
            submission.handoffEpoch != owner->handoffEpoch.load(
                std::memory_order_acquire) ||
            submission.sessionSerial != owner->sessionSerial.load(
                std::memory_order_acquire)) return;
        const auto sourceUs = sourceTimestampUs(submission.chunk);
        owner->latestVideoCursorUs.store(
            sourceUs, std::memory_order_release);
        owner->latestVideoTickNs.store(
            steadyTickNs(), std::memory_order_release);
        owner->latestVideoSessionSerial.store(
            submission.sessionSerial, std::memory_order_release);
        const bool keyframe = hasFlag(
            submission.chunk.flags, EncodedMediaChunkFlag::KeyFrame);
        const bool safeReanchor = keyframe &&
            hasFlag(submission.chunk.flags, EncodedMediaChunkFlag::EndOfFrame) &&
            hasFlag(submission.chunk.flags, EncodedMediaChunkFlag::Discontinuity);
        if (lastSourceValid && owner->sessionPhaseClock.fatalRegression(
                previousSourceUs, sourceUs)) {
            owner->markFatal(
                "video-device-clock-domain-violation", submission.chunk.key,
                submission.sessionSerial, submission.handoffEpoch);
            return;
        }
        if (lastSourceValid && hidGstVideoForwardGap(previousSourceUs, sourceUs)) {
            if (!forwardGapPending) {
                owner->log(
                    "HID GStreamer video forward cursor gap; waiting for safe IDR "
                    "deltaUs=" + std::to_string(sourceUs - previousSourceUs));
            }
            forwardGapPending = true;
        }
        // MediaCore marks the selected safe IDR DISCONT when it trims an
        // encoded backlog. That discontinuity is usually below the two-second
        // source-gap threshold. If it is not re-anchored, the Gst sink waits
        // through the skipped PTS hole, appsrc stays full, and every following
        // GOP enters the same catch-up loop.
        if (forwardGapPending || safeReanchor) {
            if (forwardGapPending && !safeReanchor) {
                // MediaCore fences a forward source interruption to a complete
                // configured IDR. Do not feed old-reference P frames while the
                // fence is active; that produces green/garbled output.
                forwardGapDropped.fetch_add(1, std::memory_order_relaxed);
                return;
            }

            if (!hidGstFenceMatches(
                    submission.sessionSerial, submission.handoffEpoch,
                    owner->sessionSerial.load(std::memory_order_acquire),
                    owner->handoffEpoch.load(std::memory_order_acquire))) {
                return;
            }

            // Re-anchor only the video branch. Audio's sample-count timeline,
            // PLL and pipeline remain untouched, as does the HID session.
            const bool sourceGapReanchor = forwardGapPending;
            flush();
            clearTimeline();
            const auto serial = owner->sessionSerial.load(std::memory_order_acquire);
            const auto reanchorDelayMs = sourceGapReanchor
                ? std::min<std::uint32_t>(owner->options.playoutDelayMs, 2000)
                : 0U;
            const auto now = gst_clock_get_time(owner->sharedClock);
            branchAnchorCursorUs = sourceUs;
            branchAnchorTargetNs = now +
                static_cast<std::uint64_t>(reanchorDelayMs) * GST_MSECOND;
            branchAnchorValid = true;
            owner->log(
                "HID GStreamer video-only re-anchor on safe IDR cursor=" +
                std::to_string(sourceUs) + " dropped=" +
                std::to_string(forwardGapDropped.load(std::memory_order_relaxed)) +
                " mode=" + (sourceGapReanchor ? "source-gap" : "queue-catchup"));
            forwardGapPending = false;
        }
        const auto duration = durationFor(sourceUs);
        const auto nowClock = gst_clock_get_time(owner->sharedClock);
        const auto absolute = branchAnchorValid
            ? (sourceUs >= branchAnchorCursorUs
                ? branchAnchorTargetNs +
                    (sourceUs - branchAnchorCursorUs) * 1000ULL
                : branchAnchorTargetNs)
            : owner->sessionPhaseClock.absoluteTargetNs(
                sourceUs, nowClock, submission.sessionSerial);
        if (absolute == HidGstSessionClock::kNoTime ||
            !hidGstFenceMatches(
                submission.sessionSerial, submission.handoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) return;
        const auto baseTime = gst_element_get_base_time(pipeline);
        auto pts = static_cast<GstClockTime>(
            HidGstSessionClock::branchPtsNs(absolute, baseTime));
        if (previousPts != GST_CLOCK_TIME_NONE && pts <= previousPts) {
            pts = previousPts == G_MAXUINT64 - 1 ? previousPts : previousPts + 1;
            timestampClamps.fetch_add(1, std::memory_order_relaxed);
        }
        GstBuffer* buffer = gst_buffer_new_allocate(
            nullptr, submission.chunk.data.size(), nullptr);
        if (buffer == nullptr) {
            owner->markFatal(
                "video-buffer-allocation-failed", submission.chunk.key,
                submission.sessionSerial, submission.handoffEpoch);
            return;
        }
        gst_buffer_fill(buffer, 0, submission.chunk.data.data(), submission.chunk.data.size());
        GST_BUFFER_PTS(buffer) = pts;
        GST_BUFFER_DTS(buffer) = pts;
        GST_BUFFER_DURATION(buffer) = duration;
        if (!keyframe) GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT);
        if (hasFlag(submission.chunk.flags, EncodedMediaChunkFlag::Config)) {
            GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_HEADER);
        }
        if (keyframe &&
            hasFlag(submission.chunk.flags, EncodedMediaChunkFlag::EndOfFrame) &&
            hasFlag(submission.chunk.flags, EncodedMediaChunkFlag::Discontinuity)) {
            GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DISCONT);
        }
        // The owner fence may advance while the AU is being timestamped or
        // copied.  Never hand an old-epoch buffer to the replacement appsrc.
        if (!hidGstFenceMatches(
                submission.sessionSerial, submission.handoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) {
            gst_buffer_unref(buffer);
            return;
        }
        rememberCorrelation(submission, pts, keyframe);
        if (!hidGstFenceMatches(
                submission.sessionSerial, submission.handoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) {
            gst_buffer_unref(buffer);
            return;
        }
        const auto flow = gst_app_src_push_buffer(GST_APP_SRC(appsrc), buffer);
        if (flow != GST_FLOW_OK) {
            if (!stopping) {
                owner->markFatal(
                    "video-appsrc-flow-error:" +
                        std::to_string(static_cast<int>(flow)),
                    submission.chunk.key, submission.sessionSerial,
                    submission.handoffEpoch);
            }
            return;
        }
        const auto handedOff = steadyTickNs();
        sourceToSubmitMs.store(
            handedOff > submission.enqueuedTickNs
                ? (handedOff - submission.enqueuedTickNs) / 1'000'000ULL : 0,
            std::memory_order_relaxed);
        submitted.fetch_add(1, std::memory_order_relaxed);
        if (keyframe) submittedKeyframes.fetch_add(1, std::memory_order_relaxed);
        lastSourceValid = true;
        previousSourceUs = sourceUs;
        previousPts = pts;
        lastSourceUs.store(sourceUs, std::memory_order_relaxed);
        lastPtsNs.store(pts, std::memory_order_relaxed);
        lastDurationNs.store(duration, std::memory_order_relaxed);
    }

    void rememberCorrelation(
        const Submission& submission, GstClockTime pts, bool keyframe)
    {
        auto& slot = correlations[correlationWrite++ % kCorrelationSlots];
        slot.pts.store(GST_CLOCK_TIME_NONE, std::memory_order_release);
        slot.sessionSerial.store(submission.sessionSerial, std::memory_order_relaxed);
        slot.handoffEpoch.store(submission.handoffEpoch, std::memory_order_relaxed);
        slot.session.store(sessionHash(submission.chunk.key), std::memory_order_relaxed);
        slot.generation.store(submission.chunk.key.generation, std::memory_order_relaxed);
        slot.streamId.store(submission.chunk.key.streamId, std::memory_order_relaxed);
        slot.cursor.store(submission.chunk.cursor, std::memory_order_relaxed);
        slot.submittedTickNs.store(steadyTickNs(), std::memory_order_relaxed);
        slot.decodedTickNs.store(0, std::memory_order_relaxed);
        slot.keyframe.store(keyframe, std::memory_order_relaxed);
        slot.pts.store(pts, std::memory_order_release);
    }

    CorrelationSlot* findCorrelation(GstClockTime pts)
    {
        for (auto& slot : correlations) {
            if (slot.pts.load(std::memory_order_acquire) == pts) return &slot;
        }
        return nullptr;
    }

    static GstPadProbeReturn onDecoded(
        GstPad*, GstPadProbeInfo* info, gpointer userData)
    {
        auto* self = static_cast<HidGstVideoRenderer*>(userData);
        if (self == nullptr || info == nullptr ||
            (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) == 0) {
            return GST_PAD_PROBE_OK;
        }
        auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        if (buffer == nullptr) return GST_PAD_PROBE_OK;
        self->decoded.fetch_add(1, std::memory_order_relaxed);
        const auto pts = GST_BUFFER_PTS(buffer);
        if (pts != GST_CLOCK_TIME_NONE) {
            if (auto* correlation = self->findCorrelation(pts)) {
                const auto now = steadyTickNs();
                correlation->decodedTickNs.store(now, std::memory_order_relaxed);
                const auto submittedAt = correlation->submittedTickNs.load(
                    std::memory_order_relaxed);
                self->submitToDecodeMs.store(
                    now > submittedAt ? (now - submittedAt) / 1'000'000ULL : 0,
                    std::memory_order_relaxed);
                if (correlation->keyframe.load(std::memory_order_relaxed)) {
                    self->decodedKeyframes.fetch_add(1, std::memory_order_relaxed);
                }
                const auto sequence = self->decodedEventWrite.fetch_add(
                    1, std::memory_order_relaxed);
                auto& event = self->decodedEvents[sequence % kCorrelationSlots];
                event.sequence.store(0, std::memory_order_relaxed);
                event.sessionSerial.store(
                    correlation->sessionSerial.load(std::memory_order_relaxed),
                    std::memory_order_relaxed);
                event.handoffEpoch.store(
                    correlation->handoffEpoch.load(std::memory_order_relaxed),
                    std::memory_order_relaxed);
                event.session.store(
                    correlation->session.load(std::memory_order_relaxed),
                    std::memory_order_relaxed);
                event.generation.store(
                    correlation->generation.load(std::memory_order_relaxed),
                    std::memory_order_relaxed);
                event.streamId.store(
                    correlation->streamId.load(std::memory_order_relaxed),
                    std::memory_order_relaxed);
                event.cursor.store(
                    correlation->cursor.load(std::memory_order_relaxed),
                    std::memory_order_relaxed);
                event.pts.store(pts, std::memory_order_relaxed);
                event.submittedTickNs.store(submittedAt, std::memory_order_relaxed);
                event.decodedTickNs.store(now, std::memory_order_relaxed);
                event.observedTickNs.store(now, std::memory_order_relaxed);
                event.keyframe.store(
                    correlation->keyframe.load(std::memory_order_relaxed),
                    std::memory_order_relaxed);
                event.sequence.store(sequence + 1, std::memory_order_release);
            }
        }
        return GST_PAD_PROBE_OK;
    }

    static GstPadProbeReturn onSink(
        GstPad*, GstPadProbeInfo* info, gpointer userData)
    {
        auto* self = static_cast<HidGstVideoRenderer*>(userData);
        if (self == nullptr || info == nullptr ||
            (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) == 0) {
            return GST_PAD_PROBE_OK;
        }
        auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        if (buffer == nullptr) return GST_PAD_PROBE_OK;
        const auto pts = GST_BUFFER_PTS(buffer);
        self->sink.fetch_add(1, std::memory_order_relaxed);
        if (pts != GST_CLOCK_TIME_NONE) self->lastSinkPtsNs.store(pts, std::memory_order_relaxed);
        auto* correlation = pts == GST_CLOCK_TIME_NONE
            ? nullptr : self->findCorrelation(pts);
        if (correlation == nullptr) {
            self->correlationDropped.fetch_add(1, std::memory_order_relaxed);
            return GST_PAD_PROBE_OK;
        }
        const auto sequence = self->sinkWrite.fetch_add(1, std::memory_order_relaxed);
        auto& slot = self->sinkReady[sequence % kCorrelationSlots];
        slot.sequence.store(0, std::memory_order_relaxed);
        slot.sessionSerial.store(
            correlation->sessionSerial.load(std::memory_order_relaxed),
            std::memory_order_relaxed);
        slot.handoffEpoch.store(
            correlation->handoffEpoch.load(std::memory_order_relaxed),
            std::memory_order_relaxed);
        slot.session.store(correlation->session.load(std::memory_order_relaxed),
                           std::memory_order_relaxed);
        slot.generation.store(correlation->generation.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
        slot.streamId.store(correlation->streamId.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
        slot.cursor.store(correlation->cursor.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
        slot.pts.store(pts, std::memory_order_relaxed);
        slot.submittedTickNs.store(
            correlation->submittedTickNs.load(std::memory_order_relaxed),
            std::memory_order_relaxed);
        slot.decodedTickNs.store(
            correlation->decodedTickNs.load(std::memory_order_relaxed),
            std::memory_order_relaxed);
        const bool keyframe = correlation->keyframe.load(std::memory_order_relaxed);
        slot.keyframe.store(keyframe, std::memory_order_relaxed);
        slot.sequence.store(sequence + 1, std::memory_order_release);
        if (keyframe) self->sinkKeyframes.fetch_add(1, std::memory_order_relaxed);
        return GST_PAD_PROBE_OK;
    }

    static void onPresent(GstElement*, GstObject*, gpointer, gpointer userData)
    {
        auto* self = static_cast<HidGstVideoRenderer*>(userData);
        if (self == nullptr) return;
        self->presented.fetch_add(1, std::memory_order_relaxed);
        auto read = self->sinkRead.load(std::memory_order_relaxed);
        const auto written = self->sinkWrite.load(std::memory_order_acquire);
        if (written > read + kCorrelationSlots) {
            self->correlationDropped.fetch_add(
                written - read - kCorrelationSlots, std::memory_order_relaxed);
            read = written - kCorrelationSlots;
        }
        if (read >= written) return;
        auto& source = self->sinkReady[read % kCorrelationSlots];
        if (source.sequence.load(std::memory_order_acquire) != read + 1) return;
        const auto eventSequence = self->eventWrite.fetch_add(1, std::memory_order_relaxed);
        auto& target = self->presentEvents[eventSequence % kCorrelationSlots];
        target.sequence.store(0, std::memory_order_relaxed);
        target.sessionSerial.store(
            source.sessionSerial.load(std::memory_order_relaxed),
            std::memory_order_relaxed);
        target.handoffEpoch.store(
            source.handoffEpoch.load(std::memory_order_relaxed),
            std::memory_order_relaxed);
        target.session.store(source.session.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
        target.generation.store(source.generation.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
        target.streamId.store(source.streamId.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
        target.cursor.store(source.cursor.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
        target.pts.store(source.pts.load(std::memory_order_relaxed),
                         std::memory_order_relaxed);
        target.submittedTickNs.store(
            source.submittedTickNs.load(std::memory_order_relaxed),
            std::memory_order_relaxed);
        target.decodedTickNs.store(
            source.decodedTickNs.load(std::memory_order_relaxed),
            std::memory_order_relaxed);
        target.observedTickNs.store(steadyTickNs(), std::memory_order_relaxed);
        target.keyframe.store(source.keyframe.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
        target.sequence.store(eventSequence + 1, std::memory_order_release);
        self->sinkRead.store(read + 1, std::memory_order_release);
    }

    void drainDecodedEvents()
    {
        const auto written = decodedEventWrite.load(std::memory_order_acquire);
        if (written > decodedEventRead + kCorrelationSlots) {
            correlationDropped.fetch_add(
                written - decodedEventRead - kCorrelationSlots,
                std::memory_order_relaxed);
            decodedEventRead = written - kCorrelationSlots;
        }
        while (decodedEventRead < written) {
            auto& slot = decodedEvents[decodedEventRead % kCorrelationSlots];
            if (slot.sequence.load(std::memory_order_acquire) !=
                decodedEventRead + 1) {
                break;
            }
            const auto key = appliedKey;
            const auto observedTick = slot.observedTickNs.load(
                std::memory_order_relaxed);
            const auto submittedTick = slot.submittedTickNs.load(
                std::memory_order_relaxed);
            if (key.has_value() && sessionHash(*key) ==
                    slot.session.load(std::memory_order_relaxed) &&
                slot.sessionSerial.load(std::memory_order_relaxed) == appliedSessionSerial &&
                slot.sessionSerial.load(std::memory_order_relaxed) ==
                    owner->sessionSerial.load(std::memory_order_acquire) &&
                slot.handoffEpoch.load(std::memory_order_relaxed) ==
                    owner->handoffEpoch.load(std::memory_order_acquire) &&
                key->generation == slot.generation.load(std::memory_order_relaxed) &&
                key->streamId == slot.streamId.load(std::memory_order_relaxed)) {
                const auto queueAgeMs = observedTick > submittedTick
                    ? (observedTick - submittedTick) / 1'000'000ULL : 0;
                owner->enqueueEvent(
                    BackendEventKind::Decoded,
                    *key,
                    slot.cursor.load(std::memory_order_relaxed),
                    queueAgeMs,
                    {},
                    0,
                    steadyTimeFromTick(observedTick),
                    slot.sessionSerial.load(std::memory_order_relaxed),
                    slot.handoffEpoch.load(std::memory_order_relaxed));
            } else {
                correlationDropped.fetch_add(1, std::memory_order_relaxed);
            }
            ++decodedEventRead;
        }
    }

    void drainPresentedEvents()
    {
        const auto written = eventWrite.load(std::memory_order_acquire);
        if (written > eventRead + kCorrelationSlots) {
            correlationDropped.fetch_add(
                written - eventRead - kCorrelationSlots, std::memory_order_relaxed);
            eventRead = written - kCorrelationSlots;
        }
        while (eventRead < written) {
            auto& slot = presentEvents[eventRead % kCorrelationSlots];
            if (slot.sequence.load(std::memory_order_acquire) != eventRead + 1) break;
            const auto key = appliedKey;
            const auto slotSession = slot.session.load(std::memory_order_relaxed);
            const auto slotGeneration = slot.generation.load(std::memory_order_relaxed);
            const auto slotStreamId = slot.streamId.load(std::memory_order_relaxed);
            const auto observedTick = slot.observedTickNs.load(std::memory_order_relaxed);
            const auto submittedTick = slot.submittedTickNs.load(std::memory_order_relaxed);
            const auto decodedTick = slot.decodedTickNs.load(std::memory_order_relaxed);
            if (key.has_value() && sessionHash(*key) == slotSession &&
                slot.sessionSerial.load(std::memory_order_relaxed) == appliedSessionSerial &&
                slot.sessionSerial.load(std::memory_order_relaxed) ==
                    owner->sessionSerial.load(std::memory_order_acquire) &&
                slot.handoffEpoch.load(std::memory_order_relaxed) ==
                    owner->handoffEpoch.load(std::memory_order_acquire) &&
                key->generation == slotGeneration && key->streamId == slotStreamId) {
                const auto queueAgeMs = observedTick > submittedTick
                    ? (observedTick - submittedTick) / 1'000'000ULL : 0;
                decodeToPresentMs.store(
                    decodedTick != 0 && observedTick > decodedTick
                        ? (observedTick - decodedTick) / 1'000'000ULL : queueAgeMs,
                    std::memory_order_relaxed);
                lastPresentedPtsNs.store(
                    slot.pts.load(std::memory_order_relaxed), std::memory_order_relaxed);
                correlatedPresented.fetch_add(1, std::memory_order_relaxed);
                if (slot.keyframe.load(std::memory_order_relaxed)) {
                    presentedKeyframes.fetch_add(1, std::memory_order_relaxed);
                }
                owner->enqueueEvent(
                    BackendEventKind::Presented,
                    *key,
                    slot.cursor.load(std::memory_order_relaxed),
                    queueAgeMs,
                    {},
                    0,
                    steadyTimeFromTick(observedTick),
                    slot.sessionSerial.load(std::memory_order_relaxed),
                    slot.handoffEpoch.load(std::memory_order_relaxed));
            } else {
                correlationDropped.fetch_add(1, std::memory_order_relaxed);
            }
            ++eventRead;
        }
    }

    void pollBus()
    {
        if (bus == nullptr) return;
        if (!hidGstFenceMatches(
                appliedSessionSerial, appliedHandoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) {
            while (GstMessage* stale = gst_bus_pop(bus)) {
                gst_message_unref(stale);
            }
            return;
        }
        while (GstMessage* message = gst_bus_pop(bus)) {
            // A boundary can advance while gst_bus_pop() is returning a
            // message. Recheck the complete fence immediately before acting
            // on ERROR/QOS so an old bus message cannot terminate the new
            // branch/session.
            const bool current = hidGstFenceMatches(
                appliedSessionSerial, appliedHandoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire));
            if (!current) {
                gst_message_unref(message);
                continue;
            }
            const auto type = GST_MESSAGE_TYPE(message);
            if (type == GST_MESSAGE_ERROR) {
                const auto reason = "video-gstreamer-error:" + gstErrorText(message);
                const auto key = appliedKey.value_or(EncodedStreamKey{});
                const auto expectedSerial = appliedSessionSerial;
                const auto expectedHandoff = appliedHandoffEpoch;
                gst_message_unref(message);
                if (hidGstFenceMatches(
                        expectedSerial, expectedHandoff,
                        owner->sessionSerial.load(std::memory_order_acquire),
                        owner->handoffEpoch.load(std::memory_order_acquire))) {
                    owner->markFatal(reason, key, expectedSerial, expectedHandoff);
                }
                return;
            }
            if (type == GST_MESSAGE_QOS) qos.fetch_add(1, std::memory_order_relaxed);
            gst_message_unref(message);
        }
    }

    void updateState()
    {
        updateRates(std::chrono::steady_clock::now());
        GstState current = GST_STATE_NULL;
        GstState pending = GST_STATE_VOID_PENDING;
        if (pipeline != nullptr) gst_element_get_state(pipeline, &current, &pending, 0);
        const auto now = gst_clock_get_time(owner->sharedClock);
        const auto base = pipeline == nullptr ? 0 : gst_element_get_base_time(pipeline);
        const auto running = now > base ? now - base : 0;
        runningTimeNs.store(running, std::memory_order_relaxed);
        const auto videoPts = lastPtsNs.load(std::memory_order_relaxed);
        const auto sinkPts = lastSinkPtsNs.load(std::memory_order_relaxed);
        ptsAheadNs.store(
            static_cast<std::int64_t>(videoPts) - static_cast<std::int64_t>(running),
            std::memory_order_relaxed);
        sinkPtsAheadNs.store(
            static_cast<std::int64_t>(sinkPts) - static_cast<std::int64_t>(running),
            std::memory_order_relaxed);
        if (appsrc != nullptr) {
            appsrcLevelBuffers.store(
                gst_app_src_get_current_level_buffers(GST_APP_SRC(appsrc)),
                std::memory_order_relaxed);
            appsrcLevelBytes.store(
                gst_app_src_get_current_level_bytes(GST_APP_SRC(appsrc)),
                std::memory_order_relaxed);
        }
        const auto caps = capsText(decodedPad);
        std::lock_guard<std::mutex> lock(statsMutex);
        pipelineState = stateName(current);
        if (pending != GST_STATE_VOID_PENDING) {
            pipelineState.append("->").append(stateName(pending));
        }
        if (!caps.empty()) {
            negotiatedCaps = caps;
            memoryType = caps.find("D3D11Memory") != std::string::npos
                ? "D3D11Memory" : "system-memory";
            if (memoryType != "D3D11Memory") {
                const auto expectedSerial = appliedSessionSerial;
                const auto expectedHandoff = appliedHandoffEpoch;
                if (hidGstFenceMatches(
                        expectedSerial, expectedHandoff,
                        owner->sessionSerial.load(std::memory_order_acquire),
                        owner->handoffEpoch.load(std::memory_order_acquire))) {
                    owner->markFatal(
                        "video-decoder-did-not-negotiate-d3d11-memory",
                        appliedKey.value_or(EncodedStreamKey{}),
                        expectedSerial, expectedHandoff);
                }
            }
        }
    }

    void updateRates(std::chrono::steady_clock::time_point now)
    {
        const auto currentInput = input.load(std::memory_order_relaxed);
        const auto currentSubmitted = submitted.load(std::memory_order_relaxed);
        const auto currentDecoded = decoded.load(std::memory_order_relaxed);
        const auto currentSink = sink.load(std::memory_order_relaxed);
        const auto currentPresented = presented.load(std::memory_order_relaxed);
        if (rateTick.time_since_epoch().count() != 0) {
            const auto elapsed = std::chrono::duration<double>(now - rateTick).count();
            if (elapsed > 0.0) {
                const auto rate = [elapsed](std::uint64_t value, std::uint64_t previous) {
                    return value >= previous
                        ? static_cast<double>(value - previous) / elapsed : 0.0;
                };
                const bool initialized = ratesValid.load(std::memory_order_relaxed);
                inputRate.store(smoothedRate(
                    inputRate.load(std::memory_order_relaxed),
                    rate(currentInput, lastRateInput), initialized),
                    std::memory_order_relaxed);
                submitRate.store(smoothedRate(
                    submitRate.load(std::memory_order_relaxed),
                    rate(currentSubmitted, lastRateSubmitted), initialized),
                    std::memory_order_relaxed);
                decodeRate.store(smoothedRate(
                    decodeRate.load(std::memory_order_relaxed),
                    rate(currentDecoded, lastRateDecoded), initialized),
                    std::memory_order_relaxed);
                sinkRate.store(smoothedRate(
                    sinkRate.load(std::memory_order_relaxed),
                    rate(currentSink, lastRateSink), initialized),
                    std::memory_order_relaxed);
                presentRate.store(smoothedRate(
                    presentRate.load(std::memory_order_relaxed),
                    rate(currentPresented, lastRatePresented), initialized),
                    std::memory_order_relaxed);
                ratesValid.store(true, std::memory_order_relaxed);
            }
        }
        rateTick = now;
        lastRateInput = currentInput;
        lastRateSubmitted = currentSubmitted;
        lastRateDecoded = currentDecoded;
        lastRateSink = currentSink;
        lastRatePresented = currentPresented;
    }

    Impl* owner = nullptr;
    mutable std::mutex queueMutex;
    std::condition_variable queueCv;
    std::condition_variable readyCv;
    std::deque<Control> controls;
    std::deque<Submission> submissions;
    std::uint64_t queuedBytes = 0;
    std::optional<EncodedStreamKey> admissionKey;
    std::optional<EncodedStreamKey> appliedKey;
    std::uint64_t admissionSessionSerial = 0;
    std::uint64_t appliedSessionSerial = 0;
    std::uint64_t admissionHandoffEpoch = 0;
    std::uint64_t appliedHandoffEpoch = 0;
    bool streamResetRequired = false;
    std::optional<EncodedMediaDescriptor> descriptor;
    std::atomic<bool> stopping{true};
    bool ready = false;
    bool started = false;
    std::string startFailure;
    std::string pipelineCodec;
    std::thread worker;

    GMainContext* mainContext = nullptr;
    GstElement* pipeline = nullptr;
    GstElement* appsrc = nullptr;
    GstElement* encodedQueue = nullptr;
    GstElement* parser = nullptr;
    GstElement* decoder = nullptr;
    GstElement* rawFilter = nullptr;
    GstElement* converter = nullptr;
    GstElement* videoSink = nullptr;
    GstBus* bus = nullptr;
    GstPad* decodedPad = nullptr;
    GstPad* sinkPad = nullptr;
    gulong decodedProbe = 0;
    gulong sinkProbe = 0;
    gulong presentSignal = 0;

    std::array<CorrelationSlot, kCorrelationSlots> correlations{};
    std::uint64_t correlationWrite = 0;
    std::array<PresentSlot, kCorrelationSlots> sinkReady{};
    std::array<PresentSlot, kCorrelationSlots> decodedEvents{};
    std::array<PresentSlot, kCorrelationSlots> presentEvents{};
    std::atomic<std::uint64_t> sinkWrite{0};
    std::atomic<std::uint64_t> sinkRead{0};
    std::atomic<std::uint64_t> decodedEventWrite{0};
    std::uint64_t decodedEventRead = 0;
    std::atomic<std::uint64_t> eventWrite{0};
    std::uint64_t eventRead = 0;
    bool lastSourceValid = false;
    bool forwardGapPending = false;
    bool branchAnchorValid = false;
    std::uint64_t branchAnchorCursorUs = 0;
    std::uint64_t branchAnchorTargetNs = 0;
    std::uint64_t previousSourceUs = 0;
    GstClockTime previousPts = GST_CLOCK_TIME_NONE;

    std::atomic<std::uint64_t> input{0};
    std::atomic<std::uint64_t> submitted{0};
    std::atomic<std::uint64_t> decoded{0};
    std::atomic<std::uint64_t> sink{0};
    std::atomic<std::uint64_t> presented{0};
    std::atomic<std::uint64_t> correlatedPresented{0};
    std::atomic<std::uint64_t> inputKeyframes{0};
    std::atomic<std::uint64_t> submittedKeyframes{0};
    std::atomic<std::uint64_t> decodedKeyframes{0};
    std::atomic<std::uint64_t> sinkKeyframes{0};
    std::atomic<std::uint64_t> presentedKeyframes{0};
    std::atomic<std::uint64_t> timestampClamps{0};
    std::atomic<std::uint64_t> forwardGapDropped{0};
    std::atomic<std::uint64_t> correlationDropped{0};
    std::atomic<std::uint64_t> backpressure{0};
    std::atomic<std::uint64_t> qos{0};
    std::atomic<std::uint64_t> appsrcLevelBuffers{0};
    std::atomic<std::uint64_t> appsrcLevelBytes{0};
    std::atomic<std::uint64_t> lastSourceUs{0};
    std::atomic<std::uint64_t> lastPtsNs{0};
    std::atomic<std::uint64_t> lastDurationNs{0};
    std::atomic<std::uint64_t> lastSinkPtsNs{0};
    std::atomic<std::uint64_t> lastPresentedPtsNs{0};
    std::atomic<std::uint64_t> runningTimeNs{0};
    std::atomic<std::int64_t> ptsAheadNs{0};
    std::atomic<std::int64_t> sinkPtsAheadNs{0};
    std::atomic<std::uint64_t> sourceToSubmitMs{0};
    std::atomic<std::uint64_t> submitToDecodeMs{0};
    std::atomic<std::uint64_t> decodeToPresentMs{0};
    std::chrono::steady_clock::time_point rateTick{};
    std::uint64_t lastRateInput = 0;
    std::uint64_t lastRateSubmitted = 0;
    std::uint64_t lastRateDecoded = 0;
    std::uint64_t lastRateSink = 0;
    std::uint64_t lastRatePresented = 0;
    std::atomic<double> inputRate{0.0};
    std::atomic<double> submitRate{0.0};
    std::atomic<double> decodeRate{0.0};
    std::atomic<double> sinkRate{0.0};
    std::atomic<double> presentRate{0.0};
    std::atomic<bool> ratesValid{false};

    mutable std::mutex statsMutex;
    std::string pipelineState = "NULL";
    std::string negotiatedCaps;
    std::string memoryType = "pending";
    std::string gpuAdapter;
    std::string gstreamerVersion;
    std::int64_t gpuAdapterLuid = 0;
    std::uint64_t gpuMemoryBudgetBytes = 0;
    std::uint64_t gpuMemoryUsageBytes = 0;
};

struct GStreamerAvBackend::Impl::HidGstAudioRenderer final
    : std::enable_shared_from_this<GStreamerAvBackend::Impl::HidGstAudioRenderer> {
    enum class ControlKind {
        SessionReset, BoundaryReset, Open, Close, SetMuted, SetDelay, Rephase, Recover
    };
    struct Control {
        ControlKind kind = ControlKind::Open;
        EncodedMediaDescriptor descriptor;
        EncodedStreamKey key;
        std::string sessionId;
        std::string reason;
        std::uint32_t value = 0;
        bool flag = false;
        std::uint64_t recoveryToken = 0;
        std::uint64_t sessionSerial = 0;
        std::uint64_t handoffEpoch = 0;
        std::uint64_t boundaryEpoch = 0;
    };
    struct Submission {
        EncodedMediaChunk chunk;
        std::uint64_t enqueuedTickNs = 0;
        std::uint64_t sessionSerial = 0;
        std::uint64_t handoffEpoch = 0;
    };

    explicit HidGstAudioRenderer(Impl* ownerIn) : owner(ownerIn) {}
    ~HidGstAudioRenderer() { stop(); }

    bool start(std::string& reason)
    {
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            stopping = false;
            ready = false;
            started = false;
            startFailure.clear();
            requestedMuted = owner->options.startMuted;
            requestedDelayMs = owner->options.audioDelayMs;
            // A renderer instance can be restarted after a fatal branch
            // error.  Start a fresh diagnostic segment sequence for the new
            // backend lifetime without touching any media queue.
            audioSegmentId.store(0, std::memory_order_relaxed);
            audioSegmentFirstCursorUs.store(0, std::memory_order_relaxed);
            audioSegmentFirstSamples.store(0, std::memory_order_relaxed);
            segmentAnchorPending = true;
        }
        auto self = shared_from_this();
        worker = std::thread([self = std::move(self)]() { self->threadMain(); });
        std::unique_lock<std::mutex> lock(queueMutex);
        readyCv.wait(lock, [this]() { return ready; });
        if (!started) {
            reason = startFailure.empty() ? "audio-pipeline-start-failed" : startFailure;
            lock.unlock();
            stop();
            return false;
        }
        return true;
    }

    void stop()
    {
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            stopping = true;
            started = false;
            controls.clear();
            submissions.clear();
            queuedBytes = 0;
            feederQueueMs.store(0, std::memory_order_relaxed);
        }
        queueCv.notify_all();
        if (worker.joinable() && worker.get_id() != std::this_thread::get_id()) {
            worker.join();
        }
    }

    void resetSession(std::string sessionId)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        const auto serial = owner->sessionSerial.load(std::memory_order_acquire);
        const auto handoff = owner->handoffEpoch.load(std::memory_order_acquire);
        purgeStaleLifecycleControlsLocked(serial, handoff);
        Control control;
        control.kind = ControlKind::SessionReset;
        control.sessionId = std::move(sessionId);
        control.sessionSerial = serial;
        control.handoffEpoch = handoff;
        controls.push_back(std::move(control));
        submissions.clear();
        queuedBytes = 0;
        feederQueueMs.store(0, std::memory_order_relaxed);
        admissionKey.reset();
        admissionSessionSerial = 0;
        admissionHandoffEpoch = 0;
        queueCv.notify_one();
    }

    void boundaryReset(std::uint64_t boundaryEpoch, std::uint64_t serial,
                       std::string reason)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        const auto handoff = owner->handoffEpoch.load(std::memory_order_acquire);
        purgeStaleLifecycleControlsLocked(serial, handoff);
        submissions.clear();
        queuedBytes = 0;
        feederQueueMs.store(0, std::memory_order_relaxed);
        admissionSessionSerial = serial;
        admissionHandoffEpoch = handoff;
        Control control;
        control.kind = ControlKind::BoundaryReset;
        control.boundaryEpoch = boundaryEpoch;
        control.reason = std::move(reason);
        control.sessionSerial = serial;
        control.handoffEpoch = admissionHandoffEpoch;
        controls.push_front(std::move(control));
        queueCv.notify_one();
    }

    void open(const EncodedMediaDescriptor& value)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        admissionKey = value.key;
        admissionSessionSerial = owner->sessionSerial.load(std::memory_order_acquire);
        admissionHandoffEpoch = owner->handoffEpoch.load(std::memory_order_acquire);
        submissions.clear();
        queuedBytes = 0;
        feederQueueMs.store(0, std::memory_order_relaxed);
        Control control;
        control.kind = ControlKind::Open;
        control.descriptor = value;
        control.sessionSerial = admissionSessionSerial;
        control.handoffEpoch = admissionHandoffEpoch;
        controls.push_back(std::move(control));
        queueCv.notify_one();
    }

    void close(const EncodedStreamKey& key)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        const auto serial = owner->sessionSerial.load(std::memory_order_acquire);
        const auto handoff = owner->handoffEpoch.load(std::memory_order_acquire);
        if (admissionKey.has_value() && sameKey(*admissionKey, key)) admissionKey.reset();
        admissionSessionSerial = 0;
        admissionHandoffEpoch = 0;
        for (auto it = submissions.begin(); it != submissions.end();) {
            if (sameKey(it->chunk.key, key)) {
                queuedBytes -= std::min<std::uint64_t>(queuedBytes, it->chunk.data.size());
                it = submissions.erase(it);
            } else {
                ++it;
            }
        }
        updateFeederQueueMsLocked();
        Control control;
        control.kind = ControlKind::Close;
        control.key = key;
        control.sessionSerial = serial;
        control.handoffEpoch = handoff;
        controls.push_back(std::move(control));
        queueCv.notify_one();
    }

    SubmitResult submit(const EncodedMediaChunk& chunk)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        if (stopping || !started) return SubmitResult::Stopped;
        if (!admissionKey.has_value() || !sameKey(*admissionKey, chunk.key)) {
            return SubmitResult::Stale;
        }
        if (chunk.data.empty()) return SubmitResult::Rejected;
        // Do not let an obsolete audio AU establish the session mapper.  The
        // admission fence is checked while holding the feeder lock, before
        // the AU is placed in the FIFO.
        if (!hidGstFenceMatches(
                admissionSessionSerial, admissionHandoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) {
            return SubmitResult::Stale;
        }
        if (!owner->ensureSessionPhase(
                sourceTimestampUs(chunk), admissionSessionSerial,
                admissionHandoffEpoch)) {
            return SubmitResult::Stale;
        }
        const auto bytes = static_cast<std::uint64_t>(chunk.data.size());
        if (hidGstBranchQueueWouldBlock(
                submissions.size(), queuedBytes, bytes,
                kHidGstAudioQueueBuffers, kHidGstAudioQueueBytes)) {
            backpressure.fetch_add(1, std::memory_order_relaxed);
            lastBackpressureTickNs.store(steadyTickNs(), std::memory_order_release);
            recentBackpressure.store(true, std::memory_order_release);
            return SubmitResult::WouldBlock;
        }
        submissions.push_back(Submission{
            chunk, steadyTickNs(), admissionSessionSerial, admissionHandoffEpoch});
        queuedBytes += bytes;
        updateFeederQueueMsLocked();
        input.fetch_add(1, std::memory_order_relaxed);
        lastAudioPacketTick.store(steadyTickNs(), std::memory_order_relaxed);
        recordGap(inputTick, inputLastGapUs, inputMaxGapUs);
        queueCv.notify_one();
        return SubmitResult::Submitted;
    }

    void setMuted(bool muted)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        requestedMuted = muted;
        Control control;
        control.kind = ControlKind::SetMuted;
        control.flag = muted;
        control.handoffEpoch = owner->handoffEpoch.load(std::memory_order_acquire);
        controls.push_back(std::move(control));
        queueCv.notify_one();
    }

    void setDelay(std::uint32_t delayMs)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        requestedDelayMs = delayMs;
        Control control;
        control.kind = ControlKind::SetDelay;
        control.value = delayMs;
        control.handoffEpoch = owner->handoffEpoch.load(std::memory_order_acquire);
        controls.push_back(std::move(control));
        queueCv.notify_one();
    }

    void recover(std::uint32_t streamId, std::string reason)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        if (!admissionKey.has_value() || admissionKey->streamId != streamId) return;
        const auto now = steadyTickNs();
        const auto previousRecoveryTick = lastRecoveryTickNs.load(
            std::memory_order_relaxed);
        if (previousRecoveryTick != 0 &&
            now - previousRecoveryTick <
                static_cast<std::uint64_t>(
                    nearcast::media::AudioLatencyPolicy::kMinimumRecoveryIntervalMs) *
                    1'000'000ULL) {
            return;
        }
        lastRecoveryTickNs.store(now, std::memory_order_relaxed);
        recoveryRequestSerial.fetch_add(1, std::memory_order_acq_rel);
        // Keep the cross-layer recovery fence alive until an AU from the
        // rebuilt branch has reached the sink. MediaCore must not infer a
        // second catch-up episode from temporary appsrc backpressure while
        // this branch-local recovery is still settling.
        beginDisciplineRecoveryFence();
        // A branch rebuild must not replay the encoded AUs that were queued
        // for the failed parser/sink generation.  Keep recovery audio-only,
        // but discard its feeder FIFO before the control thread tears down
        // appsrc so the replacement pipeline starts at the next live AU.
        submissions.clear();
        queuedBytes = 0;
        feederQueueMs.store(0, std::memory_order_relaxed);
        Control control;
        control.kind = ControlKind::Recover;
        control.key = *admissionKey;
        control.reason = std::move(reason);
        control.recoveryToken = ++recoveryToken;
        control.sessionSerial = admissionSessionSerial;
        control.handoffEpoch = admissionHandoffEpoch;
        controls.push_back(std::move(control));
        queueCv.notify_one();
    }

    // A media discontinuity is not a pipeline failure.  Flush only this
    // branch and discard encoded AUs that are already older than the new
    // source cursor; the next accepted AU establishes the fresh audio phase.
    // This control is deliberately separate from Recover, which rebuilds the
    // pipeline for an endpoint/GStreamer fatal error.
    void rephase(std::uint32_t streamId, std::string reason)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        if (!admissionKey.has_value() || admissionKey->streamId != streamId) return;
        const auto now = steadyTickNs();
        const auto previousRecoveryTick = lastRecoveryTickNs.load(
            std::memory_order_relaxed);
        if (previousRecoveryTick != 0 &&
            now - previousRecoveryTick <
                static_cast<std::uint64_t>(
                    nearcast::media::AudioLatencyPolicy::kMinimumRecoveryIntervalMs) *
                    1'000'000ULL) {
            return;
        }
        lastRecoveryTickNs.store(now, std::memory_order_relaxed);
        recoveryRequestSerial.fetch_add(1, std::memory_order_acq_rel);
        // A state-thread rephase can reset timelineValid before the resume AU
        // arrives. Establish the fence here rather than relying on push() to
        // observe decision.reanchor with an existing timeline.
        beginDisciplineRecoveryFence();
        if (reason == "audio-latency-catchup") {
            catchUpRequested.store(true, std::memory_order_release);
            catchUpCount.fetch_add(1, std::memory_order_relaxed);
            catchUpDroppedAu.fetch_add(
                static_cast<std::uint64_t>(submissions.size()),
                std::memory_order_relaxed);
        } else {
            rephaseCount.fetch_add(1, std::memory_order_relaxed);
        }
        timelineReanchors.fetch_add(1, std::memory_order_relaxed);
        queuedBytes = 0;
        submissions.clear();
        feederQueueMs.store(0, std::memory_order_relaxed);
        Control control;
        control.kind = ControlKind::Rephase;
        control.key = *admissionKey;
        control.reason = std::move(reason);
        control.sessionSerial = admissionSessionSerial;
        control.handoffEpoch = admissionHandoffEpoch;
        controls.push_front(std::move(control));
        queueCv.notify_one();
    }

    AudioPlaybackClockStats clockStats() const
    {
        AudioPlaybackClockStats result;
        result.valid = clockValid.load(std::memory_order_relaxed);
        result.anchorValid = result.valid;
        result.anchorCursorUs = firstSourceUs.load(std::memory_order_relaxed);
        result.submittedFrames = submittedSamples.load(std::memory_order_relaxed);
        result.paddingFrames = paddingSamples.load(std::memory_order_relaxed);
        result.playedFramesEstimate = playedSamples.load(std::memory_order_relaxed);
        result.sampleRate = sampleRate.load(std::memory_order_relaxed);
#if NEARCAST_ENABLE_HID_GSTREAMER
        // The 500 ms control/status tick is intentionally decoupled from the
        // media feeder.  Do not expose that tick's stale playedSamples value
        // to MediaCore: it can make the apparent A/V delta oscillate by half a
        // second even while the sink is continuously rendering.  Recompute
        // the estimate from the immutable first-sample target and the shared
        // monotonic Gst clock.  This is a clock read only; no Gst property,
        // bus, queue or sink lock is taken on the render path.
        const auto firstTarget = firstAbsoluteTargetNsAtomic.load(std::memory_order_acquire);
        const auto lastEnd = lastAbsoluteEndNsAtomic.load(std::memory_order_acquire);
        if (result.valid && firstTarget != 0 && owner != nullptr && owner->sharedClock != nullptr) {
            const auto now = gst_clock_get_time(owner->sharedClock);
            result.playedFramesEstimate = hidGstAudioPlayedSamplesFromTimeline(
                now,
                firstTarget,
                lastEnd,
                static_cast<std::uint64_t>(
                    requestedDelayMs.load(std::memory_order_relaxed)) * GST_MSECOND,
                result.submittedFrames,
                result.sampleRate);
            result.paddingFrames = result.submittedFrames - result.playedFramesEstimate;
        }
#endif
        return result;
    }

    bool recoveryPending() const
    {
        if (disciplineRecoveryPending.load(std::memory_order_acquire)) {
            return true;
        }
        const auto requested = recoveryRequestSerial.load(std::memory_order_acquire);
        const auto completed = recoveryCompletedSerial.load(std::memory_order_acquire);
        if (requested != completed) return true;
        const auto last = lastRecoveryTickNs.load(std::memory_order_relaxed);
        if (last == 0) return false;
        const auto now = steadyTickNs();
        return now >= last &&
            now - last <
            nearcast::media::AudioLatencyPolicy::kMinimumRecoveryIntervalMs *
                1'000'000ULL;
    }

    bool catchUpRequestedState() const
    {
        return catchUpRequested.load(std::memory_order_acquire);
    }

    void clearRecoveryFence()
    {
        recoveryCompletedSerial.store(
            recoveryRequestSerial.load(std::memory_order_acquire),
            std::memory_order_release);
        lastRecoveryTickNs.store(0, std::memory_order_relaxed);
        disciplineRecoveryPending.store(false, std::memory_order_release);
        catchUpRequested.store(false, std::memory_order_release);
        disciplineRecoverySubmitted.store(false, std::memory_order_relaxed);
        disciplineRecoveryBaselineRendered.store(0, std::memory_order_relaxed);
        disciplineRecoveryStartedNs.store(0, std::memory_order_relaxed);
    }

    void beginDisciplineRecoveryFence()
    {
        if (disciplineRecoveryPending.load(std::memory_order_acquire)) {
            return;
        }
        disciplineRecoveryBaselineRendered.store(
            sinkRendered.load(std::memory_order_relaxed),
            std::memory_order_relaxed);
        disciplineRecoveryStartedNs.store(steadyTickNs(), std::memory_order_relaxed);
        disciplineRecoverySubmitted.store(false, std::memory_order_relaxed);
        disciplineRecoveryPending.store(true, std::memory_order_release);
    }

    void markDisciplineRecoverySubmitted()
    {
        if (disciplineRecoveryPending.load(std::memory_order_acquire)) {
            disciplineRecoverySubmitted.store(true, std::memory_order_release);
        }
    }

    void updateDisciplineRecoveryFence(
        std::uint64_t nowTick,
        bool sinkProgress,
        bool sinkStatsAvailable,
        std::uint64_t queueMs)
    {
        if (!disciplineRecoveryPending.load(std::memory_order_acquire) ||
            !disciplineRecoverySubmitted.load(std::memory_order_acquire)) {
            return;
        }
        const auto baseline = disciplineRecoveryBaselineRendered.load(
            std::memory_order_relaxed);
        const auto rendered = sinkRendered.load(std::memory_order_relaxed);
        const auto started = disciplineRecoveryStartedNs.load(
            std::memory_order_relaxed);
        const bool renderedAfterFence = sinkStatsAvailable &&
            rendered > baseline;
        const bool settleExpired = started != 0 && nowTick >= started &&
            nowTick - started >=
                nearcast::media::AudioLatencyPolicy::kMinimumRecoveryIntervalMs *
                    1'000'000ULL;
        // A valid sink clears the fence only after it has rendered a post-
        // re-anchor AU.  If the sink does not expose rendered statistics,
        // fall back to the existing bounded settle interval once the Gst
        // queue has returned to the low watermark.
        if (renderedAfterFence ||
            (!sinkStatsAvailable && settleExpired &&
             queueMs <= nearcast::media::AudioLatencyPolicy::kTargetQueueAgeMs) ||
            (sinkProgress && settleExpired)) {
            disciplineRecoveryPending.store(false, std::memory_order_release);
            catchUpRequested.store(false, std::memory_order_release);
        }
    }

    void fillStats(AvBackendStats& out) const
    {
        out.audioInput = input.load(std::memory_order_relaxed);
        out.audioSubmitted = submitted.load(std::memory_order_relaxed);
        out.audioDecoded = decoded.load(std::memory_order_relaxed);
        out.audioSink = sink.load(std::memory_order_relaxed);
        out.audioInputFps = audioInputRate.load(std::memory_order_relaxed);
        out.audioSubmitFps = audioSubmitRate.load(std::memory_order_relaxed);
        out.audioDecodeFps = audioDecodeRate.load(std::memory_order_relaxed);
        out.audioSinkFps = audioSinkRate.load(std::memory_order_relaxed);
        out.audioRatesValid = audioRatesValid.load(std::memory_order_relaxed);
        out.audioBackpressure = backpressure.load(std::memory_order_relaxed);
        out.appsrcBackpressure += out.audioBackpressure;
        out.audioAppsrcLevelBuffers = appsrcLevelBuffers.load(std::memory_order_relaxed);
        out.audioAppsrcLevelBytes = appsrcLevelBytes.load(std::memory_order_relaxed);
        out.audioAppsrcQueueMs =
            appsrcLevelTimeNs.load(std::memory_order_relaxed) / GST_MSECOND;
        out.audioQueueLevelBuffers = queueLevelBuffers.load(std::memory_order_relaxed);
        out.audioQueueLevelBytes = queueLevelBytes.load(std::memory_order_relaxed);
        out.audioQueueLevelTimeNs = queueLevelTimeNs.load(std::memory_order_relaxed);
        out.audioGstQueueMs = out.audioQueueLevelTimeNs / GST_MSECOND;
        out.audioPtsBackward = ptsBackward.load(std::memory_order_relaxed);
        out.audioPtsMonotonicClamps = ptsMonotonicClamps.load(
            std::memory_order_relaxed);
        out.audioSegmentId = audioSegmentId.load(std::memory_order_relaxed);
        out.audioSegmentFirstCursorUs = audioSegmentFirstCursorUs.load(
            std::memory_order_relaxed);
        out.audioSegmentFirstSamples = audioSegmentFirstSamples.load(
            std::memory_order_relaxed);
        out.audioDeviceTimestampJumps = deviceTimestampJumps.load(std::memory_order_relaxed);
        out.audioTimelineReanchors = timelineReanchors.load(std::memory_order_relaxed);
        out.audioDevicePhaseErrorNs = devicePhaseErrorNs.load(std::memory_order_relaxed);
        out.audioClockState = hidGstAudioClockStateName(
            static_cast<HidGstAudioClockState>(
                audioClockState.load(std::memory_order_relaxed)));
        out.audioGapReason = hidGstAudioGapKindName(
            static_cast<HidGstAudioGapKind>(
                lastGapKind.load(std::memory_order_relaxed)));
        out.audioRecoveryAction = hidGstAudioRecoveryActionName(
            static_cast<HidGstAudioRecoveryAction>(
                lastRecoveryAction.load(std::memory_order_relaxed)));
        out.audioPhaseErrorMs = static_cast<double>(out.audioDevicePhaseErrorNs) /
            1'000'000.0;
        out.audioSourcePhaseDebtMs = sourcePhaseDebtMs.load(
            std::memory_order_relaxed);
        out.audioPlayoutQueueMs = playoutQueueMs.load(
            std::memory_order_relaxed);
        out.audioSinkStallMs = sinkStallMs.load(
            std::memory_order_relaxed);
        out.audioRateEstimatePpm = rateEstimatePpm.load(std::memory_order_relaxed);
        out.audioRateCorrectionPpm = rateCorrectionPpm.load(std::memory_order_relaxed);
        out.audioRephaseCount = rephaseCount.load(std::memory_order_relaxed);
        out.audioCatchupCount = catchUpCount.load(std::memory_order_relaxed);
        out.audioCatchupDroppedAu = catchUpDroppedAu.load(std::memory_order_relaxed);
        const auto lastPacketTick = lastAudioPacketTick.load(std::memory_order_relaxed);
        const auto nowTick = steadyTickNs();
        out.audioLastPacketAgeMs = lastPacketTick != 0 && nowTick > lastPacketTick
            ? (nowTick - lastPacketTick) / 1'000'000ULL
            : 0;
        out.audioFeederQueueMs = feederQueueMs.load(std::memory_order_relaxed);
        out.audioSinkRendered = sinkRendered.load(std::memory_order_relaxed);
        out.audioSinkDropped = sinkDropped.load(std::memory_order_relaxed);
        out.audioSinkStatsValid = sinkStatsValid.load(std::memory_order_relaxed);
        out.audioSinkSync = true;
        out.audioSinkProvideClock = false;
        out.audioSinkBufferTimeUs = sinkBufferTimeUs.load(std::memory_order_relaxed);
        out.audioSinkLatencyTimeUs = sinkLatencyTimeUs.load(std::memory_order_relaxed);
        out.audioMuted = muted.load(std::memory_order_relaxed);
        out.audioVolume = out.audioMuted ? 0.0 : 1.0;
        out.audioSinkMuteValid = true;
        out.audioSinkMute = out.audioMuted;
        out.audioSinkVolumeValid = true;
        out.audioSinkVolume = out.audioVolume;
        out.lastAudioSourceTimestampUs = lastSourceUs.load(std::memory_order_relaxed);
        out.lastAudioDevicePtsNs = lastDeviceTargetNs.load(std::memory_order_relaxed);
        out.lastAudioPtsNs = lastPtsNs.load(std::memory_order_relaxed);
        out.lastAudioDurationNs = lastDurationNs.load(std::memory_order_relaxed);
        out.lastAudioPtsDeltaNs = lastPtsDeltaNs.load(std::memory_order_relaxed);
        out.lastAudioPcmPtsNs = lastDecodedPtsNs.load(std::memory_order_relaxed);
        out.lastAudioSinkPtsNs = lastSinkPtsNs.load(std::memory_order_relaxed);
        out.audioInputLastGapUs = inputLastGapUs.load(std::memory_order_relaxed);
        out.audioInputMaxGapUs = inputMaxGapUs.load(std::memory_order_relaxed);
        out.audioSubmitLastGapUs = submitLastGapUs.load(std::memory_order_relaxed);
        out.audioSubmitMaxGapUs = submitMaxGapUs.load(std::memory_order_relaxed);
        out.audioDecodeLastGapUs = decodeLastGapUs.load(std::memory_order_relaxed);
        out.audioDecodeMaxGapUs = decodeMaxGapUs.load(std::memory_order_relaxed);
        out.audioSinkLastGapUs = sinkLastGapUs.load(std::memory_order_relaxed);
        out.audioSinkMaxGapUs = sinkMaxGapUs.load(std::memory_order_relaxed);
        out.audioInputSampleRate = sampleRate.load(std::memory_order_relaxed);
        out.audioPcmSampleRate = 48000;
        out.audioPcmChannels = 2;
        out.audioPcmFormat = "F32LE";
        {
            std::lock_guard<std::mutex> lock(statsMutex);
            out.audioPipelineState = pipelineState;
            out.audioDecoderFactory = decoderFactory;
            out.audioSinkFactory = sinkFactory;
            out.audioSinkDevice = sinkDevice;
            out.audioSinkDeviceName = sinkDeviceName;
            out.audioCaps = inputCapsText;
            out.audioPcmCaps = pcmCapsText;
        }
    }

    std::pair<std::uint64_t, std::uint64_t> queuedSnapshot() const
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        return {static_cast<std::uint64_t>(submissions.size()), queuedBytes};
    }

private:
    static bool isGlobalControl(ControlKind kind)
    {
        return kind == ControlKind::SetMuted || kind == ControlKind::SetDelay;
    }

    void purgeStaleLifecycleControlsLocked(
        std::uint64_t serial, std::uint64_t handoff)
    {
        controls.erase(
            std::remove_if(controls.begin(), controls.end(),
                [serial, handoff](const Control& control) {
                    if (isGlobalControl(control.kind)) return false;
                    return !hidGstFenceMatches(
                        control.sessionSerial, control.handoffEpoch,
                        serial, handoff);
                }),
            controls.end());
    }

    bool controlMayRun(const Control& control) const
    {
        const auto serial = owner->sessionSerial.load(std::memory_order_acquire);
        const auto handoff = owner->handoffEpoch.load(std::memory_order_acquire);
        return hidGstControlMayRun(
            isGlobalControl(control.kind)
                ? HidGstControlScope::Global
                : HidGstControlScope::Lifecycle,
            control.sessionSerial, control.handoffEpoch, serial, handoff);
    }

    void updateFeederQueueMsLocked()
    {
        if (submissions.size() < 2) {
            feederQueueMs.store(0, std::memory_order_relaxed);
            return;
        }
        const auto first = sourceTimestampUs(submissions.front().chunk);
        const auto last = sourceTimestampUs(submissions.back().chunk);
        feederQueueMs.store(
            last >= first ? (last - first) / 1000ULL : 0ULL,
            std::memory_order_relaxed);
    }

    std::string chooseDecoder()
    {
        static constexpr const char* candidates[] = {
            "fdkaacdec", "faad", "avdec_aac"};
        GstCaps* expected = gst_caps_new_simple(
            "audio/mpeg", "mpegversion", G_TYPE_INT, 4,
            "stream-format", G_TYPE_STRING, "raw", nullptr);
        if (expected == nullptr) return {};
        std::string selected;
        for (const auto* candidate : candidates) {
            GstElement* element = gst_element_factory_make(candidate, nullptr);
            if (element == nullptr) continue;
            GstPad* pad = gst_element_get_static_pad(element, "sink");
            GstCaps* caps = pad == nullptr ? nullptr : gst_pad_query_caps(pad, nullptr);
            const bool compatible = caps != nullptr && gst_caps_can_intersect(expected, caps);
            if (caps != nullptr) gst_caps_unref(caps);
            if (pad != nullptr) gst_object_unref(pad);
            gst_object_unref(element);
            if (compatible) { selected = candidate; break; }
        }
        gst_caps_unref(expected);
        return selected;
    }

    std::string chooseSink()
    {
        static constexpr const char* candidates[] = {"wasapi2sink", "wasapisink"};
        for (const auto* candidate : candidates) {
            GstElement* element = gst_element_factory_make(candidate, nullptr);
            if (element == nullptr) continue;
            const bool compatible = hasProperty(G_OBJECT(element), "sync") &&
                hasProperty(G_OBJECT(element), "provide-clock") &&
                enumPropertySupports(G_OBJECT(element), "slave-method", "resample") &&
                hasProperty(G_OBJECT(element), "ts-offset") &&
                hasProperty(G_OBJECT(element), "mute");
            gst_object_unref(element);
            if (compatible) return candidate;
        }
        return {};
    }

    bool makeElement(GstElement*& target, const char* factory, const char* name)
    {
        target = gst_element_factory_make(factory, name);
        if (target == nullptr) {
            startFailure = std::string("missing-element:") + factory;
            return false;
        }
        return true;
    }

    bool configureSink()
    {
        const auto endpoint = queryDefaultRenderEndpoint();
        {
            std::lock_guard<std::mutex> lock(statsMutex);
            sinkDevice = endpoint.has_value() ? endpoint->id : std::string{};
            sinkDeviceName = endpoint.has_value() ? endpoint->friendlyName : std::string{};
        }
        if (endpoint.has_value() && hasProperty(G_OBJECT(audioSink), "device")) {
            g_object_set(audioSink, "device", endpoint->id.c_str(), nullptr);
        }
        g_object_set(audioSink,
                     "sync", TRUE,
                     "provide-clock", FALSE,
                     "slave-method", GST_AUDIO_BASE_SINK_SLAVE_RESAMPLE,
                     "qos", FALSE,
                     "max-lateness", static_cast<gint64>(-1),
                     "ts-offset", static_cast<gint64>(requestedDelayMs) * GST_MSECOND,
                     nullptr);
        setBooleanIfPresent(G_OBJECT(audioSink), "async", FALSE);
        if (hasProperty(G_OBJECT(audioSink), "role")) {
            g_object_set(audioSink, "role", 0, nullptr);
        }
        applyMute(requestedMuted);
        return true;
    }

    bool buildPipeline()
    {
        const auto selectedDecoder = chooseDecoder();
        const auto selectedSink = chooseSink();
        if (selectedDecoder.empty()) {
            startFailure = "aac-decoder-no-raw-capability";
            return false;
        }
        if (selectedSink.empty()) {
            startFailure = "audio-sink-no-compatible-factory";
            return false;
        }
        ProbeRequirement requirement;
        requirement.requireVideo = false;
        requirement.requireAudio = true;
        requirement.requireD3d11 = false;
        requirement.audioElements = {
            "appsrc", "queue", "aacparse", selectedDecoder,
            "audioconvert", "audioresample", "capsfilter", "volume", selectedSink};
        const auto probe = ProbeGStreamerRuntime(requirement);
        if (!probe.ok()) {
            startFailure = probe.failureReason.empty()
                ? "gstreamer-audio-probe-failed" : probe.failureReason;
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(statsMutex);
            decoderFactory = selectedDecoder;
            sinkFactory = selectedSink;
            gstreamerVersion = probe.version;
        }
        pipeline = gst_pipeline_new("nearcast-hid-audio");
        if (pipeline == nullptr ||
            !makeElement(appsrc, "appsrc", "hid-audio-src") ||
            !makeElement(encodedQueue, "queue", "hid-audio-encoded-queue") ||
            !makeElement(parser, "aacparse", "hid-audio-parse") ||
            !makeElement(decoder, selectedDecoder.c_str(), "hid-audio-dec") ||
            !makeElement(converter, "audioconvert", "hid-audio-convert") ||
            !makeElement(resampler, "audioresample", "hid-audio-resample") ||
            !makeElement(outputCaps, "capsfilter", "hid-audio-output-caps") ||
            !makeElement(volume, "volume", "hid-audio-volume") ||
            !makeElement(audioSink, selectedSink.c_str(), "hid-audio-sink")) {
            if (startFailure.empty()) startFailure = "audio-pipeline-create-failed";
            return false;
        }
        if (!hasProperty(G_OBJECT(audioSink), "provide-clock") ||
            !hasProperty(G_OBJECT(audioSink), "sync") ||
            !hasProperty(G_OBJECT(audioSink), "slave-method")) {
            startFailure = "audio-sink-resample-slave-method-missing";
            return false;
        }
        gst_pipeline_use_clock(GST_PIPELINE(pipeline), owner->sharedClock);
        g_object_set(appsrc,
                     "is-live", TRUE,
                     "format", GST_FORMAT_TIME,
                     "block", FALSE,
                     "max-buffers", static_cast<guint64>(kHidGstAudioQueueBuffers),
                     "max-bytes", static_cast<guint64>(kHidGstAudioQueueBytes),
                     "max-time", static_cast<guint64>(kHidGstAudioQueueTimeNs),
                     "do-timestamp", FALSE,
                     nullptr);
        if (hasProperty(G_OBJECT(appsrc), "leaky-type")) {
            g_object_set(appsrc, "leaky-type", GST_APP_LEAKY_TYPE_NONE, nullptr);
        }
        g_object_set(encodedQueue,
                     "max-size-buffers", static_cast<guint>(kHidGstAudioQueueBuffers),
                     "max-size-bytes", static_cast<guint>(kHidGstAudioQueueBytes),
                     "max-size-time", static_cast<guint64>(kHidGstAudioQueueTimeNs),
                     "leaky", 0,
                     nullptr);
        GstCaps* output = gst_caps_new_simple(
            "audio/x-raw",
            "format", G_TYPE_STRING, "F32LE",
            "rate", G_TYPE_INT, 48000,
            "channels", G_TYPE_INT, 2,
            "layout", G_TYPE_STRING, "interleaved",
            nullptr);
        if (output == nullptr) {
            startFailure = "audio-output-caps-create-failed";
            return false;
        }
        g_object_set(outputCaps, "caps", output, nullptr);
        gst_caps_unref(output);
        if (!configureSink()) return false;
        gst_bin_add_many(GST_BIN(pipeline), appsrc, encodedQueue, parser, decoder,
                         converter, resampler, outputCaps, volume, audioSink, nullptr);
        if (!gst_element_link_many(appsrc, encodedQueue, parser, decoder, converter,
                                   resampler, outputCaps, volume, audioSink, nullptr)) {
            startFailure = "audio-pipeline-link-failed";
            return false;
        }
        decodedPad = gst_element_get_static_pad(decoder, "src");
        sinkPad = gst_element_get_static_pad(audioSink, "sink");
        if (decodedPad == nullptr || sinkPad == nullptr) {
            startFailure = "audio-diagnostic-pad-missing";
            return false;
        }
        decodedProbe = gst_pad_add_probe(
            decodedPad, GST_PAD_PROBE_TYPE_BUFFER, &HidGstAudioRenderer::onDecoded, this, nullptr);
        sinkProbe = gst_pad_add_probe(
            sinkPad, GST_PAD_PROBE_TYPE_BUFFER, &HidGstAudioRenderer::onSink, this, nullptr);
        if (decodedProbe == 0 || sinkProbe == 0) {
            startFailure = "audio-callback-install-failed";
            return false;
        }
        bus = gst_element_get_bus(pipeline);
        if (bus == nullptr) {
            startFailure = "audio-bus-create-failed";
            return false;
        }
        if (gst_element_set_state(pipeline, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE ||
            gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
            startFailure = "audio-pipeline-state-failed";
            return false;
        }
        GstState current = GST_STATE_NULL;
        GstState pending = GST_STATE_VOID_PENDING;
        const auto settled = gst_element_get_state(
            pipeline, &current, &pending, 5 * GST_SECOND);
        if (settled == GST_STATE_CHANGE_FAILURE ||
            (current < GST_STATE_PAUSED && pending != GST_STATE_PLAYING)) {
            startFailure = "audio-pipeline-playing-not-reached";
            return false;
        }
        applyMute(requestedMuted);
        updateState();
        return true;
    }

    void stopEndpointNotifications()
    {
        if (endpointEnumerator != nullptr && endpointNotifier != nullptr) {
            endpointEnumerator->UnregisterEndpointNotificationCallback(
                endpointNotifier.Get());
        }
        endpointNotifier.Reset();
        endpointEnumerator.Reset();
    }

    void startEndpointNotifications()
    {
        stopEndpointNotifications();
        if (!endpointComReady) {
            owner->log(
                "HID GStreamer audio endpoint notifications unavailable; polling enabled");
            return;
        }
        if (FAILED(CoCreateInstance(
                __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                IID_PPV_ARGS(&endpointEnumerator)))) {
            owner->log(
                "HID GStreamer audio endpoint enumerator creation failed; polling enabled");
            return;
        }
        endpointNotifier.Attach(new DefaultRenderEndpointNotifier(
            endpointNotificationGeneration, queueCv));
        const auto hr = endpointEnumerator->RegisterEndpointNotificationCallback(
            endpointNotifier.Get());
        if (FAILED(hr)) {
            owner->log(
                "HID GStreamer audio endpoint notification registration failed; polling enabled");
            stopEndpointNotifications();
            return;
        }
        endpointHandledGeneration = endpointNotificationGeneration.load(
            std::memory_order_acquire);
    }

    void checkDefaultRenderEndpoint(std::chrono::steady_clock::time_point now)
    {
        const auto generation = endpointNotificationGeneration.load(
            std::memory_order_acquire);
        if (generation == endpointHandledGeneration && now < nextEndpointPoll) {
            return;
        }
        nextEndpointPoll = now + kStatusInterval;

        const auto endpoint = queryDefaultRenderEndpoint();
        if (!endpoint.has_value()) {
            owner->log("HID GStreamer audio-sink-device-query-failed");
            return;
        }
        std::string configured;
        {
            std::lock_guard<std::mutex> lock(statsMutex);
            configured = sinkDevice;
        }
        const bool activeStream = appliedKey.has_value() &&
            !streamResetRequired && pipeline != nullptr;
        if (!activeStream && streamResetRequired) {
            endpointHandledGeneration = generation;
            return;
        }
        const auto action = defaultRenderEndpointAction(
            true, configured, endpoint->id, activeStream);
        if (action == DefaultRenderEndpointAction::Retry) return;
        if (action == DefaultRenderEndpointAction::None) {
            endpointHandledGeneration = generation;
            return;
        }

        owner->log(
            "HID GStreamer default render endpoint changed old=" + configured +
            " new=" + endpoint->id);
        if (action == DefaultRenderEndpointAction::RecoverActiveStream) {
            const auto recoveryBefore = recoveryRequestSerial.load(
                std::memory_order_acquire);
            recover(appliedKey->streamId, "default-render-device-changed");
            if (recoveryRequestSerial.load(std::memory_order_acquire) !=
                recoveryBefore) {
                endpointHandledGeneration = generation;
            }
        } else {
            streamResetRequired = true;
            endpointHandledGeneration = generation;
        }
    }

    void destroyPipeline()
    {
        if (pipeline != nullptr) {
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_element_get_state(pipeline, nullptr, nullptr, 5 * GST_SECOND);
        }
        if (decodedPad != nullptr && decodedProbe != 0) {
            gst_pad_remove_probe(decodedPad, decodedProbe);
            decodedProbe = 0;
        }
        if (sinkPad != nullptr && sinkProbe != 0) {
            gst_pad_remove_probe(sinkPad, sinkProbe);
            sinkProbe = 0;
        }
        if (decodedPad != nullptr) { gst_object_unref(decodedPad); decodedPad = nullptr; }
        if (sinkPad != nullptr) { gst_object_unref(sinkPad); sinkPad = nullptr; }
        if (bus != nullptr) { gst_object_unref(bus); bus = nullptr; }
        releaseUnparented(appsrc);
        releaseUnparented(encodedQueue);
        releaseUnparented(parser);
        releaseUnparented(decoder);
        releaseUnparented(converter);
        releaseUnparented(resampler);
        releaseUnparented(outputCaps);
        releaseUnparented(volume);
        releaseUnparented(audioSink);
        if (pipeline != nullptr) { gst_object_unref(pipeline); pipeline = nullptr; }
        appsrc = encodedQueue = parser = decoder = converter = resampler = nullptr;
        outputCaps = volume = audioSink = nullptr;
        sinkStallWatchdog.resetForPipeline();
        std::lock_guard<std::mutex> lock(statsMutex);
        pipelineState = "NULL";
    }

    void threadMain()
    {
        const auto comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        endpointComReady = SUCCEEDED(comResult) || comResult == RPC_E_CHANGED_MODE;
        endpointComUninitialize = SUCCEEDED(comResult);
        mainContext = g_main_context_new();
        if (mainContext == nullptr) {
            if (endpointComUninitialize) CoUninitialize();
            endpointComReady = false;
            endpointComUninitialize = false;
            publishReady(false, "audio-main-context-create-failed");
            return;
        }
        g_main_context_push_thread_default(mainContext);
        if (!buildPipeline()) {
            const auto reason = startFailure.empty()
                ? "audio-pipeline-build-failed" : startFailure;
            destroyPipeline();
            g_main_context_pop_thread_default(mainContext);
            g_main_context_unref(mainContext);
            mainContext = nullptr;
            if (endpointComUninitialize) CoUninitialize();
            endpointComReady = false;
            endpointComUninitialize = false;
            publishReady(false, reason);
            return;
        }
        startEndpointNotifications();
        publishReady(true, {});
        auto nextStatus = std::chrono::steady_clock::now();
        for (;;) {
            if (owner->fatal.load(std::memory_order_acquire)) break;
            pollBus();
            while (g_main_context_iteration(mainContext, FALSE)) {}
            const auto now = std::chrono::steady_clock::now();
            checkDefaultRenderEndpoint(now);
            if (now >= nextStatus) {
                updateState();
                nextStatus = now + kStatusInterval;
            }
            Control control;
            Submission submission;
            bool haveControl = false;
            bool haveSubmission = false;
            {
                std::unique_lock<std::mutex> lock(queueMutex);
                if (stopping) break;
                if (!controls.empty()) {
                    control = std::move(controls.front());
                    controls.pop_front();
                    haveControl = true;
                } else if (!submissions.empty() && !appsrcFull(submissions.front())) {
                    submission = std::move(submissions.front());
                    queuedBytes -= std::min<std::uint64_t>(
                        queuedBytes, submission.chunk.data.size());
                    submissions.pop_front();
                    updateFeederQueueMsLocked();
                    haveSubmission = true;
                } else {
                    queueCv.wait_for(lock, std::chrono::milliseconds(3));
                }
            }
            if (haveControl && controlMayRun(control)) {
                process(control);
            }
            if (haveSubmission) push(std::move(submission));
        }
        stopEndpointNotifications();
        destroyPipeline();
        g_main_context_pop_thread_default(mainContext);
        g_main_context_unref(mainContext);
        mainContext = nullptr;
        if (endpointComUninitialize) CoUninitialize();
        endpointComReady = false;
        endpointComUninitialize = false;
    }

    void publishReady(bool success, std::string reason)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        started = success;
        ready = true;
        startFailure = std::move(reason);
        readyCv.notify_all();
    }

    bool appsrcFull(const Submission& incoming)
    {
        if (appsrc == nullptr) return false;
        const auto buffers = static_cast<std::uint64_t>(
            gst_app_src_get_current_level_buffers(GST_APP_SRC(appsrc)));
        const auto bytes = static_cast<std::uint64_t>(
            gst_app_src_get_current_level_bytes(GST_APP_SRC(appsrc)));
        appsrcLevelBuffers.store(buffers, std::memory_order_relaxed);
        appsrcLevelBytes.store(bytes, std::memory_order_relaxed);
        return hidGstBranchQueueWouldBlock(
            static_cast<std::size_t>(buffers), bytes,
            static_cast<std::uint64_t>(incoming.chunk.data.size()),
            kHidGstAudioQueueBuffers, kHidGstAudioQueueBytes);
    }

    void process(const Control& control)
    {
        // Pipeline rebuilds can wait on WASAPI/device state.  An already
        // dequeued control must not publish its old applied fence after a
        // newer session or handoff boundary wins during that wait.
        if (!controlMayRun(control)) return;
        switch (control.kind) {
        case ControlKind::SessionReset:
        {
            clearRecoveryFence();
            const auto previousKey = appliedKey;
            const auto previousDescriptor = descriptor;
            const auto previousSessionSerial = appliedSessionSerial;
            const auto previousHandoffEpoch = appliedHandoffEpoch;
            appliedKey.reset();
            appliedSessionSerial = 0;
            appliedHandoffEpoch = 0;
            descriptor.reset();
            if (!resetPipelineForStreamBoundary(
                    control.sessionSerial, control.handoffEpoch)) {
                if (!controlMayRun(control)) {
                    appliedKey = previousKey;
                    descriptor = previousDescriptor;
                    appliedSessionSerial = previousSessionSerial;
                    appliedHandoffEpoch = previousHandoffEpoch;
                    return;
                }
                owner->markFatal(
                    "audio-pipeline-session-reset-failed", EncodedStreamKey{},
                    control.sessionSerial, control.handoffEpoch);
                return;
            }
            if (!controlMayRun(control)) {
                appliedKey = previousKey;
                descriptor = previousDescriptor;
                appliedSessionSerial = previousSessionSerial;
                appliedHandoffEpoch = previousHandoffEpoch;
                return;
            }
            flush();
            resetTimeline();
            appliedSessionSerial = control.sessionSerial;
            appliedHandoffEpoch = control.handoffEpoch;
            recoveryState.reset();
            break;
        }
        case ControlKind::BoundaryReset:
            clearRecoveryFence();
            if (!resetPipelineForStreamBoundary(
                    control.sessionSerial, control.handoffEpoch)) {
                owner->markFatal("audio-pipeline-boundary-reset-failed",
                                 appliedKey.value_or(EncodedStreamKey{}),
                                 control.sessionSerial, control.handoffEpoch);
                return;
            }
            if (!controlMayRun(control)) return;
            flush();
            resetTimeline();
            appliedSessionSerial = control.sessionSerial;
            appliedHandoffEpoch = control.handoffEpoch;
            recoveryState.reset();
            discontinuityPending = true;
            owner->log("HID GStreamer audio boundary epoch=" +
                std::to_string(control.boundaryEpoch) + " reason=" +
                control.reason);
            break;
        case ControlKind::Open:
            clearRecoveryFence();
            // A stale recovery may have deliberately torn down the branch
            // after its control fence was superseded.  Do not let the next
            // Open call flush or apply caps to a null appsrc; rebuild the
            // branch on the Open control's fence first.
            if (streamResetRequired || pipeline == nullptr) {
                if (!resetPipelineForStreamBoundary(
                        control.sessionSerial, control.handoffEpoch)) {
                    if (!controlMayRun(control)) return;
                    owner->markFatal(
                        "audio-pipeline-stream-reset-failed",
                        control.descriptor.key,
                        control.sessionSerial, control.handoffEpoch);
                    return;
                }
                if (!controlMayRun(control)) return;
                streamResetRequired = false;
            }
            if (!controlMayRun(control)) return;
            flush();
            resetTimeline();
            recoveryState.reset();
            appliedKey = control.descriptor.key;
            appliedSessionSerial = control.sessionSerial;
            appliedHandoffEpoch = control.handoffEpoch;
            descriptor = control.descriptor;
            if (!applyInputCaps(
                    control.descriptor, control.sessionSerial,
                    control.handoffEpoch)) {
                // A failed caps install leaves this branch unusable even when
                // the failure was caused by a fence change.  Force the next
                // Open/boundary control to rebuild before accepting an AU.
                streamResetRequired = true;
                return;
            }
            if (!controlMayRun(control)) {
                streamResetRequired = true;
                return;
            }
            applyMute(requestedMuted);
            break;
        case ControlKind::Close:
            clearRecoveryFence();
            if (appliedKey.has_value() && sameKey(*appliedKey, control.key)) {
                appliedKey.reset();
                appliedSessionSerial = 0;
                appliedHandoffEpoch = 0;
                descriptor.reset();
                streamResetRequired = true;
                flush();
                resetTimeline();
            }
            break;
        case ControlKind::SetMuted:
            applyMute(control.flag);
            break;
        case ControlKind::SetDelay:
            requestedDelayMs = control.value;
            if (audioSink != nullptr) {
                g_object_set(audioSink, "ts-offset",
                             static_cast<gint64>(requestedDelayMs) * GST_MSECOND,
                             nullptr);
            }
            break;
        case ControlKind::Rephase:
            if (appliedKey.has_value() && sameKey(*appliedKey, control.key)) {
                flush();
                const bool clearRate =
                    control.reason == "cursor-mismatch" ||
                    control.reason == "cursor-hard-jump";
                resetTimeline(!clearRate);
                // The shared session phase map is immutable during branch
                // recovery.  The next AU supplies its cursor and the audio
                // discipline chooses the mapped target or the live target if
                // the mapped target has already expired.
            }
            break;
        case ControlKind::Recover:
            recoverPipeline(control);
            break;
        }
    }

    bool resetPipelineForStreamBoundary(
        std::uint64_t expectedSessionSerial = 0,
        std::uint64_t expectedHandoffEpoch = 0)
    {
        if (!hidGstFenceMatches(
                expectedSessionSerial, expectedHandoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) {
            streamResetRequired = true;
            return false;
        }
        owner->log("HID GStreamer audio pipeline boundary reset begin");
        // A flush clears buffers, but it does not reset the AAC parser,
        // decoder, WASAPI sink buffer or the branch base-time.  After an
        // AirPlay handoff those objects can retain audio from the previous
        // HID generation and turn the first new packets into a long delayed
        // tail.  Keep this transition on the audio control thread and make
        // the same explicit NULL -> READY -> PLAYING boundary as video.
        // A stale recovery may already have destroyed the old branch.  The
        // current-fence Open control still needs a fresh pipeline, so treat a
        // null pipeline as an empty boundary rather than escalating a false
        // fatal before attempting the rebuild.
        if (pipeline != nullptr) destroyPipeline();
        startFailure.clear();
        if (!buildPipeline()) {
            streamResetRequired = true;
            std::lock_guard<std::mutex> lock(statsMutex);
            pipelineState = "NULL-failed";
            return false;
        }
        // The boundary rebuild creates a fresh appsrc/parser/decoder chain.
        // Reinstall the negotiated ADTS/LOAS caps before the first post-
        // handoff AU; otherwise the new parser can remain uncapped and the
        // first audio packets are silently rejected during negotiation.
        if (descriptor.has_value()) {
            if (!applyInputCaps(
                    *descriptor, expectedSessionSerial, expectedHandoffEpoch)) {
                streamResetRequired = true;
                destroyPipeline();
                return false;
            }
        }
        if (!hidGstFenceMatches(
                expectedSessionSerial, expectedHandoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) {
            streamResetRequired = true;
            destroyPipeline();
            return false;
        }
        streamResetRequired = false;
        applyMute(requestedMuted);
        owner->log("HID GStreamer audio pipeline boundary reset complete state=PLAYING");
        return true;
    }

    bool applyInputCaps(
        const EncodedMediaDescriptor& value,
        std::uint64_t expectedSessionSerial = 0,
        std::uint64_t expectedHandoffEpoch = 0)
    {
        const auto fenceIsCurrent = [this, expectedSessionSerial,
                                     expectedHandoffEpoch]() {
            return hidGstFenceMatches(
                expectedSessionSerial, expectedHandoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire));
        };
        if (appsrc == nullptr || !fenceIsCurrent()) {
            return false;
        }
        const auto spec = ResolveAudioInputCaps(value);
        if (!spec) {
            // A caps failure from an obsolete branch must never terminate the
            // replacement session.  Conversely, a current branch failure is
            // fatal, but only after the complete double fence is validated.
            if (fenceIsCurrent()) {
                owner->markFatal(
                    spec.failureReason, value.key, expectedSessionSerial,
                    expectedHandoffEpoch);
            }
            return false;
        }
        sampleRate.store(spec.sampleRate, std::memory_order_relaxed);
        clockDiscipline.open(spec.sampleRate);
        transportFormat = spec.streamFormat;
        GstCaps* caps = gst_caps_new_simple(
            spec.mediaType.c_str(),
            "mpegversion", G_TYPE_INT, spec.mpegVersion,
            "stream-format", G_TYPE_STRING, spec.streamFormat.c_str(),
            "rate", G_TYPE_INT, static_cast<gint>(spec.sampleRate),
            "channels", G_TYPE_INT, static_cast<gint>(spec.channels),
            nullptr);
        gst_app_src_set_caps(GST_APP_SRC(appsrc), caps);
        gchar* raw = gst_caps_to_string(caps);
        {
            std::lock_guard<std::mutex> lock(statsMutex);
            inputCapsText = raw == nullptr ? std::string{} : std::string(raw);
        }
        g_free(raw);
        gst_caps_unref(caps);
        return fenceIsCurrent();
    }

    void applyMute(bool value)
    {
        requestedMuted = value;
        muted.store(value, std::memory_order_relaxed);
        const auto level = value ? 0.0 : 1.0;
        if (volume != nullptr) g_object_set(volume, "volume", level, nullptr);
        if (audioSink != nullptr) {
            setBooleanIfPresent(G_OBJECT(audioSink), "mute", value);
            if (hasProperty(G_OBJECT(audioSink), "volume")) {
                g_object_set(audioSink, "volume", level, nullptr);
            }
            if (GST_IS_STREAM_VOLUME(audioSink)) {
                gst_stream_volume_set_volume(
                    GST_STREAM_VOLUME(audioSink), GST_STREAM_VOLUME_FORMAT_LINEAR, level);
                gst_stream_volume_set_mute(GST_STREAM_VOLUME(audioSink), value);
            }
        }
    }

    void flush()
    {
        if (appsrc == nullptr) return;
        // Fence bus errors from the previous stream generation as well as
        // queued buffers. Any message posted after the fence belongs to the
        // newly applied key.
        if (bus != nullptr) gst_bus_set_flushing(bus, TRUE);
        gst_element_send_event(appsrc, gst_event_new_flush_start());
        gst_element_send_event(appsrc, gst_event_new_flush_stop(FALSE));
        if (bus != nullptr) gst_bus_set_flushing(bus, FALSE);
        discontinuityPending = true;
    }

    // SourceSilenceResume starts a new audio-only segment.  Clear only the
    // submitted timeline bookkeeping here; the new anchor has already been
    // computed by HidGstAudioClockDiscipline::observe().  This must happen
    // before the monotonic PTS fence below, otherwise a stale future endpoint
    // (for example now + 1.6 s from the old session phase map) would clamp the
    // first resumed AU back into that debt.
    void clearSubmittedTimelineForSourceResume()
    {
        timelineValid = false;
        firstAbsoluteTargetNs = 0;
        firstAbsoluteTargetNsAtomic.store(0, std::memory_order_release);
        lastAbsoluteEndNsAtomic.store(0, std::memory_order_release);
        firstSourceUs.store(0, std::memory_order_relaxed);
        submittedSamples.store(0, std::memory_order_relaxed);
        playedSamples.store(0, std::memory_order_relaxed);
        paddingSamples.store(0, std::memory_order_relaxed);
        clockValid.store(false, std::memory_order_relaxed);
        lastSourceUs.store(0, std::memory_order_relaxed);
        lastDeviceTargetNs.store(0, std::memory_order_relaxed);
        lastPtsNs.store(0, std::memory_order_relaxed);
        lastDurationNs.store(0, std::memory_order_relaxed);
        lastPtsDeltaNs.store(0, std::memory_order_relaxed);
        devicePhaseErrorNs.store(0, std::memory_order_relaxed);
        sourcePhaseDebtMs.store(0, std::memory_order_relaxed);
        playoutQueueMs.store(0, std::memory_order_relaxed);
        discontinuityPending = true;
    }

    void discardQueuedAudioForSourceResume(std::uint64_t resumeCursorUs)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        // Drop only AUs at or before the resume cursor.  The currently popped
        // AU establishes the new segment; a later cursor already belongs to
        // the live post-resume stream and should not be needlessly discarded.
        for (auto it = submissions.begin(); it != submissions.end();) {
            if (sourceTimestampUs(it->chunk) <= resumeCursorUs) {
                queuedBytes -= std::min<std::uint64_t>(
                    queuedBytes, it->chunk.data.size());
                it = submissions.erase(it);
            } else {
                ++it;
            }
        }
        updateFeederQueueMsLocked();
    }

    void clearSubmittedPtsFenceForSourceResume()
    {
        lastPtsNs.store(0, std::memory_order_relaxed);
        lastDurationNs.store(0, std::memory_order_relaxed);
        lastPtsDeltaNs.store(0, std::memory_order_relaxed);
        lastDecodedPtsNs.store(0, std::memory_order_relaxed);
        lastSinkPtsNs.store(0, std::memory_order_relaxed);
    }

    void resetTimeline(bool preserveRate = false)
    {
        // Every explicit branch timeline reset starts a new diagnostic
        // segment.  Keep the first-AU anchor separate so a status snapshot
        // can distinguish "new segment, no AU yet" from an anchored segment.
        audioSegmentId.fetch_add(1, std::memory_order_relaxed);
        audioSegmentFirstCursorUs.store(0, std::memory_order_relaxed);
        audioSegmentFirstSamples.store(0, std::memory_order_relaxed);
        segmentAnchorPending = true;
        timelineValid = false;
        firstAbsoluteTargetNs = 0;
        firstAbsoluteTargetNsAtomic.store(0, std::memory_order_release);
        lastAbsoluteEndNsAtomic.store(0, std::memory_order_release);
        cumulativeSamples = 0;
        if (preserveRate) {
            clockDiscipline.rephase();
        } else {
            clockDiscipline.reset();
        }
        audioClockState.store(
            static_cast<int>(clockDiscipline.state()),
            std::memory_order_relaxed);
        lastGapKind.store(
            static_cast<int>(HidGstAudioGapKind::Continuous),
            std::memory_order_relaxed);
        lastRecoveryAction.store(
            static_cast<int>(HidGstAudioRecoveryAction::ContinuePll),
            std::memory_order_relaxed);
        rateEstimatePpm.store(
            clockDiscipline.rateEstimatePpm(), std::memory_order_relaxed);
        rateCorrectionPpm.store(
            clockDiscipline.rateCorrectionPpm(), std::memory_order_relaxed);
        firstSourceUs.store(0, std::memory_order_relaxed);
        submittedSamples.store(0, std::memory_order_relaxed);
        playedSamples.store(0, std::memory_order_relaxed);
        paddingSamples.store(0, std::memory_order_relaxed);
        clockValid.store(false, std::memory_order_relaxed);
        lastSourceUs.store(0, std::memory_order_relaxed);
        lastDeviceTargetNs.store(0, std::memory_order_relaxed);
        lastPtsNs.store(0, std::memory_order_relaxed);
        lastDurationNs.store(0, std::memory_order_relaxed);
        lastPtsDeltaNs.store(0, std::memory_order_relaxed);
        lastDecodedPtsNs.store(0, std::memory_order_relaxed);
        lastSinkPtsNs.store(0, std::memory_order_relaxed);
        appsrcLevelTimeNs.store(0, std::memory_order_relaxed);
        queueLevelTimeNs.store(0, std::memory_order_relaxed);
        devicePhaseErrorNs.store(0, std::memory_order_relaxed);
        sourcePhaseDebtMs.store(0, std::memory_order_relaxed);
        playoutQueueMs.store(0, std::memory_order_relaxed);
        sinkStallMs.store(0, std::memory_order_relaxed);
        lastBackpressureTickNs.store(0, std::memory_order_release);
        recentBackpressure.store(false, std::memory_order_release);
        phaseDebtSamples = 0;
        discontinuityPending = true;
        audioRateTick = {};
        lastAudioRateInput = input.load(std::memory_order_relaxed);
        lastAudioRateSubmitted = submitted.load(std::memory_order_relaxed);
        lastAudioRateDecoded = decoded.load(std::memory_order_relaxed);
        lastAudioRateSink = sink.load(std::memory_order_relaxed);
        audioInputRate.store(0.0, std::memory_order_relaxed);
        audioSubmitRate.store(0.0, std::memory_order_relaxed);
        audioDecodeRate.store(0.0, std::memory_order_relaxed);
        audioSinkRate.store(0.0, std::memory_order_relaxed);
        audioRatesValid.store(false, std::memory_order_relaxed);
    }

    void recoverPipeline(const Control& control)
    {
        const auto expectedSessionSerial = appliedSessionSerial;
        const auto expectedHandoffEpoch = appliedHandoffEpoch;
        if (!controlMayRun(control) ||
            !hidGstFenceMatches(
                expectedSessionSerial, expectedHandoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire)) ||
            !appliedKey.has_value() ||
            !sameKey(*appliedKey, control.key)) return;
        if (!recoveryState.begin()) {
            owner->markFatal(
                "audio-branch-recovery-exhausted", control.key,
                control.sessionSerial, control.handoffEpoch);
            return;
        }
        owner->log(
            "HID GStreamer audio sink recovery begin reason=" +
            (control.reason.empty() ? std::string("audio-branch-recovered") : control.reason));
        const auto retainedDescriptor = descriptor;
        const auto retainedKey = appliedKey;
        destroyPipeline();
        if (!controlMayRun(control)) {
            streamResetRequired = true;
            recoveryState.reset();
            return;
        }
        startFailure.clear();
        if (!buildPipeline()) {
            owner->log("HID GStreamer audio-sink-recreate-failed reason=" +
                       (startFailure.empty() ? std::string("unknown") : startFailure));
            owner->markFatal(
                startFailure.empty() ? "audio-branch-recovery-failed" : startFailure,
                control.key, control.sessionSerial, control.handoffEpoch);
            return;
        }
        if (!controlMayRun(control)) {
            destroyPipeline();
            streamResetRequired = true;
            recoveryState.reset();
            return;
        }
        appliedKey = retainedKey;
        descriptor = retainedDescriptor;
        if (descriptor.has_value()) {
            if (!applyInputCaps(
                    *descriptor, expectedSessionSerial, expectedHandoffEpoch)) {
                if (!controlMayRun(control)) streamResetRequired = true;
                recoveryState.reset();
                return;
            }
        }
        if (!controlMayRun(control)) {
            destroyPipeline();
            streamResetRequired = true;
            recoveryState.reset();
            return;
        }
        applyMute(requestedMuted);
        discontinuityPending = true;
        timelineReanchors.fetch_add(1, std::memory_order_relaxed);
        // A default-render-device migration is an expected topology change,
        // not evidence of a sick audio branch. Successful migrations must not
        // consume the bounded budget reserved for repeated sink failures;
        // otherwise the fourth normal device switch escalates to renderer
        // fatal and unnecessarily tears down the video/session pipeline.
        recoveryState.complete(
            control.reason == "default-render-device-changed");
        std::string recoveredDevice;
        std::string recoveredState;
        {
            std::lock_guard<std::mutex> lock(statsMutex);
            recoveredDevice = sinkDevice;
            recoveredState = pipelineState;
        }
        owner->log(
            "HID GStreamer audio sink recovery complete device=" + recoveredDevice +
            " state=" + recoveredState);
        owner->enqueueEvent(
            BackendEventKind::RecoveryComplete,
            control.key,
            0,
            0,
            control.reason.empty() ? "audio-branch-recovered" : control.reason,
            control.recoveryToken,
            std::chrono::steady_clock::now(),
            control.sessionSerial, control.handoffEpoch);
    }

    void push(Submission submission)
    {
        if (!appliedKey.has_value() || !sameKey(*appliedKey, submission.chunk.key) ||
            submission.sessionSerial == 0 ||
            submission.sessionSerial != appliedSessionSerial ||
            submission.handoffEpoch == 0 ||
            submission.handoffEpoch != appliedHandoffEpoch ||
            submission.handoffEpoch != owner->handoffEpoch.load(
                std::memory_order_acquire) ||
            submission.sessionSerial != owner->sessionSerial.load(
                std::memory_order_acquire)) return;
        const auto sourceUs = sourceTimestampUs(submission.chunk);
        const bool mediaCoreDiscontinuity = hasFlag(
            submission.chunk.flags, EncodedMediaChunkFlag::Discontinuity);
        const auto rate = std::max<std::uint32_t>(1, sampleRate.load(std::memory_order_relaxed));
        const auto parsedSamples = transportFormat == "adts"
            ? hidGstAdtsSamplesInChunk(
                  submission.chunk.data.data(), submission.chunk.data.size())
            : hidGstLoasSamplesInChunk(
                  submission.chunk.data.data(), submission.chunk.data.size());
        if (!parsedSamples.has_value()) {
            owner->markFatal(
                "audio-sample-count-parse-failed:" + transportFormat,
                submission.chunk.key, submission.sessionSerial,
                submission.handoffEpoch);
            return;
        }
        const auto samples = *parsedSamples;
        const auto clockNow = gst_clock_get_time(owner->sharedClock);
        auto deviceAbsolute = owner->sessionPhaseClock.absoluteTargetNs(
            sourceUs, clockNow, submission.sessionSerial);
        if (deviceAbsolute == HidGstSessionClock::kNoTime ||
            !hidGstFenceMatches(
                submission.sessionSerial, submission.handoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) return;
        const auto nowTick = steadyTickNs();
        const auto queueAgeMs = submission.enqueuedTickNs != 0 &&
                nowTick > submission.enqueuedTickNs
            ? (nowTick - submission.enqueuedTickNs) / 1'000'000ULL
            : 0ULL;
        const auto previousAbsoluteEnd = lastAbsoluteEndNsAtomic.load(
            std::memory_order_acquire);
        const auto nominalDurationNs = std::max<std::uint64_t>(
            1ULL,
            (samples * 1'000'000'000ULL) / rate);
        HidGstAudioClockObservation observation;
        observation.seqId = submission.chunk.seqId;
        observation.cursorUs = sourceUs;
        observation.samples = samples;
        observation.arrivalNs = submission.enqueuedTickNs;
        observation.deviceTargetNs = deviceAbsolute;
        // A resumed audio segment uses the configured lead but not the old
        // session mapper target. This keeps it aligned with continuing video
        // without inheriting long-term future phase debt.
        observation.liveTargetNs = owner->sessionPhaseClock.currentTargetNs(clockNow);
        observation.resumeTargetNs = hidGstAudioResumeTargetNs(
            clockNow, previousAbsoluteEnd, nominalDurationNs,
            owner->options.playoutDelayMs);
        observation.clockNowNs = clockNow;
        observation.playoutDelayMs = owner->options.playoutDelayMs;
        observation.queueAgeMs = queueAgeMs;
        observation.sampleRate = rate;
        observation.explicitDiscontinuity = mediaCoreDiscontinuity;
        if (!hidGstFenceMatches(
                submission.sessionSerial, submission.handoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) return;
        const bool hadTimeline = timelineValid;
        const auto decision = clockDiscipline.observe(observation);
        if (!decision.accepted ||
            !hidGstFenceMatches(
                submission.sessionSerial, submission.handoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) return;

        audioClockState.store(
            static_cast<int>(decision.state), std::memory_order_relaxed);
        lastGapKind.store(
            static_cast<int>(decision.gap), std::memory_order_relaxed);
        lastRecoveryAction.store(
            static_cast<int>(decision.recoveryAction), std::memory_order_relaxed);
        if (decision.gap == HidGstAudioGapKind::CursorHardJump) {
            deviceTimestampJumps.fetch_add(1, std::memory_order_relaxed);
        }
        rateEstimatePpm.store(decision.rateEstimatePpm, std::memory_order_relaxed);
        rateCorrectionPpm.store(decision.rateCorrectionPpm, std::memory_order_relaxed);
        devicePhaseErrorNs.store(decision.phaseErrorNs, std::memory_order_relaxed);

        if (!hidGstFenceMatches(
                submission.sessionSerial, submission.handoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) return;

        const auto previousSourceUsForLog =
            lastSourceUs.load(std::memory_order_relaxed);
        const bool sourceSilenceResume =
            decision.gap == HidGstAudioGapKind::SourceSilenceResume;
        if (sourceSilenceResume) {
            // Keep only packets after the resumed cursor.  They belong to the
            // new source segment; older queued AUs are historical audio and
            // must not be replayed after the branch-local re-anchor.
            discardQueuedAudioForSourceResume(sourceUs);
            clearSubmittedTimelineForSourceResume();
            clearSubmittedPtsFenceForSourceResume();
        }
        if (decision.reanchor && hadTimeline) {
            // Source resumes, sequence loss and cursor jumps are recovery
            // boundaries even when HidGstAudioClockDiscipline handles them
            // directly in the feeder. Publish the same cross-layer fence as
            // an explicit Rephase control before submitting the new segment.
            beginDisciplineRecoveryFence();
        }
        if (decision.flush) {
            flush();
        } else if (decision.discontinuity) {
            discontinuityPending = true;
        }
        if (decision.reanchor) {
            if (hadTimeline) {
                timelineReanchors.fetch_add(1, std::memory_order_relaxed);
                if (decision.gap == HidGstAudioGapKind::HostBacklog) {
                    catchUpCount.fetch_add(1, std::memory_order_relaxed);
                } else {
                    rephaseCount.fetch_add(1, std::memory_order_relaxed);
                }
                owner->log(
                    "HID GStreamer audio phase re-anchor streamId=" +
                    std::to_string(submission.chunk.key.streamId) +
                    " reason=" + hidGstAudioGapKindName(decision.gap) +
                    " seq=" + std::to_string(submission.chunk.seqId) +
                    " cursorUs=" + std::to_string(sourceUs) +
                    " previousCursorUs=" + std::to_string(previousSourceUsForLog) +
                    " mappedDeviceTargetNs=" + std::to_string(deviceAbsolute) +
                    " segmentTargetNs=" + std::to_string(decision.ptsNs) +
                    " liveTargetNs=" + std::to_string(observation.liveTargetNs) +
                    " resumeTargetNs=" + std::to_string(
                        observation.resumeTargetNs) +
                    " clockNowNs=" + std::to_string(observation.clockNowNs) +
                    " queueAgeMs=" + std::to_string(queueAgeMs) +
                    " ratePpm=" + std::to_string(decision.rateEstimatePpm));
            }
            timelineValid = true;
            // Re-anchors caused by source silence, sequence loss, cursor
            // jumps, or backlog begin a distinct sample-count segment.  A
            // preceding explicit reset already allocated the new ID, so do
            // not increment twice for the first AU after reset.
            if (!segmentAnchorPending) {
                audioSegmentId.fetch_add(1, std::memory_order_relaxed);
            }
            audioSegmentFirstCursorUs.store(sourceUs, std::memory_order_relaxed);
            audioSegmentFirstSamples.store(samples, std::memory_order_relaxed);
            segmentAnchorPending = false;
            firstAbsoluteTargetNs = decision.ptsNs;
            firstAbsoluteTargetNsAtomic.store(
                firstAbsoluteTargetNs, std::memory_order_release);
            cumulativeSamples = 0;
            submittedSamples.store(0, std::memory_order_relaxed);
            firstSourceUs.store(sourceUs, std::memory_order_relaxed);
            clockValid.store(true, std::memory_order_relaxed);
        }
        auto absolute = decision.ptsNs;
        const auto duration = std::max<std::uint64_t>(1, decision.durationNs);
        const auto previousAbsoluteEndForClamp = lastAbsoluteEndNsAtomic.load(
            std::memory_order_acquire);
        if (previousAbsoluteEndForClamp != 0 &&
            absolute < previousAbsoluteEndForClamp) {
            // A re-anchor may map the resumed AU behind an AU already handed
            // to Gst.  Never submit a backward timestamp; advance the exact
            // accumulator as well so the following AU remains monotonic.
            absolute = previousAbsoluteEndForClamp;
            const auto nextEnd = absolute > G_MAXUINT64 - duration
                ? G_MAXUINT64 : absolute + duration;
            clockDiscipline.clampNextTargetAt(nextEnd);
            ptsMonotonicClamps.fetch_add(1, std::memory_order_relaxed);
        }
        const auto baseTime = gst_element_get_base_time(pipeline);
        const auto previousPtsValue = lastPtsNs.load(std::memory_order_relaxed);
        const auto pts = static_cast<GstClockTime>(
            HidGstSessionClock::branchPtsNs(absolute, baseTime));
        GstBuffer* buffer = gst_buffer_new_allocate(
            nullptr, submission.chunk.data.size(), nullptr);
        if (buffer == nullptr) {
            owner->markFatal(
                "audio-buffer-allocation-failed", submission.chunk.key,
                submission.sessionSerial, submission.handoffEpoch);
            return;
        }
        gst_buffer_fill(buffer, 0, submission.chunk.data.data(), submission.chunk.data.size());
        GST_BUFFER_PTS(buffer) = pts;
        GST_BUFFER_DTS(buffer) = pts;
        GST_BUFFER_DURATION(buffer) = duration;
        if (discontinuityPending) {
            GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DISCONT);
            discontinuityPending = false;
        }
        if (hasFlag(submission.chunk.flags, EncodedMediaChunkFlag::Config)) {
            GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_HEADER);
        }
        if (previousPtsValue != 0 && pts <= previousPtsValue) {
            ptsBackward.fetch_add(1, std::memory_order_relaxed);
        }
        if (!hidGstFenceMatches(
                submission.sessionSerial, submission.handoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) {
            gst_buffer_unref(buffer);
            return;
        }
        const auto flow = gst_app_src_push_buffer(GST_APP_SRC(appsrc), buffer);
        if (flow != GST_FLOW_OK) {
            if (!stopping) {
                owner->markFatal(
                    "audio-appsrc-flow-error:" +
                        std::to_string(static_cast<int>(flow)),
                    submission.chunk.key, submission.sessionSerial,
                    submission.handoffEpoch);
            }
            return;
        }
        cumulativeSamples = clockDiscipline.cumulativeSamples();
        submittedSamples.store(cumulativeSamples, std::memory_order_relaxed);
        lastAbsoluteEndNsAtomic.store(
            absolute > G_MAXUINT64 - duration
                ? G_MAXUINT64 : absolute + duration,
            std::memory_order_release);
        submitted.fetch_add(1, std::memory_order_relaxed);
        markDisciplineRecoverySubmitted();
        recoveryCompletedSerial.store(
            recoveryRequestSerial.load(std::memory_order_acquire),
            std::memory_order_release);
        recordGap(submitTick, submitLastGapUs, submitMaxGapUs);
        lastSourceUs.store(sourceUs, std::memory_order_relaxed);
        // Report the effective branch target that was actually submitted.
        // The session-mapped value can intentionally be stale during a
        // SourceSilenceResume and must not make diagnostics look like the
        // audio is still scheduled in the old future phase debt.
        lastDeviceTargetNs.store(absolute, std::memory_order_relaxed);
        lastPtsNs.store(pts, std::memory_order_relaxed);
        lastDurationNs.store(duration, std::memory_order_relaxed);
        lastPtsDeltaNs.store(
            previousPtsValue != 0 && pts > previousPtsValue ? pts - previousPtsValue : 0,
            std::memory_order_relaxed);
    }

    static GstPadProbeReturn onDecoded(
        GstPad*, GstPadProbeInfo* info, gpointer userData)
    {
        auto* self = static_cast<HidGstAudioRenderer*>(userData);
        if (self == nullptr || info == nullptr ||
            (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) == 0) {
            return GST_PAD_PROBE_OK;
        }
        auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        if (buffer != nullptr) {
            self->decoded.fetch_add(1, std::memory_order_relaxed);
            recordGap(self->decodeTick, self->decodeLastGapUs, self->decodeMaxGapUs);
            const auto pts = GST_BUFFER_PTS(buffer);
            if (pts != GST_CLOCK_TIME_NONE) {
                self->lastDecodedPtsNs.store(pts, std::memory_order_relaxed);
            }
        }
        return GST_PAD_PROBE_OK;
    }

    static GstPadProbeReturn onSink(
        GstPad*, GstPadProbeInfo* info, gpointer userData)
    {
        auto* self = static_cast<HidGstAudioRenderer*>(userData);
        if (self == nullptr || info == nullptr ||
            (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) == 0) {
            return GST_PAD_PROBE_OK;
        }
        auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        if (buffer != nullptr) {
            self->sink.fetch_add(1, std::memory_order_relaxed);
            recordGap(self->sinkTick, self->sinkLastGapUs, self->sinkMaxGapUs);
            const auto pts = GST_BUFFER_PTS(buffer);
            if (pts != GST_CLOCK_TIME_NONE) {
                self->lastSinkPtsNs.store(pts, std::memory_order_relaxed);
            }
        }
        return GST_PAD_PROBE_OK;
    }

    void scheduleRecovery(std::string reason)
    {
        // pollBus() runs on this renderer's control thread, but a lifecycle
        // boundary may still have advanced the owner fence immediately before
        // a recovery is scheduled.  Never turn an incomplete/stale applied
        // fence into a fatal event for the replacement session.
        const auto expectedSessionSerial = appliedSessionSerial;
        const auto expectedHandoffEpoch = appliedHandoffEpoch;
        if (!appliedKey.has_value() ||
            !hidGstFenceMatches(
                expectedSessionSerial, expectedHandoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) {
            return;
        }
        Control control;
        control.kind = ControlKind::Recover;
        control.key = *appliedKey;
        control.reason = std::move(reason);
        control.recoveryToken = ++recoveryToken;
        control.sessionSerial = expectedSessionSerial;
        control.handoffEpoch = expectedHandoffEpoch;
        process(control);
    }

    void pollBus()
    {
        if (bus == nullptr) return;
        if (!hidGstFenceMatches(
                appliedSessionSerial, appliedHandoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire))) {
            while (GstMessage* stale = gst_bus_pop(bus)) {
                gst_message_unref(stale);
            }
            return;
        }
        while (GstMessage* message = gst_bus_pop(bus)) {
            const bool current = hidGstFenceMatches(
                appliedSessionSerial, appliedHandoffEpoch,
                owner->sessionSerial.load(std::memory_order_acquire),
                owner->handoffEpoch.load(std::memory_order_acquire));
            if (!current) {
                gst_message_unref(message);
                continue;
            }
            const auto type = GST_MESSAGE_TYPE(message);
            if (type == GST_MESSAGE_ERROR) {
                const std::string error = gstErrorText(message);
                const auto* source = GST_MESSAGE_SRC(message);
                const std::string sourceName = source != nullptr && GST_OBJECT_NAME(source) != nullptr
                    ? GST_OBJECT_NAME(source) : "";
                gst_message_unref(message);
                if (isRecoverableAudioSinkError(sourceName, error)) {
                    scheduleRecovery("audio-sink-error:" + error);
                } else {
                    owner->markFatal(
                        "audio-gstreamer-error:" + error,
                        appliedKey.value_or(EncodedStreamKey{}),
                        appliedSessionSerial, appliedHandoffEpoch);
                }
                return;
            }
            if (type == GST_MESSAGE_CLOCK_LOST) {
                gst_message_unref(message);
                scheduleRecovery("audio-clock-lost");
                return;
            }
            gst_message_unref(message);
        }
    }

    void updateState()
    {
        const auto now = std::chrono::steady_clock::now();
        GstState current = GST_STATE_NULL;
        GstState pending = GST_STATE_VOID_PENDING;
        if (pipeline != nullptr) gst_element_get_state(pipeline, &current, &pending, 0);
        if (appsrc != nullptr) {
            updateAudioRates(now);
            appsrcLevelBuffers.store(
                gst_app_src_get_current_level_buffers(GST_APP_SRC(appsrc)),
                std::memory_order_relaxed);
            appsrcLevelBytes.store(
                gst_app_src_get_current_level_bytes(GST_APP_SRC(appsrc)),
                std::memory_order_relaxed);
            appsrcLevelTimeNs.store(
                gst_app_src_get_current_level_time(GST_APP_SRC(appsrc)),
                std::memory_order_relaxed);
        }
        if (encodedQueue != nullptr) {
            guint buffers = 0;
            guint bytes = 0;
            guint64 time = 0;
            g_object_get(encodedQueue,
                         "current-level-buffers", &buffers,
                         "current-level-bytes", &bytes,
                         "current-level-time", &time,
                         nullptr);
            queueLevelBuffers.store(buffers, std::memory_order_relaxed);
            queueLevelBytes.store(bytes, std::memory_order_relaxed);
            queueLevelTimeNs.store(time, std::memory_order_relaxed);
        }
        if (audioSink != nullptr && hasProperty(G_OBJECT(audioSink), "stats")) {
            GstStructure* stats = nullptr;
            g_object_get(audioSink, "stats", &stats, nullptr);
            if (stats != nullptr) {
                guint64 rendered = 0;
                guint64 dropped = 0;
                if (gst_structure_get_uint64(stats, "rendered", &rendered) &&
                    gst_structure_get_uint64(stats, "dropped", &dropped)) {
                    sinkRendered.store(rendered, std::memory_order_relaxed);
                    sinkDropped.store(dropped, std::memory_order_relaxed);
                    sinkStatsValid.store(true, std::memory_order_relaxed);
                }
                gst_structure_free(stats);
            }
        }
        if (audioSink != nullptr) {
            gint64 bufferTime = 0;
            gint64 latencyTime = 0;
            if (hasProperty(G_OBJECT(audioSink), "buffer-time")) {
                g_object_get(audioSink, "buffer-time", &bufferTime, nullptr);
            }
            if (hasProperty(G_OBJECT(audioSink), "latency-time")) {
                g_object_get(audioSink, "latency-time", &latencyTime, nullptr);
            }
            sinkBufferTimeUs.store(bufferTime, std::memory_order_relaxed);
            sinkLatencyTimeUs.store(latencyTime, std::memory_order_relaxed);
        }
        const auto decodedCaps = capsText(decodedPad);
        if (!decodedCaps.empty()) {
            std::lock_guard<std::mutex> lock(statsMutex);
            pcmCapsText = decodedCaps;
        }
        updateClockStats();
        updateAudioRecoveryState(now, current == GST_STATE_PLAYING);
        std::lock_guard<std::mutex> lock(statsMutex);
        pipelineState = stateName(current);
        if (pending != GST_STATE_VOID_PENDING) {
            pipelineState.append("->").append(stateName(pending));
        }
    }

    void updateAudioRates(std::chrono::steady_clock::time_point now)
    {
        const auto currentInput = input.load(std::memory_order_relaxed);
        const auto currentSubmitted = submitted.load(std::memory_order_relaxed);
        const auto currentDecoded = decoded.load(std::memory_order_relaxed);
        const auto currentSink = sink.load(std::memory_order_relaxed);
        if (audioRateTick.time_since_epoch().count() != 0) {
            const auto elapsed = std::chrono::duration<double>(
                now - audioRateTick).count();
            if (elapsed > 0.0) {
                const auto rate = [elapsed](std::uint64_t value, std::uint64_t previous) {
                    return value >= previous
                        ? static_cast<double>(value - previous) / elapsed : 0.0;
                };
                const bool initialized = audioRatesValid.load(std::memory_order_relaxed);
                audioInputRate.store(smoothedRate(
                    audioInputRate.load(std::memory_order_relaxed),
                    rate(currentInput, lastAudioRateInput), initialized),
                    std::memory_order_relaxed);
                audioSubmitRate.store(smoothedRate(
                    audioSubmitRate.load(std::memory_order_relaxed),
                    rate(currentSubmitted, lastAudioRateSubmitted), initialized),
                    std::memory_order_relaxed);
                audioDecodeRate.store(smoothedRate(
                    audioDecodeRate.load(std::memory_order_relaxed),
                    rate(currentDecoded, lastAudioRateDecoded), initialized),
                    std::memory_order_relaxed);
                audioSinkRate.store(smoothedRate(
                    audioSinkRate.load(std::memory_order_relaxed),
                    rate(currentSink, lastAudioRateSink), initialized),
                    std::memory_order_relaxed);
                audioRatesValid.store(true, std::memory_order_relaxed);
            }
        }
        audioRateTick = now;
        lastAudioRateInput = currentInput;
        lastAudioRateSubmitted = currentSubmitted;
        lastAudioRateDecoded = currentDecoded;
        lastAudioRateSink = currentSink;
    }

    void updateClockStats()
    {
        if (!timelineValid || owner->sharedClock == nullptr) {
            clockValid.store(false, std::memory_order_relaxed);
            return;
        }
        const auto now = gst_clock_get_time(owner->sharedClock);
        const auto total = submittedSamples.load(std::memory_order_relaxed);
        const auto played = hidGstAudioPlayedSamplesFromTimeline(
            now,
            firstAbsoluteTargetNs,
            lastAbsoluteEndNsAtomic.load(std::memory_order_acquire),
            static_cast<std::uint64_t>(
                requestedDelayMs.load(std::memory_order_relaxed)) * GST_MSECOND,
            total,
            sampleRate.load(std::memory_order_relaxed));
        playedSamples.store(played, std::memory_order_relaxed);
        paddingSamples.store(total - played, std::memory_order_relaxed);
        clockValid.store(true, std::memory_order_relaxed);
    }

    static std::uint64_t samplesToUsForStats(
        std::uint64_t samples, std::uint32_t rate) noexcept
    {
        return rate == 0 ? 0 : (samples * 1'000'000ULL) / rate;
    }

    void updateAudioRecoveryState(
        std::chrono::steady_clock::time_point now, bool pipelinePlaying)
    {
        const auto rendered = sinkRendered.load(std::memory_order_relaxed);
        const auto sinkValid = sinkStatsValid.load(std::memory_order_relaxed);

        const auto sourceUs = lastSourceUs.load(std::memory_order_relaxed);
        const auto anchorUs = firstSourceUs.load(std::memory_order_relaxed);
        const auto playedUs = samplesToUsForStats(
            playedSamples.load(std::memory_order_relaxed),
            sampleRate.load(std::memory_order_relaxed));
        const auto playbackUs = anchorUs > G_MAXUINT64 - playedUs
            ? G_MAXUINT64 : anchorUs + playedUs;
        const auto phaseDebtUs = sourceUs > playbackUs
            ? sourceUs - playbackUs : 0ULL;
        sourcePhaseDebtMs.store(phaseDebtUs / 1000ULL, std::memory_order_relaxed);

        const auto appsrcMs = appsrcLevelTimeNs.load(std::memory_order_relaxed) /
            GST_MSECOND;
        const auto encodedMs = queueLevelTimeNs.load(std::memory_order_relaxed) /
            GST_MSECOND;
        const auto feederMs = feederQueueMs.load(std::memory_order_relaxed);
        const auto queueMs = std::max({appsrcMs, encodedMs, feederMs});
        playoutQueueMs.store(queueMs, std::memory_order_relaxed);

        // updateState() runs on the branch control thread, immediately before
        // it selects a control or feeder submission.  A single fresh AU has a
        // zero media span in feederQueueMs, even though it has not reached
        // HidGstAudioClockDiscipline::observe() yet.  Treating that state as an
        // empty/continuous queue lets the phase-debt heuristic consume the
        // resume AU before SourceSilenceResume can classify it.  Inspect the
        // actual FIFO and lifecycle controls instead of inferring emptiness
        // from a media-duration estimate.
        bool pendingSubmission = false;
        bool pendingLifecycleControl = false;
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            pendingSubmission = !submissions.empty();
            pendingLifecycleControl = std::any_of(
                controls.begin(), controls.end(), [](const Control& control) {
                    return !isGlobalControl(control.kind);
                });
        }

        const auto lastPacket = lastAudioPacketTick.load(std::memory_order_relaxed);
        const auto packetAgeMs = lastPacket != 0 && steadyTickNs() > lastPacket
            ? (steadyTickNs() - lastPacket) / 1'000'000ULL : 0ULL;
        const auto nowNs = gst_clock_get_time(owner->sharedClock);
        const auto recoveryNow = steadyTickNs();
        const auto lastBackpressure = lastBackpressureTickNs.load(
            std::memory_order_acquire);
        const bool recentBackpressureActive =
            nearcast::media::AudioLatencyPolicy::backpressureRecent(
                recoveryNow, lastBackpressure);
        recentBackpressure.store(
            recentBackpressureActive, std::memory_order_release);
        const auto sinkObservation = sinkStallWatchdog.observe(
            recoveryNow, rendered, sinkValid,
            pipelinePlaying && appliedKey.has_value(),
            requestedMuted.load(std::memory_order_relaxed),
            recentBackpressureActive, queueMs);
        const bool sinkAdvanced = sinkObservation.sinkAdvanced;
        const auto stallMs = sinkObservation.stallMs;
        sinkStallMs.store(stallMs, std::memory_order_relaxed);
        updateDisciplineRecoveryFence(
            recoveryNow, sinkAdvanced, sinkValid, queueMs);
        if (sinkObservation.recover && appliedKey.has_value()) {
            const auto streamId = appliedKey->streamId;
            const auto serialBefore = recoveryRequestSerial.load(
                std::memory_order_acquire);
            recover(streamId, "audio-sink-stalled");
            if (recoveryRequestSerial.load(std::memory_order_acquire) !=
                serialBefore) {
                sinkStallWatchdog.markRecoveryQueued();
                owner->log(
                    "HID GStreamer audio sink stall recovery streamId=" +
                    std::to_string(streamId) +
                    " playoutQueueMs=" + std::to_string(queueMs) +
                    " sinkStallMs=" + std::to_string(stallMs));
                return;
            }
        }
        const auto firstTarget = firstAbsoluteTargetNsAtomic.load(
            std::memory_order_acquire);
        const bool warmed = timelineValid && firstTarget != 0 &&
            nowNs > firstTarget + GST_SECOND &&
            submittedSamples.load(std::memory_order_relaxed) >= 10;
        const bool queuesEmpty = !pendingSubmission && !pendingLifecycleControl &&
            appsrcMs == 0 && encodedMs == 0 && feederMs == 0 &&
            !recentBackpressureActive;
        const bool sinkHealthy = sinkValid && sinkAdvanced &&
            sinkDropped.load(std::memory_order_relaxed) == 0 &&
            !requestedMuted.load(std::memory_order_relaxed) &&
            pipelineState == "PLAYING";
        const auto currentGap = static_cast<HidGstAudioGapKind>(
            lastGapKind.load(std::memory_order_relaxed));
        const bool continuous = currentGap == HidGstAudioGapKind::Continuous;
        const bool phaseDebt = hidGstAudioPhaseDebtEligible(
            warmed, continuous, sinkHealthy, queuesEmpty,
            recentBackpressureActive, packetAgeMs, phaseDebtUs);
        if (phaseDebt) {
            ++phaseDebtSamples;
        } else {
            phaseDebtSamples = 0;
        }
        const auto previousRecoveryTick = lastRecoveryTickNs.load(
            std::memory_order_relaxed);
        const bool recoveryAllowed = previousRecoveryTick == 0 ||
            recoveryNow - previousRecoveryTick >=
                nearcast::media::AudioLatencyPolicy::kMinimumRecoveryIntervalMs *
                1'000'000ULL;
        if (phaseDebtSamples >= 2 && recoveryAllowed && appliedKey.has_value()) {
            const auto streamId = appliedKey->streamId;
            phaseDebtSamples = 0;
            rephase(streamId, "audio-latency-catchup");
            owner->log(
                "HID GStreamer audio phase catch-up streamId=" +
                std::to_string(streamId) +
                " sourcePhaseDebtMs=" + std::to_string(phaseDebtUs / 1000ULL) +
                " playoutQueueMs=" + std::to_string(queueMs) +
                " sinkStallMs=" + std::to_string(stallMs));
        }
    }

    Impl* owner = nullptr;
    mutable std::mutex queueMutex;
    std::condition_variable queueCv;
    std::condition_variable readyCv;
    std::deque<Control> controls;
    std::deque<Submission> submissions;
    std::uint64_t queuedBytes = 0;
    std::optional<EncodedStreamKey> admissionKey;
    std::optional<EncodedStreamKey> appliedKey;
    std::uint64_t admissionSessionSerial = 0;
    std::uint64_t appliedSessionSerial = 0;
    std::uint64_t admissionHandoffEpoch = 0;
    std::uint64_t appliedHandoffEpoch = 0;
    std::atomic<std::uint64_t> lastRecoveryTickNs{0};
    std::atomic<std::uint64_t> recoveryRequestSerial{0};
    std::atomic<std::uint64_t> recoveryCompletedSerial{0};
    // A clock-discipline decision can re-anchor/flush the branch without
    // enqueueing an explicit Rephase control. Keep a persistent fence for
    // that path so MediaCore cannot start a second ingress catch-up while
    // the new segment is still waiting for the sink to render.
    std::atomic<bool> disciplineRecoveryPending{false};
    std::atomic<bool> disciplineRecoverySubmitted{false};
    std::atomic<bool> catchUpRequested{false};
    std::atomic<std::uint64_t> disciplineRecoveryBaselineRendered{0};
    std::atomic<std::uint64_t> disciplineRecoveryStartedNs{0};
    std::optional<EncodedMediaDescriptor> descriptor;
    // A stale branch recovery can leave the Gst objects intentionally torn
    // down while a newer lifecycle fence is being installed.  The next Open
    // control must rebuild before it touches appsrc or caps.
    bool streamResetRequired = false;
    std::atomic<bool> requestedMuted{false};
    std::atomic<std::uint32_t> requestedDelayMs{0};
    std::atomic<bool> stopping{true};
    bool ready = false;
    bool started = false;
    std::string startFailure;
    std::thread worker;
    std::atomic<std::uint64_t> recoveryToken{0};
    AudioBranchRecoveryState recoveryState;
    std::atomic<std::uint64_t> endpointNotificationGeneration{0};
    std::uint64_t endpointHandledGeneration = 0;
    std::chrono::steady_clock::time_point nextEndpointPoll{};
    bool endpointComReady = false;
    bool endpointComUninitialize = false;
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> endpointEnumerator;
    Microsoft::WRL::ComPtr<IMMNotificationClient> endpointNotifier;

    GMainContext* mainContext = nullptr;
    GstElement* pipeline = nullptr;
    GstElement* appsrc = nullptr;
    GstElement* encodedQueue = nullptr;
    GstElement* parser = nullptr;
    GstElement* decoder = nullptr;
    GstElement* converter = nullptr;
    GstElement* resampler = nullptr;
    GstElement* outputCaps = nullptr;
    GstElement* volume = nullptr;
    GstElement* audioSink = nullptr;
    GstBus* bus = nullptr;
    GstPad* decodedPad = nullptr;
    GstPad* sinkPad = nullptr;
    gulong decodedProbe = 0;
    gulong sinkProbe = 0;

    bool timelineValid = false;
    bool discontinuityPending = true;
    // Accessed only by the audio control thread; the public snapshot is
    // carried by the atomics below so diagnostics never contend with media.
    bool segmentAnchorPending = true;
    std::uint64_t firstAbsoluteTargetNs = 0;
    std::atomic<std::uint64_t> firstAbsoluteTargetNsAtomic{0};
    std::atomic<std::uint64_t> lastAbsoluteEndNsAtomic{0};
    std::uint64_t cumulativeSamples = 0;
    HidGstAudioClockDiscipline clockDiscipline;
    std::string transportFormat = "adts";

    std::atomic<std::uint64_t> input{0};
    std::atomic<std::uint64_t> submitted{0};
    std::atomic<std::uint64_t> decoded{0};
    std::atomic<std::uint64_t> sink{0};
    std::atomic<std::uint64_t> backpressure{0};
    std::atomic<std::uint64_t> appsrcLevelBuffers{0};
    std::atomic<std::uint64_t> appsrcLevelBytes{0};
    std::atomic<std::uint64_t> appsrcLevelTimeNs{0};
    std::atomic<std::uint64_t> queueLevelBuffers{0};
    std::atomic<std::uint64_t> queueLevelBytes{0};
    std::atomic<std::uint64_t> queueLevelTimeNs{0};
    std::atomic<std::uint64_t> ptsBackward{0};
    std::atomic<std::uint64_t> ptsMonotonicClamps{0};
    std::atomic<std::uint64_t> audioSegmentId{0};
    std::atomic<std::uint64_t> audioSegmentFirstCursorUs{0};
    std::atomic<std::uint64_t> audioSegmentFirstSamples{0};
    std::atomic<std::uint64_t> deviceTimestampJumps{0};
    std::atomic<std::uint64_t> timelineReanchors{0};
    std::atomic<std::int64_t> devicePhaseErrorNs{0};
    std::atomic<std::uint64_t> sourcePhaseDebtMs{0};
    std::atomic<std::uint64_t> playoutQueueMs{0};
    std::atomic<std::uint64_t> sinkStallMs{0};
    std::atomic<int> audioClockState{
        static_cast<int>(HidGstAudioClockState::Idle)};
    std::atomic<int> lastGapKind{
        static_cast<int>(HidGstAudioGapKind::Continuous)};
    std::atomic<int> lastRecoveryAction{
        static_cast<int>(HidGstAudioRecoveryAction::ContinuePll)};
    std::atomic<double> rateEstimatePpm{0.0};
    std::atomic<double> rateCorrectionPpm{0.0};
    std::atomic<std::uint64_t> rephaseCount{0};
    std::atomic<std::uint64_t> catchUpCount{0};
    std::atomic<std::uint64_t> catchUpDroppedAu{0};
    std::atomic<std::uint64_t> lastAudioPacketTick{0};
    std::atomic<std::uint64_t> feederQueueMs{0};
    std::atomic<std::uint64_t> sinkRendered{0};
    std::atomic<std::uint64_t> sinkDropped{0};
    // Keep the cumulative counter for diagnostics, but use the timestamped
    // recent state for recovery decisions so one old WouldBlock cannot block
    // phase-debt catch-up for the rest of the session.
    std::atomic<std::uint64_t> lastBackpressureTickNs{0};
    std::atomic<bool> recentBackpressure{false};
    std::atomic<bool> sinkStatsValid{false};
    std::atomic<std::int64_t> sinkBufferTimeUs{0};
    std::atomic<std::int64_t> sinkLatencyTimeUs{0};
    std::atomic<bool> muted{false};
    std::atomic<std::uint64_t> lastSourceUs{0};
    std::atomic<std::uint64_t> lastDeviceTargetNs{0};
    std::atomic<std::uint64_t> lastPtsNs{0};
    std::atomic<std::uint64_t> lastDurationNs{0};
    std::atomic<std::uint64_t> lastPtsDeltaNs{0};
    std::atomic<std::uint64_t> lastDecodedPtsNs{0};
    std::atomic<std::uint64_t> lastSinkPtsNs{0};
    std::atomic<std::uint32_t> sampleRate{48000};
    std::atomic<bool> clockValid{false};
    std::atomic<std::uint64_t> firstSourceUs{0};
    std::atomic<std::uint64_t> submittedSamples{0};
    std::atomic<std::uint64_t> playedSamples{0};
    std::atomic<std::uint64_t> paddingSamples{0};
    std::atomic<std::uint64_t> inputTick{0};
    std::atomic<std::uint64_t> inputLastGapUs{0};
    std::atomic<std::uint64_t> inputMaxGapUs{0};
    std::atomic<std::uint64_t> submitTick{0};
    std::atomic<std::uint64_t> submitLastGapUs{0};
    std::atomic<std::uint64_t> submitMaxGapUs{0};
    std::atomic<std::uint64_t> decodeTick{0};
    std::atomic<std::uint64_t> decodeLastGapUs{0};
    std::atomic<std::uint64_t> decodeMaxGapUs{0};
    std::atomic<std::uint64_t> sinkTick{0};
    std::atomic<std::uint64_t> sinkLastGapUs{0};
    std::atomic<std::uint64_t> sinkMaxGapUs{0};
    std::chrono::steady_clock::time_point audioRateTick{};
    std::uint64_t lastAudioRateInput = 0;
    std::uint64_t lastAudioRateSubmitted = 0;
    std::uint64_t lastAudioRateDecoded = 0;
    std::uint64_t lastAudioRateSink = 0;
    std::atomic<double> audioInputRate{0.0};
    std::atomic<double> audioSubmitRate{0.0};
    std::atomic<double> audioDecodeRate{0.0};
    std::atomic<double> audioSinkRate{0.0};
    std::atomic<bool> audioRatesValid{false};
    AudioSinkStallWatchdog sinkStallWatchdog;
    std::uint32_t phaseDebtSamples = 0;

    mutable std::mutex statsMutex;
    std::string pipelineState = "NULL";
    std::string decoderFactory;
    std::string sinkFactory;
    std::string sinkDevice;
    std::string sinkDeviceName;
    std::string inputCapsText;
    std::string pcmCapsText;
    std::string gstreamerVersion;
};

#endif

bool GStreamerAvBackend::Impl::start(
    const AvBackendOptions& next, std::string& failureReason)
{
    stop(false);
    options = next;
    epoch = next.pipelineEpoch == 0
        ? allocateRenderPipelineEpoch() : next.pipelineEpoch;
    {
        std::lock_guard<std::mutex> fenceLock(fatalFenceMutex);
        sessionSerial.store(1, std::memory_order_release);
        handoffEpoch.store(1, std::memory_order_release);
        lastProductBoundaryEpoch.store(0, std::memory_order_release);
    }
    latestVideoCursorUs.store(0, std::memory_order_release);
    latestVideoTickNs.store(0, std::memory_order_release);
    latestVideoSessionSerial.store(0, std::memory_order_release);
    resetSessionPhase(std::min<std::uint32_t>(next.playoutDelayMs, 2000), 1);
    fatal.store(false, std::memory_order_relaxed);
    runningFlag.store(false, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        videoKey.reset();
        audioKey.reset();
        currentSession.clear();
        boundaryOpenSerial = 0;
        failure.clear();
    }
#if !NEARCAST_ENABLE_HID_GSTREAMER
    failureReason = "build-disabled";
    return false;
#else
    if (!ConfigureGStreamerRuntime()) {
        const auto& probe = LastGStreamerProbe();
        failureReason = probe.failureReason.empty()
            ? "gstreamer-runtime-unavailable" : probe.failureReason;
        return false;
    }
    sharedClock = gst_system_clock_obtain();
    if (sharedClock == nullptr) {
        failureReason = "gstreamer-system-clock-unavailable";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(eventMutex);
        eventStop = false;
    }
    auto eventSelf = shared_from_this();
    eventThread = std::thread(
        [self = std::move(eventSelf)]() { self->eventThreadMain(); });
    if (options.enableVideo) {
        video = std::make_shared<HidGstVideoRenderer>(this);
        if (!video->start(failureReason)) {
            stop(false);
            return false;
        }
    }
    if (options.enableAudio) {
        audio = std::make_shared<HidGstAudioRenderer>(this);
        if (!audio->start(failureReason)) {
            stop(false);
            return false;
        }
    }
    runningFlag.store(true, std::memory_order_release);
    return true;
#endif
}

void GStreamerAvBackend::Impl::stop(bool detachEventThread)
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex);
    runningFlag.store(false, std::memory_order_release);
#if NEARCAST_ENABLE_HID_GSTREAMER
    auto videoToStop = video;
    auto audioToStop = audio;
    if (videoToStop) videoToStop->stop();
    if (audioToStop) audioToStop->stop();
    video.reset();
    audio.reset();
#endif
    {
        std::lock_guard<std::mutex> lock(eventMutex);
        eventStop = true;
        events.clear();
    }
    eventCv.notify_all();
    if (eventThread.joinable()) {
        if (eventThread.get_id() == std::this_thread::get_id()) {
            if (detachEventThread) eventThread.detach();
        } else {
            eventThread.join();
        }
    }
#if NEARCAST_ENABLE_HID_GSTREAMER
    if (sharedClock != nullptr) {
        gst_object_unref(sharedClock);
        sharedClock = nullptr;
    }
#endif
    std::lock_guard<std::mutex> lock(stateMutex);
    videoKey.reset();
    audioKey.reset();
    currentSession.clear();
    boundaryOpenSerial = 0;
}

bool GStreamerAvBackend::Impl::running() const
{
    return runningFlag.load(std::memory_order_acquire) &&
        !fatal.load(std::memory_order_acquire);
}

void GStreamerAvBackend::Impl::openStream(
    const EncodedMediaDescriptor& descriptorValue)
{
#if NEARCAST_ENABLE_HID_GSTREAMER
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex);
    if (!running()) return;
    bool resetSession = false;
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        const auto currentSerial = sessionSerial.load(std::memory_order_acquire);
        const bool followsProductBoundary =
            boundaryOpenSerial != 0 && boundaryOpenSerial == currentSerial;
        const bool noActive = !videoKey.has_value() && !audioKey.has_value();
        if (followsProductBoundary) {
            // beginBoundary has already reset the shared phase map and both
            // branch pipelines. Consume this one-shot admission marker so
            // the first video/audio Open only installs its stream key.
            boundaryOpenSerial = 0;
            resetSession = false;
        } else {
            resetSession = currentSession.empty() ||
                (!descriptorValue.key.sessionId.empty() &&
                 currentSession != descriptorValue.key.sessionId) || noActive;
        }
        if (resetSession) currentSession = descriptorValue.key.sessionId;
        else if (currentSession.empty() && !descriptorValue.key.sessionId.empty())
            currentSession = descriptorValue.key.sessionId;
        if (descriptorValue.kind == EncodedMediaKind::Video) {
            videoKey = descriptorValue.key;
        } else {
            // Audio opens independently.  Its first AU creates an audio
            // segment from the immutable session phase map; stream arrival
            // order must not alter the configured session playout lead.
            audioKey = descriptorValue.key;
        }
    }
    if (resetSession) {
        std::uint64_t nextSerial = 0;
        {
            std::lock_guard<std::mutex> fenceLock(fatalFenceMutex);
            nextSerial = sessionSerial.fetch_add(
                1, std::memory_order_acq_rel) + 1;
            // A new product session must invalidate both halves of the async
            // fence. Keep the handoff epoch monotonic even when the device
            // reuses the same stream id/generation after a reconnect.
            const auto previousHandoff =
                handoffEpoch.load(std::memory_order_acquire);
            const auto nextHandoff =
                previousHandoff == std::numeric_limits<std::uint64_t>::max()
                ? 1ULL : previousHandoff + 1ULL;
            handoffEpoch.store(nextHandoff, std::memory_order_release);
        }
        resetSessionPhase(
            std::min<std::uint32_t>(options.playoutDelayMs, 2000), nextSerial);
        if (video) video->resetSession(descriptorValue.key.sessionId);
        if (audio) audio->resetSession(descriptorValue.key.sessionId);
    }
    if (descriptorValue.kind == EncodedMediaKind::Video) {
        if (video) video->open(descriptorValue);
    } else if (audio) {
        audio->open(descriptorValue);
    }
#else
    (void)descriptorValue;
#endif
}

SubmitResult GStreamerAvBackend::Impl::submit(
    EncodedMediaKind kind, const EncodedMediaChunk& chunk)
{
#if !NEARCAST_ENABLE_HID_GSTREAMER
    (void)kind;
    (void)chunk;
    return SubmitResult::Stopped;
#else
    if (!running()) return SubmitResult::Stopped;
    SubmitResult result = SubmitResult::Rejected;
    if (kind == EncodedMediaKind::Video) {
        result = video ? video->submit(chunk) : SubmitResult::Rejected;
    } else {
        result = audio ? audio->submit(chunk) : SubmitResult::Rejected;
    }
    // Each branch establishes the shared session anchor inside its own
    // admission lock, after validating the complete stream/fence. This keeps
    // stale callbacks from seeding a new session while retaining the
    // before-FIFO ordering contract.
    return result;
#endif
}

void GStreamerAvBackend::Impl::closeStream(
    EncodedMediaKind kind, const EncodedStreamKey& key)
{
#if NEARCAST_ENABLE_HID_GSTREAMER
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex);
    bool resetAnchor = false;
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        auto& active = kind == EncodedMediaKind::Video ? videoKey : audioKey;
        if (!active.has_value() || !sameKey(*active, key)) return;
        active.reset();
        resetAnchor = !videoKey.has_value() && !audioKey.has_value();
        if (resetAnchor) {
            currentSession.clear();
            boundaryOpenSerial = 0;
        }
    }
    if (kind == EncodedMediaKind::Video) {
        if (video) video->close(key);
    } else if (audio) {
        audio->close(key);
    }
    if (resetAnchor) {
        std::uint64_t nextSerial = 0;
        {
            std::lock_guard<std::mutex> fenceLock(fatalFenceMutex);
            nextSerial = sessionSerial.fetch_add(
                1, std::memory_order_acq_rel) + 1;
        }
        resetSessionPhase(
            std::min<std::uint32_t>(options.playoutDelayMs, 2000), nextSerial);
    }
#else
    (void)kind;
    (void)key;
#endif
}

void GStreamerAvBackend::Impl::closeStream(
    EncodedMediaKind kind, std::uint32_t streamId)
{
    std::optional<EncodedStreamKey> key;
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        const auto& active = kind == EncodedMediaKind::Video ? videoKey : audioKey;
        if (active.has_value() && active->streamId == streamId) key = active;
    }
    if (key.has_value()) closeStream(kind, *key);
}

void GStreamerAvBackend::Impl::setMuted(bool mutedValue)
{
#if NEARCAST_ENABLE_HID_GSTREAMER
    if (audio) audio->setMuted(mutedValue);
#else
    (void)mutedValue;
#endif
}

void GStreamerAvBackend::Impl::setFps(std::uint32_t fps)
{
#if NEARCAST_ENABLE_HID_GSTREAMER
    if (video) video->setFps(fps);
#else
    (void)fps;
#endif
}

void GStreamerAvBackend::Impl::setAudioDelay(std::uint32_t delayMs)
{
    const auto clamped = std::min<std::uint32_t>(delayMs, 1000);
#if NEARCAST_ENABLE_HID_GSTREAMER
    if (audio) audio->setDelay(clamped);
#else
    (void)clamped;
#endif
}

void GStreamerAvBackend::Impl::resetAudio(
    std::uint32_t streamId, std::string_view reason)
{
#if NEARCAST_ENABLE_HID_GSTREAMER
    if (!audio) return;
    if (isOrdinaryAudioTimelineReason(reason)) {
        audio->rephase(streamId, std::string(reason));
    } else {
        audio->recover(streamId, std::string(reason));
    }
#else
    (void)streamId;
    (void)reason;
#endif
}

void GStreamerAvBackend::Impl::beginBoundary(
    std::uint64_t boundaryEpoch,
    std::string_view reason,
    std::uint64_t cursorUs)
{
#if NEARCAST_ENABLE_HID_GSTREAMER
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex);
    std::uint64_t serial = 0;
    std::uint64_t nextHandoffEpoch = 0;
    {
        std::lock_guard<std::mutex> fenceLock(fatalFenceMutex);
        if (boundaryEpoch != 0) {
            auto previous = lastProductBoundaryEpoch.load(std::memory_order_acquire);
            for (;;) {
                if (boundaryEpoch <= previous) {
                    // A delayed boundary from an older handoff must not create
                    // a fresh serial/fence or rebuild either branch again.
                    return;
                }
                if (lastProductBoundaryEpoch.compare_exchange_weak(
                        previous, boundaryEpoch, std::memory_order_acq_rel,
                        std::memory_order_acquire)) {
                    break;
                }
            }
        }
        serial = sessionSerial.fetch_add(1, std::memory_order_acq_rel) + 1;
        const auto currentHandoff = handoffEpoch.load(std::memory_order_acquire);
        const auto minimumNext =
            currentHandoff == std::numeric_limits<std::uint64_t>::max()
            ? 1ULL : currentHandoff + 1ULL;
        // The product handoff token is a lower bound, not an instruction to
        // reuse an already-admitted Gst epoch. Advancing unconditionally closes
        // the first-handoff hole where old epoch-1 callbacks could pass a
        // boundary requested with token 1.
        const auto requested = boundaryEpoch == 0 ? minimumNext : boundaryEpoch;
        nextHandoffEpoch = std::max(minimumNext, requested);
        handoffEpoch.store(nextHandoffEpoch, std::memory_order_release);
    }
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        boundaryOpenSerial = serial;
    }
    resetSessionPhase(std::min<std::uint32_t>(options.playoutDelayMs, 2000), serial);
    if (cursorUs != 0 && sharedClock != nullptr) {
        const auto now = gst_clock_get_time(sharedClock);
        const auto target = now + sessionPhaseClock.playoutDelayNs();
        sessionPhaseClock.setAnchor(cursorUs, target, serial);
    }
    const auto reasonText = std::string(reason);
    if (video) video->boundaryReset(nextHandoffEpoch, serial, reasonText);
    if (audio) audio->boundaryReset(nextHandoffEpoch, serial, reasonText);
    log("HID GStreamer A/V boundary begin epoch=" +
        std::to_string(nextHandoffEpoch) + " serial=" + std::to_string(serial));
#else
    (void)boundaryEpoch;
    (void)reason;
    (void)cursorUs;
#endif
}

void GStreamerAvBackend::Impl::resetVideoBranch(std::uint64_t boundaryEpoch)
{
#if NEARCAST_ENABLE_HID_GSTREAMER
    if (boundaryEpoch != 0 &&
        boundaryEpoch != lastProductBoundaryEpoch.load(std::memory_order_acquire)) {
        return;
    }
    if (video) video->boundaryReset(
        boundaryEpoch, sessionSerial.load(std::memory_order_acquire),
        "handoff-video");
#else
    (void)boundaryEpoch;
#endif
}

void GStreamerAvBackend::Impl::resetAudioBranch(std::uint64_t boundaryEpoch)
{
#if NEARCAST_ENABLE_HID_GSTREAMER
    if (boundaryEpoch != 0 &&
        boundaryEpoch != lastProductBoundaryEpoch.load(std::memory_order_acquire)) {
        return;
    }
    if (audio) audio->boundaryReset(
        boundaryEpoch, sessionSerial.load(std::memory_order_acquire),
        "handoff-audio");
#else
    (void)boundaryEpoch;
#endif
}

void GStreamerAvBackend::Impl::completeBoundary(std::uint64_t boundaryEpoch)
{
#if NEARCAST_ENABLE_HID_GSTREAMER
    if (boundaryEpoch != 0 &&
        boundaryEpoch != lastProductBoundaryEpoch.load(std::memory_order_acquire)) {
        return;
    }
    log("HID GStreamer A/V boundary complete epoch=" +
        std::to_string(boundaryEpoch));
#else
    (void)boundaryEpoch;
#endif
}

AudioPlaybackClockStats GStreamerAvBackend::Impl::audioClockStats() const
{
#if NEARCAST_ENABLE_HID_GSTREAMER
    auto branch = audio;
    return branch ? branch->clockStats() : AudioPlaybackClockStats{};
#else
    return {};
#endif
}

bool GStreamerAvBackend::Impl::audioRecoveryPending() const
{
#if NEARCAST_ENABLE_HID_GSTREAMER
    auto branch = audio;
    return branch != nullptr && branch->recoveryPending();
#else
    return false;
#endif
}

bool GStreamerAvBackend::Impl::audioCatchUpRequested() const
{
#if NEARCAST_ENABLE_HID_GSTREAMER
    auto branch = audio;
    return branch != nullptr &&
        branch->catchUpRequestedState();
#else
    return false;
#endif
}

AvBackendStats GStreamerAvBackend::Impl::stats() const
{
    AvBackendStats result;
    result.compiledIn = NEARCAST_ENABLE_HID_GSTREAMER != 0;
    result.running = running();
    result.fatalError = fatal.load(std::memory_order_relaxed);
    result.pipelineEpoch = epoch;
    result.sessionSerial = sessionSerial.load(std::memory_order_relaxed);
    result.handoffEpoch = handoffEpoch.load(std::memory_order_relaxed);
    result.playoutDelayMs = std::min<std::uint32_t>(options.playoutDelayMs, 2000);
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        result.failureReason = failure;
    }
#if NEARCAST_ENABLE_HID_GSTREAMER
    auto videoSnapshot = video;
    auto audioSnapshot = audio;
    if (videoSnapshot) videoSnapshot->fillStats(result);
    if (audioSnapshot) audioSnapshot->fillStats(result);
    const auto& runtime = LastGStreamerProbe();
    result.gstreamerVersion = runtime.version;
    if (videoSnapshot && audioSnapshot) {
        result.pipelineState = "video=" + result.videoPipelineState +
            ",audio=" + result.audioPipelineState;
    } else if (videoSnapshot) {
        result.pipelineState = result.videoPipelineState;
    } else if (audioSnapshot) {
        result.pipelineState = result.audioPipelineState;
    } else {
        result.pipelineState = "NULL";
    }
    result.submitted = result.videoSubmitted + result.audioSubmitted;
    result.decoded = result.videoDecoded + result.audioDecoded;
    result.presented = result.videoPresented;
    result.videoSinkRendered = result.videoPresented;
    result.videoSinkDropped = 0;
    result.dropped = result.videoCorrelationDropped + result.videoSinkDropped +
        result.audioSinkDropped;

    {
        std::uint64_t videoQueued = 0;
        std::uint64_t audioQueued = 0;
        std::uint64_t videoBytes = 0;
        std::uint64_t audioBytes = 0;
        if (videoSnapshot) {
            const auto queued = videoSnapshot->queuedSnapshot();
            videoQueued = queued.first;
            videoBytes = queued.second;
        }
        if (audioSnapshot) {
            const auto queued = audioSnapshot->queuedSnapshot();
            audioQueued = queued.first;
            audioBytes = queued.second;
        }
        result.queuedBuffers = videoQueued + audioQueued;
        result.queuedBytes = videoBytes + audioBytes;
    }
#else
    result.pipelineState = "build-disabled";
    result.videoPipelineState = "build-disabled";
    result.audioPipelineState = "build-disabled";
#endif
    return result;
}

GStreamerAvBackend::GStreamerAvBackend()
    : impl_(std::make_shared<Impl>())
{
}

GStreamerAvBackend::~GStreamerAvBackend()
{
    impl_->stop(true);
}

bool GStreamerAvBackend::start(
    const AvBackendOptions& options, std::string& failureReason)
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

SubmitResult GStreamerAvBackend::submit(
    EncodedMediaKind kind, const EncodedMediaChunk& chunk)
{
    return impl_->submit(kind, chunk);
}

void GStreamerAvBackend::closeStream(
    EncodedMediaKind kind, const EncodedStreamKey& streamKey)
{
    impl_->closeStream(kind, streamKey);
}

void GStreamerAvBackend::closeStream(
    EncodedMediaKind kind, std::uint32_t streamId)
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
    impl_->resetAudio(streamId, reason);
}

bool GStreamerAvBackend::audioRecoveryPending() const
{
    return impl_->audioRecoveryPending();
}

bool GStreamerAvBackend::audioCatchUpRequested() const
{
    return impl_->audioCatchUpRequested();
}

void GStreamerAvBackend::beginBoundary(
    std::uint64_t boundaryEpoch,
    std::string_view reason,
    std::uint64_t cursorUs)
{
    impl_->beginBoundary(boundaryEpoch, reason, cursorUs);
}

void GStreamerAvBackend::resetVideoBranch(std::uint64_t boundaryEpoch)
{
    impl_->resetVideoBranch(boundaryEpoch);
}

void GStreamerAvBackend::resetAudioBranch(std::uint64_t boundaryEpoch)
{
    impl_->resetAudioBranch(boundaryEpoch);
}

void GStreamerAvBackend::completeBoundary(std::uint64_t boundaryEpoch)
{
    impl_->completeBoundary(boundaryEpoch);
}

AudioPlaybackClockStats GStreamerAvBackend::audioPlaybackClockStats() const
{
    return impl_->audioClockStats();
}

AvBackendStats GStreamerAvBackend::stats() const
{
    return impl_->stats();
}

} // namespace nearcast::media::gstreamer
