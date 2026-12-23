#include "media/gstreamer/GStreamerRuntime.h"
#include "media/gstreamer/presentation/VideoPresentationPipeline.h"

#include <windows.h>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <mutex>
#include <thread>

#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#endif

using namespace nearcast::media::gstreamer;
using namespace nearcast::media::gstreamer::presentation;
using namespace std::chrono_literals;
namespace {
void require(bool value, const char* message)
{
    if (!value) {
        std::cerr << "FAIL: " << message << std::endl;
        // A failed liveness assertion must not join the very query under test.
        // CTest owns this isolated process; production shutdown is not changed.
        std::_Exit(1);
    }
}

#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
std::mutex captureMutex;
GstElement* compositor = nullptr;
GstElement* inputApp = nullptr;
GstElement* outputSink = nullptr;
GstBuffer* latestBuffer = nullptr;
GstCaps* latestCaps = nullptr;
struct ReconnectTracer { GstTracer parent; };
struct ReconnectTracerClass { GstTracerClass parent; };
G_DEFINE_TYPE(ReconnectTracer, reconnect_tracer, GST_TYPE_TRACER)

void observeElement(GstTracer*, guint64, GstElement* element)
{
    auto* factory = gst_element_get_factory(element);
    if (!factory) return;
    const std::string name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
    if (name != "d3d11compositor" && name != "appsrc" && name != "fakesink") return;
    std::lock_guard<std::mutex> lock(captureMutex);
    if (name == "fakesink") {
        require(outputSink == nullptr, "shared output must not be recreated");
        outputSink = GST_ELEMENT(gst_object_ref(element));
        return;
    }
    if (name == "appsrc") {
        if (inputApp) gst_object_unref(inputApp);
        inputApp = GST_ELEMENT(gst_object_ref(element));
        return;
    }
    require(compositor == nullptr, "reconnect must not create a second compositor");
    compositor = GST_ELEMENT(gst_object_ref(element));
}

void observeOutput(GstTracer*, guint64, GstPad* pad, GstBuffer* buffer)
{
    // Trace hooks can hold the pad lock. Use the borrowed parent, not the
    // lock-taking gst_pad_get_parent_element, and map pixels on the test thread.
    if (GST_OBJECT_PARENT(pad) != GST_OBJECT(compositor)) return;
    std::lock_guard<std::mutex> lock(captureMutex);
    if (latestBuffer) gst_buffer_unref(latestBuffer);
    if (latestCaps) gst_caps_unref(latestCaps);
    latestBuffer = gst_buffer_ref(buffer);
    latestCaps = gst_pad_get_current_caps(pad);
}
void reconnect_tracer_class_init(ReconnectTracerClass*) {}
void reconnect_tracer_init(ReconnectTracer* tracer)
{
    gst_tracing_register_hook(GST_TRACER(tracer), "element-new", G_CALLBACK(observeElement));
    gst_tracing_register_hook(GST_TRACER(tracer), "pad-push-pre", G_CALLBACK(observeOutput));
}

bool hasColor(bool green)
{
    GstBuffer* buffer = nullptr;
    GstCaps* caps = nullptr;
    {
        std::lock_guard<std::mutex> lock(captureMutex);
        if (latestBuffer) buffer = gst_buffer_ref(latestBuffer);
        if (latestCaps) caps = gst_caps_ref(latestCaps);
    }
    bool matched = false;
    GstVideoInfo info;
    gst_video_info_init(&info);
    if (buffer && caps && gst_video_info_from_caps(&info, caps)) {
        const auto format = GST_VIDEO_INFO_FORMAT(&info);
        const bool wide = format == GST_VIDEO_FORMAT_RGBA64_LE || format == GST_VIDEO_FORMAT_BGRA64_LE;
        const bool bgra = format == GST_VIDEO_FORMAT_BGRA || format == GST_VIDEO_FORMAT_BGRA64_LE;
        GstVideoFrame frame;
        if ((wide || format == GST_VIDEO_FORMAT_BGRA || format == GST_VIDEO_FORMAT_RGBA) &&
            gst_video_frame_map(&frame, &info, buffer, GST_MAP_READ)) {
            const auto* pixel = static_cast<const guint8*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0)) +
                (GST_VIDEO_INFO_HEIGHT(&info) / 2) * GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0) +
                (GST_VIDEO_INFO_WIDTH(&info) / 2) * (wide ? 8 : 4);
            const auto component = [&](int index) {
                return wide ? int(pixel[index * 2] | (pixel[index * 2 + 1] << 8)) : int(pixel[index]) * 257;
            };
            matched = green ? component(1) > 60000 && component(bgra ? 2 : 0) < 5000
                            : component(bgra ? 2 : 0) > 60000 && component(1) < 5000;
            gst_video_frame_unmap(&frame);
        }
    }
    if (buffer) gst_buffer_unref(buffer);
    if (caps) gst_caps_unref(caps);
    return matched;
}

