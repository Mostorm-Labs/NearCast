#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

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

struct MediaCoreStats {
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
    std::int64_t mediaAvDeltaUs = 0;
    double audioClockDriftPpm = 0.0;
    std::uint64_t audioPlaybackMediaUs = 0;
    std::uint64_t lastAudioMediaUs = 0;
    std::uint64_t lastVideoMediaUs = 0;
    MediaCoreAvSyncMode avSyncMode = MediaCoreAvSyncMode::Independent;
    bool hasVideoCursor = false;
    bool hasAudioCursor = false;
    bool hasAvDelta = false;
    bool hasLatestPacketAvDelta = false;
    bool hasMediaAvDelta = false;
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
    std::uint64_t queueLatencyMs = 0;
    std::uint64_t frontLateMs = 0;
    std::uint64_t queueSpanMs = 0;
    std::uint64_t catchUps = 0;
    std::uint64_t lastCatchUpDroppedFrames = 0;
    std::uint64_t lastCatchUpDroppedBytes = 0;
    std::uint64_t lastCatchUpLateMs = 0;
    std::uint64_t lastCatchUpQueueSpanMs = 0;
    bool waitingForVideoKeyframe = false;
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
};

class MediaCore final : public axtp::mediahost::IMediaStreamSink {
public:
    explicit MediaCore(axtp::mediahost::LogFn log = {});
    ~MediaCore() override;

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
    void requestCatchUp(std::string reason);

    void openStream(const axtp::mediahost::MediaStreamInfo& info);
    void pushFrame(axtp::mediahost::MediaKind kind, const axtp::StreamPayload& stream);
    void closeStream(axtp::mediahost::MediaKind kind, std::uint32_t streamId);

    void onStreamOpened(const axtp::mediahost::MediaStreamInfo& info) override;
    void onStreamChunk(axtp::mediahost::MediaKind kind, const axtp::StreamPayload& stream) override;
    void onStreamClosed(axtp::mediahost::MediaKind kind, std::uint32_t streamId) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
