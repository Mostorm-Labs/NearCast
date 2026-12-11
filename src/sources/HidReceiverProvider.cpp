#include "sources/HidReceiverProvider.h"

#include "sources/AxentMediaBridge.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <future>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace nearcast::sources {
namespace {

using nearcast::media::EncodedMediaDescriptor;
using nearcast::media::EncodedMediaKind;
using nearcast::media::EncodedStreamKey;
using nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime;
using nearcast::media::gstreamer::presentation::HidUnifiedRouteStatus;
using nearcast::presentation::ReceiverBinding;
using nearcast::presentation::ReceiverFence;
using nearcast::presentation::RetentionAction;
using nearcast::presentation::SessionKey;

std::uint64_t monotonicNs()
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::uint32_t adtsSampleRate(const nearcast::media::EncodedMediaBytes& bytes)
{
    // Diagnostic only: never override the descriptor or decoder configuration.
    if (bytes.size() < 7 || bytes[0] != 0xff || (bytes[1] & 0xf6) != 0xf0) return 0;
    constexpr std::uint32_t rates[] = {96000, 88200, 64000, 48000, 44100, 32000,
        24000, 22050, 16000, 12000, 11025, 8000, 7350, 0, 0, 0};
    return rates[(bytes[2] >> 2) & 0x0f];
}

const char* codecName(axent::MediaCodec codec)
{
    switch (codec) {
    case axent::MediaCodec::H264: return "h264";
    case axent::MediaCodec::H265: return "h265";
    case axent::MediaCodec::Aac: return "aac";
    case axent::MediaCodec::Pcm: return "pcm";
    case axent::MediaCodec::Opaque: return "opaque";
    case axent::MediaCodec::Unknown:
    default: return "";
    }
}

EncodedMediaKind mediaKind(axent::MediaKind kind)
{
    return kind == axent::MediaKind::Audio
        ? EncodedMediaKind::Audio
        : EncodedMediaKind::Video;
}

EncodedStreamKey streamKey(const axent::StreamKey& key)
{
    return {key.session_id, key.stream_id, key.generation};
}

bool sameStreamKey(const EncodedStreamKey& lhs, const EncodedStreamKey& rhs)
{
    return lhs.sessionId == rhs.sessionId && lhs.streamId == rhs.streamId &&
        lhs.generation == rhs.generation;
}

EncodedMediaDescriptor descriptorFor(
    const axent::MediaStreamDescriptor& source,
    const HidReceiverProviderOptions& options)
{
    EncodedMediaDescriptor result;
    result.key = streamKey(source.key);
    result.deviceId = source.device_id;
    result.kind = mediaKind(source.kind);
    result.codec = codecName(source.codec);
    result.source = source.source.empty()
        ? (result.kind == EncodedMediaKind::Audio
            ? "wireless_cast_audio" : "wireless_cast_video")
        : source.source;
    result.transportFormat = source.transport_format;
    result.alignment = source.alignment;
    result.streamProfile = source.stream_profile.empty()
        ? (result.kind == EncodedMediaKind::Audio ? "media.audio" : "media.video")
        : source.stream_profile;
    result.cursorUnit = source.cursor_unit.empty() ? "timestampUs" : source.cursor_unit;
    result.sampleRate = source.sample_rate;
    result.channels = source.channels;
    result.width = source.width;
    result.height = source.height;
    result.frameRate = source.frame_rate;
    result.reorderDepth = source.reorder_depth;
    if (result.kind == EncodedMediaKind::Audio) {
        if (result.sampleRate == 0) result.sampleRate = options.defaultAudioSampleRate;
        if (result.channels == 0) result.channels = options.defaultAudioChannels;
    }
    return result;
}

bool sameSession(const SessionKey& lhs, const SessionKey& rhs)
{
    return lhs.id == rhs.id && lhs.generation == rhs.generation;
}

} // namespace

struct HidReceiverProvider::Impl {
    struct Projection;

