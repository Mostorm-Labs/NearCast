#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "profiles/media/media_types.hpp"

namespace nearcast::media {

using LogFn = axtp::mediahost::LogFn;
using MediaKind = axtp::mediahost::MediaKind;
using MediaStreamInfo = axtp::mediahost::MediaStreamInfo;
using StreamPayload = axtp::StreamPayload;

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
    std::uint32_t audioDelayMs = 250;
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
    std::uint64_t submittedFrames = 0;
    std::uint64_t paddingFrames = 0;
    std::uint64_t playedFramesEstimate = 0;
    std::uint32_t sampleRate = 0;
};

class NearcastVideoRenderer;
class NearcastAudioRenderer;

class MediaRenderHost final {
public:
    explicit MediaRenderHost(LogFn log = {});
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
    void setAudioDelayMs(std::uint32_t delayMs);
    std::uint32_t audioDelayMs() const;
    AudioDelayBufferStats audioDelayBufferStats() const;
    AudioPlaybackClockStats audioPlaybackClockStats() const;
    void resetVideoDecoder(std::string_view reason);

    void onStreamOpened(const MediaStreamInfo& info);
    void onStreamChunk(MediaKind kind, const StreamPayload& stream);
    void onStreamClosed(MediaKind kind, std::uint32_t streamId);

private:
    void logLine(std::string_view line) const;

    MediaRenderHostOptions _options;
    LogFn _log;
    std::atomic_bool _running{false};
    std::atomic_bool _muted{false};
    std::atomic<OverlayMode> _overlayMode{OverlayMode::Product};
    std::atomic<std::uint32_t> _maxVideoPresentFps{0};
    std::atomic<std::uint32_t> _audioDelayMs{250};
    bool _comInitialized = false;
    bool _mfStarted = false;
    std::unique_ptr<NearcastVideoRenderer> _video;
    std::unique_ptr<NearcastAudioRenderer> _audio;
};

} // namespace nearcast::media
