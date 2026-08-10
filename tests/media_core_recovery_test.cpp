#include "media/AudioTimeline.h"
#include "media/MediaCore.h"
#include "media/MediaCoreRecoveryPolicy.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <thread>

namespace {

int fail(const char* message)
{
    std::cerr << message << '\n';
    return 1;
}

template <typename Predicate>
bool waitFor(Predicate predicate,
             std::chrono::milliseconds timeout = std::chrono::seconds(2))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    } while (std::chrono::steady_clock::now() < deadline);
    return predicate();
}

nearcast::media::EncodedMediaDescriptor videoDescriptor(std::uint64_t generation)
{
    nearcast::media::EncodedMediaDescriptor descriptor;
    descriptor.key.sessionId = "media-core-recovery-test";
    descriptor.key.streamId = 7;
    descriptor.key.generation = generation;
    descriptor.kind = nearcast::media::EncodedMediaKind::Video;
    descriptor.codec = "h264";
    descriptor.width = 1920;
    descriptor.height = 1080;
    return descriptor;
}

nearcast::media::EncodedMediaDescriptor h265VideoDescriptor(std::uint64_t generation)
{
    auto descriptor = videoDescriptor(generation);
    descriptor.codec = "h265";
    descriptor.transportFormat = "annexb";
    descriptor.alignment = "au";
    descriptor.reorderDepth = 0;
    return descriptor;
}

bool testVideoContractCanonicalization()
{
    auto descriptor = h265VideoDescriptor(41);
    descriptor.codec = "HEVC";
    descriptor.transportFormat = "Annex-B";
    descriptor.alignment = "Access-Unit";
    const auto contract = nearcast::media::ResolveVideoStreamContract(descriptor);
    if (!contract.has_value() ||
        contract->codec != nearcast::media::EncodedVideoCodec::H265 ||
        contract->transportFormat != "annexb" ||
        contract->alignment != "au") {
        return false;
    }

    descriptor.codec = "h264";
    descriptor.transportFormat = "";
    descriptor.alignment = "";
    descriptor.reorderDepth = 4;
    if (!nearcast::media::ResolveVideoStreamContract(descriptor).has_value()) {
        return false;
    }

    descriptor.transportFormat = "length-prefixed";
    if (nearcast::media::ResolveVideoStreamContract(descriptor).has_value()) {
        return false;
    }
    return true;
}

nearcast::media::EncodedMediaChunk h265Chunk(
    std::uint64_t generation, std::uint32_t sequence, std::uint64_t cursor, bool bFrame)
{
    nearcast::media::EncodedMediaChunk chunk;
    chunk.key = h265VideoDescriptor(generation).key;
    chunk.seqId = sequence;
    chunk.cursor = cursor;
    chunk.flags = nearcast::media::EncodedMediaChunkFlag::EndOfFrame;
    chunk.data = {
        0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x80, // VPS
        0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x80, // SPS
        0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xC1, // PPS id=0, extra=0
        0x00, 0x00, 0x00, 0x01, 0x02, 0x01,
        static_cast<std::uint8_t>(bFrame ? 0xF0 : 0xAE), // B/P/I slice header
    };
    if (!bFrame) {
        chunk.flags |= nearcast::media::EncodedMediaChunkFlag::KeyFrame;
        chunk.data[25] = 0x26; // IDR_W_RADL (type 19)
    }
    return chunk;
}

nearcast::media::EncodedMediaChunk videoChunk(
    std::uint64_t generation,
    std::uint32_t sequence,
    std::uint64_t cursor,
    bool keyframe)
{
    nearcast::media::EncodedMediaChunk chunk;
    chunk.key = videoDescriptor(generation).key;
    chunk.seqId = sequence;
    chunk.cursor = cursor;
    chunk.flags = nearcast::media::EncodedMediaChunkFlag::EndOfFrame;
    if (keyframe) {
        chunk.flags |= nearcast::media::EncodedMediaChunkFlag::KeyFrame;
    }
    // Keep synthetic keyframes codec-valid enough for MediaCore's safe-IDR
    // gate: a recovery random-access AU must carry both parameter sets.
    if (keyframe) {
        chunk.data = {
            0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1F, 0x80,
            0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x06, 0xE2,
            0x00, 0x00, 0x00, 0x01, 0x65, 0x80};
    } else {
        chunk.data = {0x00, 0x00, 0x00, 0x01, 0x41, 0x80};
    }
    return chunk;
}

nearcast::media::EncodedMediaChunk bareIdrChunk(
    std::uint64_t generation,
    std::uint32_t sequence,
    std::uint64_t cursor)
{
    auto chunk = videoChunk(generation, sequence, cursor, false);
    chunk.flags = nearcast::media::EncodedMediaChunkFlag::KeyFrame |
        nearcast::media::EncodedMediaChunkFlag::EndOfFrame;
    chunk.data = {0x00, 0x00, 0x00, 0x01, 0x65, 0x80};
    return chunk;
}

nearcast::media::EncodedMediaChunk sizedVideoChunk(
    std::uint64_t generation,
    std::uint32_t sequence,
    std::uint64_t cursor,
    bool keyframe,
    std::size_t bytes)
{
    auto chunk = videoChunk(generation, sequence, cursor, keyframe);
    chunk.data.resize(std::max<std::size_t>(bytes, chunk.data.size()), 0x55);
    return chunk;
}

nearcast::media::EncodedMediaChunk videoConfigChunk(
    std::uint64_t generation,
    std::uint32_t sequence,
    std::uint64_t cursor)
{
    auto chunk = videoChunk(generation, sequence, cursor, false);
    chunk.flags |= nearcast::media::EncodedMediaChunkFlag::Config;
    chunk.data = {
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1F, 0x80,
        0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x06, 0xE2};
    return chunk;
}

nearcast::media::EncodedMediaChunk videoConfigNalChunk(
    std::uint64_t generation,
    std::uint32_t sequence,
    std::uint64_t cursor,
    std::uint8_t nalType)
{
    auto chunk = videoChunk(generation, sequence, cursor, false);
    chunk.flags = nearcast::media::EncodedMediaChunkFlag::Config;
    chunk.data = {
        0x00, 0x00, 0x00, 0x01, nalType, 0x42, 0x00, 0x1F, 0x80};
    return chunk;
}

nearcast::media::EncodedMediaChunk videoChunkWithoutEof(
    std::uint64_t generation,
    std::uint32_t sequence,
    std::uint64_t cursor,
    bool keyframe,
    std::size_t bytes)
{
    auto chunk = videoChunk(generation, sequence, cursor, keyframe);
    chunk.flags = keyframe
        ? nearcast::media::EncodedMediaChunkFlag::KeyFrame
        : nearcast::media::EncodedMediaChunkFlag::None;
    chunk.data.resize(std::max<std::size_t>(bytes, chunk.data.size()), 0x55);
    return chunk;
}

nearcast::media::EncodedMediaDescriptor audioDescriptor(std::uint64_t generation)
{
    nearcast::media::EncodedMediaDescriptor descriptor;
    descriptor.key.sessionId = "media-core-recovery-test";
    descriptor.key.streamId = 9;
    descriptor.key.generation = generation;
    descriptor.kind = nearcast::media::EncodedMediaKind::Audio;
    descriptor.codec = "aac";
    descriptor.sampleRate = 48000;
    descriptor.channels = 2;
    return descriptor;
}

nearcast::media::EncodedMediaChunk audioChunk(
    std::uint64_t generation,
    std::uint32_t sequence,
    std::uint64_t cursor)
{
    nearcast::media::EncodedMediaChunk chunk;
    chunk.key = audioDescriptor(generation).key;
    chunk.seqId = sequence;
    chunk.cursor = cursor;
    chunk.data.assign(256, 0xA5);
    return chunk;
}

MediaCoreOptions recoveryOptions()
{
    MediaCoreOptions options;
    options.initialBufferMs = 5000;
    options.maxFutureWaitMs = 10;
    options.maxVideoFrames = 128;
    options.maxVideoBytes = 4 * 1024 * 1024;
    options.flowMode = MediaCoreFlowMode::Conservative;
    options.maxQueueLatencyMs = 500;
    options.catchUpRecoveryBufferMs = 0;
    return options;
}

nearcast::media::MediaRenderHostOptions nullRendererOptions()
{
    nearcast::media::MediaRenderHostOptions options;
    options.backend = nearcast::media::RenderBackend::None;
    options.enableAudio = false;
    options.enableVideo = true;
    return options;
}

class BlockingGate {
public:
    void enterAndWait()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        entered_ = true;
        cv_.notify_all();
        cv_.wait(lock, [this]() { return released_; });
    }

    bool waitUntilEntered(std::chrono::milliseconds timeout = std::chrono::seconds(2))
    {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, timeout, [this]() { return entered_; });
    }

    void release()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        released_ = true;
        cv_.notify_all();
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    bool entered_ = false;
    bool released_ = false;
};

} // namespace

