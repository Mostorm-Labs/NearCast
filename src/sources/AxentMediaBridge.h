#pragma once

#include <cstdint>
#include <optional>

#include "axent/media/media_frame.hpp"
#include "profiles/media/media_host.hpp"

namespace nearcast::sources {

struct AxentMediaBridgeStats {
    std::uint64_t videoFrames = 0;
    std::uint64_t audioFrames = 0;
    std::uint64_t unsupportedKindDrops = 0;
    std::uint64_t unsupportedCodecDrops = 0;
};

struct AxentMediaPayload {
    axtp::mediahost::MediaKind kind = axtp::mediahost::MediaKind::Video;
    axtp::StreamPayload stream;
};

class AxentMediaBridge {
public:
    std::optional<AxentMediaPayload> Convert(const axent::MediaFrame& frame);
    AxentMediaBridgeStats Stats() const;

private:
    AxentMediaBridgeStats stats_;
};

} // namespace nearcast::sources
