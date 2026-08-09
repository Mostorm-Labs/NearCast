#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "media/EncodedMedia.h"
#include "media/render/win32/MediaRenderHost.h"

namespace nearcast::media::gstreamer {

struct AvBackendOptions {
    bool enableVideo = true;
    bool enableAudio = true;
    bool startMuted = false;
    void* videoWindow = nullptr;
    std::uint32_t maxVideoPresentFps = 0;
    std::uint32_t decodedVideoQueueDepth = 2;
    std::uint32_t audioDelayMs = 0;
    std::uint32_t playoutDelayMs = 300;
    // Codec is selected by the product before the backend starts. The
    // internal default remains H.264 for generic/test callers; HID passes
    // its H.265 product default explicitly.
    std::string videoCodec = "h264";
    std::uint64_t pipelineEpoch = 0;
    // Diagnostic sampling and formatting run on the private branch/status
    // threads. Streaming callbacks only update relaxed atomics or fixed rings.
    bool mediaDiagnostics = false;
    BackendEventCallback eventCallback;
    EncodedMediaLogFn log;
};

struct AvBackendStats {
    bool compiledIn = false;
    bool running = false;
    bool fatalError = false;
    std::uint64_t pipelineEpoch = 0;
    std::uint64_t sessionSerial = 0;
    std::uint64_t handoffEpoch = 0;
    std::string pipelineState;
    std::string videoPipelineState;
    std::string videoCodec;
    std::string audioPipelineState;
    std::uint32_t playoutDelayMs = 0;
    std::string caps;
    std::string memoryType;
    std::string gpuAdapter;
    std::int64_t gpuAdapterLuid = 0;
    std::uint64_t gpuMemoryBudgetBytes = 0;
    std::uint64_t gpuMemoryUsageBytes = 0;
    std::string deviceRemovedReason;
    std::string gstreamerVersion;
    std::string failureReason;
    std::uint64_t appsrcBackpressure = 0;
    // submitted is the aggregate A/V appsrc count retained for compatibility.
    // The video-only stage counters below are what the HID overlay/control
    // plane use for a meaningful input -> decode -> sink -> present funnel.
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
    // Random-access accounting is deliberately separate from generic frame
    // counters.  It answers the important recovery question directly: did an
    // encoded IDR reach appsrc/decoder/sink, or was only a decoded surface
    // skipped by a downstream rate policy?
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
    std::uint64_t audioQueueLevelBuffers = 0;
    std::uint64_t audioQueueLevelBytes = 0;
    std::uint64_t audioQueueLevelTimeNs = 0;
    std::uint64_t audioGstQueueMs = 0;
    std::uint64_t pendingTimestampDepth = 0;
    std::uint64_t presentReadyDepth = 0;
    // Compatibility view used by the backend-neutral overlay. The split Gst
    // backend has no decoded queue and reports zero; MF still supplies it.
    std::uint64_t decodedQueueDepth = 0;
    std::uint64_t decodedQueueCapacity = 2;
    std::uint64_t presentBusyDrops = 0;
    std::uint64_t lastVideoSourceTimestampUs = 0;
    std::uint64_t lastVideoPtsNs = 0;
    std::uint64_t lastVideoDurationNs = 0;
    std::uint64_t lastSinkPtsNs = 0;
    std::uint64_t lastPresentedPtsNs = 0;
    std::uint64_t pipelineRunningTimeNs = 0;
    std::int64_t videoPtsAheadNs = 0;
    std::int64_t sinkPtsAheadNs = 0;
    std::uint64_t sourceToSubmitMs = 0;
    std::uint64_t submitToDecodeMs = 0;
    std::uint64_t decodeToPresentMs = 0;

