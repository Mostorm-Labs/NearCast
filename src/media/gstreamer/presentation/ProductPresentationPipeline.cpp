#include "media/gstreamer/presentation/ProductPresentationPipeline.h"

#include "presentation/PipelineTimeAdapter.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>

#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
#include <gst/app/gstappsrc.h>
#include <gst/audio/gstaudiobasesink.h>
#include <gst/gst.h>
#endif

namespace nearcast::media::gstreamer::presentation {

namespace {

std::atomic<std::uint64_t> gPipelineId{0};
std::atomic<std::uint64_t> gGraphThreadId{0};

class SerializedGraphControl
{
  public:
    SerializedGraphControl() : thread_([this]() { Run(); })
    {
        std::unique_lock<std::mutex> lock(mutex_);
        started_.wait(lock, [this]() { return token_ != 0; });
    }

    ~SerializedGraphControl()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        work_.notify_all();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    template <typename Function> auto Invoke(Function function) -> std::future<decltype(function())>
    {
        using Result = decltype(function());
        auto task = std::make_shared<std::packaged_task<Result()>>(std::move(function));
        auto future = task->get_future();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            tasks_.emplace_back([task]() { (*task)(); });
        }
        work_.notify_one();
        return future;
    }

    std::uint64_t Token() const noexcept { return token_; }

  private:
    void Run()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            token_ = ++gGraphThreadId;
        }
        started_.notify_all();
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                work_.wait(lock, [this]() { return stopping_ || !tasks_.empty(); });
                if (stopping_ && tasks_.empty()) {
                    return;
                }
                task = std::move(tasks_.front());
                tasks_.pop_front();
            }
            task();
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable work_;
    std::condition_variable started_;
    std::deque<std::function<void()>> tasks_;
    std::thread thread_;
    bool stopping_ = false;
    std::uint64_t token_ = 0;
};

} // namespace

struct ProductPresentationPipeline::Impl
{
    struct BranchData
    {
        PresentationBranchHandle handle;
        BranchLifecycleState state = BranchLifecycleState::Building;
        std::deque<IngressSample> ingress;
        std::size_t queuedBytes = 0;
        std::uint64_t lastPipelinePtsNs = 0;
        std::atomic<bool> readyMutationPending{false};
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        Impl* owner = nullptr;
        GstElement* bin = nullptr;
        GstElement* appsrc = nullptr;
        GstElement* queue = nullptr;
        GstPad* mixerPad = nullptr;
        gulong boundaryProbeId = 0;
#endif
    };

    explicit Impl(nearcast::presentation::MediaKind value) : kind(value)
    {
        snapshot.pipelineId =
            (kind == nearcast::presentation::MediaKind::Video ? "video-" : "audio-") +
            std::to_string(++gPipelineId);
        snapshot.graphThreadToken = graph.Token();
    }

    ~Impl() { Stop(); }

    FailureScope SessionFailure() const
    {
        return kind == nearcast::presentation::MediaKind::Video ? FailureScope::SessionVideo
                                                                : FailureScope::SessionAudio;
    }

    FailureScope SharedFailure() const
    {
        return kind == nearcast::presentation::MediaKind::Video ? FailureScope::SharedVideo
                                                                : FailureScope::SharedAudio;
    }

    void RecordLocked(const BranchData* branch, BranchLifecycleState state, bool structural,
                      FailureScope failure = FailureScope::None)
    {
        ExecutionEvent event;
        event.mediaKind = kind;
        event.branchState = state;
        event.structuralMutation = structural;
        event.graphThreadToken = graph.Token();
        event.mutationSequence = structural ? ++mutationSequence : mutationSequence;
        event.failureScope = failure;
        event.pipelineEpoch = snapshot.pipelineEpoch;
        if (branch != nullptr) {
            event.branchGeneration = branch->handle.branchGeneration;
            event.sessionId = branch->handle.session.id;
        }
        events.push_back(std::move(event));
    }

