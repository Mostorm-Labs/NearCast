#include "media/MediaCore.h"

#include "media/AudioTimeline.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <iterator>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace media_core_h264 {
using Byte = nearcast::media::EncodedMediaByte;
using Bytes = nearcast::media::EncodedMediaBytes;
#include "media/render/win32/video/h264_bitstream.inc"
} // namespace media_core_h264

std::int64_t CursorDeltaUs(std::uint64_t cursor, std::uint64_t base)
{
    constexpr auto kMax = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (cursor >= base) {
        return static_cast<std::int64_t>(std::min(cursor - base, kMax));
    }
    return -static_cast<std::int64_t>(std::min(base - cursor, kMax));
}

bool ShouldLogFrameCount(std::uint64_t count)
{
    return count <= 50 || (count % 100) == 0;
}

const char* FlowModeName(MediaCoreFlowMode mode)
{
    switch (mode) {
    case MediaCoreFlowMode::Off:
        return "off";
    case MediaCoreFlowMode::Conservative:
        return "conservative";
    case MediaCoreFlowMode::Realtime:
        return "realtime";
    default:
        return "off";
    }
}

const char* AvSyncModeName(MediaCoreAvSyncMode mode)
{
    switch (mode) {
    case MediaCoreAvSyncMode::AudioMaster:
        return "audio-master";
    case MediaCoreAvSyncMode::Independent:
    default:
        return "independent";
    }
}

struct AssembledVideoFrame {
    nearcast::media::EncodedMediaChunk stream;
    std::size_t chunks = 0;
    std::uint32_t firstSeq = 0;
    std::uint32_t lastSeq = 0;
    media_core_h264::H264AccessUnit unit;
};

class CursorH264Assembler {
public:
    void reset()
    {
        pending_.reset();
        pendingChunks_ = 0;
        pendingFirstSeq_ = 0;
        pendingLastSeq_ = 0;
        orphanChunks_ = 0;
    }

    void setMaxPendingBytes(std::uint64_t bytes)
    {
        maxPendingBytes_ = bytes == 0 ? kDefaultMaxPendingBytes : bytes;
    }

    std::vector<AssembledVideoFrame> push(
        const nearcast::media::EncodedMediaChunk& stream)
    {
        std::vector<AssembledVideoFrame> ready;
        if (stream.data.empty()) {
            return ready;
        }

        if (pending_.has_value() &&
            (pending_->key.streamId != stream.key.streamId ||
             pending_->cursor != stream.cursor)) {
            flushPending(&ready);
        }

        if (!pending_.has_value()) {
            startPending(stream);
            return ready;
        }

        appendPending(stream);
        if (pending_->data.size() > maxPendingBytes_) {
            pending_.reset();
            pendingChunks_ = 0;
        }
        return ready;
    }

    std::vector<AssembledVideoFrame> flush()
    {
        std::vector<AssembledVideoFrame> ready;
        flushPending(&ready);
        return ready;
    }

    std::uint64_t orphanChunks() const
    {
        return orphanChunks_;
    }

private:
    void startPending(const nearcast::media::EncodedMediaChunk& stream)
    {
        const auto unit = media_core_h264::inspectH264AccessUnit(stream.data);
        if (unit.nalCount == 0) {
            ++orphanChunks_;
            return;
        }
        pending_ = stream;
        pendingChunks_ = 1;
        pendingFirstSeq_ = stream.seqId;
        pendingLastSeq_ = stream.seqId;
    }

    void appendPending(const nearcast::media::EncodedMediaChunk& stream)
    {
        pending_->data.insert(pending_->data.end(), stream.data.begin(), stream.data.end());
        ++pendingChunks_;
        pendingLastSeq_ = stream.seqId;
    }

    void flushPending(std::vector<AssembledVideoFrame>* ready)
    {
        if (!pending_.has_value()) {
            return;
        }
        auto unit = media_core_h264::inspectH264AccessUnit(pending_->data);
        if (unit.nalCount != 0) {
            AssembledVideoFrame frame;
            frame.stream = std::move(*pending_);
            frame.chunks = pendingChunks_;
            frame.firstSeq = pendingFirstSeq_;
            frame.lastSeq = pendingLastSeq_;
            frame.unit = std::move(unit);
            ready->push_back(std::move(frame));
        }
        pending_.reset();
        pendingChunks_ = 0;
    }

    static constexpr std::uint64_t kDefaultMaxPendingBytes = 8ULL * 1024ULL * 1024ULL;

    std::optional<nearcast::media::EncodedMediaChunk> pending_;
    std::size_t pendingChunks_ = 0;
    std::uint32_t pendingFirstSeq_ = 0;
    std::uint32_t pendingLastSeq_ = 0;
    std::uint64_t orphanChunks_ = 0;
    std::uint64_t maxPendingBytes_ = kDefaultMaxPendingBytes;
};

struct AudioTimelineState {
    static constexpr std::uint32_t kDefaultSampleRate = 48000;
    static constexpr std::uint64_t kSamplesPerPacket = 1024;
    static constexpr std::uint64_t kDriftWindowUs = 5ULL * 60ULL * 1000000ULL;

    void reset()
    {
        *this = {};
    }

    void open(std::uint32_t nextStreamId, std::uint32_t nextSampleRate)
    {
        reset();
        streamId = nextStreamId;
        sampleRate = nextSampleRate == 0 ? kDefaultSampleRate : nextSampleRate;
    }

    void close(std::uint32_t closingStreamId)
    {
        if (streamId == closingStreamId) {
            reset();
        }
    }

    std::uint64_t notePacket(const nearcast::media::EncodedMediaChunk& stream)
    {
        if (streamId != 0 && stream.key.streamId != streamId) {
            return lastMediaUs;
        }

        if (!active) {
            active = true;
            streamId = stream.key.streamId;
            firstSeq = stream.seqId;
            lastSeq = stream.seqId;
            lastExtendedSeq = 0;
            anchorCursorUs = stream.cursor;
            firstDriftMediaUs = stream.cursor;
            firstDriftCursorUs = stream.cursor;
        } else {
            lastExtendedSeq = nearcast::media::extendSeq32(stream.seqId, lastSeq, lastExtendedSeq);
            lastSeq = stream.seqId;
        }

        const auto ptsSamples = lastExtendedSeq * kSamplesPerPacket;
        const auto mediaUs = anchorCursorUs + nearcast::media::samplesToUs(ptsSamples, sampleRate);
        lastMediaUs = mediaUs;
        lastCursorUs = stream.cursor;
        updateDrift(mediaUs, stream.cursor);
        return mediaUs;
    }

