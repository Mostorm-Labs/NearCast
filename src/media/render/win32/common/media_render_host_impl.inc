const char* renderBackendName(RenderBackend backend) {
    switch (backend) {
    case RenderBackend::None:
        return "none";
    case RenderBackend::SelfTest:
        return "self-test";
    case RenderBackend::MfD3d11:
        return "mf-d3d11";
    }
    return "none";
}

RenderBackend parseRenderBackendOrNone(std::string_view text, bool* ok) {
    if (ok != nullptr) {
        *ok = true;
    }
    if (text == "none") {
        return RenderBackend::None;
    }
    if (text == "self-test") {
        return RenderBackend::SelfTest;
    }
    if (text == "mf-d3d11") {
        return RenderBackend::MfD3d11;
    }
    if (ok != nullptr) {
        *ok = false;
    }
    return RenderBackend::None;
}

const char* h264FeedModeName(H264FeedMode mode) {
    switch (mode) {
    case H264FeedMode::StreamChunk:
        return "stream-chunk";
    case H264FeedMode::AnnexBAccessUnit:
        return "annexb-au";
    }
    return "stream-chunk";
}

const char* overlayModeName(OverlayMode mode) {
    switch (mode) {
    case OverlayMode::Product:
        return "product";
    case OverlayMode::Debug:
        return "debug";
    }
    return "product";
}

H264FeedMode parseH264FeedModeOrDefault(std::string_view text, bool* ok) {
    if (ok != nullptr) {
        *ok = true;
    }
    if (text == "stream-chunk") {
        return H264FeedMode::StreamChunk;
    }
    if (text == "annexb-au") {
        return H264FeedMode::AnnexBAccessUnit;
    }
    if (ok != nullptr) {
        *ok = false;
    }
    return H264FeedMode::StreamChunk;
}

MediaRenderHost::MediaRenderHost(LogFn log) : _log(std::move(log)) {}

MediaRenderHost::~MediaRenderHost() {
    stop();
}

bool MediaRenderHost::start(const MediaRenderHostOptions& options) {
    if (_running.load()) {
        return true;
    }
    _options = options;
    _options.audioDelayMs = std::min<std::uint32_t>(_options.audioDelayMs, 1000);
    _muted.store(options.startMuted);
    _overlayMode.store(options.overlayMode);
    _maxVideoPresentFps.store(_options.maxVideoPresentFps);
    _audioDelayMs.store(_options.audioDelayMs);
    if (_options.backend == RenderBackend::None) {
        return true;
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        _comInitialized = true;
    } else if (hr != RPC_E_CHANGED_MODE) {
        failed(hr, _log, "CoInitializeEx");
        return false;
    }
    hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    if (failed(hr, _log, "MFStartup")) {
        if (_comInitialized) {
            CoUninitialize();
            _comInitialized = false;
        }
        return false;
    }
    _mfStarted = true;

    std::ostringstream initLog;
    initLog << "renderer init: backend=" << renderBackendName(_options.backend)
            << " h264FeedMode=" << h264FeedModeName(_options.h264FeedMode)
            << " overlay=" << (_options.overlayEnabled ? "enabled" : "disabled")
            << " overlayMode=" << overlayModeName(_overlayMode.load())
            << " lazyVideoWindow=" << (_options.lazyVideoWindow ? "true" : "false")
            << " statsOverlay=" << (_options.showStatsOverlay ? "enabled" : "disabled")
            << " idleStatusScreen=" << (_options.showIdleStatusScreen ? "enabled" : "disabled")
            << " startFullscreen=" << (_options.startFullscreen ? "true" : "false")
            << " deferShowUntilFirstPresent=" << (_options.deferShowUntilFirstPresent ? "true" : "false")
            << " muteOnStreamOpen=" << (_options.muteOnStreamOpen ? "true" : "false")
            << " doubleClickFullscreen=" << (_options.allowSurfaceDoubleClickFullscreen ? "enabled" : "disabled")
            << " maxVideoPresentFps=" << _options.maxVideoPresentFps
            << " mediaTrace=" << (_options.traceMediaFrames ? "enabled" : "disabled")
            << " mediaDiagnostics=" << (_options.mediaDiagnostics ? "enabled" : "disabled")
            << " audio=" << (_options.enableAudio ? "enabled" : "disabled")
            << " audioDelayMs=" << _options.audioDelayMs
            << " muted=" << (_muted.load() ? "true" : "false");
    logLine(initLog.str());
    _running.store(true);
    if (_options.enableVideo && !_options.lazyVideoWindow) {
        _video = std::make_unique<NearcastVideoRenderer>(_log);
        if (!_video->start(_options.backend,
                           _options.h264FeedMode,
                           _options.overlayEnabled,
                           _overlayMode.load(),
                           _options.showStatsOverlay,
                           _options.showIdleStatusScreen,
                           _options.startFullscreen,
                           _options.deferShowUntilFirstPresent,
                           _options.allowSurfaceDoubleClickFullscreen,
                           _options.traceMediaFrames,
                           _options.mediaDiagnostics,
                           _options.decodedVideoQueueDepth,
                           _maxVideoPresentFps.load(),
                           [this]() { return toggleMuted(); },
                           [this]() { return isMuted(); },
                           [this](OverlayMode mode) { _overlayMode.store(mode); _options.overlayMode = mode; })) {
            stop();
            return false;
        }
    }
    if (_options.enableAudio && _options.backend == RenderBackend::MfD3d11) {
        _audio = std::make_unique<NearcastAudioRenderer>(_log);
        _audio->setTraceMediaFrames(_options.traceMediaFrames);
        _audio->setMediaDiagnostics(_options.mediaDiagnostics);
        _audio->setAudioDelayMs(_audioDelayMs.load());
        if (!_audio->start(_options.startMuted)) {
            stop();
            return false;
        }
    }
    return true;
}