    bool HandleCurrentLocked(const PresentationBranchHandle& handle) const
    {
        const auto found = branches.find(handle.opaqueId);
        return found != branches.end() && found->second->handle == handle &&
               handle.pipelineEpoch == snapshot.pipelineEpoch;
    }

#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    static GstPadProbeReturn OutputProbe(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        if ((GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) != 0) {
            auto* self = static_cast<Impl*>(data);
            self->outputProgress.fetch_add(1, std::memory_order_relaxed);
        }
        return GST_PAD_PROBE_OK;
    }

    static GstPadProbeReturn BranchBoundaryProbe(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        if ((GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) == 0) {
            return GST_PAD_PROBE_OK;
        }
        auto* branch = static_cast<BranchData*>(data);
        if (branch == nullptr || branch->owner == nullptr ||
            branch->readyMutationPending.exchange(true, std::memory_order_acq_rel)) {
            return GST_PAD_PROBE_DROP;
        }
        auto* owner = branch->owner;
        const auto handle = branch->handle;
        owner->graph.Invoke([owner, handle]() {
            std::lock_guard<std::mutex> lock(owner->mutex);
            const auto found = owner->branches.find(handle.opaqueId);
            if (found == owner->branches.end() || found->second->handle != handle ||
                found->second->state != BranchLifecycleState::Priming) {
                return false;
            }
            found->second->state = BranchLifecycleState::Ready;
            owner->RecordLocked(found->second.get(), BranchLifecycleState::Ready, true);
            return true;
        });
        return GST_PAD_PROBE_DROP;
    }

    bool BuildPipelineLocked()
    {
        pipeline = gst_pipeline_new(kind == nearcast::presentation::MediaKind::Video
                                        ? "nearcast-video-presentation"
                                        : "nearcast-audio-presentation");
        mixer = gst_element_factory_make(
            kind == nearcast::presentation::MediaKind::Video ? "d3d11compositor" : "audiomixer",
            nullptr);
        const char* sinkFactory =
            outputMode == PresentationOutputMode::SyntheticTest
                ? "fakesink"
                : (kind == nearcast::presentation::MediaKind::Video ? "d3d11videosink"
                                                                    : "wasapi2sink");
        sink = gst_element_factory_make(sinkFactory, nullptr);
        if (sink == nullptr && outputMode == PresentationOutputMode::Product &&
            kind == nearcast::presentation::MediaKind::Audio) {
            sink = gst_element_factory_make("wasapisink", nullptr);
        }
        if (pipeline == nullptr || mixer == nullptr || sink == nullptr) {
            DestroyPipelineLocked();
            return false;
        }
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(mixer), "ignore-inactive-pads") !=
            nullptr) {
            g_object_set(mixer, "ignore-inactive-pads", TRUE, nullptr);
        }
        if (kind == nearcast::presentation::MediaKind::Video &&
            g_object_class_find_property(G_OBJECT_GET_CLASS(mixer), "adapter") != nullptr) {
            g_object_set(mixer, "adapter", 0, nullptr);
        }
        if (outputMode == PresentationOutputMode::SyntheticTest) {
            g_object_set(sink, "sync", FALSE, "async", FALSE, nullptr);
        } else if (kind == nearcast::presentation::MediaKind::Audio) {
            g_object_set(sink, "sync", TRUE, "provide-clock", FALSE, "slave-method",
                         GST_AUDIO_BASE_SINK_SLAVE_RESAMPLE, nullptr);
        }
        if (outputMode == PresentationOutputMode::Product &&
            kind == nearcast::presentation::MediaKind::Video &&
            g_object_class_find_property(G_OBJECT_GET_CLASS(sink), "adapter") != nullptr) {
            g_object_set(sink, "adapter", 0, nullptr);
        }
        gst_bin_add(GST_BIN(pipeline), mixer);
        if (kind == nearcast::presentation::MediaKind::Audio) {
            audioConvert = gst_element_factory_make("audioconvert", nullptr);
            audioResample = gst_element_factory_make("audioresample", nullptr);
            audioCapsFilter = gst_element_factory_make("capsfilter", nullptr);
            if (audioConvert == nullptr || audioResample == nullptr || audioCapsFilter == nullptr) {
                DestroyPipelineLocked();
                return false;
            }
            GstCaps* normalized = gst_caps_from_string(
                "audio/x-raw,format=F32LE,rate=48000,channels=2,layout=interleaved");
            g_object_set(audioCapsFilter, "caps", normalized, nullptr);
            gst_caps_unref(normalized);
            gst_bin_add_many(GST_BIN(pipeline), audioConvert, audioResample, audioCapsFilter, sink,
                             nullptr);
        } else {
            gst_bin_add(GST_BIN(pipeline), sink);
        }
        const bool linked = kind == nearcast::presentation::MediaKind::Audio
                                ? gst_element_link_many(mixer, audioConvert, audioResample,
                                                        audioCapsFilter, sink, nullptr)
                                : gst_element_link(mixer, sink);
        if (!linked) {
            DestroyPipelineLocked();
            return false;
        }
        gst_pipeline_use_clock(GST_PIPELINE(pipeline), clock);
        gst_element_set_start_time(pipeline, GST_CLOCK_TIME_NONE);
        snapshot.baseTimeNs = gst_clock_get_time(clock);
        gst_element_set_base_time(pipeline, snapshot.baseTimeNs);
        GstPad* sinkPad = gst_element_get_static_pad(sink, "sink");
        if (sinkPad != nullptr) {
            outputProbeId = gst_pad_add_probe(sinkPad, GST_PAD_PROBE_TYPE_BUFFER,
                                              &Impl::OutputProbe, this, nullptr);
            gst_object_unref(sinkPad);
        }
        const auto stateChange = gst_element_set_state(pipeline, GST_STATE_PLAYING);
        return stateChange != GST_STATE_CHANGE_FAILURE;
    }

    void DestroyPipelineLocked()
    {
        if (pipeline != nullptr) {
            gst_element_set_state(pipeline, GST_STATE_NULL);
            for (GstElement* element :
                 {mixer, sink, audioConvert, audioResample, audioCapsFilter}) {
                if (element != nullptr && GST_OBJECT_PARENT(element) == nullptr) {
                    gst_object_unref(element);
                }
            }
            gst_object_unref(pipeline);
        } else {
            if (mixer != nullptr)
                gst_object_unref(mixer);
            if (sink != nullptr)
                gst_object_unref(sink);
            if (audioConvert != nullptr)
                gst_object_unref(audioConvert);
            if (audioResample != nullptr)
                gst_object_unref(audioResample);
            if (audioCapsFilter != nullptr)
                gst_object_unref(audioCapsFilter);
        }
        pipeline = nullptr;
        mixer = nullptr;
        sink = nullptr;
        audioConvert = nullptr;
        audioResample = nullptr;
        audioCapsFilter = nullptr;
        outputProbeId = 0;
    }

    bool BuildBranchLocked(BranchData& branch)
    {
        branch.owner = this;
        const auto binName = std::string(kind == nearcast::presentation::MediaKind::Video
                                             ? "nearcast-session-video-bin-"
                                             : "nearcast-session-audio-bin-") +
                             std::to_string(branch.handle.opaqueId);
        branch.bin = gst_bin_new(binName.c_str());
        branch.appsrc = gst_element_factory_make("appsrc", nullptr);
        branch.queue = gst_element_factory_make("queue", nullptr);
        if (branch.bin == nullptr || branch.appsrc == nullptr || branch.queue == nullptr) {
            return false;
        }
        GstCaps* caps = nullptr;
        if (kind == nearcast::presentation::MediaKind::Video) {
            const auto capsText = std::string("video/x-raw,format=BGRA,width=") +
                                  std::to_string(width) + ",height=" + std::to_string(height) +
                                  ",framerate=30/1";
            caps = gst_caps_from_string(capsText.c_str());
        } else {
            caps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "F32LE", "rate",
                                       G_TYPE_INT, 48000, "channels", G_TYPE_INT, 2, "layout",
                                       G_TYPE_STRING, "interleaved", nullptr);
        }
        g_object_set(branch.appsrc, "caps", caps, "format", GST_FORMAT_TIME, "is-live", TRUE,
                     "block", FALSE, "do-timestamp", FALSE, nullptr);
        gst_caps_unref(caps);
        g_object_set(branch.queue, "max-size-buffers", static_cast<guint>(bufferCapacity),
                     "max-size-bytes",
                     static_cast<guint>(std::min<std::size_t>(byteCapacity, G_MAXUINT)),
                     "max-size-time", static_cast<guint64>(0), nullptr);
        gst_bin_add_many(GST_BIN(branch.bin), branch.appsrc, branch.queue, nullptr);
        if (!gst_element_link(branch.appsrc, branch.queue)) {
            return false;
        }
        GstPad* queueSrc = gst_element_get_static_pad(branch.queue, "src");
        GstPad* ghostSrc = queueSrc == nullptr ? nullptr : gst_ghost_pad_new("src", queueSrc);
        if (queueSrc != nullptr)
            gst_object_unref(queueSrc);
        if (ghostSrc == nullptr || !gst_element_add_pad(branch.bin, ghostSrc)) {
            if (ghostSrc != nullptr)
                gst_object_unref(ghostSrc);
            return false;
        }
        if (!gst_bin_add(GST_BIN(pipeline), branch.bin)) {
            return false;
        }
        branch.mixerPad = gst_element_request_pad_simple(mixer, "sink_%u");
        GstPad* binSrc = gst_element_get_static_pad(branch.bin, "src");
        const bool linked = branch.mixerPad != nullptr && binSrc != nullptr &&
                            gst_pad_link(binSrc, branch.mixerPad) == GST_PAD_LINK_OK;
        if (!linked) {
            if (binSrc != nullptr)
                gst_object_unref(binSrc);
            return false;
        }
        branch.boundaryProbeId = gst_pad_add_probe(binSrc, GST_PAD_PROBE_TYPE_BUFFER,
                                                   &Impl::BranchBoundaryProbe, &branch, nullptr);
        gst_object_unref(binSrc);
        if (kind == nearcast::presentation::MediaKind::Video &&
            g_object_class_find_property(G_OBJECT_GET_CLASS(branch.mixerPad), "alpha") != nullptr) {
            g_object_set(branch.mixerPad, "alpha", 0.0, nullptr);
        } else if (kind == nearcast::presentation::MediaKind::Audio &&
                   g_object_class_find_property(G_OBJECT_GET_CLASS(branch.mixerPad), "volume") !=
                       nullptr) {
            g_object_set(branch.mixerPad, "volume", 0.0, nullptr);
        }
        gst_element_sync_state_with_parent(branch.bin);
        return true;
    }

    void DestroyBranchLocked(BranchData& branch)
    {
        if (branch.bin != nullptr && branch.mixerPad != nullptr) {
            GstPad* binSrc = gst_element_get_static_pad(branch.bin, "src");
            if (binSrc != nullptr) {
                if (branch.boundaryProbeId != 0) {
                    gst_pad_remove_probe(binSrc, branch.boundaryProbeId);
                    branch.boundaryProbeId = 0;
                }
                gst_pad_unlink(binSrc, branch.mixerPad);
                gst_object_unref(binSrc);
            }
        }
        if (branch.bin != nullptr)
            gst_element_set_state(branch.bin, GST_STATE_NULL);
        if (branch.mixerPad != nullptr) {
            gst_element_release_request_pad(mixer, branch.mixerPad);
            gst_object_unref(branch.mixerPad);
            branch.mixerPad = nullptr;
        }
        if (branch.bin != nullptr && GST_OBJECT_PARENT(branch.bin) == GST_OBJECT(pipeline)) {
            gst_bin_remove(GST_BIN(pipeline), branch.bin);
        } else if (branch.bin != nullptr) {
            gst_object_unref(branch.bin);
        } else {
            if (branch.appsrc != nullptr && GST_OBJECT_PARENT(branch.appsrc) == nullptr) {
                gst_object_unref(branch.appsrc);
            }
            if (branch.queue != nullptr && GST_OBJECT_PARENT(branch.queue) == nullptr) {
                gst_object_unref(branch.queue);
            }
        }
        branch.bin = nullptr;
        branch.appsrc = nullptr;
        branch.queue = nullptr;
    }