    std::uint64_t mediaUsFromPlaybackFrames(std::uint64_t playedFrames, std::uint32_t playbackSampleRate) const
    {
        if (!active) {
            return 0;
        }
        return anchorCursorUs + nearcast::media::samplesToUs(
            playedFrames,
            playbackSampleRate == 0 ? sampleRate : playbackSampleRate);
    }

private:
    void updateDrift(std::uint64_t mediaUs, std::uint64_t cursorUs)
    {
        if (!hasDriftStart ||
            mediaUs < firstDriftMediaUs ||
            mediaUs - firstDriftMediaUs > kDriftWindowUs) {
            hasDriftStart = true;
            firstDriftMediaUs = mediaUs;
            firstDriftCursorUs = cursorUs;
            driftValid = false;
            driftPpm = 0.0;
            return;
        }

        const auto mediaDeltaUs = mediaUs - firstDriftMediaUs;
        if (mediaDeltaUs < 1000000ULL) {
            driftValid = false;
            driftPpm = 0.0;
            return;
        }

        const auto cursorDeltaUs = nearcast::media::deltaU64AsI64(cursorUs, firstDriftCursorUs);
        driftPpm = nearcast::media::driftPpm(cursorDeltaUs, mediaDeltaUs);
        driftValid = true;
    }

public:
    std::uint32_t streamId = 0;
    std::uint32_t sampleRate = kDefaultSampleRate;
    bool active = false;
    std::uint32_t firstSeq = 0;
    std::uint32_t lastSeq = 0;
    std::uint64_t lastExtendedSeq = 0;
    std::uint64_t anchorCursorUs = 0;
    std::uint64_t lastMediaUs = 0;
    std::uint64_t lastCursorUs = 0;
    bool hasDriftStart = false;
    std::uint64_t firstDriftMediaUs = 0;
    std::uint64_t firstDriftCursorUs = 0;
    bool driftValid = false;
    double driftPpm = 0.0;
};

} // namespace

struct MediaCore::Impl {
    explicit Impl(nearcast::media::EncodedMediaLogFn nextLog)
        : log(std::move(nextLog))
        , renderer(log)
    {
    }