    struct ProjectionSink final : axent::IMediaStreamSink {
        explicit ProjectionSink(std::weak_ptr<Projection> projection)
            : projection_(std::move(projection))
        {
        }

        void on_media_stream_event(axent::MediaStreamEvent event) override;
        void on_media_stream_frame(axent::MediaFrame frame) override;
        void on_media_delivery_event(axent::MediaDeliveryEvent) override {}

        std::weak_ptr<Projection> projection_;
    };

    struct Projection : std::enable_shared_from_this<Projection> {
        enum class ItemKind { StreamEvent, Frame, QuiescePresentation, RetirePresentation };
        struct Item {
            ItemKind kind = ItemKind::StreamEvent;
            axent::MediaStreamEvent event;
            axent::MediaFrame frame;
            std::size_t bytes = 0;
            std::shared_ptr<std::promise<bool>> completion;
            std::uint64_t arrivalNs = 0;
        };

        axent::AxentHost& host;
        std::shared_ptr<HidConcurrentPresentationRuntime> runtime;
        HidReceiverProviderOptions options;
        HidReceiverProjectionRequest request;
        axent::SessionLease lease;
        SessionKey session;
        ReceiverFence fence;
        AxentMediaBridge bridge;
        axent::MediaStreamSubscriptionPtr subscription;
        std::shared_ptr<ProjectionSink> sink;
        mutable std::mutex mutex;
        std::condition_variable wake;
        std::deque<Item> pending;
        std::size_t pendingEvents = 0;
        std::size_t pendingFrames = 0;
        std::size_t pendingBytes = 0;
        std::uint64_t droppedLifecycleEvents = 0;
        bool parked = false;
        bool retirementPending = false;
        std::uint64_t parkedFramesDropped = 0;
        std::uint64_t sourceRestarts = 0;
        std::uint64_t lifecycleEventsProcessed = 0;
        std::uint64_t videoCastGeneration = 0;
        bool hasRoutedVideo = false;
        std::optional<EncodedMediaDescriptor> restartVideoClosed;
        std::optional<EncodedMediaDescriptor> retiredAudio;
        std::optional<EncodedMediaDescriptor> restartAudio;
        bool videoPresentationQuiesced = false;
        bool audioPresentationQuiesced = false;
        std::optional<EncodedMediaDescriptor> videoDescriptor;
        std::optional<EncodedMediaDescriptor> audioDescriptor;
        bool stopping = false;
        std::thread worker;

        Projection(axent::AxentHost& hostValue,
                   std::shared_ptr<HidConcurrentPresentationRuntime> runtimeValue,
                   HidReceiverProviderOptions optionsValue,
                   HidReceiverProjectionRequest requestValue)
            : host(hostValue),
              runtime(std::move(runtimeValue)),
              options(optionsValue),
              request(std::move(requestValue))
        {
        }

        bool Start(std::uint64_t generation,
                   std::optional<axent::SessionLease> adoptedLease)
        {
            lease = adoptedLease.has_value()
                ? std::move(*adoptedLease)
                : host.acquire_session(request.acquire);
            if (!lease.acquired || lease.session_id.empty()) return false;

            const ReceiverBinding binding{
                "hid", "embedded-axent", lease.session_id, generation,
                request.inventoryKey.empty() ? lease.device_id : request.inventoryKey};
            fence = ReceiverFence{generation, 1, generation};
            const auto opened = runtime->OpenReceiverSession(binding, fence);
            if (!opened) {
                host.release_session(lease.session_id, "presentation-session-open-failed");
                lease = {};
                return false;
            }
            session = *opened;

            sink = std::make_shared<ProjectionSink>(weak_from_this());
            axent::MediaSubscriptionOptions subscriptionOptions;
            subscriptionOptions.delivery_mode = axent::MediaDeliveryMode::LatestDecodable;
            subscriptionOptions.dispatch = axent::MediaSubscriptionDispatch::Direct;
            subscriptionOptions.max_frames = options.maxPendingFrames;
            subscriptionOptions.max_bytes = options.maxPendingBytes;
            subscription = host.subscribe_media_stream(
                lease.session_id, sink, subscriptionOptions);
            if (!subscription) {
                runtime->CloseReceiverSession(session, fence);
                host.release_session(lease.session_id, "media-stream-subscription-failed");
                lease = {};
                return false;
            }
            worker = std::thread([self = shared_from_this()] { self->Run(); });
            return true;
        }

