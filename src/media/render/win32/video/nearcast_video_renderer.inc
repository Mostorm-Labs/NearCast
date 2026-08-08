class NearcastVideoRenderer {
public:
    explicit NearcastVideoRenderer(LogFn log)
        : _log(std::move(log)), _presenter(_log), _decoder(_log) {}

    ~NearcastVideoRenderer() {
        stop();
    }

    bool start(RenderBackend backend,
               H264FeedMode feedMode,
               bool overlayEnabled,
               OverlayMode overlayMode,
               bool showStatsOverlay,
               bool showIdleStatusScreen,
               bool startFullscreen,
               bool deferShowUntilFirstPresent,
               bool allowSurfaceDoubleClickFullscreen,
               bool traceMediaFrames,
               bool mediaDiagnostics,
               std::uint32_t decodedQueueDepth,
               std::uint32_t maxPresentFps,
               std::function<bool()> toggleMuted,
               std::function<bool()> isMuted,
               std::function<void(OverlayMode)> onOverlayModeChanged) {
        if (_thread.joinable()) {
            _thread.join();
        }
        {
            std::lock_guard<std::mutex> lock(_streamMutex);
            _assembler.reset();
            _decoder.reset();
            _backendOverlayStats = {};
            std::lock_guard<std::mutex> presenterLock(_presenterMutex);
            _presenter.reset();
        }
        _backend = backend;
        _feedMode = feedMode;
        _overlayEnabled = overlayEnabled;
        _showStatsOverlay = showStatsOverlay;
        _showIdleStatusScreen = showIdleStatusScreen;
        _startFullscreen = startFullscreen;
        // Both native MF and GstVideoOverlay render into the same existing
        // child HWND.  Keep the product's first-frame visibility policy
        // backend-neutral; the GStreamer backend reports its first present
        // through MediaRenderHost::notifyBackendPresented().
        _deferShowUntilFirstPresent = deferShowUntilFirstPresent;
        _allowSurfaceDoubleClickFullscreen = allowSurfaceDoubleClickFullscreen;
        _traceMediaFrames = traceMediaFrames;
        _mediaDiagnostics = mediaDiagnostics;
        _decodedQueueCapacity = std::clamp<std::uint32_t>(decodedQueueDepth, 1, 8);
        _maxPresentFps.store(maxPresentFps);
        resetPresentLimiter();
        _presenter.setMediaDiagnostics(mediaDiagnostics);
        _decoder.setMediaDiagnostics(mediaDiagnostics);
        _decoder.setTraceMediaFrames(traceMediaFrames);
        _overlayMode.store(overlayMode);
        _toggleMuted = std::move(toggleMuted);
        _isMuted = std::move(isMuted);
        _onOverlayModeChanged = std::move(onOverlayModeChanged);
        _muted.store(_isMuted ? _isMuted() : false);
        _windowShown.store(false);
        _backendPresentationEnabled.store(false);
        _endSessionRequested.store(false);
        _stopCastingRequested.store(false);
        _openStreamsRequested.store(false);
        _hotCornerClickTimes.clear();
        _statsHotCornerClickTimes.clear();
        _statsVisible.store(overlayMode == OverlayMode::Debug);
        _lastSurfaceClick = {};
        _hasLastSurfaceClick = false;
        _surfaceMouseDown = false;
        _surfaceMouseMoved = false;
        resetOverlayStatsForStart();
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _mainHwnd = nullptr;
            _videoHwnd = nullptr;
            _windowReady = false;
        }
        _running.store(true);
        _thread = std::thread([this]() { windowThread(); });
        std::unique_lock<std::mutex> lock(_mutex);
        _readyCv.wait(lock, [this]() { return _windowReady || !_running.load(); });
        if (!_windowReady) {
            logLine(_log, "renderer init failed: video window was not created");
            return false;
        }
        bool presenterReady = true;
        if (_backend == RenderBackend::MfD3d11) {
            std::lock_guard<std::mutex> presenterLock(_presenterMutex);
            presenterReady = _presenter.initialize(_videoHwnd);
        }
        if (!presenterReady) {
            logLine(_log, "renderer init failed: D3D11 video presenter unavailable");
            return false;
        }
        resetDecoder("renderer-window-start");
        startPresentationWorker();
        return true;
    }

    void setMuted(bool muted) {
        _muted.store(muted);
        HWND hwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            hwnd = _mainHwnd;
        }
        if (hwnd != nullptr) {
            PostMessageW(hwnd, kUpdateMutedMessage, muted ? 1 : 0, 0);
        }
    }

    bool consumeStopCastingRequested() {
        return _stopCastingRequested.exchange(false);
    }

    bool consumeEndSessionRequested() {
        return _endSessionRequested.exchange(false);
    }

    bool consumeOpenStreamsRequested() {
        return _openStreamsRequested.exchange(false);
    }

    // GStreamer owns its sink/present thread, so it cannot touch the Win32
    // window directly.  This method is intentionally limited to atomics and
    // message posting; MediaRenderHost calls it from the backend event
    // observer after a Presented event has crossed the private Gst event
    // queue.
    bool notifyBackendPresented(
        const EncodedStreamKey& presentedStream,
        std::chrono::steady_clock::time_point presentedAt =
            std::chrono::steady_clock::now()) {
        std::lock_guard<std::mutex> streamLock(_streamMutex);
        if (!_running.load() ||
            !backendPresentationEventMatches(
                _backendPresentationEnabled.load(), _streamKey, presentedStream)) {
            return false;
        }
        if (presentedAt.time_since_epoch().count() == 0) {
            presentedAt = std::chrono::steady_clock::now();
        }
        {
            // Gst owns presentation, so there is no MF present call from
            // which to derive cadence.  Record the accepted Presented event
            // only after the complete stream-key fence above has passed.
            // This keeps the same bounded, monotonic interval window used by
            // the MF path and makes p50/p95/p99 meaningful for Gst A/B runs.
            std::lock_guard<std::mutex> presentationLock(_presentationMutex);
            recordPresentIntervalLocked(presentedAt);
        }
        const auto presentedCount = _presentCount.fetch_add(1) + 1;
        _hasPresentedVideo.store(true);
        if (!_firstPresentLogged.exchange(true)) {
            logLine(_log, "first present (backend)");
        } else if (_traceMediaFrames && shouldLogFrameCount(presentedCount)) {
            logLine(_log, "presented video frames=" + std::to_string(presentedCount));
        }
        showWindowAfterFirstPresent();
        // The 1 Hz overlay timer/status worker samples this counter. Avoid
        // posting a Win32 update for every presented frame; diagnostics must
        // never turn a 30 fps presentation callback into a UI redraw path.
        return true;
    }

    // Called from the MediaCore/status path, never from a Gst streaming
    // callback.  The overlay consumes a copied snapshot so rate formatting
    // and Win32 message traffic cannot delay decode or present.
    void updateBackendVideoStats(
        const gstreamer::AvBackendStats& stats) {
        if (_backend != RenderBackend::GstreamerD3d11) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(_streamMutex);
            // A GStreamer rate window is intentionally populated on a
            // low-frequency status path.  Do not hide the entire funnel for
            // the first 500ms (or after a reset) just because the percentile
            // window has not collected two samples yet; that made input and
            // decode appear to be missing precisely while diagnosing startup
            // and recovery.  The individual FPS values remain zero until the
            // backend has enough samples, while the cumulative counters and
            // IDR path are available immediately.
            _backendOverlayStats.valid = stats.compiledIn;
            _backendOverlayStats.videoPipelineState = stats.videoPipelineState;
            _backendOverlayStats.audioPipelineState = stats.audioPipelineState;
            _backendOverlayStats.backendSessionSerial = stats.sessionSerial;
            _backendOverlayStats.backendHandoffEpoch = stats.handoffEpoch;
            _backendOverlayStats.playoutDelayMs = stats.playoutDelayMs;
            _backendOverlayStats.input = stats.videoInput;
            _backendOverlayStats.submitted = stats.videoSubmitted;
            _backendOverlayStats.decoded = stats.videoDecoded;
            _backendOverlayStats.sink = stats.videoSink;
            _backendOverlayStats.presented = stats.videoPresented;
            _backendOverlayStats.correlatedPresented =
                stats.videoCorrelatedPresented;
            // Correlation metadata can be evicted after a real buffer has
            // already reached the sink.  Keep it out of the rendered-frame
            // drop total so the overlay cannot report a false freeze/drop
            // storm.
            _backendOverlayStats.dropped = stats.videoSinkDropped;
            _backendOverlayStats.inputKeyframes = stats.videoInputKeyframes;
            _backendOverlayStats.submittedKeyframes = stats.videoSubmittedKeyframes;
            _backendOverlayStats.decodedKeyframes = stats.videoDecodedKeyframes;
            _backendOverlayStats.sinkKeyframes = stats.videoSinkKeyframes;
            _backendOverlayStats.presentedKeyframes = stats.videoPresentedKeyframes;
            _backendOverlayStats.timestampClamps = stats.videoTimestampClamps;
            _backendOverlayStats.unsafeDiscontinuities =
                stats.videoUnsafeDiscontinuities;
            _backendOverlayStats.inputFps = stats.inputFps;
            _backendOverlayStats.submitFps = stats.submitFps;
            _backendOverlayStats.decodeFps = stats.decodeFps;
            _backendOverlayStats.sinkFps = stats.sinkFps;
            _backendOverlayStats.presentFps = stats.presentFps;
            _backendOverlayStats.correlatedPresentFps =
                stats.correlatedPresentFps;
            _backendOverlayStats.audioInputFps = stats.audioInputFps;
            _backendOverlayStats.audioSubmitFps = stats.audioSubmitFps;
            _backendOverlayStats.audioDecodeFps = stats.audioDecodeFps;
            _backendOverlayStats.audioSinkFps = stats.audioSinkFps;
            _backendOverlayStats.audioInputSampleRate = stats.audioInputSampleRate;
            _backendOverlayStats.audioPcmSampleRate = stats.audioPcmSampleRate;
            _backendOverlayStats.audioPcmChannels = stats.audioPcmChannels;
            _backendOverlayStats.audioPcmFormat = stats.audioPcmFormat;
            _backendOverlayStats.audioAppsrcBuffers =
                stats.audioAppsrcLevelBuffers;
            _backendOverlayStats.audioDecodedQueueBuffers =
                stats.audioQueueLevelBuffers;
            _backendOverlayStats.audioDecodedQueueTimeMs =
                stats.audioQueueLevelTimeNs / 1000000ULL;
            _backendOverlayStats.audioBackpressure = stats.audioBackpressure;
            _backendOverlayStats.audioPtsMonotonicClamps =
                stats.audioPtsMonotonicClamps;
            _backendOverlayStats.audioRecoveryAction =
                stats.audioRecoveryAction;
            _backendOverlayStats.audioSegmentId = stats.audioSegmentId;
            _backendOverlayStats.audioSegmentFirstCursorUs =
                stats.audioSegmentFirstCursorUs;
            _backendOverlayStats.audioSegmentFirstSamples =
                stats.audioSegmentFirstSamples;
            _backendOverlayStats.audioInputGapMs =
                stats.audioInputLastGapUs / 1000.0;
            _backendOverlayStats.audioSubmitGapMs =
                stats.audioSubmitLastGapUs / 1000.0;
            _backendOverlayStats.audioDecodeGapMs =
                stats.audioDecodeLastGapUs / 1000.0;
            _backendOverlayStats.audioSinkGapMs =
                stats.audioSinkLastGapUs / 1000.0;
            _backendOverlayStats.audioInputMaxGapMs =
                stats.audioInputMaxGapUs / 1000.0;
            _backendOverlayStats.audioSinkMaxGapMs =
                stats.audioSinkMaxGapUs / 1000.0;
        }
        requestStatsOverlayUpdate();
    }

    void closeWindow() {
        HWND hwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            hwnd = _mainHwnd;
        }
        if (hwnd != nullptr) {
            PostMessageW(hwnd, kCloseWindowMessage, 0, 0);
        }
    }

    // GstVideoOverlay retains the child HWND for the lifetime of the shared
    // pipeline. Product session teardown must therefore hide, rather than
    // destroy, that window. A later stream generation reuses the same HWND
    // and the normal first-present/open path makes it visible again.
    void hideWindow() {
        _backendPresentationEnabled.store(false);
        _hasPresentedVideo.store(false);
        _firstPresentLogged.store(false);
        _windowShown.store(false);
        HWND hwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            hwnd = _mainHwnd;
        }
        if (hwnd != nullptr) {
            PostMessageW(hwnd, kHideWindowMessage, 0, 0);
        }
    }

    void raiseWindowOnce() {
        requestRaiseWindowOnce();
    }

    void setOverlayMode(OverlayMode mode) {
        _overlayMode.store(mode);
        HWND hwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            hwnd = _mainHwnd;
        }
        if (hwnd != nullptr) {
            PostMessageW(hwnd, kUpdateOverlayModeMessage, static_cast<WPARAM>(mode), 0);
        }
    }

    void setMaxPresentFps(std::uint32_t fps) {
        const auto previous = _maxPresentFps.exchange(fps);
        {
            std::lock_guard<std::mutex> lock(_streamMutex);
            resetPresentLimiter();
            _statsBaselineResetRequested.store(true);
        }
        if (previous != fps) {
            logLine(_log,
                    "renderer flow-control: max present fps changed from " +
                        std::to_string(previous) + " to " + std::to_string(fps));
        }
    }

    void setDecodedQueueCapacity(std::uint32_t depth) {
        std::lock_guard<std::mutex> lock(_presentationMutex);
        _decodedQueueCapacity = std::clamp<std::uint32_t>(depth, 1, 8);
        while (_presentationQueue.size() > _decodedQueueCapacity) {
            _presentationQueue.pop_front();
            ++_decodedFramesDropped;
        }
        _presentationCv.notify_all();
    }

    void stop() {
        _running.store(false);
        closeWindow();
        if (_thread.joinable()) {
            _thread.join();
        }
        stopPresentationWorker();
        {
            std::lock_guard<std::mutex> streamLock(_streamMutex);
            _streamKey = {};
            _backendOverlayStats = {};
        }
        std::lock_guard<std::mutex> lock(_mutex);
        _decoder.reset();
        _assembler.reset();
        {
            std::lock_guard<std::mutex> presenterLock(_presenterMutex);
            _presenter.reset();
        }
        _hasPresentedVideo.store(false);
        _backendPresentationEnabled.store(false);
        _windowShown.store(false);
        _stopCastingRequested.store(false);
        _endSessionRequested.store(false);
        _openStreamsRequested.store(false);
        _hotCornerClickTimes.clear();
        _statsHotCornerClickTimes.clear();
        _statsVisible.store(false);
        _hasLastSurfaceClick = false;
        _surfaceMouseDown = false;
        _surfaceMouseMoved = false;
        resetPresentLimiter();
        _mainHwnd = nullptr;
        _videoHwnd = nullptr;
        _windowReady = false;
    }

    bool running() const {
        return _running.load();
    }

    bool hasWindow() const {
        std::lock_guard<std::mutex> lock(_mutex);
        return _running.load() && _windowReady && _mainHwnd != nullptr && IsWindow(_mainHwnd);
    }

    void* videoWindowHandle() const {
        std::lock_guard<std::mutex> lock(_mutex);
        return _videoHwnd != nullptr && IsWindow(_videoHwnd)
            ? static_cast<void*>(_videoHwnd)
            : nullptr;
    }

    void resetDecoder(std::string_view reason) {
        std::lock_guard<std::mutex> lock(_streamMutex);
        _assembler.reset();
        _decoder.reset();
        _firstDecodedLogged = false;
        _waitingLogged = false;
        _retryRecoveryAuAfterFlush = false;
        _recoveryAuRebuildAttempted = false;
        logLine(_log, std::string("renderer video decoder reset reason=") + std::string(reason));
    }

    VideoDecoderRecoveryResult recoverDecoder(
        std::string_view reason,
        const EncodedStreamKey& expectedStream) {
        std::lock_guard<std::mutex> lock(_streamMutex);
        if (_streamKey.sessionId != expectedStream.sessionId ||
            _streamKey.streamId != expectedStream.streamId ||
            _streamKey.generation != expectedStream.generation) {
            return VideoDecoderRecoveryResult::NotInitialized;
        }
        clearPresentationQueue(true);
        _assembler.reset();
        _firstDecodedLogged = false;
        _waitingLogged = false;
        if (!_decoder.initialized()) {
            logLine(_log, std::string("renderer video decoder recovery deferred reason=") +
                std::string(reason));
            return VideoDecoderRecoveryResult::NotInitialized;
        }
        if (_decoder.flushForDiscontinuity()) {
            _retryRecoveryAuAfterFlush = true;
            _recoveryAuRebuildAttempted = false;
            logLine(_log, std::string("renderer video decoder flushed reason=") +
                std::string(reason));
            return VideoDecoderRecoveryResult::Flushed;
        }
        _decoder.reset();
        _retryRecoveryAuAfterFlush = false;
        _recoveryAuRebuildAttempted = true;
        logLine(_log, std::string("renderer video decoder recreated fallback reason=") +
            std::string(reason));
        return VideoDecoderRecoveryResult::RecreatedFallback;
    }

    VideoRenderPipelineStats pipelineStats() const {
        std::lock_guard<std::mutex> streamLock(_streamMutex);
        VideoRenderPipelineStats stats;
        {
            std::lock_guard<std::mutex> lock(_presentationMutex);
            stats.decodedQueueDepth = static_cast<std::uint32_t>(_presentationQueue.size());
            stats.decodedQueueCapacity = _decodedQueueCapacity;
            stats.decodedFramesDropped = _decodedFramesDropped;
            stats.presentBusyDrops = _presentBusyDrops;
            stats.decode = percentilesFromSamples(_decodeTimingSamples);
            stats.present = percentilesFromSamples(_presentTimingSamples);
            stats.presentInterval = percentilesFromSamples(_presentIntervalSamples);
        }
        stats.codecApiLowLatencyEnabled = _decoder.codecLowLatencyEnabled();
        stats.mfLowLatencyEnabled = _decoder.mfLowLatencyEnabled();
        return stats;
    }

    void setStatusText(std::string text) {
        HWND hwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _statusText = std::move(text);
            hwnd = _videoHwnd;
        }
        if (hwnd != nullptr) {
            if (_backend == RenderBackend::SelfTest || !_hasPresentedVideo.load()) {
                InvalidateRect(hwnd, nullptr, TRUE);
            }
        }
    }

    void setStatsOverlayExtraText(std::string text) {
        {
            std::lock_guard<std::mutex> lock(_statsTextMutex);
            _statsOverlayExtraText = std::move(text);
        }
        requestStatsOverlayUpdate();
    }

    void onStreamOpened(const MediaStreamInfo& info) {
        if (info.kind != MediaKind::Video) {
            return;
        }
        std::lock_guard<std::mutex> lock(_streamMutex);
        clearPresentationQueue(true);
        ++_presentationGeneration;
        _streamKey = info.key;
        _backendPresentationEnabled.store(true);
        _streamId = info.key.streamId;
        _width = info.width;
        _height = info.height;
        _assembler.reset();
        _decoder.reset();
        _firstChunkLogged = false;
        _firstDecodedLogged = false;
        _firstPresentLogged.store(false);
        _waitingLogged = false;
        _retryRecoveryAuAfterFlush = false;
        _recoveryAuRebuildAttempted = false;
        _lastLoggedSpsWidth = 0;
        _lastLoggedSpsHeight = 0;
        _lastLoggedSpsCodedWidth = 0;
        _lastLoggedSpsCodedHeight = 0;
        _videoChunkCount = 0;
        _accessUnitCount = 0;
        _decodedSampleCount = 0;
        _presentCount.store(0);
        _presentSkippedCount = 0;
        _backendOverlayStats = {};
        _keyframeCursors.clear();
        resetPresentLimiter();
        resetKeyframeStatsLocked();
        resetVideoPipelineDebugLocked();
        _statsBaselineResetRequested.store(true);
        _hasPresentedVideo.store(false);
        std::ostringstream out;
        out << "renderer init: video stream opened streamId=" << toHexU32(info.key.streamId)
            << " codec=" << info.codec << " size=" << _width << "x" << _height
            << " sourceFrameRate=" << info.frameRate
            << " h264FeedMode=" << h264FeedModeName(_feedMode);
        logLine(_log, out.str());
        setStatusText("NearCast video stream opened. Waiting for SPS/keyframe...");
        if (!_deferShowUntilFirstPresent) {
            requestRaiseWindowOnce();
        }
    }

    bool onStreamChunk(
        const StreamPayload& stream,
        std::optional<std::chrono::steady_clock::time_point> targetPresentationTime = std::nullopt) {
        if (_backend == RenderBackend::SelfTest || _backend == RenderBackend::None) {
            return true;
        }
        std::lock_guard<std::mutex> lock(_streamMutex);
        if (_streamId == 0 ||
            stream.key.streamId != _streamKey.streamId ||
            stream.key.sessionId != _streamKey.sessionId ||
            stream.key.generation != _streamKey.generation) {
            return true;
        }
        if (!_firstChunkLogged) {
            _firstChunkLogged = true;
            logLine(_log,
                    "first video chunk streamId=" + toHexU32(stream.key.streamId) +
                        " bytes=" + std::to_string(stream.data.size()));
        }
        const auto sourceTimestampUs = (stream.sourceTimestampValid || stream.sourceTimestampUs != 0)
            ? stream.sourceTimestampUs
            : stream.cursor;
        ++_videoChunkCount;
        if (_feedMode == H264FeedMode::StreamChunk) {
            auto unit = inspectH264AccessUnit(stream.data);
            unit.keyframe = unit.keyframe || nearcast::media::hasFlag(
                stream.flags, nearcast::media::EncodedMediaChunkFlag::KeyFrame);
            if (_traceMediaFrames && shouldLogFrameCount(_videoChunkCount)) {
                std::ostringstream out;
                out << "renderer video chunk streamId=" << toHexU32(stream.key.streamId)
                    << " seq=" << stream.seqId
                    << " chunkIndex=" << _videoChunkCount
                    << " bytes=" << stream.data.size()
                    << " feedMode=stream-chunk"
                    << " nalCount=" << unit.nalCount
                    << " keyframe=" << (unit.keyframe ? "true" : "false")
                    << " nals=" << unit.nalSummary
                    << " cursor=" << stream.cursor;
                logLine(_log, out.str());
            }
            if (unit.nalCount == 0) {
                logLine(_log,
                        "renderer video chunk dropped: missing Annex-B start code"
                            " streamId=" + toHexU32(stream.key.streamId) +
                            " seq=" + std::to_string(stream.seqId) +
                            " bytes=" + std::to_string(stream.data.size()) +
                            " cursor=" + std::to_string(stream.cursor));
                return false;
            }
            const bool accepted = processH264Sample(
                stream.data, unit, sourceTimestampUs, "stream-chunk", targetPresentationTime);
            logVideoPipelineDebugIfDue();
            return accepted;
        }

        const bool endOfFrame = nearcast::media::hasFlag(
            stream.flags, nearcast::media::EncodedMediaChunkFlag::EndOfFrame);
        auto units = _assembler.pushChunk(stream.data, endOfFrame);
        if (_traceMediaFrames && shouldLogFrameCount(_videoChunkCount)) {
            std::ostringstream out;
            out << "renderer video chunk streamId=" << toHexU32(stream.key.streamId)
                << " seq=" << stream.seqId
                << " chunkIndex=" << _videoChunkCount
                << " bytes=" << stream.data.size()
                << " feedMode=annexb-au"
                << " accessUnits=" << units.size()
                << " pendingBytes=" << _assembler.pendingBytes()
                << " cursor=" << stream.cursor;
            logLine(_log, out.str());
        }
        if (units.empty()) {
            if (!_waitingLogged) {
                _waitingLogged = true;
                logLine(_log, "waiting for SPS/keyframe before H264 decode");
            }
            return true;
        }
        bool accepted = true;
        const bool flaggedKeyframe = nearcast::media::hasFlag(
            stream.flags, nearcast::media::EncodedMediaChunkFlag::KeyFrame);
        for (auto& unit : units) {
            unit.keyframe = unit.keyframe || flaggedKeyframe;
            accepted = processH264Sample(
                unit.bytes, unit, sourceTimestampUs, "annexb-au", targetPresentationTime) && accepted;
        }
        logVideoPipelineDebugIfDue();
        return accepted;
    }

    void onStreamClosed(MediaKind kind, const EncodedStreamKey& streamKey) {
        if (kind != MediaKind::Video) {
            return;
        }
        std::lock_guard<std::mutex> lock(_streamMutex);
        if (_streamKey.sessionId == streamKey.sessionId &&
            _streamKey.streamId == streamKey.streamId &&
            _streamKey.generation == streamKey.generation) {
            clearPresentationQueue(true);
            ++_presentationGeneration;
            logLine(_log, "renderer video stream closed streamId=" +
                toHexU32(streamKey.streamId) + " generation=" +
                std::to_string(streamKey.generation));
            _streamKey = {};
            _streamId = 0;
            _assembler.reset();
            _decoder.reset();
            _backendOverlayStats = {};
            resetVideoPipelineDebugLocked();
            _hasPresentedVideo.store(false);
            _backendPresentationEnabled.store(false);
            _presentCount.store(0);
            setStatusText("Casting stopped. AXTP session stays connected.");
        }
    }

    void onStreamClosed(MediaKind kind, std::uint32_t streamId) {
        if (kind != MediaKind::Video) {
            return;
        }
        EncodedStreamKey activeKey;
        {
            std::lock_guard<std::mutex> lock(_streamMutex);
            if (_streamId != streamId) {
                return;
            }
            activeKey = _streamKey;
        }
        onStreamClosed(kind, activeKey);
    }

