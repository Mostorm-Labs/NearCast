#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "media/EncodedMedia.h"

namespace nearcast::media {

namespace gstreamer {
class GStreamerAvBackend;
struct AvBackendStats;
}

enum class RenderBackend {
    None,
    SelfTest,
    MfD3d11,
    GstreamerD3d11,
    // Spelling alias for integrations that use the conventional GStreamer /
    // D3D11 capitalization. Keep GstreamerD3d11 as the canonical value used
    // by the NearCast CLI and diagnostics.
    GStreamerD3D11 = GstreamerD3d11,
};

// CallerWaits preserves the current MF contract: MediaCore maps the source
// timestamp to a wall-clock presentation target before submitting the AU.
// BackendClock is used by clocked A/V pipelines such as GStreamer, where the
// complete AU is submitted immediately and the backend schedules it.
enum class SchedulingMode {
    CallerWaits,
    BackendClock,
};

enum class SubmitResult {
    Submitted,
    WouldBlock,
    Stopped,
    Stale,
    Rejected,
};

enum class BackendEventKind {
    Decoded,
    Presented,
    Dropped,
    Error,
    RecoveryComplete,
};

using BackendEventType = BackendEventKind;

struct BackendEvent {
    // These aliases keep call sites compact while retaining a strongly typed
    // field for serialization and diagnostics.
    static constexpr BackendEventKind Decoded = BackendEventKind::Decoded;
    static constexpr BackendEventKind Presented = BackendEventKind::Presented;
    static constexpr BackendEventKind Dropped = BackendEventKind::Dropped;
    static constexpr BackendEventKind Error = BackendEventKind::Error;
    static constexpr BackendEventKind RecoveryComplete = BackendEventKind::RecoveryComplete;