        void Enqueue(axent::MediaStreamEvent event)
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (stopping) return;
            if (options.maxPendingEvents == 0) {
                ++droppedLifecycleEvents;
                return;
            }
            while (pendingEvents >= options.maxPendingEvents) {
                const auto eventItem = std::find_if(
                    pending.begin(), pending.end(), [](const Item& item) {
                        return item.kind == ItemKind::StreamEvent;
                    });
                if (eventItem == pending.end()) break;
                pending.erase(eventItem);
                --pendingEvents;
                ++droppedLifecycleEvents;
            }
            pending.push_back(Item{
                ItemKind::StreamEvent, std::move(event), {}, 0, {}});
            ++pendingEvents;
            wake.notify_one();
        }

        void Enqueue(axent::MediaFrame frame)
        {
            const auto arrivalNs = monotonicNs();
            const auto bytes = frame.payload.size();
            std::lock_guard<std::mutex> lock(mutex);
            if (stopping || bytes > options.maxPendingBytes) return;
            if (parked || retirementPending) {
                ++parkedFramesDropped;
                return;
            }
            while ((pendingFrames >= options.maxPendingFrames ||
                    pendingBytes + bytes > options.maxPendingBytes) &&
                   !pending.empty()) {
                const auto frameItem = std::find_if(
                    pending.begin(), pending.end(), [](const Item& item) {
                        return item.kind == ItemKind::Frame;
                    });
                if (frameItem == pending.end()) return;
                --pendingFrames;
                pendingBytes -= frameItem->bytes;
                pending.erase(frameItem);
            }
            pending.push_back(Item{
                ItemKind::Frame, {}, std::move(frame), bytes, {}, arrivalNs});
            ++pendingFrames;
            pendingBytes += bytes;
            wake.notify_one();
        }