#endif

    bool Start(void* retainedClock, const std::string& clockIdentity,
               std::uint64_t presentationClockEpoch, PresentationOutputMode mode,
               std::uint32_t widthValue, std::uint32_t heightValue, std::size_t buffers,
               std::size_t bytes)
    {
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        if (retainedClock == nullptr)
            return false;
        auto future = graph.Invoke([this, retainedClock, clockIdentity, presentationClockEpoch,
                                    mode, widthValue, heightValue, buffers, bytes]() {
            std::lock_guard<std::mutex> lock(mutex);
            if (started) {
                gst_object_unref(retainedClock);
                return false;
            }
            clock = GST_CLOCK(retainedClock);
            snapshot.clockIdentity = clockIdentity;
            snapshot.presentationClockEpoch = presentationClockEpoch;
            outputMode = mode;
            width = widthValue;
            height = heightValue;
            bufferCapacity = std::max<std::size_t>(1, buffers);
            byteCapacity = std::max<std::size_t>(1, bytes);
            snapshot.pipelineEpoch = 1;
            snapshot.availability = FoundationAvailability::Available;
            if (!BuildPipelineLocked()) {
                snapshot.availability = FoundationAvailability::CapabilityUnavailable;
                snapshot.lastFailureScope = SharedFailure();
                gst_object_unref(clock);
                clock = nullptr;
                return false;
            }
            started = true;
            RecordLocked(nullptr, BranchLifecycleState::Detached, true);
            return true;
        });
        if (!future.get())
            return false;
        feederStop = false;
        feeder = std::thread([this]() { Feed(); });
        return true;
#else
        (void)retainedClock;
        (void)clockIdentity;
        (void)presentationClockEpoch;
        (void)mode;
        (void)widthValue;
        (void)heightValue;
        (void)buffers;
        (void)bytes;
        snapshot.availability = FoundationAvailability::BuildDisabled;
        return false;
#endif
    }

    void Stop()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            feederStop = true;
        }
        feederWake.notify_all();
        if (feeder.joinable())
            feeder.join();
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        graph
            .Invoke([this]() {
                std::lock_guard<std::mutex> lock(mutex);
                for (auto& entry : branches)
                    DestroyBranchLocked(*entry.second);
                branches.clear();
                DestroyPipelineLocked();
                if (clock != nullptr) {
                    gst_object_unref(clock);
                    clock = nullptr;
                }
                started = false;
                return true;
            })
            .get();
