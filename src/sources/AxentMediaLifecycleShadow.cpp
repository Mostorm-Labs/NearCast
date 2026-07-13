#include "sources/AxentMediaLifecycleShadow.h"

#include <algorithm>
#include <tuple>

namespace nearcast::sources {

bool AxentMediaLifecycleShadow::StreamKeyLess::operator()(
    const axent::StreamKey& lhs,
    const axent::StreamKey& rhs) const
{
    return std::tie(lhs.session_id, lhs.stream_id, lhs.generation) <
        std::tie(rhs.session_id, rhs.stream_id, rhs.generation);
}

void AxentMediaLifecycleShadow::on_media_stream_event(axent::MediaStreamEvent event)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto stream_id = event.descriptor.key.stream_id;
    const auto active = active_streams_.find(stream_id);

    if (event.kind == axent::MediaStreamEventKind::Opened) {
        ++stats_.openedEvents;
        if (active != active_streams_.end() &&
            active->second.key == event.descriptor.key) {
            ++stats_.duplicateOpenedEvents;
            return;
        }
        active_streams_[stream_id] = std::move(event.descriptor);
        return;
    }

    ++stats_.closedEvents;
    if (active == active_streams_.end()) {
        ++stats_.unknownClosedEvents;
        return;
    }
    if (active->second.key != event.descriptor.key) {
        ++stats_.staleClosedEvents;
        return;
    }
    active_streams_.erase(active);
}

void AxentMediaLifecycleShadow::on_media_stream_frame(axent::MediaFrame frame)
{
    std::lock_guard<std::mutex> lock(mutex_);
    observe_frame_locked(frame, FramePath::Contract);
}

void AxentMediaLifecycleShadow::on_media_delivery_event(axent::MediaDeliveryEvent event)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (event.kind == axent::MediaDeliveryEventKind::DeliveryDropped) {
        ++stats_.deliveryDropEvents;
        // Axent reports cumulative subscription-lifetime values. Retain their
        // high-water marks instead of summing successive notifications.
        stats_.droppedFrames = std::max(stats_.droppedFrames, event.dropped_frames);
        stats_.droppedBytes = std::max(stats_.droppedBytes, event.dropped_bytes);
        return;
    }
    if (!active_streams_.empty()) {
        ++stats_.subscriptionClosedWithActiveStreams;
    }
    ++stats_.subscriptionClosedEvents;
}

void AxentMediaLifecycleShadow::observe_legacy_frame(const axent::MediaFrame& frame)
{
    std::lock_guard<std::mutex> lock(mutex_);
    observe_frame_locked(frame, FramePath::Legacy);
}

AxentMediaLifecycleShadowStats AxentMediaLifecycleShadow::stats() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto snapshot = stats_;
    snapshot.activeStreams = active_streams_.size();
    snapshot.frameCountMismatchKeys = frame_count_mismatch_keys_locked();
    return snapshot;
}

std::vector<axent::MediaStreamDescriptor>
AxentMediaLifecycleShadow::active_descriptors() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<axent::MediaStreamDescriptor> descriptors;
    descriptors.reserve(active_streams_.size());
    for (const auto& entry : active_streams_) {
        descriptors.push_back(entry.second);
    }
    return descriptors;
}

void AxentMediaLifecycleShadow::observe_frame_locked(
    const axent::MediaFrame& frame,
    FramePath path)
{
    const auto key = axent::stream_key(frame);
    auto& frames_by_key = path == FramePath::Contract
        ? contract_frames_by_key_
        : legacy_frames_by_key_;
    ++frames_by_key[key];

    std::uint64_t* total = nullptr;
    std::uint64_t* matched = nullptr;
    std::uint64_t* unbound = nullptr;
    std::uint64_t* without_descriptor = nullptr;
    std::uint64_t* stale = nullptr;
    std::uint64_t* kind_codec_mismatch = nullptr;
    if (path == FramePath::Contract) {
        total = &stats_.contractFrames;
        matched = &stats_.contractMatchedFrames;
        unbound = &stats_.contractUnboundFrames;
        without_descriptor = &stats_.contractFramesWithoutDescriptor;
        stale = &stats_.contractStaleFrames;
        kind_codec_mismatch = &stats_.contractKindCodecMismatches;
    } else {
        total = &stats_.legacyFrames;
        matched = &stats_.legacyMatchedFrames;
        unbound = &stats_.legacyUnboundFrames;
        without_descriptor = &stats_.legacyFramesWithoutDescriptor;
        stale = &stats_.legacyStaleFrames;
        kind_codec_mismatch = &stats_.legacyKindCodecMismatches;
    }

    ++*total;
    if (key.session_id.empty() || key.stream_id == 0 || key.generation == 0) {
        ++*unbound;
        return;
    }

    const auto active = active_streams_.find(key.stream_id);
    if (active == active_streams_.end()) {
        ++*without_descriptor;
        return;
    }
    if (active->second.key != key) {
        ++*stale;
        return;
    }

    ++*matched;
    if (active->second.kind != frame.kind || active->second.codec != frame.codec) {
        ++*kind_codec_mismatch;
    }
}

std::size_t AxentMediaLifecycleShadow::frame_count_mismatch_keys_locked() const
{
    std::size_t mismatches = 0;
    for (const auto& entry : contract_frames_by_key_) {
        const auto legacy = legacy_frames_by_key_.find(entry.first);
        if (legacy == legacy_frames_by_key_.end() || legacy->second != entry.second) {
            ++mismatches;
        }
    }
    for (const auto& entry : legacy_frames_by_key_) {
        if (contract_frames_by_key_.find(entry.first) == contract_frames_by_key_.end()) {
            ++mismatches;
        }
    }
    return mismatches;
}

} // namespace nearcast::sources
