#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "media/EncodedMedia.h"

namespace nearcast::media {

enum class RenderBackend {
    None,
    SelfTest,
    MfD3d11,
};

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
const char* h264FeedModeName(H264FeedMode mode);
H264FeedMode parseH264FeedModeOrDefault(std::string_view text, bool* ok);
const char* overlayModeName(OverlayMode mode);

struct MediaRenderHostOptions {
    RenderBackend backend = RenderBackend::None;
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
    std::uint32_t maxVideoPresentFps = 0;
    std::uint32_t decodedVideoQueueDepth = 2;
    std::uint32_t audioDelayMs = 0;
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
    bool consumeEndSessionRequested();
    bool consumeOpenStreamsRequested();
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
    bool supportsAsyncVideoPresentation() const;

    void onStreamOpened(const EncodedMediaDescriptor& info);
    // Returns false only when a video AU reached the decoder and could not be
    // accepted (including the single recreate fallback). Audio and deferred
    // video input return true.
    bool onStreamChunk(
        EncodedMediaKind kind,
        const EncodedMediaChunk& stream,
        std::optional<std::chrono::steady_clock::time_point> targetPresentationTime = std::nullopt);
    void onStreamClosed(EncodedMediaKind kind, std::uint32_t streamId);

private:
    void logLine(std::string_view line) const;

    MediaRenderHostOptions _options;
    EncodedMediaLogFn _log;
    std::atomic_bool _running{false};
    std::atomic_bool _muted{false};
    std::atomic<OverlayMode> _overlayMode{OverlayMode::Product};
    std::atomic<std::uint32_t> _maxVideoPresentFps{0};
    std::atomic<std::uint32_t> _audioDelayMs{0};
    bool _comInitialized = false;
    bool _mfStarted = false;
    std::unique_ptr<NearcastVideoRenderer> _video;
    std::unique_ptr<NearcastAudioRenderer> _audio;
};

} // namespace nearcast::media
