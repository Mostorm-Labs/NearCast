#include "sources/AxentMediaBridge.h"

#include <cstddef>

namespace nearcast::sources {

namespace {

bool supportedVideoCodec(axent::MediaCodec codec)
{
    return codec == axent::MediaCodec::H264;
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

struct H264PayloadFlags {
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

H264PayloadFlags inspectH264Payload(const axent::Bytes& bytes)
{
    H264PayloadFlags flags;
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

nearcast::media::EncodedMediaChunk makeEncodedMediaChunk(const axent::MediaFrame& frame)
{
    nearcast::media::EncodedMediaChunk stream;
    stream.key.sessionId = frame.session_id;
    stream.key.streamId = frame.stream_id;
    stream.key.generation = frame.generation;
    stream.seqId = static_cast<std::uint32_t>(frame.sequence_id);
    stream.cursor = frame.cursor;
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
            ++stats_.unsupportedCodecDrops;
            return std::nullopt;
        }
        payload.kind = nearcast::media::EncodedMediaKind::Video;
        ++stats_.videoFrames;
        break;
    case axent::MediaKind::Audio:
        if (!supportedAudioCodec(frame.codec)) {
            ++stats_.unsupportedCodecDrops;
            return std::nullopt;
        }
        payload.kind = nearcast::media::EncodedMediaKind::Audio;
        ++stats_.audioFrames;
        break;
    default:
        ++stats_.unsupportedKindDrops;
        return std::nullopt;
    }

    payload.stream = makeEncodedMediaChunk(frame);
    payload.codec = mediaCodecName(frame.codec);
    payload.deviceId = frame.device_id;
    payload.timestampUs = frame.timestamp_us;
    payload.keyFrame = axent::has_flag(frame.flags, axent::MediaFrameFlag::KeyFrame);
    payload.config = axent::has_flag(frame.flags, axent::MediaFrameFlag::Config);
    if (frame.kind == axent::MediaKind::Video && frame.codec == axent::MediaCodec::H264) {
        const auto h264Flags = inspectH264Payload(frame.payload);
        payload.keyFrame = payload.keyFrame || h264Flags.keyFrame;
        payload.config = payload.config || h264Flags.config;
    }
    payload.discontinuity = axent::has_flag(frame.flags, axent::MediaFrameFlag::Discontinuity);
    payload.endOfFrame = axent::has_flag(frame.flags, axent::MediaFrameFlag::EndOfFrame);
    return payload;
}

AxentMediaBridgeStats AxentMediaBridge::Stats() const
{
    return stats_;
}

} // namespace nearcast::sources
