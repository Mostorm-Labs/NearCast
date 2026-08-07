#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "media/EncodedMedia.h"
#include "media/render/win32/MediaRenderHost.h"

enum class MediaCoreFlowMode {
    Off,
    Conservative,
    Realtime,
};

enum class MediaCoreAvSyncMode {
    Independent,
    AudioMaster,
};

enum class VideoRecoveryState {
    Stable,
    AwaitingIdrSoft,
    AwaitingIdrHard,
    Switching,
    Cooldown,
};

inline const char* videoRecoveryStateName(VideoRecoveryState state)
{
    switch (state) {
    case VideoRecoveryState::Stable:
        return "stable";
    case VideoRecoveryState::AwaitingIdrSoft:
        return "awaiting-idr-soft";
    case VideoRecoveryState::AwaitingIdrHard:
        return "awaiting-idr-hard";
    case VideoRecoveryState::Switching:
        return "switching";
    case VideoRecoveryState::Cooldown:
        return "cooldown";
    }
    return "stable";
}

struct VideoKeyFrameRequest {
    std::uint32_t streamId = 0;
    std::uint64_t recoveryId = 0;
    std::string reason;
};

#ifdef NEARCAST_MEDIA_CORE_TESTING
// Internal deterministic seam. It is compiled only into MediaCore tests and
// does not change the NearCast product ABI.
struct MediaCoreTestHooks {
    std::function<nearcast::media::VideoDecoderRecoveryResult(std::string_view)>
        recoverVideoDecoder;
    std::function<bool(const nearcast::media::EncodedMediaChunk&)> deliverVideo;
    std::function<void(const nearcast::media::EncodedMediaChunk&)> deliverAudio;
    std::function<nearcast::media::AudioPlaybackClockStats()> audioPlaybackClockStats;
    // New tests can exercise the backend-neutral result contract directly.
    // Keep it after the legacy fields so positional characterization-hook
    // initializers remain source-compatible.
    std::function<nearcast::media::SubmitResult(
        const nearcast::media::EncodedMediaChunk&)> submitVideo;
    std::function<nearcast::media::SubmitResult(
        const nearcast::media::EncodedMediaChunk&)> submitAudio;
    std::function<std::optional<std::uint64_t>()>
        presentedVideoSourceTimestampUs;
    // Test-only policy seam; production always derives this from the active
    // renderer backend. Appended to preserve positional hook initializers.
    std::optional<nearcast::media::SchedulingMode> schedulingModeOverride;
};
#endif

struct MediaTimingPercentiles {
    std::uint64_t samples = 0;
    std::uint64_t p50 = 0;
    std::uint64_t p95 = 0;
    std::uint64_t p99 = 0;
};

