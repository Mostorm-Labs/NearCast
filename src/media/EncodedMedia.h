#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nearcast::media {

using EncodedMediaByte = std::uint8_t;
using EncodedMediaBytes = std::vector<EncodedMediaByte>;
using EncodedMediaLogFn = std::function<void(std::string_view)>;

enum class EncodedMediaKind {
    Video,
    Audio,
};

enum class EncodedMediaChunkFlag : std::uint32_t {
    None = 0,
    KeyFrame = 1U << 0U,
    Config = 1U << 1U,
    Discontinuity = 1U << 2U,
    EndOfFrame = 1U << 3U,
};

constexpr EncodedMediaChunkFlag operator|(EncodedMediaChunkFlag lhs, EncodedMediaChunkFlag rhs)
{
    return static_cast<EncodedMediaChunkFlag>(
        static_cast<std::uint32_t>(lhs) | static_cast<std::uint32_t>(rhs));
}

constexpr EncodedMediaChunkFlag& operator|=(EncodedMediaChunkFlag& lhs, EncodedMediaChunkFlag rhs)
{
    lhs = lhs | rhs;
    return lhs;
}

constexpr bool hasFlag(EncodedMediaChunkFlag value, EncodedMediaChunkFlag flag)
{
    return (static_cast<std::uint32_t>(value) & static_cast<std::uint32_t>(flag)) != 0;
}

struct EncodedStreamKey {
    std::string sessionId;
    std::uint32_t streamId = 0;
    std::uint64_t generation = 0;
};

struct EncodedMediaChunk {
    EncodedStreamKey key;
    std::uint32_t seqId = 0;
    std::uint64_t cursor = 0;
    EncodedMediaChunkFlag flags = EncodedMediaChunkFlag::None;
    EncodedMediaBytes data;
    // Internal media-time view of the source/device sampling timestamp copied
    // from the frame. This is not a second wire timestamp; keeping a named
    // internal field prevents scheduling code from depending on
    // cursor/transport semantics.
    std::uint64_t sourceTimestampUs = 0;
    // A zero device timestamp is valid at the beginning of a source clock;
    // this bit disambiguates it from old DTOs which had no timestamp field.
    bool sourceTimestampValid = false;
};

struct EncodedMediaDescriptor {
    EncodedStreamKey key;
    std::string deviceId;
    EncodedMediaKind kind = EncodedMediaKind::Video;
    std::string codec;
    std::string source;
    std::string transportFormat;
    std::string streamProfile;
    std::string cursorUnit;
    std::uint32_t sampleRate = 0;
    std::uint32_t channels = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    // Negotiated source encoder frame rate.  This is an internal copy of the
    // lifecycle descriptor value (not a new wire field); the GStreamer
    // backend uses it to keep h264parse/decoder caps aligned with the source
    // stream.  Zero means that the peer did not publish a value.
    std::uint32_t frameRate = 0;
};

} // namespace nearcast::media
