#include "media/gstreamer/presentation/ProductPresentationPipeline.h"
#include "media/gstreamer/GStreamerAudioCaps.h"
#include "media/gstreamer/presentation/AudioDiagnosticCapture.h"

#include "presentation/PipelineTimeAdapter.h"
#include "presentation/PresentationCanvasLimits.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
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
#include <gst/base/gstaggregator.h>
#include <gst/gst.h>
#include <gst/video/videooverlay.h>
#include "media/gstreamer/presentation/AudioDiagnosticGst.h"
#include "media/gstreamer/presentation/AudioSinkClockTrial.h"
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
    static std::uint64_t HostNowNs()
    {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    struct StageProgress {
        std::atomic<std::uint64_t> buffers{0}, gaps{0}, pts{~std::uint64_t{0}}, host{0};
        MediaStageProgress Read() const {
            return {buffers.load(std::memory_order_relaxed), gaps.load(std::memory_order_relaxed),
                pts.load(std::memory_order_relaxed), host.load(std::memory_order_relaxed)};
        }
        void Reset() { buffers = 0; gaps = 0; pts = ~std::uint64_t{0}; host = 0; }
    };
    struct BranchData
    {
        PresentationBranchHandle handle;
        std::optional<nearcast::media::EncodedMediaDescriptor> encodedDescriptor;
        BranchLifecycleState state = BranchLifecycleState::Building;
        std::deque<IngressSample> ingress;
        std::size_t queuedBytes = 0;
        std::uint64_t lastPipelinePtsNs = 0;
        std::uint64_t serviceCount = 0;
        std::uint64_t wouldBlockCount = 0;
        std::uint64_t lastServiceSequence = 0;
        std::uint64_t eligibleOtherServicesSinceLast = 0;
        std::uint64_t maximumEligibleServiceGap = 0;
        bool visible = false;
        bool audible = false;
        double audioGain = 0.0;
        std::optional<nearcast::presentation::SlotGeometry> geometry;
        std::atomic<bool> readyMutationPending{false};
        std::atomic<double> videoDisplayAspectRatio{0.0};
        std::atomic<double> decodedVideoDisplayAspectRatio{0.0};
        std::shared_ptr<std::atomic<bool>> firstFrameRendered;
        StageProgress decodedProgress, pcmProgress;
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        Impl* owner = nullptr;
        GstElement* bin = nullptr;
        GstElement* appsrc = nullptr;
        GstElement* queue = nullptr;
        GstElement* parser = nullptr;
        GstElement* decoder = nullptr;
        GstElement* converter = nullptr;
        GstElement* resampler = nullptr;
        GstElement* capsFilter = nullptr;
        GstPad* mixerPad = nullptr;
        gulong firstFrameHandler = 0;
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
                      FailureScope failure = FailureScope::None,
                      ExecutionEventKind eventKind = ExecutionEventKind::Lifecycle,
                      std::optional<bool> audible = std::nullopt)
    {
        ExecutionEvent event;
        event.kind = eventKind;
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
        event.audible = audible;
        events.push_back(std::move(event));
    }

    bool HandleCurrentLocked(const PresentationBranchHandle& handle) const
    {
        const auto found = branches.find(handle.opaqueId);
        return found != branches.end() && found->second->handle == handle &&
               handle.pipelineEpoch == snapshot.pipelineEpoch;
    }

    void PollBus()
    {
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        while (!busStop.load(std::memory_order_acquire)) {
            SampleAudioOutput();
            GstBus* bus = nullptr;
            std::uint64_t clockEpoch = 0;
            std::uint64_t pipelineEpoch = 0;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (pipeline != nullptr) {
                    bus = gst_element_get_bus(pipeline);
                    clockEpoch = snapshot.presentationClockEpoch;
                    pipelineEpoch = snapshot.pipelineEpoch;
                }
            }
            if (bus == nullptr) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            GstMessage* message = gst_bus_timed_pop_filtered(
                bus, 20 * GST_MSECOND,
                static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS |
                                            GST_MESSAGE_LATENCY | GST_MESSAGE_CLOCK_LOST));
            gst_object_unref(bus);
            if (message == nullptr) continue;

            FailureObservation observation;
            std::optional<PresentationBranchHandle> branchHandle;
            FailureCallback callback;
            bool recalculateLatency = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!busStop.load(std::memory_order_acquire) &&
                    clockEpoch == snapshot.presentationClockEpoch &&
                    pipelineEpoch == snapshot.pipelineEpoch) {
                    GstObject* source = GST_MESSAGE_SRC(message);
                    for (const auto& entry : branches) {
                        const auto& branch = *entry.second;
                        if (branch.bin != nullptr && source != nullptr &&
                            (source == GST_OBJECT(branch.bin) ||
                             gst_object_has_as_ancestor(source, GST_OBJECT(branch.bin)))) {
                            branchHandle = branch.handle;
                            break;
                        }
                    }
                    const auto messageKind = GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR
                        ? PresentationBusMessageKind::Error
                        : GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS
                            ? PresentationBusMessageKind::EndOfStream
                            : GST_MESSAGE_TYPE(message) == GST_MESSAGE_LATENCY
                                ? PresentationBusMessageKind::Latency
                                : PresentationBusMessageKind::ClockLost;
                    const std::string name = source != nullptr
                        ? GST_OBJECT_NAME(source)
                        : "unknown-source";
                    const auto disposition = branchHandle &&
                            messageKind == PresentationBusMessageKind::Error
                        ? ClassifyPresentationFailure(
                              {FailureSource::BranchDecoder, kind, false,
                               "gst-branch-error:" + name})
                        : branchHandle &&
                                  messageKind == PresentationBusMessageKind::EndOfStream
                            ? ClassifyPresentationFailure(
                                  {FailureSource::BranchEndOfStream, kind, false,
                                   "gst-branch-eos:" + name})
                            : ClassifyGStreamerBusMessage(name, kind, messageKind);
                    recalculateLatency = disposition.action ==
                        FailureAction::RecalculateLatency;
                    if (disposition.action == FailureAction::Recover ||
                        disposition.action == FailureAction::DetachBranch) {
                        observation.source = branchHandle
                            ? (messageKind == PresentationBusMessageKind::EndOfStream
                                  ? FailureSource::BranchEndOfStream
                                  : FailureSource::BranchDecoder)
                            : disposition.scope == FailureScope::SharedAudio
                                ? FailureSource::AudioOutput
                                : FailureSource::VideoOutput;
                        observation.mediaKind = kind;
                        observation.reason = disposition.reason;
                        callback = failureCallback;
                    }
                }
            }
            if (recalculateLatency) {
                graph.Invoke([this, clockEpoch, pipelineEpoch]() {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (pipeline != nullptr &&
                        snapshot.presentationClockEpoch == clockEpoch &&
                        snapshot.pipelineEpoch == pipelineEpoch) {
                        gst_bin_recalculate_latency(GST_BIN(pipeline));
                    }
                });
            }
            if (callback) callback(std::move(observation), branchHandle,
                                   clockEpoch, pipelineEpoch);
            gst_message_unref(message);
        }
#endif
    }