private:
    struct BackendOverlaySnapshot {
        bool valid = false;
        std::string videoPipelineState;
        std::string audioPipelineState;
        std::uint64_t backendSessionSerial = 0;
        std::uint64_t backendHandoffEpoch = 0;
        std::uint32_t playoutDelayMs = 0;
        std::uint64_t input = 0;
        std::uint64_t submitted = 0;
        std::uint64_t decoded = 0;
        std::uint64_t sink = 0;
        std::uint64_t presented = 0;
        std::uint64_t correlatedPresented = 0;
        std::uint64_t dropped = 0;
        std::uint64_t inputKeyframes = 0;
        std::uint64_t submittedKeyframes = 0;
        std::uint64_t decodedKeyframes = 0;
        std::uint64_t sinkKeyframes = 0;
        std::uint64_t presentedKeyframes = 0;
        std::uint64_t timestampClamps = 0;
        std::uint64_t unsafeDiscontinuities = 0;
        double inputFps = 0.0;
        double submitFps = 0.0;
        double decodeFps = 0.0;
        double sinkFps = 0.0;
        double presentFps = 0.0;
        double correlatedPresentFps = 0.0;
        double audioInputFps = 0.0;
        double audioSubmitFps = 0.0;
        double audioDecodeFps = 0.0;
        double audioSinkFps = 0.0;
        std::uint32_t audioInputSampleRate = 0;
        std::uint32_t audioPcmSampleRate = 0;
        std::uint32_t audioPcmChannels = 0;
        std::string audioPcmFormat;
        std::uint64_t audioAppsrcBuffers = 0;
        std::uint64_t audioDecodedQueueBuffers = 0;
        std::uint64_t audioDecodedQueueTimeMs = 0;
        std::uint64_t audioBackpressure = 0;
        std::uint64_t audioPtsMonotonicClamps = 0;
        std::string audioRecoveryAction;
        std::uint64_t audioSegmentId = 0;
        std::uint64_t audioSegmentFirstCursorUs = 0;
        std::uint64_t audioSegmentFirstSamples = 0;
        double audioInputGapMs = 0.0;
        double audioSubmitGapMs = 0.0;
        double audioDecodeGapMs = 0.0;
        double audioSinkGapMs = 0.0;
        double audioInputMaxGapMs = 0.0;
        double audioSinkMaxGapMs = 0.0;
    };

    struct PendingDecodedSample {
        Microsoft::WRL::ComPtr<IMFSample> sample;
        std::uint64_t cursor = 0;
        bool keyframe = false;
        H264DecoderOutputTiming decoderTiming{};
        std::chrono::steady_clock::time_point target{};
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint64_t generation = 0;
        bool busyRetried = false;
    };

    // _presentationMutex must be held.  A 4096-sample ceiling bounds memory;
    // percentilesFromSamples() additionally keeps the reporting window to
    // the most recent minute.
    void recordPresentIntervalLocked(
        std::chrono::steady_clock::time_point presentedAt) {
        if (_lastPresentAt.time_since_epoch().count() != 0 &&
            presentedAt >= _lastPresentAt) {
            const auto interval = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    presentedAt - _lastPresentAt).count());
            _presentIntervalSamples.emplace_back(presentedAt, interval);
            while (_presentIntervalSamples.size() > 4096) {
                _presentIntervalSamples.pop_front();
            }
        }
        _lastPresentAt = presentedAt;
    }

    using TimedLatencySample = std::pair<
        std::chrono::steady_clock::time_point,
        std::uint64_t>;

    static VideoLatencyPercentiles percentilesFromSamples(
        const std::deque<TimedLatencySample>& samples) {
        VideoLatencyPercentiles result;
        const auto cutoff = std::chrono::steady_clock::now() - std::chrono::seconds(60);
        std::vector<std::uint64_t> sorted;
        sorted.reserve(samples.size());
        for (const auto& sample : samples) {
            if (sample.first >= cutoff) {
                sorted.push_back(sample.second);
            }
        }
        result.samples = sorted.size();
        if (sorted.empty()) {
            return result;
        }
        std::sort(sorted.begin(), sorted.end());
        const auto at = [&sorted](std::size_t percentile) {
            const auto rank = (sorted.size() * percentile + 99U) / 100U;
            return sorted[std::min(sorted.size() - 1, rank == 0 ? 0 : rank - 1)];
        };
        result.p50Ms = at(50);
        result.p95Ms = at(95);
        result.p99Ms = at(99);
        return result;
    }

    void startPresentationWorker() {
        if (_backend != RenderBackend::MfD3d11 || _presentationThread.joinable()) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(_presentationMutex);
            _presentationStop = false;
            _presentationQueue.clear();
            _presentationGeneration = 1;
            _decodeTimingSamples.clear();
            _presentTimingSamples.clear();
            _presentIntervalSamples.clear();
            _lastPresentAt = {};
        }
        _presentationThread = std::thread([this]() { presentationLoop(); });
    }

    void stopPresentationWorker() {
        {
            std::lock_guard<std::mutex> lock(_presentationMutex);
            _presentationStop = true;
            _presentationQueue.clear();
        }
        _presentationCv.notify_all();
        if (_presentationThread.joinable()) {
            _presentationThread.join();
        }
    }

    void clearPresentationQueue(bool clearTimingWindow = false) {
        {
            std::lock_guard<std::mutex> lock(_presentationMutex);
            _presentationQueue.clear();
            ++_presentationGeneration;
            if (clearTimingWindow) {
                _decodeTimingSamples.clear();
                _presentTimingSamples.clear();
                _presentIntervalSamples.clear();
                _lastPresentAt = {};
            }
        }
        _presentationCv.notify_all();
    }

    void enqueueDecodedSample(IMFSample* sample,
                              std::uint64_t cursor,
                              bool keyframe,
                              const H264DecoderOutputTiming& decoderTiming,
                              std::chrono::steady_clock::time_point target,
                              std::uint32_t width,
                              std::uint32_t height) {
        if (sample == nullptr) {
            return;
        }
        Microsoft::WRL::ComPtr<IMFSample> retained;
        if (FAILED(sample->QueryInterface(IID_PPV_ARGS(&retained)))) {
            return;
        }
        std::lock_guard<std::mutex> lock(_presentationMutex);
        if (_presentationStop) {
            return;
        }
        if (_presentationQueue.size() >= _decodedQueueCapacity) {
            // Only decoded surfaces are dropped; the encoded reference chain
            // has already been consumed in order by the MFT.
            _presentationQueue.pop_front();
            ++_decodedFramesDropped;
        }
        _decodeTimingSamples.emplace_back(
            std::chrono::steady_clock::now(), decoderTiming.processOutputMs);
        while (_decodeTimingSamples.size() > 4096) {
            _decodeTimingSamples.pop_front();
        }
        _presentationQueue.push_back(PendingDecodedSample{
            std::move(retained), cursor, keyframe, decoderTiming, target, width, height,
            _presentationGeneration, false});
        _presentationCv.notify_one();
    }

    void presentationLoop() {
        for (;;) {
            PendingDecodedSample pending;
            {
                std::unique_lock<std::mutex> lock(_presentationMutex);
                _presentationCv.wait(lock, [this]() {
                    return _presentationStop || !_presentationQueue.empty();
                });
                if (_presentationStop && _presentationQueue.empty()) {
                    return;
                }
                if (_presentationQueue.empty()) {
                    continue;
                }
                // MediaCore already performs cursor mapping, initial-buffer
                // policy and late-frame recovery before it feeds the decoder.
                // Waiting on the mapped target a second time here caused the
                // two-surface decoded queue to be overwritten repeatedly on
                // Windows: the worker woke in 100-400ms bursts and presented
                // only 5-8 frames/sec from a steady 31fps decoder.  Present
                // the newest available decoded surface immediately; DXGI
                // paces this dedicated thread and decode remains independent.
                auto selected = std::prev(_presentationQueue.end());
                pending = std::move(*selected);
                const auto dropCount = static_cast<std::size_t>(
                    std::distance(_presentationQueue.begin(), selected));
                if (dropCount != 0) {
                    _decodedFramesDropped += dropCount;
                    _presentationQueue.erase(_presentationQueue.begin(), selected);
                }
                _presentationQueue.pop_front();
            }

            if (pending.generation != _presentationGeneration.load() ||
                _presentationStop.load()) {
                continue;
            }
            D3DVideoPresentTiming timing;
            bool presented = false;
            {
                std::lock_guard<std::mutex> presenterLock(_presenterMutex);
                // Re-check after acquiring the presenter lock. A stream close
                // or generation switch may have invalidated this surface
                // while it was waiting behind a resize/present operation.
                if (pending.generation == _presentationGeneration.load() &&
                    !_presentationStop.load()) {
                    presented = _presenter.present(
                        pending.sample.Get(), pending.width, pending.height, &timing);
                }
            }
            if (!presented) {
                if (timing.busy) {
                    std::lock_guard<std::mutex> lock(_presentationMutex);
                    if (!pending.busyRetried && _presentationQueue.empty() &&
                        pending.generation == _presentationGeneration && !_presentationStop) {
                        // Keep one sample for at most one additional wake when
                        // there is no newer picture to replace it. This avoids
                        // a needless visual hold without ever blocking decode
                        // or falling back to a synchronous Present call.
                        pending.busyRetried = true;
                        pending.target = std::chrono::steady_clock::now() +
                            std::chrono::milliseconds(1);
                        _presentationQueue.push_front(std::move(pending));
                        _presentationCv.notify_one();
                    } else {
                        ++_presentBusyDrops;
                    }
                }
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(_presentationMutex);
                const auto presentedAt = std::chrono::steady_clock::now();
                _presentTimingSamples.emplace_back(presentedAt, timing.totalMs);
                while (_presentTimingSamples.size() > 4096) {
                    _presentTimingSamples.pop_front();
                }
                recordPresentIntervalLocked(presentedAt);
            }
            logKeyframeSlowPresent(
                pending.cursor, pending.keyframe, pending.decoderTiming, timing);
            const auto presentedCount = _presentCount.fetch_add(1) + 1;
            _hasPresentedVideo.store(true);
            if (_mediaDiagnostics && (presentedCount <= 10 || (presentedCount % 100) == 0)) {
                const auto now = std::chrono::steady_clock::now();
                const auto targetDeltaMs = static_cast<std::int64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        now - pending.target).count());
                std::size_t queueDepth = 0;
                {
                    std::lock_guard<std::mutex> lock(_presentationMutex);
                    queueDepth = _presentationQueue.size();
                }
                logLine(_log,
                        "renderer present sample=" + std::to_string(presentedCount) +
                            " targetDeltaMs=" + std::to_string(targetDeltaMs) +
                            " queueDepth=" + std::to_string(queueDepth));
            }
            if (!_firstPresentLogged.exchange(true)) {
                logLine(_log, "first present");
            } else if (_traceMediaFrames && shouldLogFrameCount(presentedCount)) {
                logLine(_log, "presented video frames=" + std::to_string(presentedCount));
            }
            showWindowAfterFirstPresent();
        }
    }

    static bool shouldLogFrameCount(std::uint64_t count) {
        return count <= 50 || (count % 100) == 0;
    }

    static std::uint64_t counterDelta(std::uint64_t current, std::uint64_t previous) {
        return current >= previous ? current - previous : 0;
    }

    static double ratePerSecond(std::uint64_t delta, std::uint64_t elapsedMs) {
        if (elapsedMs == 0) {
            return 0.0;
        }
        return static_cast<double>(delta) * 1000.0 / static_cast<double>(elapsedMs);
    }

    struct KeyframeSlowPathContext {
        std::uint64_t cursor = 0;
        std::uint64_t bytes = 0;
        std::uint64_t sinceKeyframeMs = 0;
    };

    struct AccessUnitPresentStats {
        std::uint64_t samples = 0;
        std::uint64_t maxTotalMs = 0;
        std::uint64_t maxBltMs = 0;
        std::uint64_t maxPresentMs = 0;

        void observe(const D3DVideoPresentTiming& timing) {
            ++samples;
            maxTotalMs = std::max(maxTotalMs, timing.totalMs);
            maxBltMs = std::max(maxBltMs, timing.bltMs);
            maxPresentMs = std::max(maxPresentMs, timing.presentMs);
        }
    };

    struct VideoPipelineDebugWindow {
        bool initialized = false;
        std::chrono::steady_clock::time_point tick;
        std::uint64_t videoChunks = 0;
        std::uint64_t accessUnits = 0;
        std::uint64_t decoded = 0;
        std::uint64_t presented = 0;
        std::uint64_t skipped = 0;
        H264DecoderDebugStats decoder;
        D3DVideoPresenterDebugStats presenter;
    };

    void resetVideoPipelineDebugLocked() {
        _videoPipelineDebug = {};
    }

    void logVideoPipelineDebugIfDue() {
        if (!_mediaDiagnostics) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        const auto decoderStats = _decoder.debugStats();
        D3DVideoPresenterDebugStats presenterStats;
        {
            std::lock_guard<std::mutex> presenterLock(_presenterMutex);
            presenterStats = _presenter.debugStats();
        }
        const auto presented = _presentCount.load();
        if (!_videoPipelineDebug.initialized) {
            _videoPipelineDebug.initialized = true;
            _videoPipelineDebug.tick = now;
            _videoPipelineDebug.videoChunks = _videoChunkCount;
            _videoPipelineDebug.accessUnits = _accessUnitCount;
            _videoPipelineDebug.decoded = _decodedSampleCount;
            _videoPipelineDebug.presented = presented;
            _videoPipelineDebug.skipped = _presentSkippedCount;
            _videoPipelineDebug.decoder = decoderStats;
            _videoPipelineDebug.presenter = presenterStats;
            return;
        }
        const auto elapsedMs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                now - _videoPipelineDebug.tick)
                .count());
        if (elapsedMs < 5000) {
            return;
        }

        const auto accessUnitsDelta =
            counterDelta(_accessUnitCount, _videoPipelineDebug.accessUnits);
        const auto videoChunksDelta =
            counterDelta(_videoChunkCount, _videoPipelineDebug.videoChunks);
        const auto decodedDelta = counterDelta(_decodedSampleCount, _videoPipelineDebug.decoded);
        const auto presentedDelta = counterDelta(presented, _videoPipelineDebug.presented);
        const auto skippedDelta = counterDelta(_presentSkippedCount, _videoPipelineDebug.skipped);
        const auto decoderInputDelta =
            counterDelta(decoderStats.inputCount, _videoPipelineDebug.decoder.inputCount);
        const auto decoderOutputDelta =
            counterDelta(decoderStats.outputSampleCount,
                         _videoPipelineDebug.decoder.outputSampleCount);
        const auto outputPollDelta =
            counterDelta(decoderStats.outputPollCount,
                         _videoPipelineDebug.decoder.outputPollCount);
        const auto needMoreInputDelta =
            counterDelta(decoderStats.needMoreInputCount,
                         _videoPipelineDebug.decoder.needMoreInputCount);
        const auto streamChangeDelta =
            counterDelta(decoderStats.streamChangeCount,
                         _videoPipelineDebug.decoder.streamChangeCount);
        const auto notAcceptingDelta =
            counterDelta(decoderStats.notAcceptingCount,
                         _videoPipelineDebug.decoder.notAcceptingCount);
        const auto slowInputDelta =
            counterDelta(decoderStats.slowProcessInputs,
                         _videoPipelineDebug.decoder.slowProcessInputs);
        const auto slowOutputDelta =
            counterDelta(decoderStats.slowProcessOutputs,
                         _videoPipelineDebug.decoder.slowProcessOutputs);
        const auto slowDrainDelta =
            counterDelta(decoderStats.slowOutputDrains,
                         _videoPipelineDebug.decoder.slowOutputDrains);
        const auto presentAttemptsDelta =
            counterDelta(presenterStats.presentAttempts,
                         _videoPipelineDebug.presenter.presentAttempts);
        const auto dxgiBusyDelta =
            counterDelta(presenterStats.presentBusySkips,
                         _videoPipelineDebug.presenter.presentBusySkips);
        const auto dxgiBusyRecoveredDelta =
            counterDelta(presenterStats.presentBusyRecovered,
                         _videoPipelineDebug.presenter.presentBusyRecovered);
        const auto slowPresentDelta =
            counterDelta(presenterStats.slowPresents,
                         _videoPipelineDebug.presenter.slowPresents);

        std::ostringstream out;
        out << std::fixed << std::setprecision(2)
            << "renderer debug video pipeline windowMs=" << elapsedMs
            << " chunkFps=" << ratePerSecond(videoChunksDelta, elapsedMs)
            << " inputAuFps=" << ratePerSecond(accessUnitsDelta, elapsedMs)
            << " decoderInputFps=" << ratePerSecond(decoderInputDelta, elapsedMs)
            << " decodedFps=" << ratePerSecond(decodedDelta, elapsedMs)
            << " decoderOutputFps=" << ratePerSecond(decoderOutputDelta, elapsedMs)
            << " presentedFps=" << ratePerSecond(presentedDelta, elapsedMs)
            << " fpsCapSkippedPerSec=" << ratePerSecond(skippedDelta, elapsedMs)
            << " presentAttemptsPerSec=" << ratePerSecond(presentAttemptsDelta, elapsedMs)
            << " dxgiBusyPerSec=" << ratePerSecond(dxgiBusyDelta, elapsedMs)
            << " dxgiBusyRecoveredPerSec="
            << ratePerSecond(dxgiBusyRecoveredDelta, elapsedMs)
            << " needMoreInputPerSec=" << ratePerSecond(needMoreInputDelta, elapsedMs)
            << " outputPollsPerSec=" << ratePerSecond(outputPollDelta, elapsedMs)
            << " notAcceptingDelta=" << notAcceptingDelta
            << " streamChangeDelta=" << streamChangeDelta
            << " slowInputDelta=" << slowInputDelta
            << " slowOutputDelta=" << slowOutputDelta
            << " slowDrainDelta=" << slowDrainDelta
            << " slowPresentDelta=" << slowPresentDelta
            << " totals chunks=" << _videoChunkCount
            << " inputAu=" << _accessUnitCount
            << " decoded=" << _decodedSampleCount
            << " presented=" << presented
            << " skipped=" << _presentSkippedCount
            << " dxgiBusy=" << presenterStats.presentBusySkips
            << " dxgiBusyRecovered=" << presenterStats.presentBusyRecovered;
        logLine(_log, out.str());

        _videoPipelineDebug.tick = now;
        _videoPipelineDebug.videoChunks = _videoChunkCount;
        _videoPipelineDebug.accessUnits = _accessUnitCount;
        _videoPipelineDebug.decoded = _decodedSampleCount;
        _videoPipelineDebug.presented = presented;
        _videoPipelineDebug.skipped = _presentSkippedCount;
        _videoPipelineDebug.decoder = decoderStats;
        _videoPipelineDebug.presenter = presenterStats;
    }

    std::optional<KeyframeSlowPathContext> keyframeSlowPathContext(std::uint64_t cursorUs) const {
        constexpr std::uint64_t kKeyframeSlowPathWindowUs = 1000000;
        if (!_hasLastKeyframeCursor || cursorUs < _lastKeyframeCursor) {
            return std::nullopt;
        }
        const auto sinceKeyframeUs = cursorUs - _lastKeyframeCursor;
        if (sinceKeyframeUs > kKeyframeSlowPathWindowUs) {
            return std::nullopt;
        }
        return KeyframeSlowPathContext{
            _lastKeyframeCursor,
            _lastKeyframeBytes,
            sinceKeyframeUs / 1000,
        };
    }

    void logKeyframeSlowDecoderDrain(const H264DecoderSlowEvent& event,
                                     const AccessUnitPresentStats& presentStats) {
        if (!_mediaDiagnostics) {
            return;
        }
        const auto context = keyframeSlowPathContext(event.cursor);
        if (!context.has_value()) {
            return;
        }
        std::ostringstream out;
        out << "renderer keyframe slow path type=decoder-drain"
            << " keyframeCursor=" << context->cursor
            << " keyframeBytes=" << context->bytes
            << " sampleCursor=" << event.cursor
            << " sinceKeyframeMs=" << context->sinceKeyframeMs
            << " accessUnitBytes=" << event.accessUnitBytes
            << " decoderDrainMs=" << event.drainMs
            << " decoderOutputMs=" << event.maxProcessOutputMs
            << " decoderOutputCalls=" << event.processOutputCalls
            << " decoderOutputSamples=" << event.outputSamples
            << " presentSamples=" << presentStats.samples
            << " presentTotalMs=" << presentStats.maxTotalMs
            << " bltMs=" << presentStats.maxBltMs
            << " presentMs=" << presentStats.maxPresentMs
            << " slowDrains=" << event.slowDrains;
        logLine(_log, out.str());
    }

    void logKeyframeSlowPresent(std::uint64_t sampleCursor,
                                bool sampleKeyframe,
                                const H264DecoderOutputTiming& decoderTiming,
                                const D3DVideoPresentTiming& presentTiming) {
        if (!_mediaDiagnostics) {
            return;
        }
        if (!presentTiming.slow) {
            return;
        }
        const auto context = keyframeSlowPathContext(sampleCursor);
        if (!context.has_value()) {
            return;
        }
        std::ostringstream out;
        out << "renderer keyframe slow path type=present"
            << " keyframeCursor=" << context->cursor
            << " keyframeBytes=" << context->bytes
            << " sampleCursor=" << sampleCursor
            << " sinceKeyframeMs=" << context->sinceKeyframeMs
            << " sampleKeyframe=" << (sampleKeyframe ? "true" : "false")
            << " decoderOutputMs=" << decoderTiming.processOutputMs
            << " decoderOutputPoll=" << decoderTiming.outputPoll
            << " decoderOutputSample=" << decoderTiming.outputSample
            << " presentTotalMs=" << presentTiming.totalMs
            << " bltMs=" << presentTiming.bltMs
            << " presentMs=" << presentTiming.presentMs
            << " slowPresents=" << presentTiming.slowPresents
            << " attempts=" << presentTiming.attempts;
        logLine(_log, out.str());
    }

    bool processH264Sample(const Bytes& bytes,
                           const H264AccessUnit& unit,
                           std::uint64_t cursor,
                           std::string_view source,
                           std::optional<std::chrono::steady_clock::time_point> targetPresentationTime = std::nullopt) {
        ++_accessUnitCount;
        if (_traceMediaFrames && shouldLogFrameCount(_accessUnitCount)) {
            std::ostringstream out;
            out << "renderer video sample index=" << _accessUnitCount
                << " source=" << source
                << " bytes=" << bytes.size()
                << " nalCount=" << unit.nalCount
                << " keyframe=" << (unit.keyframe ? "true" : "false")
                << " nals=" << unit.nalSummary;
            logLine(_log, out.str());
        }
        if (unit.spsSize.has_value()) {
            _width = unit.spsSize->width;
            _height = unit.spsSize->height;
            const bool spsChanged =
                _lastLoggedSpsWidth != _width ||
                _lastLoggedSpsHeight != _height ||
                _lastLoggedSpsCodedWidth != unit.spsSize->codedWidth ||
                _lastLoggedSpsCodedHeight != unit.spsSize->codedHeight;
            if (spsChanged || _traceMediaFrames) {
                _lastLoggedSpsWidth = _width;
                _lastLoggedSpsHeight = _height;
                _lastLoggedSpsCodedWidth = unit.spsSize->codedWidth;
                _lastLoggedSpsCodedHeight = unit.spsSize->codedHeight;
                std::ostringstream out;
                out << "renderer video SPS size=" << _width << "x" << _height;
                if (unit.spsSize->codedWidth != 0 && unit.spsSize->codedHeight != 0 &&
                    (unit.spsSize->codedWidth != _width || unit.spsSize->codedHeight != _height)) {
                    out << " coded=" << unit.spsSize->codedWidth << "x" << unit.spsSize->codedHeight;
                }
                logLine(_log, out.str());
            }
        }
        if (_width == 0 || _height == 0) {
            if (!_waitingLogged) {
                _waitingLogged = true;
                logLine(_log, "waiting for SPS/keyframe before H264 decode");
            }
            return true;
        }
        IMFDXGIDeviceManager* deviceManager = nullptr;
        {
            std::lock_guard<std::mutex> presenterLock(_presenterMutex);
            deviceManager = _presenter.deviceManager();
        }
        {
            // The hardware MFT and VideoProcessor share the same D3D11
            // device.  Driving them concurrently from decode and present
            // threads makes the driver serialize internally and, on the HID
            // test machine, halves presentation throughput to 12-15fps.
            // Keep GPU-facing decoder and presenter calls in one explicit
            // critical section; CPU-side queueing and scheduling remain on
            // their independent workers.
            std::lock_guard<std::mutex> presenterLock(_presenterMutex);
            if (!_decoder.initialize(deviceManager, _width, _height)) {
                return false;
            }
        }
        const bool keyframe = unit.keyframe;
        if (keyframe) {
            _lastKeyframeBytes = static_cast<std::uint64_t>(bytes.size());
            if (_hasLastKeyframeCursor) {
                _lastKeyframeIntervalMs =
                    cursor > _lastKeyframeCursor ? (cursor - _lastKeyframeCursor) / 1000 : 0;
                _maxKeyframeIntervalMs =
                    std::max(_maxKeyframeIntervalMs, _lastKeyframeIntervalMs);
            }
            _hasLastKeyframeCursor = true;
            _lastKeyframeCursor = cursor;
            _maxKeyframeBytes = std::max(_maxKeyframeBytes, _lastKeyframeBytes);
            ++_keyframeCount;
            _keyframeCursors.push_back(cursor);
            while (_keyframeCursors.size() > 8) {
                _keyframeCursors.pop_front();
            }
        }
        AccessUnitPresentStats presentStats;
        auto onDecodedSample = [this](IMFSample* sample,
                                              std::uint64_t sampleCursor,
                                              const H264DecoderOutputTiming& decoderTiming) {
            ++_decodedSampleCount;
            if (!_firstDecodedLogged) {
                _firstDecodedLogged = true;
                logLine(_log, "first decoded video sample");
            } else if (_traceMediaFrames && shouldLogFrameCount(_decodedSampleCount)) {
                logLine(_log, "decoded video samples=" + std::to_string(_decodedSampleCount));
            }
            if (!isDxgiBackedSample(sample)) {
                logLine(_log,
                        "decoded video sample is not DXGI-backed; mf-d3d11 path requires "
                        "DXVA/NV12");
                return;
            }
            const bool sampleKeyframe = isKeyframeCursor(sampleCursor);
            if (!shouldPresentSample(sampleKeyframe, sampleCursor)) {
                return;
            }
            D3DVideoPresentTiming presentTiming;
            bool presented = false;
            {
                std::lock_guard<std::mutex> presenterLock(_presenterMutex);
                presented = _presenter.present(
                    sample, _width, _height, &presentTiming);
            }
            if (!presented) {
                // DXGI_ERROR_WAS_STILL_DRAWING is a presentation-pressure
                // outcome.  The decoder has already produced a valid surface;
                // dropping this surface must remain a statistic, never a
                // decoder failure that feeds MediaCore hard recovery.
                if (presentTiming.busy) {
                    std::lock_guard<std::mutex> lock(_presentationMutex);
                    ++_presentBusyDrops;
                }
                return;
            }
            {
                std::lock_guard<std::mutex> lock(_presentationMutex);
                const auto presentedAt = std::chrono::steady_clock::now();
                _decodeTimingSamples.emplace_back(
                    presentedAt, decoderTiming.processOutputMs);
                _presentTimingSamples.emplace_back(
                    presentedAt, presentTiming.totalMs);
                while (_decodeTimingSamples.size() > 4096) {
                    _decodeTimingSamples.pop_front();
                }
                while (_presentTimingSamples.size() > 4096) {
                    _presentTimingSamples.pop_front();
                }
                recordPresentIntervalLocked(presentedAt);
            }
            logKeyframeSlowPresent(
                sampleCursor, sampleKeyframe, decoderTiming, presentTiming);
            const auto presentedCount = _presentCount.fetch_add(1) + 1;
            _hasPresentedVideo.store(true);
            if (!_firstPresentLogged.exchange(true)) {
                logLine(_log, "first present");
            } else if (_traceMediaFrames && shouldLogFrameCount(presentedCount)) {
                logLine(_log, "presented video frames=" + std::to_string(presentedCount));
            }
            showWindowAfterFirstPresent();
        };
        auto onSlowDrain = [this, &presentStats](const H264DecoderSlowEvent& event) {
            logKeyframeSlowDecoderDrain(event, presentStats);
        };
        bool accepted = _decoder.processAccessUnit(
            bytes, cursor, keyframe, onDecodedSample, onSlowDrain);
        if (!accepted && _retryRecoveryAuAfterFlush &&
            !_recoveryAuRebuildAttempted) {
            // A flush can succeed while a driver rejects the first recovery
            // AU.  Recreate the MFT at most once and retry this exact
            // SPS/PPS+IDR AU; never enter a rebuild loop.
            _recoveryAuRebuildAttempted = true;
            _decoder.reset();
            if (_decoder.initialize(deviceManager, _width, _height)) {
                _decoder.markNextDiscontinuity();
                accepted = _decoder.processAccessUnit(
                    bytes, cursor, keyframe, onDecodedSample, onSlowDrain);
            }
            logLine(_log, std::string("renderer recovery AU decoder recreate ") +
                (accepted ? "succeeded" : "failed"));
        }
        if (_retryRecoveryAuAfterFlush) {
            _retryRecoveryAuAfterFlush = false;
        }
        return accepted;
    }

    bool isKeyframeCursor(std::uint64_t cursorUs) {
        constexpr std::uint64_t kKeyframeCursorToleranceUs = 1000;
        while (!_keyframeCursors.empty() &&
               _keyframeCursors.front() + kKeyframeCursorToleranceUs < cursorUs) {
            _keyframeCursors.pop_front();
        }
        for (auto it = _keyframeCursors.begin(); it != _keyframeCursors.end();) {
            const auto keyframeCursor = *it;
            const auto delta = keyframeCursor > cursorUs ? keyframeCursor - cursorUs
                                                         : cursorUs - keyframeCursor;
            if (delta <= kKeyframeCursorToleranceUs) {
                it = _keyframeCursors.erase(it);
                return true;
            }
            ++it;
        }
        return false;
    }

    void resetPresentLimiter() {
        _nextPresentCursorUs = 0;
    }

    void resetOverlayStatsForStart() {
        _overlayRateSamples.clear();
        _lastOverlayInputFps = 0.0;
        _lastOverlayDecodedFps = 0.0;
        _lastOverlayPresentFps = 0.0;
        _statsBaselineResetRequested.store(false);
        {
            std::lock_guard<std::mutex> lock(_statsPendingTextMutex);
            _statsPendingTextPosted = false;
        }
        resetKeyframeStatsLocked();
    }

    void resetKeyframeStatsLocked() {
        _lastKeyframeBytes = 0;
        _maxKeyframeBytes = 0;
        _lastKeyframeIntervalMs = 0;
        _maxKeyframeIntervalMs = 0;
        _lastKeyframeCursor = 0;
        _hasLastKeyframeCursor = false;
        _keyframeCount = 0;
    }

    bool shouldPresentSample(bool keyframe, std::uint64_t cursorUs) {
        const auto maxPresentFps = _maxPresentFps.load();
        if (maxPresentFps == 0) {
            return true;
        }
        const std::uint64_t intervalUs =
            std::max<std::uint64_t>(1, 1000000ULL / maxPresentFps);
        const std::uint64_t toleranceUs = std::min<std::uint64_t>(intervalUs / 4, 8000);

        if (_nextPresentCursorUs == 0 || cursorUs + intervalUs < _nextPresentCursorUs) {
            _nextPresentCursorUs = cursorUs + intervalUs;
            return true;
        }

        if (keyframe || cursorUs + toleranceUs >= _nextPresentCursorUs) {
            if (cursorUs > _nextPresentCursorUs + intervalUs * 4) {
                _nextPresentCursorUs = cursorUs + intervalUs;
            } else {
                _nextPresentCursorUs += intervalUs;
            }
            return true;
        }

        ++_presentSkippedCount;
        if (_traceMediaFrames && shouldLogFrameCount(_presentSkippedCount)) {
            logLine(_log,
                        "renderer video present skipped by fps cap skipped=" +
                        std::to_string(_presentSkippedCount) +
                        " maxFps=" + std::to_string(maxPresentFps));
        }
        return false;
    }

    void requestStopCasting() {
        if (!_stopCastingRequested.exchange(true)) {
            logLine(_log, "renderer UI: stop casting requested; AXTP session stays open");
        }
        _hasPresentedVideo.store(false);
        setStatusText("Stopping current casting streams...");
    }

    void requestEndSession() {
        if (!_endSessionRequested.exchange(true)) {
            logLine(_log, "renderer UI: product end requested; closing renderer window");
        }
        _hasPresentedVideo.store(false);
        setStatusText("Closing current casting window...");
    }

    void requestOpenStreams() {
        if (!_openStreamsRequested.exchange(true)) {
            logLine(_log, "renderer UI: open media streams requested");
        }
        setStatusText("Opening media streams...");
    }

    void toggleMuteFromUi() {
        bool muted = !_muted.load();
        if (_toggleMuted) {
            muted = _toggleMuted();
        } else {
            _muted.store(muted);
        }
        _muted.store(muted);
        _controls.updateMuted(muted);
        logLine(_log, std::string("renderer UI: audio ") + (muted ? "muted" : "unmuted"));
    }

    void toggleMaximizeRestore() {
        HWND hwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            hwnd = _mainHwnd;
        }
        if (hwnd == nullptr) {
            return;
        }
        if (IsZoomed(hwnd)) {
            ShowWindow(hwnd, SW_RESTORE);
            clearRaiseTopmost(hwnd);
        } else {
            ShowWindow(hwnd, SW_MAXIMIZE);
            raiseWindowOnce(hwnd);
        }
        _controls.updateMaximized(IsZoomed(hwnd));
    }

    bool monitorRectForWindow(HWND hwnd, RECT& rect) const {
        HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO monitorInfo{};
        monitorInfo.cbSize = sizeof(monitorInfo);
        if (!GetMonitorInfoW(monitor, &monitorInfo)) {
            return false;
        }
        rect = monitorInfo.rcMonitor;
        return true;
    }

    void applyFullscreenRaiseOnce(HWND hwnd) {
        if (hwnd == nullptr || !IsWindow(hwnd)) {
            return;
        }
        KillTimer(hwnd, kClearRaiseTopmostTimerId);
        RECT monitorRect{};
        if (!monitorRectForWindow(hwnd, monitorRect)) {
            ShowWindow(hwnd, SW_SHOW);
            SetWindowPos(hwnd,
                         HWND_TOPMOST,
                         0,
                         0,
                         0,
                         0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            SetForegroundWindow(hwnd);
            SetTimer(hwnd, kClearRaiseTopmostTimerId, kRaiseTopmostHoldMs, nullptr);
            return;
        }
        BringWindowToTop(hwnd);
        SetWindowPos(hwnd,
                     HWND_TOPMOST,
                     monitorRect.left,
                     monitorRect.top,
                     monitorRect.right - monitorRect.left,
                     monitorRect.bottom - monitorRect.top,
                     SWP_NOOWNERZORDER | SWP_SHOWWINDOW | SWP_FRAMECHANGED);
        SetForegroundWindow(hwnd);
        SetTimer(hwnd, kClearRaiseTopmostTimerId, kRaiseTopmostHoldMs, nullptr);
        UpdateWindow(hwnd);
        _controls.updateMaximized(true);
    }

    void raiseWindowOnce(HWND hwnd) {
        if (hwnd == nullptr || !IsWindow(hwnd)) {
            return;
        }
        _windowShown.store(true);
        if (_startFullscreen || IsZoomed(hwnd)) {
            applyFullscreenRaiseOnce(hwnd);
            return;
        }
        if (IsIconic(hwnd)) {
            ShowWindow(hwnd, SW_RESTORE);
        }
        BringWindowToTop(hwnd);
        SetWindowPos(hwnd,
                     HWND_TOPMOST,
                     0,
                     0,
                     0,
                     0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetForegroundWindow(hwnd);
        SetTimer(hwnd, kClearRaiseTopmostTimerId, kRaiseTopmostHoldMs, nullptr);
    }

    void clearRaiseTopmost(HWND hwnd) {
        if (hwnd == nullptr || !IsWindow(hwnd)) {
            return;
        }
        KillTimer(hwnd, kClearRaiseTopmostTimerId);
        SetWindowPos(hwnd,
                     HWND_NOTOPMOST,
                     0,
                     0,
                     0,
                     0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    }

    void showWindowNow(HWND hwnd) {
        if (hwnd == nullptr || !IsWindow(hwnd)) {
            return;
        }
        const bool firstShow = !_windowShown.exchange(true);
        if (_startFullscreen) {
            applyFullscreenRaiseOnce(hwnd);
        } else {
            ShowWindow(hwnd, SW_SHOW);
            UpdateWindow(hwnd);
            raiseWindowOnce(hwnd);
        }
        if (firstShow && _deferShowUntilFirstPresent) {
            logLine(_log, "renderer window shown after first present");
        }
    }

    void showWindowAfterFirstPresent() {
        if (!_deferShowUntilFirstPresent || _windowShown.load()) {
            return;
        }
        HWND hwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            hwnd = _mainHwnd;
        }
        if (hwnd != nullptr) {
            PostMessageW(hwnd, kShowWindowMessage, 0, 0);
        }
    }

    void requestRaiseWindowOnce() {
        HWND hwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            hwnd = _mainHwnd;
        }
        if (hwnd != nullptr) {
            PostMessageW(hwnd, kRaiseWindowOnceMessage, 0, 0);
        }
    }

    bool isProductMode() const {
        return _overlayMode.load() == OverlayMode::Product;
    }

    bool pointInTopRightDebugHotZone(HWND hwnd, POINT point) const {
        RECT client{};
        if (!GetClientRect(hwnd, &client)) {
            return false;
        }
        constexpr int kHotZoneSize = 96;
        const int width = client.right - client.left;
        return width > 0 && point.x >= std::max(0, width - kHotZoneSize) && point.y >= 0 &&
               point.y < kHotZoneSize;
    }

    bool pointInTopLeftStatsHotZone(HWND hwnd, POINT point) const {
        RECT client{};
        if (!GetClientRect(hwnd, &client)) {
            return false;
        }
        constexpr int kHotZoneSize = 96;
        const int width = client.right - client.left;
        return width > 0 && point.x >= 0 && point.x < kHotZoneSize && point.y >= 0 &&
               point.y < kHotZoneSize;
    }

    void setStatsVisible(bool visible) {
        _statsVisible.store(visible);
        _stats.setVisible(visible);
        if (visible) {
            _statsBaselineResetRequested.store(true);
            updateStatsOverlay(true);
        }
    }

    void toggleStatsOverlayFromHotZone() {
        const bool visible = !_statsVisible.load();
        setStatsVisible(visible);
        logLine(_log, std::string("renderer UI: stats overlay ") +
                          (visible ? "shown" : "hidden") + " by hot corner");
    }

    bool handleStatsHotZoneClick(HWND hwnd, POINT point) {
        if (!_overlayEnabled || !_showStatsOverlay || !pointInTopLeftStatsHotZone(hwnd, point)) {
            _statsHotCornerClickTimes.clear();
            return false;
        }
        const auto now = GetTickCount64();
        constexpr ULONGLONG kWindowMs = 4000;
        while (!_statsHotCornerClickTimes.empty() &&
               now - _statsHotCornerClickTimes.front() > kWindowMs) {
            _statsHotCornerClickTimes.pop_front();
        }
        _statsHotCornerClickTimes.push_back(now);
        if (_statsHotCornerClickTimes.size() >= 8) {
            _statsHotCornerClickTimes.clear();
            toggleStatsOverlayFromHotZone();
        }
        return true;
    }

    void handleProductDebugHotZoneClick(HWND hwnd, POINT point) {
        if (!isProductMode() || !pointInTopRightDebugHotZone(hwnd, point)) {
            _hotCornerClickTimes.clear();
            return;
        }
        const auto now = GetTickCount64();
        constexpr ULONGLONG kWindowMs = 4000;
        while (!_hotCornerClickTimes.empty() && now - _hotCornerClickTimes.front() > kWindowMs) {
            _hotCornerClickTimes.pop_front();
        }
        _hotCornerClickTimes.push_back(now);
        if (_hotCornerClickTimes.size() >= 8) {
            _hotCornerClickTimes.clear();
            setOverlayMode(OverlayMode::Debug);
            if (_onOverlayModeChanged) {
                _onOverlayModeChanged(OverlayMode::Debug);
            }
            logLine(_log, "renderer UI: hidden debug mode enabled");
        }
    }

    void handleSurfaceClick(HWND hwnd, POINT point) {
        if (handleStatsHotZoneClick(hwnd, point)) {
            _hasLastSurfaceClick = false;
            return;
        }
        if (isProductMode() && pointInTopRightDebugHotZone(hwnd, point)) {
            handleProductDebugHotZoneClick(hwnd, point);
            _hasLastSurfaceClick = false;
            return;
        }
        if (isProductMode()) {
            _hotCornerClickTimes.clear();
        }
        if (!_allowSurfaceDoubleClickFullscreen) {
            _hasLastSurfaceClick = false;
            return;
        }

        const auto now = GetTickCount64();
        const auto maxDoubleClickMs = static_cast<ULONGLONG>(GetDoubleClickTime());
        constexpr int kDoubleClickMovePx = 4;
        if (_hasLastSurfaceClick && now >= _lastSurfaceClick.time &&
            now - _lastSurfaceClick.time <= maxDoubleClickMs &&
            std::abs(point.x - _lastSurfaceClick.point.x) <= kDoubleClickMovePx &&
            std::abs(point.y - _lastSurfaceClick.point.y) <= kDoubleClickMovePx) {
            _hasLastSurfaceClick = false;
            toggleMaximizeRestore();
            return;
        }
        _lastSurfaceClick = SurfaceClick{point, now};
        _hasLastSurfaceClick = true;
    }

    void beginSurfaceMouseDown(HWND hwnd, POINT clientPoint) {
        _surfaceMouseDown = true;
        _surfaceMouseMoved = false;
        _surfaceDownScreen = clientPoint;
        ClientToScreen(hwnd, &_surfaceDownScreen);
        GetWindowRect(hwnd, &_surfaceDownWindowRect);
        SetCapture(hwnd);
    }

    void updateSurfaceDrag(HWND hwnd, POINT clientPoint) {
        if (!_surfaceMouseDown || _startFullscreen || IsZoomed(hwnd)) {
            return;
        }
        POINT screenPoint = clientPoint;
        ClientToScreen(hwnd, &screenPoint);
        const int dx = screenPoint.x - _surfaceDownScreen.x;
        const int dy = screenPoint.y - _surfaceDownScreen.y;
        constexpr int kDragThresholdPx = 4;
        if (!_surfaceMouseMoved && std::abs(dx) <= kDragThresholdPx &&
            std::abs(dy) <= kDragThresholdPx) {
            return;
        }
        _surfaceMouseMoved = true;
        SetWindowPos(hwnd,
                     nullptr,
                     _surfaceDownWindowRect.left + dx,
                     _surfaceDownWindowRect.top + dy,
                     0,
                     0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    void finishSurfaceMouseUp(HWND hwnd, POINT clientPoint) {
        const bool wasSurfaceMouseDown = _surfaceMouseDown;
        const bool wasDrag = _surfaceMouseMoved;
        _surfaceMouseDown = false;
        _surfaceMouseMoved = false;
        if (GetCapture() == hwnd) {
            ReleaseCapture();
        }
        if (!wasSurfaceMouseDown || wasDrag) {
            _hasLastSurfaceClick = false;
            return;
        }
        handleSurfaceClick(hwnd, clientPoint);
    }

    void updateStatsOverlay(bool updateRates) {
        if (!_overlayEnabled || !_showStatsOverlay || !_statsVisible.load()) {
            return;
        }
        const auto now = GetTickCount64();
        std::uint64_t accessUnits = 0;
        std::uint64_t decoded = 0;
        std::uint64_t skipped = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint64_t keyframes = 0;
        std::uint64_t lastKeyframeBytes = 0;
        std::uint64_t maxKeyframeBytes = 0;
        std::uint64_t lastKeyframeIntervalMs = 0;
        std::uint64_t maxKeyframeIntervalMs = 0;
        BackendOverlaySnapshot backendStats;
        {
            std::lock_guard<std::mutex> lock(_streamMutex);
            accessUnits = _accessUnitCount;
            decoded = _decodedSampleCount;
            skipped = _presentSkippedCount;
            width = _width;
            height = _height;
            keyframes = _keyframeCount;
            lastKeyframeBytes = _lastKeyframeBytes;
            maxKeyframeBytes = _maxKeyframeBytes;
            lastKeyframeIntervalMs = _lastKeyframeIntervalMs;
            maxKeyframeIntervalMs = _maxKeyframeIntervalMs;
            backendStats = _backendOverlayStats;
        }
        const auto presented = _presentCount.load();
        if (updateRates) {
            if (_statsBaselineResetRequested.exchange(false)) {
                _overlayRateSamples.clear();
                _overlayRateSamples.push_back(OverlayRateSample{now, accessUnits, decoded, presented});
                _lastOverlayInputFps = 0.0;
                _lastOverlayDecodedFps = 0.0;
                _lastOverlayPresentFps = 0.0;
            } else {
                _overlayRateSamples.push_back(OverlayRateSample{now, accessUnits, decoded, presented});
                constexpr ULONGLONG kOverlayFpsWindowMs = 5000;
                while (_overlayRateSamples.size() > 1 &&
                       now - _overlayRateSamples.front().tick > kOverlayFpsWindowMs) {
                    _overlayRateSamples.pop_front();
                }
                if (_overlayRateSamples.size() >= 2) {
                    const auto& baseline = _overlayRateSamples.front();
                    const auto elapsed = now > baseline.tick ? now - baseline.tick : 0;
                    if (elapsed > 0) {
                        _lastOverlayInputFps =
                            static_cast<double>(counterDelta(accessUnits, baseline.accessUnits)) * 1000.0 /
                            static_cast<double>(elapsed);
                        _lastOverlayDecodedFps =
                            static_cast<double>(counterDelta(decoded, baseline.decoded)) * 1000.0 /
                            static_cast<double>(elapsed);
                        _lastOverlayPresentFps =
                            static_cast<double>(counterDelta(presented, baseline.presented)) * 1000.0 /
                            static_cast<double>(elapsed);
                    }
                }
            }
        }

        std::ostringstream text;
        text << std::fixed << std::setprecision(1);
        const bool showGstreamerFunnel =
            _backend == RenderBackend::GstreamerD3d11 && backendStats.valid;
        const auto maxPresentFps = _maxPresentFps.load();
        text << "==== AUDIO / VIDEO ====\n";
        if (showGstreamerFunnel) {
            // These values are calculated from relaxed atomics by the
            // backend's status reader. The display code only formats this
            // copied snapshot, so enabling the overlay never enters a Gst
            // streaming callback or holds a decode/present-path lock.
            text << "V FPS src/in/sub/dec/pre "
                 << backendStats.inputFps << "/"
                 << backendStats.submitFps << "/"
                 << backendStats.decodeFps << "/"
                 << backendStats.sinkFps << "/"
                 << backendStats.presentFps;
            if (maxPresentFps != 0) {
                text << " cap=" << maxPresentFps;
            }
            text << "\nA FPS src/in/sub/dec/play "
                 << backendStats.audioInputFps << "/"
                 << backendStats.audioSubmitFps << "/"
                 << backendStats.audioDecodeFps << "/"
                 << backendStats.audioSinkFps;
            text << "\nstate V/A "
                 << (backendStats.videoPipelineState.empty()
                         ? "n/a" : backendStats.videoPipelineState)
                 << "/"
                 << (backendStats.audioPipelineState.empty()
                         ? "n/a" : backendStats.audioPipelineState)
                 << " lead=" << backendStats.playoutDelayMs << "ms";
            text << "\nGst fence s/h " << backendStats.backendSessionSerial
                 << "/" << backendStats.backendHandoffEpoch;
            text << "\nA format input/output " << backendStats.audioInputSampleRate << ">"
                 << backendStats.audioPcmSampleRate << " "
                 << backendStats.audioPcmChannels << "ch "
                 << (backendStats.audioPcmFormat.empty()
                         ? "unknown" : backendStats.audioPcmFormat);
            text << "\nframes presented/correlated/dropped " << backendStats.presented
                 << "/" << backendStats.correlatedPresented
                 << "/" << backendStats.dropped;
            text << "\nIDR i/s/d/s/p " << backendStats.inputKeyframes << "/"
                 << backendStats.submittedKeyframes << "/"
                 << backendStats.decodedKeyframes << "/"
                 << backendStats.sinkKeyframes << "/"
                 << backendStats.presentedKeyframes;
            text << "\nA queue app/dec " << backendStats.audioAppsrcBuffers << "/"
                 << backendStats.audioDecodedQueueBuffers << " "
                 << backendStats.audioDecodedQueueTimeMs << "ms bp="
                 << backendStats.audioBackpressure;
            text << "\nA segment " << backendStats.audioSegmentId << ":"
                 << (backendStats.audioRecoveryAction.empty()
                         ? "n/a" : backendStats.audioRecoveryAction);
            text << "\nA clamp/first " << backendStats.audioPtsMonotonicClamps
                 << " " << backendStats.audioSegmentFirstCursorUs
                 << "/" << backendStats.audioSegmentFirstSamples;
            text << "\nA gap i/s/d/p " << backendStats.audioInputGapMs << "/"
                 << backendStats.audioSubmitGapMs << "/"
                 << backendStats.audioDecodeGapMs << "/"
                 << backendStats.audioSinkGapMs << " max i/p "
                 << backendStats.audioInputMaxGapMs << "/"
                 << backendStats.audioSinkMaxGapMs;
        } else {
            text << "present " << _lastOverlayPresentFps << " fps";
            if (maxPresentFps != 0) {
                text << " / cap " << maxPresentFps;
            }
            text << "\ninput   " << _lastOverlayInputFps << " fps";
            text << "\ndecode  " << _lastOverlayDecodedFps << " fps";
            text << "\nframes  " << presented << "  skip " << skipped;
        }
        if (width != 0 && height != 0) {
            text << "\nV size " << width << "x" << height;
        } else {
            text << "\nV size unknown";
        }
        text << "\nV keyframes count/last/max " << keyframes << "/"
             << lastKeyframeBytes / 1024 << "/" << maxKeyframeBytes / 1024 << "KB";
        text << "\nV keyframe interval last/max ";
        if (lastKeyframeIntervalMs != 0 || maxKeyframeIntervalMs != 0) {
            text << lastKeyframeIntervalMs << "/" << maxKeyframeIntervalMs;
        } else {
            text << "waiting";
        }
        text << "ms";
        std::string extraText;
        {
            std::lock_guard<std::mutex> lock(_statsTextMutex);
            extraText = _statsOverlayExtraText;
        }
        if (!extraText.empty()) {
            text << "\n" << extraText;
        }
        _stats.setText(text.str());
    }

    void requestStatsOverlayUpdate() {
        HWND hwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            hwnd = _mainHwnd;
        }
        if (hwnd == nullptr) {
            return;
        }

        bool shouldPost = false;
        {
            std::lock_guard<std::mutex> lock(_statsPendingTextMutex);
            if (!_statsPendingTextPosted) {
                _statsPendingTextPosted = true;
                shouldPost = true;
            }
        }
        if (shouldPost && !PostMessageW(hwnd, kUpdateStatsOverlayMessage, 0, 0)) {
            std::lock_guard<std::mutex> lock(_statsPendingTextMutex);
            _statsPendingTextPosted = false;
        }
    }

    void handleStatsOverlayUpdateMessage() {
        {
            std::lock_guard<std::mutex> lock(_statsPendingTextMutex);
            _statsPendingTextPosted = false;
        }
        updateStatsOverlay(false);
    }

    static LRESULT CALLBACK MainWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        NearcastVideoRenderer* self = nullptr;
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = reinterpret_cast<NearcastVideoRenderer*>(create->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<NearcastVideoRenderer*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self == nullptr) {
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
        switch (message) {
        case WM_COMMAND:
            if (HIWORD(wParam) == BN_CLICKED) {
                switch (LOWORD(wParam)) {
                case kOverlayButtonOpenStreams:
                    self->requestOpenStreams();
                    return 0;
                case kOverlayButtonMute:
                    self->toggleMuteFromUi();
                    return 0;
                case kOverlayButtonMaxRestore:
                    self->toggleMaximizeRestore();
                    return 0;
                case kOverlayButtonStop:
                    if (self->isProductMode()) {
                        self->requestEndSession();
                    } else {
                        self->requestStopCasting();
                    }
                    return 0;
                default:
                    break;
                }
            }
            return 0;
        case WM_LBUTTONDOWN:
            self->beginSurfaceMouseDown(hwnd, POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_MOUSEMOVE:
            self->updateSurfaceDrag(hwnd, POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_LBUTTONUP:
            self->finishSurfaceMouseUp(hwnd, POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        case WM_SIZE:
            self->resizeChild();
            if (self->_backend == RenderBackend::MfD3d11) {
                std::lock_guard<std::mutex> presenterLock(self->_presenterMutex);
                self->_presenter.resize();
            }
            return 0;
        case WM_SETTINGCHANGE:
            if (lParam == 0 ||
                std::wcscmp(reinterpret_cast<const wchar_t*>(lParam),
                            L"ImmersiveColorSet") == 0) {
                nearcast::ui::ApplyCurrentThemeIcon(hwnd);
            }
            return 0;
        case WM_THEMECHANGED:
            nearcast::ui::ApplyCurrentThemeIcon(hwnd);
            return 0;
        case WM_TIMER:
            if (wParam == kClearRaiseTopmostTimerId) {
                self->clearRaiseTopmost(hwnd);
                return 0;
            }
            if (wParam == kFpsTimerId) {
                self->updateStatsOverlay(true);
                return 0;
            }
            return DefWindowProcW(hwnd, message, wParam, lParam);
        case kUpdateMutedMessage:
            self->_muted.store(wParam != 0);
            self->_controls.updateMuted(wParam != 0);
            return 0;
        case kUpdateOverlayModeMessage:
            self->_overlayMode.store(static_cast<OverlayMode>(wParam));
            self->_controls.setMode(static_cast<OverlayMode>(wParam));
            self->resizeChild();
            return 0;
        case kRaiseWindowOnceMessage:
            self->raiseWindowOnce(hwnd);
            return 0;
        case kShowWindowMessage:
            self->showWindowNow(hwnd);
            return 0;
        case kUpdateStatsOverlayMessage:
            self->handleStatsOverlayUpdateMessage();
            return 0;
        case kCloseWindowMessage:
            DestroyWindow(hwnd);
            return 0;
        case kHideWindowMessage:
            self->clearRaiseTopmost(hwnd);
            ShowWindow(hwnd, SW_HIDE);
            self->_windowShown.store(false);
            return 0;
        case WM_GETMINMAXINFO:
            if (lParam != 0) {
                auto* minMaxInfo = reinterpret_cast<MINMAXINFO*>(lParam);
                minMaxInfo->ptMinTrackSize.x = 480;
                minMaxInfo->ptMinTrackSize.y = 270;
                HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO monitorInfo{};
                monitorInfo.cbSize = sizeof(monitorInfo);
                if (GetMonitorInfoW(monitor, &monitorInfo)) {
                    minMaxInfo->ptMaxPosition.x = monitorInfo.rcMonitor.left;
                    minMaxInfo->ptMaxPosition.y = monitorInfo.rcMonitor.top;
                    minMaxInfo->ptMaxSize.x =
                        monitorInfo.rcMonitor.right - monitorInfo.rcMonitor.left;
                    minMaxInfo->ptMaxSize.y =
                        monitorInfo.rcMonitor.bottom - monitorInfo.rcMonitor.top;
                }
            }
            return 0;
        case WM_NCHITTEST:
            return self->hitTestBorderlessWindow(hwnd, POINT{GET_X_LPARAM(lParam),
                                                             GET_Y_LPARAM(lParam)});
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                if (IsZoomed(hwnd)) {
                    ShowWindow(hwnd, SW_RESTORE);
                    self->_controls.updateMaximized(false);
                } else {
                    if (self->isProductMode()) {
                        self->requestEndSession();
                    } else {
                        self->requestStopCasting();
                    }
                }
                return 0;
            }
            return DefWindowProcW(hwnd, message, wParam, lParam);
        case WM_CLOSE:
            if (self->_backend == RenderBackend::GstreamerD3d11) {
                // GstVideoOverlay retains the child HWND until the shared
                // pipeline reaches NULL. Treat a user close as product intent
                // and hide the existing window; MediaRenderHost::stop owns the
                // final DestroyWindow after Gst teardown.
                if (self->isProductMode()) {
                    self->requestEndSession();
                } else {
                    self->requestStopCasting();
                }
                self->_backendPresentationEnabled.store(false);
                self->_hasPresentedVideo.store(false);
                self->clearRaiseTopmost(hwnd);
                ShowWindow(hwnd, SW_HIDE);
                self->_windowShown.store(false);
                return 0;
            }
            if (self->isProductMode()) {
                self->requestEndSession();
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY: {
            KillTimer(hwnd, kClearRaiseTopmostTimerId);
            KillTimer(hwnd, kFpsTimerId);
            std::lock_guard<std::mutex> lock(self->_mutex);
            self->_mainHwnd = nullptr;
            self->_videoHwnd = nullptr;
            self->_windowReady = false;
        }
            self->_running.store(false);
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
    }

    static LRESULT CALLBACK VideoWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        NearcastVideoRenderer* self = nullptr;
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = reinterpret_cast<NearcastVideoRenderer*>(create->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<NearcastVideoRenderer*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self == nullptr) {
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
        switch (message) {
        case WM_TIMER:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_PAINT:
            self->paint(hwnd);
            return 0;
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        default:
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
    }

    void windowThread() {
        const wchar_t mainClass[] = L"NearCastRenderWindow";
        const wchar_t videoClass[] = L"NearCastVideoWindow";
        HINSTANCE instance = GetModuleHandleW(nullptr);

        WNDCLASSW mainWindowClass = {};
        mainWindowClass.lpfnWndProc = &NearcastVideoRenderer::MainWindowProc;
        mainWindowClass.hInstance = instance;
        mainWindowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
        mainWindowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        mainWindowClass.hIcon = nearcast::ui::LoadCurrentThemeIcon(
            instance, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
        mainWindowClass.lpszClassName = mainClass;
        RegisterClassW(&mainWindowClass);

        WNDCLASSW videoWindowClass = {};
        videoWindowClass.lpfnWndProc = &NearcastVideoRenderer::VideoWindowProc;
        videoWindowClass.hInstance = instance;
        videoWindowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
        videoWindowClass.hbrBackground = reinterpret_cast<HBRUSH>(BLACK_BRUSH);
        videoWindowClass.lpszClassName = videoClass;
        RegisterClassW(&videoWindowClass);

        HWND mainHwnd = CreateWindowExW(WS_EX_APPWINDOW,
                                        mainClass,
                                        L"NearCast Receiver",
                                        WS_POPUP | WS_CLIPCHILDREN,
                                        CW_USEDEFAULT,
                                        CW_USEDEFAULT,
                                        960,
                                        540,
                                        nullptr,
                                        nullptr,
                                        instance,
                                        this);
        if (mainHwnd == nullptr) {
            std::lock_guard<std::mutex> lock(_mutex);
            _running.store(false);
            _readyCv.notify_all();
            return;
        }
        nearcast::ui::ApplyCurrentThemeIcon(mainHwnd);
        HWND videoHwnd = CreateWindowExW(0,
                                         videoClass,
                                         L"",
                                         WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                                         0,
                                         0,
                                         960,
                                         540,
                                         mainHwnd,
                                         nullptr,
                                         instance,
                                         this);
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _mainHwnd = mainHwnd;
            _videoHwnd = videoHwnd;
            _windowReady = videoHwnd != nullptr;
            if (_statusText.empty()) {
                _statusText = _backend == RenderBackend::SelfTest
                                  ? "NearCast self-test"
                                  : "NearCast waiting for SPS/keyframe...";
            }
        }
        _readyCv.notify_all();
        if (videoHwnd == nullptr) {
            DestroyWindow(mainHwnd);
            return;
        }

        if (_backend == RenderBackend::SelfTest) {
            SetTimer(videoHwnd, kSelfTestTimerId, 33, nullptr);
        }
        if (_overlayEnabled) {
            if (!_controls.create(mainHwnd, instance)) {
                logLine(_log, "renderer overlay: controls window creation failed");
            } else {
                _controls.setMode(_overlayMode.load());
                _controls.updateMuted(_muted.load());
            }
            if (_showStatsOverlay) {
                if (!_stats.create(mainHwnd, instance)) {
                    logLine(_log, "renderer overlay: stats window creation failed");
                }
                _stats.setVisible(_statsVisible.load());
                _statsBaselineResetRequested.store(true);
                SetTimer(mainHwnd, kFpsTimerId, 1000, nullptr);
            }
        }
        resizeChild();
        if (_deferShowUntilFirstPresent) {
            logLine(_log, "renderer init: deferring Win32 window show until first present");
        } else {
            showWindowNow(mainHwnd);
        }
        logLine(_log, "renderer init: Win32 main/video child windows ready");

        MSG message = {};
        while (_running.load() && GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (videoHwnd != nullptr && _backend == RenderBackend::SelfTest) {
            KillTimer(videoHwnd, kSelfTestTimerId);
        }
    }

    void resizeChild() {
        HWND mainHwnd = nullptr;
        HWND videoHwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            mainHwnd = _mainHwnd;
            videoHwnd = _videoHwnd;
        }
        if (mainHwnd == nullptr || videoHwnd == nullptr) {
            return;
        }
        RECT rect = {};
        GetClientRect(mainHwnd, &rect);
        MoveWindow(videoHwnd, 0, 0, rect.right - rect.left, rect.bottom - rect.top, TRUE);
        if (_overlayEnabled) {
            _controls.layout(rect);
            _controls.updateMaximized(IsZoomed(mainHwnd));
            if (_showStatsOverlay) {
                _stats.layout();
            }
        }
    }

    LRESULT hitTestBorderlessWindow(HWND hwnd, POINT screenPoint) const {
        if (_startFullscreen || IsZoomed(hwnd)) {
            return HTCLIENT;
        }
        POINT clientPoint = screenPoint;
        ScreenToClient(hwnd, &clientPoint);
        if (pointInTopLeftStatsHotZone(hwnd, clientPoint) ||
            (isProductMode() && pointInTopRightDebugHotZone(hwnd, clientPoint))) {
            return HTCLIENT;
        }
        RECT window{};
        GetWindowRect(hwnd, &window);
        constexpr int border = 8;
        const bool left = screenPoint.x >= window.left && screenPoint.x < window.left + border;
        const bool right = screenPoint.x <= window.right && screenPoint.x > window.right - border;
        const bool top = screenPoint.y >= window.top && screenPoint.y < window.top + border;
        const bool bottom =
            screenPoint.y <= window.bottom && screenPoint.y > window.bottom - border;
        if (top && left) {
            return HTTOPLEFT;
        }
        if (top && right) {
            return HTTOPRIGHT;
        }
        if (bottom && left) {
            return HTBOTTOMLEFT;
        }
        if (bottom && right) {
            return HTBOTTOMRIGHT;
        }
        if (left) {
            return HTLEFT;
        }
        if (right) {
            return HTRIGHT;
        }
        if (top) {
            return HTTOP;
        }
        if (bottom) {
            return HTBOTTOM;
        }
        return HTCLIENT;
    }

    void paint(HWND hwnd) {
        PAINTSTRUCT paintStruct = {};
        HDC dc = BeginPaint(hwnd, &paintStruct);
        RECT client = {};
        GetClientRect(hwnd, &client);
        if (_backend != RenderBackend::SelfTest && _hasPresentedVideo.load()) {
            EndPaint(hwnd, &paintStruct);
            return;
        }

        if (_backend == RenderBackend::SelfTest) {
            ScopedGdiObject black(CreateSolidBrush(RGB(8, 10, 12)));
            FillRect(dc, &client, static_cast<HBRUSH>(black.object));
            const COLORREF colors[] = {
                RGB(240, 50, 70),
                RGB(250, 190, 40),
                RGB(80, 210, 120),
                RGB(40, 190, 230),
                RGB(80, 110, 240),
                RGB(220, 90, 230),
            };
            const int width = std::max(1, static_cast<int>(client.right - client.left));
            const int height = std::max(1, static_cast<int>(client.bottom - client.top));
            const int barWidth = std::max(1, width / static_cast<int>(std::size(colors)));
            const auto phase = static_cast<int>((GetTickCount64() / 250) % std::size(colors));
            for (int i = 0; i < static_cast<int>(std::size(colors)); ++i) {
                RECT bar = {i * barWidth, 0, i == 5 ? width : (i + 1) * barWidth, height};
                HBRUSH brush = CreateSolidBrush(colors[(i + phase) % std::size(colors)]);
                FillRect(dc, &bar, brush);
                DeleteObject(brush);
            }
            std::string text;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                text = _statusText;
            }
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(245, 248, 250));
            RECT textRect = client;
            textRect.left += 20;
            textRect.top += 20;
            textRect.right -= 20;
            textRect.bottom -= 20;
            const auto wide = widen(text);
            DrawTextW(dc, wide.c_str(), -1, &textRect, DT_LEFT | DT_TOP | DT_WORDBREAK);
        } else {
            if (!_showIdleStatusScreen) {
                ScopedGdiObject background(CreateSolidBrush(RGB(0, 0, 0)));
                FillRect(dc, &client, static_cast<HBRUSH>(background.object));
                EndPaint(hwnd, &paintStruct);
                return;
            }
            std::string text;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                text = _statusText;
            }
            drawReceiverIdleScreen(dc, client, text);
        }
        EndPaint(hwnd, &paintStruct);
    }

    LogFn _log;
    RenderBackend _backend = RenderBackend::None;
    H264FeedMode _feedMode = H264FeedMode::StreamChunk;
    std::atomic_bool _running{false};
    std::atomic_bool _hasPresentedVideo{false};
    // A close/hide fence prevents an already-dispatched Presented callback
    // from making the persistent Gst HWND visible again. The next matching
    // video Open explicitly re-arms presentation.
    std::atomic_bool _backendPresentationEnabled{false};
    std::atomic_bool _windowShown{false};
    std::atomic_bool _stopCastingRequested{false};
    std::atomic_bool _endSessionRequested{false};
    std::atomic_bool _openStreamsRequested{false};
    std::atomic_bool _muted{false};
    std::atomic<OverlayMode> _overlayMode{OverlayMode::Product};
    std::thread _thread;
    mutable std::mutex _mutex;
    std::condition_variable _readyCv;
    HWND _mainHwnd = nullptr;
    HWND _videoHwnd = nullptr;
    bool _windowReady = false;
    std::string _statusText;
    bool _overlayEnabled = true;
    bool _showStatsOverlay = true;
    bool _showIdleStatusScreen = true;
    bool _startFullscreen = false;
    bool _deferShowUntilFirstPresent = false;
    bool _allowSurfaceDoubleClickFullscreen = true;
    bool _traceMediaFrames = false;
    std::atomic<std::uint32_t> _maxPresentFps{0};
    std::uint64_t _nextPresentCursorUs = 0;
    OverlayControls _controls;
    StatsOverlay _stats;
    std::mutex _statsTextMutex;
    std::string _statsOverlayExtraText;
    std::mutex _statsPendingTextMutex;
    bool _statsPendingTextPosted = false;
    std::function<bool()> _toggleMuted;
    std::function<bool()> _isMuted;
    std::function<void(OverlayMode)> _onOverlayModeChanged;
    struct OverlayRateSample {
        ULONGLONG tick = 0;
        std::uint64_t accessUnits = 0;
        std::uint64_t decoded = 0;
        std::uint64_t presented = 0;
    };
    std::deque<OverlayRateSample> _overlayRateSamples;
    double _lastOverlayInputFps = 0.0;
    double _lastOverlayDecodedFps = 0.0;
    double _lastOverlayPresentFps = 0.0;
    std::atomic_bool _statsBaselineResetRequested{false};
    std::atomic_bool _statsVisible{false};
    struct SurfaceClick {
        POINT point{};
        ULONGLONG time = 0;
    };
    SurfaceClick _lastSurfaceClick{};
    bool _hasLastSurfaceClick = false;
    std::deque<ULONGLONG> _hotCornerClickTimes;
    std::deque<ULONGLONG> _statsHotCornerClickTimes;
    bool _surfaceMouseDown = false;
    bool _surfaceMouseMoved = false;
    POINT _surfaceDownScreen{};
    RECT _surfaceDownWindowRect{};

    mutable std::mutex _streamMutex;
    BackendOverlaySnapshot _backendOverlayStats;
    EncodedStreamKey _streamKey;
    std::uint32_t _streamId = 0;
    std::uint32_t _width = 0;
    std::uint32_t _height = 0;
    bool _firstChunkLogged = false;
    bool _firstDecodedLogged = false;
    std::atomic_bool _firstPresentLogged{false};
    bool _waitingLogged = false;
    bool _mediaDiagnostics = false;
    std::uint64_t _videoChunkCount = 0;
    std::uint64_t _accessUnitCount = 0;
    std::uint64_t _decodedSampleCount = 0;
    std::uint64_t _presentSkippedCount = 0;
    std::deque<std::uint64_t> _keyframeCursors;
    std::uint64_t _keyframeCount = 0;
    std::uint64_t _lastKeyframeBytes = 0;
    std::uint64_t _maxKeyframeBytes = 0;
    std::uint64_t _lastKeyframeIntervalMs = 0;
    std::uint64_t _maxKeyframeIntervalMs = 0;
    std::uint64_t _lastKeyframeCursor = 0;
    bool _hasLastKeyframeCursor = false;
    std::uint32_t _lastLoggedSpsWidth = 0;
    std::uint32_t _lastLoggedSpsHeight = 0;
    std::uint32_t _lastLoggedSpsCodedWidth = 0;
    std::uint32_t _lastLoggedSpsCodedHeight = 0;
    std::atomic<std::uint64_t> _presentCount{0};
    VideoPipelineDebugWindow _videoPipelineDebug;
    H264AccessUnitAssembler _assembler;
    D3DVideoPresenter _presenter;
    H264MftDecoder _decoder;
    bool _retryRecoveryAuAfterFlush = false;
    bool _recoveryAuRebuildAttempted = false;
    // DXGI/video-context objects are used by both the window thread (resize)
    // and the presentation worker.  Keep those calls serialized while the
    // decoder remains protected by _streamMutex.
    mutable std::mutex _presenterMutex;
    mutable std::mutex _presentationMutex;
    std::condition_variable _presentationCv;
    std::thread _presentationThread;
    std::deque<PendingDecodedSample> _presentationQueue;
    std::atomic<bool> _presentationStop{false};
    std::uint32_t _decodedQueueCapacity = 2;
    std::atomic<std::uint64_t> _presentationGeneration{0};
    std::uint64_t _decodedFramesDropped = 0;
    std::uint64_t _presentBusyDrops = 0;
    std::deque<TimedLatencySample> _decodeTimingSamples;
    std::deque<TimedLatencySample> _presentTimingSamples;
    std::deque<TimedLatencySample> _presentIntervalSamples;
    std::chrono::steady_clock::time_point _lastPresentAt{};
};
