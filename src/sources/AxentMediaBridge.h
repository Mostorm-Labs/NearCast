#pragma once

#include <cstdint>
#include <atomic>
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
    std::uint64_t timestampUs = 0;

    bool isKeyFrame() const;
    bool isConfig() const;
    bool isDiscontinuous() const;
    bool isEndOfFrame() const;
};

class AxentMediaBridge {
public:
    std::optional<AxentMediaPayload> Convert(const axent::MediaFrame& frame);
    AxentMediaBridgeStats Stats() const;

private:
    // Media conversion runs on Axent's dispatcher while diagnostics are
    // sampled by the product/stats thread. Keep these counters independent of
    // either owner's mutex so a stats read can never back-pressure ingress.
    std::atomic<std::uint64_t> videoFrames_{0};
    std::atomic<std::uint64_t> audioFrames_{0};
    std::atomic<std::uint64_t> unsupportedKindDrops_{0};
    std::atomic<std::uint64_t> unsupportedCodecDrops_{0};
};

} // namespace nearcast::sources