        void Run()
        {
            for (;;) {
                Item item;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    wake.wait(lock, [this] { return stopping || !pending.empty(); });
                    if (stopping && pending.empty()) return;
                    item = std::move(pending.front());
                    pending.pop_front();
                    if (item.kind == ItemKind::Frame) {
                        --pendingFrames;
                        pendingBytes -= item.bytes;
                    } else if (item.kind == ItemKind::StreamEvent) {
                        --pendingEvents;
                    }
                }
                if (item.kind == ItemKind::RetirePresentation) {
                    // The output was already withdrawn by FIFO/UI. Close the
                    // semantic receiver as well, but keep this lease/subscription
                    // to observe NT10 changes while NA20 remains connected.
                    runtime->CloseReceiverSession(session, fence);
                    restartVideoClosed.reset();
                    retiredAudio = audioDescriptor;
                    restartAudio.reset();
                    audioDescriptor.reset();
                    videoPresentationQuiesced = true;
                    audioPresentationQuiesced = true;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        session = {};
                        parked = true;
                        retirementPending = false;
                        hasRoutedVideo = false;
                    }
                    item.completion->set_value(true);
                    continue;
                }
                if (item.kind == ItemKind::QuiescePresentation) {
                    EndVideoCast();
                    videoPresentationQuiesced = true;
                    audioPresentationQuiesced = true;
                    const bool quiesced = runtime->QuiesceReceiverSession(session, fence);
                    if (item.completion) item.completion->set_value(quiesced);
                    continue;
                }
                if (item.kind == ItemKind::StreamEvent) {
                    ProcessLifecycle(item.event);
                    { std::lock_guard<std::mutex> lock(mutex); ++lifecycleEventsProcessed; }
                    continue;
                }
                if (item.frame.session_id != lease.session_id) continue;
                const auto payload = bridge.Convert(item.frame);
                if (!payload) continue;
                if (options.authorizePayload && !options.authorizePayload(*payload)) {
                    continue;
                }
                auto& descriptor = payload->kind == EncodedMediaKind::Audio
                    ? audioDescriptor : videoDescriptor;
                auto& quiesced = payload->kind == EncodedMediaKind::Audio
                    ? audioPresentationQuiesced : videoPresentationQuiesced;
                if (!descriptor || !sameStreamKey(descriptor->key, payload->stream.key)) {
                    continue;
                }
                if (quiesced) {
                    if (!runtime->OpenStream(session, fence, *descriptor)) {
                        continue;
                    }
                    quiesced = false;
                }
                const auto dispatchNs = monotonicNs();
                const auto queueAgeMs = (dispatchNs - item.arrivalNs) / 1'000'000;
                HidReceiverFrameTiming timing;
                const auto status = runtime->Submit(
                    session, fence, payload->kind, payload->stream,
                    item.arrivalNs, queueAgeMs,
                    options.observeFrameTiming ? &timing.submission : nullptr);
                // AXTP may open video before a sender supplies any frames.
                if (payload->kind == EncodedMediaKind::Video &&
                    status == HidUnifiedRouteStatus::Routed && !hasRoutedVideo) {
                    std::lock_guard<std::mutex> lock(mutex);
                    hasRoutedVideo = true;
                    ++videoCastGeneration;
                }
                if (options.observeFrameTiming) {
                    timing.kind = payload->kind;
                    timing.sessionId = session.id;
                    timing.trackGeneration = payload->stream.key.generation;
                    timing.sequence = payload->stream.seqId;
                    timing.sourceTimestampUs = payload->stream.sourceTimestampUs;
                    timing.arrivalNs = item.arrivalNs;
                    timing.dispatchNs = dispatchNs;
                    timing.queueAgeMs = queueAgeMs;
                    timing.submitDurationNs = monotonicNs() - dispatchNs;
                    timing.status = status;
                    if (payload->kind == EncodedMediaKind::Audio) {
                        timing.descriptorSampleRate = descriptor->sampleRate;
                        timing.adtsSampleRate = adtsSampleRate(payload->stream.data);
                    }
                    try {
                        options.observeFrameTiming(timing);
                    } catch (...) {
                        // A diagnostic sink cannot terminate media delivery.
                    }
                }
            }
        }

        void EndVideoCast()
        {
            if (!hasRoutedVideo) return;
            std::lock_guard<std::mutex> lock(mutex);
            hasRoutedVideo = false;
        }

        void ProcessLifecycle(const axent::MediaStreamEvent& event)
        {
            if (event.descriptor.key.session_id != lease.session_id ||
                (event.descriptor.kind != axent::MediaKind::Video &&
                 event.descriptor.kind != axent::MediaKind::Audio)) return;
            const auto kind = mediaKind(event.descriptor.kind);
            auto& descriptor = kind == EncodedMediaKind::Audio ? audioDescriptor : videoDescriptor;
            auto& quiesced = kind == EncodedMediaKind::Audio ? audioPresentationQuiesced : videoPresentationQuiesced;
            bool isParked;
            { std::lock_guard<std::mutex> lock(mutex); isParked = parked; }
            const bool videoSourceRecovery = kind == EncodedMediaKind::Video &&
                event.reason == axent::MediaStreamEventReason::SourceRecovery;
            if (isParked) {
                ObserveParkedLifecycle(event, kind, descriptor);
            } else if (event.kind == axent::MediaStreamEventKind::Opened) {
                auto incoming = descriptorFor(event.descriptor, options);
                // A fresh open also fences the previous cast when its close
                // was dropped by the bounded lifecycle queue.
                if (videoSourceRecovery && (!descriptor || freshAfter(incoming, *descriptor))) EndVideoCast();
                descriptor = std::move(incoming);
                if (!quiesced) runtime->OpenStream(session, fence, *descriptor);
            } else {
                const auto key = streamKey(event.descriptor.key);
                runtime->CloseStream(session, fence, kind, key);
                if (descriptor && sameStreamKey(descriptor->key, key)) {
                    if (videoSourceRecovery) EndVideoCast();
                    descriptor.reset();
                }
            }
        }

        static bool freshAfter(const EncodedMediaDescriptor& next,
                               const EncodedMediaDescriptor& previous)
        {
            // Generations are monotonic per physical stream ID, not across IDs.
            return next.key.sessionId == previous.key.sessionId &&
                next.source == previous.source && next.key.streamId != 0 &&
                next.key.generation != 0 &&
                (next.key.streamId != previous.key.streamId ||
                 next.key.generation > previous.key.generation);
        }

        void ObserveParkedLifecycle(const axent::MediaStreamEvent& event,
                                    EncodedMediaKind kind,
                                    std::optional<EncodedMediaDescriptor>& descriptor)
        {
            const auto incoming = descriptorFor(event.descriptor, options);
            const bool sourceRecovery = event.reason == axent::MediaStreamEventReason::SourceRecovery;
            if (event.kind == axent::MediaStreamEventKind::Closed) {
                if (kind == EncodedMediaKind::Video && descriptor &&
                    sameStreamKey(descriptor->key, incoming.key)) {
                    if (sourceRecovery) restartVideoClosed = *descriptor;
                    else restartVideoClosed.reset();
                    descriptor.reset();
                }
                if (kind == EncodedMediaKind::Audio && restartAudio &&
                    sameStreamKey(restartAudio->key, incoming.key)) restartAudio.reset();
                return;
            }
            if (kind == EncodedMediaKind::Audio) {
                if (sourceRecovery && (!retiredAudio || freshAfter(incoming, *retiredAudio))) {
                    restartAudio = incoming;
                }
                return; // Audio alone never re-admits a video presentation.
            }
            const bool restart = sourceRecovery && restartVideoClosed &&
                freshAfter(incoming, *restartVideoClosed);
            // Do not regress the observed identity on a duplicate/stale open.
            if (!descriptor || freshAfter(incoming, *descriptor)) descriptor = incoming;
            restartVideoClosed.reset();
            if (!restart) return;
            const ReceiverBinding binding{"hid", "embedded-axent", lease.session_id,
                fence.receiverGeneration,
                request.inventoryKey.empty() ? lease.device_id : request.inventoryKey};
            const auto opened = runtime->OpenReceiverSession(binding, fence);
            if (!opened) return;
            if (!runtime->OpenStream(*opened, fence, incoming)) {
                runtime->CloseReceiverSession(*opened, fence);
                return;
            }
            videoDescriptor = incoming;
            audioDescriptor = restartAudio;
            if (audioDescriptor) runtime->OpenStream(*opened, fence, *audioDescriptor);
            videoPresentationQuiesced = false;
            audioPresentationQuiesced = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                session = *opened;
                parked = false;
                ++sourceRestarts;
            }
        }

        bool RetirePresentation(const SessionKey& expected)
        {
            auto completion = std::make_shared<std::promise<bool>>();
            auto result = completion->get_future();
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (stopping || parked || retirementPending || !sameSession(session, expected)) return false;
                retirementPending = true;
                for (auto item = pending.begin(); item != pending.end();) {
                    if (item->kind != ItemKind::Frame) { ++item; continue; }
                    --pendingFrames;
                    pendingBytes -= item->bytes;
                    ++parkedFramesDropped;
                    item = pending.erase(item);
                }
                pending.push_back(Item{ItemKind::RetirePresentation, {}, {}, 0, completion});
            }
            wake.notify_one();
            return result.get();
        }

        bool QuiescePresentation()
        {
            auto completion = std::make_shared<std::promise<bool>>();
            auto result = completion->get_future();
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (stopping) return false;
                for (auto item = pending.begin(); item != pending.end();) {
                    if (item->kind != ItemKind::Frame) {
                        ++item;
                        continue;
                    }
                    --pendingFrames;
                    pendingBytes -= item->bytes;
                    item = pending.erase(item);
                }
                pending.push_back(Item{
                    ItemKind::QuiescePresentation, {}, {}, 0, completion});
            }
            wake.notify_one();
            return result.get();
        }

        void Stop(std::string reason)
        {
            auto oldSubscription = std::move(subscription);
            if (oldSubscription) oldSubscription->cancel();
            {
                std::lock_guard<std::mutex> lock(mutex);
                stopping = true;
                pending.clear();
                pendingEvents = 0;
                pendingFrames = 0;
                pendingBytes = 0;
            }
            wake.notify_all();
            if (worker.joinable()) worker.join();
            if (!session.id.empty()) runtime->CloseReceiverSession(session, fence);
            if (lease.acquired && !lease.session_id.empty()) {
                host.release_session(lease.session_id, reason);
            }
            sink.reset();
            lease = {};
            session = {};
        }

        HidReceiverProjectionSnapshot Snapshot() const
        {
            std::lock_guard<std::mutex> lock(mutex);
            return {request.inventoryKey, lease.device_id, lease.session_id, session, fence,
                    droppedLifecycleEvents, parked, parkedFramesDropped, sourceRestarts, lifecycleEventsProcessed,
                    hasRoutedVideo ? videoCastGeneration : 0, std::nullopt, {}};
        }
    };

    axent::AxentHost& host;
    std::shared_ptr<HidConcurrentPresentationRuntime> runtime;
    HidReceiverProviderOptions options;
    mutable std::mutex operationMutex;
    mutable std::mutex mutex;
    std::map<std::string, std::shared_ptr<Projection>> projections;
    std::map<std::string, std::uint64_t> generations;
    bool stopped = false;

    Impl(axent::AxentHost& hostValue,
         std::shared_ptr<HidConcurrentPresentationRuntime> runtimeValue,
         HidReceiverProviderOptions optionsValue)
        : host(hostValue), runtime(std::move(runtimeValue)), options(optionsValue)
    {
    }

    std::shared_ptr<Projection> RemoveExact(const SessionKey& session)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto found = std::find_if(
            projections.begin(), projections.end(), [&](const auto& entry) {
                return sameSession(entry.second->Snapshot().presentationSession, session);
            });
        if (found == projections.end()) return {};
        auto result = std::move(found->second);
        projections.erase(found);
        return result;
    }
};