#else
        std::lock_guard<std::mutex> lock(mutex);
        started = false;
#endif
    }

    void Feed()
    {
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        for (;;) {
            std::shared_ptr<BranchData> branch;
            IngressSample sample;
            {
                std::unique_lock<std::mutex> lock(mutex);
                feederWake.wait(lock, [this]() {
                    if (feederStop)
                        return true;
                    for (const auto& entry : branches) {
                        const auto& candidate = *entry.second;
                        if (!candidate.ingress.empty() &&
                            (candidate.state == BranchLifecycleState::Priming ||
                             candidate.state == BranchLifecycleState::Active))
                            return true;
                    }
                    return false;
                });
                if (feederStop)
                    return;
                for (auto& entry : branches) {
                    auto& candidate = *entry.second;
                    if (!candidate.ingress.empty() &&
                        (candidate.state == BranchLifecycleState::Priming ||
                         candidate.state == BranchLifecycleState::Active)) {
                        branch = entry.second;
                        sample = std::move(candidate.ingress.front());
                        candidate.ingress.pop_front();
                        candidate.queuedBytes -= sample.payload.size();
                        break;
                    }
                }
                if (!branch || !HandleCurrentLocked(branch->handle))
                    continue;
                nearcast::presentation::PipelineTimeSnapshot timeSnapshot;
                timeSnapshot.mediaKind = kind;
                timeSnapshot.pipelineEpoch = snapshot.pipelineEpoch;
                timeSnapshot.pipelineBaseTimeNs = snapshot.baseTimeNs;
                timeSnapshot.activeSegmentRevision = sample.target.mappingRevision;
                nearcast::presentation::PipelineTimeAdapter adapter(timeSnapshot);
                const auto mapped = adapter.Map(sample.target, branch->handle.pipelineEpoch);
                if (mapped.status != nearcast::presentation::MapStatus::Mapped ||
                    !mapped.timestamp) {
                    continue;
                }
                branch->lastPipelinePtsNs = mapped.timestamp->ptsNs;
                GstBuffer* buffer =
                    gst_buffer_new_allocate(nullptr, sample.payload.size(), nullptr);
                if (buffer == nullptr)
                    continue;
                gst_buffer_fill(buffer, 0, sample.payload.data(), sample.payload.size());
                GST_BUFFER_PTS(buffer) = mapped.timestamp->ptsNs;
                GST_BUFFER_DTS(buffer) = mapped.timestamp->dtsNs;
                GST_BUFFER_DURATION(buffer) = mapped.timestamp->durationNs;
                const auto flow = gst_app_src_push_buffer(GST_APP_SRC(branch->appsrc), buffer);
                if (flow != GST_FLOW_OK) {
                    snapshot.lastFailureScope = SessionFailure();
                    continue;
                }
            }
        }
#endif
    }

    nearcast::presentation::MediaKind kind;
    mutable std::mutex mutex;
    std::condition_variable feederWake;
    SerializedGraphControl graph;
    std::thread feeder;
    bool feederStop = false;
    bool started = false;
    PresentationOutputMode outputMode = PresentationOutputMode::Product;
    std::uint32_t width = 64;
    std::uint32_t height = 64;
    std::size_t bufferCapacity = 1;
    std::size_t byteCapacity = 1;
    std::uint64_t nextBranchId = 0;
    std::uint64_t mutationSequence = 0;
    std::atomic<std::uint64_t> outputProgress{0};
    ProductPipelineSnapshot snapshot;
    std::unordered_map<std::uint64_t, std::shared_ptr<BranchData>> branches;
    std::vector<ExecutionEvent> events;
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    GstClock* clock = nullptr;
    GstElement* pipeline = nullptr;
    GstElement* mixer = nullptr;
    GstElement* sink = nullptr;
    GstElement* audioConvert = nullptr;
    GstElement* audioResample = nullptr;
    GstElement* audioCapsFilter = nullptr;
    gulong outputProbeId = 0;