    BackendEventKind kind = BackendEventKind::Decoded;
    std::uint64_t pipelineEpoch = 0;
    std::uint64_t handoffEpoch = 0;
    std::uint64_t sessionSerial = 0;
    EncodedStreamKey streamKey;
    std::uint64_t generation = 0;
    std::uint64_t recoveryToken = 0;
    std::uint64_t cursor = 0;
    std::chrono::milliseconds queueAge{0};
    // Monotonic host time at which the backend observed the event.  In
    // particular, Presented carries the sink callback time so asynchronous
    // event dispatch cannot distort presentation-cadence percentiles.
    std::chrono::steady_clock::time_point observedAt{};
    std::string reason;
};

using BackendEventCallback = std::function<void(BackendEvent)>;

enum class H264FeedMode {
    StreamChunk,
    AnnexBAccessUnit,
};

enum class OverlayMode {
    Product,
    Debug,
};

enum class VideoDecoderRecoveryResult {
    NotInitialized,
    Flushed,
    RecreatedFallback,
};

const char* renderBackendName(RenderBackend backend);
RenderBackend parseRenderBackendOrNone(std::string_view text, bool* ok);
const char* schedulingModeName(SchedulingMode mode);
const char* submitResultName(SubmitResult result);
const char* backendEventKindName(BackendEventKind kind);
const char* backendEventName(BackendEventKind kind);
// Allocate a process-unique, non-zero epoch for one backend pipeline
// instance. Stream keys can be reused after a physical-session rebuild, so
// asynchronous callbacks fence on both this epoch and the complete key.
std::uint64_t allocateRenderPipelineEpoch() noexcept;
bool backendEventEpochMatches(
    std::uint64_t expectedPipelineEpoch,
    const BackendEvent& event) noexcept;
bool backendPresentationEventMatches(
    bool presentationEnabled,
    const EncodedStreamKey& activeStream,
    const EncodedStreamKey& eventStream);
const char* h264FeedModeName(H264FeedMode mode);
H264FeedMode parseH264FeedModeOrDefault(std::string_view text, bool* ok);
const char* overlayModeName(OverlayMode mode);

struct MediaRenderHostOptions {
    RenderBackend backend = RenderBackend::MfD3d11;
    SchedulingMode schedulingMode = SchedulingMode::CallerWaits;
    BackendEventCallback backendEventCallback;
    H264FeedMode h264FeedMode = H264FeedMode::StreamChunk;
    bool enableVideo = true;
    bool enableAudio = true;
    bool startMuted = false;
    bool overlayEnabled = true;
    OverlayMode overlayMode = OverlayMode::Product;
    bool lazyVideoWindow = false;
    bool showStatsOverlay = true;
    bool showIdleStatusScreen = true;
    bool startFullscreen = false;
    bool deferShowUntilFirstPresent = false;
    bool muteOnStreamOpen = true;
    bool allowSurfaceDoubleClickFullscreen = true;
    bool traceMediaFrames = false;
    bool mediaDiagnostics = false;
    // Product HID selects the codec before the backend starts so the video
    // pipeline can be built eagerly. MF ignores this field.
    std::string videoCodec = "h264";
    std::uint32_t maxVideoPresentFps = 0;
    std::uint32_t decodedVideoQueueDepth = 2;
    std::uint32_t audioDelayMs = 0;
    std::uint32_t gstreamerPlayoutDelayMs = 300;
};

struct MediaRenderBackendDiagnostics {
    RenderBackend configuredBackend = RenderBackend::None;
    RenderBackend effectiveBackend = RenderBackend::None;
    std::string fallbackReason;
    std::uint64_t fallbackCount = 0;
    std::uint64_t fallbackEpoch = 0;
    std::uint64_t pipelineEpoch = 0;
    std::uint64_t sessionSerial = 0;
    std::uint64_t handoffEpoch = 0;
    SchedulingMode schedulingMode = SchedulingMode::CallerWaits;
    std::string pipelineState;
    std::string videoPipelineState;
    std::string videoCodec;
    std::string audioPipelineState;
    std::uint32_t gstreamerPlayoutDelayMs = 0;
    std::string caps;
    std::string memoryType;
    std::string gpuAdapter;
    std::int64_t gpuAdapterLuid = 0;
    std::uint64_t gpuMemoryBudgetBytes = 0;
    std::uint64_t gpuMemoryUsageBytes = 0;
    std::string deviceRemovedReason;
    std::string gstreamerVersion;
    std::uint64_t appsrcBackpressure = 0;
    std::uint64_t submitted = 0;
    std::uint64_t decoded = 0;
    std::uint64_t presented = 0;
    std::uint64_t dropped = 0;
    std::uint64_t videoInput = 0;
    std::uint64_t videoSubmitted = 0;
    std::uint64_t videoDecoded = 0;
    std::uint64_t videoSink = 0;
    std::uint64_t videoCorrelatedPresented = 0;
    std::uint64_t videoPresented = 0;
    std::uint64_t videoSinkRendered = 0;
    std::uint64_t videoSinkDropped = 0;
    std::uint64_t videoCorrelationDropped = 0;
    std::uint64_t videoInputKeyframes = 0;
    std::uint64_t videoSubmittedKeyframes = 0;
    std::uint64_t videoDecodedKeyframes = 0;
    std::uint64_t videoSinkKeyframes = 0;
    std::uint64_t videoPresentedKeyframes = 0;
    std::uint64_t videoTimestampClamps = 0;
    std::uint64_t videoUnsafeDiscontinuities = 0;
    double inputFps = 0.0;
    double submitFps = 0.0;
    double decodeFps = 0.0;
    double sinkFps = 0.0;
    double correlatedPresentFps = 0.0;
    double presentFps = 0.0;
    bool videoRatesValid = false;
    std::uint64_t qos = 0;
    std::uint64_t queuedBuffers = 0;
    std::uint64_t queuedBytes = 0;
    std::uint64_t videoAppsrcLevelBuffers = 0;
    std::uint64_t videoAppsrcLevelBytes = 0;
    std::uint64_t audioAppsrcLevelBuffers = 0;
    std::uint64_t audioAppsrcLevelBytes = 0;
    std::uint64_t audioAppsrcQueueMs = 0;
    std::uint64_t audioInput = 0;
    std::uint64_t audioSubmitted = 0;
    std::uint64_t audioDecoded = 0;
    std::uint64_t audioSink = 0;
    double audioInputFps = 0.0;
    double audioSubmitFps = 0.0;
    double audioDecodeFps = 0.0;
    double audioSinkFps = 0.0;
    bool audioRatesValid = false;
    std::uint64_t audioBackpressure = 0;
    std::uint64_t audioQueueLevelBuffers = 0;
    std::uint64_t audioQueueLevelBytes = 0;
    std::uint64_t audioQueueLevelTimeNs = 0;
    std::uint64_t audioGstQueueMs = 0;
    std::uint64_t audioSinkRendered = 0;
    std::uint64_t audioSinkDropped = 0;
    bool audioSinkStatsValid = false;
    // Audio timeline diagnostics are copied from the branch's relaxed
    // snapshot.  They are intentionally separate from sink/drop counters:
    // a monotonic clamp means a re-anchor was moved forward, while the
    // recovery action describes the segment policy selected for the latest
    // observation.
    std::uint64_t audioPtsMonotonicClamps = 0;
    std::string audioRecoveryAction;
    std::uint64_t audioSegmentId = 0;
    std::uint64_t audioSegmentFirstCursorUs = 0;
    std::uint64_t audioSegmentFirstSamples = 0;
    // GstBaseSink's configured endpoint buffering/latency. These are sampled
    // by the branch status thread and are diagnostic-only; they do not enter
    // the audio feeder or streaming callback.
    std::int64_t audioSinkBufferTimeUs = 0;
    std::int64_t audioSinkLatencyTimeUs = 0;
    std::uint64_t audioDeviceTimestampJumps = 0;
    std::uint64_t audioTimelineReanchors = 0;
    std::int64_t audioDevicePhaseErrorNs = 0;
    std::string audioClockState;
    std::string audioGapReason;
    double audioPhaseErrorMs = 0.0;
    std::uint64_t audioSourcePhaseDebtMs = 0;
    std::uint64_t audioPlayoutQueueMs = 0;
    std::uint64_t audioSinkStallMs = 0;
    double audioRateEstimatePpm = 0.0;
    double audioRateCorrectionPpm = 0.0;
    std::uint64_t audioRephaseCount = 0;
    std::uint64_t audioCatchupCount = 0;
    std::uint64_t audioCatchupDroppedAu = 0;
    std::uint64_t audioLastPacketAgeMs = 0;
    std::uint64_t audioFeederQueueMs = 0;
    std::uint64_t lastAudioPtsNs = 0;
    std::uint64_t lastAudioSinkPtsNs = 0;
    std::uint64_t pendingTimestampDepth = 0;
    std::uint64_t presentReadyDepth = 0;
    std::uint64_t lastVideoSourceTimestampUs = 0;
    std::uint64_t lastVideoPtsNs = 0;
    std::uint64_t lastVideoDurationNs = 0;
    std::uint64_t lastSinkPtsNs = 0;
    std::uint64_t lastPresentedPtsNs = 0;
    std::uint64_t lastPresentedSourceTimestampUs = 0;
    std::uint64_t pipelineRunningTimeNs = 0;
    std::int64_t videoPtsAheadNs = 0;
    std::int64_t sinkPtsAheadNs = 0;
    std::uint64_t sourceToSubmitMs = 0;
    std::uint64_t submitToDecodeMs = 0;
    std::uint64_t decodeToPresentMs = 0;
};

struct VideoLatencyPercentiles {
    std::uint64_t samples = 0;
    std::uint64_t p50Ms = 0;
    std::uint64_t p95Ms = 0;
    std::uint64_t p99Ms = 0;
};

struct VideoRenderPipelineStats {
    VideoLatencyPercentiles decode;
    VideoLatencyPercentiles present;
    VideoLatencyPercentiles presentInterval;
    std::uint32_t decodedQueueDepth = 0;
    std::uint32_t decodedQueueCapacity = 0;
    std::uint64_t decodedFramesDropped = 0;
    std::uint64_t presentBusyDrops = 0;
    bool codecApiLowLatencyEnabled = false;
    bool mfLowLatencyEnabled = false;
};

struct AudioDelayBufferStats {
    std::uint32_t audioDelayMs = 0;
    std::uint64_t bufferedBytes = 0;
    std::uint64_t bufferedMs = 0;
    std::uint64_t actualMs = 0;
    std::uint64_t targetBytes = 0;
    std::uint64_t targetMs = 0;
    std::uint64_t backlogBytes = 0;
    std::uint64_t backlogMs = 0;
    std::uint64_t maxBufferedBytes = 0;
    std::uint64_t maxBufferedMs = 0;
    std::uint64_t queueCapBytes = 0;
    std::uint64_t queueCapMs = 0;
    std::uint64_t maxObservedBufferedBytes = 0;
    std::uint64_t maxObservedBufferedMs = 0;
    std::uint64_t trimDrops = 0;
    std::uint64_t trimmedBytes = 0;
    bool primed = false;
    bool backlogActive = false;
    bool wasapiOverflowActive = false;
    std::uint64_t wasapiOverflowDropsTotal = 0;
};

struct AudioPlaybackClockStats {
    bool valid = false;
    // The cursor of the first PCM write for the currently-running WASAPI
    // endpoint.  submittedFrames is reset on mute/reopen, so callers must
    // use this anchor instead of the stream-open cursor to map playback.
    bool anchorValid = false;
    std::uint64_t anchorCursorUs = 0;
    std::uint64_t submittedFrames = 0;
    std::uint64_t paddingFrames = 0;
    std::uint64_t playedFramesEstimate = 0;
    std::uint32_t sampleRate = 0;
};

class NearcastVideoRenderer;
class NearcastAudioRenderer;

class MediaRenderHost final {
public:
    explicit MediaRenderHost(EncodedMediaLogFn log = {});
    ~MediaRenderHost();