void HidReceiverProvider::Impl::ProjectionSink::on_media_stream_event(
    axent::MediaStreamEvent event)
{
    if (auto projection = projection_.lock()) projection->Enqueue(std::move(event));
}

void HidReceiverProvider::Impl::ProjectionSink::on_media_stream_frame(
    axent::MediaFrame frame)
{
    if (auto projection = projection_.lock()) projection->Enqueue(std::move(frame));
}

HidReceiverProvider::HidReceiverProvider(
    axent::AxentHost& host,
    std::shared_ptr<HidConcurrentPresentationRuntime> runtime,
    HidReceiverProviderOptions options)
    : impl_(std::make_unique<Impl>(host, std::move(runtime), options))
{
}

HidReceiverProvider::~HidReceiverProvider()
{
    Stop();
}

bool HidReceiverProvider::Reconcile(
    const std::vector<HidReceiverProjectionRequest>& requests,
    std::optional<axent::SessionLease> adoptedLease)
{
    std::lock_guard<std::mutex> operationLock(impl_->operationMutex);
    std::map<std::string, HidReceiverProjectionRequest> desired;
    for (const auto& request : requests) {
        if (request.inventoryKey.empty() || request.acquire.device_id.empty() ||
            !request.acquire.media || !desired.emplace(request.inventoryKey, request).second) {
            return false;
        }
    }

    std::vector<std::shared_ptr<Impl::Projection>> removed;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->stopped || !impl_->runtime) return false;
        for (auto current = impl_->projections.begin(); current != impl_->projections.end();) {
            const auto wanted = desired.find(current->first);
            if (wanted == desired.end() ||
                wanted->second.acquire.device_id != current->second->lease.device_id) {
                removed.push_back(std::move(current->second));
                current = impl_->projections.erase(current);
            } else {
                desired.erase(wanted);
                ++current;
            }
        }
    }
    for (auto& projection : removed) projection->Stop("receiver-reconcile-remove");

    bool complete = true;
    for (auto& entry : desired) {
        std::uint64_t generation = 0;
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            auto& stored = impl_->generations[entry.first];
            const auto requested = entry.second.receiverGeneration == 0
                ? std::uint64_t{1} : entry.second.receiverGeneration;
            stored = std::max(stored + 1, requested);
            generation = stored;
        }
        auto projection = std::make_shared<Impl::Projection>(
            impl_->host, impl_->runtime, impl_->options, entry.second);
        std::optional<axent::SessionLease> projectionLease;
        if (adoptedLease.has_value() &&
            adoptedLease->device_id == entry.second.acquire.device_id) {
            projectionLease = std::move(adoptedLease);
            adoptedLease.reset();
        }
        if (!projection->Start(generation, std::move(projectionLease))) {
            complete = false;
            continue;
        }
        bool inserted = false;
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            if (!impl_->stopped) {
                inserted = impl_->projections.emplace(entry.first, projection).second;
            }
        }
        if (!inserted) {
            projection->Stop("receiver-reconcile-race");
            complete = false;
        }
    }
    return complete;
}