#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    PipelineRebuildResult RebuildLocked(GstClock* replacementClock = nullptr,
                                        std::string replacementClockIdentity = {},
                                        std::uint64_t replacementClockEpoch = 0)
    {
        PipelineRebuildResult result;
        result.oldPipelineEpoch = snapshot.pipelineEpoch;
        result.oldBaseTimeNs = snapshot.baseTimeNs;
        if (!started) {
            result.failureScope = SharedFailure();
            if (replacementClock != nullptr) gst_object_unref(replacementClock);
            return result;
        }

        std::vector<std::shared_ptr<BranchData>> oldBranches;
        oldBranches.reserve(branches.size());
        for (auto& entry : branches) {
            auto& branch = *entry.second;
            branch.state = BranchLifecycleState::Recovering;
            RecordLocked(&branch, branch.state, true, SharedFailure(),
                         ExecutionEventKind::Recovery);
            DestroyBranchLocked(branch);
            oldBranches.push_back(entry.second);
        }
        branches.clear();
        DestroyPipelineLocked();
        if (replacementClock != nullptr) {
            if (clock != nullptr) gst_object_unref(clock);
            clock = replacementClock;
            snapshot.clockIdentity = std::move(replacementClockIdentity);
            snapshot.presentationClockEpoch = replacementClockEpoch;
        }
        ++snapshot.pipelineEpoch;
        if (!BuildPipelineLocked()) {
            for (const auto& old : oldBranches) {
                old->state = BranchLifecycleState::Failed;
                branches.emplace(old->handle.opaqueId, old);
                RecordLocked(old.get(), old->state, true, SharedFailure(),
                             ExecutionEventKind::Recovery);
            }
            snapshot.availability = FoundationAvailability::CapabilityUnavailable;
            snapshot.lastFailureScope = SharedFailure();
            result.failureScope = SharedFailure();
            return result;
        }

        for (const auto& old : oldBranches) {
            auto branch = std::make_shared<BranchData>();
            branch->handle = old->handle;
            branch->handle.pipelineEpoch = snapshot.pipelineEpoch;
            ++branch->handle.branchGeneration;
            branch->handle.opaqueId = ++nextBranchId;
            branch->encodedDescriptor = old->encodedDescriptor;
            branch->state = kind == nearcast::presentation::MediaKind::Video
                ? BranchLifecycleState::Priming
                : (old->audible ? BranchLifecycleState::Active
                                : BranchLifecycleState::Ready);
            branch->visible = false;
            branch->audible = kind == nearcast::presentation::MediaKind::Audio &&
                old->audible;
            branch->audioGain = branch->audible ? old->audioGain : 0.0;
            branch->geometry = old->geometry;
            branch->lastPipelinePtsNs = old->lastPipelinePtsNs;
            if (!BuildBranchLocked(*branch)) {
                DestroyBranchLocked(*branch);
                branch->state = BranchLifecycleState::Failed;
                RecordLocked(branch.get(), branch->state, true, SharedFailure(),
                             ExecutionEventKind::Recovery);
                for (auto& entry : branches) {
                    DestroyBranchLocked(*entry.second);
                    entry.second->state = BranchLifecycleState::Failed;
                    RecordLocked(entry.second.get(), entry.second->state, true,
                                 SharedFailure(), ExecutionEventKind::Recovery);
                }
                branches.clear();
                DestroyPipelineLocked();
                for (const auto& oldBranch : oldBranches) {
                    oldBranch->state = BranchLifecycleState::Failed;
                    branches.emplace(oldBranch->handle.opaqueId, oldBranch);
                    RecordLocked(oldBranch.get(), oldBranch->state, true,
                                 SharedFailure(), ExecutionEventKind::Recovery);
                }
                snapshot.availability = FoundationAvailability::CapabilityUnavailable;
                snapshot.lastFailureScope = SharedFailure();
                result.failureScope = SharedFailure();
                return result;
            }
            if (kind == nearcast::presentation::MediaKind::Video) {
                if (branch->geometry) {
                    g_object_set(branch->mixerPad,
                                 "xpos", static_cast<gint>(std::lround(branch->geometry->x)),
                                 "ypos", static_cast<gint>(std::lround(branch->geometry->y)),
                                 "width", static_cast<gint>(std::lround(branch->geometry->width)),
                                 "height", static_cast<gint>(std::lround(branch->geometry->height)),
                                 "alpha", branch->visible ? 1.0 : 0.0, nullptr);
                }
            } else {
                g_object_set(branch->mixerPad, "volume", branch->audioGain,
                             nullptr);
            }
            if (branch->state == BranchLifecycleState::Ready ||
                branch->state == BranchLifecycleState::Active) {
                GstPad* binSrc = gst_element_get_static_pad(branch->bin, "src");
                if (binSrc != nullptr && branch->boundaryProbeId != 0) {
                    gst_pad_remove_probe(binSrc, branch->boundaryProbeId);
                    branch->boundaryProbeId = 0;
                }
                if (binSrc != nullptr) gst_object_unref(binSrc);
            }
            const auto oldHandle = old->handle;
            const auto newHandle = branch->handle;
            branches.emplace(newHandle.opaqueId, branch);
            result.reattachments.push_back({oldHandle, newHandle});
            RecordLocked(branch.get(), branch->state, true, FailureScope::None,
                         ExecutionEventKind::Recovery);
        }
        snapshot.availability = FoundationAvailability::Available;
        snapshot.lastFailureScope = FailureScope::None;
        result.rebuilt = true;
        result.newPipelineEpoch = snapshot.pipelineEpoch;
        result.newBaseTimeNs = snapshot.baseTimeNs;
        RecordLocked(nullptr, BranchLifecycleState::Detached, true, FailureScope::None,
                     ExecutionEventKind::Recovery);
        feederWake.notify_all();
        return result;
    }
#endif