void MediaRenderHost::stop() {
    if (_video != nullptr) {
        _video->stop();
        _video.reset();
    }
    if (_audio != nullptr) {
        _audio->stop();
        _audio.reset();
    }
    if (_mfStarted) {
        MFShutdown();
        _mfStarted = false;
    }
    if (_comInitialized) {
        CoUninitialize();
        _comInitialized = false;
    }
    _running.store(false);
}

bool MediaRenderHost::running() const {
    if (_options.backend == RenderBackend::None) {
        return false;
    }
    if (_video != nullptr) {
        return _video->running();
    }
    return _running.load();
}

bool MediaRenderHost::hasVideoWindow() const {
    if (_video == nullptr) {
        return false;
    }
    return _video->hasWindow();
}

void MediaRenderHost::setStatusText(std::string text) {
    if (_video != nullptr) {
        _video->setStatusText(std::move(text));
    }
}

void MediaRenderHost::setStatsOverlayExtraText(std::string text) {
    if (_video != nullptr) {
        _video->setStatsOverlayExtraText(std::move(text));
    }
}

void MediaRenderHost::setMuted(bool muted) {
    if (!_options.enableAudio) {
        logLine("renderer audio muted request ignored: audio disabled");
        _muted.store(false);
        if (_video != nullptr) {
            _video->setMuted(false);
        }
        return;
    }
    const bool previous = _muted.exchange(muted);
    if (previous != muted) {
        logLine(std::string("renderer audio mute state=") + (muted ? "muted" : "unmuted"));
    }
    _options.startMuted = muted;
    if (_audio != nullptr) {
        _audio->setMuted(muted);
    }
    if (_video != nullptr) {
        _video->setMuted(muted);
    }
}

bool MediaRenderHost::isMuted() const {
    return _muted.load();
}

bool MediaRenderHost::toggleMuted() {
    if (!_options.enableAudio) {
        logLine("renderer audio mute toggle ignored: audio disabled");
        _muted.store(false);
        return false;
    }
    const bool muted = !_muted.load();
    setMuted(muted);
    return muted;
}

bool MediaRenderHost::consumeStopCastingRequested() {
    if (_video == nullptr) {
        return false;
    }
    return _video->consumeStopCastingRequested();
}

bool MediaRenderHost::consumeEndSessionRequested() {
    if (_video == nullptr) {
        return false;
    }
    return _video->consumeEndSessionRequested();
}

bool MediaRenderHost::consumeOpenStreamsRequested() {
    if (_video == nullptr) {
        return false;
    }
    return _video->consumeOpenStreamsRequested();
}

bool MediaRenderHost::ensureRendererRunning() {
    if (!_running.load() || !_options.enableVideo || _options.backend == RenderBackend::None) {
        return _running.load();
    }
    if (_video == nullptr) {
        _video = std::make_unique<NearcastVideoRenderer>(_log);
    }
    if (_video->running()) {
        return true;
    }
    if (!_video->start(_options.backend,
                       _options.h264FeedMode,
                       _options.overlayEnabled,
                       _overlayMode.load(),
                       _options.showStatsOverlay,
                       _options.showIdleStatusScreen,
                       _options.startFullscreen,
                       _options.deferShowUntilFirstPresent,
                       _options.allowSurfaceDoubleClickFullscreen,
                       _options.traceMediaFrames,
                       _options.mediaDiagnostics,
                       _options.decodedVideoQueueDepth,
                       _maxVideoPresentFps.load(),
                       [this]() { return toggleMuted(); },
                       [this]() { return isMuted(); },
                       [this](OverlayMode mode) { _overlayMode.store(mode); _options.overlayMode = mode; })) {
        logLine("renderer restart failed: video window could not be recreated");
        return false;
    }
    _video->setMuted(_muted.load());
    return true;
}

void MediaRenderHost::raiseWindowOnce() {
    if (_video != nullptr) {
        _video->raiseWindowOnce();
    }
}