bool HidReceiverProvider::ApplyRetentionRequest(
    const nearcast::presentation::RetentionRequest& request)
{
    if (request.action != RetentionAction::Disconnect) return false;
    std::lock_guard<std::mutex> operationLock(impl_->operationMutex);
    if (impl_->options.observeSourceRestartAfterRetire) {
        std::shared_ptr<Impl::Projection> target;
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            for (const auto& entry : impl_->projections) {
                if (sameSession(entry.second->Snapshot().presentationSession, request.session)) {
                    target = entry.second;
                    break;
                }
            }
        }
        return target && target->RetirePresentation(request.session);
    }
    auto projection = impl_->RemoveExact(request.session);
    if (!projection) return false;
    projection->Stop("presentation-retention-disconnect");
    return true;
}

void HidReceiverProvider::DrainRetentionRequests()
{
    const auto requests = impl_->runtime
        ? impl_->runtime->TakeRetentionRequests()
        : std::vector<nearcast::presentation::RetentionRequest>{};
    for (const auto& request : requests) {
        ApplyRetentionRequest(request);
    }
}

bool HidReceiverProvider::QuiescePresentation()
{
    std::lock_guard<std::mutex> operationLock(impl_->operationMutex);
    std::vector<std::shared_ptr<Impl::Projection>> projections;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->stopped || !impl_->runtime) return false;
        projections.reserve(impl_->projections.size());
        for (const auto& entry : impl_->projections) {
            projections.push_back(entry.second);
        }
    }
    bool complete = true;
    for (const auto& projection : projections) {
        complete = projection->QuiescePresentation() && complete;
    }
    return complete;
}

void HidReceiverProvider::Stop()
{
    std::lock_guard<std::mutex> operationLock(impl_->operationMutex);
    std::vector<std::shared_ptr<Impl::Projection>> projections;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->stopped) return;
        impl_->stopped = true;
        for (auto& entry : impl_->projections) {
            projections.push_back(std::move(entry.second));
        }
        impl_->projections.clear();
    }
    for (auto& projection : projections) projection->Stop("receiver-provider-stop");
}

HidReceiverProviderSnapshot HidReceiverProvider::Snapshot() const
{
    HidReceiverProviderSnapshot result;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    result.projections.reserve(impl_->projections.size());
    for (const auto& entry : impl_->projections) {
        auto projection = entry.second->Snapshot();
        result.droppedLifecycleEvents += projection.droppedLifecycleEvents;
        if (projection.awaitingSourceRestart) result.parkedProjections.push_back(std::move(projection));
        else result.projections.push_back(std::move(projection));
    }
    result.activeProjectionCount = result.projections.size();
    return result;
}

} // namespace nearcast::sources