#endif
};

ProductPresentationPipeline::ProductPresentationPipeline(nearcast::presentation::MediaKind kind)
    : impl_(std::make_unique<Impl>(kind))
{
}
ProductPresentationPipeline::~ProductPresentationPipeline() = default;

bool ProductPresentationPipeline::Start(PresentationClockDomainWinGst& clock,
                                        PresentationOutputMode mode, std::uint32_t width,
                                        std::uint32_t height, std::size_t bufferCapacity,
                                        std::size_t byteCapacity)
{
    const auto snapshot = clock.Snapshot();
    if (snapshot.availability != FoundationAvailability::Available)
        return false;
    return impl_->Start(clock.RetainNativeClock(), snapshot.clockIdentity,
                        snapshot.presentationClockEpoch, mode, width, height, bufferCapacity,
                        byteCapacity);
}

void ProductPresentationPipeline::Stop() { impl_->Stop(); }

std::future<BranchCommandResult> ProductPresentationPipeline::PrepareSyntheticBranch(
    const nearcast::presentation::SessionKey& session, std::uint64_t trackGeneration,
    std::uint64_t slotBindingGeneration)
{
    return impl_->graph.Invoke([this, session, trackGeneration, slotBindingGeneration]() {
        BranchCommandResult result;
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->started) {
            result.failureScope = impl_->SharedFailure();
            return result;
        }
        auto branch = std::make_shared<Impl::BranchData>();
        branch->handle.mediaKind = impl_->kind;
        branch->handle.session = session;
        branch->handle.trackGeneration = trackGeneration;
        branch->handle.slotBindingGeneration = slotBindingGeneration;
        branch->handle.pipelineEpoch = impl_->snapshot.pipelineEpoch;
        branch->handle.branchGeneration = 1;
        branch->handle.opaqueId = ++impl_->nextBranchId;
        impl_->RecordLocked(branch.get(), BranchLifecycleState::Building, true);
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        if (!impl_->BuildBranchLocked(*branch)) {
            impl_->DestroyBranchLocked(*branch);
            branch->state = BranchLifecycleState::Failed;
            impl_->RecordLocked(branch.get(), branch->state, true, impl_->SessionFailure());
            result.failureScope = impl_->SessionFailure();
            return result;
        }
#endif
        branch->state = BranchLifecycleState::AttachedBlocked;
        impl_->branches.emplace(branch->handle.opaqueId, branch);
        impl_->RecordLocked(branch.get(), branch->state, true);
        result.accepted = true;
        result.handle = branch->handle;
        return result;
    });
}