#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    // Background read-only queries. Never hold product/runtime locks while
    // asking the audio device clock/ringbuffer for progress.
    void SampleAudioOutput()
    {
        GstElement* retainedSink = nullptr;
        struct QueueSample { GstElement* appsrc; GstElement* queue; AudioCaptureRecord record; };
        std::vector<QueueSample> queueSamples;
        std::uint64_t epoch = 0;
        std::uint64_t captureClockEpoch = 0;
        std::string capturePipelineId;
        const auto now = HostNowNs();
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!snapshot.diagnosticsEnabled || sink == nullptr || now - lastAudioSampleHostNs < 100'000'000)
                return;
            lastAudioSampleHostNs = now;
            retainedSink = GST_ELEMENT(gst_object_ref(sink));
            epoch = snapshot.pipelineEpoch;
            captureClockEpoch = snapshot.presentationClockEpoch; capturePipelineId = snapshot.pipelineId;
            if (audioCapture && audioCapture->Active()) for (const auto& entry : branches) {
                const auto& branch = *entry.second;
                if (!branch.appsrc || !branch.queue) continue;
                AudioCaptureRecord r; r.stage = "buffer-levels"; r.pipelineEpoch = epoch;
                r.pipelineId = capturePipelineId; r.presentationClockEpoch = captureClockEpoch;
                r.branchId = branch.handle.opaqueId; r.sessionGeneration = branch.handle.session.generation;
                r.trackGeneration = branch.handle.trackGeneration; r.branchGeneration = branch.handle.branchGeneration;
                r.ingressBuffers = branch.ingress.size(); r.ingressBytes = branch.queuedBytes;
                r.ingressWouldBlock = branch.wouldBlockCount;
                queueSamples.push_back({GST_ELEMENT(gst_object_ref(branch.appsrc)),
                                       GST_ELEMENT(gst_object_ref(branch.queue)), std::move(r)});
            }
        }
        for (auto& q : queueSamples) {
            g_object_get(q.appsrc, "current-level-buffers", &q.record.appsrcBuffers,
                         "current-level-bytes", &q.record.appsrcBytes, "current-level-time", &q.record.appsrcTime, nullptr);
            guint buffers = 0, bytes = 0;
            g_object_get(q.queue, "current-level-buffers", &buffers, "current-level-bytes", &bytes,
                         "current-level-time", &q.record.queueTime, nullptr);
            q.record.queueBuffers = buffers; q.record.queueBytes = bytes;
            gst_object_unref(q.appsrc); gst_object_unref(q.queue);
            audioCapture->Record(std::move(q.record));
        }
        AudioOutputDiagnostics sample;
        sample.sampledHostNs = now;
        GstStructure* stats = gst_base_sink_get_stats(GST_BASE_SINK(retainedSink));
        if (stats != nullptr) {
            sample.statsValid = gst_structure_get_uint64(stats, "rendered", &sample.rendered) &&
                gst_structure_get_uint64(stats, "dropped", &sample.dropped);
            gst_structure_free(stats);
        }
        GstClock* deviceClock = nullptr;
        GstAudioRingBuffer* ring = nullptr;
        if (GST_IS_AUDIO_BASE_SINK(retainedSink)) {
            auto* audioSink = GST_AUDIO_BASE_SINK(retainedSink);
            GST_OBJECT_LOCK(audioSink);
            if (audioSink->provided_clock) deviceClock = GST_CLOCK(gst_object_ref(audioSink->provided_clock));
            if (audioSink->ringbuffer) ring = GST_AUDIO_RING_BUFFER(gst_object_ref(audioSink->ringbuffer));
            GST_OBJECT_UNLOCK(audioSink);
        }
        if (deviceClock) {
            sample.deviceInternalNs = gst_clock_get_internal_time(deviceClock);
            sample.deviceAdjustedNs = gst_clock_get_time(deviceClock);
            sample.deviceClockValid = GST_CLOCK_TIME_IS_VALID(sample.deviceInternalNs) &&
                GST_CLOCK_TIME_IS_VALID(sample.deviceAdjustedNs);
            gst_clock_get_calibration(deviceClock, &sample.calibrationInternalNs,
                &sample.calibrationExternalNs, &sample.calibrationNumerator, &sample.calibrationDenominator);
            gst_object_unref(deviceClock);
        }
        if (ring) {
            sample.ringBufferValid = true;
            sample.samplesDone = gst_audio_ring_buffer_samples_done(ring);
            sample.delaySamples = gst_audio_ring_buffer_delay(ring);
            gst_object_unref(ring);
        }
        if (audioCapture && audioCapture->Active()) {
            AudioCaptureRecord r;
            r.stage = "device-clock"; r.hostNs = sample.sampledHostNs; r.pipelineEpoch = epoch;
            r.pipelineId = capturePipelineId; r.presentationClockEpoch = captureClockEpoch;
            std::ostringstream detail;
            detail << "internal=" << sample.deviceInternalNs << " adjusted=" << sample.deviceAdjustedNs
                   << " calibrationInternal=" << sample.calibrationInternalNs
                   << " calibrationExternal=" << sample.calibrationExternalNs
                   << " numerator=" << sample.calibrationNumerator << " denominator=" << sample.calibrationDenominator
                   << " samplesDone=" << sample.samplesDone << " delayFrames=" << sample.delaySamples
                   << " rendered=" << sample.rendered << " dropped=" << sample.dropped
                   << " clockValid=" << sample.deviceClockValid << " ringValid=" << sample.ringBufferValid;
            r.detail = detail.str(); audioCapture->Record(std::move(r));
        }
        gst_object_unref(retainedSink);
        std::lock_guard<std::mutex> lock(mutex);
        if (epoch == snapshot.pipelineEpoch && !busStop.load()) snapshot.audioOutput = sample;
    }

    static GstPadProbeReturn ProgressProbe(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
            auto* progress = static_cast<StageProgress*>(data);
            GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
            progress->pts.store(GST_BUFFER_PTS(buffer), std::memory_order_relaxed);
            progress->host.store(HostNowNs(), std::memory_order_relaxed);
            if (GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_GAP)) progress->gaps.fetch_add(1, std::memory_order_relaxed);
            progress->buffers.fetch_add(1, std::memory_order_relaxed);
        }
        return GST_PAD_PROBE_OK;
    }

    static GstPadProbeReturn VideoFormatProbe(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        GstEvent* event = GST_PAD_PROBE_INFO_EVENT(info);
        if (GST_EVENT_TYPE(event) != GST_EVENT_CAPS) return GST_PAD_PROBE_OK;
        GstCaps* caps = nullptr;
        gst_event_parse_caps(event, &caps);
        double ratio = 0.0;
        const auto* format = caps && gst_caps_is_fixed(caps) && gst_caps_get_size(caps) == 1
            ? gst_caps_get_structure(caps, 0) : nullptr;
        int width = 0, height = 0, parNumerator = 1, parDenominator = 1;
        // Read raw CAPS with existing core APIs. Do not make audio-only
        // consumers eagerly depend on gstvideo before runtime bootstrap.
        if (format && gst_structure_has_name(format, "video/x-raw") &&
            gst_structure_get_int(format, "width", &width) &&
            gst_structure_get_int(format, "height", &height) &&
            (!gst_structure_has_field(format, "pixel-aspect-ratio") ||
             gst_structure_get_fraction(format, "pixel-aspect-ratio", &parNumerator, &parDenominator)) &&
            width > 0 && height > 0 && parNumerator > 0 && parDenominator > 0) {
            ratio = (static_cast<double>(width) * parNumerator) /
                (static_cast<double>(height) * parDenominator);
        }
        // Streaming callbacks publish only negotiated format; the product
        // control lane owns debounce and graph mutations. Keep this probe
        // after readiness so later source orientation changes remain visible.
        static_cast<std::atomic<double>*>(data)->store(ratio, std::memory_order_relaxed);
        return GST_PAD_PROBE_OK;
    }

    // A force-live compositor can render the background or a different pad
    // before this branch has contributed a single pixel. Correlate a real
    // selected input with the resulting composite, not a global frame count.
    struct FirstVideoFrame {
        GstAggregatorPad* pad;
        GstBaseSink* sink;
        std::shared_ptr<std::atomic<bool>> rendered;
        GstClockTime selectedPts = GST_CLOCK_TIME_NONE;
        guint64 before = 0;
        ~FirstVideoFrame() { gst_object_unref(pad); gst_object_unref(sink); }

        static void Selected(GstAggregator* mixer, GstSegment*, guint64 pts, guint64,
                             guint64, GstStructure*, gpointer data)
        {
            auto& frame = *static_cast<FirstVideoFrame*>(data);
            if (frame.rendered->load(std::memory_order_relaxed)) return;
            // Video goes directly through capsfilter to the sink. By the next
            // selection the previous push has completed, including sync/drop.
            guint64 count = 0;
            auto* stats = gst_base_sink_get_stats(frame.sink);
            const bool valid = stats && gst_structure_get_uint64(stats, "rendered", &count);
            if (stats) gst_structure_free(stats);
            if (valid && GST_CLOCK_TIME_IS_VALID(frame.selectedPts) && count > frame.before) {
                auto* last = gst_base_sink_get_last_sample(frame.sink);
                auto* buffer = last ? gst_sample_get_buffer(last) : nullptr;
                const bool matched = buffer && GST_BUFFER_PTS(buffer) == frame.selectedPts;
                if (last) gst_sample_unref(last);
                if (matched) {
                    frame.rendered->store(true, std::memory_order_release);
                    return;
                }
            }
            frame.selectedPts = GST_CLOCK_TIME_NONE;
            if (!valid || !GST_CLOCK_TIME_IS_VALID(pts)) return;
            auto* sample = gst_aggregator_peek_next_sample(mixer, frame.pad);
            auto* buffer = sample ? gst_sample_get_buffer(sample) : nullptr;
            if (buffer && !GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_GAP)) {
                frame.selectedPts = pts;
                frame.before = count;
            }
            if (sample) gst_sample_unref(sample);
        }
    };

    void WatchFirstVideoFrameLocked(BranchData& branch, bool visible, std::uint64_t binding)
    {
        if (branch.firstFrameHandler && (!visible || branch.handle.slotBindingGeneration != binding)) {
            g_signal_handler_disconnect(mixer, branch.firstFrameHandler);
            branch.firstFrameHandler = 0;
            branch.firstFrameRendered.reset();
        }
        if (!visible || branch.firstFrameHandler) return;
        // Never borrow BranchData on the streaming thread. An in-flight
        // callback after detach can only publish to its retired binding.
        branch.firstFrameRendered = std::make_shared<std::atomic<bool>>(false);
        auto* frame = new FirstVideoFrame{GST_AGGREGATOR_PAD(gst_object_ref(branch.mixerPad)),
            GST_BASE_SINK(gst_object_ref(sink)), branch.firstFrameRendered};
        branch.firstFrameHandler = g_signal_connect_data(mixer, "samples-selected",
            G_CALLBACK(FirstVideoFrame::Selected), frame,
            [](gpointer data, GClosure*) { delete static_cast<FirstVideoFrame*>(data); }, G_CONNECT_DEFAULT);
    }

    static GstPadProbeReturn OutputProbe(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        if ((GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) != 0) {
            auto* self = static_cast<Impl*>(data);
            if (self->audioCapture) {
                try { AttachAudioDeviceDiagnostic(self->sink, self->audioCapture, self->snapshot.pipelineEpoch,
                                                  self->snapshot.pipelineId, self->snapshot.presentationClockEpoch); }
                catch (...) { /* diagnostic admission cannot interrupt rendering */ }
            }
            self->outputProgress.fetch_add(1, std::memory_order_relaxed);
            if (self->snapshot.diagnosticsEnabled) ProgressProbe(nullptr, info, &self->sinkProgress);
        }
        return GST_PAD_PROBE_OK;
    }

    static GstPadProbeReturn BranchBoundaryProbe(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        if ((GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) == 0) {
            return GST_PAD_PROBE_OK;
        }
        auto* branch = static_cast<BranchData*>(data);
        if (branch == nullptr || branch->owner == nullptr) {
            return GST_PAD_PROBE_DROP;
        }
        // Raw synthetic branches use the first buffer only as a readiness
        // boundary. Encoded HID video cannot do that: its first accepted
        // buffer is the safe IDR/config AU and dropping it would let a later
        // delta frame activate a decoder that has never seen its keyframe.
        const auto primingResult = branch->encodedDescriptor.has_value()
            ? GST_PAD_PROBE_OK
            : GST_PAD_PROBE_DROP;
        if (branch->readyMutationPending.exchange(true, std::memory_order_acq_rel)) {
            return primingResult;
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
        return primingResult;
    }

    void ApplyVideoOutputCapsLocked()
    {
        // Keep layout coordinates and D3D11 memory while changing the
        // compositor cadence. The range lets slower sources keep their rate.
        auto fields = ",width=" + std::to_string(canvasWidth) +
            ",height=" + std::to_string(canvasHeight) + ",pixel-aspect-ratio=1/1";
        if (snapshot.videoFrameRateLimit != 0) {
            fields += ",framerate=(fraction)[0/1," +
                std::to_string(snapshot.videoFrameRateLimit) + "/1]";
        }
        GstCaps* caps = gst_caps_from_string(
            ("video/x-raw(memory:D3D11Memory)" + fields + ";video/x-raw" + fields).c_str());
        g_object_set(videoCapsFilter, "caps", caps, nullptr);
        gst_caps_unref(caps);
    }

    bool BuildPipelineLocked()
    {
        pipeline = gst_pipeline_new(kind == nearcast::presentation::MediaKind::Video
                                        ? "nearcast-video-presentation"
                                        : "nearcast-audio-presentation");
        // Each shared graph outlives any one input. With inactive pads
        // ignored, a non-forced-live aggregator can EOS before a new input's
        // caps/allocation query completes (or while no input is producing).
        // Its stopped task then cannot consume the decoder's queued query.
        // force-live is construct-only; setting it after creation is too late.
        mixer = kind == nearcast::presentation::MediaKind::Audio
            ? gst_element_factory_make_full("audiomixer", "force-live", TRUE, nullptr)
            : gst_element_factory_make_full("d3d11compositor", "force-live", TRUE, nullptr);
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
        if (kind == nearcast::presentation::MediaKind::Video &&
            outputMode == PresentationOutputMode::Product && snapshot.videoWindowHandle) {
            if (!GST_IS_VIDEO_OVERLAY(sink)) { DestroyPipelineLocked(); return false; }
            // Reapplied on shared rebuild. Native host remains alive until Stop joins.
            gst_video_overlay_set_window_handle(GST_VIDEO_OVERLAY(sink),snapshot.videoWindowHandle);
            gst_video_overlay_handle_events(GST_VIDEO_OVERLAY(sink),FALSE);
        }
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(mixer), "ignore-inactive-pads") !=
            nullptr) {
            g_object_set(mixer, "ignore-inactive-pads", TRUE, nullptr);
        }
        if (kind == nearcast::presentation::MediaKind::Video &&
            g_object_class_find_property(G_OBJECT_GET_CLASS(mixer), "adapter") != nullptr) {
            g_object_set(mixer, "adapter", 0, "background", 1, nullptr); // black
        }
        if (kind == nearcast::presentation::MediaKind::Video)
            g_object_set(mixer, "emit-signals", TRUE, nullptr);
        if (outputMode == PresentationOutputMode::SyntheticTest) {
            g_object_set(sink, "sync", FALSE, "async", FALSE, nullptr);
        } else if (kind == nearcast::presentation::MediaKind::Audio) {
            if (!ConfigureAudioSinkClockTrial(sink)) {
                DestroyPipelineLocked();
                return false;
            }
        }
        if (outputMode == PresentationOutputMode::Product &&
            kind == nearcast::presentation::MediaKind::Video &&
            g_object_class_find_property(G_OBJECT_GET_CLASS(sink), "adapter") != nullptr) {
            g_object_set(sink, "adapter", 0, "force-aspect-ratio", TRUE, nullptr);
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
            videoCapsFilter = gst_element_factory_make("capsfilter", nullptr);
            if (videoCapsFilter == nullptr) {
                DestroyPipelineLocked();
                return false;
            }
            // Let an in-flight frame finish on the old caps during renegotiation.
            gst_util_set_object_arg(G_OBJECT(videoCapsFilter), "caps-change-mode", "delayed");
            ApplyVideoOutputCapsLocked();
            gst_bin_add_many(GST_BIN(pipeline), videoCapsFilter, sink, nullptr);
        }
        const bool linked = kind == nearcast::presentation::MediaKind::Audio
                                ? gst_element_link_many(mixer, audioConvert, audioResample,
                                                        audioCapsFilter, sink, nullptr)
                                : gst_element_link_many(mixer, videoCapsFilter, sink, nullptr);
        if (!linked) {
            DestroyPipelineLocked();
            return false;
        }
        gst_pipeline_use_clock(GST_PIPELINE(pipeline), clock);
        gst_element_set_start_time(pipeline, GST_CLOCK_TIME_NONE);
        snapshot.baseTimeNs = gst_clock_get_time(clock);
        gst_element_set_base_time(pipeline, snapshot.baseTimeNs);
        if (audioCapture) {
            AudioCaptureRecord config; config.stage = "sink-config"; config.pipelineEpoch = snapshot.pipelineEpoch;
            config.pipelineId = snapshot.pipelineId; config.presentationClockEpoch = snapshot.presentationClockEpoch;
            if (GST_IS_AUDIO_BASE_SINK(sink)) {
                gint64 bufferTime = 0, latencyTime = 0, drift = 0; guint64 alignment = 0, wait = 0;
                gint method = 0; gboolean provideClock = FALSE, sync = FALSE;
                g_object_get(sink, "buffer-time", &bufferTime, "latency-time", &latencyTime,
                             "drift-tolerance", &drift, "alignment-threshold", &alignment, "discont-wait", &wait,
                             "slave-method", &method, "provide-clock", &provideClock, "sync", &sync, nullptr);
                config.detail = "bufferTimeUs=" + std::to_string(bufferTime) + " latencyTimeUs=" + std::to_string(latencyTime)
                    + " driftToleranceUs=" + std::to_string(drift) + " alignmentThresholdNs=" + std::to_string(alignment)
                    + " discontWaitNs=" + std::to_string(wait) + " slave="
                    + (method == GST_AUDIO_BASE_SINK_SLAVE_NONE ? "NONE" :
                       method == GST_AUDIO_BASE_SINK_SLAVE_RESAMPLE ? "RESAMPLE" : "OTHER")
                    + " slaveValue=" + std::to_string(method)
                    + " provideClock=" + (provideClock ? "true" : "false")
                    + " sync=" + (sync ? "true" : "false") + " master=GstSystemClock";
            } else config.detail = "synthetic=true noPhysicalDevice=true";
            audioCapture->Record(std::move(config));
            AudioCaptureRecord r; r.stage = "after-mixer"; r.pipelineEpoch = snapshot.pipelineEpoch;
            r.pipelineId = snapshot.pipelineId; r.presentationClockEpoch = snapshot.presentationClockEpoch;
            GstPad* mixSrc = gst_element_get_static_pad(mixer, "src");
            InstallAudioDiagnosticTap(mixSrc, audioCapture, r); gst_object_unref(mixSrc);
            InstallAudioMixerDiagnostic(mixer, audioCapture, snapshot.pipelineEpoch, snapshot.pipelineId, snapshot.presentationClockEpoch);
            GstPad* input = gst_element_get_static_pad(sink, "sink"); r.stage = "sink-input";
            InstallAudioDiagnosticTap(input, audioCapture, r); gst_object_unref(input);
        }
        if (snapshot.diagnosticsEnabled) {
            mixedProgress.Reset();
            sinkProgress.Reset();
            snapshot.audioOutput = {};
            GstPad* mixSrc = gst_element_get_static_pad(mixer, "src");
            gst_pad_add_probe(mixSrc, GST_PAD_PROBE_TYPE_BUFFER, &Impl::ProgressProbe, &mixedProgress, nullptr);
            gst_object_unref(mixSrc);
        }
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
                 {mixer, sink, audioConvert, audioResample, audioCapsFilter, videoCapsFilter}) {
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
            if (videoCapsFilter != nullptr)
                gst_object_unref(videoCapsFilter);
        }
        pipeline = nullptr;
        mixer = nullptr;
        sink = nullptr;
        audioConvert = nullptr;
        audioResample = nullptr;
        audioCapsFilter = nullptr;
        videoCapsFilter = nullptr;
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
        const bool encoded = branch.encodedDescriptor.has_value();
        GstCaps* caps = nullptr;
        if (!encoded && kind == nearcast::presentation::MediaKind::Video) {
            const auto capsText = std::string("video/x-raw,format=BGRA,width=") +
                                  std::to_string(width) + ",height=" + std::to_string(height) +
                                  ",framerate=30/1";
            caps = gst_caps_from_string(capsText.c_str());
        } else if (!encoded) {
            caps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "F32LE", "rate",
                                       G_TYPE_INT, 48000, "channels", G_TYPE_INT, 2, "layout",
                                       G_TYPE_STRING, "interleaved", nullptr);
        } else if (kind == nearcast::presentation::MediaKind::Video) {
            const auto codec = nearcast::media::CanonicalVideoCodecName(
                branch.encodedDescriptor->codec);
            caps = gst_caps_new_simple(
                codec == "h265" ? "video/x-h265" : "video/x-h264",
                "stream-format", G_TYPE_STRING, "byte-stream",
                "alignment", G_TYPE_STRING, "au", nullptr);
            branch.parser = gst_element_factory_make(
                codec == "h265" ? "h265parse" : "h264parse", nullptr);
            // The product path must retain the selected D3D11 decode domain.
            // Synthetic execution is deliberately hardware-independent so
            // the exact same encoded adapter/branch lifecycle remains a
            // deterministic CI oracle on headless Windows runners.
            const bool syntheticOutput = outputMode == PresentationOutputMode::SyntheticTest;
            branch.decoder = gst_element_factory_make(
                syntheticOutput
                    ? (codec == "h265" ? "avdec_h265" : "avdec_h264")
                    : (codec == "h265" ? "d3d11h265dec" : "d3d11h264dec"),
                nullptr);
            branch.converter = gst_element_factory_make(
                syntheticOutput ? "videoconvert" : "d3d11convert", nullptr);
            branch.capsFilter = gst_element_factory_make("capsfilter", nullptr);
            if (branch.parser == nullptr || branch.decoder == nullptr ||
                branch.converter == nullptr || branch.capsFilter == nullptr) {
                if (caps != nullptr) gst_caps_unref(caps);
                return false;
            }
            GstCaps* outputCaps = gst_caps_from_string(
                syntheticOutput ? "video/x-raw,format=BGRA"
                                : "video/x-raw(memory:D3D11Memory)");
            if (outputCaps == nullptr) {
                gst_caps_unref(caps);
                return false;
            }
            g_object_set(branch.capsFilter, "caps", outputCaps, nullptr);
            gst_caps_unref(outputCaps);
        } else {
            const auto spec = nearcast::media::gstreamer::ResolveAudioInputCaps(*branch.encodedDescriptor);
            if (!spec) return false;
            caps = gst_caps_new_empty_simple(spec.mediaType.c_str());
            const bool pcm = spec.mediaType == "audio/x-raw";
            const bool alac = spec.mediaType == "audio/x-alac";
            // Preserve legacy ADTS/LOAS parser negotiation. New restored
            // protocol/raw formats carry an explicit negotiated format.
            if (pcm || alac || spec.streamFormat == "raw" ||
                branch.encodedDescriptor->timingBasis == nearcast::media::MediaTimingBasis::RecoveredLocalNtp)
                gst_caps_set_simple(caps, "rate", G_TYPE_INT, static_cast<int>(spec.sampleRate),
                    "channels", G_TYPE_INT, static_cast<int>(spec.channels), nullptr);
            if (pcm) gst_caps_set_simple(caps, "format", G_TYPE_STRING, spec.pcmFormat.c_str(),
                "layout", G_TYPE_STRING, "interleaved", nullptr);
            else gst_caps_set_simple(caps, "mpegversion", G_TYPE_INT, 4,
                "stream-format", G_TYPE_STRING, spec.streamFormat.c_str(), nullptr);
            if (!spec.codecData.empty()) {
                GstBuffer* config = gst_buffer_new_allocate(nullptr, spec.codecData.size(), nullptr);
                if (!config) { gst_caps_unref(caps); return false; }
                gst_buffer_fill(config, 0, spec.codecData.data(), spec.codecData.size());
                // Function import, not GST_TYPE_BUFFER's data import: the
                // product intentionally delay-loads the GStreamer runtime.
                gst_caps_set_simple(caps, "codec_data", gst_buffer_get_type(), config, nullptr);
                gst_buffer_unref(config);
            }
            const bool framed = pcm || alac || spec.streamFormat == "raw";
            branch.parser = gst_element_factory_make(framed ? "identity" : "aacparse", nullptr);
            if (pcm || alac || spec.streamFormat == "raw") {
                branch.decoder = gst_element_factory_make(pcm ? "identity" : (alac ? "avdec_alac" : "avdec_aac"), nullptr);
            } else {
                for (const char* candidate : {"fdkaacdec", "faad", "avdec_aac"}) {
                    branch.decoder = gst_element_factory_make(candidate, nullptr);
                    if (branch.decoder != nullptr) break;
                }
            }
            branch.converter = gst_element_factory_make("audioconvert", nullptr);
            branch.resampler = gst_element_factory_make("audioresample", nullptr);
            branch.capsFilter = gst_element_factory_make("capsfilter", nullptr);
            if (branch.parser == nullptr || branch.decoder == nullptr ||
                branch.converter == nullptr || branch.resampler == nullptr ||
                branch.capsFilter == nullptr) {
                if (caps != nullptr) gst_caps_unref(caps);
                return false;
            }
            GstCaps* outputCaps = gst_caps_from_string(
                "audio/x-raw,format=F32LE,rate=48000,channels=2,layout=interleaved");
            if (outputCaps == nullptr) {
                gst_caps_unref(caps);
                return false;
            }
            g_object_set(branch.capsFilter, "caps", outputCaps, nullptr);
            gst_caps_unref(outputCaps);
        }
        if (caps == nullptr) return false;
        g_object_set(branch.appsrc, "caps", caps, "format", GST_FORMAT_TIME, "is-live", TRUE,
                     "block", FALSE, "do-timestamp", FALSE, nullptr);
        gst_caps_unref(caps);
        // NearCast supplies already-allocated ingress buffers. Do not forward
        // appsrc's allocation query through the per-session queue: GstQueue
        // serializes that query onto its source task, which can wait on the
        // shared mixer while branch teardown is waiting for the same task.
        // Decoder output allocation still negotiates with the D3D11 mixer.
        GstPad* appsrcSrc = gst_element_get_static_pad(branch.appsrc, "src");
        if (appsrcSrc == nullptr) return false;
        const auto inputAllocationProbeId = gst_pad_add_probe(
            appsrcSrc,
            static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_QUERY_DOWNSTREAM |
                                         GST_PAD_PROBE_TYPE_PUSH),
            [](GstPad*, GstPadProbeInfo* info, gpointer) {
                return GST_QUERY_TYPE(GST_PAD_PROBE_INFO_QUERY(info)) == GST_QUERY_ALLOCATION
                    ? GST_PAD_PROBE_DROP
                    : GST_PAD_PROBE_OK;
            }, nullptr, nullptr);
        gst_object_unref(appsrcSrc);
        if (inputAllocationProbeId == 0) return false;
        g_object_set(branch.queue, "max-size-buffers", static_cast<guint>(bufferCapacity),
                     "max-size-bytes",
                     static_cast<guint>(std::min<std::size_t>(byteCapacity, G_MAXUINT)),
                     "max-size-time", static_cast<guint64>(0), nullptr);
        if (!encoded) {
            gst_bin_add_many(GST_BIN(branch.bin), branch.appsrc, branch.queue, nullptr);
        } else if (kind == nearcast::presentation::MediaKind::Video) {
            gst_bin_add_many(GST_BIN(branch.bin), branch.appsrc, branch.queue, branch.parser,
                             branch.decoder, branch.converter, branch.capsFilter, nullptr);
        } else {
            gst_bin_add_many(GST_BIN(branch.bin), branch.appsrc, branch.queue, branch.parser,
                             branch.decoder, branch.converter, branch.resampler,
                             branch.capsFilter, nullptr);
        }
        const bool branchLinked = !encoded
            ? gst_element_link(branch.appsrc, branch.queue)
            : (kind == nearcast::presentation::MediaKind::Video
                ? gst_element_link_many(branch.appsrc, branch.queue, branch.parser,
                                        branch.decoder, branch.converter, branch.capsFilter,
                                        nullptr)
                : gst_element_link_many(branch.appsrc, branch.queue, branch.parser,
                                        branch.decoder, branch.converter, branch.resampler,
                                        branch.capsFilter, nullptr));
        if (!branchLinked) {
            return false;
        }
        GstElement* terminal = encoded ? branch.capsFilter : branch.queue;
        if (audioCapture) {
            AudioCaptureRecord r; r.stage = "decoded"; r.pipelineEpoch = branch.handle.pipelineEpoch;
            r.pipelineId = snapshot.pipelineId; r.presentationClockEpoch = snapshot.presentationClockEpoch;
            r.branchId = branch.handle.opaqueId; r.sessionGeneration = branch.handle.session.generation;
            r.trackGeneration = branch.handle.trackGeneration; r.branchGeneration = branch.handle.branchGeneration;
            GstPad* decoded = gst_element_get_static_pad(branch.decoder ? branch.decoder : branch.queue, "src");
            InstallAudioDiagnosticTap(decoded, audioCapture, r); gst_object_unref(decoded);
            r.stage = "before-mixer";
            GstPad* pcm = gst_element_get_static_pad(terminal, "src");
            InstallAudioDiagnosticTap(pcm, audioCapture, r, branch.appsrc, branch.queue); gst_object_unref(pcm);
            r.stage = "branch-config";
            guint64 appBytes = 0, appBuffers = 0, appTime = 0;
            g_object_get(branch.appsrc, "max-bytes", &appBytes, "max-buffers", &appBuffers, "max-time", &appTime, nullptr);
            r.detail = "ingressMaxBuffers=" + std::to_string(bufferCapacity) + " ingressMaxBytes=" + std::to_string(byteCapacity)
                + " appsrcMaxBytes=" + std::to_string(appBytes) + " appsrcMaxBuffers=" + std::to_string(appBuffers)
                + " appsrcMaxTime=" + std::to_string(appTime) + " appsrcBlock=false queueMaxTime=0"
                + (branch.encodedDescriptor ? " codec=" + branch.encodedDescriptor->codec : " synthetic=true");
            audioCapture->Record(std::move(r));
        }
        if (kind == nearcast::presentation::MediaKind::Video) {
            GstPad* decodedSrc = gst_element_get_static_pad(encoded ? branch.decoder : branch.queue, "src");
            if (decodedSrc == nullptr) return false;
            const auto sourceFormatProbe = gst_pad_add_probe(
                decodedSrc, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, &Impl::VideoFormatProbe,
                &branch.decodedVideoDisplayAspectRatio, nullptr);
            gst_object_unref(decodedSrc);
            if (sourceFormatProbe == 0) return false;
        }
        if (snapshot.diagnosticsEnabled) {
            if (branch.decoder) {
                GstPad* decoded = gst_element_get_static_pad(branch.decoder, "src");
                gst_pad_add_probe(decoded, GST_PAD_PROBE_TYPE_BUFFER, &Impl::ProgressProbe, &branch.decodedProgress, nullptr);
                gst_object_unref(decoded);
            }
            GstPad* pcm = gst_element_get_static_pad(terminal, "src");
            gst_pad_add_probe(pcm, GST_PAD_PROBE_TYPE_BUFFER, &Impl::ProgressProbe, &branch.pcmProgress, nullptr);
            gst_object_unref(pcm);
        }
        GstPad* terminalSrc = gst_element_get_static_pad(terminal, "src");
        GstPad* ghostSrc = terminalSrc == nullptr ? nullptr : gst_ghost_pad_new("src", terminalSrc);
        if (terminalSrc != nullptr)
            gst_object_unref(terminalSrc);
        if (ghostSrc == nullptr || !gst_element_add_pad(branch.bin, ghostSrc)) {
            if (ghostSrc != nullptr)
                gst_object_unref(ghostSrc);
            return false;
        }
        if (!gst_bin_add(GST_BIN(pipeline), branch.bin)) {
            return false;
        }
        branch.mixerPad = gst_element_request_pad_simple(mixer, "sink_%u");
        if (audioCapture && branch.mixerPad) TagAudioDiagnosticBranch(branch.mixerPad, branch.handle.opaqueId);
        GstPad* binSrc = gst_element_get_static_pad(branch.bin, "src");
        const bool linked = branch.mixerPad != nullptr && binSrc != nullptr &&
                            gst_pad_link(binSrc, branch.mixerPad) == GST_PAD_LINK_OK;
        if (!linked) {
            if (binSrc != nullptr)
                gst_object_unref(binSrc);
            return false;
        }
        if (kind == nearcast::presentation::MediaKind::Video) {
            if (gst_pad_add_probe(binSrc, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                                  &Impl::VideoFormatProbe, &branch.videoDisplayAspectRatio, nullptr) == 0) {
                gst_object_unref(binSrc);
                return false;
            }
        } else if (kind == nearcast::presentation::MediaKind::Audio) {
            // Flush the session's appsrc/queue/decoder, not the shared mixer.
            // Even FLUSH_STOP(reset_time=false) resets an aggregator when this
            // is its only input. Keep the recovery segment flowing afterwards
            // so the renewed PCM is positioned on the existing output timeline.
            // The probe owns no branch state and lives until this pad is freed.
            const auto flushFence = gst_pad_add_probe(
                binSrc,
                static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM |
                                             GST_PAD_PROBE_TYPE_EVENT_FLUSH),
                [](GstPad*, GstPadProbeInfo* info, gpointer) {
                    const auto event = GST_EVENT_TYPE(GST_PAD_PROBE_INFO_EVENT(info));
                    return event == GST_EVENT_FLUSH_START || event == GST_EVENT_FLUSH_STOP
                        ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
                }, nullptr, nullptr);
            if (flushFence == 0) {
                gst_object_unref(binSrc);
                return false;
            }
        }
        branch.boundaryProbeId = gst_pad_add_probe(binSrc, GST_PAD_PROBE_TYPE_BUFFER,
                                                   &Impl::BranchBoundaryProbe, &branch, nullptr);
        gst_object_unref(binSrc);
        if (kind == nearcast::presentation::MediaKind::Video &&
            g_object_class_find_property(G_OBJECT_GET_CLASS(branch.mixerPad), "alpha") != nullptr) {
            g_object_set(branch.mixerPad, "alpha", 0.0, nullptr);
            gst_util_set_object_arg(G_OBJECT(branch.mixerPad), "sizing-policy", "keep-aspect-ratio");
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
        if (branch.firstFrameHandler) WatchFirstVideoFrameLocked(branch, false, 0);
        // A factory/link failure may occur before all elements are adopted by
        // the branch bin.  Release those parentless objects while their
        // pointers are still valid; unreffing the bin below owns the rest.
        for (GstElement* element : {branch.appsrc, branch.queue, branch.parser,
                                    branch.decoder, branch.converter, branch.resampler,
                                    branch.capsFilter}) {
            if (element != nullptr && GST_OBJECT_PARENT(element) == nullptr) {
                gst_object_unref(element);
            }
        }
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
        }
        branch.bin = nullptr;
        branch.appsrc = nullptr;
        branch.queue = nullptr;
        branch.parser = nullptr;
        branch.decoder = nullptr;
        branch.converter = nullptr;
        branch.resampler = nullptr;
        branch.capsFilter = nullptr;
    }
