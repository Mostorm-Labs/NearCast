class NearcastAudioRenderer {
public:
    explicit NearcastAudioRenderer(LogFn log) : _log(std::move(log)), _wasapi(_log), _decoder(_log) {}

    void setTraceMediaFrames(bool enabled) {
        _traceMediaFrames = enabled;
    }

    void setMediaDiagnostics(bool enabled) {
        _mediaDiagnostics = enabled;
        _wasapi.setMediaDiagnostics(enabled);
    }

    bool start(bool muted) {
        _muted.store(muted);
        _wasapi.setMuted(muted);
        logLine(_log, std::string("renderer init: audio ") + (muted ? "start muted" : "unmuted"));
        return true;
    }

    void stop() {
        std::lock_guard<std::mutex> lock(_mutex);
        _parser.reset();
        _decoder.reset();
        _wasapi.stop();
        _streamId = 0;
        _streamKey = {};
        _mutedFrameSkipLogged = false;
        _mutedFramesSkipped = 0;
    }

    void setMuted(bool muted) {
        _wasapi.setMuted(muted);
        const bool previous = _muted.exchange(muted);
        if (muted && !previous) {
            std::lock_guard<std::mutex> lock(_mutex);
            _decoder.reset();
            _decoderDisabled = false;
            _wasapi.stop();
            _mutedFrameSkipLogged = false;
        }
    }

    void setAudioDelayMs(std::uint32_t delayMs) {
        std::lock_guard<std::mutex> lock(_mutex);
        _wasapi.setAudioDelayMs(delayMs);
    }

    std::uint32_t audioDelayMs() const {
        return _wasapi.audioDelayMs();
    }

    AudioDelayBufferStats audioDelayBufferStats() const {
        std::lock_guard<std::mutex> lock(_mutex);
        return _wasapi.audioDelayBufferStats();
    }

    AudioPlaybackClockStats audioPlaybackClockStats() const {
        std::lock_guard<std::mutex> lock(_mutex);
        return _wasapi.audioPlaybackClockStats();
    }

    void resetPipeline(std::uint32_t streamId, std::string_view reason) {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_streamId == 0 || _streamId != streamId) {
            return;
        }
        _parser.reset();
        _decoder.reset();
        _wasapi.stop();
        _firstFrameLogged = false;
        _decoderDisabled = false;
        _pcmChunkCount = 0;
        _pcmBytes = 0;
        _mutedFrameSkipLogged = false;
        _mutedFramesSkipped = 0;
        _audioTimelineDebug = {};
        logLine(_log,
                "renderer audio pipeline reset streamId=" + toHexU32(streamId) +
                    " reason=" + std::string(reason));
    }

    void onStreamOpened(const MediaStreamInfo& info) {
        if (info.kind != MediaKind::Audio) {
            return;
        }
        std::lock_guard<std::mutex> lock(_mutex);
        // A replacement Open may supersede a queued Close while the audio
        // worker is returning from a slow sink.  Reset the endpoint here as
        // well so submitted-frame counters, delay backlog and the playback
        // cursor anchor can never leak across stream generations.
        _wasapi.stop();
        _streamId = info.key.streamId;
        _streamKey = info.key;
        _overrideSampleRate = info.sampleRate;
        _overrideChannels = info.channels;
        _parser.reset();
        _decoder.reset();
        _firstFrameLogged = false;
        _decoderDisabled = false;
        _pcmChunkCount = 0;
        _pcmBytes = 0;
        _mutedFrameSkipLogged = false;
        _mutedFramesSkipped = 0;
        _audioTimelineDebug = {};
        std::ostringstream out;
        out << "renderer init: audio stream opened streamId=" << toHexU32(info.key.streamId)
            << " codec=" << info.codec << " sampleRate=" << info.sampleRate
            << " channels=" << info.channels;
        logLine(_log, out.str());
    }

    void onStreamChunk(const StreamPayload& stream) {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_streamId == 0 ||
            stream.key.sessionId != _streamKey.sessionId ||
            stream.key.streamId != _streamKey.streamId ||
            stream.key.generation != _streamKey.generation) {
            return;
        }
        auto frames = _parser.push(stream.data);
        if (_mediaDiagnostics) {
            noteAudioPacketForDebug(stream, frames.size());
        }
        for (auto frame : frames) {
            const auto headerSampleRate = frame.config.sampleRate;
            const auto headerChannels = frame.config.channels;
            if (_overrideSampleRate != 0 && _overrideSampleRate != frame.config.sampleRate) {
                if (auto index = aacSampleRateIndex(_overrideSampleRate)) {
                    frame.config.sampleRate = _overrideSampleRate;
                    frame.config.samplingIndex = *index;
                }
            }
            if (_overrideChannels != 0 && _overrideChannels != frame.config.channels) {
                frame.config.channels = _overrideChannels;
                frame.config.channelConfig = _overrideChannels;
            }
            if (!_firstFrameLogged) {
                _firstFrameLogged = true;
                logLine(_log,
                        "first audio frame streamId=" + toHexU32(stream.key.streamId) +
                            " adtsSampleRate=" + std::to_string(headerSampleRate) +
                            " adtsChannels=" + std::to_string(headerChannels) +
                            " decodeSampleRate=" + std::to_string(frame.config.sampleRate) +
                            " decodeChannels=" + std::to_string(frame.config.channels) +
                            " adtsBytes=" + std::to_string(frame.bytes.size()) +
                            " rawBytes=" +
                            std::to_string(frame.bytes.size() > frame.headerSize
                                               ? frame.bytes.size() - frame.headerSize
                                               : 0));
            }
            if (_decoderDisabled) {
                continue;
            }
            if (_muted.load()) {
                ++_mutedFramesSkipped;
                if (!_mutedFrameSkipLogged) {
                    _mutedFrameSkipLogged = true;
                    logLine(_log,
                            "renderer audio muted; skipping AAC decode and WASAPI writes");
                }
                continue;
            }
            if (_mutedFramesSkipped != 0) {
                logLine(_log,
                        "renderer audio unmuted; resuming AAC decode after skippedFrames=" +
                            std::to_string(_mutedFramesSkipped));
                _mutedFramesSkipped = 0;
                _mutedFrameSkipLogged = false;
                _decoder.reset();
            }
            if (!_wasapi.initialize()) {
                return;
            }
            auto* mixFormat = _wasapi.mixFormat();
            if (mixFormat == nullptr) {
                return;
            }
            if (!_decoder.initialize(frame.config, *mixFormat)) {
                _decoderDisabled = true;
                logLine(_log,
                        "AAC decoder disabled for current audio stream after init failure");
                return;
            }
            const Byte* inputData = frame.bytes.data();
            std::size_t inputSize = frame.bytes.size();
            if (!_decoder.expectsFullAdtsFrames()) {
                if (frame.bytes.size() <= frame.headerSize) {
                    continue;
                }
                inputData = frame.bytes.data() + frame.headerSize;
                inputSize = frame.bytes.size() - frame.headerSize;
            }
            if (inputSize == 0) {
                continue;
            }
            const auto cursor = (stream.sourceTimestampValid || stream.sourceTimestampUs != 0)
                ? stream.sourceTimestampUs
                : stream.cursor;
            _decoder.processFrame(
                inputData,
                inputSize,
                cursor,
                [this, cursor](const Byte* data, std::size_t size, const PcmFormat& format) {
                    ++_pcmChunkCount;
                    _pcmBytes += size;
                    if (_mediaDiagnostics) {
                        noteAudioPcmForDebug(size, format);
                    }
                    if (_traceMediaFrames && (_pcmChunkCount == 1 || (_pcmChunkCount % 100) == 0)) {
                        logLine(_log,
                                "audio PCM chunk index=" + std::to_string(_pcmChunkCount) +
                                    " bytes=" + std::to_string(size) +
                                    " format=" + describePcmFormat(format) +
                                    " totalBytes=" + std::to_string(_pcmBytes));
                    }
                    _wasapi.writePcmConverted(data, size, format, cursor);
                });
        }
        if (_mediaDiagnostics) {
            logAudioTimelineDebugIfDue();
        }
    }

    void onStreamClosed(MediaKind kind, const EncodedStreamKey& streamKey) {
        if (kind != MediaKind::Audio) {
            return;
        }
        std::lock_guard<std::mutex> lock(_mutex);
        if (_streamKey.sessionId == streamKey.sessionId &&
            _streamKey.streamId == streamKey.streamId &&
            _streamKey.generation == streamKey.generation) {
            logLine(_log, "renderer audio stream closed streamId=" +
                toHexU32(streamKey.streamId) + " generation=" +
                std::to_string(streamKey.generation));
            _parser.reset();
            _decoder.reset();
            _wasapi.stop();
            _streamId = 0;
            _streamKey = {};
            _overrideSampleRate = 0;
            _overrideChannels = 0;
            _decoderDisabled = false;
            _mutedFrameSkipLogged = false;
            _mutedFramesSkipped = 0;
            _audioTimelineDebug = {};
        }
    }

    void onStreamClosed(MediaKind kind, std::uint32_t streamId) {
        if (kind != MediaKind::Audio) {
            return;
        }
        EncodedStreamKey activeKey;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (_streamId != streamId) {
                return;
            }
            activeKey = _streamKey;
        }
        onStreamClosed(kind, activeKey);
    }

