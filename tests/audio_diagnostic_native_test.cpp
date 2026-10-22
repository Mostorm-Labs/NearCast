// Generated samples, no physical audio device, sender or running receiver.
#include "audio-diagnostic-hook-v1.h"
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

struct DiagnosticRing { GstAudioRingBuffer parent; };
struct DiagnosticRingClass { GstAudioRingBufferClass parent; };
G_DEFINE_TYPE(DiagnosticRing, diagnostic_ring, GST_TYPE_AUDIO_RING_BUFFER)
static gboolean success(GstAudioRingBuffer*) { return TRUE; }
static gboolean acquire(GstAudioRingBuffer* ring, GstAudioRingBufferSpec* spec) {
    spec->segsize = 480 * GST_AUDIO_INFO_BPF(&spec->info); spec->segtotal = 100;
    ring->size = spec->segsize * spec->segtotal; ring->memory = static_cast<guint8*>(g_malloc0(ring->size)); return TRUE;
}
static gboolean release(GstAudioRingBuffer* ring) { g_free(ring->memory); ring->memory = nullptr; ring->size = 0; return TRUE; }
static void diagnostic_ring_init(DiagnosticRing*) {}
static void diagnostic_ring_class_init(DiagnosticRingClass* klass) {
    auto* ring = GST_AUDIO_RING_BUFFER_CLASS(klass);
    ring->open_device = success; ring->close_device = success; ring->acquire = acquire; ring->release = release;
    ring->start = success; ring->pause = success; ring->resume = success; ring->stop = success;
    // Deliberately retain the real inherited default_commit and its rate conversion.
}
struct Observation {
    unsigned requests = 0, returns = 0, frames = 0;
    std::vector<std::uint8_t> pcm;
};
static void record(GstAudioRingBuffer*, const gchar* stage, const guint8* bytes, gsize size,
                   guint64, gint, gint output, gboolean skipped, gpointer data) {
    auto& observation = *static_cast<Observation*>(data);
    if (!std::strcmp(stage, "device-request")) ++observation.requests;
    if (!std::strcmp(stage, "device-return")) ++observation.returns;
    if (!std::strcmp(stage, "device-ringbuffer")) {
        if (!skipped) { observation.frames += output; observation.pcm.insert(observation.pcm.end(), bytes, bytes + size); }
    }
}
static void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main(int argc, char** argv) {
    gst_init(&argc, &argv);
    try {
        // Prove the appsrc high-water mark is advisory with block=false and no
        // enough-data consumer. This is a mechanism test, not a live backlog claim.
        auto* app = gst_element_factory_make("appsrc", nullptr); check(app != nullptr, "appsrc available");
        g_object_set(app, "block", FALSE, "max-bytes", guint64(4096), nullptr);
        for (unsigned n = 0; n < 16; ++n)
            check(gst_app_src_push_buffer(GST_APP_SRC(app), gst_buffer_new_allocate(nullptr, 1024, nullptr)) == GST_FLOW_OK,
                  "nonblocking appsrc accepts queued data");
        guint64 level = 0; g_object_get(app, "current-level-bytes", &level, nullptr);
        check(level == 16384, "max-bytes does not bound nonblocking appsrc without flow control");
        std::cout << "appsrcMaxBytes=4096 observedQueuedBytes=" << level << '\n'; gst_object_unref(app);
        auto* ring = GST_AUDIO_RING_BUFFER(g_object_new(diagnostic_ring_get_type(), nullptr));
        check(gst_audio_ring_buffer_open_device(ring), "virtual ring opens");
        auto& spec = ring->spec; spec.type = GST_AUDIO_RING_BUFFER_FORMAT_TYPE_RAW;
        gst_audio_info_set_format(&spec.info, GST_AUDIO_FORMAT_F32LE, 48000, 2, nullptr);
        spec.buffer_time = 1'000'000; spec.latency_time = 10'000;
        check(gst_audio_ring_buffer_acquire(ring, &spec), "virtual ring acquires");
        const auto quark = g_quark_from_static_string(GST_AUDIO_DIAGNOSTIC_KEY);
        const bool available = GPOINTER_TO_UINT(g_type_get_qdata(GST_TYPE_AUDIO_RING_BUFFER, quark)) == GST_AUDIO_DIAGNOSTIC_ABI;
        const bool expectUnavailable = argc == 2 && std::string(argv[1]) == "--expect-unavailable";
        check(available != expectUnavailable, "loaded library has the requested diagnostic capability");
        if (available) {
            std::vector<float> input(960); for (unsigned n = 0; n < 960; ++n) input[n] = float(n) / 1000;
            Observation observation; GstAudioDiagnosticHookV1 hook{GST_AUDIO_DIAGNOSTIC_ABI, record, &observation};
            g_object_set_qdata(G_OBJECT(ring), quark, &hook);
            guint64 frame = 0; gint accum = 0;
            check(gst_audio_ring_buffer_commit(ring, &frame, reinterpret_cast<guint8*>(input.data()), 480, 480, &accum) == 480, "unity commit consumes input");
            check(observation.frames == 480 && observation.pcm.size() == 3840, "hook captures actual written frames");
            check(!std::memcmp(observation.pcm.data(), input.data(), 3840), "unity device PCM is bit exact");
            for (gint output : {432, 528}) {
                const auto previous = observation.frames; accum = 0;
                gst_audio_ring_buffer_commit(ring, &frame, reinterpret_cast<guint8*>(input.data()), 480, output, &accum);
                check(observation.frames - previous == unsigned(output), "hook observes post-rate-conversion frame counts");
            }
            check(observation.requests == 3 && observation.returns == 3, "request and return calls correlate");
            check(!std::memcmp(observation.pcm.data(), ring->memory, observation.pcm.size()), "captured post-conversion PCM equals actual native ring memory");
            g_object_set_qdata(G_OBJECT(ring), quark, nullptr);
            std::cout << "Native post-slave PCM: 480->480/432/528 frames, ring memory and request/return boundaries verified\n";
        } else std::cout << "Native hook explicitly unavailable in ordinary library; no device PCM claim\n";
        gst_audio_ring_buffer_release(ring); gst_audio_ring_buffer_close_device(ring); gst_object_unref(ring);
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