std::future<bool> ProductPresentationPipeline::Prime(const PresentationBranchHandle& handle)
{
    return impl_->graph.Invoke([this, handle]() {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->HandleCurrentLocked(handle))
            return false;
        auto& branch = *impl_->branches.at(handle.opaqueId);
        if (branch.state != BranchLifecycleState::AttachedBlocked)
            return false;
        branch.state = BranchLifecycleState::Priming;
        impl_->RecordLocked(&branch, branch.state, true);
        impl_->feederWake.notify_all();
        return true;
    });
}

std::future<bool> ProductPresentationPipeline::Activate(const PresentationBranchHandle& handle)
{
    return impl_->graph.Invoke([this, handle]() {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->HandleCurrentLocked(handle))
            return false;
        auto& branch = *impl_->branches.at(handle.opaqueId);
        if (branch.state != BranchLifecycleState::Ready)
            return false;
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        if (impl_->kind == nearcast::presentation::MediaKind::Video) {
            g_object_set(branch.mixerPad, "alpha", 1.0, nullptr);
        } else {
            g_object_set(branch.mixerPad, "volume", 1.0, nullptr);
        }
        GstPad* binSrc = gst_element_get_static_pad(branch.bin, "src");
        if (binSrc != nullptr && branch.boundaryProbeId != 0) {
            gst_pad_remove_probe(binSrc, branch.boundaryProbeId);
            branch.boundaryProbeId = 0;
        }
        if (binSrc != nullptr)
            gst_object_unref(binSrc);
#endif
        branch.state = BranchLifecycleState::Active;
        impl_->RecordLocked(&branch, branch.state, true);
        impl_->feederWake.notify_all();
        return true;
    });
}

