#include "media/MediaCore.h"

#include "media/AudioTimeline.h"
#include "media/AudioLatencyPolicy.h"
#include "media/MediaCoreRecoveryPolicy.h"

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

#ifdef _WIN32
#include <objbase.h>
#endif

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

// Axent MediaFrame::timestamp_us is the device sampling timestamp attached to
// each audio/video frame. Keep cursor available for assembly and diagnostics,
// but use this named internal media-time value (with the legacy cursor
// fallback) for A/V relationships. No extra wire field or clock report is
// required.
std::uint64_t SourceTimestampUs(const nearcast::media::EncodedMediaChunk& stream)
{
    return stream.sourceTimestampValid || stream.sourceTimestampUs != 0
        ? stream.sourceTimestampUs
        : stream.cursor;
}

bool SameStreamKey(const nearcast::media::EncodedStreamKey& lhs,
                   const nearcast::media::EncodedStreamKey& rhs)
{
    return lhs.sessionId == rhs.sessionId &&
        lhs.streamId == rhs.streamId &&
        lhs.generation == rhs.generation;
}

nearcast::media::EncodedMediaBytes ExtractH264ConfigNalType(
    const nearcast::media::EncodedMediaBytes& bytes,
    media_core_h264::Byte wantedType)
{
    nearcast::media::EncodedMediaBytes result;
    std::vector<std::pair<std::size_t, std::size_t>> starts;
    std::size_t offset = 0;
    while (auto start = media_core_h264::findStartCode(bytes, offset)) {
        starts.push_back(*start);
        offset = start->first + start->second;
    }
    for (std::size_t index = 0; index < starts.size(); ++index) {
        const auto nalStart = starts[index].first + starts[index].second;
        const auto nalEnd = index + 1 < starts.size()
            ? starts[index + 1].first
            : bytes.size();
        if (nalStart >= nalEnd || nalEnd > bytes.size() ||
            (bytes[nalStart] & 0x1FU) != wantedType) {
            continue;
        }
        result.insert(
            result.end(),
            bytes.begin() + static_cast<std::ptrdiff_t>(starts[index].first),
            bytes.begin() + static_cast<std::ptrdiff_t>(nalEnd));
    }
    return result;
}

nearcast::media::EncodedMediaBytes ExtractH265ConfigNalType(
    const nearcast::media::EncodedMediaBytes& bytes,
    media_core_h264::Byte wantedType)
{
    nearcast::media::EncodedMediaBytes result;
    std::vector<std::pair<std::size_t, std::size_t>> starts;
    std::size_t offset = 0;
    while (auto start = media_core_h264::findStartCode(bytes, offset)) {
        starts.push_back(*start);
        offset = start->first + start->second;
    }
    for (std::size_t index = 0; index < starts.size(); ++index) {
        const auto nalStart = starts[index].first + starts[index].second;
        const auto nalEnd = index + 1 < starts.size() ? starts[index + 1].first : bytes.size();
        if (nalStart + 1 >= nalEnd || nalEnd > bytes.size() ||
            ((bytes[nalStart] >> 1U) & 0x3FU) != wantedType) continue;
        result.insert(result.end(), bytes.begin() + static_cast<std::ptrdiff_t>(starts[index].first),
                      bytes.begin() + static_cast<std::ptrdiff_t>(nalEnd));
    }
    return result;
}

struct VideoAccessUnitInfo {
    bool hasVcl = false;
    bool hasRandomAccess = false;
    bool safeRecoveryPoint = false;
    bool hasVps = false;
    bool hasSps = false;
    bool hasPps = false;
    bool hasBFrame = false;
    bool sliceTypeKnown = false;
    bool malformed = false;
    std::uint32_t nalCount = 0;
    std::string nalSummary;
};

struct H265PpsInfo {
    std::uint32_t id = 0;
    std::uint32_t extraSliceHeaderBits = 0;
};

std::optional<H265PpsInfo> ParseH265Pps(
    const nearcast::media::EncodedMediaByte* nal, std::size_t size)
{
    if (nal == nullptr || size < 3) return std::nullopt;
    auto rbsp = media_core_h264::rbspFromNal(nal + 2, size - 2);
    media_core_h264::BitReader reader(rbsp);
    std::uint32_t ppsId = 0;
    std::uint32_t ignored = 0;
    if (!reader.readUE(&ppsId) || !reader.readUE(&ignored) ||
        !reader.readBits(1, &ignored) || !reader.readBits(1, &ignored) ||
        !reader.readBits(3, &ignored)) {
        return std::nullopt;
    }
    return H265PpsInfo{ppsId, ignored};
}

std::optional<H265PpsInfo> ExtractH265PpsInfo(
    const nearcast::media::EncodedMediaBytes& bytes)
{
    std::vector<std::pair<std::size_t, std::size_t>> starts;
    std::size_t offset = 0;
    while (const auto start = media_core_h264::findStartCode(bytes, offset)) {
        starts.push_back(*start);
        offset = start->first + start->second;
    }
    for (std::size_t index = 0; index < starts.size(); ++index) {
        const auto nalStart = starts[index].first + starts[index].second;
        const auto nalEnd = index + 1 < starts.size() ? starts[index + 1].first : bytes.size();
        if (nalStart + 1 >= nalEnd ||
            ((bytes[nalStart] >> 1U) & 0x3FU) != 34U) {
            continue;
        }
        if (const auto pps = ParseH265Pps(
                bytes.data() + nalStart, nalEnd - nalStart)) {
            return pps;
        }
    }
    return std::nullopt;
}

std::optional<std::uint32_t> InspectH265SliceType(
    const nearcast::media::EncodedMediaByte* nal,
    std::size_t size,
    std::uint8_t nalType,
    const std::optional<H265PpsInfo>& pps)
{
    if (nal == nullptr || size < 3 || !pps.has_value()) return std::nullopt;
    auto rbsp = media_core_h264::rbspFromNal(nal + 2, size - 2);
    media_core_h264::BitReader reader(rbsp);
    std::uint32_t firstSlice = 0;
    std::uint32_t ignored = 0;
    std::uint32_t ppsId = 0;
    if (!reader.readBits(1, &firstSlice)) return std::nullopt;
    if (nalType >= 16U && nalType <= 23U && !reader.readBits(1, &ignored)) {
        return std::nullopt;
    }
    if (!reader.readUE(&ppsId) || firstSlice == 0 || ppsId != pps->id) {
        return std::nullopt;
    }
    for (std::uint32_t index = 0; index < pps->extraSliceHeaderBits; ++index) {
        if (!reader.readBits(1, &ignored)) return std::nullopt;
    }
    std::uint32_t sliceType = 0;
    if (!reader.readUE(&sliceType) || sliceType > 2U) return std::nullopt;
    return sliceType;
}

VideoAccessUnitInfo InspectH264AccessUnit(
    const nearcast::media::EncodedMediaBytes& bytes)
{
    VideoAccessUnitInfo result;
    const auto h264 = media_core_h264::inspectH264AccessUnit(bytes);
    result.nalCount = h264.nalCount;
    result.nalSummary = h264.nalSummary;
    result.hasRandomAccess = h264.keyframe;
    result.safeRecoveryPoint = h264.keyframe;
    std::size_t offset = 0;
    while (const auto start = media_core_h264::findStartCode(bytes, offset)) {
        const auto nal = start->first + start->second;
        if (nal >= bytes.size()) {
            result.malformed = true;
            break;
        }
        const auto type = static_cast<std::uint8_t>(bytes[nal] & 0x1FU);
        result.hasVcl = result.hasVcl || (type >= 1U && type <= 5U);
        result.hasSps = result.hasSps || type == 7U;
        result.hasPps = result.hasPps || type == 8U;
        offset = nal + 1;
    }
    return result;
}

VideoAccessUnitInfo InspectH265AccessUnit(
    const nearcast::media::EncodedMediaBytes& bytes,
    std::optional<H265PpsInfo> knownPps = std::nullopt)
{
    VideoAccessUnitInfo result;
    std::vector<std::pair<std::size_t, std::size_t>> starts;
    std::size_t offset = 0;
    while (const auto start = media_core_h264::findStartCode(bytes, offset)) {
        starts.push_back(*start);
        offset = start->first + start->second;
    }
    if (starts.empty()) {
        result.malformed = true;
        result.nalSummary = "no-annexb-start-code";
        return result;
    }

    std::ostringstream summary;
    for (std::size_t index = 0; index < starts.size(); ++index) {
        const auto nalStart = starts[index].first + starts[index].second;
        const auto nalEnd = index + 1 < starts.size() ? starts[index + 1].first : bytes.size();
        if (nalStart + 1 >= nalEnd || nalEnd > bytes.size()) {
            result.malformed = true;
            continue;
        }
        const auto first = bytes[nalStart];
        const auto second = bytes[nalStart + 1];
        if ((first & 0x80U) != 0 || (second & 0x07U) == 0) {
            result.malformed = true;
            continue;
        }
        const auto type = static_cast<std::uint8_t>((first >> 1U) & 0x3FU);
        ++result.nalCount;
        if (result.nalCount <= 10) {
            if (result.nalCount > 1) summary << ",";
            summary << static_cast<unsigned>(type);
        }
        result.hasVcl = result.hasVcl || type <= 31U;
        result.hasRandomAccess = result.hasRandomAccess ||
            (type >= 16U && type <= 23U);
        result.safeRecoveryPoint = result.safeRecoveryPoint ||
            type == 19U || type == 20U;
        result.hasVps = result.hasVps || type == 32U;
        result.hasSps = result.hasSps || type == 33U;
        result.hasPps = result.hasPps || type == 34U;
        if (type == 34U) {
            const auto parsed = ParseH265Pps(
                bytes.data() + nalStart, nalEnd - nalStart);
            if (parsed.has_value()) knownPps = parsed;
            else result.malformed = true;
        }
        if (type <= 31U && !result.sliceTypeKnown) {
            const auto sliceType = InspectH265SliceType(
                bytes.data() + nalStart, nalEnd - nalStart, type, knownPps);
            if (sliceType.has_value()) {
                result.sliceTypeKnown = true;
                result.hasBFrame = *sliceType == 0U;
            }
        }
    }
    result.nalSummary = summary.str();
    return result;
}

VideoAccessUnitInfo InspectVideoAccessUnit(
    const nearcast::media::EncodedMediaBytes& bytes, std::string_view codec)
{
    return codec == "h265" || codec == "hevc"
        ? InspectH265AccessUnit(bytes)
        : InspectH264AccessUnit(bytes);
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

std::uint64_t RecoveryCooldownMs(MediaCoreFlowMode mode)
{
    switch (mode) {
    case MediaCoreFlowMode::Realtime:
        return 2000;
    case MediaCoreFlowMode::Conservative:
        return 3000;
    case MediaCoreFlowMode::Off:
    default:
        return 0;
    }
}

std::uint64_t RecoveryHighWaterHoldMs(MediaCoreFlowMode mode)
{
    switch (mode) {
    case MediaCoreFlowMode::Realtime:
        return 100;
    case MediaCoreFlowMode::Conservative:
        return 250;
    case MediaCoreFlowMode::Off:
    default:
        return 0;
    }
}

// A packet-to-packet A/V delta is only meaningful while both ingress clocks
// are live.  Once either side has been silent for this long, retaining the
// old value makes a later diagnostic look like an ever-growing latency trend.
constexpr auto kLatestPacketAvDeltaValidity = std::chrono::seconds(1);

// Keep this above the encoded-queue latency budget.  A shorter adjacent source
// delta can be ordinary transport jitter or a sparse frame interval; a device
// timestamp step larger than this is treated as an implicit discontinuity.
// Do not compare against packet arrival time: valid queued media may arrive in
// a burst spanning several seconds. Recovery is still deferred to a verified
// random-access AU below.
constexpr std::uint64_t kVideoTimestampJumpToleranceUs = 2'000'000ULL;
constexpr std::uint64_t kAudioHardCursorJumpUs = 2'000'000ULL;
constexpr auto kAudioBacklogLimit =
    nearcast::media::AudioLatencyPolicy::maxQueueAge();
constexpr std::uint64_t kAudioCatchUpTargetMs =
    nearcast::media::AudioLatencyPolicy::kTargetQueueAgeMs;

std::uint64_t Magnitude(std::int64_t value)
{
    return value >= 0
        ? static_cast<std::uint64_t>(value)
        : static_cast<std::uint64_t>(-(value + 1)) + 1ULL;
}

#ifdef _WIN32
class AudioWorkerComApartment {
public:
    AudioWorkerComApartment()
    {
        const auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ownsApartment_ = SUCCEEDED(hr);
        ready_ = ownsApartment_ || hr == RPC_E_CHANGED_MODE;
    }

    ~AudioWorkerComApartment()
    {
        if (ownsApartment_) {
            CoUninitialize();
        }
    }

    bool ready() const { return ready_; }

private:
    bool ownsApartment_ = false;
    bool ready_ = false;
};
#endif

struct AssembledVideoFrame {
    nearcast::media::EncodedMediaChunk stream;
    std::size_t chunks = 0;
    std::uint32_t firstSeq = 0;
    std::uint32_t lastSeq = 0;
    VideoAccessUnitInfo unit;
    std::uint64_t assemblyMs = 0;
};

struct VideoAssemblyBatch {
    std::vector<AssembledVideoFrame> ready;
    std::optional<nearcast::media::EncodedStreamKey> oversizedAccessUnit;
};

class RollingSamples {
public:
    void clear()
    {
        samples_.clear();
    }

    void add(std::uint64_t value,
             std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now())
    {
        samples_.emplace_back(now, value);
        trim(now);
    }

    MediaTimingPercentiles percentiles(
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const
    {
        const_cast<RollingSamples*>(this)->trim(now);
        MediaTimingPercentiles result;
        if (samples_.empty()) {
            return result;
        }
        result.samples = samples_.size();
        std::vector<std::uint64_t> values;
        values.reserve(samples_.size());
        for (const auto& sample : samples_) {
            values.push_back(sample.second);
        }
        std::sort(values.begin(), values.end());
        const auto valueAt = [&values](std::size_t percentile) {
            const auto index = std::min(
                values.size() - 1,
                (values.size() * percentile + 99U) / 100U - 1U);
            return values[index];
        };
        result.p50 = valueAt(50);
        result.p95 = valueAt(95);
        result.p99 = valueAt(99);
        return result;
    }

private:
    void trim(std::chrono::steady_clock::time_point now)
    {
        constexpr auto kWindow = std::chrono::seconds(60);
        constexpr std::size_t kMaxSamples = 4096;
        while (!samples_.empty() &&
               (samples_.size() > kMaxSamples || now - samples_.front().first > kWindow)) {
            samples_.pop_front();
        }
    }

    std::deque<std::pair<std::chrono::steady_clock::time_point, std::uint64_t>> samples_;
};

class CursorVideoAssembler {
public:
    void setCodec(std::string codec) { codec_ = std::move(codec); }

    void reset()
    {
        resetPending();
        orphanChunks_ = 0;
        oversizedStreamKey_.reset();
        oversizedCursor_ = 0;
    }

    void resetPending()
    {
        pending_.reset();
        pendingChunks_ = 0;
        pendingFirstSeq_ = 0;
        pendingLastSeq_ = 0;
        pendingStartedAt_ = {};
    }

    void setMaxPendingBytes(std::uint64_t bytes)
    {
        maxPendingBytes_ = bytes == 0 ? kDefaultMaxPendingBytes : bytes;
    }

    VideoAssemblyBatch push(
        const nearcast::media::EncodedMediaChunk& stream)
    {
        VideoAssemblyBatch batch;
        if (nearcast::media::hasFlag(
                stream.flags, nearcast::media::EncodedMediaChunkFlag::Discontinuity)) {
            pending_.reset();
            pendingChunks_ = 0;
            oversizedStreamKey_.reset();
        }
        if (oversizedStreamKey_.has_value()) {
            const bool sameOversizedAccessUnit =
                SameStreamKey(*oversizedStreamKey_, stream.key) &&
                oversizedCursor_ == stream.cursor;
            if (sameOversizedAccessUnit) {
                if (nearcast::media::hasFlag(
                        stream.flags, nearcast::media::EncodedMediaChunkFlag::EndOfFrame)) {
                    oversizedStreamKey_.reset();
                }
                return batch;
            }
            oversizedStreamKey_.reset();
        }
        // A few producers emit a zero-byte terminator carrying only EOF.  It
        // still closes the access unit accumulated by the preceding chunks;
        // treating it as an ordinary empty payload would leave the AU stuck
        // until the next cursor change (or forever on a stopped stream).
        if (stream.data.empty()) {
            if (pending_.has_value()) {
                pending_->flags |= stream.flags;
                if (nearcast::media::hasFlag(
                        stream.flags, nearcast::media::EncodedMediaChunkFlag::EndOfFrame)) {
                    flushPending(&batch.ready);
                }
            }
            return batch;
        }

        if (pending_.has_value() &&
            (pending_->key.sessionId != stream.key.sessionId ||
             pending_->key.streamId != stream.key.streamId ||
             pending_->key.generation != stream.key.generation ||
             pending_->cursor != stream.cursor)) {
            flushPending(&batch.ready);
        }

        if (!pending_.has_value()) {
            startPending(stream);
        } else {
            appendPending(stream);
        }

        if (pending_.has_value() && pending_->data.size() > maxPendingBytes_) {
            batch.oversizedAccessUnit = pending_->key;
            oversizedStreamKey_ = pending_->key;
            oversizedCursor_ = pending_->cursor;
            pending_.reset();
            pendingChunks_ = 0;
            pendingStartedAt_ = {};
            if (nearcast::media::hasFlag(
                    stream.flags, nearcast::media::EncodedMediaChunkFlag::EndOfFrame)) {
                oversizedStreamKey_.reset();
            }
            return batch;
        }
        if (pending_.has_value() && nearcast::media::hasFlag(
                stream.flags, nearcast::media::EncodedMediaChunkFlag::EndOfFrame)) {
            flushPending(&batch.ready);
        }
        return batch;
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
        // Do not inspect a fragment before the access unit is complete.  HID
        // chunk boundaries are transport boundaries, not NAL boundaries; a
        // valid Annex-B NAL may be split between the start code/header and its
        // payload.  Inspecting the first fragment here used to classify such a
        // chunk as an orphan and permanently lose the rest of the AU.  The
        // complete AU is inspected by flushPending() after EOF or cursor/key
        // rollover, where codec-specific validation is safe.
        pending_ = stream;
        pendingStartedAt_ = std::chrono::steady_clock::now();
        pendingChunks_ = 1;
        pendingFirstSeq_ = stream.seqId;
        pendingLastSeq_ = stream.seqId;
    }

    void appendPending(const nearcast::media::EncodedMediaChunk& stream)
    {
        pending_->data.insert(pending_->data.end(), stream.data.begin(), stream.data.end());
        pending_->flags |= stream.flags;
        ++pendingChunks_;
        pendingLastSeq_ = stream.seqId;
    }

    void flushPending(std::vector<AssembledVideoFrame>* ready)
    {
        if (!pending_.has_value()) {
            return;
        }
        auto unit = InspectVideoAccessUnit(pending_->data, codec_);
        if (unit.nalCount != 0) {
            AssembledVideoFrame frame;
            frame.stream = std::move(*pending_);
            frame.chunks = pendingChunks_;
            frame.firstSeq = pendingFirstSeq_;
            frame.lastSeq = pendingLastSeq_;
            frame.unit = std::move(unit);
            frame.assemblyMs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - pendingStartedAt_).count());
            ready->push_back(std::move(frame));
        } else {
            // Count only a complete malformed/empty AU here.  A transport
            // fragment is not an orphan merely because it does not contain a
            // complete NAL yet.
            ++orphanChunks_;
        }
        pending_.reset();
        pendingChunks_ = 0;
        pendingStartedAt_ = {};
    }

    static constexpr std::uint64_t kDefaultMaxPendingBytes = 8ULL * 1024ULL * 1024ULL;

    std::optional<nearcast::media::EncodedMediaChunk> pending_;
    std::size_t pendingChunks_ = 0;
    std::uint32_t pendingFirstSeq_ = 0;
    std::uint32_t pendingLastSeq_ = 0;
    std::uint64_t orphanChunks_ = 0;
    std::uint64_t maxPendingBytes_ = kDefaultMaxPendingBytes;
    std::chrono::steady_clock::time_point pendingStartedAt_{};
    std::optional<nearcast::media::EncodedStreamKey> oversizedStreamKey_;
    std::uint64_t oversizedCursor_ = 0;
    std::string codec_ = "h264";
};

} // namespace

