#include "sources/AxentMediaBridge.h"

#include <cstdint>
#include <iostream>

namespace {

int fail(const char* message)
{
    std::cerr << message << '\n';
    return 1;
}

axent::MediaFrame makeFrame(axent::MediaKind kind,
                            axent::MediaCodec codec,
                            std::uint32_t streamId)
{
    axent::MediaFrame frame;
    frame.stream_id = streamId;
    frame.kind = kind;
    frame.codec = codec;
    frame.sequence_id = 7;
    frame.cursor = 12345;
    frame.payload = {0x00, 0x00, 0x01, 0x65};
    return frame;
}

} // namespace

int main()
{
    nearcast::sources::AxentMediaBridge bridge;

    const auto video = bridge.Convert(makeFrame(axent::MediaKind::Video, axent::MediaCodec::H264, 4097));
    if (!video) {
        return fail("H264 video should convert");
    }
    if (video->kind != axtp::mediahost::MediaKind::Video) {
        return fail("H264 video kind should be Video");
    }
    if (video->stream.streamId != 4097) {
        return fail("H264 video streamId should be copied");
    }
    if (video->stream.seqId != 7) {
        return fail("H264 video seqId should be copied");
    }
    if (video->stream.cursor != 12345) {
        return fail("H264 video cursor should be copied");
    }
    if (video->stream.data.size() != 4) {
        return fail("H264 video data size should be copied");
    }
    if (video->codec != "h264") {
        return fail("H264 video codec should be named h264");
    }
    if (!video->keyFrame) {
        return fail("H264 IDR payload should be detected as a key frame");
    }

    const auto audio = bridge.Convert(makeFrame(axent::MediaKind::Audio, axent::MediaCodec::Aac, 8193));
    if (!audio) {
        return fail("AAC audio should convert");
    }
    if (audio->kind != axtp::mediahost::MediaKind::Audio) {
        return fail("AAC audio kind should be Audio");
    }
    if (audio->stream.streamId != 8193) {
        return fail("AAC audio streamId should be copied");
    }
    if (audio->codec != "aac") {
        return fail("AAC audio codec should be named aac");
    }

    auto flagged = makeFrame(axent::MediaKind::Video, axent::MediaCodec::H264, 4097);
    flagged.device_id = "hid:0581:2581:NA20-SERIAL";
    flagged.session_id = "device-session-1";
    flagged.timestamp_us = 555000;
    flagged.flags = axent::MediaFrameFlag::KeyFrame | axent::MediaFrameFlag::EndOfFrame;
    flagged.payload = {
        0x00, 0x00, 0x01, 0x67,
        0x00, 0x00, 0x01, 0x68,
        0x00, 0x00, 0x01, 0x65,
    };
    const auto converted = bridge.Convert(flagged);
    if (!converted) {
        return fail("flagged H264 video should convert");
    }
    if (converted->deviceId != "hid:0581:2581:NA20-SERIAL") {
        return fail("flagged H264 video device id should be copied");
    }
    if (converted->sessionId != "device-session-1") {
        return fail("flagged H264 video session id should be copied");
    }
    if (converted->timestampUs != 555000) {
        return fail("flagged H264 video timestamp should be copied");
    }
    if (!converted->keyFrame) {
        return fail("flagged H264 video key frame flag should be copied");
    }
    if (!converted->config) {
        return fail("flagged H264 video SPS/PPS config should be detected");
    }
    if (!converted->endOfFrame) {
        return fail("flagged H264 video end-of-frame flag should be copied");
    }

    const auto unsupported = bridge.Convert(makeFrame(axent::MediaKind::Video, axent::MediaCodec::Opaque, 4097));
    if (unsupported) {
        return fail("Opaque video should drop");
    }

    const auto stats = bridge.Stats();
    if (stats.videoFrames != 2) {
        return fail("video frame count should be 2");
    }
    if (stats.audioFrames != 1) {
        return fail("audio frame count should be 1");
    }
    if (stats.unsupportedCodecDrops != 1) {
        return fail("unsupported codec drops should be 1");
    }

    return 0;
}
