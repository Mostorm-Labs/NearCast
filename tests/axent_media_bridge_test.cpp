#include "sources/AxentMediaBridge.h"

#include <algorithm>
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

bool sameBytes(const nearcast::media::EncodedMediaBytes& lhs, const axent::Bytes& rhs)
{
    return lhs.size() == rhs.size() &&
        std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end());
}

} // namespace

int main()
{
    nearcast::sources::AxentMediaBridge bridge;

    const auto video = bridge.Convert(makeFrame(axent::MediaKind::Video, axent::MediaCodec::H264, 4097));
    if (!video) {
        return fail("H264 video should convert");
    }
    if (video->kind != nearcast::media::EncodedMediaKind::Video) {
        return fail("H264 video kind should be Video");
    }
    if (video->stream.key.streamId != 4097) {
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
    if (!sameBytes(video->stream.data, makeFrame(
            axent::MediaKind::Video,
            axent::MediaCodec::H264,
            4097).payload)) {
        return fail("H264 video payload bytes should be copied without rewriting Annex-B");
    }
    if (video->codec != "h264") {
        return fail("H264 video codec should be named h264");
    }
    if (!video->isKeyFrame()) {
        return fail("three-byte Annex-B IDR should be detected as a key frame");
    }
    if (video->isConfig()) {
        return fail("IDR-only H264 payload should not be classified as config");
    }

    auto h265Frame = makeFrame(
        axent::MediaKind::Video, axent::MediaCodec::H265, 4096);
    // Annex-B VPS (32), SPS (33), PPS (34), and IDR_W_RADL (19). The payload
    // is intentionally minimal; the bridge only infers the NAL flags here.
    h265Frame.payload = {
        0x00, 0x00, 0x01, 0x40, 0x01,
        0x00, 0x00, 0x01, 0x42, 0x01,
        0x00, 0x00, 0x01, 0x44, 0x01,
        0x00, 0x00, 0x01, 0x26, 0x01,
    };
    const auto h265 = bridge.Convert(h265Frame);
    if (!h265 || h265->codec != "h265" || !h265->isKeyFrame() || !h265->isConfig()) {
        return fail("H265 VPS/SPS/PPS/IDR payload should convert and infer flags");
    }

    const auto audio = bridge.Convert(makeFrame(axent::MediaKind::Audio, axent::MediaCodec::Aac, 8193));
    if (!audio) {
        return fail("AAC audio should convert");
    }
    if (audio->kind != nearcast::media::EncodedMediaKind::Audio) {
        return fail("AAC audio kind should be Audio");
    }
    if (audio->stream.key.streamId != 8193) {
        return fail("AAC audio streamId should be copied");
    }
    if (audio->codec != "aac") {
        return fail("AAC audio codec should be named aac");
    }

    auto fourByteConfig = makeFrame(axent::MediaKind::Video, axent::MediaCodec::H264, 4098);
    fourByteConfig.flags = axent::MediaFrameFlag::None;
    fourByteConfig.payload = {
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42,
        0x00, 0x00, 0x00, 0x01, 0x68, 0xCE,
    };
    const auto fourByteConfigPayload = bridge.Convert(fourByteConfig);
    if (!fourByteConfigPayload) {
        return fail("four-byte Annex-B SPS/PPS should convert");
    }
    if (fourByteConfigPayload->isKeyFrame()) {
        return fail("SPS/PPS-only payload should not be classified as a key frame");
    }
    if (!fourByteConfigPayload->isConfig()) {
        return fail("four-byte Annex-B SPS/PPS should be detected as config");
    }

    auto inferredIdrExplicitConfig = makeFrame(
        axent::MediaKind::Video,
        axent::MediaCodec::H264,
        4099);
    inferredIdrExplicitConfig.flags = axent::MediaFrameFlag::Config;
    const auto inferredIdrExplicitConfigPayload = bridge.Convert(inferredIdrExplicitConfig);
    if (!inferredIdrExplicitConfigPayload ||
        !inferredIdrExplicitConfigPayload->isKeyFrame() ||
        !inferredIdrExplicitConfigPayload->isConfig()) {
        return fail("H264 content inference should OR an IDR with an explicit config flag");
    }

    auto inferredConfigExplicitKey = fourByteConfig;
    inferredConfigExplicitKey.stream_id = 4100;
    inferredConfigExplicitKey.flags = axent::MediaFrameFlag::KeyFrame;
    const auto inferredConfigExplicitKeyPayload = bridge.Convert(inferredConfigExplicitKey);
    if (!inferredConfigExplicitKeyPayload ||
        !inferredConfigExplicitKeyPayload->isKeyFrame() ||
        !inferredConfigExplicitKeyPayload->isConfig()) {
        return fail("H264 content inference should OR SPS/PPS with an explicit key-frame flag");
    }

    auto flagged = makeFrame(axent::MediaKind::Video, axent::MediaCodec::H264, 4097);
    flagged.device_id = "hid:0581:2581:NA20-SERIAL";
    flagged.session_id = "device-session-1";
    flagged.generation = 23;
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
    if (converted->stream.key.sessionId != "device-session-1") {
        return fail("flagged H264 video session id should be copied");
    }
    if (converted->stream.key.streamId != 4097) {
        return fail("flagged H264 video stream id should be copied into the stream key");
    }
    if (converted->stream.key.generation != 23) {
        return fail("flagged H264 video generation should be copied");
    }
    if (converted->timestampUs != 555000) {
        return fail("flagged H264 video timestamp should be copied");
    }
    if (!converted->stream.sourceTimestampValid ||
        converted->stream.sourceTimestampUs != 555000) {
        return fail("device sampling timestamp should be copied into the encoded stream");
    }
    if (!converted->isKeyFrame()) {
        return fail("flagged H264 video key frame flag should be copied");
    }
    if (!converted->isConfig()) {
        return fail("flagged H264 video SPS/PPS config should be detected");
    }
    if (!converted->isEndOfFrame()) {
        return fail("flagged H264 video end-of-frame flag should be copied");
    }

    auto sequenceBeforeWrap = makeFrame(axent::MediaKind::Audio, axent::MediaCodec::Pcm, 8194);
    sequenceBeforeWrap.sequence_id = 0xFFFFFFFFULL;
    sequenceBeforeWrap.flags = axent::MediaFrameFlag::Discontinuity;
    const auto beforeWrap = bridge.Convert(sequenceBeforeWrap);
    auto sequenceAfterWrap = sequenceBeforeWrap;
    sequenceAfterWrap.sequence_id = 0x100000000ULL;
    sequenceAfterWrap.flags = axent::MediaFrameFlag::None;
    const auto afterWrap = bridge.Convert(sequenceAfterWrap);
    if (!beforeWrap || !afterWrap ||
        beforeWrap->stream.seqId != 0xFFFFFFFFU ||
        afterWrap->stream.seqId != 0U) {
        return fail("32-bit media sequence wrap should be preserved by the bridge");
    }
    if (!beforeWrap->isDiscontinuous() || afterWrap->isDiscontinuous()) {
        return fail("discontinuity should reflect only the explicit frame flag");
    }

    if (!nearcast::media::hasFlag(
            converted->stream.flags,
            nearcast::media::EncodedMediaChunkFlag::KeyFrame) ||
        !nearcast::media::hasFlag(
            converted->stream.flags,
            nearcast::media::EncodedMediaChunkFlag::Config) ||
        !nearcast::media::hasFlag(
            converted->stream.flags,
            nearcast::media::EncodedMediaChunkFlag::EndOfFrame)) {
        return fail("encoded chunk flags should be the authoritative media flag representation");
    }

    const auto unsupported = bridge.Convert(makeFrame(axent::MediaKind::Video, axent::MediaCodec::Opaque, 4097));
    if (unsupported) {
        return fail("Opaque video should drop");
    }

    const auto stats = bridge.Stats();
    if (stats.videoFrames != 6) {
        return fail("video frame count should include H264 and H265 variants");
    }
    if (stats.audioFrames != 3) {
        return fail("audio frame count should include AAC and wrapped PCM sequences");
    }
    if (stats.unsupportedCodecDrops != 1) {
        return fail("unsupported codec drops should be 1");
    }

    return 0;
}