    // Audio branch diagnostics. These counters are snapshots of relaxed
    // atomics updated by Gst pad probes; they must never be used as a
    // synchronization mechanism for the streaming path.
    std::uint64_t audioInput = 0;
    std::uint64_t audioSubmitted = 0;
    std::uint64_t audioDecoded = 0;
    std::uint64_t audioSink = 0;
    std::uint64_t audioPcmBuffers = 0;
    std::uint64_t audioPcmBytes = 0;
    std::uint64_t audioPcmFrames = 0;
    std::uint64_t audioPcmNonZeroBuffers = 0;
    std::uint64_t audioPcmZeroBuffers = 0;
    std::uint64_t audioPcmMaxAbsMilli = 0;
    // Low-frequency level samples computed from the actual PCM buffers.
    // RMS is the most useful indication of sustained decoded level; peak is
    // the largest normalized sample observed in the diagnostic sample set.
    std::uint64_t audioPcmRmsMilli = 0;
    std::uint64_t audioPcmPeakMilli = 0;
    // Sampled after the volume element, at the actual sink pad. These are
    // separate from decoded-PCM counters so endpoint/session mute can be
    // distinguished from a decoder producing silence.
    std::uint64_t audioSinkPcmSampledBuffers = 0;
    std::uint64_t audioSinkPcmNonZeroBuffers = 0;
    std::uint64_t audioSinkPcmZeroBuffers = 0;
    std::uint64_t audioSinkPcmMaxAbsMilli = 0;
    std::uint64_t audioSinkPcmRmsMilli = 0;
    std::uint64_t audioSinkPcmPeakMilli = 0;
    std::uint64_t audioPtsBackward = 0;
    std::uint64_t audioPtsMonotonicClamps = 0;
    // Identifier and anchor of the currently active sample-count timeline.
    // These are diagnostic snapshots only; they are updated with relaxed
    // atomics on the audio control thread and never participate in submit or
    // recovery decisions.
    std::uint64_t audioSegmentId = 0;
    std::uint64_t audioSegmentFirstCursorUs = 0;
    std::uint64_t audioSegmentFirstSamples = 0;
    std::uint64_t audioPtsDiscontinuities = 0;
    // Device timestamps are sampled and retained for A/V diagnostics, but
    // ordinary HID timestamp jitter never changes the sample-driven PTS sent
    // to the clocked WASAPI sink.
    std::uint64_t audioDeviceTimestampJumps = 0;
    std::uint64_t audioTimelineReanchors = 0;
    std::int64_t audioDevicePhaseErrorNs = 0;
    std::string audioClockState;
    std::string audioGapReason;
    std::string audioRecoveryAction;
    double audioPhaseErrorMs = 0.0;
    // Distinguish source-cursor phase debt from the actual encoded/playout
    // queue span and from a sink that stopped advancing.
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
    std::uint64_t audioBackpressure = 0;
    // wasapisink's pad probe only proves that PCM reached the sink task.  These
    // counters come from GstBaseSink's own statistics and therefore distinguish
    // "accepted by the sink pad" from "rendered by the audio endpoint".
    std::uint64_t audioSinkRendered = 0;
    std::uint64_t audioSinkDropped = 0;
    bool audioSinkStatsValid = false;
    bool audioSinkSync = true;
    bool audioSinkProvideClock = false;
    std::int64_t audioSinkBufferTimeUs = 0;
    std::int64_t audioSinkLatencyTimeUs = 0;
    std::string audioSinkFactory;
    // Explicit eRender/eConsole endpoint selected for the WASAPI sink.  The
    // ID is diagnostic-only when the sink does not expose a writable device
    // property; an empty value means the sink retained role-based selection.
    std::string audioSinkDevice;
    std::string audioSinkDeviceName;
    bool audioSinkMuteValid = false;
    bool audioSinkMute = false;
    bool audioSinkVolumeValid = false;
    double audioSinkVolume = 1.0;
    std::uint64_t lastAudioSourceTimestampUs = 0;
    std::uint64_t lastAudioDevicePtsNs = 0;
    std::uint64_t lastAudioPtsNs = 0;
    std::uint64_t lastAudioDurationNs = 0;
    std::uint64_t lastAudioPtsDeltaNs = 0;
    std::uint64_t lastAudioPcmPtsNs = 0;
    std::uint64_t lastAudioSinkPtsNs = 0;
    double audioInputFps = 0.0;
    double audioSubmitFps = 0.0;
    double audioDecodeFps = 0.0;
    double audioSinkFps = 0.0;
    bool audioRatesValid = false;
    bool audioPcmObserved = false;
    bool audioMuted = false;
    double audioVolume = 1.0;
    std::string audioDecoderFactory;
    std::string audioCaps;
    std::string audioPcmCaps;
    std::uint32_t audioInputSampleRate = 0;
    std::uint32_t audioPcmSampleRate = 0;
    std::uint32_t audioPcmChannels = 0;
    std::string audioPcmFormat;
    std::uint64_t audioInputLastGapUs = 0;
    std::uint64_t audioInputMaxGapUs = 0;
    std::uint64_t audioSubmitLastGapUs = 0;
    std::uint64_t audioSubmitMaxGapUs = 0;
    std::uint64_t audioDecodeLastGapUs = 0;
    std::uint64_t audioDecodeMaxGapUs = 0;
    std::uint64_t audioSinkLastGapUs = 0;
    std::uint64_t audioSinkMaxGapUs = 0;
};

// Session-scoped facade over two independent HID GStreamer renderers. Video
// and audio each own a private pipeline, feeder thread, GMainContext and
// bounded non-leaky FIFO. They share only the GstSystemClock/session anchor;
// product policy (fallback, reconnect and arbitration) stays in NearCast.
class GStreamerAvBackend final {
public:
    GStreamerAvBackend();
    ~GStreamerAvBackend();

