#include "media/gstreamer/presentation/AudioDiagnosticGst.h"
#include "audio-diagnostic-hook-v1.h"
#include <gst/audio/audio.h>
#include <gst/audio/gstaudiobasesink.h>
#include <gst/base/gstaggregator.h>
#include <cstring>
#include <mutex>
#include <sstream>

namespace nearcast::media::gstreamer::presentation {
namespace {
struct Tap {
    std::shared_ptr<AudioDiagnosticCapture> capture;
    AudioCaptureRecord identity;
    GWeakRef appsrc{}, queue{};
    std::mutex mutex;
    GstSegment segment;
    std::uint64_t revision = 0;
    Tap() { gst_segment_init(&segment, GST_FORMAT_TIME); g_weak_ref_init(&appsrc, nullptr); g_weak_ref_init(&queue, nullptr); }
    ~Tap() { g_weak_ref_clear(&appsrc); g_weak_ref_clear(&queue); }
};
GstPadProbeReturn Probe(GstPad* pad, GstPadProbeInfo* info, gpointer data)
{
    auto& tap = *static_cast<Tap*>(data);
    if (!tap.capture->Active()) return GST_PAD_PROBE_OK;
    // The recording path must never throw through a C streaming callback.
    try {
        auto r = tap.identity;
        GstSegment segment;
        {
            std::lock_guard<std::mutex> lock(tap.mutex);
            if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
                auto* event = GST_PAD_PROBE_INFO_EVENT(info);
                if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT) {
                    const GstSegment* value = nullptr; gst_event_parse_segment(event, &value);
                    tap.segment = *value; ++tap.revision;
                    std::ostringstream s;
                    s << "rate=" << value->rate << " appliedRate=" << value->applied_rate
                      << " start=" << value->start << " time=" << value->time << " base=" << value->base
                      << " offset=" << value->offset << " stop=" << value->stop;
                    r.detail = s.str();
                } else r.detail = GST_EVENT_TYPE_NAME(event);
                r.stage += "-event"; r.segmentRevision = tap.revision;
                tap.capture->Record(std::move(r));
                return GST_PAD_PROBE_OK;
            }
            segment = tap.segment; r.segmentRevision = tap.revision;
        }
        if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)) return GST_PAD_PROBE_OK;
        auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        r.pts = GST_BUFFER_PTS(buffer); r.dts = GST_BUFFER_DTS(buffer);
        r.duration = GST_BUFFER_DURATION(buffer); r.flags = GST_BUFFER_FLAGS(buffer);
        if (segment.format == GST_FORMAT_TIME && GST_CLOCK_TIME_IS_VALID(r.pts))
            r.runningTime = gst_segment_to_running_time(&segment, GST_FORMAT_TIME, r.pts);
        if (auto* appsrc = g_weak_ref_get(&tap.appsrc)) {
            g_object_get(appsrc, "current-level-buffers", &r.appsrcBuffers,
                         "current-level-bytes", &r.appsrcBytes, "current-level-time", &r.appsrcTime, nullptr);
            g_object_unref(appsrc);
        }
        if (auto* queue = g_weak_ref_get(&tap.queue)) {
            guint buffers = 0, bytes = 0;
            g_object_get(queue, "current-level-buffers", &buffers,
                         "current-level-bytes", &bytes, "current-level-time", &r.queueTime, nullptr);
            r.queueBuffers = buffers; r.queueBytes = bytes;
            g_object_unref(queue);
        }
        auto* caps = gst_pad_get_current_caps(pad); GstAudioInfo audio{};
        if (!caps) return GST_PAD_PROBE_OK;
        const bool valid = gst_audio_info_from_caps(&audio, caps); gst_caps_unref(caps);
        if (!valid) return GST_PAD_PROBE_OK;
        r.rate = GST_AUDIO_INFO_RATE(&audio); r.channels = GST_AUDIO_INFO_CHANNELS(&audio);
        r.format = gst_audio_format_to_string(GST_AUDIO_INFO_FORMAT(&audio));
        r.layout = GST_AUDIO_INFO_LAYOUT(&audio) == GST_AUDIO_LAYOUT_INTERLEAVED ? "interleaved" : "planar";
        GstAudioBuffer mapped{};
        if (!gst_audio_buffer_map(&mapped, &audio, buffer, GST_MAP_READ)) return GST_PAD_PROBE_OK;
        struct Unmap { GstAudioBuffer& value; ~Unmap() { gst_audio_buffer_unmap(&value); } } unmap{mapped};
        r.frames = mapped.n_samples;
        const auto size = static_cast<std::size_t>(mapped.n_samples) * GST_AUDIO_INFO_BPF(&audio);
        if (mapped.n_planes == 1 || size > 256U * 1024) {
            tap.capture->Record(std::move(r), static_cast<const std::uint8_t*>(mapped.planes[0]), size);
        } else {
            std::vector<std::uint8_t> packed(size);
            const auto planeSize = size / mapped.n_planes;
            for (gint plane = 0; plane < mapped.n_planes; ++plane)
                std::memcpy(packed.data() + plane * planeSize, mapped.planes[plane], planeSize);
            tap.capture->Record(std::move(r), packed.data(), packed.size());
        }
    } catch (...) { /* diagnostics cannot change media flow */ }
    return GST_PAD_PROBE_OK;
}
struct Native {
    GstAudioDiagnosticHookV1 hook{};
    std::shared_ptr<AudioDiagnosticCapture> capture;
    std::uint64_t epoch = 0;
    std::string pipelineId;
    std::uint64_t clockEpoch = 0;
};
void NativeRecord(GstAudioRingBuffer* ring, const gchar* stage, const guint8* bytes, gsize size,
                  guint64 frame, gint input, gint output, gboolean skipped, gpointer user)
{
    auto& context = *static_cast<Native*>(user);
    if (!context.capture->Active()) return;
    try {
        AudioCaptureRecord r; r.stage = stage; r.pipelineEpoch = context.epoch;
        r.pipelineId = context.pipelineId; r.presentationClockEpoch = context.clockEpoch;
        r.deviceFrame = frame; r.inputFrames = input; r.outputFrames = output; r.skipped = skipped;
        r.rate = GST_AUDIO_INFO_RATE(&ring->spec.info); r.channels = GST_AUDIO_INFO_CHANNELS(&ring->spec.info);
        const auto* format = gst_audio_format_to_string(GST_AUDIO_INFO_FORMAT(&ring->spec.info));
        r.format = format ? format : "unknown";
        r.frames = ring->spec.info.bpf ? size / ring->spec.info.bpf : 0;
        context.capture->Record(std::move(r), bytes, size);
    } catch (...) {}
}
struct MixerContext { std::shared_ptr<AudioDiagnosticCapture> capture; std::uint64_t epoch; std::string pipelineId; std::uint64_t clockEpoch; };
void Selected(GstAggregator* mixer, GstSegment*, guint64 pts, guint64, guint64 duration,
              GstStructure*, gpointer data)
{
    auto& ctx = *static_cast<MixerContext*>(data);
    if (!ctx.capture->Active()) return;
    try {
        auto* iterator = gst_element_iterate_sink_pads(GST_ELEMENT(mixer)); GValue value = G_VALUE_INIT;
        while (gst_iterator_next(iterator, &value) == GST_ITERATOR_OK) {
            auto* pad = GST_AGGREGATOR_PAD(g_value_get_object(&value));
            if (auto* sample = gst_aggregator_peek_next_sample(mixer, pad)) {
                AudioCaptureRecord r; r.stage = "mixer-selection"; r.pipelineEpoch = ctx.epoch;
                r.pipelineId = ctx.pipelineId; r.presentationClockEpoch = ctx.clockEpoch;
                r.pts = pts; r.duration = duration;
                if (auto* id = static_cast<std::uint64_t*>(g_object_get_data(G_OBJECT(pad), "audio-capture-branch"))) r.branchId = *id;
                const auto* info = gst_sample_get_info(sample);
                guint position = 0, size = 0; guint64 offset = 0;
                if (info) {
                    gst_structure_get_uint(info, "position", &position); gst_structure_get_uint(info, "size", &size);
                    gst_structure_get_uint64(info, "output-offset", &offset);
                }
                r.detail = "position=" + std::to_string(position) + " size=" + std::to_string(size) + " outputOffset=" + std::to_string(offset);
                ctx.capture->Record(std::move(r)); gst_sample_unref(sample);
            }
            g_value_reset(&value);
        }
        if (G_VALUE_TYPE(&value)) g_value_unset(&value);
        gst_iterator_free(iterator);
    } catch (...) {}
}
}