struct MediaCore::Impl {
    enum class QueueRecoveryResult {
        None,
        SwitchedToIdr,
        QueueCleared,
    };

    enum class AudioIngressKind {
        Open,
        Frame,
        Close,
    };

    struct AudioIngressItem {
        AudioIngressKind kind = AudioIngressKind::Frame;
        nearcast::media::EncodedMediaDescriptor descriptor;
        nearcast::media::EncodedMediaChunk stream;
        nearcast::media::EncodedStreamKey streamKey;
        std::uint32_t streamId = 0;
        std::uint64_t lifecycleEpoch = 0;
        std::chrono::steady_clock::time_point arrival{};
    };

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
            activeVideoCodec = "h264";
            activeVideoContract.reset();
            videoAssembler.setCodec(activeVideoCodec);
            videoAssembler.setMaxPendingBytes(options.maxVideoBytes);
            waitingForVideoKeyframe = false;
            clockMapped = false;
            clockAnchorBufferMs = 0;
            stats = {};
            stats.avSyncMode = options.avSyncMode;
            assembledVideoFrames = 0;
            lastLoggedOrphanChunks = 0;
            hasLastKeyframeTime = false;
            firstAudioChunkLogged = false;
            audioTimeline.reset();
            audioIngress.clear();
            audioIngressBytes = 0;
            audioIngressFrames = 0;
            resetAudioIngressDropEpisodeLocked();
            activeAudioDescriptor.reset();
            desiredAudioStreamKey.reset();
            desiredVideoStreamKey.reset();
            ++audioLifecycleEpoch;
            invalidateAudioPlaybackClockLocked();
            decoderResetPending = false;
            catchUpRequested = false;
            catchUpRequestReason.clear();
            recoveryState = VideoRecoveryState::Stable;
            recoveryId = 0;
            ++recoveryToken;
            activeRecoveryToken = 0;
            recoveryTargetToken = 0;
            recoveryTargetCursor = 0;
            recoveryRequestSent = false;
            recoveryDecoderResetAttempted = false;
            recoveryResyncCounted = false;
            pendingVideoKeyFrameRequest.reset();
            lastRecoveryReason.clear();
            hasLastVideoSequence = false;
            sequenceStreamKey.reset();
            resetVideoTimestampMappingLocked();
            recoveryPolicy.reset();
            clearCachedVideoConfigLocked();
            auAssemblySamples.clear();
            queueLatencySamples.clear();
            decodeSamples.clear();
            presentIntervalSamples.clear();
            traceMediaFrames = renderOptions.traceMediaFrames;
            configuredRenderBackend = renderOptions.backend;
            rendererAutoStartEnabled.store(true);
        }

        if (!renderer.start(renderOptions)) {
            return false;
        }

        worker = std::thread([this]() { videoWorker(); });
        audioWorkerThread = std::thread([this]() { audioWorker(); });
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
            clockAnchorBufferMs = 0;
            hasLastKeyframeTime = false;
            decoderResetPending = false;
            catchUpRequested = false;
            catchUpRequestReason.clear();
            recoveryState = VideoRecoveryState::Stable;
            ++recoveryToken;
            activeRecoveryToken = 0;
            recoveryTargetToken = 0;
            recoveryTargetCursor = 0;
            recoveryRequestSent = false;
            recoveryDecoderResetAttempted = false;
            recoveryResyncCounted = false;
            pendingVideoKeyFrameRequest.reset();
            lastRecoveryReason.clear();
            hasLastVideoSequence = false;
            sequenceStreamKey.reset();
            resetVideoTimestampMappingLocked();
            clearCachedVideoConfigLocked();
            audioIngress.clear();
            audioIngressBytes = 0;
            audioIngressFrames = 0;
            resetAudioIngressDropEpisodeLocked();
            audioTimeline.reset();
            activeAudioDescriptor.reset();
            desiredAudioStreamKey.reset();
            desiredVideoStreamKey.reset();
            ++audioLifecycleEpoch;
            invalidateAudioPlaybackClockLocked();
        }
        cv.notify_all();
        audioCv.notify_all();
        if (worker.joinable()) {
            worker.join();
        }
        if (audioWorkerThread.joinable()) {
            audioWorkerThread.join();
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

    void flushVideoStateLocked()
    {
        queue.clear();
        queuedVideoBytes = 0;
        videoAssembler.reset();
        lastLoggedOrphanChunks = 0;
        waitingForVideoKeyframe = false;
        clockMapped = false;
        clockAnchorBufferMs = 0;
        hasLastKeyframeTime = false;
        decoderResetPending = false;
        catchUpRequested = false;
        catchUpRequestReason.clear();
        recoveryState = VideoRecoveryState::Stable;
        ++recoveryToken;
        activeRecoveryToken = 0;
        recoveryTargetToken = 0;
        recoveryTargetCursor = 0;
        recoveryRequestSent = false;
        recoveryDecoderResetAttempted = false;
        recoveryResyncCounted = false;
        pendingVideoKeyFrameRequest.reset();
        lastRecoveryReason.clear();
        hasLastVideoSequence = false;
        sequenceStreamKey.reset();
        resetVideoTimestampMappingLocked();
        recoveryPolicy.reset();
        clearCachedVideoConfigLocked();
        ++stats.flushes;
    }

    void flush()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            flushVideoStateLocked();
        }
        cv.notify_all();
    }

    void beginBackendBoundary(
        std::uint64_t boundaryEpoch,
        std::string_view reason,
        std::uint64_t cursorUs)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            flushVideoStateLocked();
            audioIngress.clear();
            audioIngressBytes = 0;
            audioIngressFrames = 0;
            resetAudioIngressDropEpisodeLocked();
            // Invalidate an Audio Open/Frame item that was already dequeued
            // by the worker when the product boundary arrived.  The worker
            // checks this lifecycle epoch together with backendBoundarySerial
            // before and after renderer submission.
            ++audioLifecycleEpoch;
            audioTimeline.reset();
            audioPlaybackClock = {};
            stats.audioPlaybackClockValid = false;
            stats.audioClockStatsValid = false;
            stats.hasAvDelta = false;
            stats.hasMediaAvDelta = false;
            audioIngressDiscontinuityPending = true;
            ++backendBoundarySerial;
        }
        renderer.beginBoundary(boundaryEpoch, reason, cursorUs);
        cv.notify_all();
        audioCv.notify_all();
    }

    MediaCoreStats currentStats() const
    {
        MediaCoreStats snapshot;
        bool videoStreamActive = false;
        {
            // Renderer statistics can wait on the decoder, presenter, or
            // WASAPI locks.  Snapshot all MediaCore-owned state first and
            // release the ingress/worker mutex before touching those
            // subsystems; otherwise a diagnostics read can stall both media
            // workers behind a slow sink.
            std::lock_guard<std::mutex> lock(mutex);
            snapshot = stats;
            snapshot.avSyncMode = options.avSyncMode;
            videoStreamActive = desiredVideoStreamKey.has_value();
            snapshot.currentVideoQueueFrames = queue.size();
            snapshot.currentVideoQueueBytes = queuedVideoBytes;
            snapshot.currentAudioIngressFrames = audioIngressFrames;
            snapshot.currentAudioIngressBytes = audioIngressBytes;
            snapshot.audioCoreQueueMs = audioIngressSpanMsLocked();
            snapshot.waitingForVideoKeyframe = waitingForVideoKeyframe;
            snapshot.recoveryState = recoveryState;
            snapshot.lastRecoveryReason = lastRecoveryReason;
            snapshot.videoSequenceGaps = stats.videoSequenceGaps;
            snapshot.videoSequenceDrops = stats.videoSequenceDrops;
            snapshot.explicitDiscontinuities = stats.explicitDiscontinuities;
            snapshot.eofCompletedFrames = stats.eofCompletedFrames;
            snapshot.recoveryRequests = stats.recoveryRequests;
            snapshot.recoveries = stats.recoveries;
            snapshot.decoderFlushRecoveries = stats.decoderFlushRecoveries;
            snapshot.decoderRecreateFallbacks = stats.decoderRecreateFallbacks;
            snapshot.auAssemblyMs = auAssemblySamples.percentiles();
            snapshot.queueLatencyWindowMs = queueLatencySamples.percentiles();
            snapshot.decodeMs = decodeSamples.percentiles();
            const auto now = std::chrono::steady_clock::now();
            updateQueueTimingStatsLocked(snapshot, now);
            updateAudioPlaybackStatsLocked(snapshot);
            if (stats.hasVideoCursor) {
                snapshot.lastVideoAgeMs = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        now - lastVideoTime).count());
            }
            if (stats.hasAudioCursor) {
                snapshot.lastAudioAgeMs = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        now - lastAudioTime).count());
            }
            const bool videoPacketLive = stats.hasVideoCursor &&
                now >= lastVideoTime &&
                now - lastVideoTime <= kLatestPacketAvDeltaValidity;
            const bool audioPacketLive = stats.hasAudioCursor &&
                now >= lastAudioTime &&
                now - lastAudioTime <= kLatestPacketAvDeltaValidity;
            if (!videoPacketLive || !audioPacketLive) {
                // Do not expose an old packet pair as a current A/V sample.
                // The next fresh packet on each side will make the delta
                // visible again through updateCursorStatsLocked().
                snapshot.hasAvDelta = false;
                snapshot.hasLatestPacketAvDelta = false;
            }
        }

        const auto renderStats = renderer.videoPipelineStats();
        const auto backend = renderer.backendDiagnostics();
        snapshot.configuredRenderBackend =
            backend.configuredBackend == nearcast::media::RenderBackend::None
                ? "none"
                : nearcast::media::renderBackendName(backend.configuredBackend);
        snapshot.effectiveRenderBackend =
            backend.effectiveBackend == nearcast::media::RenderBackend::None
                ? "none"
                : nearcast::media::renderBackendName(backend.effectiveBackend);
        snapshot.fallbackReason = backend.fallbackReason;
        snapshot.fallbackCount = backend.fallbackCount;
        snapshot.fallbackEpoch = backend.fallbackEpoch;
        snapshot.pipelineState = backend.pipelineState;
        snapshot.videoPipelineState = backend.videoPipelineState;
        snapshot.videoCodec = backend.videoCodec;
        snapshot.audioPipelineState = backend.audioPipelineState;
        snapshot.backendSessionSerial = backend.sessionSerial;
        snapshot.backendHandoffEpoch = backend.handoffEpoch;
        snapshot.gstreamerPlayoutDelayMs = backend.gstreamerPlayoutDelayMs;
        snapshot.pipelineCaps = backend.caps;
        snapshot.pipelineMemoryType = backend.memoryType;
        snapshot.pipelineGpuAdapter = backend.gpuAdapter;
        snapshot.pipelineGpuAdapterLuid = backend.gpuAdapterLuid;
        snapshot.gpuMemoryBudgetBytes = backend.gpuMemoryBudgetBytes;
        snapshot.gpuMemoryUsageBytes = backend.gpuMemoryUsageBytes;
        snapshot.deviceRemovedReason = backend.deviceRemovedReason;
        snapshot.gstreamerVersion = backend.gstreamerVersion;
        snapshot.appsrcBackpressure = backend.appsrcBackpressure;
        snapshot.backendSubmitted = backend.submitted;
        snapshot.backendDecoded = backend.decoded;
        snapshot.rendered = backend.presented;
        snapshot.dropped = backend.dropped;
        snapshot.backendVideoInput = backend.videoInput;
        snapshot.backendVideoSubmitted = backend.videoSubmitted;
        snapshot.backendVideoDecoded = backend.videoDecoded;
        snapshot.backendVideoSink = backend.videoSink;
        snapshot.backendVideoCorrelatedPresented = backend.videoCorrelatedPresented;
        snapshot.backendVideoPresented = backend.videoPresented;
        snapshot.backendVideoSinkRendered = backend.videoSinkRendered;
        snapshot.backendVideoSinkDropped = backend.videoSinkDropped;
        snapshot.backendVideoCorrelationDropped = backend.videoCorrelationDropped;
        snapshot.backendVideoInputKeyframes = backend.videoInputKeyframes;
        snapshot.backendVideoSubmittedKeyframes = backend.videoSubmittedKeyframes;
        snapshot.backendVideoDecodedKeyframes = backend.videoDecodedKeyframes;
        snapshot.backendVideoSinkKeyframes = backend.videoSinkKeyframes;
        snapshot.backendVideoPresentedKeyframes = backend.videoPresentedKeyframes;
        snapshot.backendVideoTimestampClamps = backend.videoTimestampClamps;
        snapshot.backendVideoUnsafeDiscontinuities = backend.videoUnsafeDiscontinuities;
        snapshot.inputFps = backend.inputFps;
        snapshot.submitFps = backend.submitFps;
        snapshot.decodeFps = backend.decodeFps;
        snapshot.sinkFps = backend.sinkFps;
        snapshot.correlatedRenderFps = backend.correlatedPresentFps;
        snapshot.renderFps = backend.presentFps;
        snapshot.backendVideoRatesValid = backend.videoRatesValid;
        snapshot.qos = backend.qos;
        snapshot.backendQueuedBuffers = backend.queuedBuffers;
        snapshot.backendQueuedBytes = backend.queuedBytes;
        snapshot.videoAppsrcLevelBuffers = backend.videoAppsrcLevelBuffers;
        snapshot.videoAppsrcLevelBytes = backend.videoAppsrcLevelBytes;
        snapshot.audioAppsrcLevelBuffers = backend.audioAppsrcLevelBuffers;
        snapshot.audioAppsrcLevelBytes = backend.audioAppsrcLevelBytes;
        snapshot.audioAppsrcQueueMs = backend.audioAppsrcQueueMs;
        snapshot.backendAudioInput = backend.audioInput;
        snapshot.backendAudioSubmitted = backend.audioSubmitted;
        snapshot.backendAudioDecoded = backend.audioDecoded;
        snapshot.backendAudioSink = backend.audioSink;
        snapshot.audioInputFps = backend.audioInputFps;
        snapshot.audioSubmitFps = backend.audioSubmitFps;
        snapshot.audioDecodeFps = backend.audioDecodeFps;
        snapshot.audioSinkFps = backend.audioSinkFps;
        snapshot.backendAudioRatesValid = backend.audioRatesValid;
        snapshot.audioBackpressure = backend.audioBackpressure;
        snapshot.audioQueueLevelBuffers = backend.audioQueueLevelBuffers;
        snapshot.audioQueueLevelBytes = backend.audioQueueLevelBytes;
        snapshot.audioQueueLevelTimeNs = backend.audioQueueLevelTimeNs;
        snapshot.audioGstQueueMs = backend.audioGstQueueMs;
        snapshot.audioSinkRendered = backend.audioSinkRendered;
        snapshot.audioSinkDropped = backend.audioSinkDropped;
        snapshot.audioSinkStatsValid = backend.audioSinkStatsValid;
        snapshot.audioPtsMonotonicClamps = backend.audioPtsMonotonicClamps;
        snapshot.audioRecoveryAction = backend.audioRecoveryAction;
        snapshot.audioSegmentId = backend.audioSegmentId;
        snapshot.audioSegmentFirstCursorUs = backend.audioSegmentFirstCursorUs;
        snapshot.audioSegmentFirstSamples = backend.audioSegmentFirstSamples;
        snapshot.audioSinkBufferTimeUs = backend.audioSinkBufferTimeUs;
        snapshot.audioSinkLatencyTimeUs = backend.audioSinkLatencyTimeUs;
        snapshot.audioDeviceTimestampJumps = backend.audioDeviceTimestampJumps;
        snapshot.audioTimelineReanchors = backend.audioTimelineReanchors;
        snapshot.audioDevicePhaseErrorNs = backend.audioDevicePhaseErrorNs;
        snapshot.audioClockState = backend.audioClockState;
        snapshot.audioGapReason = backend.audioGapReason;
        snapshot.audioPhaseErrorMs = backend.audioPhaseErrorMs;
        snapshot.audioSourcePhaseDebtMs = backend.audioSourcePhaseDebtMs;
        snapshot.audioPlayoutQueueMs = backend.audioPlayoutQueueMs;
        snapshot.audioSinkStallMs = backend.audioSinkStallMs;
        snapshot.audioRateEstimatePpm = backend.audioRateEstimatePpm;
        snapshot.audioRateCorrectionPpm = backend.audioRateCorrectionPpm;
        snapshot.audioRephaseCount = backend.audioRephaseCount;
        snapshot.audioCatchupCount = std::max(
            snapshot.audioCatchupCount, backend.audioCatchupCount);
        snapshot.audioCatchupDroppedAu += backend.audioCatchupDroppedAu;
        snapshot.audioLastPacketAgeMs = backend.audioLastPacketAgeMs;
        snapshot.audioFeederQueueMs = backend.audioFeederQueueMs;
        snapshot.lastBackendAudioPtsNs = backend.lastAudioPtsNs;
        snapshot.lastBackendAudioSinkPtsNs = backend.lastAudioSinkPtsNs;
        snapshot.pendingTimestampDepth = backend.pendingTimestampDepth;
        snapshot.presentReadyDepth = backend.presentReadyDepth;
        snapshot.lastBackendVideoSourceTimestampUs = backend.lastVideoSourceTimestampUs;
        snapshot.lastBackendVideoPtsNs = backend.lastVideoPtsNs;
        snapshot.lastBackendVideoDurationNs = backend.lastVideoDurationNs;
        snapshot.lastBackendSinkPtsNs = backend.lastSinkPtsNs;
        snapshot.lastBackendPresentedPtsNs = backend.lastPresentedPtsNs;
        snapshot.lastPresentedVideoMediaUs =
            backend.lastPresentedSourceTimestampUs;
        snapshot.pipelineRunningTimeNs = backend.pipelineRunningTimeNs;
        snapshot.videoPtsAheadNs = backend.videoPtsAheadNs;
        snapshot.sinkPtsAheadNs = backend.sinkPtsAheadNs;
        snapshot.sourceToSubmitMs = backend.sourceToSubmitMs;
        snapshot.submitToDecodeMs = backend.submitToDecodeMs;
        snapshot.decodeToPresentMs = backend.decodeToPresentMs;
        snapshot.presentCallMs = {
            renderStats.present.samples,
            renderStats.present.p50Ms,
            renderStats.present.p95Ms,
            renderStats.present.p99Ms};
        snapshot.presentIntervalMs = {
            renderStats.presentInterval.samples,
            renderStats.presentInterval.p50Ms,
            renderStats.presentInterval.p95Ms,
            renderStats.presentInterval.p99Ms};
        snapshot.decodedQueueDepth = renderStats.decodedQueueDepth;
        snapshot.decodedQueueCapacity = renderStats.decodedQueueCapacity;
        snapshot.decodedFramesDropped = renderStats.decodedFramesDropped;
        snapshot.presentBusyDrops = renderStats.presentBusyDrops;
        snapshot.codecApiLowLatencyEnabled = renderStats.codecApiLowLatencyEnabled;
        snapshot.mfLowLatencyEnabled = renderStats.mfLowLatencyEnabled;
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

        snapshot.inputAvDeltaUs = snapshot.latestPacketAvDeltaUs;
        snapshot.hasInputAvDelta = snapshot.hasLatestPacketAvDelta;
        bool hasPresentedVideoMedia =
            videoStreamActive && backend.videoCorrelatedPresented != 0;
