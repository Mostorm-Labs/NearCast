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

struct EncodedStreamKey {
    std::string sessionId;
    std::uint32_t streamId = 0;
    std::uint64_t generation = 0;
};

struct EncodedMediaChunk {
    std::uint32_t streamId = 0;
    std::uint32_t seqId = 0;
    std::uint64_t cursor = 0;
    EncodedMediaBytes data;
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
};

} // namespace nearcast::media