#endif

    bool Start(void* retainedClock, const std::string& clockIdentity,
               std::uint64_t presentationClockEpoch, PresentationOutputMode mode,
               std::uint32_t widthValue, std::uint32_t heightValue, std::size_t buffers,
               std::size_t bytes, std::uint32_t canvasWidthValue, std::uint32_t canvasHeightValue,
               bool audioDiagnostics, std::uintptr_t videoWindowHandle)
    {
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        if (retainedClock == nullptr)
            return false;
        if (kind == nearcast::presentation::MediaKind::Video &&
            !nearcast::presentation::IsCanvasSizeSupported(canvasWidthValue, canvasHeightValue)) {
            gst_object_unref(retainedClock);
            return false;
        }
        auto future = graph.Invoke([this, retainedClock, clockIdentity, presentationClockEpoch,
                                    mode, widthValue, heightValue, buffers, bytes,
                                    canvasWidthValue, canvasHeightValue, audioDiagnostics, videoWindowHandle]() {
            std::lock_guard<std::mutex> lock(mutex);
            if (started) {
                gst_object_unref(retainedClock);
                return false;
            }
            clock = GST_CLOCK(retainedClock);
            snapshot.clockIdentity = clockIdentity;
            snapshot.presentationClockEpoch = presentationClockEpoch;
            outputMode = mode;
            snapshot.diagnosticsEnabled = audioDiagnostics && kind == nearcast::presentation::MediaKind::Audio;
            width = widthValue;
            height = heightValue;
            canvasWidth = canvasWidthValue;
            canvasHeight = canvasHeightValue;
            snapshot.videoWindowHandle = kind == nearcast::presentation::MediaKind::Video ? videoWindowHandle : 0;
            snapshot.videoFrameRateLimit = 0;
            bufferCapacity = std::max<std::size_t>(1, buffers);
            byteCapacity = std::max<std::size_t>(1, bytes);
            snapshot.pipelineEpoch = 1;
            snapshot.availability = FoundationAvailability::Available;
            if (kind == nearcast::presentation::MediaKind::Audio) {
                try { audioCapture = AudioDiagnosticCapture::FromEnvironment(snapshot.pipelineId); }
                catch (...) {
                    // Invalid explicit capture requests fail startup; never silently
                    // run a supposed diagnostic session without its evidence.
                    gst_object_unref(clock); clock = nullptr;
                    snapshot.availability = FoundationAvailability::CapabilityUnavailable;
                    return false;
                }
                snapshot.diagnosticsEnabled = snapshot.diagnosticsEnabled || bool(audioCapture);
            }
            if (!BuildPipelineLocked()) {
                if (audioCapture) audioCapture->Stop();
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
        busStop.store(false, std::memory_order_release);
        busThread = std::thread([this]() { PollBus(); });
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
        (void)canvasWidthValue;
        (void)canvasHeightValue;
        (void)audioDiagnostics;
        (void)videoWindowHandle;
        snapshot.availability = FoundationAvailability::BuildDisabled;
        return false;
#endif
    }

    void Stop()
    {
        busStop.store(true, std::memory_order_release);
        if (busThread.joinable()) busThread.join();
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
        if (audioCapture) audioCapture->Stop();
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
                std::shared_ptr<BranchData> wrapped;
                for (auto& entry : branches) {
                    auto& candidate = *entry.second;
                    if (candidate.ingress.empty() ||
                        (candidate.state != BranchLifecycleState::Priming &&
                         candidate.state != BranchLifecycleState::Active)) {
                        continue;
                    }
                    if (entry.first > lastServicedBranchId &&
                        (!branch || entry.first < branch->handle.opaqueId)) {
                        branch = entry.second;
                    }
                    if (!wrapped || entry.first < wrapped->handle.opaqueId) {
                        wrapped = entry.second;
                    }
                }
                if (!branch) {
                    branch = wrapped;
                }
                if (branch) {
                    auto& candidate = *branch;
                    sample = std::move(candidate.ingress.front());
                    candidate.ingress.pop_front();
                    candidate.queuedBytes -= sample.payload.size();
                    ++candidate.serviceCount;
                    lastServicedBranchId = candidate.handle.opaqueId;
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
                if (sample.recovery == BranchRecoveryAction::ResetBranch) {
                    continue;
                }
                if (sample.recovery == BranchRecoveryAction::FlushSegment) {
                    gst_element_send_event(branch->appsrc, gst_event_new_flush_start());
                    // A branch recovery must not reset the shared pipeline's
                    // running-time origin or the other sessions' output clock.
                    gst_element_send_event(branch->appsrc, gst_event_new_flush_stop(FALSE));
                }
                if (sample.recovery == BranchRecoveryAction::NewSegment ||
                    sample.recovery == BranchRecoveryAction::FlushSegment) {
                    GstSegment segment;
                    gst_segment_init(&segment, GST_FORMAT_TIME);
                    segment.start = mapped.timestamp->ptsNs;
                    segment.time = mapped.timestamp->ptsNs;
                    // PTS is already in pipeline running-time coordinates.
                    // Keep that position when starting a replacement segment;
                    // base=0 would map PTS back to zero and the live mixer would
                    // discard it as older than its current output position.
                    segment.base = mapped.timestamp->ptsNs;
                    gst_element_send_event(branch->appsrc, gst_event_new_segment(&segment));
                }
                GstBuffer* buffer =
                    gst_buffer_new_allocate(nullptr, sample.payload.size(), nullptr);
                if (buffer == nullptr)
                    continue;
                gst_buffer_fill(buffer, 0, sample.payload.data(), sample.payload.size());
                GST_BUFFER_PTS(buffer) = mapped.timestamp->ptsNs;
                GST_BUFFER_DTS(buffer) = mapped.timestamp->dtsNs;
                GST_BUFFER_DURATION(buffer) = mapped.timestamp->durationNs;
                if (audioCapture && audioCapture->Active()) {
                    AudioCaptureRecord r; r.stage = "appsrc-submit";
                    r.pipelineId = snapshot.pipelineId; r.presentationClockEpoch = snapshot.presentationClockEpoch;
                    r.pipelineEpoch = branch->handle.pipelineEpoch; r.branchId = branch->handle.opaqueId;
                    r.sessionGeneration = branch->handle.session.generation; r.trackGeneration = branch->handle.trackGeneration;
                    r.branchGeneration = branch->handle.branchGeneration; r.segmentRevision = sample.target.mappingRevision;
                    r.pts = mapped.timestamp->ptsNs; r.dts = mapped.timestamp->dtsNs; r.duration = mapped.timestamp->durationNs;
                    r.ingressBuffers = branch->ingress.size(); r.ingressBytes = branch->queuedBytes;
                    r.ingressWouldBlock = branch->wouldBlockCount;
                    r.detail = "targetClockNs=" + std::to_string(sample.target.targetClockTimeNs)
                        + " mapperSegment=" + std::to_string(sample.target.mapperSegmentId)
                        + " recovery=" + std::to_string(static_cast<int>(sample.recovery))
                        + " discontinuity=" + std::to_string(mapped.timestamp->discontinuity);
                    audioCapture->Record(std::move(r));
                }
                if (mapped.timestamp->discontinuity ||
                    sample.recovery != BranchRecoveryAction::None) {
                    GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DISCONT);
                }
                const auto flow = gst_app_src_push_buffer(GST_APP_SRC(branch->appsrc), buffer);
                if (flow != GST_FLOW_OK) {
                    snapshot.lastFailureScope = SessionFailure();
                    continue;
                }
                ++successfulServiceSequence;
                branch->lastServiceSequence = successfulServiceSequence;
                branch->maximumEligibleServiceGap = std::max(
                    branch->maximumEligibleServiceGap,
                    branch->eligibleOtherServicesSinceLast);
                branch->eligibleOtherServicesSinceLast = 0;
                for (auto& entry : branches) {
                    auto& other = *entry.second;
                    if (entry.first == branch->handle.opaqueId)
                        continue;
                    if (!other.ingress.empty() &&
                        (other.state == BranchLifecycleState::Priming ||
                         other.state == BranchLifecycleState::Active)) {
                        ++other.eligibleOtherServicesSinceLast;
                    } else {
                        other.eligibleOtherServicesSinceLast = 0;
                    }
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
    std::thread busThread;
    std::atomic<bool> busStop{false};
    FailureCallback failureCallback;
    bool feederStop = false;
    bool started = false;
    PresentationOutputMode outputMode = PresentationOutputMode::Product;
    std::uint32_t width = 64;
    std::uint32_t height = 64;
    std::uint32_t canvasWidth = nearcast::presentation::kDefaultCanvasWidth;
    std::uint32_t canvasHeight = nearcast::presentation::kDefaultCanvasHeight;
    std::size_t bufferCapacity = 1;
    StageProgress mixedProgress, sinkProgress;
    std::shared_ptr<AudioDiagnosticCapture> audioCapture;
    std::uint64_t lastAudioSampleHostNs = 0;
    std::size_t byteCapacity = 1;
    std::uint64_t nextBranchId = 0;
    std::uint64_t lastServicedBranchId = 0;
    std::uint64_t successfulServiceSequence = 0;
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
    GstElement* videoCapsFilter = nullptr;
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
                                        std::size_t byteCapacity, std::uint32_t canvasWidth,
                                        std::uint32_t canvasHeight, bool audioDiagnostics,
                                        std::uintptr_t videoWindowHandle)
{
    const auto snapshot = clock.Snapshot();
    if (snapshot.availability != FoundationAvailability::Available)
        return false;
    return impl_->Start(clock.RetainNativeClock(), snapshot.clockIdentity,
                        snapshot.presentationClockEpoch, mode, width, height, bufferCapacity,
                        byteCapacity, canvasWidth, canvasHeight, audioDiagnostics, videoWindowHandle);
}

void ProductPresentationPipeline::Stop() { impl_->Stop(); }

std::future<bool> ProductPresentationPipeline::SetVideoFrameRateLimit(std::uint32_t maxFps)
{
    return impl_->graph.Invoke([this, maxFps]() {
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->started || !impl_->videoCapsFilter || maxFps > G_MAXINT) return false;
        if (impl_->snapshot.videoFrameRateLimit != maxFps) {
            impl_->snapshot.videoFrameRateLimit = maxFps;
            impl_->ApplyVideoOutputCapsLocked();
        }
        return true;
#else
        (void)maxFps;
        return false;
#endif
    });
}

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

std::future<BranchCommandResult> ProductPresentationPipeline::PrepareEncodedBranch(
    const nearcast::presentation::SessionKey& session,
    const nearcast::media::EncodedMediaDescriptor& descriptor,
    std::uint64_t slotBindingGeneration)
{
    return impl_->graph.Invoke([this, session, descriptor, slotBindingGeneration]() {
        BranchCommandResult result;
        std::lock_guard<std::mutex> lock(impl_->mutex);
        const bool descriptorIsAudio =
            descriptor.kind == nearcast::media::EncodedMediaKind::Audio;
        const bool pipelineIsAudio =
            impl_->kind == nearcast::presentation::MediaKind::Audio;
        if (!impl_->started || descriptorIsAudio != pipelineIsAudio ||
            descriptor.key.sessionId != session.id || descriptor.key.generation == 0) {
            result.failureScope = impl_->SessionFailure();
            result.detail = "encoded-branch-contract-mismatch";
            return result;
        }
        if (!descriptorIsAudio &&
            !nearcast::media::ResolveVideoStreamContract(descriptor).has_value()) {
            result.failureScope = impl_->SessionFailure();
            result.detail = "unsupported-video-contract";
            return result;
        }
        if (descriptorIsAudio && !nearcast::media::gstreamer::ResolveAudioInputCaps(descriptor)) {
            result.failureScope = impl_->SessionFailure();
            result.detail = "unsupported-audio-contract";
            return result;
        }
        auto branch = std::make_shared<Impl::BranchData>();
        branch->handle.mediaKind = impl_->kind;
        branch->handle.session = session;
        branch->handle.trackGeneration = descriptor.key.generation;
        branch->handle.slotBindingGeneration = slotBindingGeneration;
        branch->handle.pipelineEpoch = impl_->snapshot.pipelineEpoch;
        branch->handle.branchGeneration = 1;
        branch->handle.opaqueId = ++impl_->nextBranchId;
        branch->encodedDescriptor = descriptor;
        impl_->RecordLocked(branch.get(), BranchLifecycleState::Building, true);
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        if (!impl_->BuildBranchLocked(*branch)) {
            impl_->DestroyBranchLocked(*branch);
            branch->state = BranchLifecycleState::Failed;
            impl_->RecordLocked(branch.get(), branch->state, true, impl_->SessionFailure());
            result.failureScope = impl_->SessionFailure();
            result.detail = "encoded-branch-build-failed";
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
        if (impl_->kind == nearcast::presentation::MediaKind::Audio) branch.audioGain = 1.0;
        impl_->RecordLocked(&branch, branch.state, true);
        impl_->feederWake.notify_all();
        return true;
    });
}

std::future<VideoLayoutCommandResult> ProductPresentationPipeline::ApplyVideoLayout(
    const std::vector<VideoBranchLayout>& layout,
    const std::vector<PresentationBranchHandle>& withdrawing)
{
    return impl_->graph.Invoke([this, layout, withdrawing]() {
        VideoLayoutCommandResult result;
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->kind != nearcast::presentation::MediaKind::Video) {
            return result;
        }
        for (const auto& binding : layout) {
            if (!impl_->HandleCurrentLocked(binding.handle) ||
                binding.slotBindingGeneration == 0 ||
                binding.geometry.width <= 0.0 || binding.geometry.height <= 0.0) {
                return result;
            }
            const auto& branch = *impl_->branches.at(binding.handle.opaqueId);
            if (branch.state != BranchLifecycleState::Ready &&
                branch.state != BranchLifecycleState::Active) {
                return result;
            }
        }
        for (const auto& handle : withdrawing) {
            if (!impl_->HandleCurrentLocked(handle)) {
                return result;
            }
        }

        for (const auto& handle : withdrawing) {
            auto& victim = *impl_->branches.at(handle.opaqueId);
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
            g_object_set(victim.mixerPad, "alpha", 0.0, nullptr);
            impl_->WatchFirstVideoFrameLocked(victim, false, 0);
#endif
            victim.visible = false;
            victim.geometry.reset();
        }
        result.handles.reserve(layout.size());
        for (const auto& binding : layout) {
            auto& branch = *impl_->branches.at(binding.handle.opaqueId);
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
            g_object_set(branch.mixerPad,
                         "xpos", static_cast<gint>(std::lround(binding.geometry.x)),
                         "ypos", static_cast<gint>(std::lround(binding.geometry.y)),
                         "width", static_cast<gint>(std::lround(binding.geometry.width)),
                         "height", static_cast<gint>(std::lround(binding.geometry.height)),
                         "alpha", binding.geometry.visible ? 1.0 : 0.0, nullptr);
            impl_->WatchFirstVideoFrameLocked(branch, binding.geometry.visible, binding.slotBindingGeneration);
            if (branch.state == BranchLifecycleState::Ready) {
                GstPad* binSrc = gst_element_get_static_pad(branch.bin, "src");
                if (binSrc != nullptr && branch.boundaryProbeId != 0) {
                    gst_pad_remove_probe(binSrc, branch.boundaryProbeId);
                    branch.boundaryProbeId = 0;
                }
                if (binSrc != nullptr) {
                    gst_object_unref(binSrc);
                }
            }
#endif
            branch.handle.slotBindingGeneration = binding.slotBindingGeneration;
            branch.geometry = binding.geometry;
            branch.visible = binding.geometry.visible;
            if (branch.state == BranchLifecycleState::Ready) {
                branch.state = BranchLifecycleState::Active;
                impl_->RecordLocked(&branch, branch.state, true);
            }
            result.handles.push_back(branch.handle);
        }
        impl_->feederWake.notify_all();
        result.applied = true;
        return result;
    });
}

std::future<bool> ProductPresentationPipeline::ApplyAudioParticipation(
    const std::vector<AudioBranchParticipation>& participation)
{
    return impl_->graph.Invoke([this, participation]() {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->kind != nearcast::presentation::MediaKind::Audio) {
            return false;
        }
        std::vector<std::uint64_t> seen;
        for (const auto& item : participation) {
            if (std::find(seen.begin(),seen.end(),item.handle.opaqueId)!=seen.end()) return false;
            seen.push_back(item.handle.opaqueId);
            if (!impl_->HandleCurrentLocked(item.handle)) {
                return false;
            }
            const auto& branch = *impl_->branches.at(item.handle.opaqueId);
            if (branch.state != BranchLifecycleState::Ready &&
                branch.state != BranchLifecycleState::Active) {
                return false;
            }
        }
        // Resolve the complete post-command set, including omitted active pads.
        // Validation above finishes before any graph-side mutation.
        std::vector<AudioBranchParticipation> complete;
        for (const auto& entry : impl_->branches) {
            const auto& branch=*entry.second;
            if (branch.state!=BranchLifecycleState::Ready && branch.state!=BranchLifecycleState::Active) continue;
            const auto requested=std::find_if(participation.begin(),participation.end(),[&](const auto& item){return item.handle.opaqueId==entry.first;});
            complete.push_back({branch.handle,requested==participation.end()?branch.audible:requested->audible,
                requested==participation.end()?std::optional<double>{branch.audioGain}:requested->gain});
        }
        const auto count=std::count_if(complete.begin(),complete.end(),[](const auto& item){return item.audible;});
        const double gain=count?1.0/static_cast<double>(count):0.0;
        const bool weighted=std::any_of(participation.begin(),participation.end(),[](const auto& item){return item.gain.has_value();});
        const auto desiredGain=[weighted,gain](const AudioBranchParticipation& item){return item.audible?(weighted?item.gain.value_or(gain):gain):0.0;};
        double total=0;
        for(const auto& item:complete){
            if(item.gain&&(!std::isfinite(*item.gain)||*item.gain<0||*item.gain>1||(!item.audible&&*item.gain!=0)))return false;
            total+=desiredGain(item);
        }
        if(total>1.0+1e-9)return false; // Validate the entire transaction before touching any pad.
        const auto apply = [this,desiredGain](const AudioBranchParticipation& item) {
            auto& branch = *impl_->branches.at(item.handle.opaqueId);
            const bool changed = branch.audible != item.audible;
            if (impl_->audioCapture && impl_->audioCapture->Active() &&
                (changed || branch.audioGain != desiredGain(item))) {
                AudioCaptureRecord r; r.stage = "audio-participation"; r.pipelineEpoch = branch.handle.pipelineEpoch;
                r.pipelineId = impl_->snapshot.pipelineId; r.presentationClockEpoch = impl_->snapshot.presentationClockEpoch;
                r.branchId = branch.handle.opaqueId; r.branchGeneration = branch.handle.branchGeneration;
                r.detail = "audible=" + std::to_string(item.audible) + " gain=" + std::to_string(desiredGain(item));
                impl_->audioCapture->Record(std::move(r));
            }
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
            g_object_set(branch.mixerPad, "volume", desiredGain(item), nullptr);
            if (branch.state == BranchLifecycleState::Ready) {
                GstPad* binSrc = gst_element_get_static_pad(branch.bin, "src");
                if (binSrc != nullptr && branch.boundaryProbeId != 0) {
                    gst_pad_remove_probe(binSrc, branch.boundaryProbeId);
                    branch.boundaryProbeId = 0;
                }
                if (binSrc != nullptr) {
                    gst_object_unref(binSrc);
                }
            }
#endif
            branch.audible = item.audible;
            branch.audioGain = desiredGain(item);
            if (changed) {
                impl_->RecordLocked(&branch, branch.state, true, FailureScope::None,
                                    ExecutionEventKind::AudioParticipation,
                                    item.audible);
            }
            if (branch.state == BranchLifecycleState::Ready) {
                branch.state = BranchLifecycleState::Active;
                impl_->RecordLocked(&branch, branch.state, true);
            }
        };
        // Mute/reduce before make/increase: exclusive never overlaps, and mix
        // membership changes never briefly sum two unity-gain inputs.
        std::vector<AudioBranchParticipation> increases;
        for (const auto& item : complete) {
            if (desiredGain(item) <= impl_->branches.at(item.handle.opaqueId)->audioGain) {
                apply(item);
            } else increases.push_back(item);
        }
        for (const auto& item : increases) apply(item);
        impl_->feederWake.notify_all();
        return true;
    });
}

std::future<bool> ProductPresentationPipeline::EndOfStreamAndDetach(
    const PresentationBranchHandle& handle)
{
    return impl_->graph.Invoke([this, handle]() {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->HandleCurrentLocked(handle)) {
            return false;
        }
        auto branch = impl_->branches.at(handle.opaqueId);
        branch->state = BranchLifecycleState::Quiescing;
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        if (branch->appsrc == nullptr ||
            gst_app_src_end_of_stream(GST_APP_SRC(branch->appsrc)) != GST_FLOW_OK) {
            return false;
        }
#endif
        impl_->RecordLocked(branch.get(), branch->state, true, FailureScope::None,
                            ExecutionEventKind::BranchEndOfStream);
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        impl_->DestroyBranchLocked(*branch);
#endif
        branch->state = BranchLifecycleState::Detached;
        impl_->RecordLocked(branch.get(), branch->state, true);
        impl_->branches.erase(handle.opaqueId);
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

std::future<BranchCommandResult>
ProductPresentationPipeline::RebuildBranch(const PresentationBranchHandle& handle)
{
    return impl_->graph.Invoke([this, handle]() {
        BranchCommandResult result;
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->HandleCurrentLocked(handle)) {
            result.failureScope = impl_->SessionFailure();
            result.detail = "stale-branch-recovery-fence";
            return result;
        }
        auto old = impl_->branches.at(handle.opaqueId);
        old->state = BranchLifecycleState::Recovering;
        impl_->RecordLocked(old.get(), old->state, true, impl_->SessionFailure(),
                            ExecutionEventKind::Recovery);
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        impl_->DestroyBranchLocked(*old);
#endif
        impl_->branches.erase(handle.opaqueId);

        auto branch = std::make_shared<Impl::BranchData>();
        branch->handle = handle;
        ++branch->handle.branchGeneration;
        branch->handle.opaqueId = ++impl_->nextBranchId;
        branch->encodedDescriptor = old->encodedDescriptor;
        branch->state = BranchLifecycleState::Priming;
        branch->geometry = old->geometry;
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        if (!impl_->BuildBranchLocked(*branch)) {
            impl_->DestroyBranchLocked(*branch);
            old->state = BranchLifecycleState::Failed;
            impl_->branches.emplace(old->handle.opaqueId, old);
            impl_->RecordLocked(old.get(), old->state, true,
                                impl_->SessionFailure(), ExecutionEventKind::Recovery);
            result.failureScope = impl_->SessionFailure();
            result.detail = "branch-rebuild-failed";
            return result;
        }
#endif
        impl_->branches.emplace(branch->handle.opaqueId, branch);
        impl_->RecordLocked(branch.get(), branch->state, true, FailureScope::None,
                            ExecutionEventKind::Recovery);
        impl_->feederWake.notify_all();
        result.accepted = true;
        result.handle = branch->handle;
        return result;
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
        ++branch.wouldBlockCount;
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
                          branch.queuedBytes, branch.serviceCount, branch.wouldBlockCount,
                          branch.visible, branch.audible, branch.geometry,
                          branch.lastServiceSequence,
                          std::max(branch.maximumEligibleServiceGap,
                                   branch.eligibleOtherServicesSinceLast),
                          impl_->snapshot.diagnosticsEnabled, branch.decodedProgress.Read(), branch.pcmProgress.Read(),
                          branch.videoDisplayAspectRatio.load(std::memory_order_relaxed),
                          branch.decodedVideoDisplayAspectRatio.load(std::memory_order_relaxed),
                          branch.audioGain,
                          branch.firstFrameRendered && branch.firstFrameRendered->load(std::memory_order_acquire)};
}

ProductPipelineSnapshot ProductPresentationPipeline::Snapshot() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto result = impl_->snapshot;
    result.outputProgress = impl_->outputProgress.load(std::memory_order_relaxed);
    result.mixed = impl_->mixedProgress.Read();
    result.sinkInput = impl_->sinkProgress.Read();
    result.branchCount = impl_->branches.size();
    result.activeBranchCount = static_cast<std::size_t>(std::count_if(
        impl_->branches.begin(), impl_->branches.end(), [](const auto& entry) {
            return entry.second->state == BranchLifecycleState::Active;
        }));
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
        std::lock_guard<std::mutex> lock(impl_->mutex);
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        return impl_->RebuildLocked();
#else
        PipelineRebuildResult result;
        result.failureScope = impl_->SharedFailure();
        return result;
#endif
    });
}

std::future<PipelineRebuildResult> ProductPresentationPipeline::ReconfigureCanvas(
    std::uint32_t width, std::uint32_t height)
{
    return impl_->graph.Invoke([this, width, height]() {
        PipelineRebuildResult result;
        std::lock_guard<std::mutex> lock(impl_->mutex);
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        if (!impl_->started || impl_->kind != nearcast::presentation::MediaKind::Video ||
            impl_->videoCapsFilter == nullptr || !nearcast::presentation::IsCanvasSizeSupported(width, height)) {
            result.failureScope = impl_->SharedFailure();
            return result;
        }
        impl_->canvasWidth = width;
        impl_->canvasHeight = height;
        // Rebuild on the graph owner so every decoder branch is recreated
        // against the same output caps. RebuildLocked retains clock identity,
        // branch descriptors and slot geometry, then returns new fenced handles.
        return impl_->RebuildLocked();
#else
        (void)width;
        (void)height;
        result.failureScope = impl_->SharedFailure();
        return result;
#endif
    });
}

std::future<PipelineRebuildResult>
ProductPresentationPipeline::RebindClock(PresentationClockDomainWinGst& clock)
{
    const auto snapshot = clock.Snapshot();
    void* retainedClock = snapshot.availability == FoundationAvailability::Available
        ? clock.RetainNativeClock()
        : nullptr;
    return impl_->graph.Invoke([this, retainedClock,
                                identity = snapshot.clockIdentity,
                                epoch = snapshot.presentationClockEpoch]() mutable {
        std::lock_guard<std::mutex> lock(impl_->mutex);
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        return impl_->RebuildLocked(GST_CLOCK(retainedClock), std::move(identity), epoch);
#else
        (void)retainedClock;
        (void)identity;
        (void)epoch;
        PipelineRebuildResult result;
        result.failureScope = impl_->SharedFailure();
        return result;
#endif
    });
}

void ProductPresentationPipeline::SetFailureCallback(FailureCallback callback)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->failureCallback = std::move(callback);
}

} // namespace nearcast::media::gstreamer::presentation
