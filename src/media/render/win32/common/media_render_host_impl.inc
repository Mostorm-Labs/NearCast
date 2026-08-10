const char* renderBackendName(RenderBackend backend) {
    switch (backend) {
    case RenderBackend::None:
        return "none";
    case RenderBackend::SelfTest:
        return "self-test";
    case RenderBackend::MfD3d11:
        return "mf-d3d11";
    case RenderBackend::GstreamerD3d11:
        return "gstreamer-d3d11";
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
    if (text == "gstreamer-d3d11") {
        return RenderBackend::GstreamerD3d11;
    }
    if (ok != nullptr) {
        *ok = false;
    }
    return RenderBackend::None;
}

const char* schedulingModeName(SchedulingMode mode) {
    switch (mode) {
    case SchedulingMode::CallerWaits:
        return "caller-waits";
    case SchedulingMode::BackendClock:
        return "backend-clock";
    }
    return "caller-waits";
}

const char* submitResultName(SubmitResult result) {
    switch (result) {
    case SubmitResult::Submitted:
        return "submitted";
    case SubmitResult::WouldBlock:
        return "would-block";
    case SubmitResult::Stopped:
        return "stopped";
    case SubmitResult::Stale:
        return "stale";
    case SubmitResult::Rejected:
        return "rejected";
    }
    return "rejected";
}

const char* backendEventKindName(BackendEventKind kind) {
    switch (kind) {
    case BackendEventKind::Decoded:
        return "decoded";
    case BackendEventKind::Presented:
        return "presented";
    case BackendEventKind::Dropped:
        return "dropped";
    case BackendEventKind::Error:
        return "error";
    case BackendEventKind::RecoveryComplete:
        return "recovery-complete";
    }
    return "error";
}

const char* backendEventName(BackendEventKind kind) {
    return backendEventKindName(kind);
}

std::uint64_t allocateRenderPipelineEpoch() noexcept {
    // Function-local initialization is thread-safe. fetch_add keeps pipeline
    // construction independent across HID reconnects and future backend
    // bundles without introducing a product-global lock. Epoch zero remains
    // reserved for an uninitialized event.
    static std::atomic<std::uint64_t> nextEpoch{1};
    for (;;) {
        const auto epoch = nextEpoch.fetch_add(1, std::memory_order_relaxed);
        if (epoch != 0) {
            return epoch;
        }
    }
}

bool backendEventEpochMatches(
    std::uint64_t expectedPipelineEpoch,
    const BackendEvent& event) noexcept {
    return expectedPipelineEpoch != 0 &&
        event.pipelineEpoch == expectedPipelineEpoch;
}

bool backendPresentationEventMatches(
    bool presentationEnabled,
    const EncodedStreamKey& activeStream,
    const EncodedStreamKey& eventStream) {
    return presentationEnabled &&
        activeStream.sessionId == eventStream.sessionId &&
        activeStream.streamId == eventStream.streamId &&
        activeStream.generation == eventStream.generation;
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
    const auto configuredBackend = _options.backend;
    _options.schedulingMode = _options.backend == RenderBackend::GstreamerD3d11
        ? SchedulingMode::BackendClock
        : SchedulingMode::CallerWaits;
    _options.audioDelayMs = std::min<std::uint32_t>(_options.audioDelayMs, 1000);
    _muted.store(options.startMuted);
    _backendEndSessionRequested.store(false);
    _overlayMode.store(options.overlayMode);
    _maxVideoPresentFps.store(_options.maxVideoPresentFps);
    _audioDelayMs.store(_options.audioDelayMs);
    _lastPresentedSourceTimestampUs.store(0, std::memory_order_relaxed);
    _handoffEpochFence.store(0, std::memory_order_release);
    _sessionSerialFence.store(0, std::memory_order_release);
    _backendDiagnostics = {};
    _backendDiagnostics.configuredBackend = configuredBackend;
    _backendDiagnostics.effectiveBackend = _options.backend;
    _backendDiagnostics.schedulingMode = _options.schedulingMode;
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
    if (_options.backend != RenderBackend::GstreamerD3d11) {
        hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
        if (failed(hr, _log, "MFStartup")) {
            if (_comInitialized) {
                CoUninitialize();
                _comInitialized = false;
            }
            return false;
        }
        _mfStarted = true;
    }

    std::ostringstream initLog;
    initLog << "renderer init: configuredBackend=" << renderBackendName(configuredBackend)
            << " effectiveBackend=" << renderBackendName(_options.backend)
            << " schedulingMode=" << schedulingModeName(_options.schedulingMode)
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
            << " gstPlayoutDelayMs=" << _options.gstreamerPlayoutDelayMs
            << " muted=" << (_muted.load() ? "true" : "false");
    logLine(initLog.str());
    _running.store(true);
    // The GStreamer sink is a GstVideoOverlay and must receive the existing
    // HID child HWND before its pipeline reaches PLAYING.  Force eager window
    // creation for that backend even when the product's MF path normally
    // defers the window until the first stream.
    const bool needsEagerVideoWindow =
        _options.enableVideo &&
        (!_options.lazyVideoWindow || _options.backend == RenderBackend::GstreamerD3d11);
    if (needsEagerVideoWindow) {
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
    if (_options.backend == RenderBackend::GstreamerD3d11) {
        _gstreamer = std::make_unique<gstreamer::GStreamerAvBackend>();
        gstreamer::AvBackendOptions gstOptions;
        gstOptions.enableVideo = _options.enableVideo;
        gstOptions.enableAudio = _options.enableAudio;
        gstOptions.startMuted = _options.startMuted;
        gstOptions.videoWindow = _video != nullptr ? _video->videoWindowHandle() : nullptr;
        gstOptions.maxVideoPresentFps = _maxVideoPresentFps.load();
        gstOptions.decodedVideoQueueDepth = _options.decodedVideoQueueDepth;
        gstOptions.audioDelayMs = _audioDelayMs.load();
        gstOptions.playoutDelayMs = _options.gstreamerPlayoutDelayMs;
        gstOptions.videoCodec = _options.videoCodec;
        gstOptions.mediaDiagnostics = _options.mediaDiagnostics;
        const auto pipelineEpoch = allocateRenderPipelineEpoch();
        gstOptions.pipelineEpoch = pipelineEpoch;
        gstOptions.log = _log;
        // Gst callbacks are dispatched away from the streaming threads by
        // GStreamerAvBackend.  Convert a fatal pipeline event into the
        // existing product-session request consumed by EmbeddedAxentSource;
        // keep any diagnostic observer supplied by the caller as a fan-out.
        const auto backendObserver = _options.backendEventCallback;
        gstOptions.eventCallback = [this, backendObserver, pipelineEpoch](BackendEvent event) {
            // stop() joins the backend event dispatcher, but a callback that
            // was queued by an old pipeline may still race a session rebuild
            // before that join begins. Never let it affect the replacement
            // HWND or fatal-session latch, even if the device reused the
            // complete stream key.
            if (!backendEventEpochMatches(pipelineEpoch, event)) {
                return;
            }
            // Pipeline epoch fences a rebuilt backend; the monotonic handoff
            // fence additionally rejects callbacks queued by a previous
            // AirPlay→HID boundary while the same Gst bundle remains alive.
            const auto currentHandoff =
                _handoffEpochFence.load(std::memory_order_acquire);
            const auto currentSession =
                _sessionSerialFence.load(std::memory_order_acquire);
            // The backend publishes the exact active fence at every session
            // or handoff boundary.  An event from any other non-zero fence
            // is stale (including a future event that raced the boundary),
            // so it must not be allowed to advance the host fence itself.
            if ((event.handoffEpoch != 0 && event.handoffEpoch != currentHandoff) ||
                (event.sessionSerial != 0 && event.sessionSerial != currentSession)) {
                return;
            }
            if (event.kind == BackendEventKind::Error) {
                _backendEndSessionRequested.store(true);
            } else if (event.kind == BackendEventKind::Presented && _video != nullptr) {
                // Keep the existing HID HWND/UI lifecycle backend-neutral.
                // The Gst sink callback is never allowed to call Win32 UI
                // code directly; notifyBackendPresented() only updates
                // atomics and posts the existing window-thread messages.
                if (_video->notifyBackendPresented(event.streamKey, event.observedAt)) {
                    // Store the source/device cursor only after the video
                    // renderer accepted the complete stream key. A delayed
                    // Presented from an old generation must not contaminate
                    // the replacement session's playout A/V diagnostic.
                    _lastPresentedSourceTimestampUs.store(
                        event.cursor, std::memory_order_relaxed);
                }
            }
            if (backendObserver) {
                backendObserver(std::move(event));
            }
        };
        // GStreamer starts its first session/handoff fence at 1.  Install
        // that bootstrap fence before start() launches the backend event
        // thread, so an early READY/PLAYING/present event cannot be mistaken
        // for a stale event merely because stats() has not returned yet.
        _sessionSerialFence.store(1, std::memory_order_release);
        _handoffEpochFence.store(1, std::memory_order_release);
        std::string gstFailure;
        if (_gstreamer->start(gstOptions, gstFailure)) {
            _backendDiagnostics.effectiveBackend = RenderBackend::GstreamerD3d11;
            const auto fence = _gstreamer->stats();
            _sessionSerialFence.store(fence.sessionSerial, std::memory_order_release);
            _handoffEpochFence.store(fence.handoffEpoch, std::memory_order_release);
            logLine("HID GStreamer A/V backend started");
            logLine(
                "HID renderer activated: configured=" +
                std::string(renderBackendName(configuredBackend)) +
                " effective=" +
                std::string(renderBackendName(_backendDiagnostics.effectiveBackend)));
            return true;
        }

        _backendDiagnostics.fallbackReason = gstFailure.empty()
            ? "gstreamer-start-failed"
            : gstFailure;
        // MF is an H.264-only compatibility backend.  Never silently feed an
        // explicitly selected H.265 stream into it after the eager Gst branch
        // failed to initialize; the caller must end this session and retry
        // according to the product's H.265 startup policy.
        if (_options.videoCodec == "h265" || _options.videoCodec == "hevc") {
            _backendDiagnostics.fallbackReason += ":mf-unsupported-for-h265";
            logLine(
                "HID renderer startup failed: configured=gstreamer-d3d11 "
                "effective=none reason=" + _backendDiagnostics.fallbackReason);
            _gstreamer->stop();
            _gstreamer.reset();
            stop();
            return false;
        }
        ++_backendDiagnostics.fallbackCount;
        ++_backendDiagnostics.fallbackEpoch;
        logLine(
            "HID renderer fallback: configured=" +
            std::string(renderBackendName(configuredBackend)) +
            " effective=mf-d3d11 reason=" +
            _backendDiagnostics.fallbackReason);
        _gstreamer->stop();
        _gstreamer.reset();
        if (_video != nullptr) {
            _video->stop();
            _video.reset();
        }
        _options.backend = RenderBackend::MfD3d11;
        _options.schedulingMode = SchedulingMode::CallerWaits;
        _backendDiagnostics.effectiveBackend = RenderBackend::MfD3d11;
        if (!_mfStarted) {
            hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
            if (failed(hr, _log, "MFStartup(fallback)")) {
                stop();
                return false;
            }
            _mfStarted = true;
        }
        // If an opt-in Gst start had to create an eager HWND for the overlay,
        // recreate it on the immediate MF fallback as well.  This avoids a
        // window-lifecycle gap during startup while retaining MF's normal
        // lazy behavior when MF was configured directly.
        if (_options.enableVideo &&
            (!_options.lazyVideoWindow || needsEagerVideoWindow)) {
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
    logLine(
        "HID renderer activated: configured=" +
        std::string(renderBackendName(configuredBackend)) +
        " effective=" +
        std::string(renderBackendName(_backendDiagnostics.effectiveBackend)));
    return true;
}

void MediaRenderHost::stop() {
    // Stop both split Gst branches before tearing down the HWND. The video
    // branch's GstVideoOverlay may still hold the native handle while its
    // feeder transitions the pipeline to NULL.
    if (_gstreamer != nullptr) {
        _gstreamer->stop();
        _gstreamer.reset();
    }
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
    _backendEndSessionRequested.store(false);
    _handoffEpochFence.store(0, std::memory_order_release);
    _sessionSerialFence.store(0, std::memory_order_release);
}

bool MediaRenderHost::running() const {
    if (_options.backend == RenderBackend::None) {
        return false;
    }
    if (_gstreamer != nullptr && !_gstreamer->running()) {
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
    if (_gstreamer != nullptr) {
        _gstreamer->setMuted(muted);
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

bool MediaRenderHost::consumeBackendFatalRequested() {
    return _backendEndSessionRequested.exchange(false);
}

bool MediaRenderHost::consumeEndSessionRequested() {
    return _video != nullptr && _video->consumeEndSessionRequested();
}

bool MediaRenderHost::consumeOpenStreamsRequested() {
    if (_video == nullptr) {
        return false;
    }
    return _video->consumeOpenStreamsRequested();
}

#ifdef NEARCAST_MEDIA_CORE_TESTING
void MediaRenderHost::requestBackendFatalForTest() {
    _backendEndSessionRequested.store(true);
}
#endif

bool MediaRenderHost::ensureRendererRunning() {
    if (!_running.load() || !_options.enableVideo || _options.backend == RenderBackend::None) {
        return _running.load();
    }
    if (_gstreamer != nullptr && !_gstreamer->running()) {
        // A fatal Gst pipeline ends the session.  Do not recreate the
        // UI-only video renderer as if it were an MF decoder; NearCast will
        // apply its normal close/reconnect policy at the session boundary.
        return false;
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
        if (_gstreamer != nullptr) {
            // GstVideoOverlay owns a live reference to the existing HID
            // child HWND. Keep it valid across product session boundaries;
            // MediaRenderHost::stop() first stops the pipeline and then lets
            // NearcastVideoRenderer::stop() destroy the window.
            _video->hideWindow();
        } else {
            _video->closeWindow();
        }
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
    if (_gstreamer != nullptr) {
        _gstreamer->setMaxVideoPresentFps(fps);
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
    if (_gstreamer != nullptr) {
        _gstreamer->setAudioDelayMs(clamped);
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
    if (_gstreamer != nullptr) {
        return _gstreamer->audioPlaybackClockStats();
    }
    if (_audio != nullptr) {
        return _audio->audioPlaybackClockStats();
    }
    return {};
}

VideoDecoderRecoveryResult MediaRenderHost::recoverVideoDecoder(
    std::string_view reason,
    const EncodedStreamKey& expectedStream) {
    // GStreamer owns decoding and its independent branch feeder threads. The
    // Nearcast/MF renderer object is retained only for the shared HID HWND
    // and overlay, so forwarding a MediaCore recovery request to it would
    // accidentally reset an inactive MF decoder.  A fatal Gst condition is
    // handled as a session boundary by NearCast; no in-place MF recovery is
    // attempted here.
    if (_gstreamer != nullptr || _options.backend == RenderBackend::GstreamerD3d11) {
        return VideoDecoderRecoveryResult::NotInitialized;
    }
    if (_video == nullptr) {
        return VideoDecoderRecoveryResult::NotInitialized;
    }
    return _video->recoverDecoder(reason, expectedStream);
}

VideoRenderPipelineStats MediaRenderHost::videoPipelineStats() const {
    if (_gstreamer != nullptr) {
        const auto gstStats = _gstreamer->stats();
        // Presented events are fenced and recorded by the backend-neutral
        // HID window renderer so both MF and Gst use the same 60-second
        // cadence window.  Preserve those interval percentiles while taking
        // decoded-queue/drop counters from the actual Gst pipeline.
        VideoRenderPipelineStats result = _video != nullptr
            ? _video->pipelineStats()
            : VideoRenderPipelineStats{};
        result.decodedQueueCapacity = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(gstStats.decodedQueueCapacity, 0xFFFFFFFFULL));
        result.decodedQueueDepth = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(gstStats.decodedQueueDepth, 0xFFFFFFFFULL));
        result.decodedFramesDropped = gstStats.dropped;
        result.presentBusyDrops = gstStats.presentBusyDrops;
        return result;
    }
    if (_video == nullptr) {
        return {};
    }
    return _video->pipelineStats();
}

void MediaRenderHost::resetAudioPipeline(std::uint32_t streamId, std::string_view reason) {
    if (_gstreamer != nullptr) {
        _gstreamer->resetAudioPipeline(streamId, reason);
        return;
    }
    if (_audio != nullptr) {
        _audio->resetPipeline(streamId, reason);
    }
}

bool MediaRenderHost::audioRecoveryPending() const {
    if (_gstreamer != nullptr) {
        return _gstreamer->audioRecoveryPending();
    }
    return false;
}

bool MediaRenderHost::audioCatchUpRequested() const {
    if (_gstreamer != nullptr) {
        return _gstreamer->audioCatchUpRequested();
    }
    return false;
}

void MediaRenderHost::beginBoundary(
    std::uint64_t boundaryEpoch,
    std::string_view reason,
    std::uint64_t cursorUs) {
    if (_gstreamer != nullptr) {
        _gstreamer->beginBoundary(boundaryEpoch, reason, cursorUs);
        // beginBoundary advances both backend fences synchronously before it
        // queues either branch reset. Publish them before an old event that
        // was already in the dispatcher can be observed by the host.
        const auto fence = _gstreamer->stats();
        _sessionSerialFence.store(fence.sessionSerial, std::memory_order_release);
        _handoffEpochFence.store(fence.handoffEpoch, std::memory_order_release);
    }
}

void MediaRenderHost::resetVideoBranch(std::uint64_t boundaryEpoch) {
    if (_gstreamer != nullptr) {
        _gstreamer->resetVideoBranch(boundaryEpoch);
    }
}

void MediaRenderHost::resetAudioBranch(std::uint64_t boundaryEpoch) {
    if (_gstreamer != nullptr) {
        _gstreamer->resetAudioBranch(boundaryEpoch);
    }
}

void MediaRenderHost::completeBoundary(std::uint64_t boundaryEpoch) {
    if (_gstreamer != nullptr) {
        _gstreamer->completeBoundary(boundaryEpoch);
    }
}

bool MediaRenderHost::supportsAsyncVideoPresentation() const {
    if (_options.schedulingMode == SchedulingMode::BackendClock) {
        return true;
    }
    // The current Windows hardware MFT/D3D11 path is fastest and most stable
    // when each decoded surface is presented in the decoder callback.  The
    // experimental cross-thread surface queue regressed 30fps input to
    // 5-15fps on real HID hardware, so MediaCore must retain its original PTS
    // wait and synchronous delivery contract until a driver-safe pipeline is
    // available.
    return false;
}

SchedulingMode MediaRenderHost::schedulingMode() const {
    return _options.schedulingMode;
}

MediaRenderBackendDiagnostics MediaRenderHost::backendDiagnostics() const {
    auto result = _backendDiagnostics;
    result.schedulingMode = _options.schedulingMode;
    if (_gstreamer != nullptr) {
        const auto gstStats = _gstreamer->stats();
        // This is a status/Control-Plane read path, never a GStreamer
        // streaming callback.  Copy the already-sampled backend snapshot to
        // the existing HID overlay so it can expose the complete video
        // funnel without querying Gst or taking a decoder/present hot-path
        // lock itself.
        if (_video != nullptr) {
            _video->updateBackendVideoStats(gstStats);
        }
        result.pipelineState = gstStats.pipelineState;
        result.videoPipelineState = gstStats.videoPipelineState;
        result.videoCodec = gstStats.videoCodec;
        result.audioPipelineState = gstStats.audioPipelineState;
        result.pipelineEpoch = gstStats.pipelineEpoch;
        result.sessionSerial = gstStats.sessionSerial;
        result.handoffEpoch = gstStats.handoffEpoch;
        result.gstreamerPlayoutDelayMs = gstStats.playoutDelayMs;
        result.caps = gstStats.caps;
        result.memoryType = gstStats.memoryType;
        result.gpuAdapter = gstStats.gpuAdapter;
        result.gpuAdapterLuid = gstStats.gpuAdapterLuid;
        result.gpuMemoryBudgetBytes = gstStats.gpuMemoryBudgetBytes;
        result.gpuMemoryUsageBytes = gstStats.gpuMemoryUsageBytes;
        result.deviceRemovedReason = gstStats.deviceRemovedReason;
        result.gstreamerVersion = gstStats.gstreamerVersion;
        result.appsrcBackpressure = gstStats.appsrcBackpressure;
        result.submitted = gstStats.submitted;
        result.decoded = gstStats.decoded;
        result.presented = gstStats.presented;
        result.dropped = gstStats.dropped;
        result.videoInput = gstStats.videoInput;
        result.videoSubmitted = gstStats.videoSubmitted;
        result.videoDecoded = gstStats.videoDecoded;
        result.videoSink = gstStats.videoSink;
        result.videoCorrelatedPresented = gstStats.videoCorrelatedPresented;
        result.videoPresented = gstStats.videoPresented;
        result.videoSinkRendered = gstStats.videoSinkRendered;
        result.videoSinkDropped = gstStats.videoSinkDropped;
        result.videoCorrelationDropped = gstStats.videoCorrelationDropped;
        result.videoInputKeyframes = gstStats.videoInputKeyframes;
        result.videoSubmittedKeyframes = gstStats.videoSubmittedKeyframes;
        result.videoDecodedKeyframes = gstStats.videoDecodedKeyframes;
        result.videoSinkKeyframes = gstStats.videoSinkKeyframes;
        result.videoPresentedKeyframes = gstStats.videoPresentedKeyframes;
        result.videoTimestampClamps = gstStats.videoTimestampClamps;
        result.videoUnsafeDiscontinuities = gstStats.videoUnsafeDiscontinuities;
        result.inputFps = gstStats.inputFps;
        result.submitFps = gstStats.submitFps;
        result.decodeFps = gstStats.decodeFps;
        result.sinkFps = gstStats.sinkFps;
        result.correlatedPresentFps = gstStats.correlatedPresentFps;
        result.presentFps = gstStats.presentFps;
        result.videoRatesValid = gstStats.videoRatesValid;
        result.qos = gstStats.qos;
        result.queuedBuffers = gstStats.queuedBuffers;
        result.queuedBytes = gstStats.queuedBytes;
        result.videoAppsrcLevelBuffers = gstStats.videoAppsrcLevelBuffers;
        result.videoAppsrcLevelBytes = gstStats.videoAppsrcLevelBytes;
        result.audioAppsrcLevelBuffers = gstStats.audioAppsrcLevelBuffers;
        result.audioAppsrcLevelBytes = gstStats.audioAppsrcLevelBytes;
        result.audioAppsrcQueueMs = gstStats.audioAppsrcQueueMs;
        result.audioInput = gstStats.audioInput;
        result.audioSubmitted = gstStats.audioSubmitted;
        result.audioDecoded = gstStats.audioDecoded;
        result.audioSink = gstStats.audioSink;
        result.audioInputFps = gstStats.audioInputFps;
        result.audioSubmitFps = gstStats.audioSubmitFps;
        result.audioDecodeFps = gstStats.audioDecodeFps;
        result.audioSinkFps = gstStats.audioSinkFps;
        result.audioRatesValid = gstStats.audioRatesValid;
        result.audioBackpressure = gstStats.audioBackpressure;
        result.audioQueueLevelBuffers = gstStats.audioQueueLevelBuffers;
        result.audioQueueLevelBytes = gstStats.audioQueueLevelBytes;
        result.audioQueueLevelTimeNs = gstStats.audioQueueLevelTimeNs;
        result.audioGstQueueMs = gstStats.audioGstQueueMs;
        result.audioSinkRendered = gstStats.audioSinkRendered;
        result.audioSinkDropped = gstStats.audioSinkDropped;
        result.audioSinkStatsValid = gstStats.audioSinkStatsValid;
        result.audioPtsMonotonicClamps = gstStats.audioPtsMonotonicClamps;
        result.audioRecoveryAction = gstStats.audioRecoveryAction;
        result.audioSegmentId = gstStats.audioSegmentId;
        result.audioSegmentFirstCursorUs = gstStats.audioSegmentFirstCursorUs;
        result.audioSegmentFirstSamples = gstStats.audioSegmentFirstSamples;
        result.audioSinkBufferTimeUs = gstStats.audioSinkBufferTimeUs;
        result.audioSinkLatencyTimeUs = gstStats.audioSinkLatencyTimeUs;
        result.audioDeviceTimestampJumps = gstStats.audioDeviceTimestampJumps;
        result.audioTimelineReanchors = gstStats.audioTimelineReanchors;
        result.audioDevicePhaseErrorNs = gstStats.audioDevicePhaseErrorNs;
        result.audioClockState = gstStats.audioClockState;
        result.audioGapReason = gstStats.audioGapReason;
        result.audioPhaseErrorMs = gstStats.audioPhaseErrorMs;
        result.audioSourcePhaseDebtMs = gstStats.audioSourcePhaseDebtMs;
        result.audioPlayoutQueueMs = gstStats.audioPlayoutQueueMs;
        result.audioSinkStallMs = gstStats.audioSinkStallMs;
        result.audioRateEstimatePpm = gstStats.audioRateEstimatePpm;
        result.audioRateCorrectionPpm = gstStats.audioRateCorrectionPpm;
        result.audioRephaseCount = gstStats.audioRephaseCount;
        result.audioCatchupCount = gstStats.audioCatchupCount;
        result.audioCatchupDroppedAu = gstStats.audioCatchupDroppedAu;
        result.audioLastPacketAgeMs = gstStats.audioLastPacketAgeMs;
        result.audioFeederQueueMs = gstStats.audioFeederQueueMs;
        result.lastAudioPtsNs = gstStats.lastAudioPtsNs;
        result.lastAudioSinkPtsNs = gstStats.lastAudioSinkPtsNs;
        result.pendingTimestampDepth = gstStats.pendingTimestampDepth;
        result.presentReadyDepth = gstStats.presentReadyDepth;
        result.lastVideoSourceTimestampUs = gstStats.lastVideoSourceTimestampUs;
        result.lastVideoPtsNs = gstStats.lastVideoPtsNs;
        result.lastVideoDurationNs = gstStats.lastVideoDurationNs;
        result.lastSinkPtsNs = gstStats.lastSinkPtsNs;
        result.lastPresentedPtsNs = gstStats.lastPresentedPtsNs;
        result.lastPresentedSourceTimestampUs =
            _lastPresentedSourceTimestampUs.load(std::memory_order_relaxed);
        result.pipelineRunningTimeNs = gstStats.pipelineRunningTimeNs;
        result.videoPtsAheadNs = gstStats.videoPtsAheadNs;
        result.sinkPtsAheadNs = gstStats.sinkPtsAheadNs;
        result.sourceToSubmitMs = gstStats.sourceToSubmitMs;
        result.submitToDecodeMs = gstStats.submitToDecodeMs;
        result.decodeToPresentMs = gstStats.decodeToPresentMs;
    }
    return result;
}

void MediaRenderHost::onStreamOpened(const MediaStreamInfo& info) {
    // Do not override an explicit unmuted startup choice.  startMuted is also
    // updated by setMuted(), so a later stream generation preserves the
    // current product mute state rather than silently re-muting audio.
    if (_options.muteOnStreamOpen && _options.startMuted && _options.enableAudio) {
        setMuted(true);
    }
    if (info.kind == MediaKind::Video && _video != nullptr) {
        _lastPresentedSourceTimestampUs.store(0, std::memory_order_relaxed);
        // Install the complete-key presentation fence before the Gst open
        // command can produce a callback. This also prevents a delayed event
        // from the previous generation racing the atomic reset below.
        _video->onStreamOpened(info);
    } else if (info.kind == MediaKind::Audio && _audio != nullptr) {
        _audio->onStreamOpened(info);
    }
    if (_gstreamer != nullptr) {
        _gstreamer->openStream(info);
        // Opening the first stream of a new product session advances the Gst
        // session serial.  Publish it immediately so a delayed callback from
        // the previous stream cannot pass the host fence before the first
        // replacement AU arrives.
        const auto fence = _gstreamer->stats();
        _sessionSerialFence.store(fence.sessionSerial, std::memory_order_release);
        _handoffEpochFence.store(fence.handoffEpoch, std::memory_order_release);
    }
}

SubmitResult MediaRenderHost::onStreamChunk(
    MediaKind kind,
    const StreamPayload& stream,
    std::optional<std::chrono::steady_clock::time_point> targetPresentationTime) {
    if (!_running.load() || _options.backend == RenderBackend::None) {
        return SubmitResult::Stopped;
    }
    if (_gstreamer != nullptr) {
        return _gstreamer->submit(kind, stream);
    }
    if (kind == MediaKind::Video && _video != nullptr) {
        return _video->onStreamChunk(stream, targetPresentationTime)
            ? SubmitResult::Submitted
            : SubmitResult::Rejected;
    } else if (kind == MediaKind::Audio && _audio != nullptr) {
        _audio->onStreamChunk(stream);
    }
    // Disabled and lazily-created branches preserve the current MF behavior:
    // accepting the product input without treating it as a decoder failure.
    return SubmitResult::Submitted;
}

SubmitResult MediaRenderHost::submitStreamChunk(
    MediaKind kind,
    const StreamPayload& stream,
    std::optional<std::chrono::steady_clock::time_point> targetPresentationTime) {
    return onStreamChunk(kind, stream, targetPresentationTime);
}

bool MediaRenderHost::onStreamChunkAccepted(
    MediaKind kind,
    const StreamPayload& stream,
    std::optional<std::chrono::steady_clock::time_point> targetPresentationTime) {
    switch (onStreamChunk(kind, stream, targetPresentationTime)) {
    case SubmitResult::Submitted:
    case SubmitResult::WouldBlock:
    case SubmitResult::Stopped:
    case SubmitResult::Stale:
        return true;
    case SubmitResult::Rejected:
        return false;
    }
    return false;
}

void MediaRenderHost::onStreamClosed(MediaKind kind, const EncodedStreamKey& streamKey) {
    if (_gstreamer != nullptr) {
        _gstreamer->closeStream(kind, streamKey);
        const auto fence = _gstreamer->stats();
        _sessionSerialFence.store(fence.sessionSerial, std::memory_order_release);
        _handoffEpochFence.store(fence.handoffEpoch, std::memory_order_release);
    }
    if (kind == MediaKind::Video && _video != nullptr) {
        _video->onStreamClosed(kind, streamKey);
    } else if (kind == MediaKind::Audio && _audio != nullptr) {
        _audio->onStreamClosed(kind, streamKey);
    }
}

void MediaRenderHost::onStreamClosed(MediaKind kind, std::uint32_t streamId) {
    if (_gstreamer != nullptr) {
        _gstreamer->closeStream(kind, streamId);
        const auto fence = _gstreamer->stats();
        _sessionSerialFence.store(fence.sessionSerial, std::memory_order_release);
        _handoffEpochFence.store(fence.handoffEpoch, std::memory_order_release);
    }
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
