#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "axent/host/axent_host.hpp"
#include "sources/AxentMediaLifecycleShadow.h"

namespace {

void require(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

axent::MediaStreamDescriptor make_video_descriptor(
    const axent::SessionLease& lease,
    std::uint32_t stream_id,
    std::uint64_t generation)
{
    axent::MediaStreamDescriptor descriptor;
    descriptor.key = {lease.session_id, stream_id, generation};
    descriptor.device_id = lease.device_id;
    descriptor.kind = axent::MediaKind::Video;
    descriptor.codec = axent::MediaCodec::H264;
    descriptor.source = "wireless_cast_video";
    descriptor.transport_format = "annexb";
    descriptor.stream_profile = "media.video";
    descriptor.cursor_unit = "timestampUs";
    return descriptor;
}

axent::MediaFrame make_video_frame(
    const axent::SessionLease& lease,
    std::uint32_t stream_id,
    std::uint64_t generation,
    std::uint64_t sequence_id)
{
    axent::MediaFrame frame;
    frame.session_id = lease.session_id;
    frame.device_id = lease.device_id;
    frame.stream_id = stream_id;
    frame.kind = axent::MediaKind::Video;
    frame.codec = axent::MediaCodec::H264;
    frame.sequence_id = sequence_id;
    frame.cursor = sequence_id * 33333;
    frame.timestamp_us = frame.cursor;
    frame.flags = axent::MediaFrameFlag::EndOfFrame;
    frame.payload = {0x00, 0x00, 0x01, 0x41};
    frame.generation = generation;
    return frame;
}

} // namespace

int main()
{
    axent::AxentHost host;
    axent::AxentHostOptions options;
    options.enable_mock_adapter = true;
    options.enable_axtp_adapter = false;
    require(host.start(options), "AxentHost should start with its mock adapter");

    axent::SessionAcquireRequest request;
    request.client_id = "nearcast-shadow-test";
    request.device_id = "mock-device-001";
    request.media = true;
    const auto lease = host.acquire_session(request);
    require(lease.acquired && lease.media,
            "shadow test should acquire a media session");

    constexpr std::uint32_t stream_id = 0x1001;
    const auto generation_one = make_video_descriptor(lease, stream_id, 1);
    require(host.publish_media_stream_event(
                lease.session_id,
                {axent::MediaStreamEventKind::Opened, generation_one}),
            "provider should open generation one before shadow subscription");

    auto shadow = std::make_shared<nearcast::sources::AxentMediaLifecycleShadow>();
    auto subscription = host.subscribe_media_stream(lease.session_id, shadow);
    require(subscription != nullptr,
            "late shadow subscription should be created");

    auto stats = shadow->stats();
    require(stats.openedEvents == 1 && stats.activeStreams == 1,
            "late subscription should replay the active Opened descriptor");
    auto active = shadow->active_descriptors();
    require(active.size() == 1 && active.front().key == generation_one.key &&
                active.front().device_id == lease.device_id &&
                active.front().kind == axent::MediaKind::Video &&
                active.front().codec == axent::MediaCodec::H264,
            "snapshot should preserve the canonical descriptor and full StreamKey");

    const auto first_frame = make_video_frame(lease, stream_id, 1, 1);
    require(host.publish_media_frame(lease.session_id, first_frame),
            "generation-one contract frame should publish");
    shadow->observe_legacy_frame(first_frame);
    stats = shadow->stats();
    require(stats.contractFrames == 1 && stats.legacyFrames == 1 &&
                stats.contractMatchedFrames == 1 &&
                stats.legacyMatchedFrames == 1 &&
                stats.frameCountMismatchKeys == 0,
            "contract and legacy paths should match generation-one frame counts");

    require(host.publish_media_stream_event(
                lease.session_id,
                {axent::MediaStreamEventKind::Closed, generation_one}),
            "provider should close generation one");
    const auto generation_two = make_video_descriptor(lease, stream_id, 2);
    require(host.publish_media_stream_event(
                lease.session_id,
                {axent::MediaStreamEventKind::Opened, generation_two}),
            "provider should reopen the same stream id as generation two");

    shadow->on_media_stream_event(
        {axent::MediaStreamEventKind::Opened, generation_two});
    shadow->on_media_stream_event(
        {axent::MediaStreamEventKind::Closed, generation_one});
    auto unknown_close = generation_one;
    unknown_close.key.stream_id = 0x9001;
    shadow->on_media_stream_event(
        {axent::MediaStreamEventKind::Closed, unknown_close});

    stats = shadow->stats();
    active = shadow->active_descriptors();
    require(stats.openedEvents == 3 && stats.duplicateOpenedEvents == 1 &&
                stats.closedEvents == 3 && stats.staleClosedEvents == 1 &&
                stats.unknownClosedEvents == 1 && stats.activeStreams == 1,
            "shadow should classify duplicate, stale, and unknown lifecycle events");
    require(active.size() == 1 && active.front().key == generation_two.key,
            "stale generation-one close must not remove generation two");

    shadow->on_media_stream_frame(first_frame);
    shadow->observe_legacy_frame(first_frame);
    shadow->observe_legacy_frame(first_frame);

    auto unbound = make_video_frame(lease, 0x2001, 0, 1);
    shadow->on_media_stream_frame(unbound);
    shadow->observe_legacy_frame(unbound);

    auto without_descriptor = make_video_frame(lease, 0x2002, 1, 1);
    shadow->on_media_stream_frame(without_descriptor);
    shadow->observe_legacy_frame(without_descriptor);

    const auto second_frame = make_video_frame(lease, stream_id, 2, 2);
    require(host.publish_media_frame(lease.session_id, second_frame),
            "generation-two contract frame should publish");
    shadow->observe_legacy_frame(second_frame);

    auto kind_codec_mismatch = second_frame;
    kind_codec_mismatch.sequence_id = 3;
    kind_codec_mismatch.kind = axent::MediaKind::Audio;
    kind_codec_mismatch.codec = axent::MediaCodec::Aac;
    require(host.publish_media_frame(lease.session_id, kind_codec_mismatch),
            "descriptor-key-matched mismatch frame should reach the observer");
    shadow->observe_legacy_frame(kind_codec_mismatch);

    constexpr int worker_count = 4;
    constexpr int frames_per_worker = 25;
    std::vector<std::thread> workers;
    workers.reserve(worker_count);
    for (int worker = 0; worker < worker_count; ++worker) {
        workers.emplace_back([shadow, second_frame, worker, frames_per_worker]() mutable {
            auto concurrent_frame = second_frame;
            for (int frame_index = 0; frame_index < frames_per_worker; ++frame_index) {
                concurrent_frame.sequence_id = static_cast<std::uint64_t>(
                    1000 + worker * frames_per_worker + frame_index);
                shadow->on_media_stream_frame(concurrent_frame);
                shadow->observe_legacy_frame(concurrent_frame);
                (void)shadow->stats();
                (void)shadow->active_descriptors();
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }

    stats = shadow->stats();
    require(stats.contractFrames == 106 && stats.legacyFrames == 107,
            "thread-safe observer should retain all contract and legacy frames");
    require(stats.contractMatchedFrames == 103 &&
                stats.legacyMatchedFrames == 103 &&
                stats.contractUnboundFrames == 1 &&
                stats.legacyUnboundFrames == 1 &&
                stats.contractFramesWithoutDescriptor == 1 &&
                stats.legacyFramesWithoutDescriptor == 1 &&
                stats.contractStaleFrames == 1 &&
                stats.legacyStaleFrames == 2 &&
                stats.contractKindCodecMismatches == 1 &&
                stats.legacyKindCodecMismatches == 1,
            "shadow should classify both frame paths without changing active state");
    require(stats.frameCountMismatchKeys == 1,
            "one extra stale legacy frame should produce one per-key count mismatch");
    active = shadow->active_descriptors();
    require(active.size() == 1 && active.front().key == generation_two.key,
            "stale and diagnostic frames must not pollute the active descriptor");

    shadow->on_media_delivery_event(
        {axent::MediaDeliveryEventKind::DeliveryDropped, 2, 20});
    shadow->on_media_delivery_event(
        {axent::MediaDeliveryEventKind::DeliveryDropped, 5, 50});
    stats = shadow->stats();
    require(stats.deliveryDropEvents == 2 && stats.droppedFrames == 5 &&
                stats.droppedBytes == 50,
            "drop statistics should retain cumulative values rather than sum events");

    const auto contract_frames_before_release = stats.contractFrames;
    host.release_session(lease.session_id, "shadow test complete");
    stats = shadow->stats();
    require(stats.closedEvents == 4 && stats.activeStreams == 0 &&
                stats.subscriptionClosedEvents == 1 &&
                stats.subscriptionClosedWithActiveStreams == 0,
            "release should deliver active Closed events before SubscriptionClosed");

    auto after_release = second_frame;
    after_release.sequence_id = 9999;
    (void)host.publish_media_frame(lease.session_id, after_release);
    require(shadow->stats().contractFrames == contract_frames_before_release,
            "no contract callback should start after release returns");

    subscription->cancel();
    host.stop();
    return 0;
}