    bool start(const nearcast::media::MediaRenderHostOptions& renderOptions,
               MediaCoreOptions coreOptions)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            options = coreOptions;
            workerStop = false;
            queue.clear();
            queuedVideoBytes = 0;
            videoAssembler.reset();
            videoAssembler.setMaxPendingBytes(options.maxVideoBytes);
            waitingForVideoKeyframe = false;
            clockMapped = false;
            stats = {};
            stats.avSyncMode = options.avSyncMode;
            assembledVideoFrames = 0;
            lastLoggedOrphanChunks = 0;
            hasLastKeyframeTime = false;
            firstAudioChunkLogged = false;
            audioTimeline.reset();
            decoderResetPending = false;
            catchUpRequested = false;
            catchUpRequestReason.clear();
            traceMediaFrames = renderOptions.traceMediaFrames;
            rendererAutoStartEnabled.store(true);
        }

        if (!renderer.start(renderOptions)) {
            return false;
        }

        worker = std::thread([this]() { videoWorker(); });
        return true;
    }

    void stop()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            workerStop = true;
            queue.clear();
            queuedVideoBytes = 0;
            videoAssembler.reset();
            lastLoggedOrphanChunks = 0;
            waitingForVideoKeyframe = false;
            clockMapped = false;
            hasLastKeyframeTime = false;
            decoderResetPending = false;
            catchUpRequested = false;
            catchUpRequestReason.clear();
        }
        cv.notify_all();
        if (worker.joinable()) {
            worker.join();
        }
        renderer.stop();
    }

    bool running() const
    {
        return renderer.running();
    }

    bool hasVideoWindow() const
    {
        return renderer.hasVideoWindow();
    }

    void flush()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            queue.clear();
            queuedVideoBytes = 0;
            videoAssembler.reset();
            lastLoggedOrphanChunks = 0;
            waitingForVideoKeyframe = false;
            clockMapped = false;
            hasLastKeyframeTime = false;
            decoderResetPending = false;
            catchUpRequested = false;
            catchUpRequestReason.clear();
            ++stats.flushes;
        }
        cv.notify_all();
    }

    MediaCoreStats currentStats() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        MediaCoreStats snapshot = stats;
        snapshot.avSyncMode = options.avSyncMode;
        snapshot.currentVideoQueueFrames = queue.size();
        snapshot.currentVideoQueueBytes = queuedVideoBytes;
        snapshot.waitingForVideoKeyframe = waitingForVideoKeyframe;
        const auto now = std::chrono::steady_clock::now();
        updateQueueTimingStatsLocked(snapshot, now);
        updateAudioPlaybackStatsLocked(snapshot);
        if (stats.hasVideoCursor) {
            snapshot.lastVideoAgeMs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now - lastVideoTime).count());
        }
        if (stats.hasAudioCursor) {
            snapshot.lastAudioAgeMs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now - lastAudioTime).count());
        }
        const auto audioDelay = renderer.audioDelayBufferStats();
        snapshot.audioDelayMs = audioDelay.audioDelayMs;
        snapshot.audioDelayBufferedBytes = audioDelay.bufferedBytes;
        snapshot.audioDelayBufferedMs = audioDelay.bufferedMs;
        snapshot.audioDelayActualMs = audioDelay.actualMs;
        snapshot.audioDelayTargetBytes = audioDelay.targetBytes;
        snapshot.audioDelayTargetMs = audioDelay.targetMs;
        snapshot.audioDelayBacklogBytes = audioDelay.backlogBytes;
        snapshot.audioDelayBacklogMs = audioDelay.backlogMs;
        snapshot.audioDelayMaxBufferedBytes = audioDelay.maxBufferedBytes;
        snapshot.audioDelayMaxBufferedMs = audioDelay.maxBufferedMs;
        snapshot.audioDelayQueueCapBytes = audioDelay.queueCapBytes;
        snapshot.audioDelayQueueCapMs = audioDelay.queueCapMs;
        snapshot.audioDelayMaxObservedBufferedBytes = audioDelay.maxObservedBufferedBytes;
        snapshot.audioDelayMaxObservedBufferedMs = audioDelay.maxObservedBufferedMs;
        snapshot.audioDelayTrimDrops = audioDelay.trimDrops;
        snapshot.audioDelayTrimmedBytes = audioDelay.trimmedBytes;
        snapshot.audioDelayPrimed = audioDelay.primed;
        snapshot.audioDelayBacklogActive = audioDelay.backlogActive;
        snapshot.audioWasapiOverflowActive = audioDelay.wasapiOverflowActive;
        snapshot.audioWasapiOverflowDropsTotal = audioDelay.wasapiOverflowDropsTotal;
        return snapshot;
    }

    void setStatusText(std::string text)
    {
        renderer.setStatusText(std::move(text));
    }

    void setStatsOverlayExtraText(std::string text)
    {
        renderer.setStatsOverlayExtraText(std::move(text));
    }

    void setMuted(bool muted)
    {
        renderer.setMuted(muted);
    }

    bool isMuted() const
    {
        return renderer.isMuted();
    }

    bool toggleMuted()
    {
        return renderer.toggleMuted();
    }

    bool consumeStopCastingRequested()
    {
        return renderer.consumeStopCastingRequested();
    }

    bool consumeEndSessionRequested()
    {
        return renderer.consumeEndSessionRequested();
    }

    bool consumeOpenStreamsRequested()
    {
        return renderer.consumeOpenStreamsRequested();
    }

    bool ensureRendererRunning()
    {
        return renderer.ensureRendererRunning();
    }

    void raiseWindowOnce()
    {
        renderer.raiseWindowOnce();
    }

    void setRendererAutoStartEnabled(bool enabled)
    {
        const bool previous = rendererAutoStartEnabled.exchange(enabled);
        if (previous != enabled) {
            logLine(std::string("MediaCore renderer auto-start ") + (enabled ? "enabled" : "disabled"));
        }
    }

    void closeWindow()
    {
        renderer.closeWindow();
    }

    bool debugUiActive() const
    {
        return renderer.overlayMode() == nearcast::media::OverlayMode::Debug;
    }

    void setMaxVideoPresentFps(std::uint32_t fps)
    {
        renderer.setMaxVideoPresentFps(fps);
    }

    std::uint32_t maxVideoPresentFps() const
    {
        return renderer.maxVideoPresentFps();
    }

    void setAudioDelayMs(std::uint32_t delayMs)
    {
        renderer.setAudioDelayMs(delayMs);
    }

    std::uint32_t audioDelayMs() const
    {
        return renderer.audioDelayMs();
    }

    std::uint32_t maxVideoFrames() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return effectiveMaxVideoFramesLocked();
    }

    MediaCoreOptions flowOptions() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return options;
    }

    void updateFlowOptions(MediaCoreOptions nextOptions)
    {
        std::uint32_t effectiveMaxFrames = 0;
        {
            std::lock_guard<std::mutex> lock(mutex);
            options.maxVideoFrames = nextOptions.maxVideoFrames;
            options.flowMode = nextOptions.flowMode;
            options.avSyncMode = nextOptions.avSyncMode;
            options.maxQueueLatencyMs = nextOptions.maxQueueLatencyMs;
            options.catchUpRecoveryBufferMs = nextOptions.catchUpRecoveryBufferMs;
            dropOldFramesIfNeededLocked();
            effectiveMaxFrames = effectiveMaxVideoFramesLocked();
        }
        cv.notify_all();
        logLine("MediaCore flow policy updated mode=" + std::string(FlowModeName(nextOptions.flowMode)) +
            " avSyncMode=" + std::string(AvSyncModeName(nextOptions.avSyncMode)) +
            " maxQueueLatencyMs=" + std::to_string(nextOptions.maxQueueLatencyMs) +
            " maxVideoFrames=" + std::to_string(effectiveMaxFrames) +
            " catchUpRecoveryBufferMs=" + std::to_string(nextOptions.catchUpRecoveryBufferMs));
    }

    void requestCatchUp(std::string reason)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            catchUpRequested = true;
            catchUpRequestReason = std::move(reason);
        }
        cv.notify_all();
    }

    void openStream(const nearcast::media::EncodedMediaDescriptor& info)
    {
        if (info.kind == nearcast::media::EncodedMediaKind::Video) {
            if (rendererAutoStartEnabled.load()) {
                ensureRendererRunning();
            } else {
                logLine("MediaCore video openStream ignored while renderer auto-start is disabled");
                return;
            }
            flush();
        } else if (info.kind == nearcast::media::EncodedMediaKind::Audio) {
            std::lock_guard<std::mutex> lock(mutex);
            firstAudioChunkLogged = false;
            audioTimeline.open(info.key.streamId, info.sampleRate);
            stats.audioClockStatsValid = false;
            stats.audioClockDriftPpm = 0.0;
            stats.lastAudioMediaUs = 0;
            stats.hasMediaAvDelta = false;
        }
        renderer.onStreamOpened(info);
    }

    void pushFrame(nearcast::media::EncodedMediaKind kind,
                   const nearcast::media::EncodedMediaChunk& stream)
    {
        if (!renderer.running()) {
            if (!rendererAutoStartEnabled.load()) {
                return;
            }
            ensureRendererRunning();
        }
        if (kind == nearcast::media::EncodedMediaKind::Audio) {
            bool logFirstAudioChunk = false;
            std::uint64_t audioIndex = 0;
            {
                std::lock_guard<std::mutex> lock(mutex);
                ++stats.audioReceived;
                audioIndex = stats.audioReceived;
                if (!firstAudioChunkLogged) {
                    firstAudioChunkLogged = true;
                    logFirstAudioChunk = true;
                }
                updateCursorStatsLocked(kind, stream.cursor);
                updateAudioTimelineStatsLocked(stream);
            }
            if (logFirstAudioChunk) {
                std::ostringstream out;
                out << "MediaCore first audio chunk streamId=0x"
                    << std::hex << std::uppercase << stream.key.streamId
                    << std::dec
                    << " seq=" << stream.seqId
                    << " bytes=" << stream.data.size()
                    << " cursor=" << stream.cursor
                    << " audioReceived=" << audioIndex;
                logLine(out.str());
            }
            renderer.onStreamChunk(kind, stream);
            {
                std::lock_guard<std::mutex> lock(mutex);
                ++stats.audioDelivered;
            }
            return;
        }

        {
            std::lock_guard<std::mutex> lock(mutex);
            ++stats.videoReceived;
            updateCursorStatsLocked(kind, stream.cursor);
            auto readyFrames = videoAssembler.push(stream);
            logAssemblerOrphansLocked();
            for (auto& frame : readyFrames) {
                enqueueVideoFrameLocked(std::move(frame));
            }
        }
        cv.notify_one();
    }

    void closeStream(nearcast::media::EncodedMediaKind kind, std::uint32_t streamId)
    {
        if (kind == nearcast::media::EncodedMediaKind::Video) {
            flush();
        } else if (kind == nearcast::media::EncodedMediaKind::Audio) {
            std::lock_guard<std::mutex> lock(mutex);
            audioTimeline.close(streamId);
            stats.audioClockStatsValid = false;
            stats.audioClockDriftPpm = 0.0;
            stats.audioPlaybackClockValid = false;
            stats.audioMasterFallback = options.avSyncMode == MediaCoreAvSyncMode::AudioMaster;
        }
        renderer.onStreamClosed(kind, streamId);
    }

    void logLine(std::string_view line) const
    {
        if (log) {
            log(line);
        }
    }

    void updateCursorStatsLocked(nearcast::media::EncodedMediaKind kind,
                                 std::uint64_t cursor)
    {
        if (kind == nearcast::media::EncodedMediaKind::Video) {
            stats.lastVideoCursor = cursor;
            stats.lastVideoMediaUs = cursor;
            stats.hasVideoCursor = true;
            lastVideoTime = std::chrono::steady_clock::now();
        } else {
            stats.lastAudioCursor = cursor;
            stats.hasAudioCursor = true;
            lastAudioTime = std::chrono::steady_clock::now();
        }

        if (stats.hasVideoCursor && stats.hasAudioCursor) {
            stats.lastAvDeltaUs = CursorDeltaUs(stats.lastVideoCursor, stats.lastAudioCursor);
            stats.latestPacketAvDeltaUs = stats.lastAvDeltaUs;
            stats.hasAvDelta = true;
            stats.hasLatestPacketAvDelta = true;
        }
    }

    void updateAudioTimelineStatsLocked(const nearcast::media::EncodedMediaChunk& stream)
    {
        const auto mediaUs = audioTimeline.notePacket(stream);
        stats.lastAudioMediaUs = mediaUs;
        stats.audioClockStatsValid = audioTimeline.driftValid;
        stats.audioClockDriftPpm = audioTimeline.driftPpm;
        if (stats.hasVideoCursor) {
            stats.mediaAvDeltaUs = CursorDeltaUs(stats.lastVideoMediaUs, stats.lastAudioMediaUs);
            stats.hasMediaAvDelta = true;
        }
    }

    void updateAudioPlaybackStatsLocked(MediaCoreStats& snapshot) const
    {
        const auto playback = renderer.audioPlaybackClockStats();
        snapshot.audioPlaybackClockValid = playback.valid && audioTimeline.active;
        snapshot.audioMasterFallback =
            options.avSyncMode == MediaCoreAvSyncMode::AudioMaster &&
            !snapshot.audioPlaybackClockValid;
        if (!snapshot.audioPlaybackClockValid) {
            return;
        }

        snapshot.audioPlaybackMediaUs =
            audioTimeline.mediaUsFromPlaybackFrames(playback.playedFramesEstimate, playback.sampleRate);
        if (options.avSyncMode == MediaCoreAvSyncMode::AudioMaster && snapshot.hasVideoCursor) {
            snapshot.mediaAvDeltaUs =
                CursorDeltaUs(snapshot.lastVideoMediaUs, snapshot.audioPlaybackMediaUs);
            snapshot.hasMediaAvDelta = true;
        }
    }

    struct QueuedFrame {
        nearcast::media::EncodedMediaChunk stream;
        std::size_t bytes = 0;
        bool keyframe = false;
    };

    void dropOldFramesIfNeededLocked()
    {
        const auto maxFrames = static_cast<std::size_t>(effectiveMaxVideoFramesLocked());
        const auto maxBytes = static_cast<std::uint64_t>(options.maxVideoBytes);
        while (!queue.empty() &&
               ((maxFrames > 0 && queue.size() > maxFrames) ||
                (maxBytes > 0 && queuedVideoBytes > maxBytes))) {
            if (!dropFrontDroppableVideoFrameLocked(false, "queue-overflow")) {
                break;
            }
        }
    }

    bool dropFrontDroppableVideoFrameLocked(bool late,
                                            std::string_view reason,
                                            std::uint64_t lateByMs = 0)
    {
        if (queue.empty() || queue.front().keyframe) {
            return false;
        }
        dropVideoFrameLocked(queue.begin(), late, reason, lateByMs);
        return true;
    }

    void dropFrontVideoFrameLocked(bool late, std::string_view reason, std::uint64_t lateByMs = 0)
    {
        if (!queue.empty()) {
            dropVideoFrameLocked(queue.begin(), late, reason, lateByMs);
        }
    }

    void dropVideoFrameLocked(std::deque<QueuedFrame>::iterator it,
                              bool late,
                              std::string_view reason,
                              std::uint64_t lateByMs = 0)
    {
        if (queue.empty()) {
            return;
        }
        const auto droppedBytes = it->bytes;
        const auto droppedCursor = it->stream.cursor;
        const auto droppedKeyframe = it->keyframe;
        const auto queueFramesBeforeDrop = queue.size();
        queuedVideoBytes -= it->bytes;
        queue.erase(it);
        if (late) {
            ++stats.videoLateDropped;
            stats.lastLateDropMs = lateByMs;
            stats.maxLateDropMs = std::max<std::uint64_t>(stats.maxLateDropMs, lateByMs);
            stats.lastLateDropQueueFrames = queueFramesBeforeDrop;
            stats.lastLateDropBytes = droppedBytes;
            stats.lastLateDropCursor = droppedCursor;
            stats.lastLateDropKeyframe = droppedKeyframe;
        } else {
            ++stats.videoQueueDropped;
        }
        if (!droppedKeyframe) {
            markVideoDiscontinuityLocked(reason);
        }
        if (late) {
            logLine("MediaCore late video drop lateByMs=" + std::to_string(lateByMs) +
                " queueFrames=" + std::to_string(queueFramesBeforeDrop) +
                " bytes=" + std::to_string(droppedBytes) +
                " cursor=" + std::to_string(droppedCursor) +
                " keyframe=" + std::string(droppedKeyframe ? "true" : "false") +
                " lateDrops=" + std::to_string(stats.videoLateDropped));
        }
    }

    std::uint64_t dropQueuedNonKeyframesLocked(std::string_view reason)
    {
        std::uint64_t dropped = 0;
        for (auto it = queue.begin(); it != queue.end();) {
            if (it->keyframe) {
                ++it;
                continue;
            }
            queuedVideoBytes -= it->bytes;
            it = queue.erase(it);
            ++dropped;
        }
        stats.videoQueueDropped += dropped;
        if (dropped != 0) {
            markVideoDiscontinuityLocked(reason);
        }
        return dropped;
    }

    void markVideoDiscontinuityLocked(std::string_view reason)
    {
        if (waitingForVideoKeyframe) {
            return;
        }
        waitingForVideoKeyframe = true;
        logLine("MediaCore H264 discontinuity reason=" + std::string(reason) +
            "; waiting for next keyframe");
    }

    void rebaseLateKeyframeLocked(std::uint64_t lateByMs)
    {
        baseCursor = queue.front().stream.cursor;
        baseTime = std::chrono::steady_clock::now();
        clockMapped = true;
        ++stats.lateKeyframeRebases;
        stats.lastLateKeyframeRebaseMs = lateByMs;
        stats.maxLateKeyframeRebaseMs = std::max<std::uint64_t>(stats.maxLateKeyframeRebaseMs, lateByMs);
        logLine("MediaCore H264 late frame clock rebase lateByMs=" + std::to_string(lateByMs) +
            " queueFrames=" + std::to_string(queue.size()) +
            " bytes=" + std::to_string(queue.front().bytes) +
            " cursor=" + std::to_string(queue.front().stream.cursor) +
            " rebases=" + std::to_string(stats.lateKeyframeRebases));
    }

    void rebaseToFrontLocked(std::string_view reason)
    {
        if (queue.empty()) {
            return;
        }
        baseCursor = queue.front().stream.cursor;
        baseTime = std::chrono::steady_clock::now();
        clockMapped = true;
        logLine("MediaCore video clock rebased reason=" + std::string(reason) +
            " cursor=" + std::to_string(baseCursor) +
            " queueFrames=" + std::to_string(queue.size()));
    }

    void enqueueVideoFrameLocked(AssembledVideoFrame frame)
    {
        if (waitingForVideoKeyframe && frame.unit.keyframe && !queue.empty()) {
            const auto dropped = dropQueuedNonKeyframesLocked("waiting-for-keyframe");
            logLine("MediaCore H264 resync keyframe arrived; dropped queued non-keyframes=" +
                std::to_string(dropped));
        }

        if (!clockMapped) {
            clockMapped = true;
            baseCursor = frame.stream.cursor;
            baseTime = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(options.initialBufferMs);
            logLine("MediaCore clock mapped first cursor=" + std::to_string(baseCursor) +
                " initialBufferMs=" + std::to_string(options.initialBufferMs));
        }

        ++assembledVideoFrames;
        if (traceMediaFrames && ShouldLogFrameCount(assembledVideoFrames)) {
            std::ostringstream out;
            out << "MediaCore H264 access unit index=" << assembledVideoFrames
                << " streamId=0x" << std::hex << std::uppercase
                << frame.stream.key.streamId
                << std::dec
                << " cursor=" << frame.stream.cursor
                << " chunks=" << frame.chunks
                << " seq=" << frame.firstSeq << ".." << frame.lastSeq
                << " bytes=" << frame.stream.data.size()
                << " nalCount=" << frame.unit.nalCount
                << " keyframe=" << (frame.unit.keyframe ? "true" : "false")
                << " nals=" << frame.unit.nalSummary;
            logLine(out.str());
        }

        QueuedFrame queued;
        queued.stream = std::move(frame.stream);
        queued.bytes = queued.stream.data.size();
        queued.keyframe = frame.unit.keyframe;
        if (queued.keyframe) {
            const auto now = std::chrono::steady_clock::now();
            ++stats.videoKeyframes;
            stats.lastKeyframeBytes = queued.bytes;
            stats.maxKeyframeBytes = std::max<std::uint64_t>(stats.maxKeyframeBytes, queued.bytes);
            if (hasLastKeyframeTime) {
                const auto intervalMs = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(now - lastKeyframeTime).count());
                stats.lastKeyframeIntervalMs = intervalMs;
                stats.maxKeyframeIntervalMs = std::max<std::uint64_t>(stats.maxKeyframeIntervalMs, intervalMs);
                if (intervalMs >= 15000 || queued.bytes >= kLargeKeyframeBytes) {
                    logLine("MediaCore H264 keyframe intervalMs=" + std::to_string(intervalMs) +
                        " bytes=" + std::to_string(queued.bytes) +
                        " keyframes=" + std::to_string(stats.videoKeyframes));
                }
            } else if (queued.bytes >= kLargeKeyframeBytes) {
                logLine("MediaCore H264 first large keyframe bytes=" + std::to_string(queued.bytes));
            }
            lastKeyframeTime = now;
            hasLastKeyframeTime = true;
        }
        queue.push_back(std::move(queued));
        queuedVideoBytes += queue.back().bytes;
        stats.maxVideoQueueFrames = std::max<std::uint64_t>(stats.maxVideoQueueFrames, queue.size());
        stats.maxVideoQueueBytes = std::max<std::uint64_t>(stats.maxVideoQueueBytes, queuedVideoBytes);
        dropOldFramesIfNeededLocked();
    }

    void logAssemblerOrphansLocked()
    {
        const auto orphanChunks = videoAssembler.orphanChunks();
        if (orphanChunks == lastLoggedOrphanChunks) {
            return;
        }
        const auto delta = orphanChunks - lastLoggedOrphanChunks;
        if (orphanChunks <= 10 || delta >= 50) {
            logLine("MediaCore H264 dropped orphan continuation chunks=" +
                std::to_string(orphanChunks));
            lastLoggedOrphanChunks = orphanChunks;
        }
    }

    std::chrono::steady_clock::time_point targetTimeLocked(std::uint64_t cursor) const
    {
        return baseTime + std::chrono::microseconds(CursorDeltaUs(cursor, baseCursor));
    }

    struct VideoTiming {
        std::chrono::steady_clock::time_point target;
        bool audioMaster = false;
        bool fallback = false;
        std::int64_t mediaDeltaUs = 0;
    };

    VideoTiming videoTimingLocked(std::uint64_t cursor, std::chrono::steady_clock::time_point now) const
    {
        VideoTiming timing;
        timing.target = targetTimeLocked(cursor);
        if (options.avSyncMode != MediaCoreAvSyncMode::AudioMaster) {
            return timing;
        }

        const auto playback = renderer.audioPlaybackClockStats();
        if (!playback.valid || !audioTimeline.active) {
            timing.fallback = true;
            return timing;
        }

        const auto audioMediaUs =
            audioTimeline.mediaUsFromPlaybackFrames(playback.playedFramesEstimate, playback.sampleRate);
        timing.mediaDeltaUs = CursorDeltaUs(cursor, audioMediaUs);
        timing.target = now + std::chrono::microseconds(timing.mediaDeltaUs);
        timing.audioMaster = true;
        return timing;
    }

    static std::uint64_t DurationMs(std::chrono::steady_clock::duration duration)
    {
        if (duration <= std::chrono::steady_clock::duration::zero()) {
            return 0;
        }
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(duration).count());
    }

    std::uint64_t queueSpanMsLocked() const
    {
        if (queue.size() < 2) {
            return 0;
        }
        const auto deltaUs = CursorDeltaUs(queue.back().stream.cursor, queue.front().stream.cursor);
        if (deltaUs <= 0) {
            return 0;
        }
        return static_cast<std::uint64_t>(deltaUs) / 1000ULL;
    }

    std::uint64_t frontLateMsLocked(std::chrono::steady_clock::time_point now) const
    {
        if (queue.empty() || !clockMapped) {
            return 0;
        }
        const auto timing = videoTimingLocked(queue.front().stream.cursor, now);
        const auto target = timing.target;
        if (now <= target) {
            return 0;
        }
        return DurationMs(now - target);
    }

    std::uint32_t effectiveMaxVideoFramesLocked() const
    {
        if (options.maxQueueLatencyMs == 0) {
            return options.maxVideoFrames;
        }

        constexpr std::uint32_t kFallbackQueueFps = 120;
        const auto fps = std::max(renderer.maxVideoPresentFps(), kFallbackQueueFps);

        const std::uint64_t framesForBudget =
            (static_cast<std::uint64_t>(options.maxQueueLatencyMs) * fps + 999ULL) / 1000ULL;
        const auto derived = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(
                std::numeric_limits<std::uint32_t>::max(),
                std::max<std::uint64_t>(2ULL, framesForBudget + 2ULL)));

        if (options.maxVideoFrames == 0) {
            return derived;
        }
        return std::max<std::uint32_t>(2, std::min(options.maxVideoFrames, derived));
    }

    bool hasLaterKeyframeLocked() const
    {
        if (queue.size() < 2) {
            return false;
        }
        return std::any_of(queue.begin() + 1, queue.end(), [](const QueuedFrame& frame) {
            return frame.keyframe;
        });
    }

    void updateQueueTimingStatsLocked(MediaCoreStats& snapshot, std::chrono::steady_clock::time_point now) const
    {
        snapshot.queueSpanMs = queueSpanMsLocked();
        snapshot.frontLateMs = frontLateMsLocked(now);
        snapshot.queueLatencyMs = std::max(snapshot.queueSpanMs, snapshot.frontLateMs);
    }

    bool shouldCatchUpLocked(std::uint64_t frontLateMs,
                             std::uint64_t queueSpanMs,
                             bool externalRequest) const
    {
        if (options.flowMode == MediaCoreFlowMode::Off) {
            return false;
        }
        if (externalRequest) {
            return true;
        }
        if (options.maxQueueLatencyMs == 0) {
            return false;
        }
        return frontLateMs >= options.maxQueueLatencyMs ||
            (hasLaterKeyframeLocked() && queueSpanMs >= options.maxQueueLatencyMs);
    }

    bool catchUpToLatestKeyframeLocked(std::string_view reason,
                                       std::uint64_t frontLateMs,
                                       std::uint64_t queueSpanMs)
    {
        if (queue.empty()) {
            return false;
        }

        auto latestKeyframe = queue.end();
        for (auto it = queue.begin(); it != queue.end(); ++it) {
            if (it->keyframe) {
                latestKeyframe = it;
            }
        }

        if (latestKeyframe == queue.end()) {
            std::uint64_t droppedFrames = 0;
            std::uint64_t droppedBytes = 0;
            for (auto it = queue.begin(); it != queue.end();) {
                if (it->keyframe) {
                    ++it;
                    continue;
                }
                droppedBytes += it->bytes;
                queuedVideoBytes -= it->bytes;
                it = queue.erase(it);
                ++droppedFrames;
            }
            if (droppedFrames != 0) {
                stats.videoQueueDropped += droppedFrames;
            }
            stats.lastCatchUpDroppedFrames = droppedFrames;
            stats.lastCatchUpDroppedBytes = droppedBytes;
            stats.lastCatchUpLateMs = frontLateMs;
            stats.lastCatchUpQueueSpanMs = queueSpanMs;
            markVideoDiscontinuityLocked(reason);
            logLine("MediaCore catch-up waiting for keyframe reason=" + std::string(reason) +
                " droppedFrames=" + std::to_string(droppedFrames) +
                " droppedBytes=" + std::to_string(droppedBytes) +
                " frontLateMs=" + std::to_string(frontLateMs) +
                " queueSpanMs=" + std::to_string(queueSpanMs));
            return false;
        }

        const auto dropCount = static_cast<std::size_t>(std::distance(queue.begin(), latestKeyframe));
        std::uint64_t droppedFrames = 0;
        std::uint64_t droppedBytes = 0;
        for (std::size_t i = 0; i < dropCount; ++i) {
            droppedBytes += queue[i].bytes;
        }
        if (dropCount != 0) {
            queuedVideoBytes -= droppedBytes;
            queue.erase(queue.begin(), queue.begin() + static_cast<std::ptrdiff_t>(dropCount));
            droppedFrames = dropCount;
        }

        if (droppedFrames != 0) {
            stats.videoQueueDropped += droppedFrames;
        }
        ++stats.catchUps;
        ++stats.videoResyncs;
        stats.lastCatchUpDroppedFrames = droppedFrames;
        stats.lastCatchUpDroppedBytes = droppedBytes;
        stats.lastCatchUpLateMs = frontLateMs;
        stats.lastCatchUpQueueSpanMs = queueSpanMs;
        waitingForVideoKeyframe = false;
        baseCursor = queue.front().stream.cursor;
        baseTime = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(options.catchUpRecoveryBufferMs);
        clockMapped = true;
        decoderResetPending = true;

        logLine("MediaCore catch-up to keyframe reason=" + std::string(reason) +
            " mode=" + std::string(FlowModeName(options.flowMode)) +
            " droppedFrames=" + std::to_string(droppedFrames) +
            " droppedBytes=" + std::to_string(droppedBytes) +
            " frontLateMs=" + std::to_string(frontLateMs) +
            " queueSpanMs=" + std::to_string(queueSpanMs) +
            " cursor=" + std::to_string(baseCursor) +
            " catchUps=" + std::to_string(stats.catchUps));
        return true;
    }

    void videoWorker()
    {
        for (;;) {
            QueuedFrame frame;
            bool resetDecoderBeforeDeliver = false;
            {
                std::unique_lock<std::mutex> lock(mutex);
                for (;;) {
                    cv.wait(lock, [this]() { return workerStop || !queue.empty(); });
                    if (workerStop && queue.empty()) {
                        return;
                    }

                    if (waitingForVideoKeyframe) {
                        while (!queue.empty() && !queue.front().keyframe) {
                            dropFrontVideoFrameLocked(false, "waiting-for-keyframe");
                        }
                        if (queue.empty()) {
                            continue;
                        }

                        waitingForVideoKeyframe = false;
                        resetDecoderBeforeDeliver = true;
                        ++stats.videoResyncs;
                        baseCursor = queue.front().stream.cursor;
                        baseTime = std::chrono::steady_clock::now();
                        clockMapped = true;
                        logLine("MediaCore H264 resync on keyframe cursor=" +
                            std::to_string(baseCursor) +
                            " resyncs=" + std::to_string(stats.videoResyncs));
                    }

                    const bool externalCatchUpRequest = catchUpRequested;
                    const std::string externalCatchUpReason = catchUpRequestReason.empty()
                        ? std::string("external")
                        : catchUpRequestReason;
                    if (catchUpRequested) {
                        catchUpRequested = false;
                        catchUpRequestReason.clear();
                    }
                    const auto now = std::chrono::steady_clock::now();
                    const auto frontLateMs = frontLateMsLocked(now);
                    const auto queueSpanMs = queueSpanMsLocked();
                    if (shouldCatchUpLocked(frontLateMs, queueSpanMs, externalCatchUpRequest)) {
                        const std::string reason = externalCatchUpRequest
                            ? externalCatchUpReason
                            : "queue-latency-budget";
                        if (catchUpToLatestKeyframeLocked(reason, frontLateMs, queueSpanMs)) {
                            resetDecoderBeforeDeliver = true;
                        }
                        continue;
                    }

                    const auto timing = videoTimingLocked(queue.front().stream.cursor, now);
                    stats.audioMasterFallback = timing.fallback;
                    if (timing.audioMaster) {
                        stats.audioPlaybackClockValid = true;
                        stats.mediaAvDeltaUs = timing.mediaDeltaUs;
                        stats.hasMediaAvDelta = true;
                        const auto playback = renderer.audioPlaybackClockStats();
                        stats.audioPlaybackMediaUs =
                            audioTimeline.mediaUsFromPlaybackFrames(
                                playback.playedFramesEstimate,
                                playback.sampleRate);
                    }
                    const auto target = timing.target;
                    if (now > target + std::chrono::milliseconds(options.lateDropMs)) {
                        const auto lateByMs = static_cast<std::uint64_t>(
                            std::chrono::duration_cast<std::chrono::milliseconds>(now - target).count());
                        if (lateByMs <=
                            static_cast<std::uint64_t>(options.lateKeyframeRebaseMaxMs)) {
                            rebaseLateKeyframeLocked(lateByMs);
                        } else {
                            if (!dropFrontDroppableVideoFrameLocked(true, "late-drop", lateByMs)) {
                                rebaseToFrontLocked("late-no-droppable-frame");
                            }
                            continue;
                        }
                    }

                    if (target > now) {
                        const auto waitFor = std::min(
                            target - now,
                            std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                std::chrono::milliseconds(options.maxFutureWaitMs)));
                        cv.wait_for(lock, waitFor, [this]() { return workerStop; });
                        continue;
                    }

                    frame = std::move(queue.front());
                    queuedVideoBytes -= frame.bytes;
                    queue.pop_front();
                    if (decoderResetPending) {
                        resetDecoderBeforeDeliver = true;
                        decoderResetPending = false;
                    }
                    break;
                }
            }

            if (resetDecoderBeforeDeliver) {
                renderer.resetVideoDecoder("media-core-keyframe-resync");
            }
            const auto deliverStart = std::chrono::steady_clock::now();
            renderer.onStreamChunk(nearcast::media::EncodedMediaKind::Video, frame.stream);
            const auto deliverMs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - deliverStart).count());
            {
                std::lock_guard<std::mutex> lock(mutex);
                ++stats.videoDelivered;
                stats.lastVideoDeliveryMs = deliverMs;
                stats.maxVideoDeliveryMs = std::max<std::uint64_t>(stats.maxVideoDeliveryMs, deliverMs);
                if (deliverMs >= kSlowVideoDeliveryMs) {
                    ++stats.slowVideoDeliveries;
                }
            }
            if (deliverMs >= kSlowVideoDeliveryMs || (frame.keyframe && deliverMs >= 40)) {
                logLine("MediaCore slow video delivery ms=" + std::to_string(deliverMs) +
                    " bytes=" + std::to_string(frame.bytes) +
                    " keyframe=" + std::string(frame.keyframe ? "true" : "false"));
            }
        }
    }

    nearcast::media::EncodedMediaLogFn log;
    nearcast::media::MediaRenderHost renderer;
    MediaCoreOptions options;

    mutable std::mutex mutex;
    std::condition_variable cv;
    std::thread worker;
    std::deque<QueuedFrame> queue;
    std::uint64_t queuedVideoBytes = 0;
    CursorH264Assembler videoAssembler;
    AudioTimelineState audioTimeline;
    std::uint64_t assembledVideoFrames = 0;
    std::uint64_t lastLoggedOrphanChunks = 0;
    bool waitingForVideoKeyframe = false;
    bool workerStop = false;
    bool clockMapped = false;
    bool decoderResetPending = false;
    bool catchUpRequested = false;
    std::string catchUpRequestReason;
    std::uint64_t baseCursor = 0;
    std::chrono::steady_clock::time_point baseTime;
    std::chrono::steady_clock::time_point lastVideoTime;
    std::chrono::steady_clock::time_point lastAudioTime;
    MediaCoreStats stats;
    std::atomic_bool rendererAutoStartEnabled{true};
    bool firstAudioChunkLogged = false;
    bool traceMediaFrames = false;
    bool hasLastKeyframeTime = false;
    std::chrono::steady_clock::time_point lastKeyframeTime{};
    static constexpr std::uint64_t kLargeKeyframeBytes = 512ULL * 1024ULL;
    static constexpr std::uint64_t kSlowVideoDeliveryMs = 50;
};

