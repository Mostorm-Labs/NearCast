#include "media/MediaCore.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>

namespace {

std::int64_t CursorDeltaUs(std::uint64_t cursor, std::uint64_t base)
{
    constexpr auto kMax = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (cursor >= base) {
        return static_cast<std::int64_t>(std::min(cursor - base, kMax));
    }
    return -static_cast<std::int64_t>(std::min(base - cursor, kMax));
}

} // namespace

struct MediaCore::Impl {
    explicit Impl(axtp::mediahost::LogFn nextLog)
        : log(std::move(nextLog))
        , renderer(log)
    {
    }

    bool start(const axtp::mediahost::MediaRenderHostOptions& renderOptions)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            workerStop = false;
            queue.clear();
            queuedVideoBytes = 0;
            clockMapped = false;
            stats = {};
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
            clockMapped = false;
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

    void flush()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            queue.clear();
            queuedVideoBytes = 0;
            clockMapped = false;
            ++stats.flushes;
        }
        cv.notify_all();
    }

    MediaCoreStats currentStats() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        MediaCoreStats snapshot = stats;
        snapshot.currentVideoQueueFrames = queue.size();
        snapshot.currentVideoQueueBytes = queuedVideoBytes;
        const auto now = std::chrono::steady_clock::now();
        if (stats.hasVideoCursor) {
            snapshot.lastVideoAgeMs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now - lastVideoTime).count());
        }
        if (stats.hasAudioCursor) {
            snapshot.lastAudioAgeMs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now - lastAudioTime).count());
        }
        return snapshot;
    }

    void setStatusText(std::string text)
    {
        renderer.setStatusText(std::move(text));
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

    void openStream(const axtp::mediahost::MediaStreamInfo& info)
    {
        if (info.kind == axtp::mediahost::MediaKind::Video) {
            flush();
        }
        renderer.onStreamOpened(info);
    }

    void pushFrame(axtp::mediahost::MediaKind kind, const axtp::StreamPayload& stream)
    {
        if (kind == axtp::mediahost::MediaKind::Audio) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                ++stats.audioReceived;
                updateCursorStatsLocked(kind, stream.cursor);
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
            if (!clockMapped) {
                clockMapped = true;
                baseCursor = stream.cursor;
                baseTime = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(options.initialBufferMs);
                logLine("MediaCore clock mapped first cursor=" + std::to_string(baseCursor) +
                    " initialBufferMs=" + std::to_string(options.initialBufferMs));
            }

            QueuedFrame frame;
            frame.stream = stream;
            frame.bytes = stream.data.size();
            queue.push_back(std::move(frame));
            queuedVideoBytes += queue.back().bytes;
            ++stats.videoReceived;
            stats.maxVideoQueueFrames = std::max<std::uint64_t>(stats.maxVideoQueueFrames, queue.size());
            stats.maxVideoQueueBytes = std::max<std::uint64_t>(stats.maxVideoQueueBytes, queuedVideoBytes);
            updateCursorStatsLocked(kind, stream.cursor);
            dropOldFramesIfNeededLocked();
        }
        cv.notify_one();
    }

    void closeStream(axtp::mediahost::MediaKind kind, std::uint32_t streamId)
    {
        if (kind == axtp::mediahost::MediaKind::Video) {
            flush();
        }
        renderer.onStreamClosed(kind, streamId);
    }

    void logLine(std::string_view line) const
    {
        if (log) {
            log(line);
        }
    }

    void updateCursorStatsLocked(axtp::mediahost::MediaKind kind, std::uint64_t cursor)
    {
        if (kind == axtp::mediahost::MediaKind::Video) {
            stats.lastVideoCursor = cursor;
            stats.hasVideoCursor = true;
            lastVideoTime = std::chrono::steady_clock::now();
        } else {
            stats.lastAudioCursor = cursor;
            stats.hasAudioCursor = true;
            lastAudioTime = std::chrono::steady_clock::now();
        }

        if (stats.hasVideoCursor && stats.hasAudioCursor) {
            stats.lastAvDeltaUs = CursorDeltaUs(stats.lastVideoCursor, stats.lastAudioCursor);
            stats.hasAvDelta = true;
        }
    }

    void dropOldFramesIfNeededLocked()
    {
        const auto maxFrames = static_cast<std::size_t>(options.maxVideoFrames);
        const auto maxBytes = static_cast<std::uint64_t>(options.maxVideoBytes);
        while (!queue.empty() &&
               ((maxFrames > 0 && queue.size() > maxFrames) ||
                (maxBytes > 0 && queuedVideoBytes > maxBytes))) {
            queuedVideoBytes -= queue.front().bytes;
            queue.pop_front();
            ++stats.videoQueueDropped;
        }
    }

    std::chrono::steady_clock::time_point targetTimeLocked(std::uint64_t cursor) const
    {
        return baseTime + std::chrono::microseconds(CursorDeltaUs(cursor, baseCursor));
    }

    void videoWorker()
    {
        for (;;) {
            QueuedFrame frame;
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait(lock, [this]() { return workerStop || !queue.empty(); });
                if (workerStop && queue.empty()) {
                    return;
                }

                const auto target = targetTimeLocked(queue.front().stream.cursor);
                const auto now = std::chrono::steady_clock::now();
                if (now > target + std::chrono::milliseconds(options.lateDropMs)) {
                    queuedVideoBytes -= queue.front().bytes;
                    queue.pop_front();
                    ++stats.videoLateDropped;
                    continue;
                }

                if (target > now) {
                    const auto waitFor = std::min(
                        target - now,
                        std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                            std::chrono::milliseconds(options.maxFutureWaitMs)));
                    cv.wait_for(lock, waitFor, [this]() { return workerStop; });
                    if (workerStop && queue.empty()) {
                        return;
                    }
                    if (queue.empty()) {
                        continue;
                    }
                }

                frame = std::move(queue.front());
                queuedVideoBytes -= frame.bytes;
                queue.pop_front();
            }

            renderer.onStreamChunk(axtp::mediahost::MediaKind::Video, frame.stream);
            {
                std::lock_guard<std::mutex> lock(mutex);
                ++stats.videoDelivered;
            }
        }
    }

    struct QueuedFrame {
        axtp::StreamPayload stream;
        std::size_t bytes = 0;
    };

    axtp::mediahost::LogFn log;
    axtp::mediahost::MediaRenderHost renderer;
    MediaCoreOptions options;

    mutable std::mutex mutex;
    std::condition_variable cv;
    std::thread worker;
    std::deque<QueuedFrame> queue;
    std::uint64_t queuedVideoBytes = 0;
    bool workerStop = false;
    bool clockMapped = false;
    std::uint64_t baseCursor = 0;
    std::chrono::steady_clock::time_point baseTime;
    std::chrono::steady_clock::time_point lastVideoTime;
    std::chrono::steady_clock::time_point lastAudioTime;
    MediaCoreStats stats;
};