#ifdef NEARCAST_MEDIA_CORE_TESTING
        std::function<std::optional<std::uint64_t>()> presentedHook;
        {
            std::lock_guard<std::mutex> lock(mutex);
            presentedHook = testHooks.presentedVideoSourceTimestampUs;
        }
        if (presentedHook) {
            const auto presented = presentedHook();
            hasPresentedVideoMedia = videoStreamActive && presented.has_value();
            snapshot.lastPresentedVideoMediaUs = presented.value_or(0);
        }
#endif
        snapshot.hasPlayoutAvDelta =
            hasPresentedVideoMedia && snapshot.audioPlaybackClockValid;
        snapshot.hasPresentedVideoMedia = hasPresentedVideoMedia;
        if (snapshot.hasPlayoutAvDelta) {
            snapshot.playoutAvDeltaUs = CursorDeltaUs(
                snapshot.lastPresentedVideoMediaUs,
                snapshot.audioPlaybackMediaUs);
        }
        snapshot.hasAudioBuffered =
            snapshot.audioPlaybackClockValid && snapshot.hasAudioCursor;
        if (snapshot.hasAudioBuffered) {
            snapshot.audioBufferedMs = CursorDeltaUs(
                snapshot.lastAudioMediaUs,
                snapshot.audioPlaybackMediaUs) / 1000;
        }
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

    void invalidateAudioPlaybackClockLocked()
    {
        ++audioClockFence;
        audioPlaybackClock = {};
        stats.audioPlaybackClockValid = false;
        stats.audioPlaybackMediaUs = 0;
        stats.mediaAvDeltaUs = 0;
        stats.hasMediaAvDelta = false;
        stats.audioMasterFallback =
            options.avSyncMode == MediaCoreAvSyncMode::AudioMaster;
    }

    void setMuted(bool muted)
    {
        std::uint64_t lifecycleEpoch = 0;
        std::uint64_t clockFence = 0;
        std::optional<nearcast::media::EncodedStreamKey> streamKey;
        {
            std::lock_guard<std::mutex> lock(mutex);
            lifecycleEpoch = audioLifecycleEpoch;
            invalidateAudioPlaybackClockLocked();
            clockFence = audioClockFence;
            if (activeAudioDescriptor.has_value()) {
                streamKey = activeAudioDescriptor->key;
            }
        }
        renderer.setMuted(muted);
        const auto playback = audioPlaybackClockStatsForWorker();
        std::lock_guard<std::mutex> lock(mutex);
        if (lifecycleEpoch != audioLifecycleEpoch || clockFence != audioClockFence ||
            streamKey.has_value() != activeAudioDescriptor.has_value() ||
            (streamKey.has_value() &&
             !SameStreamKey(*streamKey, activeAudioDescriptor->key))) {
            return;
        }
        audioPlaybackClock = playback;
        stats.audioPlaybackClockValid = playback.valid && audioTimeline.active;
        stats.audioMasterFallback =
            options.avSyncMode == MediaCoreAvSyncMode::AudioMaster &&
            !stats.audioPlaybackClockValid;
    }

    bool isMuted() const
    {
        return renderer.isMuted();
    }

    bool toggleMuted()
    {
        std::uint64_t lifecycleEpoch = 0;
        std::uint64_t clockFence = 0;
        std::optional<nearcast::media::EncodedStreamKey> streamKey;
        {
            std::lock_guard<std::mutex> lock(mutex);
            lifecycleEpoch = audioLifecycleEpoch;
            invalidateAudioPlaybackClockLocked();
            clockFence = audioClockFence;
            if (activeAudioDescriptor.has_value()) {
                streamKey = activeAudioDescriptor->key;
            }
        }
        const bool muted = renderer.toggleMuted();
        const auto playback = audioPlaybackClockStatsForWorker();
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (lifecycleEpoch == audioLifecycleEpoch &&
                clockFence == audioClockFence &&
                streamKey.has_value() == activeAudioDescriptor.has_value() &&
                (!streamKey.has_value() ||
                 SameStreamKey(*streamKey, activeAudioDescriptor->key))) {
                audioPlaybackClock = playback;
                stats.audioPlaybackClockValid = playback.valid && audioTimeline.active;
                stats.audioMasterFallback =
                    options.avSyncMode == MediaCoreAvSyncMode::AudioMaster &&
                    !stats.audioPlaybackClockValid;
            }
        }
        return muted;
    }

    bool consumeStopCastingRequested()
    {
        return renderer.consumeStopCastingRequested();
    }

    bool consumeBackendFatalRequested()
    {
        return renderer.consumeBackendFatalRequested();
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
            const auto previousInitialBufferMs = options.initialBufferMs;
            options.maxVideoFrames = nextOptions.maxVideoFrames;
            options.flowMode = nextOptions.flowMode;
            options.avSyncMode = nextOptions.avSyncMode;
            options.initialBufferMs = nextOptions.initialBufferMs;
            options.maxQueueLatencyMs = nextOptions.maxQueueLatencyMs;
            options.catchUpRecoveryBufferMs = nextOptions.catchUpRecoveryBufferMs;
            options.decodedVideoQueueDepth = nextOptions.decodedVideoQueueDepth;
            // A live profile change must move an already-established
            // media-to-wall-clock anchor. Otherwise the reported Realtime
            // policy changes while the old Conservative offset remains in
            // effect until the next stream generation.
            if (clockMapped && previousInitialBufferMs != options.initialBufferMs) {
                const auto deltaMs = static_cast<std::int64_t>(options.initialBufferMs) -
                    static_cast<std::int64_t>(clockAnchorBufferMs);
                baseTime += std::chrono::milliseconds(deltaMs);
                clockAnchorBufferMs = options.initialBufferMs;
            }
            // A candidate sampled under a different budget/profile must not
            // carry over and immediately flush the decoder after a live
            // policy change.
            recoveryPolicy.clearCandidate();
            dropOldFramesIfNeededLocked();
            effectiveMaxFrames = effectiveMaxVideoFramesLocked();
        }
        cv.notify_all();
        renderer.setDecodedVideoQueueDepth(nextOptions.decodedVideoQueueDepth);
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

    void setVideoKeyFrameRequestHandler(
        std::function<void(const VideoKeyFrameRequest&)> handler)
    {
        std::lock_guard<std::mutex> lock(mutex);
        videoKeyFrameRequestHandler = std::move(handler);
    }

#ifdef NEARCAST_MEDIA_CORE_TESTING
    void setTestHooks(MediaCoreTestHooks hooks)
    {
        std::lock_guard<std::mutex> lock(mutex);
        testSchedulingModeOverride.store(
            hooks.schedulingModeOverride.has_value()
                ? static_cast<int>(*hooks.schedulingModeOverride) : -1,
            std::memory_order_relaxed);
        testHooks = std::move(hooks);
    }

    void requestBackendFatalForTest()
    {
        renderer.requestBackendFatalForTest();
    }