MediaCore::MediaCore(nearcast::media::EncodedMediaLogFn log)
    : impl_(std::make_unique<Impl>(std::move(log)))
{
}

MediaCore::~MediaCore()
{
    stop();
}

bool MediaCore::start(const nearcast::media::MediaRenderHostOptions& renderOptions,
                      MediaCoreOptions coreOptions)
{
    return impl_->start(renderOptions, coreOptions);
}

void MediaCore::stop()
{
    impl_->stop();
}

bool MediaCore::running() const
{
    return impl_->running();
}

bool MediaCore::hasVideoWindow() const
{
    return impl_->hasVideoWindow();
}

void MediaCore::flush()
{
    impl_->flush();
}

MediaCoreStats MediaCore::stats() const
{
    return impl_->currentStats();
}

void MediaCore::setStatusText(std::string text)
{
    impl_->setStatusText(std::move(text));
}

void MediaCore::setStatsOverlayExtraText(std::string text)
{
    impl_->setStatsOverlayExtraText(std::move(text));
}

void MediaCore::setMuted(bool muted)
{
    impl_->setMuted(muted);
}

bool MediaCore::isMuted() const
{
    return impl_->isMuted();
}

bool MediaCore::toggleMuted()
{
    return impl_->toggleMuted();
}

bool MediaCore::consumeStopCastingRequested()
{
    return impl_->consumeStopCastingRequested();
}