private:
    struct AudioTimelineDebugWindow {
        bool initialized = false;
        std::chrono::steady_clock::time_point tick;
        std::uint64_t packets = 0;
        std::uint64_t streamBytes = 0;
        std::uint64_t adtsFrames = 0;
        std::uint64_t adtsFrameBytes = 0;
        std::uint64_t zeroFramePackets = 0;
        std::uint64_t seqGaps = 0;
        std::uint64_t seqGapPackets = 0;
        std::uint64_t cursorBackwards = 0;
        std::uint64_t pcmChunks = 0;
        std::uint64_t pcmFrames = 0;
        std::uint64_t pcmBytes = 0;
        std::uint64_t firstSeq = 0;
        std::uint64_t lastSeq = 0;
        std::uint64_t previousSeq = 0;
        std::uint64_t firstCursor = 0;
        std::uint64_t lastCursor = 0;
        std::uint64_t previousCursor = 0;
        std::uint64_t minFramesPerPacket = 0;
        std::uint64_t maxFramesPerPacket = 0;
        std::uint32_t adtsSampleRate = 0;
        std::uint32_t pcmSampleRate = 0;
    };

    static double perPacketAverage(std::uint64_t count, std::uint64_t packets) {
        if (packets == 0) {
            return 0.0;
        }
        return static_cast<double>(count) / static_cast<double>(packets);
    }

    static std::uint64_t framesToUs(std::uint64_t frames, std::uint32_t sampleRate) {
        if (sampleRate == 0) {
            return 0;
        }
        return (frames * 1000000ULL) / sampleRate;
    }

    void noteAudioPacketForDebug(const StreamPayload& stream, std::size_t adtsFrameCount) {
        auto& debug = _audioTimelineDebug;
        const auto now = std::chrono::steady_clock::now();
        const auto sourceTimestampUs = (stream.sourceTimestampValid || stream.sourceTimestampUs != 0)
            ? stream.sourceTimestampUs
            : stream.cursor;
        if (!debug.initialized) {
            debug.initialized = true;
            debug.tick = now;
            debug.firstSeq = stream.seqId;
            debug.previousSeq = stream.seqId;
            debug.firstCursor = sourceTimestampUs;
            debug.previousCursor = sourceTimestampUs;
            debug.minFramesPerPacket = static_cast<std::uint64_t>(adtsFrameCount);
        } else {
            const auto seqStep =
                static_cast<std::uint32_t>(stream.seqId - static_cast<std::uint32_t>(debug.previousSeq));
            if (seqStep != 1U) {
                ++debug.seqGapPackets;
                if (seqStep > 1U) {
                    debug.seqGaps += static_cast<std::uint64_t>(seqStep - 1U);
                }
            }
            if (sourceTimestampUs < debug.previousCursor) {
                ++debug.cursorBackwards;
            }
        }
        debug.lastSeq = stream.seqId;
        debug.previousSeq = stream.seqId;
        debug.lastCursor = sourceTimestampUs;
        debug.previousCursor = sourceTimestampUs;
        ++debug.packets;
        debug.streamBytes += stream.data.size();
        debug.adtsFrames += static_cast<std::uint64_t>(adtsFrameCount);
        if (adtsFrameCount == 0) {
            ++debug.zeroFramePackets;
        }
        if (debug.packets == 1) {
            debug.minFramesPerPacket = static_cast<std::uint64_t>(adtsFrameCount);
            debug.maxFramesPerPacket = static_cast<std::uint64_t>(adtsFrameCount);
        } else {
            debug.minFramesPerPacket =
                std::min<std::uint64_t>(debug.minFramesPerPacket, adtsFrameCount);
            debug.maxFramesPerPacket =
                std::max<std::uint64_t>(debug.maxFramesPerPacket, adtsFrameCount);
        }
    }

    void noteAudioPcmForDebug(std::size_t size, const PcmFormat& format) {
        auto& debug = _audioTimelineDebug;
        ++debug.pcmChunks;
        debug.pcmBytes += size;
        if (format.blockAlign != 0) {
            debug.pcmFrames += size / format.blockAlign;
        }
        if (format.sampleRate != 0) {
            debug.pcmSampleRate = format.sampleRate;
        }
    }

    void logAudioTimelineDebugIfDue() {
        auto& debug = _audioTimelineDebug;
        if (!debug.initialized) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        const auto elapsedMs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - debug.tick).count());
        if (elapsedMs < 5000) {
            return;
        }

        const auto sampleRate =
            debug.pcmSampleRate != 0
                ? debug.pcmSampleRate
                : (_overrideSampleRate != 0 ? _overrideSampleRate : 48000U);
        const auto seqDelta =
            static_cast<std::uint32_t>(static_cast<std::uint32_t>(debug.lastSeq) -
                                       static_cast<std::uint32_t>(debug.firstSeq));
        const auto cursorDeltaUs =
            debug.lastCursor >= debug.firstCursor ? debug.lastCursor - debug.firstCursor : 0;
        const auto expectedBySeqUs = framesToUs(static_cast<std::uint64_t>(seqDelta) * 1024ULL,
                                                sampleRate);
        const auto expectedByAdtsUs = framesToUs(debug.adtsFrames * 1024ULL, sampleRate);
        const auto pcmDurationUs = framesToUs(debug.pcmFrames, sampleRate);
        const auto seqVsCursorUs =
            static_cast<std::int64_t>(cursorDeltaUs) - static_cast<std::int64_t>(expectedBySeqUs);
        const auto pcmVsAdtsUs =
            static_cast<std::int64_t>(pcmDurationUs) - static_cast<std::int64_t>(expectedByAdtsUs);

        std::ostringstream out;
        out << std::fixed << std::setprecision(2)
            << "renderer debug audio timeline windowMs=" << elapsedMs
            << " packets=" << debug.packets
            << " packetsPerSec="
            << (elapsedMs == 0 ? 0.0
                               : static_cast<double>(debug.packets) * 1000.0 /
                                     static_cast<double>(elapsedMs))
            << " seqDelta=" << seqDelta
            << " seqGapPackets=" << debug.seqGapPackets
            << " seqGaps=" << debug.seqGaps
            << " cursorDeltaUs=" << cursorDeltaUs
            << " expectedBySeqUs=" << expectedBySeqUs
            << " seqVsCursorUs=" << seqVsCursorUs
            << " adtsFrames=" << debug.adtsFrames
            << " adtsFramesPerPacketAvg="
            << perPacketAverage(debug.adtsFrames, debug.packets)
            << " adtsFramesPerPacketMin=" << debug.minFramesPerPacket
            << " adtsFramesPerPacketMax=" << debug.maxFramesPerPacket
            << " zeroFramePackets=" << debug.zeroFramePackets
            << " expectedByAdtsUs=" << expectedByAdtsUs
            << " pcmChunks=" << debug.pcmChunks
            << " pcmFrames=" << debug.pcmFrames
            << " pcmDurationUs=" << pcmDurationUs
            << " pcmVsAdtsUs=" << pcmVsAdtsUs
            << " streamBytes=" << debug.streamBytes
            << " pcmBytes=" << debug.pcmBytes
            << " cursorBackwards=" << debug.cursorBackwards
            << " sampleRate=" << sampleRate;
        logLine(_log, out.str());

        debug = {};
    }

    LogFn _log;
    mutable std::mutex _mutex;
    std::atomic_bool _muted{false};
    std::uint32_t _streamId = 0;
    EncodedStreamKey _streamKey;
    std::uint32_t _overrideSampleRate = 0;
    std::uint32_t _overrideChannels = 0;
    bool _firstFrameLogged = false;
    bool _decoderDisabled = false;
    bool _mutedFrameSkipLogged = false;
    bool _traceMediaFrames = false;
    bool _mediaDiagnostics = false;
    std::uint64_t _pcmChunkCount = 0;
    std::uint64_t _pcmBytes = 0;
    std::uint64_t _mutedFramesSkipped = 0;
    AudioTimelineDebugWindow _audioTimelineDebug;
    AdtsParser _parser;
    WasapiRenderer _wasapi;
    AacMftDecoder _decoder;
};