int main()
{
    if (!testVideoContractCanonicalization()) {
        return fail("video contract canonicalization regression");
    }
    using nearcast::media::MediaCoreRecoveryAction;
    using nearcast::media::MediaCoreRecoveryObservation;
    using nearcast::media::MediaCoreRecoveryPolicy;

    MediaCoreRecoveryPolicy policy;
    const auto now = MediaCoreRecoveryPolicy::Clock::time_point(
        std::chrono::seconds(10));

    MediaCoreRecoveryObservation observation;
    observation.enabled = true;
    observation.latencyBudgetMs = 500;
    observation.highWaterHoldMs = 250;
    observation.frontLateMs = 499;
    observation.queueSpanMs = 499;
    if (policy.observe(observation, now) != MediaCoreRecoveryAction::None) {
        return fail("queue below the 500ms budget should remain stable");
    }

    observation.frontLateMs = 500;
    if (policy.observe(observation, now) != MediaCoreRecoveryAction::None) {
        return fail("a single high-water sample must not flush the decoder");
    }
    if (policy.observe(observation, now + std::chrono::milliseconds(249)) !=
        MediaCoreRecoveryAction::None) {
        return fail("high-water recovery must wait for the full hold interval");
    }
    if (policy.observe(observation, now + std::chrono::milliseconds(250)) !=
        MediaCoreRecoveryAction::AwaitIdrHard) {
        return fail("persistent front lateness at budget without IDR should await a new IDR");
    }

    policy.reset();
    observation.frontLateMs = 0;
    observation.queueSpanMs = 1000;
    observation.hasLaterIdr = true;
    if (policy.observe(observation, now) != MediaCoreRecoveryAction::None ||
        policy.observe(observation, now + std::chrono::seconds(10)) !=
        MediaCoreRecoveryAction::None) {
        return fail("queue span alone must not trigger soft recovery");
    }

    observation.queueSpanMs = 0;
    observation.hasLaterIdr = false;
    if (policy.observe(observation, now + std::chrono::seconds(11)) !=
        MediaCoreRecoveryAction::None) {
        return fail("clearing queue span must keep a non-late stream stable");
    }

    observation.queueSpanMs = 0;
    observation.externalRequest = true;
    observation.hasLaterIdr = true;
    if (policy.observe(observation, now) !=
        MediaCoreRecoveryAction::SwitchToLatestIdr) {
        return fail("explicit catch-up should switch when a later IDR exists");
    }

    policy.beginCooldown(now, std::chrono::seconds(3));
    observation.externalRequest = false;
    observation.frontLateMs = 4000;
    observation.queueSpanMs = 4000;
    if (policy.observe(observation, now + std::chrono::seconds(2)) !=
        MediaCoreRecoveryAction::None) {
        return fail("cooldown should suppress repeated recovery operations");
    }
    if (policy.observe(observation, now + std::chrono::seconds(3)) !=
        MediaCoreRecoveryAction::None ||
        policy.observe(observation, now + std::chrono::seconds(3) +
            std::chrono::milliseconds(250)) !=
        MediaCoreRecoveryAction::SwitchToLatestIdr) {
        return fail("recovery should become eligible only after cooldown and hold expire");
    }

    policy.reset();
    observation.enabled = false;
    if (policy.observe(observation, now) != MediaCoreRecoveryAction::None) {
        return fail("disabled flow control should not initiate recovery");
    }

    // Exercise the real MediaCore worker with its built-in no-op renderer.
    // These tests request an explicit recovery so they do not depend on a
    // queue-span-only soft trigger (queue span is intentionally not
    // equivalent to wall-clock lateness).
    {
        MediaCore core;
        std::atomic<std::uint64_t> requests{0};
        core.setVideoKeyFrameRequestHandler(
            [&requests](const VideoKeyFrameRequest&) { ++requests; });
        if (!core.start(nullRendererOptions(), recoveryOptions())) {
            return fail("MediaCore should start with the no-op renderer");
        }
        core.openStream(videoDescriptor(1));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(1, 1, 0, true));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(1, 2, 100'000, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(1, 3, 600'000, true));
        core.requestCatchUp("test-latest-idr");
        if (!waitFor([&core]() { return core.stats().recoveries == 1; })) {
            return fail("queued latest IDR should complete one recovery");
        }
        const auto stats = core.stats();
        if (stats.catchUps != 1 || stats.videoResyncs != 1 ||
            stats.recoveryRequests != 0 || requests.load() != 0 ||
            stats.videoDelivered != 1) {
            return fail("latest-IDR recovery should have one switch/resync and no RPC");
        }
        core.stop();
    }

    // BackendClock audio treats an arrival pause and a sub-2-second cursor
    // mismatch as observations. Only the sequence loss is propagated as a
    // branch discontinuity; this is the MediaCore side of the Gst PLL fence.
    {
        MediaCore core;
        std::mutex submittedMutex;
        std::vector<nearcast::media::EncodedMediaChunkFlag> submittedFlags;
        MediaCoreTestHooks hooks;
        hooks.schedulingModeOverride = nearcast::media::SchedulingMode::BackendClock;
        hooks.submitAudio = [&submittedMutex, &submittedFlags](
                                const nearcast::media::EncodedMediaChunk& chunk) {
            std::lock_guard<std::mutex> lock(submittedMutex);
            submittedFlags.push_back(chunk.flags);
            return nearcast::media::SubmitResult::Submitted;
        };
        core.setTestHooks(std::move(hooks));
        auto renderOptions = nullRendererOptions();
        renderOptions.enableAudio = true;
        if (!core.start(renderOptions, recoveryOptions())) {
            return fail("MediaCore should start for BackendClock audio boundary test");
        }
        core.openStream(audioDescriptor(34));
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                       audioChunk(34, 1, 1'000'000ULL));
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                       audioChunk(34, 2, 1'250'000ULL));
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                       audioChunk(34, 4, 1'292'666ULL));
        if (!waitFor([&core]() { return core.stats().audioDelivered == 3; })) {
            core.stop();
            return fail("BackendClock audio boundary packets should be delivered");
        }
        const auto stats = core.stats();
        bool mismatchMarked = true;
        bool sequenceGapMarked = false;
        {
            std::lock_guard<std::mutex> lock(submittedMutex);
            if (submittedFlags.size() == 3) {
                mismatchMarked = nearcast::media::hasFlag(
                    submittedFlags[1],
                    nearcast::media::EncodedMediaChunkFlag::Discontinuity);
                sequenceGapMarked = nearcast::media::hasFlag(
                    submittedFlags[2],
                    nearcast::media::EncodedMediaChunkFlag::Discontinuity);
            }
        }
        if (stats.audioTimelineResets != 1 || mismatchMarked ||
            !sequenceGapMarked) {
            core.stop();
            return fail("BackendClock must ignore soft cursor mismatch but mark sequence loss");
        }
        core.stop();
    }

    // A blocked clocked backend must not replay an old AAC AU indefinitely.
    // Once the head is older than 500 ms, MediaCore records one catch-up and
    // resumes from a bounded recent ingress span.
    {
        MediaCore core;
        std::atomic<bool> submitStarted{false};
        std::atomic<std::int64_t> blockedAtTicks{0};
        MediaCoreTestHooks hooks;
        hooks.schedulingModeOverride = nearcast::media::SchedulingMode::BackendClock;
        hooks.submitAudio = [&submitStarted, &blockedAtTicks](const nearcast::media::EncodedMediaChunk&) {
            const auto now = std::chrono::steady_clock::now();
            if (!submitStarted.exchange(true)) {
                blockedAtTicks.store(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        now.time_since_epoch()).count());
            }
            const auto first = std::chrono::steady_clock::time_point(
                std::chrono::nanoseconds(blockedAtTicks.load()));
            return now - first >=
                    std::chrono::milliseconds(650)
                ? nearcast::media::SubmitResult::Submitted
                : nearcast::media::SubmitResult::WouldBlock;
        };
        core.setTestHooks(std::move(hooks));
        auto renderOptions = nullRendererOptions();
        renderOptions.enableAudio = true;
        if (!core.start(renderOptions, recoveryOptions())) {
            return fail("MediaCore should start for audio catch-up test");
        }
        core.openStream(audioDescriptor(35));
        for (std::uint32_t sequence = 1; sequence <= 15; ++sequence) {
            core.pushFrame(
                nearcast::media::EncodedMediaKind::Audio,
                audioChunk(35, sequence,
                           1'000'000ULL +
                               static_cast<std::uint64_t>(sequence - 1U) * 21'333ULL));
        }
        // The over-budget head is discarded while the latest bounded tail is
        // retained. A fresh packet arriving after the simulated backend has
        // drained proves that the single catch-up episode can resume.
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        core.pushFrame(
            nearcast::media::EncodedMediaKind::Audio,
            audioChunk(35, 16, 1'000'000ULL + 15ULL * 21'333ULL));
        if (!waitFor([&core]() {
                const auto stats = core.stats();
                return stats.audioCatchupCount != 0 &&
                    stats.audioDelivered != 0;
            }, std::chrono::seconds(3))) {
            core.stop();
            return fail("clocked audio WouldBlock must trigger bounded catch-up");
        }
        const auto catchupStats = core.stats();
        if (catchupStats.audioCatchupCount != 1 ||
            catchupStats.audioCatchupDroppedAu == 0 ||
            catchupStats.audioCoreQueueMs > 300) {
            std::cerr << "audio catch-up stats: count="
                      << catchupStats.audioCatchupCount
                      << " dropped=" << catchupStats.audioCatchupDroppedAu
                      << " coreMs=" << catchupStats.audioCoreQueueMs
                      << " delivered=" << catchupStats.audioDelivered << '\n';
            core.stop();
            return fail("audio catch-up must be single-episode and account for stale AUs");
        }
        core.stop();
    }

    // A Gst sink can accept every AU while its playback clock is still at the
    // playout lead. MediaCore must not turn that asynchronous branch state into
    // an audio catch-up: the Gst audio feeder owns its queue-age/PLL policy.
    {
        MediaCore core;
        std::atomic<std::uint64_t> submissions{0};
        MediaCoreTestHooks hooks;
        hooks.schedulingModeOverride = nearcast::media::SchedulingMode::BackendClock;
        hooks.submitAudio = [&submissions](
                                const nearcast::media::EncodedMediaChunk& chunk) {
            ++submissions;
            (void)chunk;
            return nearcast::media::SubmitResult::Submitted;
        };
        core.setTestHooks(std::move(hooks));
        auto renderOptions = nullRendererOptions();
        renderOptions.enableAudio = true;
        if (!core.start(renderOptions, recoveryOptions())) {
            return fail("MediaCore should start for accepted audio backlog test");
        }
        core.openStream(audioDescriptor(36));
        core.pushFrame(
            nearcast::media::EncodedMediaKind::Audio,
            audioChunk(36, 1, 1'000'000ULL));
        if (!waitFor([&core]() { return core.stats().audioDelivered == 1; })) {
            core.stop();
            return fail("accepted audio backlog test should establish playback");
        }

        core.pushFrame(
            nearcast::media::EncodedMediaKind::Audio,
            audioChunk(36, 2, 1'700'000ULL));
        if (!waitFor([&core]() { return core.stats().audioDelivered == 2; })) {
            core.stop();
            return fail("accepted audio must not wait for the sink playback cursor");
        }
        if (submissions.load() != 2 || core.stats().audioCatchupCount != 0) {
            core.stop();
            return fail("accepted audio must not trigger MediaCore catch-up");
        }

        core.pushFrame(
            nearcast::media::EncodedMediaKind::Audio,
            audioChunk(36, 3, 1'721'333ULL));
        if (!waitFor([&core]() { return core.stats().audioDelivered == 3; }) ||
            submissions.load() != 3) {
            core.stop();
            return fail("audio must continue independently of playback-cursor state");
        }
        if (core.stats().audioCatchupCount != 0) {
            core.stop();
            return fail("audio catch-up must remain branch-local");
        }
        core.stop();
    }

    {
        MediaCore core;
        std::mutex deliveredMutex;
        nearcast::media::EncodedMediaChunk delivered;
        MediaCoreTestHooks hooks;
        hooks.deliverVideo = [&deliveredMutex, &delivered](
                                 const nearcast::media::EncodedMediaChunk& chunk) {
            std::lock_guard<std::mutex> lock(deliveredMutex);
            delivered = chunk;
            return true;
        };
        core.setTestHooks(std::move(hooks));
        if (!core.start(nullRendererOptions(), recoveryOptions())) {
            return fail("MediaCore should start for queued IDR codec-config test");
        }
        core.openStream(videoDescriptor(11));
        const auto config = videoConfigChunk(11, 1, 0);
        const auto idr = bareIdrChunk(11, 3, 600'000);
        core.pushFrame(nearcast::media::EncodedMediaKind::Video, config);
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(11, 2, 100'000, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video, idr);
        core.requestCatchUp("test-bare-idr");
        if (!waitFor([&core]() { return core.stats().recoveries == 1; })) {
            core.stop();
            return fail("queued bare IDR should complete recovery");
        }
        {
            std::lock_guard<std::mutex> lock(deliveredMutex);
            if (!nearcast::media::hasFlag(
                    delivered.flags,
                    nearcast::media::EncodedMediaChunkFlag::Config) ||
                delivered.data.size() != config.data.size() + idr.data.size() ||
                !std::equal(config.data.begin(), config.data.end(), delivered.data.begin()) ||
                !std::equal(idr.data.begin(), idr.data.end(),
                            delivered.data.begin() +
                                static_cast<std::ptrdiff_t>(config.data.size()))) {
                core.stop();
                return fail("selected queued IDR must carry cached SPS/PPS before decoder flush");
            }
        }
        core.stop();
    }

    {
        MediaCore core;
        std::atomic<std::uint64_t> requests{0};
        std::atomic<std::uint64_t> recoveryCalls{0};
        std::atomic<std::uint64_t> requestRecoveryId{0};
        MediaCoreTestHooks hooks;
        hooks.recoverVideoDecoder = [&recoveryCalls](std::string_view) {
            ++recoveryCalls;
            return nearcast::media::VideoDecoderRecoveryResult::Flushed;
        };
        hooks.deliverVideo = [](const nearcast::media::EncodedMediaChunk&) {
            return true;
        };
        core.setTestHooks(std::move(hooks));
        core.setVideoKeyFrameRequestHandler(
            [&requests, &requestRecoveryId](const VideoKeyFrameRequest& request) {
                ++requests;
                requestRecoveryId.store(request.recoveryId);
            });
        auto options = recoveryOptions();
        options.maxVideoBytes = 100;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for atomic queue-budget test");
        }
        core.openStream(videoDescriptor(12));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       sizedVideoChunk(12, 1, 0, false, 6));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       sizedVideoChunk(12, 2, 100'000, false, 6));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       sizedVideoChunk(12, 3, 400'000, true, 60));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       sizedVideoChunk(12, 4, 600'000, false, 60));
        if (!waitFor([&core]() { return core.stats().recoveries == 1; })) {
            core.stop();
            return fail("retained safe IDR should finish memory-escalated incident");
        }
        const auto recovered = core.stats();
        if (requests.load() != 0 || requestRecoveryId.load() != 0 ||
            recovered.recoveryRequests != 0 || recoveryCalls.load() != 1 ||
            recovered.videoResyncs != 1 || recovered.decoderFlushRecoveries != 1 ||
            recovered.catchUps != 0) {
            core.stop();
            return fail("memory hard-limit must retain and resync the queued safe IDR");
        }
        core.stop();
    }

    {
        MediaCore core;
        std::atomic<std::uint64_t> requests{0};
        std::atomic<std::uint64_t> requestRecoveryId{0};
        core.setVideoKeyFrameRequestHandler(
            [&requests, &requestRecoveryId](const VideoKeyFrameRequest& request) {
                ++requests;
                requestRecoveryId.store(request.recoveryId);
            });
        auto options = recoveryOptions();
        options.maxVideoBytes = 32;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for oversized AU test");
        }
        core.openStream(videoDescriptor(13));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       sizedVideoChunk(13, 1, 0, true, 64));
        if (!waitFor([&requests]() { return requests.load() == 1; })) {
            core.stop();
            return fail("oversized IDR must explicitly request a replacement IDR");
        }
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       sizedVideoChunk(13, 2, 100'000, true, 64));
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        const auto stats = core.stats();
        if (requests.load() != 1 || requestRecoveryId.load() != 1 ||
            stats.recoveryRequests != 1 || stats.currentVideoQueueBytes != 0 ||
            stats.videoQueueDropped != 2 ||
            stats.recoveryState != VideoRecoveryState::AwaitingIdrHard) {
            core.stop();
            return fail("repeated oversized AUs must stay in one bounded hard incident");
        }
        core.stop();
    }

    {
        MediaCore core;
        BlockingGate slowAudioGate;
        BlockingGate drainingAudioGate;
        std::atomic<std::uint64_t> audioDeliveries{0};
        std::atomic<std::uint64_t> videoDeliveries{0};
        MediaCoreTestHooks hooks;
        hooks.deliverAudio = [&slowAudioGate, &drainingAudioGate, &audioDeliveries](
                                 const nearcast::media::EncodedMediaChunk&) {
            const auto delivery = ++audioDeliveries;
            if (delivery == 1) {
                slowAudioGate.enterAndWait();
            } else if (delivery == 2) {
                // Keep consuming the first retained packet blocked while a
                // second burst arrives. This reproduces the real failure:
                // previously every update to the queue head was stamped
                // explicit, causing a reset storm after the sink unblocked.
                drainingAudioGate.enterAndWait();
            }
        };
        hooks.deliverVideo = [&videoDeliveries](
                                 const nearcast::media::EncodedMediaChunk&) {
            ++videoDeliveries;
            return true;
        };
        core.setTestHooks(std::move(hooks));
        auto renderOptions = nullRendererOptions();
        renderOptions.enableAudio = true;
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        options.flowMode = MediaCoreFlowMode::Off;
        options.maxQueueLatencyMs = 0;
        if (!core.start(renderOptions, options)) {
            return fail("MediaCore should start for slow audio isolation test");
        }
        core.openStream(audioDescriptor(8));
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                       audioChunk(8, 1, 0));
        if (!slowAudioGate.waitUntilEntered()) {
            slowAudioGate.release();
            core.stop();
            return fail("fake slow audio sink should receive its first packet");
        }
        const auto audioBlockedAt = std::chrono::steady_clock::now();

        const auto pushStart = std::chrono::steady_clock::now();
        for (std::uint32_t sequence = 2; sequence <= 101; ++sequence) {
            const auto cursor = nearcast::media::samplesToUs(
                static_cast<std::uint64_t>(sequence - 1U) * 1024ULL, 48000);
            core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                           audioChunk(8, sequence, cursor));
        }
        const auto pushMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - pushStart).count();
        const auto queued = core.stats();
        // The audio ingress budget is one second so a HID burst can bridge
        // the observed 0.6--0.7 s quiet interval without dropping good AAC.
        // At 48 kHz/1024 samples that is at most about 47 retained packets.
        if (pushMs >= 100 || queued.currentAudioIngressFrames > 48 ||
            queued.currentAudioIngressBytes > 2ULL * 1024ULL * 1024ULL ||
            queued.audioIngressDrops == 0) {
            slowAudioGate.release();
            core.stop();
            return fail("slow audio sink must leave ingress nonblocking and bounded");
        }

        core.openStream(videoDescriptor(8));
        for (std::uint32_t sequence = 1; sequence <= 75; ++sequence) {
            core.pushFrame(
                nearcast::media::EncodedMediaKind::Video,
                videoChunk(8, sequence,
                           static_cast<std::uint64_t>(sequence - 1U) * 33'333ULL,
                           sequence == 1));
        }
        std::this_thread::sleep_until(audioBlockedAt + std::chrono::milliseconds(2500));
        const auto burstStats = core.stats();
        if (videoDeliveries.load() < 63 ||
            burstStats.videoTimestampDiscontinuities != 0) {
            slowAudioGate.release();
            core.stop();
            return fail("a valid multi-second video burst must sustain 25fps without a timestamp reset");
        }

        slowAudioGate.release();
        if (!drainingAudioGate.waitUntilEntered()) {
            drainingAudioGate.release();
            core.stop();
            return fail("trimmed audio ingress should begin draining after the slow sink unblocks");
        }
        for (std::uint32_t sequence = 102; sequence <= 201; ++sequence) {
            const auto cursor = nearcast::media::samplesToUs(
                static_cast<std::uint64_t>(sequence - 1U) * 1024ULL, 48000);
            core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                           audioChunk(8, sequence, cursor));
        }
        drainingAudioGate.release();
        if (!waitFor([&core]() {
                const auto stats = core.stats();
                return stats.currentAudioIngressFrames == 0 &&
                    stats.audioTimelineResets == 1;
            })) {
            core.stop();
            return fail("trimmed audio ingress should recover with one discontinuity reset");
        }
        core.stop();
    }

    {
        MediaCore core;
        std::atomic<int> clockPhase{0};
        MediaCoreTestHooks hooks;
        hooks.deliverAudio = [](const nearcast::media::EncodedMediaChunk&) {};
        hooks.audioPlaybackClockStats = [&clockPhase]() {
            nearcast::media::AudioPlaybackClockStats clock;
            const auto phase = clockPhase.load();
            if (phase == 1) {
                return clock;
            }
            clock.valid = true;
            clock.anchorValid = true;
            clock.anchorCursorUs = phase == 0 ? 1'000'000ULL : 9'000'000ULL;
            clock.playedFramesEstimate = 4'800;
            clock.sampleRate = 48'000;
            return clock;
        };
        core.setTestHooks(std::move(hooks));
        auto renderOptions = nullRendererOptions();
        renderOptions.enableAudio = true;
        if (!core.start(renderOptions, recoveryOptions())) {
            return fail("MediaCore should start for mute anchor test");
        }
        core.openStream(audioDescriptor(9));
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                       audioChunk(9, 1, 1'000'000ULL));
        if (!waitFor([&core]() { return core.stats().audioDelivered == 1; })) {
            core.stop();
            return fail("audio packet should establish initial playback anchor");
        }
        const auto beforeMute = core.stats();
        if (!beforeMute.audioPlaybackClockValid ||
            beforeMute.audioPlaybackMediaUs != 1'100'000ULL) {
            core.stop();
            return fail("initial audio playback anchor should map played frames");
        }
        clockPhase.store(1);
        core.setMuted(true);
        if (core.stats().audioPlaybackClockValid) {
            core.stop();
            return fail("mute should invalidate the cached WASAPI playback clock");
        }
        clockPhase.store(2);
        core.setMuted(false);
        const auto afterUnmute = core.stats();
        if (!afterUnmute.audioPlaybackClockValid ||
            afterUnmute.audioPlaybackMediaUs != 9'100'000ULL) {
            core.stop();
            return fail("unmute must use the restarted WASAPI cursor anchor");
        }
        core.stop();
    }

    // Keep ingress clock phase, actual playout phase, and queued audio media
    // distinct. Positive playout A/V means the presented video cursor leads
    // the audio sample-clock cursor; an unavailable Presented correlation
    // must remain invalid instead of appearing as a zero delta.
    {
        MediaCore core;
        std::atomic<bool> presentedValid{false};
        MediaCoreTestHooks hooks;
        hooks.deliverVideo = [](const nearcast::media::EncodedMediaChunk&) {
            return true;
        };
        hooks.deliverAudio = [](const nearcast::media::EncodedMediaChunk&) {};
        hooks.audioPlaybackClockStats = []() {
            nearcast::media::AudioPlaybackClockStats clock;
            clock.valid = true;
            clock.anchorValid = true;
            clock.anchorCursorUs = 1'000'000ULL;
            clock.playedFramesEstimate = 4'800;
            clock.sampleRate = 48'000;
            return clock;
        };
        hooks.presentedVideoSourceTimestampUs = [&presentedValid]()
            -> std::optional<std::uint64_t> {
            return presentedValid.load()
                ? std::optional<std::uint64_t>{1'120'000ULL}
                : std::nullopt;
        };
        core.setTestHooks(std::move(hooks));
        auto renderOptions = nullRendererOptions();
        renderOptions.enableAudio = true;
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        options.flowMode = MediaCoreFlowMode::Off;
        if (!core.start(renderOptions, options)) {
            return fail("MediaCore should start for A/V playout diagnostics test");
        }
        core.openStream(audioDescriptor(10));
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                       audioChunk(10, 1, 1'300'000ULL));
        if (!waitFor([&core]() { return core.stats().audioDelivered == 1; })) {
            core.stop();
            return fail("audio should establish the playout diagnostic clock");
        }
        if (core.stats().hasPlayoutAvDelta) {
            core.stop();
            return fail("missing Presented correlation must not report zero playout A/V");
        }

        presentedValid.store(true);
        core.openStream(videoDescriptor(10));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(10, 1, 1'250'000ULL, true));
        if (!waitFor([&core]() { return core.stats().videoDelivered == 1; })) {
            core.stop();
            return fail("video should reach the playout diagnostics test backend");
        }
        const auto diagnostics = core.stats();
        if (!diagnostics.hasInputAvDelta ||
            diagnostics.inputAvDeltaUs != -50'000) {
            core.stop();
            return fail("input A/V must use the latest device sampling cursors");
        }
        if (!diagnostics.hasPlayoutAvDelta ||
            diagnostics.playoutAvDeltaUs != 20'000) {
            core.stop();
            return fail("playout A/V must compare Presented video with audio sample clock");
        }
        if (!diagnostics.hasAudioBuffered || diagnostics.audioBufferedMs != 200) {
            core.stop();
            return fail("audio buffered media must compare ingress with playback cursor");
        }
        core.stop();
    }

    {
        MediaCore core;
        BlockingGate resetDeliveryGate;
        std::atomic<std::uint64_t> audioDeliveries{0};
        MediaCoreTestHooks hooks;
        hooks.deliverAudio = [&resetDeliveryGate, &audioDeliveries](
                                 const nearcast::media::EncodedMediaChunk&) {
            if (++audioDeliveries == 2) {
                resetDeliveryGate.enterAndWait();
            }
        };
        hooks.audioPlaybackClockStats = []() {
            nearcast::media::AudioPlaybackClockStats clock;
            clock.valid = true;
            clock.anchorValid = true;
            clock.anchorCursorUs = 1'000'000ULL;
            clock.playedFramesEstimate = 4'800;
            clock.sampleRate = 48'000;
            return clock;
        };
        core.setTestHooks(std::move(hooks));
        auto renderOptions = nullRendererOptions();
        renderOptions.enableAudio = true;
        auto options = recoveryOptions();
        options.avSyncMode = MediaCoreAvSyncMode::AudioMaster;
        if (!core.start(renderOptions, options)) {
            return fail("MediaCore should start for audio reset clock-fence test");
        }
        core.openStream(audioDescriptor(14));
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                       audioChunk(14, 1, 1'000'000ULL));
        if (!waitFor([&core]() { return core.stats().audioDelivered == 1; })) {
            resetDeliveryGate.release();
            core.stop();
            return fail("first audio packet should establish playback clock");
        }
        auto discontinuity = audioChunk(14, 2, 9'000'000ULL);
        discontinuity.flags |= nearcast::media::EncodedMediaChunkFlag::Discontinuity;
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio, discontinuity);
        if (!resetDeliveryGate.waitUntilEntered()) {
            resetDeliveryGate.release();
            core.stop();
            return fail("discontinuous packet should reach the blocked fake sink");
        }
        const auto resetting = core.stats();
        if (resetting.audioPlaybackClockValid || !resetting.audioMasterFallback) {
            resetDeliveryGate.release();
            core.stop();
            return fail("timeline reset must fence the old WASAPI clock before renderer reset");
        }
        resetDeliveryGate.release();
        if (!waitFor([&core]() {
                const auto stats = core.stats();
                return stats.audioDelivered == 2 && stats.audioPlaybackClockValid;
            })) {
            core.stop();
            return fail("audio playback clock should recover after the reset packet is written");
        }
        core.stop();
    }

    // Sequence/timestamp analysis can discover a device-clock boundary even
    // when the incoming packet did not carry an explicit flag.  The exact
    // packet submitted after ResetAudio must carry DISCONT so a BackendClock
    // renderer can distinguish a local branch reset from an invalid shared
    // source-time mapping.
    {
        MediaCore core;
        std::mutex submittedMutex;
        std::vector<nearcast::media::EncodedMediaChunkFlag> submittedFlags;
        MediaCoreTestHooks hooks;
        hooks.submitAudio = [&submittedMutex, &submittedFlags](
                                const nearcast::media::EncodedMediaChunk& chunk) {
            std::lock_guard<std::mutex> lock(submittedMutex);
            submittedFlags.push_back(chunk.flags);
            return nearcast::media::SubmitResult::Submitted;
        };
        core.setTestHooks(std::move(hooks));
        auto renderOptions = nullRendererOptions();
        renderOptions.enableAudio = true;
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        if (!core.start(renderOptions, options)) {
            return fail("MediaCore should start for implicit audio discontinuity propagation test");
        }
        core.openStream(audioDescriptor(33));
        auto first = audioChunk(33, 1, 1'000'000ULL);
        first.sourceTimestampUs = first.cursor;
        first.sourceTimestampValid = true;
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                       first);
        if (!waitFor([&core]() { return core.stats().audioDelivered == 1; })) {
            core.stop();
            return fail("baseline audio packet should reach the backend");
        }
        // Continuous sequence plus a large device timestamp change produces
        // CursorMismatch without relying on an incoming DISCONT flag.
        auto mismatch = audioChunk(33, 2, 9'000'000ULL);
        mismatch.sourceTimestampUs = mismatch.cursor;
        mismatch.sourceTimestampValid = true;
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                       mismatch);
        if (!waitFor([&core]() { return core.stats().audioDelivered == 2; })) {
            core.stop();
            return fail("cursor-mismatch audio packet should reach the backend");
        }
        // After the mismatch re-anchor, skip one packet while keeping the
        // source timestamp plausible to exercise SequenceGap independently.
        auto sequenceGap = audioChunk(33, 4, 9'042'666ULL);
        sequenceGap.sourceTimestampUs = sequenceGap.cursor;
        sequenceGap.sourceTimestampValid = true;
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                       sequenceGap);
        if (!waitFor([&core]() { return core.stats().audioDelivered == 3; })) {
            core.stop();
            return fail("implicit audio discontinuity packets should reach the backend");
        }
        const auto stats = core.stats();
        bool mismatchMarked = false;
        bool sequenceGapMarked = false;
        {
            std::lock_guard<std::mutex> lock(submittedMutex);
            if (submittedFlags.size() == 3) {
                mismatchMarked = nearcast::media::hasFlag(
                    submittedFlags[1],
                    nearcast::media::EncodedMediaChunkFlag::Discontinuity);
                sequenceGapMarked = nearcast::media::hasFlag(
                    submittedFlags[2],
                    nearcast::media::EncodedMediaChunkFlag::Discontinuity);
            }
        }
        if (stats.audioTimelineResets != 2 || !mismatchMarked ||
            !sequenceGapMarked) {
            core.stop();
            return fail("CursorMismatch and SequenceGap resets must propagate DISCONT");
        }
        core.stop();
    }

    {
        MediaCore core;
        BlockingGate decodeGate;
        std::atomic<std::uint64_t> recoveryCalls{0};
        MediaCoreTestHooks hooks;
        hooks.recoverVideoDecoder = [&recoveryCalls](std::string_view) {
            ++recoveryCalls;
            return nearcast::media::VideoDecoderRecoveryResult::Flushed;
        };
        hooks.deliverVideo = [&decodeGate](const nearcast::media::EncodedMediaChunk&) {
            decodeGate.enterAndWait();
            return true;
        };
        core.setTestHooks(std::move(hooks));
        if (!core.start(nullRendererOptions(), recoveryOptions())) {
            return fail("MediaCore should start for cooldown gating test");
        }
        core.openStream(videoDescriptor(4));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(4, 1, 0, true));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(4, 2, 100'000, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(4, 3, 600'000, true));
        core.requestCatchUp("test-cooldown");
        if (!decodeGate.waitUntilEntered()) {
            decodeGate.release();
            core.stop();
            return fail("recovery AU should reach the fake decoder");
        }
        const auto beforeDecode = core.stats();
        if (recoveryCalls.load() != 1 || beforeDecode.recoveries != 0 ||
            beforeDecode.recoveryState != VideoRecoveryState::Switching ||
            beforeDecode.decoderFlushRecoveries != 1) {
            decodeGate.release();
            core.stop();
            return fail("flush completion alone must not enter cooldown");
        }
        decodeGate.release();
        if (!waitFor([&core]() { return core.stats().recoveries == 1; })) {
            core.stop();
            return fail("successful recovery AU decode should enter cooldown");
        }
        core.stop();
    }

    {
        MediaCore core;
        std::atomic<std::uint64_t> recoveryCalls{0};
        std::atomic<std::uint64_t> deliveryCalls{0};
        std::atomic<std::uint64_t> requests{0};
        MediaCoreTestHooks hooks;
        hooks.recoverVideoDecoder = [&recoveryCalls](std::string_view) {
            ++recoveryCalls;
            return nearcast::media::VideoDecoderRecoveryResult::Flushed;
        };
        hooks.deliverVideo = [&deliveryCalls](const nearcast::media::EncodedMediaChunk&) {
            return ++deliveryCalls != 1;
        };
        core.setTestHooks(std::move(hooks));
        core.setVideoKeyFrameRequestHandler(
            [&requests](const VideoKeyFrameRequest&) { ++requests; });
        if (!core.start(nullRendererOptions(), recoveryOptions())) {
            return fail("MediaCore should start for failed recovery AU test");
        }
        core.openStream(videoDescriptor(5));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(5, 1, 0, true));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(5, 2, 100'000, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(5, 3, 600'000, true));
        core.requestCatchUp("test-failed-recovery");
        if (!waitFor([&requests]() { return requests.load() == 1; })) {
            core.stop();
            return fail("failed recovery AU should return to hard IDR wait");
        }
        const auto failed = core.stats();
        if (failed.recoveries != 0 ||
            failed.recoveryState != VideoRecoveryState::AwaitingIdrHard) {
            core.stop();
            return fail("failed recovery AU must not start cooldown");
        }
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(5, 4, 700'000, true));
        if (!waitFor([&core]() { return core.stats().recoveries == 1; })) {
            core.stop();
            return fail("next IDR should finish the existing recovery incident");
        }
        const auto recovered = core.stats();
        if (recoveryCalls.load() != 1 || deliveryCalls.load() != 2 ||
            requests.load() != 1 || recovered.decoderFlushRecoveries != 1 ||
            recovered.videoResyncs != 1) {
            core.stop();
            return fail("failed recovery incident must not repeat flush/request/resync");
        }
        core.stop();
    }

    {
        MediaCore core;
        BlockingGate recoveryGate;
        std::atomic<std::uint64_t> deliveryCalls{0};
        MediaCoreTestHooks hooks;
        hooks.recoverVideoDecoder = [&recoveryGate](std::string_view) {
            recoveryGate.enterAndWait();
            return nearcast::media::VideoDecoderRecoveryResult::Flushed;
        };
        hooks.deliverVideo = [&deliveryCalls](const nearcast::media::EncodedMediaChunk&) {
            ++deliveryCalls;
            return true;
        };
        core.setTestHooks(std::move(hooks));
        if (!core.start(nullRendererOptions(), recoveryOptions())) {
            return fail("MediaCore should start for recovery token test");
        }
        core.openStream(videoDescriptor(6));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(6, 1, 0, true));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(6, 2, 100'000, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(6, 3, 600'000, true));
        core.requestCatchUp("test-generation-token");
        if (!recoveryGate.waitUntilEntered()) {
            recoveryGate.release();
            core.stop();
            return fail("recovery hook should block before generation replacement");
        }
        core.openStream(videoDescriptor(7));
        auto immediate = recoveryOptions();
        immediate.initialBufferMs = 0;
        core.updateFlowOptions(immediate);
        recoveryGate.release();
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(7, 1, 0, true));
        if (!waitFor([&deliveryCalls]() { return deliveryCalls.load() == 1; })) {
            core.stop();
            return fail("replacement generation should continue after stale recovery returns");
        }
        const auto stats = core.stats();
        if (stats.recoveries != 0 || stats.decoderFlushRecoveries != 0 ||
            stats.videoDelivered != 1 ||
            stats.recoveryState != VideoRecoveryState::Stable) {
            core.stop();
            return fail("stale recovery result must not mutate replacement generation");
        }
        core.stop();
    }

    {
        MediaCore core;
        std::atomic<std::uint64_t> requests{0};
        core.setVideoKeyFrameRequestHandler(
            [&requests](const VideoKeyFrameRequest&) { ++requests; });
        if (!core.start(nullRendererOptions(), recoveryOptions())) {
            return fail("MediaCore should start for hard recovery test");
        }
        core.openStream(videoDescriptor(2));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(2, 1, 0, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(2, 2, 600'000, false));
        core.requestCatchUp("test-hard-recovery");
        if (!waitFor([&requests]() { return requests.load() == 1; })) {
            return fail("queue budget without IDR should request exactly one IDR");
        }
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(2, 3, 700'000, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(2, 4, 800'000, true));
        if (!waitFor([&core]() { return core.stats().recoveries == 1; })) {
            return fail("hard recovery should complete when its IDR is consumed");
        }
        const auto stats = core.stats();
        if (requests.load() != 1 || stats.recoveryRequests != 1 ||
            stats.videoResyncs != 1 || stats.recoveries != 1) {
            return fail("one hard incident must have one request/resync/recovery");
        }
        core.stop();
    }

    {
        MediaCore core;
        std::atomic<std::uint64_t> requests{0};
        core.setVideoKeyFrameRequestHandler(
            [&core, &requests](const VideoKeyFrameRequest&) {
                ++requests;
                // Reproduce the old empty-queue race: the handler runs while
                // the worker has released its mutex and synchronously flushes
                // the queue before the worker re-acquires it.
                core.flush();
            });
        if (!core.start(nullRendererOptions(), recoveryOptions())) {
            return fail("MediaCore should start for callback flush test");
        }
        core.openStream(videoDescriptor(3));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(3, 1, 0, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(3, 2, 600'000, false));
        core.requestCatchUp("test-callback-flush");
        if (!waitFor([&requests]() { return requests.load() == 1; }) ||
            core.stats().flushes < 2) {
            return fail("synchronous request callback flush should complete without queue access");
        }
        core.stop();
    }

    // An explicit catch-up request must wake the video worker even when the
    // encoded FIFO is currently empty.  The stream key is retained for the
    // active generation so the hard-recovery request remains addressable; a
    // wait predicate that only watches queue/pending-request state loses this
    // request forever.
    {
        MediaCore core;
        std::atomic<std::uint64_t> requests{0};
        core.setVideoKeyFrameRequestHandler(
            [&requests](const VideoKeyFrameRequest& request) {
                if (request.streamId == 7) {
                    ++requests;
                }
            });
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        options.maxFutureWaitMs = 2;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for empty-queue catch-up test");
        }
        core.openStream(videoDescriptor(4));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(4, 1, 0, true));
        if (!waitFor([&core]() { return core.stats().videoDelivered >= 1; })) {
            core.stop();
            return fail("seed frame should drain before empty-queue catch-up");
        }
        core.requestCatchUp("empty-queue-catch-up");
        if (!waitFor([&requests]() { return requests.load() == 1; })) {
            core.stop();
            return fail("empty-queue catch-up must issue one keyframe request");
        }
        const auto waiting = core.stats();
        if (waiting.recoveryRequests != 1 ||
            waiting.recoveryState != VideoRecoveryState::AwaitingIdrHard) {
            core.stop();
            return fail("empty-queue catch-up must enter one hard recovery incident");
        }
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(4, 2, 33'333, true));
        if (!waitFor([&core]() { return core.stats().recoveries == 1; })) {
            core.stop();
            return fail("empty-queue catch-up should recover on the next IDR");
        }
        const auto recovered = core.stats();
        if (requests.load() != 1 || recovered.videoResyncs != 1 ||
            recovered.recoveries != 1) {
            core.stop();
            return fail("empty-queue catch-up must request/resync/recover once");
        }
        core.stop();
    }

    // If the worker is held in a synchronous decode/present call while a
    // burst supplies multiple random-access points, recovery must consume the
    // newest complete IDR, not the first one that happened to arrive.
    {
        MediaCore core;
        BlockingGate firstDeliveryGate;
        std::mutex deliveredMutex;
        std::vector<std::uint64_t> deliveredCursors;
        std::atomic<std::uint64_t> deliveries{0};
        MediaCoreTestHooks hooks;
        hooks.deliverVideo = [&firstDeliveryGate, &deliveredMutex, &deliveredCursors,
                              &deliveries](const nearcast::media::EncodedMediaChunk& chunk) {
            const auto index = ++deliveries;
            {
                std::lock_guard<std::mutex> lock(deliveredMutex);
                deliveredCursors.push_back(chunk.cursor);
            }
            if (index == 1) {
                firstDeliveryGate.enterAndWait();
            }
            return true;
        };
        core.setTestHooks(std::move(hooks));
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for latest-IDR selection test");
        }
        core.openStream(videoDescriptor(20));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(20, 1, 0, true));
        if (!firstDeliveryGate.waitUntilEntered()) {
            firstDeliveryGate.release();
            core.stop();
            return fail("first video delivery should be held for latest-IDR test");
        }
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(20, 2, 100'000, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(20, 3, 600'000, true));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(20, 4, 1'200'000, true));
        core.requestCatchUp("test-newest-queued-idr");
        firstDeliveryGate.release();
        if (!waitFor([&core]() { return core.stats().recoveries == 1; })) {
            core.stop();
            return fail("latest queued IDR should finish one recovery incident");
        }
        {
            std::lock_guard<std::mutex> lock(deliveredMutex);
            if (deliveredCursors.size() < 2 || deliveredCursors.back() != 1'200'000ULL) {
                core.stop();
                return fail("recovery must consume the newest queued IDR cursor");
            }
        }
        const auto stats = core.stats();
        if (stats.videoResyncs != 1 || stats.catchUps != 1) {
            core.stop();
            return fail("latest-IDR selection must resync exactly once");
        }
        core.stop();
    }

    // A generation replacement while a hard recovery is waiting must
    // invalidate that target before any decoder flush is attempted.  Use a
    // sequence gap here so the trigger is an integrity fault, not queue span.
    {
        MediaCore core;
        std::atomic<std::uint64_t> recoveryCalls{0};
        std::atomic<std::uint64_t> deliveredGeneration{0};
        BlockingGate firstDeliveryGate;
        std::atomic<bool> blockFirstDelivery{true};
        MediaCoreTestHooks hooks;
        hooks.recoverVideoDecoder = [&recoveryCalls](std::string_view) {
            ++recoveryCalls;
            return nearcast::media::VideoDecoderRecoveryResult::Flushed;
        };
        hooks.deliverVideo = [&deliveredGeneration, &firstDeliveryGate, &blockFirstDelivery](
                                 const nearcast::media::EncodedMediaChunk& chunk) {
            if (blockFirstDelivery.exchange(false)) {
                firstDeliveryGate.enterAndWait();
            }
            deliveredGeneration.store(chunk.key.generation);
            return true;
        };
        core.setTestHooks(std::move(hooks));
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        options.catchUpRecoveryBufferMs = 500;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for future-recovery generation test");
        }
        core.openStream(videoDescriptor(21));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(21, 1, 0, true));
        if (!firstDeliveryGate.waitUntilEntered()) {
            core.stop();
            return fail("first video delivery should enter the controlled stall");
        }
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(21, 3, 600'000, false));
        if (!waitFor([&core]() {
                return core.stats().recoveryState == VideoRecoveryState::AwaitingIdrHard;
            })) {
            firstDeliveryGate.release();
            core.stop();
            return fail("sequence-gap recovery should be pending before replacement");
        }
        core.openStream(videoDescriptor(22));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(22, 1, 0, true));
        firstDeliveryGate.release();
        if (!waitFor([&deliveredGeneration]() {
                return deliveredGeneration.load() == 22;
            })) {
            core.stop();
            return fail("replacement generation should continue after future target cancel");
        }
        if (recoveryCalls.load() != 0 || core.stats().decoderFlushRecoveries != 0) {
            core.stop();
            return fail("stale future recovery must not flush the replacement decoder");
        }
        core.stop();
    }

    // SPS and PPS may arrive as independent configuration access units.  A
    // later bare IDR must receive both parameter sets before recovery decode.
    {
        MediaCore core;
        std::mutex deliveredMutex;
        nearcast::media::EncodedMediaChunk delivered;
        MediaCoreTestHooks hooks;
        hooks.deliverVideo = [&deliveredMutex, &delivered](
                                 const nearcast::media::EncodedMediaChunk& chunk) {
            std::lock_guard<std::mutex> lock(deliveredMutex);
            delivered = chunk;
            return true;
        };
        core.setTestHooks(std::move(hooks));
        if (!core.start(nullRendererOptions(), recoveryOptions())) {
            return fail("MediaCore should start for split SPS/PPS recovery test");
        }
        core.openStream(videoDescriptor(23));
        const auto sps = videoConfigNalChunk(23, 1, 0, 0x67);
        const auto pps = videoConfigNalChunk(23, 2, 100'000, 0x68);
        core.pushFrame(nearcast::media::EncodedMediaKind::Video, sps);
        core.pushFrame(nearcast::media::EncodedMediaKind::Video, pps);
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(23, 3, 200'000, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(23, 5, 600'000, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       bareIdrChunk(23, 6, 700'000));
        if (!waitFor([&core]() { return core.stats().recoveries == 1; })) {
            core.stop();
            return fail("split SPS/PPS stream should recover on the next IDR");
        }
        {
            std::lock_guard<std::mutex> lock(deliveredMutex);
            const auto expectedPrefix = sps.data.size() + pps.data.size();
            if (delivered.data.size() != expectedPrefix + bareIdrChunk(23, 6, 700'000).data.size() ||
                !std::equal(sps.data.begin(), sps.data.end(), delivered.data.begin()) ||
                !std::equal(pps.data.begin(), pps.data.end(),
                             delivered.data.begin() + static_cast<std::ptrdiff_t>(sps.data.size()))) {
                core.stop();
                return fail("recovery IDR must be prefixed with cached SPS and PPS");
            }
        }
        core.stop();
    }

    // A multi-chunk oversized AU must remain in drain mode through its EOF;
    // its continuation cannot become a second partial access unit or trigger
    // another request in the same hard incident.
    {
        MediaCore core;
        std::atomic<std::uint64_t> requests{0};
        core.setVideoKeyFrameRequestHandler(
            [&requests](const VideoKeyFrameRequest&) { ++requests; });
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        options.maxVideoBytes = 32;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for multi-chunk oversized test");
        }
        core.openStream(videoDescriptor(24));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunkWithoutEof(24, 1, 0, false, 20));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunkWithoutEof(24, 2, 0, false, 20));
        if (!waitFor([&requests]() { return requests.load() == 1; })) {
            core.stop();
            return fail("oversized multi-chunk AU should request one replacement IDR");
        }
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       sizedVideoChunk(24, 3, 0, true, 20));
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        if (requests.load() != 1 || core.stats().videoDelivered != 0) {
            core.stop();
            return fail("oversized AU continuation must be drained without a second decode");
        }
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(24, 4, 100'000, true));
        if (!waitFor([&core]() { return core.stats().recoveries == 1; })) {
            core.stop();
            return fail("post-oversize IDR should finish the hard incident");
        }
        core.stop();
    }

    // Hard faults during Cooldown start a new incident instead of reusing the
    // previous request/flush latch.
    {
        MediaCore core;
        std::atomic<std::uint64_t> requests{0};
        std::atomic<std::uint64_t> firstRecoveryId{0};
        std::atomic<std::uint64_t> secondRecoveryId{0};
        std::atomic<std::uint64_t> recoveryCalls{0};
        MediaCoreTestHooks hooks;
        hooks.recoverVideoDecoder = [&recoveryCalls](std::string_view) {
            ++recoveryCalls;
            return nearcast::media::VideoDecoderRecoveryResult::Flushed;
        };
        hooks.deliverVideo = [](const nearcast::media::EncodedMediaChunk&) { return true; };
        core.setTestHooks(std::move(hooks));
        core.setVideoKeyFrameRequestHandler(
            [&requests, &firstRecoveryId, &secondRecoveryId](const VideoKeyFrameRequest& request) {
                const auto count = ++requests;
                if (count == 1) {
                    firstRecoveryId.store(request.recoveryId);
                } else if (count == 2) {
                    secondRecoveryId.store(request.recoveryId);
                }
            });
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for cooldown incident test");
        }
        core.openStream(videoDescriptor(25));
        auto initialHardFault = videoChunk(25, 1, 0, false);
        initialHardFault.flags |= nearcast::media::EncodedMediaChunkFlag::Discontinuity;
        core.pushFrame(nearcast::media::EncodedMediaKind::Video, initialHardFault);
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(25, 2, 600'000, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(25, 3, 700'000, true));
        if (!waitFor([&requests]() { return requests.load() == 1; })) {
            core.stop();
            return fail("first hard recovery should request an IDR");
        }
        if (!waitFor([&core]() { return core.stats().recoveries == 1; })) {
            core.stop();
            return fail("first recovery should enter cooldown");
        }
        auto hard = videoChunk(25, 4, 700'000, false);
        hard.flags |= nearcast::media::EncodedMediaChunkFlag::Discontinuity;
        core.pushFrame(nearcast::media::EncodedMediaKind::Video, hard);
        if (!waitFor([&requests]() { return requests.load() == 2; })) {
            core.stop();
            return fail("cooldown hard fault should request a new IDR");
        }
        if (firstRecoveryId.load() == 0 || secondRecoveryId.load() == firstRecoveryId.load() ||
            core.stats().recoveryRequests != 2) {
            core.stop();
            return fail("cooldown hard fault must allocate a fresh recovery incident");
        }
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(25, 5, 800'000, true));
        if (!waitFor([&core]() { return core.stats().recoveries == 2; }) ||
            recoveryCalls.load() != 2) {
            core.stop();
            return fail("new cooldown incident should flush and recover exactly once");
        }
        core.stop();
    }

    // A slow audio sink may return after Close/Open has already advanced the
    // lifecycle.  Its old completion must not restore the old playback clock
    // or count as a frame in the replacement generation.
    {
        MediaCore core;
        BlockingGate audioGate;
        std::atomic<std::uint64_t> hookDeliveries{0};
        std::atomic<int> clockPhase{1};
        MediaCoreTestHooks hooks;
        hooks.deliverAudio = [&audioGate, &hookDeliveries](
                                  const nearcast::media::EncodedMediaChunk&) {
            if (++hookDeliveries == 1) {
                audioGate.enterAndWait();
            }
        };
        hooks.audioPlaybackClockStats = [&clockPhase]() {
            nearcast::media::AudioPlaybackClockStats clock;
            clock.valid = true;
            clock.anchorValid = true;
            clock.anchorCursorUs = clockPhase.load() == 1 ? 1'000'000ULL : 9'000'000ULL;
            clock.sampleRate = 48'000;
            return clock;
        };
        core.setTestHooks(std::move(hooks));
        auto renderOptions = nullRendererOptions();
        renderOptions.enableAudio = true;
        if (!core.start(renderOptions, recoveryOptions())) {
            return fail("MediaCore should start for audio lifecycle fence test");
        }
        core.openStream(audioDescriptor(26));
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                       audioChunk(26, 1, 1'000'000ULL));
        if (!audioGate.waitUntilEntered()) {
            audioGate.release();
            core.stop();
            return fail("audio worker should enter the lifecycle fence gate");
        }
        clockPhase.store(2);
        core.closeStream(nearcast::media::EncodedMediaKind::Audio, 9);
        core.openStream(audioDescriptor(27));
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                       audioChunk(27, 1, 9'000'000ULL));
        audioGate.release();
        if (!waitFor([&core]() {
                const auto stats = core.stats();
                return stats.audioDelivered == 1 && stats.audioPlaybackClockValid;
            })) {
            core.stop();
            return fail("replacement audio generation should establish a fresh clock");
        }
        const auto stats = core.stats();
        if (hookDeliveries.load() != 2 || stats.audioPlaybackMediaUs != 9'000'000ULL) {
            core.stop();
            return fail("stale audio completion must not restore the old playback anchor");
        }
        core.stop();
    }

    // A delayed Close for an old generation must not terminate a replacement
    // which reused the same stream id. The full key is the lifecycle fence;
    // this also covers the interval before the replacement's first AU has
    // established MediaCore's sequence key.
    {
        MediaCore core;
        std::atomic<std::uint64_t> videoDeliveries{0};
        std::atomic<std::uint64_t> audioDeliveries{0};
        MediaCoreTestHooks hooks;
        hooks.deliverVideo = [&videoDeliveries](
                                 const nearcast::media::EncodedMediaChunk&) {
            ++videoDeliveries;
            return true;
        };
        hooks.deliverAudio = [&audioDeliveries](
                                 const nearcast::media::EncodedMediaChunk&) {
            ++audioDeliveries;
        };
        core.setTestHooks(std::move(hooks));
        auto renderOptions = nullRendererOptions();
        renderOptions.enableAudio = true;
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        options.flowMode = MediaCoreFlowMode::Off;
        if (!core.start(renderOptions, options)) {
            return fail("MediaCore should start for generation-close fence test");
        }

        core.openStream(videoDescriptor(30));
        core.openStream(videoDescriptor(31));
        core.closeStream(
            nearcast::media::EncodedMediaKind::Video, videoDescriptor(30).key);
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(31, 1, 1'000'000ULL, true));
        if (!waitFor([&videoDeliveries]() { return videoDeliveries.load() == 1; })) {
            core.stop();
            return fail("old video generation Close must not stop its replacement");
        }

        core.openStream(audioDescriptor(30));
        core.openStream(audioDescriptor(31));
        core.closeStream(
            nearcast::media::EncodedMediaKind::Audio, audioDescriptor(30).key);
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio,
                       audioChunk(31, 1, 1'000'000ULL));
        if (!waitFor([&audioDeliveries]() { return audioDeliveries.load() == 1; })) {
            core.stop();
            return fail("old audio generation Close must not stop its replacement");
        }
        core.stop();
    }

    // A Presented event can already have left Gst's dispatcher while a new
    // generation opens. The HWND visibility fence must compare the event's
    // complete key, not only a boolean "presentation enabled" latch.
    {
        const auto active = videoDescriptor(32).key;
        const auto old = videoDescriptor(31).key;
        if (nearcast::media::backendPresentationEventMatches(true, active, old)) {
            return fail("late Presented from an old generation must be rejected");
        }
        if (!nearcast::media::backendPresentationEventMatches(true, active, active)) {
            return fail("Presented from the active generation should be accepted");
        }
        if (nearcast::media::backendPresentationEventMatches(false, active, active)) {
            return fail("hidden Gst window must reject Presented until the next Open");
        }

        const auto firstEpoch = nearcast::media::allocateRenderPipelineEpoch();
        const auto secondEpoch = nearcast::media::allocateRenderPipelineEpoch();
        if (firstEpoch == 0 || secondEpoch <= firstEpoch) {
            return fail("render pipeline epochs must be non-zero and process-monotonic");
        }
        nearcast::media::BackendEvent event;
        event.pipelineEpoch = secondEpoch;
        if (!nearcast::media::backendEventEpochMatches(secondEpoch, event) ||
            nearcast::media::backendEventEpochMatches(firstEpoch, event) ||
            nearcast::media::backendEventEpochMatches(0, event)) {
            return fail("backend events must be fenced by the active pipeline epoch");
        }
    }

    // Queue-head residence time is a wall-clock metric.  It must continue to
    // grow even when a single queued AU is still in the future (frontLate=0)
    // and therefore has no media cursor span to another AU.
    {
        MediaCore core;
        BlockingGate videoGate;
        std::atomic<std::uint64_t> deliveries{0};
        MediaCoreTestHooks hooks;
        hooks.deliverVideo = [&videoGate, &deliveries](
                                 const nearcast::media::EncodedMediaChunk&) {
            if (++deliveries == 1) {
                videoGate.enterAndWait();
            }
            return true;
        };
        core.setTestHooks(std::move(hooks));
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        options.flowMode = MediaCoreFlowMode::Off;
        options.maxQueueLatencyMs = 0;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for front queue age test");
        }
        core.openStream(videoDescriptor(28));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(28, 1, 0, true));
        if (!videoGate.waitUntilEntered()) {
            videoGate.release();
            core.stop();
            return fail("front queue age test should block the first delivery");
        }
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(28, 2, 1'000'000, false));
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        const auto stats = core.stats();
        if (stats.currentVideoQueueFrames != 1 || stats.frontQueueAgeMs < 15 ||
            stats.frontLateMs != 0 || stats.queueSpanMs != 0) {
            videoGate.release();
            core.stop();
            return fail("frontQueueAge must remain independent from frontLate and queueSpan");
        }
        videoGate.release();
        core.stop();
    }

    // Backend flow-control/lifecycle results are not decoder failures.  They
    // may drop a dequeued AU, but they must not create a hard-IDR incident.
    {
        MediaCore core;
        std::atomic<std::uint64_t> submissions{0};
        MediaCoreTestHooks hooks;
        hooks.submitVideo = [&submissions](const nearcast::media::EncodedMediaChunk&) {
            switch (++submissions) {
            case 1:
                return nearcast::media::SubmitResult::WouldBlock;
            case 2:
                return nearcast::media::SubmitResult::Submitted;
            case 3:
                return nearcast::media::SubmitResult::Stale;
            default:
                return nearcast::media::SubmitResult::Stopped;
            }
        };
        core.setTestHooks(std::move(hooks));
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        options.flowMode = MediaCoreFlowMode::Off;
        options.maxQueueLatencyMs = 0;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for typed submit result test");
        }
        core.openStream(videoDescriptor(29));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(29, 1, 0, true));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(29, 2, 33'333, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(29, 3, 66'666, false));
        if (!waitFor([&submissions]() { return submissions.load() == 4; })) {
            core.stop();
            return fail("typed submit result test should retry and submit all AUs");
        }
        const auto stats = core.stats();
        if (stats.recoveryRequests != 0 || stats.recoveries != 0 ||
            stats.recoveryState != VideoRecoveryState::Stable ||
            stats.videoQueueDropped != 1 || stats.videoDelivered != 2) {
            core.stop();
            return fail("WouldBlock/Stale/Stopped must not trigger decoder hard recovery");
        }
        core.stop();
    }

    // A recovery IDR may be accepted by MediaCore while the backend ingress
    // queue is temporarily full.  Repeated WouldBlock results must retry that
    // exact AU in Switching; they must not put the worker back into
    // AwaitingIdrHard and resync/log the same cursor over and over.
    {
        MediaCore core;
        std::atomic<std::uint64_t> submissions{0};
        std::atomic<std::uint64_t> recoveryCalls{0};
        MediaCoreTestHooks hooks;
        hooks.recoverVideoDecoder = [&recoveryCalls](std::string_view) {
            ++recoveryCalls;
            return nearcast::media::VideoDecoderRecoveryResult::Flushed;
        };
        hooks.submitVideo = [&submissions](
                                const nearcast::media::EncodedMediaChunk&) {
            // Include enough failures to cover several worker iterations, not
            // just one transient retry.
            return ++submissions <= 8
                ? nearcast::media::SubmitResult::WouldBlock
                : nearcast::media::SubmitResult::Submitted;
        };
        core.setTestHooks(std::move(hooks));
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        options.catchUpRecoveryBufferMs = 0;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for repeated video WouldBlock test");
        }
        core.openStream(videoDescriptor(30));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(30, 1, 0, true));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(30, 2, 100'000, false));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(30, 3, 600'000, true));
        core.requestCatchUp("repeated-would-block-idr");
        if (!waitFor([&core]() { return core.stats().recoveries == 1; })) {
            core.stop();
            return fail("recovery IDR should eventually submit after backpressure clears");
        }
        const auto stats = core.stats();
        if (submissions.load() < 9 || recoveryCalls.load() != 1 ||
            stats.videoResyncs != 1 || stats.recoveries != 1 ||
            stats.recoveryState != VideoRecoveryState::Cooldown) {
            core.stop();
            return fail("repeated WouldBlock must not restart the same IDR recovery");
        }
        core.stop();
    }

    // Audio backpressure is a delivery outcome, not a decoder failure.  The
    // worker must retry the same packet after WouldBlock without re-running
    // the sequence/timestamp timeline accounting.
    {
        MediaCore core;
        std::atomic<std::uint64_t> submissions{0};
        MediaCoreTestHooks hooks;
        hooks.submitAudio = [&submissions](const nearcast::media::EncodedMediaChunk&) {
            return ++submissions == 1
                ? nearcast::media::SubmitResult::WouldBlock
                : nearcast::media::SubmitResult::Submitted;
        };
        core.setTestHooks(std::move(hooks));
        auto renderOptions = nullRendererOptions();
        renderOptions.enableAudio = true;
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        options.flowMode = MediaCoreFlowMode::Off;
        options.maxQueueLatencyMs = 0;
        if (!core.start(renderOptions, options)) {
            return fail("MediaCore should start for audio backpressure test");
        }
        core.openStream(audioDescriptor(32));
        auto packet = audioChunk(32, 1, 1'000'000ULL);
        packet.sourceTimestampUs = 1'000'000ULL;
        packet.sourceTimestampValid = true;
        core.pushFrame(nearcast::media::EncodedMediaKind::Audio, packet);
        if (!waitFor([&core]() { return core.stats().audioDelivered == 1; }) ||
            submissions.load() != 2 || core.stats().audioSequenceDrops != 0) {
            core.stop();
            return fail("audio WouldBlock must retry once without timeline duplication");
        }
        core.stop();
    }

    // A backend boundary can arrive while an audio AU is already inside the
    // renderer call.  The old AU must not be counted as delivered after the
    // boundary invalidates its lifecycle/boundary fence.
    {
        MediaCore core;
        BlockingGate submitGate;
        std::atomic<std::uint64_t> submissions{0};
        MediaCoreTestHooks hooks;
        hooks.schedulingModeOverride = nearcast::media::SchedulingMode::BackendClock;
        hooks.submitAudio = [&submitGate, &submissions](
                                const nearcast::media::EncodedMediaChunk&) {
            if (submissions.fetch_add(1) == 0) {
                submitGate.enterAndWait();
            }
            return nearcast::media::SubmitResult::Submitted;
        };
        core.setTestHooks(std::move(hooks));
        auto renderOptions = nullRendererOptions();
        renderOptions.enableAudio = true;
        if (!core.start(renderOptions, recoveryOptions())) {
            return fail("MediaCore should start for audio boundary fence test");
        }
        core.openStream(audioDescriptor(37));
        core.pushFrame(
            nearcast::media::EncodedMediaKind::Audio,
            audioChunk(37, 1, 1'000'000ULL));
        if (!submitGate.waitUntilEntered()) {
            submitGate.release();
            core.stop();
            return fail("audio boundary fence test should enter renderer submit");
        }
        core.beginBackendBoundary(1, "test-boundary", 1'000'000ULL);
        submitGate.release();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (core.stats().audioDelivered != 0) {
            core.stop();
            return fail("an audio AU crossing a backend boundary must be stale");
        }
        core.stop();
    }

    // A seq+1 resume after NT10 source silence may carry a large cursor jump,
    // but that jump is not media already buffered in MediaCore.  The Gst
    // ingress budget must use host age so two fresh resumed AUs are retained.
    {
        MediaCore core;
        BlockingGate submitGate;
        std::atomic<std::uint64_t> submissions{0};
        MediaCoreTestHooks hooks;
        hooks.schedulingModeOverride = nearcast::media::SchedulingMode::BackendClock;
        hooks.submitAudio = [&submitGate, &submissions](
                                const nearcast::media::EncodedMediaChunk&) {
            if (submissions.fetch_add(1) == 0) {
                submitGate.enterAndWait();
            }
            return nearcast::media::SubmitResult::Submitted;
        };
        core.setTestHooks(std::move(hooks));
        auto renderOptions = nullRendererOptions();
        renderOptions.enableAudio = true;
        if (!core.start(renderOptions, recoveryOptions())) {
            return fail("MediaCore should start for source-silence queue test");
        }
        core.openStream(audioDescriptor(38));
        core.pushFrame(
            nearcast::media::EncodedMediaKind::Audio,
            audioChunk(38, 1, 1'000'000ULL));
        if (!submitGate.waitUntilEntered()) {
            submitGate.release();
            core.stop();
            return fail("source-silence queue test should block first submit");
        }
        core.pushFrame(
            nearcast::media::EncodedMediaKind::Audio,
            audioChunk(38, 2, 3'000'000ULL));
        core.pushFrame(
            nearcast::media::EncodedMediaKind::Audio,
            audioChunk(38, 3, 3'021'333ULL));
        if (core.stats().audioIngressDrops != 0) {
            submitGate.release();
            core.stop();
            return fail("source silence cursor jump must not trim fresh Gst ingress");
        }
        submitGate.release();
        if (!waitFor([&core]() { return core.stats().audioDelivered == 3; })) {
            core.stop();
            return fail("source-silence resumed audio should drain all fresh AUs");
        }
        core.stop();
    }

    // Encoded QoS late drops are likewise accounting outcomes.  In
    // particular, dropping a non-key AU because its mapped presentation time
    // has expired must not be promoted to a decoder hard-recovery incident.
    {
        MediaCore core;
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        options.flowMode = MediaCoreFlowMode::Off;
        options.lateDropMs = 1;
        options.lateKeyframeRebaseMaxMs = 0;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for late-drop recovery test");
        }
        core.openStream(videoDescriptor(31));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(31, 1, 0, true));
        if (!waitFor([&core]() { return core.stats().videoDelivered >= 1; })) {
            core.stop();
            return fail("late-drop test should deliver its initial IDR");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(31, 2, 1'000, false));
        if (!waitFor([&core]() { return core.stats().videoLateDropped >= 1; })) {
            core.stop();
            return fail("late-drop test should record a QoS drop");
        }
        const auto stats = core.stats();
        if (stats.recoveryRequests != 0 || stats.recoveries != 0 ||
            stats.recoveryState != VideoRecoveryState::Stable) {
            core.stop();
            return fail("QoS late drop must not trigger hard decoder recovery");
        }
        core.stop();
    }

    // A continuous packet sequence can still carry a discontinuous device
    // sampling clock.  Do not flush on the ordinary P frame that reveals the
    // jump; wait for a verified IDR and attach DISCONT to that exact AU.
    {
        MediaCore core;
        std::atomic<std::uint64_t> recoveryCalls{0};
        std::atomic<std::uint64_t> requests{0};
        std::atomic<std::uint64_t> deliveries{0};
        std::mutex deliveredMutex;
        std::vector<nearcast::media::EncodedMediaChunk> delivered;
        MediaCoreTestHooks hooks;
        hooks.recoverVideoDecoder = [&recoveryCalls](std::string_view) {
            ++recoveryCalls;
            return nearcast::media::VideoDecoderRecoveryResult::Flushed;
        };
        hooks.deliverVideo = [&deliveries, &deliveredMutex, &delivered](
                                 const nearcast::media::EncodedMediaChunk& chunk) {
            {
                std::lock_guard<std::mutex> lock(deliveredMutex);
                delivered.push_back(chunk);
            }
            ++deliveries;
            return true;
        };
        core.setTestHooks(std::move(hooks));
        core.setVideoKeyFrameRequestHandler(
            [&requests](const VideoKeyFrameRequest&) { ++requests; });
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        options.flowMode = MediaCoreFlowMode::Off;
        options.maxQueueLatencyMs = 0;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for implicit video timestamp jump test");
        }
        core.openStream(videoDescriptor(33));

        auto initialIdr = videoChunk(33, 1, 1'000'000ULL, true);
        initialIdr.sourceTimestampUs = initialIdr.cursor;
        initialIdr.sourceTimestampValid = true;
        core.pushFrame(nearcast::media::EncodedMediaKind::Video, initialIdr);
        if (!waitFor([&deliveries]() { return deliveries.load() == 1; })) {
            core.stop();
            return fail("timestamp jump test should deliver its initial safe IDR");
        }

        auto continuousP = videoChunk(33, 2, 1'040'000ULL, false);
        continuousP.sourceTimestampUs = continuousP.cursor;
        continuousP.sourceTimestampValid = true;
        core.pushFrame(nearcast::media::EncodedMediaKind::Video, continuousP);
        if (!waitFor([&deliveries]() { return deliveries.load() == 2; })) {
            core.stop();
            return fail("ordinary timestamp progression should deliver its P frame");
        }

        auto jumpingP = videoChunk(33, 3, 10'000'000ULL, false);
        jumpingP.sourceTimestampUs = jumpingP.cursor;
        jumpingP.sourceTimestampValid = true;
        core.pushFrame(nearcast::media::EncodedMediaKind::Video, jumpingP);
        if (!waitFor([&requests]() { return requests.load() == 1; })) {
            core.stop();
            return fail("implicit video timestamp jump should request a safe IDR");
        }
        const auto waiting = core.stats();
        if (deliveries.load() != 2 || recoveryCalls.load() != 0 ||
            waiting.videoTimestampDiscontinuities != 1 ||
            waiting.recoveryState != VideoRecoveryState::AwaitingIdrHard) {
            core.stop();
            return fail("timestamp jump on a P frame must wait without flushing the decoder");
        }

        auto recoveryIdr = videoChunk(33, 4, 10'040'000ULL, true);
        recoveryIdr.sourceTimestampUs = recoveryIdr.cursor;
        recoveryIdr.sourceTimestampValid = true;
        core.pushFrame(nearcast::media::EncodedMediaKind::Video, recoveryIdr);
        if (!waitFor([&core, &deliveries]() {
                return core.stats().recoveries == 1 && deliveries.load() == 3;
            })) {
            core.stop();
            return fail("safe IDR should complete timestamp-jump recovery");
        }
        {
            std::lock_guard<std::mutex> lock(deliveredMutex);
            if (delivered.size() != 3 ||
                nearcast::media::hasFlag(
                    delivered[1].flags,
                    nearcast::media::EncodedMediaChunkFlag::Discontinuity) ||
                delivered[2].cursor != recoveryIdr.cursor ||
                !nearcast::media::hasFlag(
                    delivered[2].flags,
                    nearcast::media::EncodedMediaChunkFlag::Discontinuity)) {
                core.stop();
                return fail("only the selected safe IDR may carry implicit video DISCONT");
            }
        }
        if (recoveryCalls.load() != 1 || requests.load() != 1 ||
            core.stats().videoTimestampDiscontinuities != 1) {
            core.stop();
            return fail("one timestamp jump must remain one bounded recovery incident");
        }
        core.stop();
    }

    // A producer KeyFrame flag is advisory.  Recovery may switch only to a
    // complete AU containing a real type-5 NAL with same-generation SPS/PPS.
    {
        MediaCore core;
        BlockingGate firstDeliveryGate;
        std::atomic<std::uint64_t> deliveries{0};
        std::atomic<std::uint64_t> requests{0};
        MediaCoreTestHooks hooks;
        hooks.deliverVideo = [&firstDeliveryGate, &deliveries](
                                 const nearcast::media::EncodedMediaChunk&) {
            if (++deliveries == 1) {
                firstDeliveryGate.enterAndWait();
            }
            return true;
        };
        core.setTestHooks(std::move(hooks));
        core.setVideoKeyFrameRequestHandler(
            [&requests](const VideoKeyFrameRequest&) { ++requests; });
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for safe-IDR flag test");
        }
        core.openStream(videoDescriptor(30));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(30, 1, 0, true));
        if (!firstDeliveryGate.waitUntilEntered()) {
            firstDeliveryGate.release();
            core.stop();
            return fail("safe-IDR test should block the first delivery");
        }
        auto flaggedNonIdr = videoChunk(30, 2, 600'000, false);
        flaggedNonIdr.flags |= nearcast::media::EncodedMediaChunkFlag::KeyFrame;
        core.pushFrame(nearcast::media::EncodedMediaKind::Video, flaggedNonIdr);
        core.requestCatchUp("test-flag-is-not-idr");
        firstDeliveryGate.release();
        if (!waitFor([&requests]() { return requests.load() == 1; })) {
            core.stop();
            return fail("flag-only keyframe must request a real safe IDR");
        }
        const auto waiting = core.stats();
        if (waiting.catchUps != 0 ||
            waiting.recoveryState != VideoRecoveryState::AwaitingIdrHard) {
            core.stop();
            return fail("flag-only keyframe must not be selected as recovery IDR");
        }
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       videoChunk(30, 3, 700'000, true));
        if (!waitFor([&core]() { return core.stats().recoveries == 1; })) {
            core.stop();
            return fail("verified safe IDR should finish the existing incident");
        }
        core.stop();
    }

    // Transport chunks may split an Annex-B start code from its NAL header.
    // The assembler must retain the fragment and inspect only the completed
    // access unit, otherwise a valid keyframe is lost before EOF arrives.
    {
        MediaCore core;
        std::atomic<std::uint64_t> deliveries{0};
        MediaCoreTestHooks hooks;
        hooks.deliverVideo = [&deliveries](
                                  const nearcast::media::EncodedMediaChunk&) {
            ++deliveries;
            return true;
        };
        core.setTestHooks(std::move(hooks));
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for fragmented AU test");
        }
        core.openStream(videoDescriptor(39));
        auto complete = videoChunk(39, 1, 0, true);
        auto first = complete;
        first.data.assign(complete.data.begin(), complete.data.begin() + 4);
        first.flags = nearcast::media::EncodedMediaChunkFlag::None;
        auto second = complete;
        second.seqId = 2;
        second.data.assign(complete.data.begin() + 4, complete.data.end());
        core.pushFrame(nearcast::media::EncodedMediaKind::Video, first);
        core.pushFrame(nearcast::media::EncodedMediaKind::Video, second);
        if (!waitFor([&deliveries]() { return deliveries.load() == 1; })) {
            core.stop();
            return fail("fragmented Annex-B keyframe should be assembled before inspection");
        }
        core.stop();
    }

    // H.265 uses the same codec-neutral assembler/lifecycle path, but its
    // parameter sets and random-access NAL types are distinct.  The first
    // contract accepts IDR 19 with VPS/SPS/PPS; a B-slice is rejected because
    // the initial GStreamer contract requires reorderDepth=0.
    {
        MediaCore core;
        std::atomic<std::uint64_t> deliveries{0};
        MediaCoreTestHooks hooks;
        hooks.deliverVideo = [&deliveries](
                                 const nearcast::media::EncodedMediaChunk&) {
            ++deliveries;
            return true;
        };
        core.setTestHooks(std::move(hooks));
        auto options = recoveryOptions();
        options.initialBufferMs = 0;
        if (!core.start(nullRendererOptions(), options)) {
            return fail("MediaCore should start for H.265 contract test");
        }
        core.openStream(h265VideoDescriptor(40));
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       h265Chunk(40, 1, 0, false));
        if (!waitFor([&deliveries]() { return deliveries.load() == 1; })) {
            core.stop();
            return fail("H.265 IDR with VPS/SPS/PPS should be delivered");
        }
        core.pushFrame(nearcast::media::EncodedMediaKind::Video,
                       h265Chunk(40, 2, 33'333, true));
        if (!waitFor([&core]() { return core.stats().videoQueueDropped >= 1; }) ||
            deliveries.load() != 1) {
            core.stop();
            return fail("H.265 B-slice must be rejected by the no-reorder contract");
        }
        core.stop();
    }

    return 0;
}