bool MediaCore::consumeEndSessionRequested()
{
    return impl_->consumeEndSessionRequested();
}

bool MediaCore::consumeOpenStreamsRequested()
{
    return impl_->consumeOpenStreamsRequested();
}

bool MediaCore::ensureRendererRunning()
{
    return impl_->ensureRendererRunning();
}

void MediaCore::setRendererAutoStartEnabled(bool enabled)
{
    impl_->setRendererAutoStartEnabled(enabled);
}

void MediaCore::raiseWindowOnce()
{
    impl_->raiseWindowOnce();
}

void MediaCore::closeWindow()
{
    impl_->closeWindow();
}

bool MediaCore::debugUiActive() const
{
    return impl_->debugUiActive();
}

void MediaCore::setMaxVideoPresentFps(std::uint32_t fps)
{
    impl_->setMaxVideoPresentFps(fps);
}

std::uint32_t MediaCore::maxVideoPresentFps() const
{
    return impl_->maxVideoPresentFps();
}

void MediaCore::setAudioDelayMs(std::uint32_t delayMs)
{
    impl_->setAudioDelayMs(delayMs);
}

std::uint32_t MediaCore::audioDelayMs() const
{
    return impl_->audioDelayMs();
}

std::uint32_t MediaCore::maxVideoFrames() const
{
    return impl_->maxVideoFrames();
}

MediaCoreOptions MediaCore::flowOptions() const
{
    return impl_->flowOptions();
}

void MediaCore::updateFlowOptions(const MediaCoreOptions& options)
{
    impl_->updateFlowOptions(options);
}

void MediaCore::requestCatchUp(std::string reason)
{
    impl_->requestCatchUp(std::move(reason));
}

void MediaCore::openStream(const nearcast::media::EncodedMediaDescriptor& info)
{
    impl_->openStream(info);
}

void MediaCore::pushFrame(nearcast::media::EncodedMediaKind kind,
                          const nearcast::media::EncodedMediaChunk& stream)
{
    impl_->pushFrame(kind, stream);
}

void MediaCore::closeStream(nearcast::media::EncodedMediaKind kind, std::uint32_t streamId)
{
    impl_->closeStream(kind, streamId);
}