template<class Predicate> bool waitUntil(Predicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    do {
        if (predicate()) return true;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return predicate();
}

void verifyReconnect()
{
    PresentationClockDomainWinGst clock;
    require(clock.Start(), "reconnect clock must start");
    VideoPresentationPipeline video;
    VideoPipelineConfig config;
    config.outputMode = PresentationOutputMode::SyntheticTest;
    config.syntheticWidth = config.syntheticHeight = 64;
    config.presentationWidth = config.presentationHeight = 64;
    require(video.Start(clock, config) && compositor, "real product compositor must start");
    // Match a clocked product display without opening a test window. An
    // unsynchronised fakesink could consume idle frames faster than real time.
    g_object_set(outputSink, "sync", TRUE, nullptr);
    const auto original = video.Snapshot();
    // Establish a healthy raw-fixture baseline independently of startup-idle
    // EOS. All reconnect cycles below retain production ignore-inactive=true.
    g_object_set(compositor, "ignore-inactive-pads", FALSE, nullptr);
    auto branch = video.PrepareSyntheticBranch({"replug", 1}, 1, 1).get();
    require(branch.accepted && branch.handle && video.Prime(*branch.handle).get(),
            "initial video branch must prime");
    auto feed = [&](const PresentationBranchHandle& handle, bool green) {
        IngressSample sample;
        const auto now = clock.Snapshot();
        sample.target.presentationClockEpoch = now.presentationClockEpoch;
        sample.target.sessionGeneration = handle.session.generation;
        sample.target.trackGeneration = handle.trackGeneration;
        sample.target.mapperSegmentId = sample.target.mappingRevision = 1;
        sample.target.targetClockTimeNs = now.nowClockTimeNs + 100'000'000;
        sample.target.durationNs = 33'333'333;
        sample.payload.resize(64 * 64 * 4);
        for (std::size_t i = 0; i < sample.payload.size(); i += 4) {
            sample.payload[i] = 0;
            sample.payload[i + 1] = green ? 255 : 0;
            sample.payload[i + 2] = green ? 0 : 255;
            sample.payload[i + 3] = 255;
        }
        const auto status = video.Submit(handle, std::move(sample)).status;
        require(status == IngressSubmitStatus::Submitted || status == IngressSubmitStatus::WouldBlock,
                "current branch must accept ingress or bounded backpressure");
        std::this_thread::sleep_for(34ms);
    };
    auto show = [&](PresentationBranchHandle handle, bool green) {
        require(waitUntil([&] {
            feed(handle, green);
            return video.Branch(handle)->state == BranchLifecycleState::Ready;
        }), "new source must reach decoded-buffer Ready, not merely accept ingress");
        require(video.Activate(handle).get(), "ready source must activate");
        auto layout = video.ApplyLayout({{handle, handle.slotBindingGeneration, {0, 0, 0, 64, 64}}}).get();
        require(layout.applied && layout.handles.size() == 1, "new source must commit its presentation binding");
        handle = layout.handles.front();
        require(!video.Branch(handle)->firstFrameRendered,
                "a prepared branch cannot inherit a frame from a prior binding or background");
        require(waitUntil([&] { feed(handle, green); return hasColor(green) && video.Branch(handle)->firstFrameRendered; }),
                "actual compositor pixels must show the new source, not the frozen old frame or background");
        const auto promoted = video.ApplyLayout({{handle, handle.slotBindingGeneration, {0, 0, 0, 60, 64}}}).get();
        require(promoted.applied && video.Branch(handle)->firstFrameRendered,
                "a visible preview keeps first-frame evidence across promotion without a second frame");
        return handle;
    };
    auto handle = show(*branch.handle, false);
    std::cout << "healthy initial red frame observed" << std::endl;
    g_object_set(compositor, "ignore-inactive-pads", TRUE, nullptr);

    // Immediate, delayed and repeated reconnects. The 200ms delay is a fixture
    // schedule, not a production timeout. Distinct colors reject stale output.
    for (int cycle = 0; cycle < 3; ++cycle) {
        std::cout << "starting reconnect cycle=" << cycle + 1 << std::endl;
        // Let an upstream EOS reach the real compositor before the product
        // removes the branch. This exercises an idle/EOS graph, rather than
        // cancelling EOS immediately during DestroyBranchLocked.
        require(gst_app_src_end_of_stream(GST_APP_SRC(inputApp)) == GST_FLOW_OK,
                "fixture upstream EOS must be accepted");
        std::this_thread::sleep_for(250ms);
        require(video.EndOfStreamAndDetach(handle).get(), "old input must EOS and detach");
        require(video.Snapshot().branchCount == 0, "old branch must be removed");
        const auto stale = handle;
        branch = video.PrepareSyntheticBranch({"replug", std::uint64_t(cycle + 2)}, 1,
                                              std::uint64_t(cycle + 2)).get();
        require(branch.accepted && branch.handle && video.Prime(*branch.handle).get(),
                "reconnected input must prepare and prime on the existing graph");
        std::this_thread::sleep_for(cycle == 0 ? 0ms : 200ms);

        GstIterator* pads = gst_element_iterate_sink_pads(compositor);
        GValue value = G_VALUE_INIT;
        require(gst_iterator_next(pads, &value) == GST_ITERATOR_OK, "new branch must own a compositor pad");
        auto* pad = GST_PAD(g_value_dup_object(&value));
        g_value_unset(&value);
        gst_iterator_free(pads);
        // Model decoder negotiation before its first decoded buffer, using the
        // actual product compositor's public serialized ALLOCATION query.
        auto allocation = std::async(std::launch::async, [pad] {
            auto* caps = gst_caps_from_string("video/x-raw,format=BGRA,width=64,height=64,framerate=30/1");
            auto* query = gst_query_new_allocation(caps, FALSE);
            gst_caps_unref(caps);
            const bool accepted = gst_pad_query(pad, query) != FALSE;
            gst_query_unref(query);
            gst_object_unref(pad);
            return accepted;
        });
        require(allocation.wait_for(2s) == std::future_status::ready,
                "reconnect allocation must return while the new live input has no decoded buffer");
        // Before caps arrive a live aggregator may answer FALSE (not yet
        // negotiated); it must still return so the decoder can continue.
        std::cout << "allocation returned accepted=" << allocation.get() << std::endl;
        require(!video.Branch(stale), "retired generation must stay detached");
        handle = show(*branch.handle, cycle % 2 == 0);
        const auto current = video.Snapshot();
        require(current.pipelineId == original.pipelineId && current.pipelineEpoch == original.pipelineEpoch &&
                    current.baseTimeNs == original.baseTimeNs && current.branchCount == 1,
                "reconnect must preserve the single shared pipeline identity and timeline");
        std::cout << "reconnect cycle=" << cycle + 1 << " delayMs=" << (cycle == 0 ? 0 : 200)
                  << " actual new-source pixels observed" << std::endl;
    }
    video.Stop();
    clock.Stop();
    std::lock_guard<std::mutex> lock(captureMutex);
    gst_object_unref(compositor);
    compositor = nullptr;
    gst_object_unref(inputApp);
    inputApp = nullptr;
    gst_object_unref(outputSink);
    outputSink = nullptr;
    if (latestBuffer) gst_buffer_unref(latestBuffer);
    if (latestCaps) gst_caps_unref(latestCaps);
    latestBuffer = nullptr;
    latestCaps = nullptr;
}
#endif
} // namespace