    GStreamerAvBackend(const GStreamerAvBackend&) = delete;
    GStreamerAvBackend& operator=(const GStreamerAvBackend&) = delete;

    bool start(const AvBackendOptions& options, std::string& failureReason);
    void stop();
    bool running() const;

    void openStream(const EncodedMediaDescriptor& descriptor);
    SubmitResult submit(EncodedMediaKind kind, const EncodedMediaChunk& chunk);
    void closeStream(EncodedMediaKind kind, const EncodedStreamKey& streamKey);
    // Legacy id-only compatibility shim. Product lifecycle paths must retain
    // session/generation through the overload above.
    void closeStream(EncodedMediaKind kind, std::uint32_t streamId);
    void setMuted(bool muted);
    void setMaxVideoPresentFps(std::uint32_t fps);
    void setAudioDelayMs(std::uint32_t delayMs);
    void resetAudioPipeline(std::uint32_t streamId, std::string_view reason);
    // True while the audio branch owns an in-flight rephase/recovery or its
    // short settle window. MediaCore uses this as a recovery fence and must
    // not start a second ingress catch-up episode during that interval.
    bool audioRecoveryPending() const;
    // True when the Gst branch has detected phase debt and MediaCore must
    // trim its own ingress to the bounded live window before the next AU.
    // Ordinary source-silence rephase does not set this flag.
    bool audioCatchUpRequested() const;
    // Backend-neutral session boundary used by AirPlay→HID handoff. Branches
    // reset independently on their own control threads; no Gst object is
    // touched by the caller.
    void beginBoundary(std::uint64_t boundaryEpoch,
                       std::string_view reason,
                       std::uint64_t cursorUs);
    void resetVideoBranch(std::uint64_t boundaryEpoch);
    void resetAudioBranch(std::uint64_t boundaryEpoch);
    void completeBoundary(std::uint64_t boundaryEpoch);

    // Snapshot maintained by the audio feeder/status thread. The caller never
    // touches a GstClock/GstPipeline object directly.
    AudioPlaybackClockStats audioPlaybackClockStats() const;

    AvBackendStats stats() const;

private:
    struct Impl;
    // Worker/event threads retain Impl while running. This keeps a fatal
    // session callback safe even if it releases the facade from that thread.
    std::shared_ptr<Impl> impl_;
};

} // namespace nearcast::media::gstreamer
