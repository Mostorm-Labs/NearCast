#include "sources/AxentMediaBridge.h"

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

axtp::StreamPayload makeStreamPayload(const axent::MediaFrame& frame)
{
    axtp::StreamPayload stream;
    stream.streamId = frame.stream_id;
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
        payload.kind = axtp::mediahost::MediaKind::Video;
        ++stats_.videoFrames;
        break;
    case axent::MediaKind::Audio:
        if (!supportedAudioCodec(frame.codec)) {
            ++stats_.unsupportedCodecDrops;
            return std::nullopt;
        }
        payload.kind = axtp::mediahost::MediaKind::Audio;
        ++stats_.audioFrames;
        break;
    default:
        ++stats_.unsupportedKindDrops;
        return std::nullopt;
    }

    payload.stream = makeStreamPayload(frame);
    payload.deviceId = frame.device_id;
    payload.sessionId = frame.session_id;
    payload.timestampUs = frame.timestamp_us;
    payload.keyFrame = axent::has_flag(frame.flags, axent::MediaFrameFlag::KeyFrame);
    payload.config = axent::has_flag(frame.flags, axent::MediaFrameFlag::Config);
    payload.discontinuity = axent::has_flag(frame.flags, axent::MediaFrameFlag::Discontinuity);
    payload.endOfFrame = axent::has_flag(frame.flags, axent::MediaFrameFlag::EndOfFrame);
    return payload;
}

AxentMediaBridgeStats AxentMediaBridge::Stats() const
{
    return stats_;
}

} // namespace nearcast::sources