int wmain(int argc, wchar_t** argv)
{
    RuntimeConfig config;
    if (argc > 1) {
        const std::filesystem::path root(argv[1]);
        config.runtimeBinDirectory = (root / L"bin").u8string();
        config.pluginPath = (root / L"lib" / L"gstreamer-1.0").u8string();
        config.pluginSystemPath = config.pluginPath;
        config.pluginScanner = (root / L"libexec" / L"gstreamer-1.0" / L"gst-plugin-scanner.exe").u8string();
        config.registryPath = (std::filesystem::temp_directory_path() /
            (L"nearcast-video-reconnect-" + std::to_wstring(GetCurrentProcessId()) + L".bin")).u8string();
    }
    if (!ConfigureGStreamerRuntime(config)) {
        require(LastGStreamerProbe().state == RuntimeState::BuildDisabled,
                "enabled reconnect test must have a working runtime");
        std::cout << "Video reconnect unavailable build profile passed\n";
        return 0;
    }
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    auto* tracer = GST_TRACER(g_object_new(reconnect_tracer_get_type(), nullptr));
    gst_object_ref_sink(tracer);
    gst_object_unref(tracer); // Hooks retain it until gst_deinit.
    verifyReconnect();
#endif
    std::cout << "Video reconnect tests passed\n";
}