    MediaRenderHost(const MediaRenderHost&) = delete;
    MediaRenderHost& operator=(const MediaRenderHost&) = delete;

    bool start(const MediaRenderHostOptions& options);
    void stop();
    bool running() const;
    bool hasVideoWindow() const;
    void setStatusText(std::string text);
    void setStatsOverlayExtraText(std::string text);
    void setMuted(bool muted);
    bool isMuted() const;
    bool toggleMuted();
    bool consumeStopCastingRequested();
    // Playback-time backend failure is a physical media-path restart request,
    // not the UI's logical End Session action.  The product host consumes it
    // separately so the current lease and backend bundle can be rebuilt at a
    // session boundary.
    bool consumeBackendFatalRequested();
    bool consumeEndSessionRequested();
    bool consumeOpenStreamsRequested();
#ifdef NEARCAST_MEDIA_CORE_TESTING
    void requestBackendFatalForTest();
#endif
    bool ensureRendererRunning();
    void raiseWindowOnce();
    void closeWindow();
    void setOverlayMode(OverlayMode mode);
    OverlayMode overlayMode() const;
    void setMaxVideoPresentFps(std::uint32_t fps);
    std::uint32_t maxVideoPresentFps() const;
    void setDecodedVideoQueueDepth(std::uint32_t depth);
    void setAudioDelayMs(std::uint32_t delayMs);
    std::uint32_t audioDelayMs() const;
    AudioDelayBufferStats audioDelayBufferStats() const;
    AudioPlaybackClockStats audioPlaybackClockStats() const;
    VideoRenderPipelineStats videoPipelineStats() const;
    VideoDecoderRecoveryResult recoverVideoDecoder(
        std::string_view reason,
        const EncodedStreamKey& expectedStream);
    void resetAudioPipeline(std::uint32_t streamId, std::string_view reason);
    // BackendClock audio branches expose a lightweight recovery fence so
    // MediaCore does not duplicate a branch-local rephase with an ingress
    // catch-up. MF returns false and retains its existing policy.
    bool audioRecoveryPending() const;
    // BackendClock Gst-only signal requesting MediaCore to trim stale audio
    // ingress before the next AU. MF returns false.
    bool audioCatchUpRequested() const;
    void beginBoundary(std::uint64_t boundaryEpoch,
                       std::string_view reason,
                       std::uint64_t cursorUs);
    void resetVideoBranch(std::uint64_t boundaryEpoch);
    void resetAudioBranch(std::uint64_t boundaryEpoch);
    void completeBoundary(std::uint64_t boundaryEpoch);
    bool supportsAsyncVideoPresentation() const;
    SchedulingMode schedulingMode() const;
    MediaRenderBackendDiagnostics backendDiagnostics() const;

