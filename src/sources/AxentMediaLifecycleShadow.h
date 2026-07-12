#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

#include "axent/media/media_subscription.hpp"

namespace nearcast::sources {

struct AxentMediaLifecycleShadowStats {
    std::uint64_t openedEvents = 0;
    std::uint64_t closedEvents = 0;
    std::uint64_t duplicateOpenedEvents = 0;
    std::uint64_t unknownClosedEvents = 0;
    std::uint64_t staleClosedEvents = 0;
    std::uint64_t contractFrames = 0;
    std::uint64_t legacyFrames = 0;
    std::uint64_t contractMatchedFrames = 0;
    std::uint64_t legacyMatchedFrames = 0;
    std::uint64_t contractUnboundFrames = 0;
    std::uint64_t legacyUnboundFrames = 0;
    std::uint64_t contractFramesWithoutDescriptor = 0;
    std::uint64_t legacyFramesWithoutDescriptor = 0;
    std::uint64_t contractStaleFrames = 0;
    std::uint64_t legacyStaleFrames = 0;
    std::uint64_t contractKindCodecMismatches = 0;
    std::uint64_t legacyKindCodecMismatches = 0;
    std::uint64_t deliveryDropEvents = 0;
    std::uint64_t droppedFrames = 0;
    std::uint64_t droppedBytes = 0;
    std::uint64_t subscriptionClosedEvents = 0;
    std::uint64_t subscriptionClosedWithActiveStreams = 0;
    std::size_t activeStreams = 0;
    std::size_t frameCountMismatchKeys = 0;
};

class AxentMediaLifecycleShadow final : public axent::IMediaStreamSink {
public:
    void on_media_stream_event(axent::MediaStreamEvent event) override;
    void on_media_stream_frame(axent::MediaFrame frame) override;
    void on_media_delivery_event(axent::MediaDeliveryEvent event) override;

    void observe_legacy_frame(const axent::MediaFrame& frame);
    AxentMediaLifecycleShadowStats stats() const;
    std::vector<axent::MediaStreamDescriptor> active_descriptors() const;

private:
    struct StreamKeyLess {
        bool operator()(const axent::StreamKey& lhs, const axent::StreamKey& rhs) const;
    };

    enum class FramePath {
        Contract,
        Legacy,
    };

    void observe_frame_locked(const axent::MediaFrame& frame, FramePath path);
    std::size_t frame_count_mismatch_keys_locked() const;

    mutable std::mutex mutex_;
    std::map<std::uint32_t, axent::MediaStreamDescriptor> active_streams_;
    std::map<axent::StreamKey, std::uint64_t, StreamKeyLess> contract_frames_by_key_;
    std::map<axent::StreamKey, std::uint64_t, StreamKeyLess> legacy_frames_by_key_;
    AxentMediaLifecycleShadowStats stats_;
};

} // namespace nearcast::sources