void MediaRenderHost::closeWindow() {
    if (_video != nullptr) {
        _video->closeWindow();
    }
}

void MediaRenderHost::setOverlayMode(OverlayMode mode) {
    _overlayMode.store(mode);
    _options.overlayMode = mode;
    if (_video != nullptr) {
        _video->setOverlayMode(mode);
    }
}

OverlayMode MediaRenderHost::overlayMode() const {
    return _overlayMode.load();
}

void MediaRenderHost::setMaxVideoPresentFps(std::uint32_t fps) {
    _maxVideoPresentFps.store(fps);
    if (_video != nullptr) {
        _video->setMaxPresentFps(fps);
    }
}

std::uint32_t MediaRenderHost::maxVideoPresentFps() const {
    return _maxVideoPresentFps.load();
}

void MediaRenderHost::setDecodedVideoQueueDepth(std::uint32_t depth) {
    _options.decodedVideoQueueDepth = std::clamp<std::uint32_t>(depth, 1, 8);
    if (_video != nullptr) {
        _video->setDecodedQueueCapacity(_options.decodedVideoQueueDepth);
    }
}

void MediaRenderHost::setAudioDelayMs(std::uint32_t delayMs) {
    const auto clamped = std::min<std::uint32_t>(delayMs, 1000);
    const auto previous = _audioDelayMs.exchange(clamped);
    _options.audioDelayMs = clamped;
    if (previous != clamped) {
        logLine("renderer audio delay changed previous=" + std::to_string(previous) +
                " audioDelayMs=" + std::to_string(clamped));
    }
    if (_audio != nullptr) {
        _audio->setAudioDelayMs(clamped);
    }
}

std::uint32_t MediaRenderHost::audioDelayMs() const {
    return _audioDelayMs.load();
}

AudioDelayBufferStats MediaRenderHost::audioDelayBufferStats() const {
    if (_audio != nullptr) {
        return _audio->audioDelayBufferStats();
    }
    AudioDelayBufferStats stats;
    stats.audioDelayMs = _audioDelayMs.load();
    stats.targetMs = stats.audioDelayMs;
    stats.actualMs = 0;
    return stats;
}

AudioPlaybackClockStats MediaRenderHost::audioPlaybackClockStats() const {
    if (_audio != nullptr) {
        return _audio->audioPlaybackClockStats();
    }
    return {};
}

VideoDecoderRecoveryResult MediaRenderHost::recoverVideoDecoder(
    std::string_view reason,
    const EncodedStreamKey& expectedStream) {
    if (_video == nullptr) {
        return VideoDecoderRecoveryResult::NotInitialized;
    }
    return _video->recoverDecoder(reason, expectedStream);
}

VideoRenderPipelineStats MediaRenderHost::videoPipelineStats() const {
    if (_video == nullptr) {
        return {};
    }
    return _video->pipelineStats();
}

void MediaRenderHost::resetAudioPipeline(std::uint32_t streamId, std::string_view reason) {
    if (_audio != nullptr) {
        _audio->resetPipeline(streamId, reason);
    }
}

bool MediaRenderHost::supportsAsyncVideoPresentation() const {
    // The current Windows hardware MFT/D3D11 path is fastest and most stable
    // when each decoded surface is presented in the decoder callback.  The
    // experimental cross-thread surface queue regressed 30fps input to
    // 5-15fps on real HID hardware, so MediaCore must retain its original PTS
    // wait and synchronous delivery contract until a driver-safe pipeline is
    // available.
    return false;
}

void MediaRenderHost::onStreamOpened(const MediaStreamInfo& info) {
    if (_options.muteOnStreamOpen && _options.enableAudio) {
        setMuted(true);
    }
    if (info.kind == MediaKind::Video && _video != nullptr) {
        _video->onStreamOpened(info);
    } else if (info.kind == MediaKind::Audio && _audio != nullptr) {
        _audio->onStreamOpened(info);
    }
}

bool MediaRenderHost::onStreamChunk(
    MediaKind kind,
    const StreamPayload& stream,
    std::optional<std::chrono::steady_clock::time_point> targetPresentationTime) {
    if (kind == MediaKind::Video && _video != nullptr) {
        return _video->onStreamChunk(stream, targetPresentationTime);
    } else if (kind == MediaKind::Audio && _audio != nullptr) {
        _audio->onStreamChunk(stream);
    }
    return true;
}

void MediaRenderHost::onStreamClosed(MediaKind kind, std::uint32_t streamId) {
    if (kind == MediaKind::Video && _video != nullptr) {
        _video->onStreamClosed(kind, streamId);
    } else if (kind == MediaKind::Audio && _audio != nullptr) {
        _audio->onStreamClosed(kind, streamId);
    }
}

void MediaRenderHost::logLine(std::string_view line) const {
    if (_log) {
        _log(line);
    }
}
