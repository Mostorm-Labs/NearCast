#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "axent/media/media_frame.hpp"
#include "media/EncodedMedia.h"

namespace nearcast::sources {

struct AxentMediaBridgeStats {
    std::uint64_t videoFrames = 0;
    std::uint64_t audioFrames = 0;
    std::uint64_t unsupportedKindDrops = 0;
    std::uint64_t unsupportedCodecDrops = 0;
};

struct AxentMediaPayload {
    nearcast::media::EncodedMediaKind kind = nearcast::media::EncodedMediaKind::Video;
    nearcast::media::EncodedMediaChunk stream;
    std::string codec;
    std::string deviceId;
    std::string sessionId;
    std::uint64_t generation = 0;
    std::uint64_t timestampUs = 0;
    bool keyFrame = false;
    bool config = false;
    bool discontinuity = false;
    bool endOfFrame = false;
};

class AxentMediaBridge {
public:
    std::optional<AxentMediaPayload> Convert(const axent::MediaFrame& frame);
    AxentMediaBridgeStats Stats() const;

private:
    AxentMediaBridgeStats stats_;
};

} // namespace nearcast::sources
