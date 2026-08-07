#include "sources/AxentMediaBridge.h"

#include <cstddef>

namespace nearcast::sources {

namespace {

bool supportedVideoCodec(axent::MediaCodec codec)
{
    return codec == axent::MediaCodec::H264 || codec == axent::MediaCodec::H265;
}

bool supportedAudioCodec(axent::MediaCodec codec)
{
    return codec == axent::MediaCodec::Aac || codec == axent::MediaCodec::Pcm;
}

const char* mediaCodecName(axent::MediaCodec codec)
{
    switch (codec) {
    case axent::MediaCodec::H264:
        return "h264";
    case axent::MediaCodec::H265:
        return "h265";
    case axent::MediaCodec::Aac:
        return "aac";
    case axent::MediaCodec::Pcm:
        return "pcm";
    case axent::MediaCodec::Opaque:
        return "opaque";
    case axent::MediaCodec::Unknown:
    default:
        return "unknown";
    }
}

struct VideoPayloadFlags {
    bool keyFrame = false;
    bool config = false;
};

std::size_t findAnnexBStartCode(const axent::Bytes& bytes, std::size_t offset)
{
    for (std::size_t i = offset; i + 3 <= bytes.size(); ++i) {
        if (bytes[i] == 0x00 && bytes[i + 1] == 0x00 && bytes[i + 2] == 0x01) {
            return i;
        }
        if (i + 4 <= bytes.size() &&
            bytes[i] == 0x00 && bytes[i + 1] == 0x00 &&
            bytes[i + 2] == 0x00 && bytes[i + 3] == 0x01) {
            return i;
        }
    }
    return bytes.size();
}

std::size_t annexBNalOffset(const axent::Bytes& bytes, std::size_t startCodeOffset)
{
    if (startCodeOffset + 4 <= bytes.size() &&
        bytes[startCodeOffset] == 0x00 &&
        bytes[startCodeOffset + 1] == 0x00 &&
        bytes[startCodeOffset + 2] == 0x00 &&
        bytes[startCodeOffset + 3] == 0x01) {
        return startCodeOffset + 4;
    }
    return startCodeOffset + 3;
}

VideoPayloadFlags inspectH264Payload(const axent::Bytes& bytes)
{
    VideoPayloadFlags flags;
    std::size_t search = 0;
    while (search < bytes.size()) {
        const auto start = findAnnexBStartCode(bytes, search);
        if (start == bytes.size()) {
            break;
        }
        const auto nal = annexBNalOffset(bytes, start);
        if (nal >= bytes.size()) {
            break;
        }
        const auto nalType = bytes[nal] & 0x1FU;
        flags.keyFrame = flags.keyFrame || nalType == 5;
        flags.config = flags.config || nalType == 7 || nalType == 8;
        search = nal + 1;
    }
    return flags;
}

VideoPayloadFlags inspectH265Payload(const axent::Bytes& bytes)
{
    VideoPayloadFlags flags;
    std::size_t search = 0;
    while (search < bytes.size()) {
        const auto start = findAnnexBStartCode(bytes, search);
        if (start == bytes.size()) break;
        const auto nal = annexBNalOffset(bytes, start);
        if (nal + 1 >= bytes.size()) break;
        const auto nalType = (bytes[nal] >> 1U) & 0x3FU;
        flags.keyFrame = flags.keyFrame || nalType == 19U || nalType == 20U;
        flags.config = flags.config || nalType == 32U || nalType == 33U || nalType == 34U;
        search = nal + 2;
    }
    return flags;
}

nearcast::media::EncodedMediaChunk makeEncodedMediaChunk(const axent::MediaFrame& frame)
{
    nearcast::media::EncodedMediaChunk stream;
    stream.key.sessionId = frame.session_id;
    stream.key.streamId = frame.stream_id;
    stream.key.generation = frame.generation;
    stream.seqId = static_cast<std::uint32_t>(frame.sequence_id);
    stream.cursor = frame.cursor;
    // MediaFrame::timestamp_us is the per-frame sampling timestamp supplied by
    // the device clock for both audio and video. Copy it verbatim into the
    // internal media-time view; this does not add a wire field or require a
    // MediaClockReport capability from the peer.
    stream.sourceTimestampUs = frame.timestamp_us;
    stream.sourceTimestampValid = true;
    if (axent::has_flag(frame.flags, axent::MediaFrameFlag::KeyFrame)) {
        stream.flags |= nearcast::media::EncodedMediaChunkFlag::KeyFrame;
    }
    if (axent::has_flag(frame.flags, axent::MediaFrameFlag::Config)) {
        stream.flags |= nearcast::media::EncodedMediaChunkFlag::Config;
    }
    if (axent::has_flag(frame.flags, axent::MediaFrameFlag::Discontinuity)) {
        stream.flags |= nearcast::media::EncodedMediaChunkFlag::Discontinuity;
    }
    if (axent::has_flag(frame.flags, axent::MediaFrameFlag::EndOfFrame)) {
        stream.flags |= nearcast::media::EncodedMediaChunkFlag::EndOfFrame;
    }
    stream.data = frame.payload;
    return stream;
}

} // namespace

std::optional<AxentMediaPayload> AxentMediaBridge::Convert(const axent::MediaFrame& frame)
{
    AxentMediaPayload payload;

    switch (frame.kind) {
    case axent::MediaKind::Video:
        if (!supportedVideoCodec(frame.codec)) {
            unsupportedCodecDrops_.fetch_add(1, std::memory_order_relaxed);
            return std::nullopt;
        }
        payload.kind = nearcast::media::EncodedMediaKind::Video;
        videoFrames_.fetch_add(1, std::memory_order_relaxed);
        break;
    case axent::MediaKind::Audio:
        if (!supportedAudioCodec(frame.codec)) {
            unsupportedCodecDrops_.fetch_add(1, std::memory_order_relaxed);
            return std::nullopt;
        }
        payload.kind = nearcast::media::EncodedMediaKind::Audio;
        audioFrames_.fetch_add(1, std::memory_order_relaxed);
        break;
    default:
        unsupportedKindDrops_.fetch_add(1, std::memory_order_relaxed);
        return std::nullopt;
    }

    payload.stream = makeEncodedMediaChunk(frame);
    payload.codec = mediaCodecName(frame.codec);
    payload.deviceId = frame.device_id;
    payload.timestampUs = frame.timestamp_us;
    if (frame.kind == axent::MediaKind::Video &&
        (frame.codec == axent::MediaCodec::H264 || frame.codec == axent::MediaCodec::H265)) {
        const auto videoFlags = frame.codec == axent::MediaCodec::H264
            ? inspectH264Payload(frame.payload) : inspectH265Payload(frame.payload);
        if (videoFlags.keyFrame) {
            payload.stream.flags |= nearcast::media::EncodedMediaChunkFlag::KeyFrame;
        }
        if (videoFlags.config) {
            payload.stream.flags |= nearcast::media::EncodedMediaChunkFlag::Config;
        }
    }
    return payload;
}

bool AxentMediaPayload::isKeyFrame() const
{
    return nearcast::media::hasFlag(
        stream.flags, nearcast::media::EncodedMediaChunkFlag::KeyFrame);
}

bool AxentMediaPayload::isConfig() const
{
    return nearcast::media::hasFlag(
        stream.flags, nearcast::media::EncodedMediaChunkFlag::Config);
}

bool AxentMediaPayload::isDiscontinuous() const
{
    return nearcast::media::hasFlag(
        stream.flags, nearcast::media::EncodedMediaChunkFlag::Discontinuity);
}

bool AxentMediaPayload::isEndOfFrame() const
{
    return nearcast::media::hasFlag(
        stream.flags, nearcast::media::EncodedMediaChunkFlag::EndOfFrame);
}

AxentMediaBridgeStats AxentMediaBridge::Stats() const
{
    return {
        videoFrames_.load(std::memory_order_relaxed),
        audioFrames_.load(std::memory_order_relaxed),
        unsupportedKindDrops_.load(std::memory_order_relaxed),
        unsupportedCodecDrops_.load(std::memory_order_relaxed),
    };
}

} // namespace nearcast::sources