    void onStreamOpened(const EncodedMediaDescriptor& info);
    // Typed submission is the backend-neutral contract.  MF currently maps a
    // decoder rejection to Rejected; clocked backends may additionally return
    // WouldBlock/Stale without triggering hard decoder recovery.
    SubmitResult onStreamChunk(
        EncodedMediaKind kind,
        const EncodedMediaChunk& stream,
        std::optional<std::chrono::steady_clock::time_point> targetPresentationTime = std::nullopt);

    // Temporary naming shim for call sites introduced while the typed
    // contract was being rolled out. Both entry points preserve the complete
    // result; new code should use onStreamChunk().
    SubmitResult submitStreamChunk(
        EncodedMediaKind kind,
        const EncodedMediaChunk& stream,
        std::optional<std::chrono::steady_clock::time_point> targetPresentationTime = std::nullopt);

    // Compatibility shim for legacy tests/callers that still collapse the MF
    // decoder result to a bool. Transient and lifecycle outcomes are accepted
    // here specifically so they cannot be mistaken for decoder corruption.
    bool onStreamChunkAccepted(
        EncodedMediaKind kind,
        const EncodedMediaChunk& stream,
        std::optional<std::chrono::steady_clock::time_point> targetPresentationTime = std::nullopt);
    void onStreamClosed(EncodedMediaKind kind, const EncodedStreamKey& streamKey);
    // Legacy id-only compatibility shim. Lifecycle-driven callers use the
    // complete key overload so generation reuse is fenced end to end.
    void onStreamClosed(EncodedMediaKind kind, std::uint32_t streamId);

private:
    void logLine(std::string_view line) const;

