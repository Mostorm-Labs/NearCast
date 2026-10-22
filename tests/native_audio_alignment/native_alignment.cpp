// Isolated native regression: no hardware/device, production state, or private ABI.
// Render/alignment/slaving are the real installed GstAudioBaseSink implementation.
// Only the device boundary is replaced by its documented virtual ringbuffer seam.
#include <gst/audio/gstaudiobasesink.h>
#include <gst/gst.h>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <cmath>
#include <cstring>
#include <string>
#define NOMINMAX
#include <windows.h>

struct TestRing { GstAudioRingBuffer parent; gint input; gint output; guint commits; };
struct TestRingClass { GstAudioRingBufferClass parent; };
G_DEFINE_TYPE(TestRing, test_ring, GST_TYPE_AUDIO_RING_BUFFER)
static gboolean success(GstAudioRingBuffer*) { return TRUE; }
static gboolean activate(GstAudioRingBuffer*, gboolean) { return TRUE; }
static gboolean acquire(GstAudioRingBuffer* ring, GstAudioRingBufferSpec* spec)
{
    spec->segsize = 480 * GST_AUDIO_INFO_BPF(&spec->info);
    spec->segtotal = 20;
    ring->size = spec->segsize * spec->segtotal;
    ring->memory = static_cast<guint8*>(g_malloc0(ring->size));
    return TRUE;
}
static gboolean release(GstAudioRingBuffer* ring)
{
    g_free(ring->memory); ring->memory = nullptr; ring->size = 0; return TRUE;
}
static guint delay(GstAudioRingBuffer*) { return 0; }
static guint commit(GstAudioRingBuffer* ring, guint64* sample, guint8*,
                    gint input, gint output, gint*)
{
    auto* self = reinterpret_cast<TestRing*>(ring);
    self->input = input; self->output = output; ++self->commits;
    *sample += static_cast<guint64>(std::abs(static_cast<gint64>(output)));
    return input;
}
static void test_ring_init(TestRing*) {}
static void test_ring_class_init(TestRingClass* klass)
{
    auto* ring = GST_AUDIO_RING_BUFFER_CLASS(klass);
    ring->open_device = success; ring->close_device = success;
    ring->acquire = acquire; ring->release = release;
    ring->start = success; ring->pause = success; ring->resume = success;
    ring->stop = success; ring->activate = activate; ring->delay = delay;
    ring->commit = commit;
}
struct TestSink { GstAudioBaseSink parent; };
struct TestSinkClass { GstAudioBaseSinkClass parent; };
G_DEFINE_TYPE(TestSink, test_sink, GST_TYPE_AUDIO_BASE_SINK)
static GstAudioRingBuffer* createRing(GstAudioBaseSink*)
{ return GST_AUDIO_RING_BUFFER(g_object_new(test_ring_get_type(), nullptr)); }
static void test_sink_init(TestSink*) {}
static void test_sink_class_init(TestSinkClass* klass)
{
    static GstStaticPadTemplate pad = GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK,
        GST_PAD_ALWAYS, GST_STATIC_CAPS("audio/x-raw,format=F32LE,rate=48000,channels=2,layout=interleaved"));
    gst_element_class_add_static_pad_template(GST_ELEMENT_CLASS(klass), &pad);
    gst_element_class_set_metadata(GST_ELEMENT_CLASS(klass), "Native alignment fixture",
        "Sink/Audio", "No hardware; retains native alignment/slaving", "NearCast regression");
    GST_AUDIO_BASE_SINK_CLASS(klass)->create_ringbuffer = createRing;
}
static void require(bool condition, const char* message)
{ if (!condition) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); } }
static GstBuffer* pcm(GstClockTime pts)
{
    auto* buffer = gst_buffer_new_allocate(nullptr, 480 * 2 * sizeof(float), nullptr);
    GST_BUFFER_PTS(buffer) = pts;
    GST_BUFFER_DURATION(buffer) = 10 * GST_MSECOND;
    GstMapInfo mapped{};
    if (gst_buffer_map(buffer, &mapped, GST_MAP_WRITE)) {
        for (unsigned i = 0; i < 480; ++i) {
            const float value = static_cast<float>(0.2 * std::sin(2 * 3.14159265358979323846 * 1000 * i / 48000));
            std::memcpy(mapped.data + i * 8, &value, 4);
            std::memcpy(mapped.data + i * 8 + 4, &value, 4);
        }
        gst_buffer_unmap(buffer, &mapped);
    }
    return buffer;
}
int main(int argc, char** argv)
{
    gst_init(&argc, &argv);
    char libraryPath[MAX_PATH] = {};
    GetModuleFileNameA(GetModuleHandleA("gstaudio-1.0-0.dll"), libraryPath, MAX_PATH);
    std::cout << "loadedAudioLibrary=" << libraryPath << std::endl;
    auto* element = GST_ELEMENT(g_object_new(test_sink_get_type(), nullptr));
    auto* sink = GST_AUDIO_BASE_SINK(element);
    auto* base = GST_BASE_SINK(element);
    g_object_set(element, "sync", FALSE, "async", FALSE, "provide-clock", FALSE,
        "slave-method", GST_AUDIO_BASE_SINK_SLAVE_RESAMPLE, nullptr);
    require(gst_element_set_state(element, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
        "native READY must create/acquire virtual device");
    auto* caps = gst_caps_from_string("audio/x-raw,format=F32LE,rate=48000,channels=2,layout=interleaved");
    require(GST_BASE_SINK_GET_CLASS(base)->set_caps(base, caps), "native caps must negotiate");
    gst_caps_unref(caps);
    gst_segment_init(&base->segment, GST_FORMAT_TIME);
    gst_element_set_base_time(element, 0);
    auto* buffer = pcm(GST_SECOND);
    require(GST_BASE_SINK_GET_CLASS(base)->render(base, buffer) == GST_FLOW_OK,
        "native unsynced warmup must complete initial latency phase");
    gst_buffer_unref(buffer);
    auto* clock = gst_system_clock_obtain();
    require(gst_element_set_clock(element, clock), "external master must bind");
    gst_object_unref(clock);
    g_object_set(element, "sync", TRUE, nullptr);
    // Identity calibration is deterministic; no scheduler, observer, or CPU load needed.
    gst_clock_set_calibration(sink->provided_clock, 0, 0, 1, 1);
    auto* ring = reinterpret_cast<TestRing*>(sink->ringbuffer);
    if (argc > 1 && std::string(argv[1]) == "--clock-fidelity") {
        // Public calibration only; continuous PTS and the real native render
        // code. The virtual device records the requested sample count, not a
        // microphone waveform or an assertion about the operator's sound.
        bool changed = false;
        for (const gint offsetMs : {0, 1, -1, 5, -5, 20}) {
            sink->next_sample = GST_CLOCK_TIME_NONE;
            gst_clock_set_calibration(sink->provided_clock, 0, 0, 1, 1);
            buffer = pcm(GST_SECOND);
            require(GST_BASE_SINK_GET_CLASS(base)->render(base, buffer) == GST_FLOW_OK, "calibration baseline renders");
            gst_buffer_unref(buffer);
            require(ring->output == 480, "identity calibration retains 480 frames");
            gst_clock_set_calibration(sink->provided_clock, GST_SECOND,
                GST_SECOND + static_cast<gint64>(offsetMs) * GST_MSECOND, 1, 1);
            buffer = pcm(GST_SECOND + 10 * GST_MSECOND);
            const auto before = ring->commits;
            const auto flow = GST_BASE_SINK_GET_CLASS(base)->render(base, buffer);
            gst_buffer_unref(buffer);
            require(flow == GST_FLOW_OK && ring->commits == before + 1 && ring->input == 480 && ring->output > 0,
                "patched native forward render always submits positive sample counts");
            std::cout << "clockOffsetStepMs=" << offsetMs << " continuousInputFrames=" << ring->input
                << " requestedDeviceFrames=" << ring->output
                << " impliedToneHz=" << 1000.0 * ring->input / ring->output << std::endl;
            if (offsetMs == 0) require(ring->output == 480, "zero calibration change preserves cadence");
            else if (offsetMs == 1 || offsetMs == -1) changed |= ring->output != 480;
        }
        require(changed, "oracle observes rate correction with continuous source and no mixer");
        gst_element_set_state(element, GST_STATE_NULL);gst_object_unref(element);
        std::cout << "Native clock-step mechanism verified; physical occurrence and audible fidelity not established\n";
        return 0;
    }
    bool allSafe = true;
    for (const gint correction : {0, 1, 240, 479, 481, 960, 1872, -240, -480, 480}) {
        constexpr guint64 start = 48000;
        sink->next_sample = static_cast<guint64>(static_cast<gint64>(start) + correction);
        const auto before = ring->commits;
        buffer = pcm(GST_SECOND);
        const auto flow = GST_BASE_SINK_GET_CLASS(base)->render(base, buffer);
        gst_buffer_unref(buffer);
        if (flow != GST_FLOW_OK || ring->commits != before + 1) {
            std::cout << "alignment=" << correction << " flow=" << flow
                      << " commits=" << ring->commits - before << std::endl;
            allSafe = false;
            continue;
        }
        std::cout << "rate=" << base->segment.rate << " input=" << ring->input
                  << " alignment=" << correction << " nativeOut=" << ring->output << std::endl;
        allSafe &= ring->input == 480 && ring->output > 0 && ring->output <= 960;
        if (correction < 480) {
            require(ring->output == 480 - correction,
                "valid native resample corrections must be preserved, not flattened");
        }
    }
    // Produce the same failure through a real public clock recalibration,
    // rather than seeding a leading next_sample. Source timestamps remain
    // continuous (1.000s -> 1.010s) and no pause/segment/reset occurs.
    sink->next_sample = GST_CLOCK_TIME_NONE;
    gst_clock_set_calibration(sink->provided_clock, 0, 0, 1, 1);
    buffer = pcm(GST_SECOND);
    require(GST_BASE_SINK_GET_CLASS(base)->render(base, buffer) == GST_FLOW_OK,
        "native baseline before clock observation must render");
    gst_buffer_unref(buffer);
    require(ring->output == 480, "native baseline must commit one 10ms buffer");
    gst_clock_set_calibration(sink->provided_clock, 0, 20 * GST_MSECOND, 1, 1);
    buffer = pcm(GST_SECOND + 10 * GST_MSECOND);
    const auto clockShiftFlow = GST_BASE_SINK_GET_CLASS(base)->render(base, buffer);
    gst_buffer_unref(buffer);
    std::cout << "continuousSourceClockRecalibration input=" << ring->input
              << " nativeOut=" << ring->output << std::endl;
    allSafe &= clockShiftFlow == GST_FLOW_OK && ring->output == 480;
    gst_clock_set_calibration(sink->provided_clock, 0, 0, 1, 1);
    base->segment.rate = -1.0;
    base->segment.stop = 4 * GST_SECOND;
    sink->next_sample = GST_CLOCK_TIME_NONE;
    buffer = pcm(GST_SECOND);
    const auto reverseFlow = GST_BASE_SINK_GET_CLASS(base)->render(base, buffer);
    gst_buffer_unref(buffer);
    require(reverseFlow == GST_FLOW_OK && ring->input == 480 && ring->output == -480,
        "legitimate reverse segment must retain native negative output semantics");
    std::cout << "legitimateReverseOutput=" << ring->output << std::endl;
    gst_element_set_state(element, GST_STATE_NULL);
    gst_object_unref(element);
    require(allSafe, "forward 10 ms PCM must never be committed as zero/negative/reverse output");
    std::cout << "Native forward alignment safety passed\n";
}