struct MediaCoreStats {
    std::string configuredRenderBackend;
    std::string effectiveRenderBackend;
    std::string fallbackReason;
    std::uint64_t fallbackCount = 0;
    std::uint64_t fallbackEpoch = 0;
    std::string pipelineState;
    std::string videoPipelineState;
    std::string videoCodec;
    std::string audioPipelineState;
    // Fence of the active HID Gst bundle.  Keep these names backend-prefixed
    // because EmbeddedAxentSource already exposes its product handoffEpoch.
    // They are diagnostic snapshots only and never gate MediaCore workers.
    std::uint64_t backendSessionSerial = 0;
    std::uint64_t backendHandoffEpoch = 0;
    std::uint32_t gstreamerPlayoutDelayMs = 0;
    std::string pipelineCaps;
    std::string pipelineMemoryType;
    std::string pipelineGpuAdapter;
    std::int64_t pipelineGpuAdapterLuid = 0;
    std::uint64_t gpuMemoryBudgetBytes = 0;
    std::uint64_t gpuMemoryUsageBytes = 0;
    std::string deviceRemovedReason;
    std::string gstreamerVersion;
    std::uint64_t appsrcBackpressure = 0;
    std::uint64_t backendSubmitted = 0;
    std::uint64_t backendDecoded = 0;
    std::uint64_t rendered = 0;
    std::uint64_t dropped = 0;
    std::uint64_t backendVideoInput = 0;
    std::uint64_t backendVideoSubmitted = 0;
    std::uint64_t backendVideoDecoded = 0;
    std::uint64_t backendVideoSink = 0;
    std::uint64_t backendVideoCorrelatedPresented = 0;
    std::uint64_t backendVideoPresented = 0;
    std::uint64_t backendVideoSinkRendered = 0;
    std::uint64_t backendVideoSinkDropped = 0;
    std::uint64_t backendVideoCorrelationDropped = 0;
    std::uint64_t backendVideoInputKeyframes = 0;
    std::uint64_t backendVideoSubmittedKeyframes = 0;
    std::uint64_t backendVideoDecodedKeyframes = 0;
    std::uint64_t backendVideoSinkKeyframes = 0;
    std::uint64_t backendVideoPresentedKeyframes = 0;
    std::uint64_t backendVideoTimestampClamps = 0;
    std::uint64_t backendVideoUnsafeDiscontinuities = 0;
    double inputFps = 0.0;
    double submitFps = 0.0;
    double decodeFps = 0.0;
    double sinkFps = 0.0;
    double correlatedRenderFps = 0.0;
    double renderFps = 0.0;
    bool backendVideoRatesValid = false;
    std::uint64_t qos = 0;
    std::uint64_t backendQueuedBuffers = 0;
    std::uint64_t backendQueuedBytes = 0;
    std::uint64_t videoAppsrcLevelBuffers = 0;
    std::uint64_t videoAppsrcLevelBytes = 0;
    std::uint64_t audioAppsrcLevelBuffers = 0;
    std::uint64_t audioAppsrcLevelBytes = 0;
    std::uint64_t audioAppsrcQueueMs = 0;
    std::uint64_t backendAudioInput = 0;
    std::uint64_t backendAudioSubmitted = 0;
    std::uint64_t backendAudioDecoded = 0;
    std::uint64_t backendAudioSink = 0;
    double audioInputFps = 0.0;
    double audioSubmitFps = 0.0;
    double audioDecodeFps = 0.0;
    double audioSinkFps = 0.0;
    bool backendAudioRatesValid = false;
    std::uint64_t audioBackpressure = 0;
    std::uint64_t audioQueueLevelBuffers = 0;
    std::uint64_t audioQueueLevelBytes = 0;
    std::uint64_t audioQueueLevelTimeNs = 0;
    std::uint64_t audioGstQueueMs = 0;
    std::uint64_t audioSinkRendered = 0;
    std::uint64_t audioSinkDropped = 0;
    bool audioSinkStatsValid = false;
    std::uint64_t audioPtsMonotonicClamps = 0;
    std::string audioRecoveryAction;
    std::uint64_t audioSegmentId = 0;
    std::uint64_t audioSegmentFirstCursorUs = 0;
    std::uint64_t audioSegmentFirstSamples = 0;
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
    std::uint64_t lastBackendAudioPtsNs = 0;
    std::uint64_t lastBackendAudioSinkPtsNs = 0;
    std::uint64_t pendingTimestampDepth = 0;
    std::uint64_t presentReadyDepth = 0;
    std::uint64_t lastBackendVideoSourceTimestampUs = 0;
    std::uint64_t lastBackendVideoPtsNs = 0;
    std::uint64_t lastBackendVideoDurationNs = 0;
    std::uint64_t lastBackendSinkPtsNs = 0;
    std::uint64_t lastBackendPresentedPtsNs = 0;
    std::uint64_t pipelineRunningTimeNs = 0;
    std::int64_t videoPtsAheadNs = 0;
    std::int64_t sinkPtsAheadNs = 0;
    std::uint64_t sourceToSubmitMs = 0;
    std::uint64_t submitToDecodeMs = 0;
    std::uint64_t decodeToPresentMs = 0;
    std::uint64_t videoReceived = 0;
    std::uint64_t audioReceived = 0;
    std::uint64_t videoDelivered = 0;
    std::uint64_t audioDelivered = 0;
    std::uint64_t videoQueueDropped = 0;
    std::uint64_t videoLateDropped = 0;
    std::uint64_t videoResyncs = 0;
    std::uint64_t lateKeyframeRebases = 0;
    std::uint64_t videoKeyframes = 0;
    std::uint64_t flushes = 0;
    std::uint64_t currentVideoQueueFrames = 0;
    std::uint64_t currentVideoQueueBytes = 0;
    std::uint64_t maxVideoQueueFrames = 0;
    std::uint64_t maxVideoQueueBytes = 0;
    std::uint64_t lastKeyframeIntervalMs = 0;
    std::uint64_t maxKeyframeIntervalMs = 0;
    std::uint64_t lastKeyframeBytes = 0;
    std::uint64_t maxKeyframeBytes = 0;
    std::uint64_t slowVideoDeliveries = 0;
    std::uint64_t lastVideoDeliveryMs = 0;
    std::uint64_t maxVideoDeliveryMs = 0;
    std::uint64_t lastLateDropMs = 0;
    std::uint64_t maxLateDropMs = 0;
    std::uint64_t lastLateKeyframeRebaseMs = 0;
    std::uint64_t maxLateKeyframeRebaseMs = 0;
    std::uint64_t lastLateDropQueueFrames = 0;
    std::uint64_t lastLateDropBytes = 0;
    std::uint64_t lastLateDropCursor = 0;
    bool lastLateDropKeyframe = false;
    std::uint64_t lastVideoCursor = 0;
    std::uint64_t lastAudioCursor = 0;
    std::uint64_t lastVideoAgeMs = 0;
    std::uint64_t lastAudioAgeMs = 0;
    std::int64_t lastAvDeltaUs = 0;
    std::int64_t latestPacketAvDeltaUs = 0;
    std::int64_t inputAvDeltaUs = 0;
    std::int64_t mediaAvDeltaUs = 0;
    std::int64_t playoutAvDeltaUs = 0;
    std::int64_t audioBufferedMs = 0;
    double audioClockDriftPpm = 0.0;
    std::uint64_t audioPlaybackMediaUs = 0;
    std::uint64_t lastAudioMediaUs = 0;
    std::uint64_t lastVideoMediaUs = 0;
    std::uint64_t lastPresentedVideoMediaUs = 0;
    MediaCoreAvSyncMode avSyncMode = MediaCoreAvSyncMode::Independent;
    bool hasVideoCursor = false;
    bool hasAudioCursor = false;
    bool hasAvDelta = false;
    bool hasLatestPacketAvDelta = false;
    bool hasInputAvDelta = false;
    bool hasMediaAvDelta = false;
    bool hasPresentedVideoMedia = false;
    bool hasPlayoutAvDelta = false;
    bool hasAudioBuffered = false;
    bool audioClockStatsValid = false;
    bool audioPlaybackClockValid = false;
    bool audioMasterFallback = false;
    std::uint32_t audioDelayMs = 0;
    std::uint64_t audioDelayBufferedBytes = 0;
    std::uint64_t audioDelayBufferedMs = 0;
    std::uint64_t audioDelayActualMs = 0;
    std::uint64_t audioDelayTargetBytes = 0;
    std::uint64_t audioDelayTargetMs = 0;
    std::uint64_t audioDelayBacklogBytes = 0;
    std::uint64_t audioDelayBacklogMs = 0;
    std::uint64_t audioDelayMaxBufferedBytes = 0;
    std::uint64_t audioDelayMaxBufferedMs = 0;
    std::uint64_t audioDelayQueueCapBytes = 0;
    std::uint64_t audioDelayQueueCapMs = 0;
    std::uint64_t audioDelayMaxObservedBufferedBytes = 0;
    std::uint64_t audioDelayMaxObservedBufferedMs = 0;
    std::uint64_t audioDelayTrimDrops = 0;
    std::uint64_t audioDelayTrimmedBytes = 0;
    bool audioDelayPrimed = false;
    bool audioDelayBacklogActive = false;
    bool audioWasapiOverflowActive = false;
    std::uint64_t audioWasapiOverflowDropsTotal = 0;
    std::uint64_t currentAudioIngressFrames = 0;
    std::uint64_t currentAudioIngressBytes = 0;
    std::uint64_t audioCoreQueueMs = 0;
    std::uint64_t maxAudioIngressFrames = 0;
    std::uint64_t maxAudioIngressBytes = 0;
    std::uint64_t audioIngressDrops = 0;
    std::uint64_t audioIngressDroppedBytes = 0;
    std::uint64_t audioTimelineResets = 0;
    std::uint64_t audioSequenceDrops = 0;
    std::uint64_t audioSequenceGaps = 0;
    std::uint64_t audioCursorDiscontinuities = 0;
    std::string lastAudioDiscontinuityReason;
    std::uint64_t queueLatencyMs = 0;
    std::uint64_t frontLateMs = 0;
    std::uint64_t queueSpanMs = 0;
    std::uint64_t catchUps = 0;
    std::uint64_t lastCatchUpDroppedFrames = 0;
    std::uint64_t lastCatchUpDroppedBytes = 0;
    std::uint64_t lastCatchUpLateMs = 0;
    std::uint64_t lastCatchUpQueueSpanMs = 0;
    bool waitingForVideoKeyframe = false;
    std::uint64_t videoSequenceGaps = 0;
    std::uint64_t videoSequenceDrops = 0;
    std::uint64_t explicitDiscontinuities = 0;
    std::uint64_t videoTimestampDiscontinuities = 0;
    std::uint64_t eofCompletedFrames = 0;
    std::uint64_t recoveryRequests = 0;
    std::uint64_t recoveries = 0;
    std::uint64_t decoderFlushRecoveries = 0;
    std::uint64_t decoderRecreateFallbacks = 0;
    VideoRecoveryState recoveryState = VideoRecoveryState::Stable;
    std::string lastRecoveryReason;
    MediaTimingPercentiles auAssemblyMs;
    MediaTimingPercentiles queueLatencyWindowMs;
    MediaTimingPercentiles decodeMs;
    MediaTimingPercentiles presentCallMs;
    MediaTimingPercentiles presentIntervalMs;
    std::uint32_t decodedQueueDepth = 0;
    std::uint32_t decodedQueueCapacity = 0;
    std::uint64_t decodedFramesDropped = 0;
    std::uint64_t presentBusyDrops = 0;
    bool codecApiLowLatencyEnabled = false;
    bool mfLowLatencyEnabled = false;
    // Wall-clock residence time of the AU currently at the front of the
    // encoded-video queue.  This is intentionally independent from both
    // media-clock lateness and the cursor span covered by the queue.
    std::uint64_t frontQueueAgeMs = 0;
};

