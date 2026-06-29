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
    std::uint32_t maxVideoPresentFps = 0;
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
    void closeWindow();
    void setOverlayMode(OverlayMode mode);
    OverlayMode overlayMode() const;
    void setMaxVideoPresentFps(std::uint32_t fps);
    std::uint32_t maxVideoPresentFps() const;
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
    bool _comInitialized = false;
    bool _mfStarted = false;
    std::unique_ptr<NearcastVideoRenderer> _video;
    std::unique_ptr<NearcastAudioRenderer> _audio;
};

} // namespace nearcast::media