#endif

    nearcast::media::VideoDecoderRecoveryResult recoverVideoDecoderForWorker(
        std::string_view reason,
        const nearcast::media::EncodedStreamKey& expectedStream)
    {
#ifdef NEARCAST_MEDIA_CORE_TESTING
        std::function<nearcast::media::VideoDecoderRecoveryResult(std::string_view)> hook;
        {
            std::lock_guard<std::mutex> lock(mutex);
            hook = testHooks.recoverVideoDecoder;
        }
        if (hook) {
            return hook(reason);
        }
#endif
        return renderer.recoverVideoDecoder(reason, expectedStream);
    }

    nearcast::media::SubmitResult deliverVideoForWorker(
        const nearcast::media::EncodedMediaChunk& stream,
        std::optional<std::chrono::steady_clock::time_point> targetPresentationTime)
    {
#ifdef NEARCAST_MEDIA_CORE_TESTING
        std::function<nearcast::media::SubmitResult(
            const nearcast::media::EncodedMediaChunk&)> submitHook;
        std::function<bool(const nearcast::media::EncodedMediaChunk&)> hook;
        {
            std::lock_guard<std::mutex> lock(mutex);
            submitHook = testHooks.submitVideo;
            hook = testHooks.deliverVideo;
        }
        if (submitHook) {
            return submitHook(stream);
        }
        if (hook) {
            return hook(stream)
                ? nearcast::media::SubmitResult::Submitted
                : nearcast::media::SubmitResult::Rejected;
        }
#endif
        return renderer.submitStreamChunk(
            nearcast::media::EncodedMediaKind::Video,
            stream,
            targetPresentationTime);
    }

    nearcast::media::SubmitResult deliverAudioForWorker(
        const nearcast::media::EncodedMediaChunk& stream)
    {
#ifdef NEARCAST_MEDIA_CORE_TESTING
        std::function<nearcast::media::SubmitResult(
            const nearcast::media::EncodedMediaChunk&)> submitHook;
        std::function<void(const nearcast::media::EncodedMediaChunk&)> hook;
        {
            std::lock_guard<std::mutex> lock(mutex);
            submitHook = testHooks.submitAudio;
            hook = testHooks.deliverAudio;
        }
        if (submitHook) {
            return submitHook(stream);
        }
        if (hook) {
            hook(stream);
            return nearcast::media::SubmitResult::Submitted;
        }
#endif
        return renderer.onStreamChunk(nearcast::media::EncodedMediaKind::Audio, stream);
    }

    nearcast::media::AudioPlaybackClockStats audioPlaybackClockStatsForWorker()
    {
#ifdef NEARCAST_MEDIA_CORE_TESTING
        std::function<nearcast::media::AudioPlaybackClockStats()> hook;
        {
            std::lock_guard<std::mutex> lock(mutex);
            hook = testHooks.audioPlaybackClockStats;
        }
        if (hook) {
            return hook();
        }
#endif
        return renderer.audioPlaybackClockStats();
    }

    void openStream(const nearcast::media::EncodedMediaDescriptor& info)
    {
        if (info.kind == nearcast::media::EncodedMediaKind::Video) {
            const auto contract = nearcast::media::ResolveVideoStreamContract(info);
            if (!contract.has_value()) {
                logLine("MediaCore unsupported video codec=" + info.codec);
                return;
            }
            if (rendererAutoStartEnabled.load()) {
                ensureRendererRunning();
            } else {
                logLine("MediaCore video openStream ignored while renderer auto-start is disabled");
                return;
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                flushVideoStateLocked();
                activeVideoContract = *contract;
                activeVideoCodec = contract->codec == nearcast::media::EncodedVideoCodec::H265
                    ? "h265" : "h264";
                videoAssembler.setCodec(activeVideoCodec);
                desiredVideoStreamKey = info.key;
            }
            renderer.onStreamOpened(info);
        } else if (info.kind == nearcast::media::EncodedMediaKind::Audio) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                ++audioLifecycleEpoch;
                // Lifecycle commands must not sit behind encoded AUs from a
                // previous generation. Drop that stale ingress before
                // enqueueing Open so the audio worker can establish the new
                // descriptor immediately.
                audioIngress.clear();
                audioIngressBytes = 0;
                audioIngressFrames = 0;
                audioTimeline.reset();
                resetAudioIngressDropEpisodeLocked();
                activeAudioDescriptor.reset();
                desiredAudioStreamKey = info.key;
                invalidateAudioPlaybackClockLocked();
                firstAudioChunkLogged = false;
                stats.audioClockStatsValid = false;
                stats.audioClockDriftPpm = 0.0;
                stats.lastAudioMediaUs = 0;
                stats.hasMediaAvDelta = false;
                stats.audioPlaybackClockValid = false;
                stats.audioMasterFallback =
                    options.avSyncMode == MediaCoreAvSyncMode::AudioMaster;
                AudioIngressItem item;
                item.kind = AudioIngressKind::Open;
                item.descriptor = info;
                item.streamKey = info.key;
                item.lifecycleEpoch = audioLifecycleEpoch;
                audioIngress.push_back(std::move(item));
            }
            audioCv.notify_one();
            return;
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
            {
                std::lock_guard<std::mutex> lock(mutex);
                ++stats.audioReceived;
                if (!desiredAudioStreamKey.has_value() ||
                    !SameStreamKey(*desiredAudioStreamKey, stream.key)) {
                    return;
                }
                updateCursorStatsLocked(kind, stream.cursor, SourceTimestampUs(stream));
                enqueueAudioFrameLocked(stream, std::chrono::steady_clock::now());
            }
            audioCv.notify_one();
            return;
        }

        {
            std::lock_guard<std::mutex> lock(mutex);
            ++stats.videoReceived;
            if (!desiredVideoStreamKey.has_value() ||
                !SameStreamKey(*desiredVideoStreamKey, stream.key)) {
                return;
            }
            if (!acceptVideoSequenceLocked(stream)) {
                return;
            }
            updateCursorStatsLocked(kind, stream.cursor, SourceTimestampUs(stream));
            auto assembly = videoAssembler.push(stream);
            logAssemblerOrphansLocked();
            for (auto& frame : assembly.ready) {
                if (nearcast::media::hasFlag(
                        frame.stream.flags,
                        nearcast::media::EncodedMediaChunkFlag::EndOfFrame)) {
                    ++stats.eofCompletedFrames;
                }
                auAssemblySamples.add(frame.assemblyMs);
                enqueueVideoFrameLocked(std::move(frame));
            }
            if (assembly.oversizedAccessUnit.has_value()) {
                ++stats.videoQueueDropped;
                beginHardRecoveryLocked(
                    "video-au-memory-hard-limit",
                    assembly.oversizedAccessUnit->streamId,
                    false,
                    preserveCurrentRecoveryForHardFaultLocked());
            }
        }
        cv.notify_one();
        dispatchPendingKeyFrameRequest();
    }

    void closeStream(nearcast::media::EncodedMediaKind kind,
                     const nearcast::media::EncodedStreamKey& streamKey)
    {
        if (kind == nearcast::media::EncodedMediaKind::Video) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!desiredVideoStreamKey.has_value() ||
                    !SameStreamKey(*desiredVideoStreamKey, streamKey)) {
                    return;
                }
                desiredVideoStreamKey.reset();
                flushVideoStateLocked();
                activeVideoContract.reset();
                activeVideoCodec = "h264";
                videoAssembler.setCodec(activeVideoCodec);
            }
            cv.notify_all();
        } else if (kind == nearcast::media::EncodedMediaKind::Audio) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!desiredAudioStreamKey.has_value() ||
                    !SameStreamKey(*desiredAudioStreamKey, streamKey)) {
                    return;
                }
                ++audioLifecycleEpoch;
                audioIngress.clear();
                audioIngressBytes = 0;
                audioIngressFrames = 0;
                audioTimeline.reset();
                resetAudioIngressDropEpisodeLocked();
                activeAudioDescriptor.reset();
                desiredAudioStreamKey.reset();
                invalidateAudioPlaybackClockLocked();
                AudioIngressItem item;
                item.kind = AudioIngressKind::Close;
                item.streamId = streamKey.streamId;
                item.streamKey = streamKey;
                item.lifecycleEpoch = audioLifecycleEpoch;
                audioIngress.push_back(std::move(item));
                stats.audioClockStatsValid = false;
                stats.audioClockDriftPpm = 0.0;
                stats.audioPlaybackClockValid = false;
                stats.audioMasterFallback =
                    options.avSyncMode == MediaCoreAvSyncMode::AudioMaster;
            }
            audioCv.notify_one();
            return;
        }
        renderer.onStreamClosed(kind, streamKey);
    }

    void closeStream(nearcast::media::EncodedMediaKind kind, std::uint32_t streamId)
    {
        std::optional<nearcast::media::EncodedStreamKey> activeKey;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto& desired = kind == nearcast::media::EncodedMediaKind::Video
                ? desiredVideoStreamKey
                : desiredAudioStreamKey;
            if (desired.has_value() && desired->streamId == streamId) {
                activeKey = desired;
            }
        }
        if (activeKey.has_value()) {
            closeStream(kind, *activeKey);
        }
    }

    void logLine(std::string_view line) const
    {
        if (log) {
            log(line);
        }
    }

    void updateCursorStatsLocked(nearcast::media::EncodedMediaKind kind,
                                 std::uint64_t cursor,
                                 std::uint64_t sourceTimestampUs)
    {
        if (kind == nearcast::media::EncodedMediaKind::Video) {
            stats.lastVideoCursor = cursor;
            stats.lastVideoMediaUs = sourceTimestampUs;
            stats.hasVideoCursor = true;
            lastVideoTime = std::chrono::steady_clock::now();
        } else {
            stats.lastAudioCursor = cursor;
            stats.lastAudioMediaUs = sourceTimestampUs;
            stats.hasAudioCursor = true;
            lastAudioTime = std::chrono::steady_clock::now();
        }

        if (stats.hasVideoCursor && stats.hasAudioCursor) {
            stats.lastAvDeltaUs = CursorDeltaUs(stats.lastVideoMediaUs, stats.lastAudioMediaUs);
            stats.latestPacketAvDeltaUs = stats.lastAvDeltaUs;
            stats.hasAvDelta = true;
            stats.hasLatestPacketAvDelta = true;
        }
    }

    std::uint64_t audioIngressSpanMsLocked() const
    {
        const AudioIngressItem* first = nullptr;
        const AudioIngressItem* last = nullptr;
        for (const auto& item : audioIngress) {
            if (item.kind != AudioIngressKind::Frame ||
                item.lifecycleEpoch != audioLifecycleEpoch) {
                continue;
            }
            if (first == nullptr) {
                first = &item;
            }
            last = &item;
        }
        if (first == nullptr || last == nullptr) {
            return 0;
        }
        if (effectiveSchedulingMode() ==
            nearcast::media::SchedulingMode::BackendClock) {
            // NT10 does not emit AAC while the source is silent.  The first
            // AU after that pause can therefore have a large cursor delta
            // even when the MediaCore ingress contains only a few fresh
            // packets.  Gst owns the sample-count timeline; MediaCore's
            // queue budget must use host waiting age here, not the source
            // cursor gap, or a source pause will look like stale backlog.
            const auto now = std::chrono::steady_clock::now();
            if (first->arrival.time_since_epoch().count() == 0 ||
                now <= first->arrival) {
                return 0;
            }
            return static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - first->arrival).count());
        }
        if (first == last) {
            const auto sampleRate = activeAudioDescriptor.has_value() &&
                    activeAudioDescriptor->sampleRate != 0
                ? activeAudioDescriptor->sampleRate
                : nearcast::media::AudioTimelineState::kDefaultSampleRate;
            return nearcast::media::samplesToUs(
                       nearcast::media::AudioTimelineState::kSamplesPerPacket,
                       sampleRate) / 1000ULL;
        }
        const auto cursorDelta = CursorDeltaUs(
            SourceTimestampUs(last->stream), SourceTimestampUs(first->stream));
        if (cursorDelta > 0) {
            return static_cast<std::uint64_t>(cursorDelta) / 1000ULL;
        }
        const auto sampleRate = activeAudioDescriptor.has_value() &&
                activeAudioDescriptor->sampleRate != 0
            ? activeAudioDescriptor->sampleRate
            : nearcast::media::AudioTimelineState::kDefaultSampleRate;
        return nearcast::media::samplesToUs(
                   (audioIngressFrames - 1ULL) *
                       nearcast::media::AudioTimelineState::kSamplesPerPacket,
                   sampleRate) /
            1000ULL;
    }

    bool audioIngressBelowDropRearmWatermarkLocked() const
    {
        return audioIngressBytes <= audioIngressMaxBytesLocked() / 2ULL &&
            audioIngressSpanMsLocked() <= audioIngressMaxMsLocked() / 2ULL;
    }

    nearcast::media::SchedulingMode effectiveSchedulingMode() const
    {
        const auto overrideValue = testSchedulingModeOverride.load(
            std::memory_order_relaxed);
        if (overrideValue >= 0) {
            return static_cast<nearcast::media::SchedulingMode>(overrideValue);
        }
        return renderer.schedulingMode();
    }

    std::uint64_t audioIngressMaxBytesLocked() const
    {
        return effectiveSchedulingMode() == nearcast::media::SchedulingMode::BackendClock
            ? kGstMaxAudioIngressBytes : kMfMaxAudioIngressBytes;
    }

    std::uint64_t audioIngressMaxMsLocked() const
    {
        return effectiveSchedulingMode() == nearcast::media::SchedulingMode::BackendClock
            ? kGstMaxAudioIngressMs : kMfMaxAudioIngressMs;
    }

    void resetAudioIngressDropEpisodeLocked()
    {
        audioIngressDropEpisodeActive = false;
        audioLatencyCatchupActive = false;
        audioLatencyCatchupRecoverySubmitted = false;
        audioLatencyCatchupRecoverySubmittedAt = {};
        audioIngressDiscontinuityPending = false;
    }

    void enqueueAudioFrameLocked(
        const nearcast::media::EncodedMediaChunk& stream,
        std::chrono::steady_clock::time_point arrival)
    {
        AudioIngressItem item;
        item.kind = AudioIngressKind::Frame;
        item.stream = stream;
        item.lifecycleEpoch = audioLifecycleEpoch;
        item.arrival = arrival;
        audioIngress.push_back(std::move(item));
        audioIngressBytes += stream.data.size();
        ++audioIngressFrames;
        stats.maxAudioIngressFrames =
            std::max(stats.maxAudioIngressFrames, audioIngressFrames);
        stats.maxAudioIngressBytes =
            std::max(stats.maxAudioIngressBytes, audioIngressBytes);

        bool dropped = false;
        while (audioIngressFrames != 0 &&
               (audioIngressBytes > audioIngressMaxBytesLocked() ||
                audioIngressSpanMsLocked() > audioIngressMaxMsLocked())) {
            const auto oldest = std::find_if(
                audioIngress.begin(), audioIngress.end(), [](const AudioIngressItem& queued) {
                    return queued.kind == AudioIngressKind::Frame;
                });
            if (oldest == audioIngress.end()) {
                break;
            }
            audioIngressBytes -= oldest->stream.data.size();
            --audioIngressFrames;
            ++stats.audioIngressDrops;
            stats.audioIngressDroppedBytes += oldest->stream.data.size();
            audioIngress.erase(oldest);
            dropped = true;
        }
        if (dropped && !audioIngressDropEpisodeActive) {
            // Do not stamp the current queue head here. During a blocked
            // audio delivery that head can change for every incoming packet,
            // turning one bounded-loss incident into a reset storm. The
            // worker attaches this single marker to the next frame it really
            // consumes, after all older dropped packets are gone.
            audioIngressDropEpisodeActive = true;
            audioIngressDiscontinuityPending = true;
        }
    }

    std::pair<std::uint64_t, std::uint64_t> trimAudioIngressToSpanLocked(
        std::uint64_t targetMs)
    {
        std::uint64_t droppedAu = 0;
        std::uint64_t droppedBytes = 0;
        while (audioIngressFrames != 0 && audioIngressSpanMsLocked() > targetMs) {
            const auto oldest = std::find_if(
                audioIngress.begin(), audioIngress.end(), [this](const AudioIngressItem& queued) {
                    return queued.kind == AudioIngressKind::Frame &&
                        queued.lifecycleEpoch == audioLifecycleEpoch;
                });
            if (oldest == audioIngress.end()) break;
            const auto bytes = static_cast<std::uint64_t>(oldest->stream.data.size());
            audioIngressBytes -= std::min(audioIngressBytes, bytes);
            --audioIngressFrames;
            ++droppedAu;
            droppedBytes += bytes;
            audioIngress.erase(oldest);
        }
        return {droppedAu, droppedBytes};
    }

    nearcast::media::AudioTimelinePacketResult updateAudioTimelineStatsLocked(
        const nearcast::media::EncodedMediaChunk& stream,
        std::chrono::steady_clock::time_point arrival,
        bool suppressImplicitReset,
        bool backendOwnsClock)
    {
        auto result = audioTimeline.notePacket(
            stream.key.streamId,
            stream.seqId,
            SourceTimestampUs(stream),
            nearcast::media::hasFlag(
                stream.flags, nearcast::media::EncodedMediaChunkFlag::Discontinuity),
            arrival,
            suppressImplicitReset,
            stream.sourceTimestampValid || stream.sourceTimestampUs != 0);
        if (!result.accepted) {
            ++stats.audioSequenceDrops;
            return result;
        }
        stats.lastAudioMediaUs = result.mediaUs;
        stats.audioClockStatsValid = audioTimeline.driftValid;
        stats.audioClockDriftPpm = audioTimeline.driftPpm;
        if (result.reset) {
            stats.lastAudioDiscontinuityReason =
                nearcast::media::audioTimelineDiscontinuityName(result.discontinuity);
            if (result.discontinuity ==
                nearcast::media::AudioTimelineDiscontinuity::SequenceGap) {
                ++stats.audioSequenceGaps;
            } else if (result.discontinuity ==
                       nearcast::media::AudioTimelineDiscontinuity::CursorMismatch) {
                ++stats.audioCursorDiscontinuities;
            }
            // Gst owns audio segment/recovery decisions.  MediaCore retains
            // this result for continuity diagnostics, but only a sequence gap
            // or an explicit discontinuity may be forwarded as a Gst fence;
            // cursor mismatch and arrival gap must be classified from the
            // actual AU by HidGstAudioClockDiscipline.
            const bool explicitDiscontinuity = nearcast::media::hasFlag(
                stream.flags, nearcast::media::EncodedMediaChunkFlag::Discontinuity);
            const bool observationOnly = backendOwnsClock &&
                !explicitDiscontinuity &&
                result.discontinuity !=
                    nearcast::media::AudioTimelineDiscontinuity::SequenceGap;
            if (observationOnly) {
                // GStreamer classifies the packet using seq, cursor, arrival
                // and queue age together.  A host arrival pause or ordinary
                // cursor/sample phase error is not a source-clock reset and
                // must not flush the branch or invalidate its playback clock.
                result.reset = false;
            } else {
                ++stats.audioTimelineResets;
                // The timeline has already moved to a new anchor, while the
                // renderer reset and first write happen after this lock is
                // released.  Never combine that new timeline with a cached
                // clock from the old WASAPI pipeline during this hand-off
                // window.
                if (!backendOwnsClock) {
                    invalidateAudioPlaybackClockLocked();
                }
            }
        }
        if (stats.hasVideoCursor) {
            stats.mediaAvDeltaUs = CursorDeltaUs(stats.lastVideoMediaUs, stats.lastAudioMediaUs);
            stats.hasMediaAvDelta = true;
        }
        return result;
    }

    void updateAudioPlaybackStatsLocked(MediaCoreStats& snapshot) const
    {
        const auto playback = audioPlaybackClock;
        snapshot.audioPlaybackClockValid = playback.valid && audioTimeline.active;
        snapshot.audioMasterFallback =
            options.avSyncMode == MediaCoreAvSyncMode::AudioMaster &&
            !snapshot.audioPlaybackClockValid;
        if (!snapshot.audioPlaybackClockValid) {
            return;
        }

        snapshot.audioPlaybackMediaUs = audioPlaybackMediaUsLocked(playback);
        if (options.avSyncMode == MediaCoreAvSyncMode::AudioMaster && snapshot.hasVideoCursor) {
            snapshot.mediaAvDeltaUs =
                CursorDeltaUs(snapshot.lastVideoMediaUs, snapshot.audioPlaybackMediaUs);
            snapshot.hasMediaAvDelta = true;
        }
    }

    std::uint64_t audioPlaybackMediaUsLocked(
        const nearcast::media::AudioPlaybackClockStats& playback) const
    {
        const auto sampleRate = playback.sampleRate == 0
            ? audioTimeline.sampleRate
            : playback.sampleRate;
        const auto anchor = playback.anchorValid
            ? playback.anchorCursorUs
            : audioTimeline.anchorCursorUs;
        return anchor + nearcast::media::samplesToUs(
            playback.playedFramesEstimate, sampleRate);
    }

    void clearCachedVideoConfigLocked()
    {
        cachedH265Pps.reset();
        cachedVideoVps.clear();
        cachedVideoSps.clear();
        cachedVideoPps.clear();
        cachedVideoConfig.clear();
    }

    void resetVideoTimestampMappingLocked()
    {
        videoTimestampAnchorValid = false;
        videoTimestampAnchorUs = 0;
        videoTimestampLastSequence = 0;
        videoTimestampSequenceValid = false;
    }

    std::optional<std::uint64_t> noteCompleteVideoTimestampLocked(
        const AssembledVideoFrame& frame,
        bool completeAccessUnit,
        bool containsVclNal)
    {
        // Timestamp jumps are meaningful only across complete access units.
        // An incomplete AU already lacks a safe reference boundary, so start
        // a fresh observation window instead of inferring a clock reset from
        // it.
        if (!completeAccessUnit) {
            resetVideoTimestampMappingLocked();
            return std::nullopt;
        }

        const bool sequenceContinuous = videoTimestampSequenceValid &&
            static_cast<std::uint32_t>(
                frame.firstSeq - videoTimestampLastSequence) == 1U;
        videoTimestampLastSequence = frame.lastSeq;
        videoTimestampSequenceValid = true;

        const bool explicitDiscontinuity = nearcast::media::hasFlag(
            frame.stream.flags,
            nearcast::media::EncodedMediaChunkFlag::Discontinuity);
        if (explicitDiscontinuity) {
            // The explicit recovery path already owns this incident.  The
            // next VCL timestamp becomes a new observation anchor rather than
            // being counted again as an implicit jump.
            videoTimestampAnchorValid = false;
        }
        if (!containsVclNal) {
            // SPS/PPS-only AUs may use a synthetic cursor.  Preserve sequence
            // continuity, but never use their cursor as a sampling-clock
            // anchor.
            return std::nullopt;
        }

        const auto timestampUs = SourceTimestampUs(frame.stream);
        if (!videoTimestampAnchorValid || !sequenceContinuous ||
            explicitDiscontinuity) {
            videoTimestampAnchorValid = true;
            videoTimestampAnchorUs = timestampUs;
            return std::nullopt;
        }

        const auto timestampDeltaUs = timestampUs >= videoTimestampAnchorUs
            ? timestampUs - videoTimestampAnchorUs
            : videoTimestampAnchorUs - timestampUs;
        // Always advance to the adjacent complete VCL sample. MediaCore can
        // receive a long but valid backlog in one burst; comparing every frame
        // to the first queued timestamp would misclassify its accumulated span
        // as a device-clock jump.
        videoTimestampAnchorUs = timestampUs;
        if (timestampDeltaUs <= kVideoTimestampJumpToleranceUs) {
            return std::nullopt;
        }

        // Decoder/Gst re-anchoring is intentionally delayed until MediaCore
        // selects a safe IDR.
        return timestampDeltaUs;
    }

    void updateCachedVideoConfigLocked(
        const nearcast::media::EncodedMediaBytes& bytes)
    {
        const bool h265 = activeVideoCodec == "h265" || activeVideoCodec == "hevc";
        auto vps = h265 ? ExtractH265ConfigNalType(bytes, 32) : nearcast::media::EncodedMediaBytes{};
        auto sps = h265 ? ExtractH265ConfigNalType(bytes, 33) : ExtractH264ConfigNalType(bytes, 7);
        auto pps = h265 ? ExtractH265ConfigNalType(bytes, 34) : ExtractH264ConfigNalType(bytes, 8);
        if (!vps.empty()) cachedVideoVps = std::move(vps);
        if (!sps.empty()) {
            cachedVideoSps = std::move(sps);
        }
        if (!pps.empty()) {
            cachedVideoPps = std::move(pps);
            if (h265) cachedH265Pps = ExtractH265PpsInfo(cachedVideoPps);
        }
        cachedVideoConfig.clear();
        cachedVideoConfig.reserve(cachedVideoVps.size() + cachedVideoSps.size() + cachedVideoPps.size());
        cachedVideoConfig.insert(cachedVideoConfig.end(), cachedVideoVps.begin(), cachedVideoVps.end());
        cachedVideoConfig.insert(
            cachedVideoConfig.end(), cachedVideoSps.begin(), cachedVideoSps.end());
        cachedVideoConfig.insert(
            cachedVideoConfig.end(), cachedVideoPps.begin(), cachedVideoPps.end());
    }

    std::size_t prependMissingCachedVideoConfigLocked(
        nearcast::media::EncodedMediaChunk& stream)
    {
        if (cachedVideoConfig.empty()) {
            return 0;
        }
        const bool h265 = activeVideoCodec == "h265" || activeVideoCodec == "hevc";
        const bool hasVps = !cachedVideoVps.empty() &&
            !ExtractH265ConfigNalType(stream.data, 32).empty();
        const bool hasSps = !(h265 ? ExtractH265ConfigNalType(stream.data, 33)
                                  : ExtractH264ConfigNalType(stream.data, 7)).empty();
        const bool hasPps = !(h265 ? ExtractH265ConfigNalType(stream.data, 34)
                                  : ExtractH264ConfigNalType(stream.data, 8)).empty();
        nearcast::media::EncodedMediaBytes prefix;
        prefix.reserve(
            (h265 && !hasVps ? cachedVideoVps.size() : 0U) +
            (hasSps ? 0U : cachedVideoSps.size()) +
            (hasPps ? 0U : cachedVideoPps.size()));
        if (h265 && !hasVps) prefix.insert(prefix.end(), cachedVideoVps.begin(), cachedVideoVps.end());
        if (!hasSps) {
            prefix.insert(prefix.end(), cachedVideoSps.begin(), cachedVideoSps.end());
        }
        if (!hasPps) {
            prefix.insert(prefix.end(), cachedVideoPps.begin(), cachedVideoPps.end());
        }
        if (prefix.empty()) {
            return 0;
        }

        nearcast::media::EncodedMediaBytes recovered;
        recovered.reserve(prefix.size() + stream.data.size());
        recovered.insert(recovered.end(), prefix.begin(), prefix.end());
        recovered.insert(recovered.end(), stream.data.begin(), stream.data.end());
        stream.data = std::move(recovered);
        stream.flags |= nearcast::media::EncodedMediaChunkFlag::Config;
        return prefix.size();
    }

    bool preserveCurrentRecoveryForHardFaultLocked() const
    {
        return activeRecoveryToken != 0 &&
            (recoveryState == VideoRecoveryState::AwaitingIdrSoft ||
             recoveryState == VideoRecoveryState::AwaitingIdrHard ||
             recoveryState == VideoRecoveryState::Switching);
    }

    void startRecoveryIncidentLocked(VideoRecoveryState state,
                                     std::string_view reason)
    {
        ++recoveryId;
        activeRecoveryToken = ++recoveryToken;
        recoveryTargetToken = 0;
        recoveryTargetCursor = 0;
        recoveryState = state;
        recoveryRequestSent = false;
        pendingVideoKeyFrameRequest.reset();
        recoveryDecoderResetAttempted = false;
        recoveryResyncCounted = false;
        lastRecoveryReason = std::string(reason);
    }

    void invalidateRecoveryLocked()
    {
        ++recoveryToken;
        activeRecoveryToken = 0;
        recoveryTargetToken = 0;
        recoveryTargetCursor = 0;
        recoveryState = VideoRecoveryState::Stable;
        recoveryRequestSent = false;
        pendingVideoKeyFrameRequest.reset();
        recoveryDecoderResetAttempted = false;
        recoveryResyncCounted = false;
        lastRecoveryReason.clear();
    }

    void queueKeyFrameRequestLocked(std::string_view reason, std::uint32_t streamId)
    {
        if (recoveryRequestSent || streamId == 0 || !videoKeyFrameRequestHandler) {
            return;
        }
        recoveryRequestSent = true;
        ++stats.recoveryRequests;
        pendingVideoKeyFrameRequest = VideoKeyFrameRequest{
            streamId,
            recoveryId,
            std::string(reason)};
    }

    void dispatchPendingKeyFrameRequest()
    {
        std::optional<VideoKeyFrameRequest> request;
        std::function<void(const VideoKeyFrameRequest&)> handler;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (pendingVideoKeyFrameRequest.has_value() && videoKeyFrameRequestHandler) {
                request = std::move(pendingVideoKeyFrameRequest);
                pendingVideoKeyFrameRequest.reset();
                handler = videoKeyFrameRequestHandler;
            }
        }
        if (request.has_value() && handler) {
            handler(*request);
        }
    }

    void beginHardRecoveryLocked(std::string_view reason,
                                 std::uint32_t streamId,
                                 bool currentIsKeyframe,
                                 bool preserveIncident = false)
    {
        const bool continuingRecovery =
            (recoveryState == VideoRecoveryState::AwaitingIdrHard &&
             activeRecoveryToken != 0) ||
            (preserveIncident && activeRecoveryToken != 0);
        if (!continuingRecovery) {
            startRecoveryIncidentLocked(VideoRecoveryState::AwaitingIdrHard, reason);
        } else {
            recoveryState = VideoRecoveryState::AwaitingIdrHard;
            lastRecoveryReason = std::string(reason);
        }
        recoveryState = VideoRecoveryState::AwaitingIdrHard;
        waitingForVideoKeyframe = true;
        // Once a recovery flush/rebuild has been attempted, a failed AU must
        // not start an unbounded flush/recreate loop.  Continue waiting for a
        // clean IDR and feed it through the existing decoder instance.
        decoderResetPending = !recoveryDecoderResetAttempted;
        // Do not throw away a usable random-access point that has already
        // crossed the MediaCore boundary.  Clearing the whole FIFO here used
        // to discard the only IDR in a burst, forcing another key-frame RPC
        // and producing a freeze/green frame loop.  Retain the newest safe IDR
        // and its following GOP; discard only the obsolete prefix.  If no safe
        // IDR is present, the queue is cleared as before because no P frame can
        // be submitted safely after a hard decoder fault.
        const auto trimmed = trimToLatestSafeIdrLocked();
        if (!trimmed.found) {
            stats.videoQueueDropped += queue.size();
            queue.clear();
            queuedVideoBytes = 0;
        } else if (trimmed.droppedFrames != 0) {
            logLine("MediaCore hard recovery retained latest safe IDR droppedPrefix=" +
                std::to_string(trimmed.droppedFrames));
        }
        // Preserve an oversized multi-chunk AU's drain marker.  The remainder
        // must stay ignored until its EOF/cursor change even though the
        // decoder queue itself is entering hard recovery.
        videoAssembler.resetPending();
        if (!currentIsKeyframe && !trimmed.found) {
            queueKeyFrameRequestLocked(reason, streamId);
        }
    }

    void beginQueueOverflowRecoveryLocked(std::uint32_t streamId)
    {
        // A queue cap is a local back-pressure event, not proof that the
        // transport lost the current generation.  The old implementation
        // routed this through beginHardRecoveryLocked(), which cleared the
        // entire queue (including an IDR that had already arrived) and made
        // the renderer wait for another keyframe RPC.  With bursty HID
        // delivery that produced the observed periodic freeze.
        if (!waitingForVideoKeyframe) {
            startRecoveryIncidentLocked(VideoRecoveryState::AwaitingIdrHard,
                                        "queue-overflow");
            waitingForVideoKeyframe = true;
            decoderResetPending = !recoveryDecoderResetAttempted;
        } else if (activeRecoveryToken == 0) {
            // Defensive repair for a state restored by an older caller: a
            // waiting state always owns an incident token.
            startRecoveryIncidentLocked(VideoRecoveryState::AwaitingIdrHard,
                                        "queue-overflow");
            waitingForVideoKeyframe = true;
            decoderResetPending = true;
        }

        // Keep an already queued IDR and let the worker discard only the
        // prefix before it.  Ask the sender for an IDR only when the queue has
        // no usable random-access point to switch to.
        const bool hasQueuedSafeIdr = !queue.empty() &&
            (isSafeIdrLocked(queue.front()) || hasLaterSafeIdrLocked());
        if (!hasQueuedSafeIdr) {
            queueKeyFrameRequestLocked("queue-overflow", streamId);
        }
    }

    bool acceptVideoSequenceLocked(const nearcast::media::EncodedMediaChunk& stream)
    {
        const auto& key = stream.key;
        const bool hadPreviousGeneration = sequenceStreamKey.has_value();
        const bool streamChanged = !sequenceStreamKey.has_value() ||
            sequenceStreamKey->sessionId != key.sessionId ||
            sequenceStreamKey->streamId != key.streamId ||
            sequenceStreamKey->generation != key.generation;
        if (streamChanged) {
            // A new physical generation is a fresh sequence domain.  Do not
            // let an old pending AU or recovery state leak into it.
            if (sequenceStreamKey.has_value()) {
                queue.clear();
                queuedVideoBytes = 0;
                videoAssembler.reset();
                waitingForVideoKeyframe = false;
                clockMapped = false;
                clockAnchorBufferMs = 0;
                decoderResetPending = true;
                invalidateRecoveryLocked();
                recoveryPolicy.reset();
                clearCachedVideoConfigLocked();
                resetVideoTimestampMappingLocked();
                auAssemblySamples.clear();
                queueLatencySamples.clear();
                decodeSamples.clear();
                presentIntervalSamples.clear();
            }
            sequenceStreamKey = key;
            lastVideoSequence = stream.seqId;
            hasLastVideoSequence = true;
            if (streamChanged && hadPreviousGeneration) {
                // The sequence gate runs before AU assembly, so a key-frame
                // flag alone cannot establish a safe IDR.  Let the assembled
                // complete AU clear the request only after SPS/PPS and a real
                // type-5 NAL have been verified.
                beginHardRecoveryLocked(
                    "video-generation-change", stream.key.streamId, false);
            }
            if (nearcast::media::hasFlag(
                    stream.flags, nearcast::media::EncodedMediaChunkFlag::Discontinuity)) {
                ++stats.explicitDiscontinuities;
                beginHardRecoveryLocked("explicit-discontinuity", stream.key.streamId, false);
            }
            return true;
        }

        const std::uint32_t delta = stream.seqId - lastVideoSequence;
        if (nearcast::media::hasFlag(
                stream.flags, nearcast::media::EncodedMediaChunkFlag::Discontinuity)) {
            ++stats.explicitDiscontinuities;
            lastVideoSequence = stream.seqId;
            beginHardRecoveryLocked("explicit-discontinuity", stream.key.streamId, false);
            return true;
        }
        if (delta == 0 || delta >= 0x80000000U) {
            ++stats.videoSequenceDrops;
            return false;
        }
        if (delta > 1) {
            ++stats.videoSequenceGaps;
            lastVideoSequence = stream.seqId;
            beginHardRecoveryLocked("video-sequence-gap", stream.key.streamId, false);
            return true;
        }
        lastVideoSequence = stream.seqId;
        return true;
    }

    struct QueuedFrame {
        nearcast::media::EncodedMediaChunk stream;
        std::size_t bytes = 0;
        bool keyframe = false;
        bool safeIdr = false;
        std::chrono::steady_clock::time_point enqueuedAt{};
        std::optional<std::chrono::steady_clock::time_point> targetPresentationTime;
    };

    struct RecoveryAttempt {
        std::uint64_t token = 0;
        std::uint64_t incidentId = 0;
        nearcast::media::EncodedStreamKey streamKey;
        bool decoderRecoveryRequested = false;
    };

    bool frameBelongsToCurrentGenerationLocked(const QueuedFrame& frame) const
    {
        return sequenceStreamKey.has_value() &&
            SameStreamKey(*sequenceStreamKey, frame.stream.key);
    }

    bool isSafeIdrLocked(const QueuedFrame& frame) const
    {
        // safeIdr is established only after a complete AU has been inspected
        // for a codec-specific safe random-access NAL and this generation has
        // supplied all required parameter sets. Re-check the key here because callbacks can race a generation
        // replacement after the frame was queued.
        return frame.safeIdr && frameBelongsToCurrentGenerationLocked(frame);
    }

    bool recoveryAttemptIsCurrentLocked(const RecoveryAttempt& attempt) const
    {
        return attempt.token != 0 &&
            activeRecoveryToken == attempt.token &&
            recoveryId == attempt.incidentId &&
            recoveryState == VideoRecoveryState::Switching &&
            sequenceStreamKey.has_value() &&
            SameStreamKey(*sequenceStreamKey, attempt.streamKey) &&
            !workerStop;
    }

    void dropOldFramesIfNeededLocked()
    {
        const auto maxFrames = static_cast<std::size_t>(effectiveMaxVideoFramesLocked());
        const auto maxBytes = static_cast<std::uint64_t>(options.maxVideoBytes);
        const bool backendOwnsClock = renderer.schedulingMode() ==
            nearcast::media::SchedulingMode::BackendClock;
        if (backendOwnsClock && !queue.empty() &&
            ((maxFrames > 0 && queue.size() > maxFrames) ||
             (maxBytes > 0 && queuedVideoBytes > maxBytes))) {
            // Never discard an arbitrary P-frame in the clocked Gst path:
            // doing so breaks the decoder reference chain.  Wait for and
            // switch to the newest complete, configured safe AU instead. The
            // command-side single-flight bound keeps this wait finite, while
            // this fence preserves a valid codec-specific decode sequence.
            if (hasLaterSafeIdrLocked()) {
                switchToLatestKeyframeLocked(
                    "backend-clock-queue-overflow",
                    frontLateMsLocked(std::chrono::steady_clock::now()),
                    queueSpanMsLocked());
            }
            return;
        }
        while (!queue.empty() &&
               ((maxFrames > 0 && queue.size() > maxFrames) ||
                (maxBytes > 0 && queuedVideoBytes > maxBytes))) {
            if (!dropFrontDroppableVideoFrameLocked(false, "queue-overflow")) {
                // If the queue starts at an IDR, the FIFO guard cannot remove
                // its front without breaking the reference chain.  Switch to
                // the newest queued IDR instead; this drops complete GOP
                // prefixes and keeps the decoder on a valid random-access
                // boundary while bounding live latency.
                const auto frontLate = frontLateMsLocked(
                    std::chrono::steady_clock::now());
                if (hasLaterSafeIdrLocked() && switchToLatestKeyframeLocked(
                        "queue-overflow", frontLate, queueSpanMsLocked())) {
                    continue;
                }
                break;
            }
        }
    }

    bool dropFrontDroppableVideoFrameLocked(bool late,
                                            std::string_view reason,
                                            std::uint64_t lateByMs = 0)
    {
        // A transport KeyFrame bit is advisory.  Only a complete, configured
        // verified safe AU is a reference boundary that must be retained; an
        // incorrectly flagged P frame may still be discarded while catching
        // up.
        if (queue.empty() || isSafeIdrLocked(queue.front())) {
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
        const auto droppedSafeIdr = isSafeIdrLocked(*it);
        const auto droppedStreamId = it->stream.key.streamId;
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
        if (!droppedSafeIdr) {
            if (reason == "queue-overflow") {
                beginQueueOverflowRecoveryLocked(droppedStreamId);
            } else if (!late && reason != "waiting-for-keyframe") {
                markVideoDiscontinuityLocked(reason, droppedStreamId);
            }
            // When late is true, the QoS drop is a scheduling outcome, not
            // evidence that the decoder or D3D11 device failed. Keep it in
            // the drop statistics above and let ordinary safe-IDR catch-up
            // bound later backlog without a hard-recovery storm.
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
            if (isSafeIdrLocked(*it)) {
                ++it;
                continue;
            }
            queuedVideoBytes -= it->bytes;
            it = queue.erase(it);
            ++dropped;
        }
        stats.videoQueueDropped += dropped;
        if (dropped != 0 && reason != "waiting-for-keyframe") {
            const auto streamId = queue.empty() ? 0U : queue.front().stream.key.streamId;
            markVideoDiscontinuityLocked(reason, streamId);
        }
        return dropped;
    }

    void markVideoDiscontinuityLocked(std::string_view reason,
                                      std::uint32_t streamId)
    {
        if (waitingForVideoKeyframe && recoveryState == VideoRecoveryState::AwaitingIdrHard) {
            return;
        }
        beginHardRecoveryLocked(reason, streamId, false);
        logLine("MediaCore video discontinuity reason=" + std::string(reason) +
            "; waiting for next keyframe");
    }

    void rebaseLateKeyframeLocked(std::uint64_t lateByMs)
    {
        baseCursor = SourceTimestampUs(queue.front().stream);
        baseTime = std::chrono::steady_clock::now();
        clockMapped = true;
        clockAnchorBufferMs = 0;
        ++stats.lateKeyframeRebases;
        stats.lastLateKeyframeRebaseMs = lateByMs;
        stats.maxLateKeyframeRebaseMs = std::max<std::uint64_t>(stats.maxLateKeyframeRebaseMs, lateByMs);
        logLine("MediaCore video late frame clock rebase lateByMs=" + std::to_string(lateByMs) +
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
        baseCursor = SourceTimestampUs(queue.front().stream);
        baseTime = std::chrono::steady_clock::now();
        clockMapped = true;
        clockAnchorBufferMs = 0;
        logLine("MediaCore video clock rebased reason=" + std::string(reason) +
            " cursor=" + std::to_string(baseCursor) +
            " queueFrames=" + std::to_string(queue.size()));
    }

    void enqueueVideoFrameLocked(AssembledVideoFrame frame)
    {
        const auto frameStreamId = frame.stream.key.streamId;
        const bool h265 = activeVideoCodec == "h265" || activeVideoCodec == "hevc";
        bool containsIdrNal = frame.unit.safeRecoveryPoint;
        // Some senders put SPS/PPS in a separate configuration AU while
        // others carry them in front of an IDR. Cache only the parameter-set
        // NALs, never the whole AU: retaining a previous VCL picture here
        // would replay an old reference frame during hard recovery.
        updateCachedVideoConfigLocked(frame.stream.data);
        if (h265) {
            frame.unit = InspectH265AccessUnit(frame.stream.data, cachedH265Pps);
            const bool unsupportedReorder = frame.unit.hasVcl &&
                (!frame.unit.sliceTypeKnown || frame.unit.hasBFrame);
            if (frame.unit.malformed || unsupportedReorder) {
                ++unsupportedVideoContractDrops;
                ++stats.videoQueueDropped;
                if (ShouldLogFrameCount(unsupportedVideoContractDrops)) {
                    logLine(std::string("MediaCore H265 AU rejected reason=") +
                        (frame.unit.malformed ? "malformed" :
                         frame.unit.hasBFrame ? "b-frame-unsupported" :
                         "slice-contract-unknown") +
                        " nal=" + frame.unit.nalSummary +
                        " drops=" + std::to_string(unsupportedVideoContractDrops));
                }
                return;
            }
            containsIdrNal = frame.unit.safeRecoveryPoint;
        }

        const bool completeAccessUnit = nearcast::media::hasFlag(
            frame.stream.flags, nearcast::media::EncodedMediaChunkFlag::EndOfFrame);
        bool containsVclNal = false;
        std::size_t nalOffset = 0;
        while (const auto start = media_core_h264::findStartCode(
                   frame.stream.data, nalOffset)) {
            const auto payloadOffset = start->first + start->second;
            const auto nalType = payloadOffset < frame.stream.data.size()
                ? static_cast<unsigned>((frame.stream.data[payloadOffset] >> (h265 ? 1U : 0U)) &
                    (h265 ? 0x3FU : 0x1FU)) : 0U;
            if (payloadOffset < frame.stream.data.size() &&
                ((h265 && nalType <= 31U) || (!h265 && nalType >= 1U && nalType <= 5U))) {
                containsVclNal = true;
                break;
            }
            nalOffset = payloadOffset;
        }
        const bool sameGeneration = sequenceStreamKey.has_value() &&
            SameStreamKey(*sequenceStreamKey, frame.stream.key);
        const bool hasGenerationConfig = h265
            ? !cachedVideoVps.empty() && !cachedVideoSps.empty() && !cachedVideoPps.empty()
            : !cachedVideoSps.empty() && !cachedVideoPps.empty();
        const bool initiallySafeIdr = completeAccessUnit && containsIdrNal &&
            sameGeneration && hasGenerationConfig;
        const auto timestampJumpUs = noteCompleteVideoTimestampLocked(
            frame,
            completeAccessUnit,
            containsVclNal);
        if (timestampJumpUs.has_value()) {
            ++stats.videoTimestampDiscontinuities;
            beginHardRecoveryLocked(
                "video-timestamp-jump",
                frameStreamId,
                initiallySafeIdr,
                preserveCurrentRecoveryForHardFaultLocked());
            logLine(
                "MediaCore video source timestamp jump deltaUs=" +
                std::to_string(*timestampJumpUs) +
                "; deferring discontinuity to safe IDR");
        }

        // A hard discontinuity invalidates the decoder's reference chain.  A
        // number of transmitters send SPS/PPS only once per physical session,
        // then emit bare IDR access units after a loss.  Reuse the most recent
        // same-generation configuration in front of that IDR so an in-place
        // MFT flush can recover without rebuilding the device/session.  Do
        // this only for a random-access AU that does not already carry SPS;
        // ordinary GOP delivery remains byte-for-byte untouched.
        if (recoveryState == VideoRecoveryState::AwaitingIdrHard &&
            containsIdrNal &&
            prependMissingCachedVideoConfigLocked(frame.stream) != 0) {
            frame.unit = h265
                ? InspectH265AccessUnit(frame.stream.data, cachedH265Pps)
                : InspectVideoAccessUnit(frame.stream.data, activeVideoCodec);
            containsIdrNal = frame.unit.safeRecoveryPoint;
        }
        const bool safeIdr = completeAccessUnit && containsIdrNal &&
            sameGeneration && hasGenerationConfig;
        // The NAL inspection is authoritative for the backend-facing AU
        // contract.  Some senders omit the advisory transport KeyFrame bit;
        // propagate the verified type-5 result so GStreamer can set
        // DELTA_UNIT consistently (and MF receives the same explicit random
        // access metadata).
        if (safeIdr) {
            frame.stream.flags |= nearcast::media::EncodedMediaChunkFlag::KeyFrame;
        }
        if (recoveryState == VideoRecoveryState::AwaitingIdrHard && !safeIdr) {
            // A hard discontinuity invalidates all non-IDR reference frames. Keep
            // waiting for a complete, configured random-access AU instead of
            // trusting a producer flag or feeding a broken GOP.
            ++stats.videoQueueDropped;
            return;
        }
        if ((recoveryState == VideoRecoveryState::AwaitingIdrHard ||
             recoveryState == VideoRecoveryState::AwaitingIdrSoft) &&
            safeIdr) {
            // The needed random-access point is already local.  Suppress an
            // unsent request while retaining recoveryRequestSent as the
            // per-incident deduplication latch in case dispatch already won
            // the race.
            pendingVideoKeyFrameRequest.reset();
        }
        if (waitingForVideoKeyframe && safeIdr && !queue.empty()) {
            const auto dropped = dropQueuedNonKeyframesLocked("waiting-for-keyframe");
            logLine("MediaCore video resync keyframe arrived; dropped queued non-keyframes=" +
                std::to_string(dropped));
        }

        if (!clockMapped) {
            clockMapped = true;
            baseCursor = SourceTimestampUs(frame.stream);
            baseTime = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(options.initialBufferMs);
            clockAnchorBufferMs = options.initialBufferMs;
            logLine("MediaCore clock mapped first cursor=" + std::to_string(baseCursor) +
                " initialBufferMs=" + std::to_string(options.initialBufferMs));
        }

        ++assembledVideoFrames;
        if (traceMediaFrames && ShouldLogFrameCount(assembledVideoFrames)) {
            std::ostringstream out;
            out << "MediaCore video access unit codec=" << activeVideoCodec
                << " index=" << assembledVideoFrames
                << " streamId=0x" << std::hex << std::uppercase
                << frame.stream.key.streamId
                 << std::dec
                 << " cursor=" << frame.stream.cursor
                 << " mediaTsUs=" << SourceTimestampUs(frame.stream)
                 << " chunks=" << frame.chunks
                << " seq=" << frame.firstSeq << ".." << frame.lastSeq
                << " bytes=" << frame.stream.data.size()
                << " nalCount=" << frame.unit.nalCount
                << " keyframe=" << (frame.unit.safeRecoveryPoint ? "true" : "false")
                << " safeIdr=" << (safeIdr ? "true" : "false")
                << " nals=" << frame.unit.nalSummary;
            logLine(out.str());
        }

        QueuedFrame queued;
        queued.stream = std::move(frame.stream);
        queued.bytes = queued.stream.data.size();
        queued.keyframe = frame.unit.safeRecoveryPoint;
        queued.safeIdr = safeIdr;
        queued.enqueuedAt = std::chrono::steady_clock::now();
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
                    logLine("MediaCore video keyframe intervalMs=" + std::to_string(intervalMs) +
                        " bytes=" + std::to_string(queued.bytes) +
                        " keyframes=" + std::to_string(stats.videoKeyframes));
                }
            } else if (queued.bytes >= kLargeKeyframeBytes) {
                logLine("MediaCore video first large keyframe bytes=" + std::to_string(queued.bytes));
            }
            lastKeyframeTime = now;
            hasLastKeyframeTime = true;
        }
        queue.push_back(std::move(queued));
        queuedVideoBytes += queue.back().bytes;
        stats.maxVideoQueueFrames = std::max<std::uint64_t>(stats.maxVideoQueueFrames, queue.size());
        stats.maxVideoQueueBytes = std::max<std::uint64_t>(stats.maxVideoQueueBytes, queuedVideoBytes);

        // Enforce the real 500ms media-time budget at ingress as well as in
        // the video worker.  A synchronous decoder/Present stall must not let
        // callbacks accumulate seconds of encoded video before the worker can
        // run its next recovery decision.
        const auto recoveryNow = std::chrono::steady_clock::now();
        const auto ingressFrontLateMs = frontLateMsLocked(recoveryNow);
        const auto ingressQueueSpanMs = queueSpanMsLocked();
        const auto ingressRecovery = updateQueueRecoveryLocked(
            ingressFrontLateMs,
            ingressQueueSpanMs,
            false,
            "queue-latency-budget",
            recoveryNow);
        if (ingressRecovery == QueueRecoveryResult::QueueCleared) {
            return;
        }

        dropOldFramesIfNeededLocked();
        // A keyframe at the front of the queue is intentionally not evicted
        // by the ordinary FIFO guard because it anchors the reference chain.
        // If that leaves us above the byte hard limit, enter the hard IDR
        // recovery state instead of allowing unbounded memory growth.
        if (options.maxVideoBytes > 0 && queuedVideoBytes > options.maxVideoBytes) {
            const auto now = std::chrono::steady_clock::now();
            if (hasLaterSafeIdrLocked()) {
                switchToLatestKeyframeLocked(
                    "video-memory-hard-limit",
                    frontLateMsLocked(now),
                    queueSpanMsLocked());
            }
            if (queuedVideoBytes > options.maxVideoBytes) {
                const auto streamId = queue.empty()
                    ? frameStreamId
                    : queue.front().stream.key.streamId;
                // A latency-budget switch may already have created the
                // incident.  Escalating that same target to the memory hard
                // limit must retain its token and per-incident latches.
                beginHardRecoveryLocked(
                    "video-memory-hard-limit",
                    streamId,
                    false,
                    preserveCurrentRecoveryForHardFaultLocked());
                return;
            }
        }
        // Keep AwaitingIdrHard until the worker actually consumes the IDR.
        // Enqueue-time transition used to let later non-IDR drops start a
        // second recovery before the first random-access point was decoded.
    }

    void logAssemblerOrphansLocked()
    {
        const auto orphanChunks = videoAssembler.orphanChunks();
        if (orphanChunks < lastLoggedOrphanChunks) {
            lastLoggedOrphanChunks = orphanChunks;
            return;
        }
        if (orphanChunks == lastLoggedOrphanChunks) {
            return;
        }
        const auto delta = orphanChunks - lastLoggedOrphanChunks;
        if (orphanChunks <= 10 || delta >= 50) {
            logLine("MediaCore video dropped orphan continuation chunks=" +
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

    VideoTiming videoTimingLocked(
        std::uint64_t sourceTimestampUs,
        std::chrono::steady_clock::time_point now) const
    {
        VideoTiming timing;
        timing.target = targetTimeLocked(sourceTimestampUs);
        if (options.avSyncMode != MediaCoreAvSyncMode::AudioMaster) {
            return timing;
        }

        const auto playback = audioPlaybackClock;
        if (!playback.valid || !audioTimeline.active) {
            timing.fallback = true;
            return timing;
        }

        const auto audioMediaUs = audioPlaybackMediaUsLocked(playback);
        timing.mediaDeltaUs = CursorDeltaUs(sourceTimestampUs, audioMediaUs);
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
        const auto deltaUs = CursorDeltaUs(
            SourceTimestampUs(queue.back().stream), SourceTimestampUs(queue.front().stream));
        if (deltaUs <= 0) {
            return 0;
        }
        return static_cast<std::uint64_t>(deltaUs) / 1000ULL;
    }

    std::uint64_t frontQueueAgeMsLocked(
        std::chrono::steady_clock::time_point now) const
    {
        if (queue.empty() || now <= queue.front().enqueuedAt) {
            return 0;
        }
        return DurationMs(now - queue.front().enqueuedAt);
    }

    std::uint64_t frontLateMsLocked(std::chrono::steady_clock::time_point now) const
    {
        if (queue.empty() || !clockMapped) {
            return 0;
        }
        const auto timing = videoTimingLocked(SourceTimestampUs(queue.front().stream), now);
        const auto target = timing.target;
        if (now <= target) {
            return 0;
        }
        return DurationMs(now - target);
    }

    std::uint32_t effectiveMaxVideoFramesLocked() const
    {
        // Queue time is enforced from real cursor span/front lateness.  Do
        // not translate the 500ms budget through a guessed FPS: bursty HID
        // delivery can then hit a synthetic frame cap even while its media
        // span is still healthy and start an unnecessary IDR recovery.  The
        // explicit frame option (plus maxVideoBytes) remains a memory guard.
        // The automatic value is deliberately large and independent of FPS;
        // maxVideoBytes normally trips first for real H.264 data.
        // BackendClock pipelines already own presentation scheduling.  Their
        // encoded ingress must remain short enough that a temporarily slow
        // Gst video feeder cannot turn into seconds of stale video. The
        // normal MF path keeps the generous memory guard below; Gst catches
        // up only at a safe IDR, so this is a bound on queued AUs rather than
        // an arbitrary P-frame drop policy.
        constexpr std::uint32_t kBackendClockFrameCap = 32;
        constexpr std::uint32_t kDefaultMemoryFrameCap = 4096;
        if (options.maxVideoFrames == 0 &&
            renderer.schedulingMode() == nearcast::media::SchedulingMode::BackendClock) {
            return kBackendClockFrameCap;
        }
        return options.maxVideoFrames == 0
            ? kDefaultMemoryFrameCap
            : options.maxVideoFrames;
    }

    bool hasLaterSafeIdrLocked() const
    {
        if (queue.size() < 2) {
            return false;
        }
        return std::any_of(queue.begin() + 1, queue.end(), [this](const QueuedFrame& frame) {
            return isSafeIdrLocked(frame);
        });
    }

    struct KeyframeTrimResult {
        bool found = false;
        std::size_t droppedFrames = 0;
        std::uint64_t droppedBytes = 0;
    };

    KeyframeTrimResult trimToLatestSafeIdrLocked()
    {
        KeyframeTrimResult result;
        if (queue.empty()) {
            return result;
        }
        auto latestKeyframe = queue.end();
        for (auto it = queue.begin(); it != queue.end(); ++it) {
            if (isSafeIdrLocked(*it)) {
                latestKeyframe = it;
            }
        }
        if (latestKeyframe == queue.end()) {
            return result;
        }
        result.found = true;
        result.droppedFrames = static_cast<std::size_t>(
            std::distance(queue.begin(), latestKeyframe));
        prependCachedVideoConfigLocked(*latestKeyframe);
        for (std::size_t index = 0; index < result.droppedFrames; ++index) {
            result.droppedBytes += queue[index].bytes;
        }
        if (result.droppedFrames != 0) {
            queuedVideoBytes -= result.droppedBytes;
            queue.erase(
                queue.begin(),
                queue.begin() +
                    static_cast<std::ptrdiff_t>(result.droppedFrames));
            stats.videoQueueDropped += result.droppedFrames;
            // A newly selected cursor needs a fresh recovery-buffer mapping,
            // but it remains part of the same incident.
            recoveryTargetToken = 0;
            recoveryTargetCursor = 0;
        }
        return result;
    }

    void updateQueueTimingStatsLocked(MediaCoreStats& snapshot, std::chrono::steady_clock::time_point now) const
    {
        snapshot.queueSpanMs = queueSpanMsLocked();
        snapshot.frontQueueAgeMs = frontQueueAgeMsLocked(now);
        snapshot.frontLateMs = frontLateMsLocked(now);
        snapshot.queueLatencyMs = std::max(snapshot.queueSpanMs, snapshot.frontLateMs);
    }

    void prependCachedVideoConfigLocked(QueuedFrame& frame)
    {
        if (!frame.keyframe) {
            return;
        }
        const auto addedBytes = prependMissingCachedVideoConfigLocked(frame.stream);
        if (addedBytes == 0) {
            return;
        }
        frame.bytes = frame.stream.data.size();
        queuedVideoBytes += addedBytes;
        stats.maxVideoQueueBytes =
            std::max<std::uint64_t>(stats.maxVideoQueueBytes, queuedVideoBytes);
    }

    bool switchToLatestKeyframeLocked(std::string_view reason,
                                      std::uint64_t frontLateMs,
                                      std::uint64_t queueSpanMs)
    {
        const auto trimmed = trimToLatestSafeIdrLocked();
        if (!trimmed.found || queue.empty()) {
            return false;
        }
        if (activeRecoveryToken == 0 ||
            recoveryState == VideoRecoveryState::Stable ||
            recoveryState == VideoRecoveryState::Cooldown) {
            startRecoveryIncidentLocked(VideoRecoveryState::AwaitingIdrSoft, reason);
        } else if (recoveryState != VideoRecoveryState::AwaitingIdrHard) {
            recoveryState = VideoRecoveryState::AwaitingIdrSoft;
            lastRecoveryReason = std::string(reason);
        }
        ++stats.catchUps;
        stats.lastCatchUpDroppedFrames = trimmed.droppedFrames;
        stats.lastCatchUpDroppedBytes = trimmed.droppedBytes;
        stats.lastCatchUpLateMs = frontLateMs;
        stats.lastCatchUpQueueSpanMs = queueSpanMs;
        // The worker changes AwaitingIdr{Soft,Hard} to Switching only when it
        // actually removes this IDR from the encoded queue.  This keeps a
        // queued-but-not-yet-consumed IDR from being reported as recovered and
        // prevents a second request/flush while the worker is still catching
        // up.
        waitingForVideoKeyframe = true;
        pendingVideoKeyFrameRequest.reset();
        baseCursor = SourceTimestampUs(queue.front().stream);
        baseTime = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(options.catchUpRecoveryBufferMs);
        clockAnchorBufferMs = options.catchUpRecoveryBufferMs;
        recoveryTargetToken = activeRecoveryToken;
        recoveryTargetCursor = queue.front().stream.cursor;
        clockMapped = true;
        decoderResetPending = !recoveryDecoderResetAttempted;
        logLine("MediaCore IDR recovery reason=" + std::string(reason) +
            " droppedFrames=" + std::to_string(trimmed.droppedFrames) +
            " frontLateMs=" + std::to_string(frontLateMs) +
            " queueSpanMs=" + std::to_string(queueSpanMs));
        return true;
    }

    QueueRecoveryResult updateQueueRecoveryLocked(
        std::uint64_t frontLateMs,
        std::uint64_t queueSpanMs,
        bool externalRequest,
        std::string_view externalReason,
        std::chrono::steady_clock::time_point now)
    {
        if (recoveryState == VideoRecoveryState::Cooldown) {
            if (!recoveryPolicy.coolingDown(now)) {
                recoveryState = VideoRecoveryState::Stable;
                activeRecoveryToken = 0;
                recoveryRequestSent = false;
                recoveryDecoderResetAttempted = false;
                recoveryResyncCounted = false;
                lastRecoveryReason.clear();
            }
            return QueueRecoveryResult::None;
        }
        if (options.flowMode == MediaCoreFlowMode::Off) {
            return QueueRecoveryResult::None;
        }
        // A clocked backend (currently the opt-in GStreamer pipeline) owns
        // presentation scheduling and has its own bounded encoded/appsrc and
        // decoded-surface queues.  MediaCore's CallerWaits latency heuristic
        // compares the source timestamp with a host wall-clock target; during
        // hardware-decoder startup that target can temporarily lead the
        // backend clock even though the pipeline is healthy.  Treating that
        // transient as a decoder incident causes the exact recovery storm we
        // are trying to avoid: an IDR is selected repeatedly, its PTS is
        // re-ordered, and appsrc remains backpressured.  Leave ordinary queue
        // ageing to the BackendClock implementation.  Explicit catch-up
        // requests still pass through this function, as do hard faults and
        // generation fences handled by their dedicated paths below.
        const bool backendOwnsClock = renderer.schedulingMode() ==
            nearcast::media::SchedulingMode::BackendClock;
        if (backendOwnsClock && !externalRequest) {
            // BackendClock owns the wall-clock wait, but it still needs a
            // bounded encoded queue. If the Gst video feeder falls behind,
            // trim only at the newest safe IDR; never escalate ordinary
            // backpressure to a decoder hard-recovery storm.
            const auto latencyBudget = std::max<std::uint64_t>(
                1, options.maxQueueLatencyMs);
            if ((recoveryState == VideoRecoveryState::Stable ||
                 recoveryState == VideoRecoveryState::Cooldown) &&
                (frontLateMs > latencyBudget || queueSpanMs > latencyBudget) &&
                hasLaterSafeIdrLocked()) {
                return switchToLatestKeyframeLocked(
                    "backend-clock-latency", frontLateMs, queueSpanMs)
                    ? QueueRecoveryResult::SwitchedToIdr
                    : QueueRecoveryResult::None;
            }
            return QueueRecoveryResult::None;
        }
        if (recoveryState != VideoRecoveryState::Stable) {
            return QueueRecoveryResult::None;
        }

        nearcast::media::MediaCoreRecoveryObservation observation;
        observation.enabled = true;
        observation.externalRequest = externalRequest;
        observation.hasLaterIdr = hasLaterSafeIdrLocked();
        observation.latencyBudgetMs = options.maxQueueLatencyMs;
        observation.highWaterHoldMs = RecoveryHighWaterHoldMs(options.flowMode);
        observation.frontLateMs = frontLateMs;
        observation.queueSpanMs = queueSpanMs;
        const auto action = recoveryPolicy.observe(observation, now);
        if (action == nearcast::media::MediaCoreRecoveryAction::None) {
            return QueueRecoveryResult::None;
        }

        const std::string reason = externalRequest
            ? std::string(externalReason)
            : std::string("queue-latency-budget");
        if (action == nearcast::media::MediaCoreRecoveryAction::SwitchToLatestIdr) {
            return switchToLatestKeyframeLocked(reason, frontLateMs, queueSpanMs)
                ? QueueRecoveryResult::SwitchedToIdr
                : QueueRecoveryResult::None;
        }

        // An explicit catch-up can arrive just after the worker has drained
        // the encoded FIFO.  The old path only looked at queue.front(), so it
        // consumed the request without creating an incident or asking the
        // sender for an IDR.  The sequence key remains valid until a stream
        // flush/generation change, and is the safe fallback stream identity
        // while the queue is empty.  If there is no established stream yet,
        // there is nothing actionable to recover; leave the worker in its
        // normal empty-queue wait rather than manufacturing an unaddressable
        // recovery incident.
        std::uint32_t streamId = 0;
        if (!queue.empty()) {
            streamId = queue.front().stream.key.streamId;
        } else if (sequenceStreamKey.has_value()) {
            streamId = sequenceStreamKey->streamId;
        }
        if (streamId == 0) {
            return QueueRecoveryResult::None;
        }

        beginHardRecoveryLocked(reason, streamId, false);
        stats.lastCatchUpLateMs = frontLateMs;
        stats.lastCatchUpQueueSpanMs = queueSpanMs;
        logLine("MediaCore queue budget awaiting IDR reason=" + reason +
            " frontLateMs=" + std::to_string(frontLateMs) +
            " queueSpanMs=" + std::to_string(queueSpanMs) +
            " streamId=" + std::to_string(streamId));
        // beginHardRecoveryLocked() clears queue. Tell the worker to restart
        // its selection loop before it can touch queue.front().
        return QueueRecoveryResult::QueueCleared;
    }

    void audioWorker()
    {
#ifdef _WIN32
        AudioWorkerComApartment apartment;
        if (!apartment.ready()) {
            logLine("MediaCore audio worker COM initialization failed");
            return;
        }
#endif
        for (;;) {
            const bool backendOwnsClock =
                effectiveSchedulingMode() == nearcast::media::SchedulingMode::BackendClock;
            AudioIngressItem item;
            std::uint64_t audioBoundarySerial = 0;
            bool suppressImplicitTimelineReset = false;
            bool audioCatchupResumePacket = false;
            {
                std::unique_lock<std::mutex> lock(mutex);
                audioCv.wait(lock, [this]() {
                    return workerStop || !audioIngress.empty();
                });
                if (workerStop) {
                    return;
                }
                // A Gst branch can detect phase debt after its feeder FIFO
                // has drained. In that case MediaCore must trim its own
                // ingress before popping the next AU; otherwise a stale AU
                // can be reintroduced immediately after the branch flush and
                // produce the audible accelerated/garbled tail we are trying
                // to avoid. The branch request is distinct from ordinary
                // SourceSilenceResume rephase, so short source pauses do not
                // cause an ingress flush.
                if (backendOwnsClock &&
                    renderer.audioCatchUpRequested() &&
                    !audioLatencyCatchupActive &&
                    audioIngressFrames != 0) {
                    const auto trimmed = trimAudioIngressToSpanLocked(
                        kAudioCatchUpTargetMs);
                    ++stats.audioCatchupCount;
                    stats.audioIngressDrops += trimmed.first;
                    stats.audioIngressDroppedBytes += trimmed.second;
                    stats.audioCatchupDroppedAu += trimmed.first;
                    audioIngressDropEpisodeActive = true;
                    audioLatencyCatchupActive = true;
                    audioLatencyCatchupRecoverySubmitted = false;
                    audioLatencyCatchupRecoverySubmittedAt = {};
                    audioIngressDiscontinuityPending = true;
                    if (trimmed.first != 0) {
                        logLine(
                            "MediaCore Gst phase-debt ingress trim droppedAu=" +
                            std::to_string(trimmed.first) +
                            " droppedBytes=" +
                            std::to_string(trimmed.second));
                    }
                }
                item = std::move(audioIngress.front());
                audioIngress.pop_front();
                audioBoundarySerial = backendBoundarySerial;
                if (item.kind == AudioIngressKind::Frame) {
                    audioIngressBytes -= item.stream.data.size();
                    --audioIngressFrames;
                    if (audioIngressDiscontinuityPending &&
                        item.lifecycleEpoch == audioLifecycleEpoch) {
                        item.stream.flags |=
                            nearcast::media::EncodedMediaChunkFlag::Discontinuity;
                        audioIngressDiscontinuityPending = false;
                        // The first retained AU after a MediaCore latency
                        // catch-up is the branch's re-anchor point. It must
                        // be allowed through once even if the renderer still
                        // reports the old playback cursor while its async
                        // flush is completing; otherwise the catch-up gate
                        // drops the very AU that could clear the incident.
                        audioCatchupResumePacket = audioLatencyCatchupActive;
                    }
                    suppressImplicitTimelineReset = audioIngressDropEpisodeActive;
                    if (audioIngressDropEpisodeActive &&
                        audioIngressBelowDropRearmWatermarkLocked()) {
                        audioIngressDropEpisodeActive = false;
                    }
                }
            }

            if (item.kind == AudioIngressKind::Open) {
                std::uint64_t clockFence = 0;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (item.lifecycleEpoch != audioLifecycleEpoch ||
                        !desiredAudioStreamKey.has_value() ||
                        !SameStreamKey(*desiredAudioStreamKey, item.streamKey)) {
                        continue;
                    }
                    activeAudioDescriptor = item.descriptor;
                    audioTimeline.open(
                        item.descriptor.key.streamId, item.descriptor.sampleRate);
                    stats.audioClockStatsValid = false;
                    stats.audioClockDriftPpm = 0.0;
                    stats.lastAudioMediaUs = 0;
                    stats.hasMediaAvDelta = false;
                    clockFence = audioClockFence;
                }
                renderer.onStreamOpened(item.descriptor);
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (item.lifecycleEpoch != audioLifecycleEpoch ||
                        clockFence != audioClockFence ||
                        !desiredAudioStreamKey.has_value() ||
                        !SameStreamKey(*desiredAudioStreamKey, item.streamKey) ||
                        !activeAudioDescriptor.has_value() ||
                        !SameStreamKey(
                            activeAudioDescriptor->key, item.descriptor.key)) {
                        continue;
                    }
                }
                const auto playback = audioPlaybackClockStatsForWorker();
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (item.lifecycleEpoch != audioLifecycleEpoch ||
                        clockFence != audioClockFence ||
                        !desiredAudioStreamKey.has_value() ||
                        !SameStreamKey(*desiredAudioStreamKey, item.streamKey) ||
                        !activeAudioDescriptor.has_value() ||
                        !SameStreamKey(
                            activeAudioDescriptor->key, item.descriptor.key)) {
                        continue;
                    }
                    audioPlaybackClock = playback;
                    stats.audioPlaybackClockValid =
                        playback.valid && audioTimeline.active;
                    stats.audioMasterFallback =
                        options.avSyncMode == MediaCoreAvSyncMode::AudioMaster &&
                        !stats.audioPlaybackClockValid;
                }
                continue;
            }

            if (item.kind == AudioIngressKind::Close) {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (item.lifecycleEpoch != audioLifecycleEpoch) {
                        continue;
                    }
                    audioTimeline.close(item.streamId);
                    activeAudioDescriptor.reset();
                    audioPlaybackClock = {};
                    stats.audioClockStatsValid = false;
                    stats.audioClockDriftPpm = 0.0;
                    stats.audioPlaybackClockValid = false;
                    stats.audioMasterFallback =
                        options.avSyncMode == MediaCoreAvSyncMode::AudioMaster;
                }
                renderer.onStreamClosed(
                    nearcast::media::EncodedMediaKind::Audio, item.streamKey);
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (item.lifecycleEpoch == audioLifecycleEpoch) {
                        audioPlaybackClock = {};
                    }
                }
                continue;
            }

            bool logFirstAudioChunk = false;
            std::uint64_t audioIndex = 0;
            std::uint64_t clockFence = 0;
            nearcast::media::AudioTimelinePacketResult timelineResult;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (item.lifecycleEpoch != audioLifecycleEpoch ||
                    audioBoundarySerial != backendBoundarySerial ||
                    !desiredAudioStreamKey.has_value() ||
                    !SameStreamKey(*desiredAudioStreamKey, item.stream.key) ||
                    !activeAudioDescriptor.has_value() ||
                    !SameStreamKey(activeAudioDescriptor->key, item.stream.key)) {
                    continue;
                }
                timelineResult =
                    updateAudioTimelineStatsLocked(
                        item.stream, item.arrival, suppressImplicitTimelineReset,
                        backendOwnsClock);
                if (!timelineResult.accepted) {
                    continue;
                }
                clockFence = audioClockFence;
                audioIndex = stats.audioReceived;
                if (!firstAudioChunkLogged) {
                    firstAudioChunkLogged = true;
                    logFirstAudioChunk = true;
                }
            }

            if (logFirstAudioChunk) {
                std::ostringstream out;
                out << "MediaCore first audio chunk streamId=0x"
                    << std::hex << std::uppercase << item.stream.key.streamId
                    << std::dec
                    << " seq=" << item.stream.seqId
                    << " bytes=" << item.stream.data.size()
                    << " cursor=" << item.stream.cursor
                    << " audioReceived=" << audioIndex;
                logLine(out.str());
            }

            if (timelineResult.reset) {
                const auto* reason =
                    nearcast::media::audioTimelineDiscontinuityName(
                        timelineResult.discontinuity);
                // The catch-up packet already follows the controlled
                // audio-only flush issued below. Its DISCONT flag is the
                // branch re-anchor marker; issuing another asynchronous
                // reset here can invalidate the very AU that should resume
                // playback and create a catch-up/reset loop.
                if (!backendOwnsClock && !audioCatchupResumePacket) {
                    renderer.resetAudioPipeline(item.stream.key.streamId, reason);
                }
                const bool explicitDiscontinuity = nearcast::media::hasFlag(
                    item.stream.flags,
                    nearcast::media::EncodedMediaChunkFlag::Discontinuity);
                const bool gstStrongDiscontinuity =
                    timelineResult.discontinuity ==
                        nearcast::media::AudioTimelineDiscontinuity::SequenceGap ||
                    explicitDiscontinuity;
                if (!backendOwnsClock || gstStrongDiscontinuity) {
                    // Sequence loss and explicit stream reset are valid Gst
                    // discontinuities. Cursor/arrival observations remain
                    // diagnostic and are classified by the Gst branch.
                    item.stream.flags |=
                        nearcast::media::EncodedMediaChunkFlag::Discontinuity;
                }
                logLine(
                    "MediaCore audio timeline reset streamId=" +
                    std::to_string(item.stream.key.streamId) +
                    " reason=" + reason +
                    " cursorErrorUs=" +
                    std::to_string(timelineResult.cursorErrorUs) +
                    " seq=" + std::to_string(item.stream.seqId) +
                    " resumePacket=" + (audioCatchupResumePacket ? "1" : "0") +
                    " catchupActive=" + (audioLatencyCatchupActive ? "1" : "0") +
                    " recoverySubmitted=" +
                    (audioLatencyCatchupRecoverySubmitted ? "1" : "0"));
            }

            {
                std::lock_guard<std::mutex> lock(mutex);
                if (item.lifecycleEpoch != audioLifecycleEpoch ||
                    audioBoundarySerial != backendBoundarySerial ||
                    !desiredAudioStreamKey.has_value() ||
                    !SameStreamKey(*desiredAudioStreamKey, item.stream.key) ||
                    !activeAudioDescriptor.has_value() ||
                    !SameStreamKey(activeAudioDescriptor->key, item.stream.key)) {
                    continue;
                }
            }
            nearcast::media::SubmitResult audioSubmitResult =
                nearcast::media::SubmitResult::Rejected;
            bool latencyCatchUp = false;

            // A clocked backend can accept an AU into Gst while the sink is
            // still waiting on its running-time target. Accepted submissions
            // are owned by that audio branch: its queue age, PLL and rephase
            // policy must not be driven from MediaCore's asynchronously
            // sampled playback cursor. MediaCore only invokes this helper
            // after an explicit WouldBlock has persisted past the budget.
            auto checkAudioLatencyCatchUp = [&]() -> bool {
                if (!backendOwnsClock ||
                    audioCatchupResumePacket ||
                    timelineResult.reset ||
                    nearcast::media::hasFlag(
                        item.stream.flags,
                        nearcast::media::EncodedMediaChunkFlag::Discontinuity) ||
                    timelineResult.discontinuity ==
                        nearcast::media::AudioTimelineDiscontinuity::ArrivalGap) {
                    // A clocked Gst branch owns discontinuity/rephase handling.
                    // Once MediaCore has observed a sequence/explicit fence,
                    // the AU itself carries that boundary to the branch. Do
                    // not turn the branch's short asynchronous backpressure
                    // into a second ingress trim/flush episode. A seq+1
                    // arrival gap remains observation-only and is classified
                    // by HidGstAudioClockDiscipline as source-silence-resume
                    // or host-backlog.
                    return false;
                }

                std::lock_guard<std::mutex> lock(mutex);
                if (workerStop || item.lifecycleEpoch != audioLifecycleEpoch ||
                    audioBoundarySerial != backendBoundarySerial ||
                    !desiredAudioStreamKey.has_value() ||
                    !SameStreamKey(*desiredAudioStreamKey, item.stream.key) ||
                    !activeAudioDescriptor.has_value() ||
                    !SameStreamKey(activeAudioDescriptor->key, item.stream.key)) {
                    audioSubmitResult = nearcast::media::SubmitResult::Stale;
                    return true;
                }

                const auto now = std::chrono::steady_clock::now();
                if (audioLatencyCatchupActive &&
                    audioLatencyCatchupRecoverySubmitted &&
                    audioIngressBelowDropRearmWatermarkLocked() &&
                    (!backendOwnsClock || !renderer.audioRecoveryPending())) {
                    // Keep one catch-up episode alive until the MediaCore
                    // ingress has actually returned to its low watermark.
                    // A wall-clock cooldown is insufficient: a stalled
                    // feeder can still expose the same old AU after the
                    // cooldown and trigger a second flush, which produces
                    // the audible accelerated/garbled tail.
                    audioLatencyCatchupActive = false;
                    audioLatencyCatchupRecoverySubmitted = false;
                    audioLatencyCatchupRecoverySubmittedAt = {};
                }
                const bool wallAgeOverBudget =
                    item.arrival.time_since_epoch().count() != 0 &&
                    now > item.arrival && now - item.arrival >= kAudioBacklogLimit;
                if (!wallAgeOverBudget) {
                    return false;
                }

                // A clocked Gst branch may have already re-anchored itself
                // from HidGstAudioClockDiscipline. Its appsrc can report
                // WouldBlock while the new segment is waiting for the sink.
                // Do not create a second MediaCore catch-up episode or stamp
                // another DISCONT; trim only this over-age ingress AU and let
                // the branch-local fence own the recovery boundary.
                if (backendOwnsClock && renderer.audioRecoveryPending()) {
                    ++stats.audioIngressDrops;
                    stats.audioIngressDroppedBytes +=
                        static_cast<std::uint64_t>(item.stream.data.size());
                    audioIngressDropEpisodeActive = true;
                    audioSubmitResult = nearcast::media::SubmitResult::Stale;
                    return true;
                }

                if (audioLatencyCatchupActive) {
                    // The branch was already rephased for this incident. Drop
                    // stale AUs until the retained ingress span reaches the
                    // low watermark; do not flush once per packet.
                    ++stats.audioIngressDrops;
                    stats.audioIngressDroppedBytes +=
                        static_cast<std::uint64_t>(item.stream.data.size());
                    ++stats.audioCatchupDroppedAu;
                    audioIngressDiscontinuityPending = true;
                    audioSubmitResult = nearcast::media::SubmitResult::Stale;
                    return true;
                }

                const auto trimmed = trimAudioIngressToSpanLocked(
                    kAudioCatchUpTargetMs);
                const auto droppedAu = 1ULL + trimmed.first;
                const auto droppedBytes =
                    static_cast<std::uint64_t>(item.stream.data.size()) + trimmed.second;
                stats.audioIngressDrops += droppedAu;
                stats.audioIngressDroppedBytes += droppedBytes;
                ++stats.audioCatchupCount;
                stats.audioCatchupDroppedAu += droppedAu;
                audioIngressDropEpisodeActive = true;
                audioLatencyCatchupActive = true;
                audioLatencyCatchupRecoverySubmitted = false;
                audioLatencyCatchupRecoverySubmittedAt = {};
                audioIngressDiscontinuityPending = true;
                latencyCatchUp = true;
                audioSubmitResult = nearcast::media::SubmitResult::Stale;
                return true;
            };

            // GStreamer owns a bounded per-branch appsrc ingress FIFO. A
            // transient WouldBlock is backpressure, not a decode failure.
            // It may be retried briefly, but an AU that remains blocked past
            // the latency budget is discarded. Accepted AUs are never judged
            // here from the sink playback cursor.
            for (;;) {
                audioSubmitResult = deliverAudioForWorker(item.stream);
                if (audioSubmitResult != nearcast::media::SubmitResult::WouldBlock) {
                    break;
                }
                if (checkAudioLatencyCatchUp()) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            if (latencyCatchUp) {
                renderer.resetAudioPipeline(
                    item.stream.key.streamId, "audio-latency-catchup");
                logLine(
                    "MediaCore audio latency catch-up streamId=" +
                    std::to_string(item.stream.key.streamId) +
                    " ageMs=" + std::to_string(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - item.arrival).count()) +
                    " seq=" + std::to_string(item.stream.seqId) +
                    " resumePacket=" + (audioCatchupResumePacket ? "1" : "0"));
            }
            if (audioSubmitResult != nearcast::media::SubmitResult::Submitted) {
                // Stopped/Stale are lifecycle outcomes.  Rejected is the
                // backend's explicit fatal result; neither should be counted
                // as successfully delivered audio or fed back into the MF
                // decoder-recovery policy.
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (item.lifecycleEpoch != audioLifecycleEpoch ||
                    audioBoundarySerial != backendBoundarySerial ||
                    !desiredAudioStreamKey.has_value() ||
                    !SameStreamKey(*desiredAudioStreamKey, item.stream.key) ||
                    !activeAudioDescriptor.has_value() ||
                    !SameStreamKey(activeAudioDescriptor->key, item.stream.key)) {
                    continue;
                }
                ++stats.audioDelivered;
                if (audioCatchupResumePacket && audioLatencyCatchupActive) {
                    // Do not re-arm from the ingress watermark alone. Gst may
                    // still expose the old playback cursor until its async
                    // branch flush completes.
                    audioLatencyCatchupRecoverySubmitted = true;
                    audioLatencyCatchupRecoverySubmittedAt =
                        std::chrono::steady_clock::now();
                    // The first retained AU is the only AU that needs the
                    // catch-up discontinuity. Do not close the episode merely
                    // because the queue momentarily falls below the rearm
                    // watermark: this AU can itself still be over-age, and a
                    // following stale AU would otherwise start a second
                    // catch-up a few milliseconds later. Require the resume
                    // AU to be recent as well as the remaining queue to be
                    // below the watermark.
                    const auto now = std::chrono::steady_clock::now();
                    const bool resumeAuIsRecent =
                        item.arrival.time_since_epoch().count() != 0 &&
                        now >= item.arrival &&
                        now - item.arrival <=
                            std::chrono::milliseconds(kAudioCatchUpTargetMs);
                    if (resumeAuIsRecent &&
                        audioIngressBelowDropRearmWatermarkLocked() &&
                        (!backendOwnsClock || !renderer.audioRecoveryPending())) {
                        audioLatencyCatchupActive = false;
                        audioLatencyCatchupRecoverySubmitted = false;
                        audioLatencyCatchupRecoverySubmittedAt = {};
                    }
                }
                if (clockFence != audioClockFence) {
                    continue;
                }
            }
            const auto playback = audioPlaybackClockStatsForWorker();
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (item.lifecycleEpoch != audioLifecycleEpoch ||
                    audioBoundarySerial != backendBoundarySerial ||
                    clockFence != audioClockFence ||
                    !desiredAudioStreamKey.has_value() ||
                    !SameStreamKey(*desiredAudioStreamKey, item.stream.key) ||
                    !activeAudioDescriptor.has_value() ||
                    !SameStreamKey(activeAudioDescriptor->key, item.stream.key)) {
                    continue;
                }
                audioPlaybackClock = playback;
                stats.audioPlaybackClockValid =
                    playback.valid && audioTimeline.active;
                stats.audioMasterFallback =
                    options.avSyncMode == MediaCoreAvSyncMode::AudioMaster &&
                    !stats.audioPlaybackClockValid;
            }

        }
    }

    void videoWorker()
    {
        for (;;) {
            const bool backendOwnsClock =
                renderer.schedulingMode() == nearcast::media::SchedulingMode::BackendClock;
            // A request can be generated by the worker itself while no new
            // media arrives.  Dispatch it at a safe point outside MediaCore's
            // mutex so the provider may enqueue/send asynchronously.
            dispatchPendingKeyFrameRequest();
            QueuedFrame frame;
            std::uint64_t frameBoundarySerial = 0;
            std::optional<RecoveryAttempt> recoveryAttempt;
            {
                std::unique_lock<std::mutex> lock(mutex);
                for (;;) {
                    cv.wait(lock, [this]() {
                        return workerStop || !queue.empty() ||
                            pendingVideoKeyFrameRequest.has_value() ||
                            catchUpRequested;
                    });
                    if (workerStop && queue.empty()) {
                        return;
                    }
                    if (queue.empty() && pendingVideoKeyFrameRequest.has_value()) {
                        lock.unlock();
                        dispatchPendingKeyFrameRequest();
                        lock.lock();
                        continue;
                    }

                    if (waitingForVideoKeyframe) {
                        const auto trimmed = trimToLatestSafeIdrLocked();
                        if (trimmed.droppedFrames != 0) {
                            logLine(
                                "MediaCore recovery selected newer queued IDR droppedFrames=" +
                                std::to_string(trimmed.droppedFrames) +
                                " droppedBytes=" +
                                std::to_string(trimmed.droppedBytes));
                        }
                        while (!queue.empty() && !isSafeIdrLocked(queue.front())) {
                            dropFrontVideoFrameLocked(false, "waiting-for-keyframe");
                        }
                        if (queue.empty()) {
                            // Do not hold the MediaCore mutex while invoking
                            // the provider callback.
                            lock.unlock();
                            dispatchPendingKeyFrameRequest();
                            lock.lock();
                            continue;
                        }

                        if (activeRecoveryToken == 0) {
                            // A waiting flag without an incident can only be
                            // produced by an interrupted legacy path.  Repair
                            // it here instead of issuing an untracked flush.
                            startRecoveryIncidentLocked(
                                VideoRecoveryState::AwaitingIdrHard,
                                "orphaned-keyframe-recovery");
                        }
                        const auto awaitingRecoveryState = recoveryState;
                        if (recoveryTargetToken != activeRecoveryToken ||
                            recoveryTargetCursor != queue.front().stream.cursor) {
                            baseCursor = SourceTimestampUs(queue.front().stream);
                            baseTime = std::chrono::steady_clock::now() +
                                (awaitingRecoveryState == VideoRecoveryState::AwaitingIdrSoft
                                    ? std::chrono::milliseconds(
                                          options.catchUpRecoveryBufferMs)
                                    : std::chrono::milliseconds::zero());
                            clockAnchorBufferMs = awaitingRecoveryState ==
                                    VideoRecoveryState::AwaitingIdrSoft
                                ? options.catchUpRecoveryBufferMs
                                : 0;
                            recoveryTargetToken = activeRecoveryToken;
                            recoveryTargetCursor = queue.front().stream.cursor;
                            clockMapped = true;
                        }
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
                    const auto queueRecovery = updateQueueRecoveryLocked(
                        frontLateMs,
                        queueSpanMs,
                        externalCatchUpRequest,
                        externalCatchUpReason,
                        now);
                    if (queueRecovery != QueueRecoveryResult::None) {
                        continue;
                    }
                    if (pendingVideoKeyFrameRequest.has_value()) {
                        lock.unlock();
                        dispatchPendingKeyFrameRequest();
                        lock.lock();
                    }

                    // Dispatching a request deliberately releases this lock;
                    // its completion may synchronously close/replace the
                    // stream.  Never evaluate queue.front() after that without
                    // re-checking the queue.
                    if (queue.empty()) {
                        continue;
                    }

                    // A recovery IDR can be dequeued successfully and then
                    // meet backend backpressure before it reaches appsrc.
                    // Keep that exact submission in Switching, rather than
                    // sending it back through the AwaitingIdr selector on the
                    // next pass.  The latter used to re-log/resync the same
                    // cursor every few milliseconds and could starve the
                    // decoder indefinitely.  The target token/cursor is the
                    // fence for this retry; a generation change or a new hard
                    // fault invalidates it through the normal recovery token.
                    if (!waitingForVideoKeyframe &&
                        recoveryState == VideoRecoveryState::Switching &&
                        activeRecoveryToken != 0 &&
                        recoveryTargetToken == activeRecoveryToken &&
                        recoveryTargetCursor == queue.front().stream.cursor) {
                        recoveryAttempt = RecoveryAttempt{
                            activeRecoveryToken,
                            recoveryId,
                            queue.front().stream.key,
                            false};
                    }

                    const auto timing = videoTimingLocked(
                        SourceTimestampUs(queue.front().stream), now);
                    stats.audioMasterFallback = timing.fallback;
                    if (timing.audioMaster) {
                        stats.audioPlaybackClockValid = true;
                        stats.mediaAvDeltaUs = timing.mediaDeltaUs;
                        stats.hasMediaAvDelta = true;
                        stats.audioPlaybackMediaUs =
                            audioPlaybackMediaUsLocked(audioPlaybackClock);
                    }
                    const auto target = timing.target;
                    if (!backendOwnsClock &&
                        now > target + std::chrono::milliseconds(options.lateDropMs)) {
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

                    // Keep the proven synchronous decode/present contract.
                    // The experimental decoded-surface worker remains
                    // disabled after regressing real HID presentation to
                    // 5-15fps.  In particular, do not query renderer queues
                    // while holding the MediaCore mutex.
                    if (!backendOwnsClock && target > now) {
                        const auto waitFor = std::min(
                            target - now,
                            std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                std::chrono::milliseconds(options.maxFutureWaitMs)));
                        cv.wait_for(lock, waitFor, [this]() { return workerStop; });
                        continue;
                    }

                    if (waitingForVideoKeyframe) {
                        // The selected IDR is due now.  Transition to
                        // Switching, construct the attempt and remove that
                        // exact frame under one lock acquisition so a future
                        // wait can never carry an old attempt into a new
                        // generation.
                        waitingForVideoKeyframe = false;
                        recoveryState = VideoRecoveryState::Switching;
                        recoveryAttempt = RecoveryAttempt{
                            activeRecoveryToken,
                            recoveryId,
                            queue.front().stream.key,
                            decoderResetPending && !recoveryDecoderResetAttempted};
                        if (recoveryAttempt->decoderRecoveryRequested) {
                            recoveryDecoderResetAttempted = true;
                        }
                        decoderResetPending = false;
                        recoveryTargetToken = 0;
                        recoveryTargetCursor = 0;
                        if (!recoveryResyncCounted) {
                            recoveryResyncCounted = true;
                            ++stats.videoResyncs;
                        }
                        // Recovery may have been triggered by a loss or an
                        // implicit timestamp jump on an ordinary P frame. Do
                        // not flush/re-anchor at that unsafe frame: carry the
                        // discontinuity onto the complete, configured IDR
                        // that is actually selected for decoder submission.
                        queue.front().stream.flags |=
                            nearcast::media::EncodedMediaChunkFlag::Discontinuity;
                        logLine("MediaCore video resync on keyframe cursor=" +
                            std::to_string(queue.front().stream.cursor) +
                            " resyncs=" + std::to_string(stats.videoResyncs));
                    }

                    frame = std::move(queue.front());
                    frameBoundarySerial = backendBoundarySerial;
                    queuedVideoBytes -= frame.bytes;
                    queue.pop_front();
                    if (backendOwnsClock) {
                        frame.targetPresentationTime.reset();
                    } else {
                        frame.targetPresentationTime = videoTimingLocked(
                            SourceTimestampUs(frame.stream),
                            std::chrono::steady_clock::now()).target;
                    }
                    if (decoderResetPending) {
                        if (activeRecoveryToken == 0) {
                            startRecoveryIncidentLocked(
                                VideoRecoveryState::Switching,
                                "pending-decoder-recovery");
                        }
                        recoveryState = VideoRecoveryState::Switching;
                        recoveryAttempt = RecoveryAttempt{
                            activeRecoveryToken,
                            recoveryId,
                            frame.stream.key,
                            !recoveryDecoderResetAttempted};
                        if (recoveryAttempt->decoderRecoveryRequested) {
                            recoveryDecoderResetAttempted = true;
                        }
                        decoderResetPending = false;
                    }
                    break;
                }
            }

            nearcast::media::VideoDecoderRecoveryResult recovery =
                nearcast::media::VideoDecoderRecoveryResult::NotInitialized;
            if (recoveryAttempt.has_value() &&
                recoveryAttempt->decoderRecoveryRequested) {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (!recoveryAttemptIsCurrentLocked(*recoveryAttempt) ||
                        !frameBelongsToCurrentGenerationLocked(frame)) {
                        continue;
                    }
                }
                recovery = recoverVideoDecoderForWorker(
                    "media-core-keyframe-resync", recoveryAttempt->streamKey);
                std::lock_guard<std::mutex> lock(mutex);
                if (!recoveryAttemptIsCurrentLocked(*recoveryAttempt)) {
                    // The renderer call ran outside MediaCore's lock.  A
                    // stream flush/generation switch may have invalidated
                    // this result; never apply its counters/state to the new
                    // generation.
                    continue;
                }
                if (recovery == nearcast::media::VideoDecoderRecoveryResult::Flushed) {
                    ++stats.decoderFlushRecoveries;
                } else if (recovery ==
                           nearcast::media::VideoDecoderRecoveryResult::RecreatedFallback) {
                    ++stats.decoderRecreateFallbacks;
                }
            } else if (recoveryAttempt.has_value()) {
                std::lock_guard<std::mutex> lock(mutex);
                if (!recoveryAttemptIsCurrentLocked(*recoveryAttempt)) {
                    continue;
                }
            }

            {
                std::lock_guard<std::mutex> lock(mutex);
                if (frameBoundarySerial != backendBoundarySerial ||
                    !frameBelongsToCurrentGenerationLocked(frame)) {
                    continue;
                }
            }
            const auto deliverStart = std::chrono::steady_clock::now();
            const auto submitResult = deliverVideoForWorker(
                frame.stream, frame.targetPresentationTime);
            const auto deliverMs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - deliverStart).count());
            bool frameStillCurrent = false;
            bool retryAfterWouldBlock = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                frameStillCurrent = frameBoundarySerial == backendBoundarySerial &&
                    frameBelongsToCurrentGenerationLocked(frame);
                const bool recoveryStillCurrent = recoveryAttempt.has_value() &&
                    recoveryAttemptIsCurrentLocked(*recoveryAttempt);
                if (!frameStillCurrent) {
                    // A close/open raced the renderer call.  The renderer's
                    // full stream-key fence drops the stale AU; do not count
                    // it as a decode failure in the replacement generation.
                } else if (submitResult == nearcast::media::SubmitResult::Rejected) {
                    // Rejected is the compatibility representation of an
                    // actual decoder/presenter error.  Transient backpressure
                    // and lifecycle outcomes below must never start a hard
                    // decoder recovery incident.
                    beginHardRecoveryLocked(
                        "video-decode-failed", frame.stream.key.streamId, false,
                        recoveryStillCurrent);
                } else if (submitResult == nearcast::media::SubmitResult::WouldBlock) {
                    // appsrc/backends use WouldBlock as backpressure, not as
                    // permission to leak an encoded reference AU. Put the
                    // exact frame back at the FIFO head.  In particular, do
                    // not turn a selected recovery IDR back into
                    // AwaitingIdrHard: that re-enters the selector and emits
                    // an unbounded stream of "resync on keyframe" messages for
                    // the same cursor while the backend drains.
                    if (recoveryStillCurrent) {
                        waitingForVideoKeyframe = false;
                        recoveryState = VideoRecoveryState::Switching;
                        recoveryTargetToken = activeRecoveryToken;
                        recoveryTargetCursor = frame.stream.cursor;
                    }
                    queuedVideoBytes += frame.bytes;
                    queue.push_front(std::move(frame));
                    retryAfterWouldBlock = true;
                } else if (submitResult == nearcast::media::SubmitResult::Submitted ||
                           (submitResult == nearcast::media::SubmitResult::Stopped &&
                            configuredRenderBackend == nearcast::media::RenderBackend::None)) {
                    // A disabled/no-op renderer historically accepted the
                    // test and headless path.  Preserve that accounting for
                    // its Stopped result while a real stopped backend remains
                    // a non-recovery lifecycle drop below.
                    ++stats.videoDelivered;
                    queueLatencySamples.add(DurationMs(
                        std::chrono::steady_clock::now() - frame.enqueuedAt));
                    decodeSamples.add(deliverMs);
                    stats.lastVideoDeliveryMs = deliverMs;
                    stats.maxVideoDeliveryMs = std::max<std::uint64_t>(stats.maxVideoDeliveryMs, deliverMs);
                    if (deliverMs >= kSlowVideoDeliveryMs) {
                        ++stats.slowVideoDeliveries;
                    }
                    if (recoveryStillCurrent) {
                        // Cooldown is entered only after the recovery AU has
                        // actually been accepted by the decoder/presenter.
                        recoveryState = VideoRecoveryState::Cooldown;
                        waitingForVideoKeyframe = false;
                        recoveryPolicy.beginCooldown(
                            std::chrono::steady_clock::now(),
                            std::chrono::milliseconds(
                                RecoveryCooldownMs(options.flowMode)));
                        ++stats.recoveries;
                    }
                } else {
                    // The backend fenced the AU as stale/stopped. Account for
                    // the loss, but do not infer decoder corruption from a
                    // lifecycle result.
                    ++stats.videoQueueDropped;
                    if (traceMediaFrames) {
                        logLine("MediaCore video AU not submitted result=" +
                            std::string(nearcast::media::submitResultName(submitResult)) +
                            " cursor=" + std::to_string(frame.stream.cursor));
                    }
                }
            }
            if (!frameStillCurrent) {
                continue;
            }
            if (retryAfterWouldBlock) {
                // Avoid a hot retry loop while the backend branch feeder
                // drains its bounded ingress queue.
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            if (submitResult == nearcast::media::SubmitResult::Rejected) {
                cv.notify_all();
                dispatchPendingKeyFrameRequest();
                logLine("MediaCore video decode failed; entered hard IDR recovery");
                continue;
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
    nearcast::media::RenderBackend configuredRenderBackend =
        nearcast::media::RenderBackend::None;

    mutable std::mutex mutex;
    std::condition_variable cv;
    std::condition_variable audioCv;
    std::thread worker;
    std::thread audioWorkerThread;
    std::deque<QueuedFrame> queue;
    std::deque<AudioIngressItem> audioIngress;
    std::uint64_t queuedVideoBytes = 0;
    std::uint64_t audioIngressBytes = 0;
    std::uint64_t audioIngressFrames = 0;
    bool audioIngressDropEpisodeActive = false;
    bool audioLatencyCatchupActive = false;
    bool audioLatencyCatchupRecoverySubmitted = false;
    std::chrono::steady_clock::time_point audioLatencyCatchupRecoverySubmittedAt{};
    bool audioIngressDiscontinuityPending = false;
    std::uint64_t backendBoundarySerial = 0;
    CursorVideoAssembler videoAssembler;
    nearcast::media::AudioTimelineState audioTimeline;
    std::optional<nearcast::media::EncodedMediaDescriptor> activeAudioDescriptor;
    std::string activeVideoCodec = "h264";
    std::optional<nearcast::media::VideoStreamContract> activeVideoContract;
    std::optional<nearcast::media::EncodedStreamKey> desiredAudioStreamKey;
    nearcast::media::AudioPlaybackClockStats audioPlaybackClock;
    std::uint64_t audioLifecycleEpoch = 0;
    std::uint64_t audioClockFence = 0;
    std::uint64_t assembledVideoFrames = 0;
    std::uint64_t lastLoggedOrphanChunks = 0;
    bool waitingForVideoKeyframe = false;
    bool workerStop = false;
    bool clockMapped = false;
    bool decoderResetPending = false;
    bool catchUpRequested = false;
    std::string catchUpRequestReason;
    std::function<void(const VideoKeyFrameRequest&)> videoKeyFrameRequestHandler;
#ifdef NEARCAST_MEDIA_CORE_TESTING
    MediaCoreTestHooks testHooks;
#endif
    std::atomic<int> testSchedulingModeOverride{-1};
    std::optional<VideoKeyFrameRequest> pendingVideoKeyFrameRequest;
    VideoRecoveryState recoveryState = VideoRecoveryState::Stable;
    std::uint64_t recoveryId = 0;
    std::uint64_t recoveryToken = 0;
    std::uint64_t activeRecoveryToken = 0;
    std::uint64_t recoveryTargetToken = 0;
    std::uint64_t recoveryTargetCursor = 0;
    bool recoveryRequestSent = false;
    bool recoveryDecoderResetAttempted = false;
    bool recoveryResyncCounted = false;
    std::string lastRecoveryReason;
    std::optional<nearcast::media::EncodedStreamKey> sequenceStreamKey;
    // Lifecycle-selected video key, independent of whether the first payload
    // has arrived. This lets Close fence a reused stream id even before
    // sequenceStreamKey is established by an AU.
    std::optional<nearcast::media::EncodedStreamKey> desiredVideoStreamKey;
    std::uint32_t lastVideoSequence = 0;
    bool hasLastVideoSequence = false;
    bool videoTimestampAnchorValid = false;
    std::uint64_t videoTimestampAnchorUs = 0;
    std::uint32_t videoTimestampLastSequence = 0;
    bool videoTimestampSequenceValid = false;
    nearcast::media::MediaCoreRecoveryPolicy recoveryPolicy;
    nearcast::media::EncodedMediaBytes cachedVideoVps;
    nearcast::media::EncodedMediaBytes cachedVideoSps;
    nearcast::media::EncodedMediaBytes cachedVideoPps;
    nearcast::media::EncodedMediaBytes cachedVideoConfig;
    std::optional<H265PpsInfo> cachedH265Pps;
    std::uint64_t unsupportedVideoContractDrops = 0;
    RollingSamples auAssemblySamples;
    RollingSamples queueLatencySamples;
    RollingSamples decodeSamples;
    RollingSamples presentIntervalSamples;
    std::uint64_t baseCursor = 0;
    std::chrono::steady_clock::time_point baseTime;
    std::uint32_t clockAnchorBufferMs = 0;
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
    // Keep branch-local ingress short. The GStreamer path has its own 350 ms
    // feeder/appsrc bounds; buffering a second here as well allowed stale AAC
    // to be replayed long after video had reached the live cursor.
    static constexpr std::uint64_t kGstMaxAudioIngressBytes =
        nearcast::media::AudioLatencyPolicy::kGstIngressMaxBytes;
    static constexpr std::uint64_t kGstMaxAudioIngressMs =
        nearcast::media::AudioLatencyPolicy::kGstIngressMaxMs;
    static constexpr std::uint64_t kMfMaxAudioIngressBytes =
        nearcast::media::AudioLatencyPolicy::kMfIngressMaxBytes;
    static constexpr std::uint64_t kMfMaxAudioIngressMs =
        nearcast::media::AudioLatencyPolicy::kMfIngressMaxMs;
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

void MediaCore::beginBackendBoundary(
    std::uint64_t boundaryEpoch,
    std::string_view reason,
    std::uint64_t cursorUs)
{
    impl_->beginBackendBoundary(boundaryEpoch, reason, cursorUs);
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

bool MediaCore::consumeBackendFatalRequested()
{
    return impl_->consumeBackendFatalRequested();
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

void MediaCore::setVideoKeyFrameRequestHandler(
    std::function<void(const VideoKeyFrameRequest&)> handler)
{
    impl_->setVideoKeyFrameRequestHandler(std::move(handler));
}

#ifdef NEARCAST_MEDIA_CORE_TESTING
void MediaCore::setTestHooks(MediaCoreTestHooks hooks)
{
    impl_->setTestHooks(std::move(hooks));
}

void MediaCore::requestBackendFatalForTest()
{
    impl_->requestBackendFatalForTest();
}
#endif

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

void MediaCore::closeStream(nearcast::media::EncodedMediaKind kind,
                            const nearcast::media::EncodedStreamKey& streamKey)
{
    impl_->closeStream(kind, streamKey);
}

void MediaCore::closeStream(nearcast::media::EncodedMediaKind kind, std::uint32_t streamId)
{
    impl_->closeStream(kind, streamId);
}