struct MediaCoreOptions {
    std::uint32_t initialBufferMs = 120;
    std::uint32_t lateDropMs = 1200;
    std::uint32_t lateKeyframeRebaseMaxMs = 2000;
    std::uint32_t maxFutureWaitMs = 250;
    std::uint32_t maxVideoFrames = 0;
    std::uint32_t maxVideoBytes = 16 * 1024 * 1024;
    MediaCoreFlowMode flowMode = MediaCoreFlowMode::Off;
    MediaCoreAvSyncMode avSyncMode = MediaCoreAvSyncMode::Independent;
    std::uint32_t maxQueueLatencyMs = 0;
    std::uint32_t catchUpRecoveryBufferMs = 0;
    std::uint32_t decodedVideoQueueDepth = 2;
};

class MediaCore final {
public:
    explicit MediaCore(nearcast::media::EncodedMediaLogFn log = {});
    ~MediaCore();

    MediaCore(const MediaCore&) = delete;
    MediaCore& operator=(const MediaCore&) = delete;

    bool start(const nearcast::media::MediaRenderHostOptions& renderOptions,
               MediaCoreOptions coreOptions = {});
    void stop();
    bool running() const;
    bool hasVideoWindow() const;
    void flush();
    MediaCoreStats stats() const;

    void setStatusText(std::string text);
    void setStatsOverlayExtraText(std::string text);
    void setMuted(bool muted);
    bool isMuted() const;
    bool toggleMuted();
    bool consumeStopCastingRequested();
    bool consumeBackendFatalRequested();
    bool consumeEndSessionRequested();
    bool consumeOpenStreamsRequested();
    bool ensureRendererRunning();
    void setRendererAutoStartEnabled(bool enabled);
    void raiseWindowOnce();
    void closeWindow();
    bool debugUiActive() const;
    void setMaxVideoPresentFps(std::uint32_t fps);
    std::uint32_t maxVideoPresentFps() const;
    void setAudioDelayMs(std::uint32_t delayMs);
    std::uint32_t audioDelayMs() const;
    std::uint32_t maxVideoFrames() const;
    MediaCoreOptions flowOptions() const;
    void updateFlowOptions(const MediaCoreOptions& options);
    void setVideoKeyFrameRequestHandler(
        std::function<void(const VideoKeyFrameRequest&)> handler);
#ifdef NEARCAST_MEDIA_CORE_TESTING
    void setTestHooks(MediaCoreTestHooks hooks);
    void requestBackendFatalForTest();
#endif
    // Compatibility entry point for existing control paths. New recovery is
    // state-machine driven and treats this as an explicit soft request.
    void requestCatchUp(std::string reason);

    void openStream(const nearcast::media::EncodedMediaDescriptor& info);
    void pushFrame(nearcast::media::EncodedMediaKind kind,
                   const nearcast::media::EncodedMediaChunk& stream);
    void closeStream(nearcast::media::EncodedMediaKind kind,
                     const nearcast::media::EncodedStreamKey& streamKey);
    // Compatibility shim for legacy control/tests which only know the stream
    // id. Production lifecycle paths must use the complete key above so a
    // delayed Close cannot terminate a reused id's newer generation.
    void closeStream(nearcast::media::EncodedMediaKind kind, std::uint32_t streamId);
    void beginBackendBoundary(std::uint64_t boundaryEpoch,
                              std::string_view reason,
                              std::uint64_t cursorUs);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