    MediaRenderHostOptions _options;
    EncodedMediaLogFn _log;
    std::atomic_bool _running{false};
    std::atomic_bool _muted{false};
    // A playback-time GStreamer fatal is consumed separately from UI actions.
    // It intentionally does not trigger an in-place Gst <-> MF switch; the
    // source tears down the physical media path and the next session performs
    // normal startup probing and backend selection again.
    std::atomic_bool _backendEndSessionRequested{false};
    std::atomic<OverlayMode> _overlayMode{OverlayMode::Product};
    std::atomic<std::uint32_t> _maxVideoPresentFps{0};
    std::atomic<std::uint32_t> _audioDelayMs{0};
    bool _comInitialized = false;
    bool _mfStarted = false;
    std::unique_ptr<NearcastVideoRenderer> _video;
    std::unique_ptr<NearcastAudioRenderer> _audio;
    std::unique_ptr<gstreamer::GStreamerAvBackend> _gstreamer;
    std::atomic<std::uint64_t> _lastPresentedSourceTimestampUs{0};
    // Monotonic product-side fence for split Gst callbacks. MF events use
    // handoffEpoch==0 and remain governed by their existing stream-key fence.
    std::atomic<std::uint64_t> _handoffEpochFence{0};
    std::atomic<std::uint64_t> _sessionSerialFence{0};
    MediaRenderBackendDiagnostics _backendDiagnostics;
};

} // namespace nearcast::media