void InstallAudioDiagnosticTap(GstPad* pad, std::shared_ptr<AudioDiagnosticCapture> capture,
                               AudioCaptureRecord identity, GstElement* appsrc, GstElement* queue)
{
    if (!pad || !capture) return;
    auto* tap = new Tap; tap->capture = std::move(capture); tap->identity = std::move(identity);
    g_weak_ref_set(&tap->appsrc, appsrc); g_weak_ref_set(&tap->queue, queue);
    if (!gst_pad_add_probe(pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER |
            GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH), Probe, tap,
            [](gpointer p) { delete static_cast<Tap*>(p); })) delete tap;
}
void TagAudioDiagnosticBranch(GstPad* pad, std::uint64_t id)
{
    g_object_set_data_full(G_OBJECT(pad), "audio-capture-branch", new std::uint64_t(id),
                          [](gpointer p) { delete static_cast<std::uint64_t*>(p); });
}
void InstallAudioMixerDiagnostic(GstElement* mixer, std::shared_ptr<AudioDiagnosticCapture> capture, std::uint64_t epoch,
                                 std::string pipelineId, std::uint64_t clockEpoch)
{
    auto* ctx = new MixerContext{capture, epoch, pipelineId, clockEpoch};
    g_object_set(mixer, "emit-signals", TRUE, nullptr);
    g_signal_connect_data(mixer, "samples-selected", G_CALLBACK(Selected), ctx,
        [](gpointer p, GClosure*) { delete static_cast<MixerContext*>(p); }, GConnectFlags(0));
    AudioCaptureRecord r; r.stage = "mixer-config"; r.pipelineEpoch = epoch;
    r.pipelineId = pipelineId; r.presentationClockEpoch = clockEpoch;
    guint64 duration = 0, latency = 0, alignment = 0, wait = 0;
    g_object_get(mixer, "output-buffer-duration", &duration, "latency", &latency,
                 "alignment-threshold", &alignment, "discont-wait", &wait, nullptr);
    r.detail = "outputBufferDuration=" + std::to_string(duration) + " latency=" + std::to_string(latency)
        + " alignmentThreshold=" + std::to_string(alignment) + " discontWait=" + std::to_string(wait);
    capture->Record(std::move(r));
}
bool AttachAudioDeviceDiagnostic(GstElement* sink, std::shared_ptr<AudioDiagnosticCapture> capture, std::uint64_t epoch,
                                 std::string pipelineId, std::uint64_t clockEpoch)
{
    if (!capture || !capture->Active() || !GST_IS_AUDIO_BASE_SINK(sink)) return false;
    auto* base = GST_AUDIO_BASE_SINK(sink); GstAudioRingBuffer* ring = nullptr;
    GST_OBJECT_LOCK(base);
    if (base->ringbuffer) ring = GST_AUDIO_RING_BUFFER(gst_object_ref(base->ringbuffer));
    GST_OBJECT_UNLOCK(base);
    if (!ring) return false;
    const auto quark = g_quark_from_static_string(GST_AUDIO_DIAGNOSTIC_KEY);
    const bool supported = GPOINTER_TO_UINT(g_type_get_qdata(GST_TYPE_AUDIO_RING_BUFFER, quark)) == GST_AUDIO_DIAGNOSTIC_ABI;
    // One sink streaming lane installs the hook before calling its render function.
    if (!g_object_get_qdata(G_OBJECT(ring), quark)) {
        if (supported) {
            auto* context = new Native; context->capture = capture; context->epoch = epoch;
            context->pipelineId = pipelineId; context->clockEpoch = clockEpoch;
            context->hook = {GST_AUDIO_DIAGNOSTIC_ABI, NativeRecord, context};
            g_object_set_qdata_full(G_OBJECT(ring), quark, &context->hook,
                [](gpointer p) { delete static_cast<Native*>(static_cast<GstAudioDiagnosticHookV1*>(p)->user); });
        } else g_object_set_qdata(G_OBJECT(ring), quark, GINT_TO_POINTER(1));
        AudioCaptureRecord r; r.stage = supported ? "device-hook-attached" : "device-hook-unavailable";
        r.pipelineId = pipelineId; r.presentationClockEpoch = clockEpoch;
        r.pipelineEpoch = epoch; r.detail = supported ? "post-slave ringbuffer PCM; not hardware loopback" : "sink-input only; diagnostic library required";
        capture->Record(std::move(r));
        AudioCaptureRecord config; config.stage = "ringbuffer-config"; config.pipelineEpoch = epoch;
        config.pipelineId = pipelineId; config.presentationClockEpoch = clockEpoch;
        config.rate = GST_AUDIO_INFO_RATE(&ring->spec.info); config.channels = GST_AUDIO_INFO_CHANNELS(&ring->spec.info);
        config.detail = "segmentBytes=" + std::to_string(ring->spec.segsize) + " segments=" + std::to_string(ring->spec.segtotal)
            + " bytesPerFrame=" + std::to_string(ring->spec.info.bpf) + " bufferTimeUs=" + std::to_string(ring->spec.buffer_time)
            + " latencyTimeUs=" + std::to_string(ring->spec.latency_time);
        capture->Record(std::move(config));
    }
    gst_object_unref(ring); return supported;
}
} // namespace nearcast::media::gstreamer::presentation