std::future<bool> ProductPresentationPipeline::Detach(const PresentationBranchHandle& handle)
{
    return impl_->graph.Invoke([this, handle]() {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->HandleCurrentLocked(handle))
            return false;
        auto branch = impl_->branches.at(handle.opaqueId);
        branch->state = BranchLifecycleState::Quiescing;
        impl_->RecordLocked(branch.get(), branch->state, true);
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        impl_->DestroyBranchLocked(*branch);
#endif
        branch->state = BranchLifecycleState::Detached;
        impl_->RecordLocked(branch.get(), branch->state, true);
        impl_->branches.erase(handle.opaqueId);
        return true;
    });
}

IngressSubmitResult ProductPresentationPipeline::Submit(const PresentationBranchHandle& handle,
                                                        IngressSample sample)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->started)
        return {IngressSubmitStatus::Stopped, "pipeline-stopped"};
    if (!impl_->HandleCurrentLocked(handle))
        return {IngressSubmitStatus::Stale, "stale-branch-handle"};
    auto& branch = *impl_->branches.at(handle.opaqueId);
    if (branch.state != BranchLifecycleState::Priming &&
        branch.state != BranchLifecycleState::Ready &&
        branch.state != BranchLifecycleState::Active) {
        return {IngressSubmitStatus::Rejected, "branch-not-primed"};
    }
    if (sample.target.presentationClockEpoch != impl_->snapshot.presentationClockEpoch ||
        sample.target.trackGeneration != handle.trackGeneration ||
        sample.target.sessionGeneration != handle.session.generation) {
        return {IngressSubmitStatus::Stale, "stale-presentation-fence"};
    }
    if (branch.ingress.size() >= impl_->bufferCapacity ||
        sample.payload.size() >
            impl_->byteCapacity - std::min(impl_->byteCapacity, branch.queuedBytes)) {
        return {IngressSubmitStatus::WouldBlock, "bounded-ingress-full"};
    }
    branch.queuedBytes += sample.payload.size();
    branch.ingress.push_back(std::move(sample));
    impl_->feederWake.notify_one();
    return {IngressSubmitStatus::Submitted, {}};
}

std::optional<BranchSnapshot>
ProductPresentationPipeline::Branch(const PresentationBranchHandle& handle) const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->HandleCurrentLocked(handle))
        return std::nullopt;
    const auto& branch = *impl_->branches.at(handle.opaqueId);
    return BranchSnapshot{branch.state, branch.lastPipelinePtsNs, branch.ingress.size(),
                          branch.queuedBytes};
}

ProductPipelineSnapshot ProductPresentationPipeline::Snapshot() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto result = impl_->snapshot;
    result.outputProgress = impl_->outputProgress.load(std::memory_order_relaxed);
    return result;
}

std::vector<ExecutionEvent> ProductPresentationPipeline::Events() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->events;
}

std::future<PipelineRebuildResult> ProductPresentationPipeline::Rebuild()
{
    return impl_->graph.Invoke([this]() {
        PipelineRebuildResult result;
        std::lock_guard<std::mutex> lock(impl_->mutex);
        result.oldPipelineEpoch = impl_->snapshot.pipelineEpoch;
        if (!impl_->started || !impl_->branches.empty()) {
            result.failureScope = impl_->SharedFailure();
            return result;
        }
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        impl_->DestroyPipelineLocked();
        ++impl_->snapshot.pipelineEpoch;
        if (!impl_->BuildPipelineLocked()) {
            impl_->snapshot.lastFailureScope = impl_->SharedFailure();
            result.failureScope = impl_->SharedFailure();
            return result;
        }
#endif
        result.rebuilt = true;
        result.newPipelineEpoch = impl_->snapshot.pipelineEpoch;
        impl_->RecordLocked(nullptr, BranchLifecycleState::Detached, true);
        return result;
    });
}

} // namespace nearcast::media::gstreamer::presentation