MediaCore::MediaCore(axtp::mediahost::LogFn log)
    : impl_(std::make_unique<Impl>(std::move(log)))
{
}

MediaCore::~MediaCore()
{
    stop();
}

bool MediaCore::start(const axtp::mediahost::MediaRenderHostOptions& renderOptions)
{
    return impl_->start(renderOptions);
}

void MediaCore::stop()
{
    impl_->stop();
}

bool MediaCore::running() const
{
    return impl_->running();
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

void MediaCore::openStream(const axtp::mediahost::MediaStreamInfo& info)
{
    impl_->openStream(info);
}

void MediaCore::pushFrame(axtp::mediahost::MediaKind kind, const axtp::StreamPayload& stream)
{
    impl_->pushFrame(kind, stream);
}

void MediaCore::closeStream(axtp::mediahost::MediaKind kind, std::uint32_t streamId)
{
    impl_->closeStream(kind, streamId);
}

void MediaCore::onStreamOpened(const axtp::mediahost::MediaStreamInfo& info)
{
    openStream(info);
}

void MediaCore::onStreamChunk(axtp::mediahost::MediaKind kind, const axtp::StreamPayload& stream)
{
    pushFrame(kind, stream);
}

void MediaCore::onStreamClosed(axtp::mediahost::MediaKind kind, std::uint32_t streamId)
{
    closeStream(kind, streamId);
}
