#include "media/gstreamer/GStreamerRuntime.h"
#include "media/gstreamer/presentation/AudioPresentationPipeline.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#endif

using namespace nearcast::media::gstreamer;
using namespace nearcast::media::gstreamer::presentation;
namespace
{
void require(bool value, const char *message)
{
    if (!value)
    {
        std::cerr << "FAIL: " << message << std::endl;
        std::exit(1);
    }
}
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
std::mutex captureMutex;
struct SegmentObservation
{
    std::string source;
    GstSegment segment;
};
std::vector<SegmentObservation> segments;
std::vector<bool> flushResetTime;
std::vector<GstBuffer *> output;
bool outputRegressed = false;
GstClockTime lastOutputPts = GST_CLOCK_TIME_NONE;
GstClockTime regressionPrevious = 0, regressionNext = 0;
GstElement *fixtureMixer = nullptr;
GstElement *fixtureSink = nullptr;
struct RecoveryTracer
{
    GstTracer parent;
};
struct RecoveryTracerClass
{
    GstTracerClass parent;
};
G_DEFINE_TYPE(RecoveryTracer, recovery_tracer, GST_TYPE_TRACER)

std::string factoryName(GstPad *pad)
{
    // Trace hooks may run with the pad object lock held. Do not call the
    // lock-taking gst_pad_get_parent_element from this hook; attached pads
    // retain their parent during the observed push.
    GstObject *object = GST_OBJECT_PARENT(pad);
    if (!object || !GST_IS_ELEMENT(object))
        return {};
    GstElement *parent = GST_ELEMENT(object);
    auto *factory = gst_element_get_factory(parent);
    const std::string name = factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : "";
    return name;
}
void observeEvent(GstTracer *, guint64, GstPad *pad, GstEvent *event)
{
    if (factoryName(pad) != "appsrc")
        return;
    std::lock_guard<std::mutex> lock(captureMutex);
    if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT)
    {
        const GstSegment *segment = nullptr;
        gst_event_parse_segment(event, &segment);
        segments.push_back({GST_OBJECT_NAME(GST_OBJECT_PARENT(pad)), *segment});
    }
    else if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_STOP)
    {
        gboolean reset = FALSE;
        gst_event_parse_flush_stop(event, &reset);
        flushResetTime.push_back(reset != FALSE);
    }
}
void observeOutput(GstTracer *, guint64, GstPad *pad, GstBuffer *buffer)
{
    if (factoryName(pad) != "audiomixer")
        return;
    std::lock_guard<std::mutex> lock(captureMutex);
    const auto pts = GST_BUFFER_PTS(buffer);
    if (GST_CLOCK_TIME_IS_VALID(pts))
    {
        if (GST_CLOCK_TIME_IS_VALID(lastOutputPts) && pts < lastOutputPts)
        {
            outputRegressed = true;
            regressionPrevious = lastOutputPts;
            regressionNext = pts;
        }
        lastOutputPts = pts;
    }
    // The callback retains only; mapping/PCM inspection runs on the test thread.
    if (output.size() == 256)
    {
        gst_buffer_unref(output.front());
        output.erase(output.begin());
    }
    output.push_back(gst_buffer_ref(buffer));
}
void recovery_tracer_class_init(RecoveryTracerClass *)
{
}
void captureMixer(GstTracer *, guint64, GstElement *element)
{
    if (std::string(G_OBJECT_TYPE_NAME(element)) == "GstAudioMixer")
        fixtureMixer = GST_ELEMENT(gst_object_ref(element));
    if (std::string(G_OBJECT_TYPE_NAME(element)) == "GstFakeSink")
        fixtureSink = GST_ELEMENT(gst_object_ref(element));
}
void recovery_tracer_init(RecoveryTracer *tracer)
{
    gst_tracing_register_hook(GST_TRACER(tracer), "pad-push-event-pre", G_CALLBACK(observeEvent));
    gst_tracing_register_hook(GST_TRACER(tracer), "pad-push-pre", G_CALLBACK(observeOutput));
    gst_tracing_register_hook(GST_TRACER(tracer), "element-new", G_CALLBACK(captureMixer));
}
void clearOutput()
{
    std::lock_guard<std::mutex> lock(captureMutex);
    for (auto *buffer : output)
        gst_buffer_unref(buffer);
    output.clear();
}
bool hasSound(GstClockTime minimumPts = 0)
{
    std::vector<GstBuffer *> buffers;
    {
        std::lock_guard<std::mutex> lock(captureMutex);
        for (auto *buffer : output)
            buffers.push_back(gst_buffer_ref(buffer));
    }
    bool sound = false;
    for (auto *buffer : buffers)
    {
        GstMapInfo map;
        if (GST_BUFFER_PTS(buffer) >= minimumPts && !GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_GAP) &&
            gst_buffer_map(buffer, &map, GST_MAP_READ))
        {
            for (std::size_t offset = 0; offset + sizeof(float) <= map.size; offset += sizeof(float))
            {
                float value;
                std::memcpy(&value, map.data + offset, sizeof(value));
                if (std::isfinite(value) && std::abs(value) > 0.01f)
                    sound = true;
            }
            gst_buffer_unmap(buffer, &map);
        }
        gst_buffer_unref(buffer);
    }
    return sound;
}
void verifyRecovery(bool withHealthySession)
{
    segments.clear();
    flushResetTime.clear();
    lastOutputPts = GST_CLOCK_TIME_NONE;
    outputRegressed = false;
    PresentationClockDomainWinGst clock;
    require(clock.Start(), "recovery test clock must start");
    AudioPresentationPipeline pipeline;
    AudioPipelineConfig config;
    config.outputMode = PresentationOutputMode::SyntheticTest;
    config.diagnosticsEnabled = true;
    require(pipeline.Start(clock, config), "real shared audio mixer must start");
    require(fixtureMixer != nullptr, "test must retain its own mixer");
    // Raw synthetic branches drop the first buffer at their Ready boundary.
    // Isolate that fixture-only inactive-pad EOS from the recovery oracle.
    // Production inactive-pad policy and lifecycle regressions remain unchanged.
    g_object_set(fixtureMixer, "ignore-inactive-pads", FALSE, nullptr);
    const auto originalPipeline = pipeline.Snapshot();
    const nearcast::presentation::SessionKey a{"recovery-a", 1}, b{"healthy-b", 1};
    // The defect is downstream of decode. Supply known nonzero F32 PCM so
    // segment/mixer assertions do not depend on initial AAC allocation queries.
    auto branchA = pipeline.PrepareSyntheticBranch(a, 1, 1).get();
    BranchCommandResult branchB;
    require(branchA.handle && branchA.accepted, "first PCM branch must prepare");
    require(pipeline.Prime(*branchA.handle).get(), "first PCM branch must prime");
    std::uint64_t recoveryPts = 0;
    auto feed = [&](BranchRecoveryAction recovery, int frames) {
        for (int index = 0; index < frames; ++index)
        {
            IngressSample sample;
            sample.target.presentationClockEpoch = clock.Snapshot().presentationClockEpoch;
            sample.target.sessionGeneration = 1;
            sample.target.trackGeneration = 1;
            sample.target.mapperSegmentId = 1;
            sample.target.mappingRevision = 1;
            sample.target.targetClockTimeNs = clock.Snapshot().nowClockTimeNs + 150'000'000;
            sample.target.durationNs = 21'333'333;
            sample.payload.resize(1024 * 2 * sizeof(float));
            for (std::size_t offset = 0; offset < sample.payload.size(); offset += sizeof(float))
            {
                const float value = 0.25f;
                std::memcpy(sample.payload.data() + offset, &value, sizeof(value));
            }
            sample.recovery = index == 0 ? recovery : BranchRecoveryAction::None;
            if (index == 0)
                recoveryPts = sample.target.targetClockTimeNs - originalPipeline.baseTimeNs;
            auto healthy = sample;
            healthy.recovery = BranchRecoveryAction::None;
            require(pipeline.Submit(*branchA.handle, std::move(sample)).status == IngressSubmitStatus::Submitted,
                    "current PCM A must continue accepting ingress");
            if (branchB.handle)
                require(pipeline.Submit(*branchB.handle, std::move(healthy)).status == IngressSubmitStatus::Submitted,
                        "current PCM B must continue accepting ingress");
            std::this_thread::sleep_for(std::chrono::milliseconds(21));
        }
    };
    const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    do
    {
        feed(BranchRecoveryAction::None, 1);
        if (pipeline.Branch(*branchA.handle)->state == BranchLifecycleState::Ready)
            break;
    } while (std::chrono::steady_clock::now() < readyDeadline);
    std::cout << "primed PCM A state=" << static_cast<int>(pipeline.Branch(*branchA.handle)->state) << std::endl;
    require(pipeline.Branch(*branchA.handle)->state == BranchLifecycleState::Ready,
            "real PCM buffer must publish first branch Ready");
    require(pipeline.ApplyParticipation({{*branchA.handle, true}}).get(), "recovering A alone must become audible");
    feed(BranchRecoveryAction::None, 12);
    require(hasSound(), "fixture must prove actual non-GAP, nonzero PCM output before recovery");
    const auto observed = pipeline.Snapshot();
    const auto observedBranch = pipeline.Branch(*branchA.handle);
    require(observed.diagnosticsEnabled && observedBranch && observedBranch->diagnosticsEnabled &&
        observedBranch->branchPcm.buffers > 0 && observed.mixed.buffers > 0 &&
        observed.sinkInput.buffers > 0 && observed.audioOutput.statsValid &&
        observed.audioOutput.rendered > 0,
        "diagnostics must observe actual PCM/mixer/sink progress, not merely ingress acceptance");
    require(!observed.audioOutput.deviceClockValid,
        "a synthetic fakesink must not fabricate a WASAPI device clock");
    if (withHealthySession)
    {
        branchB = pipeline.PrepareSyntheticBranch(b, 1, 1).get();
        require(branchB.accepted && branchB.handle && pipeline.Prime(*branchB.handle).get(),
                "late-joining B must prepare beside already audible A");
        const auto joinDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        do
        {
            feed(BranchRecoveryAction::None, 1);
            if (pipeline.Branch(*branchB.handle)->state == BranchLifecycleState::Ready)
                break;
        } while (std::chrono::steady_clock::now() < joinDeadline);
        require(pipeline.Branch(*branchB.handle)->state == BranchLifecycleState::Ready,
                "late-joining B must become Ready on the existing shared timeline");
        require(pipeline.ApplyParticipation({{*branchA.handle, true}, {*branchB.handle, false}}).get(),
                "B remains silent while A stays audible");
    }
    feed(BranchRecoveryAction::None, 8);
    require(hasSound(), "negotiated baseline must contain actual PCM before measuring recovery");
    {
        // Initial caps negotiation can restart the mixer's startup segment.
        // Measure monotonic output only after both branches are negotiated.
        std::lock_guard<std::mutex> lock(captureMutex);
        outputRegressed = false;
        lastOutputPts = GST_CLOCK_TIME_NONE;
    }
    for (const auto action : {BranchRecoveryAction::NewSegment, BranchRecoveryAction::NewSegment,
                              BranchRecoveryAction::FlushSegment, BranchRecoveryAction::FlushSegment})
    {
        std::cout << "recovery action=" << static_cast<int>(action) << std::endl;
        std::size_t segmentCount, flushCount;
        {
            std::lock_guard<std::mutex> lock(captureMutex);
            segmentCount = segments.size();
            flushCount = flushResetTime.size();
        }
        const auto healthyBefore = branchB.handle ? pipeline.Branch(*branchB.handle) : std::nullopt;
        clearOutput();
        feed(action, 20);
        {
            std::lock_guard<std::mutex> lock(captureMutex);
            auto found = std::find_if(segments.begin() + segmentCount, segments.end(),
                                      [&](const auto &item) { return item.segment.start == recoveryPts; });
            require(found != segments.end(), "test must observe the production recovery segment at appsrc");
            require(gst_segment_to_running_time(&found->segment, GST_FORMAT_TIME, recoveryPts) == recoveryPts &&
                        gst_segment_to_running_time(&found->segment, GST_FORMAT_TIME, recoveryPts + 21'333'333) ==
                            recoveryPts + 21'333'333,
                    "recovery segment must preserve already-mapped pipeline running time, not restart at zero");
            if (outputRegressed)
                std::cout << "output regression " << regressionPrevious << " -> " << regressionNext << std::endl;
            require(!outputRegressed, "branch recovery must not rewind shared mixer output time");
            if (action == BranchRecoveryAction::FlushSegment)
            {
                require(flushResetTime.size() > flushCount, "real branch flush-stop must be observed");
                require(std::none_of(flushResetTime.begin() + flushCount, flushResetTime.end(),
                                     [](bool reset) { return reset; }),
                        "branch flush must not request a shared running-time reset");
            }
        }
        require(hasSound(recoveryPts + 42'666'666),
                "post-recovery audible A must reach mixer output as nonzero PCM, not only old buffers or GAP");
        const auto healthyAfter = branchB.handle ? pipeline.Branch(*branchB.handle) : std::nullopt;
        const auto current = pipeline.Snapshot();
        require((!healthyBefore || (healthyAfter && healthyAfter->audible == healthyBefore->audible &&
                                    healthyAfter->serviceCount > healthyBefore->serviceCount &&
                                    healthyAfter->lastPipelinePtsNs > healthyBefore->lastPipelinePtsNs)) &&
                    current.pipelineEpoch == originalPipeline.pipelineEpoch &&
                    current.baseTimeNs == originalPipeline.baseTimeNs &&
                    current.branchCount == (withHealthySession ? 2 : 1),
                "recovering A must preserve B's progress and the shared pipeline identity/base-time");
    }
    if (withHealthySession)
    {
        clearOutput();
        require(pipeline.ApplyParticipation({{*branchA.handle, false}, {*branchB.handle, true}}).get(),
                "unaffected B must still be selectable");
        feed(BranchRecoveryAction::None, 20);
        require(hasSound(), "unaffected B must still produce actual nonzero PCM after A recovery");
    }
    pipeline.Stop();
    clock.Stop();
    clearOutput();
    gst_object_unref(fixtureMixer);
    fixtureMixer = nullptr;
    gst_object_unref(fixtureSink);
    fixtureSink = nullptr;
}

// Catches an encoded branch that accepts resumed AAC but fails to publish
// nonzero PCM on the existing mixer timeline. Unlike the raw PCM oracle,
// retain the production inactive-pad policy and exercise parser + decoder.
void verifyEncodedPauseResume()
{
    GError *error = nullptr;
    GstElement *encoder = gst_parse_launch(
        "audiotestsrc num-buffers=256 samplesperbuffer=1024 wave=sine volume=0.5 ! "
        "audio/x-raw,rate=48000,channels=2 ! audioconvert ! avenc_aac ! aacparse ! "
        "audio/mpeg,stream-format=adts ! appsink name=encoded sync=false", &error);
    require(encoder != nullptr && error == nullptr, "real AAC fixture encoder must build");
    GstElement *encoded = gst_bin_get_by_name(GST_BIN(encoder), "encoded");
    require(gst_element_set_state(encoder, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
            "AAC fixture encoder must run");
    std::vector<std::vector<std::uint8_t>> accessUnits;
    for (;;) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(encoded), 2 * GST_SECOND);
        if (!sample) break;
        GstMapInfo map;
        require(gst_buffer_map(gst_sample_get_buffer(sample), &map, GST_MAP_READ), "AAC fixture must map");
        accessUnits.emplace_back(map.data, map.data + map.size);
        gst_buffer_unmap(gst_sample_get_buffer(sample), &map);
        gst_sample_unref(sample);
    }
    require(accessUnits.size() >= 120 && gst_app_sink_is_eos(GST_APP_SINK(encoded)),
            "fixture must produce complete real ADTS access units");
    gst_element_set_state(encoder, GST_STATE_NULL);
    gst_object_unref(encoded);
    gst_object_unref(encoder);

    clearOutput();
    lastOutputPts = GST_CLOCK_TIME_NONE;
    outputRegressed = false;
    PresentationClockDomainWinGst clock;
    require(clock.Start(), "encoded pause clock must start");
    AudioPresentationPipeline pipeline;
    AudioPipelineConfig config;
    config.outputMode = PresentationOutputMode::SyntheticTest;
    config.diagnosticsEnabled = true;
    require(pipeline.Start(clock, config), "encoded pause shared pipeline must start");
    // Use a clocked, hardware-independent output, without changing product
    // configuration or requiring a physical WASAPI endpoint in this oracle.
    g_object_set(fixtureSink, "sync", TRUE, nullptr);
    const auto original = pipeline.Snapshot();
    const nearcast::presentation::SessionKey session{"encoded-pause", 1};
    nearcast::media::EncodedMediaDescriptor descriptor;
    descriptor.key = {session.id, 0x2001, 1};
    descriptor.kind = nearcast::media::EncodedMediaKind::Audio;
    descriptor.codec = "aac";
    descriptor.transportFormat = "adts";
    descriptor.sampleRate = 48000;
    descriptor.channels = 2;
    auto branch = pipeline.PrepareEncodedBranch(session, descriptor, 1).get();
    require(branch.accepted && branch.handle && pipeline.Prime(*branch.handle).get(),
            "real AAC branch must prime");
    std::size_t index = 0;
    auto feed = [&](BranchRecoveryAction recovery, int count) {
        const auto firstTarget = clock.Snapshot().nowClockTimeNs + 300'000'000;
        for (int i = 0; i < count; ++i) {
            IngressSample sample;
            sample.target.presentationClockEpoch = original.presentationClockEpoch;
            sample.target.sessionGeneration = 1;
            sample.target.trackGeneration = 1;
            sample.target.mapperSegmentId = 1;
            sample.target.mappingRevision = 1;
            sample.target.targetClockTimeNs = firstTarget + std::uint64_t(i) * 21'333'333;
            sample.target.durationNs = 21'333'333;
            sample.payload = accessUnits[index++ % accessUnits.size()];
            sample.recovery = i == 0 ? recovery : BranchRecoveryAction::None;
            require(pipeline.Submit(*branch.handle, std::move(sample)).status == IngressSubmitStatus::Submitted,
                    "encoded pause ingress must remain available");
            std::this_thread::sleep_for(std::chrono::milliseconds(21));
        }
    };
    const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    do {
        feed(BranchRecoveryAction::None, 1);
        if (pipeline.Branch(*branch.handle)->state == BranchLifecycleState::Ready) break;
    } while (std::chrono::steady_clock::now() < readyDeadline);
    const auto initialBranch = pipeline.Branch(*branch.handle);
    std::cout << "encoded initial state=" << static_cast<int>(initialBranch->state)
              << " decoded=" << initialBranch->decoded.buffers
              << " pcm=" << initialBranch->branchPcm.buffers
              << " services=" << initialBranch->serviceCount
              << " failure=" << static_cast<int>(pipeline.Snapshot().lastFailureScope) << std::endl;
    require(pipeline.Branch(*branch.handle)->state == BranchLifecycleState::Ready,
            "real AAC must decode to Ready with production inactive-pad policy");
    require(pipeline.ApplyParticipation({{*branch.handle, true}}).get(), "AAC must become audible");
    feed(BranchRecoveryAction::None, 35);
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    require(hasSound(), "encoded baseline must contain nonzero mixed PCM");
    for (int cycle = 0; cycle < 2; ++cycle) {
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        clearOutput();
        const auto before = pipeline.Branch(*branch.handle)->decoded.buffers;
        const auto resumePts = clock.Snapshot().nowClockTimeNs - original.baseTimeNs;
        feed(BranchRecoveryAction::NewSegment, 35);
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
        require(pipeline.Branch(*branch.handle)->decoded.buffers > before,
                "resumed real AAC must continue decoding");
        require(hasSound(resumePts), "resumed real AAC must reach mixer as nonzero PCM, not only GAP");
        require(pipeline.Snapshot().pipelineEpoch == original.pipelineEpoch &&
                    pipeline.Snapshot().baseTimeNs == original.baseTimeNs,
                "audio resume must preserve shared pipeline clock and base time");
    }
    pipeline.Stop();
    clock.Stop();
    clearOutput();
    gst_object_unref(fixtureMixer);
    fixtureMixer = nullptr;
    gst_object_unref(fixtureSink);
    fixtureSink = nullptr;
}
#endif
} // namespace
int wmain(int argc, wchar_t **argv)
{
    RuntimeConfig config;
    if (argc > 1)
    {
        const std::filesystem::path root(argv[1]);
        config.runtimeBinDirectory = (root / L"bin").u8string();
        config.pluginPath = (root / L"lib" / L"gstreamer-1.0").u8string();
        config.pluginSystemPath = config.pluginPath;
        config.pluginScanner = (root / L"libexec" / L"gstreamer-1.0" / L"gst-plugin-scanner.exe").u8string();
        config.registryPath = (std::filesystem::temp_directory_path() /
                               (L"nearcast-audio-recovery-" + std::to_wstring(GetCurrentProcessId()) + L".bin"))
                                  .u8string();
    }
    if (!ConfigureGStreamerRuntime(config))
    {
        require(LastGStreamerProbe().state == RuntimeState::BuildDisabled,
                "enabled recovery test must have a working runtime");
        std::cout << "Audio recovery unavailable build profile passed\n";
        return 0;
    }
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    auto *tracer = GST_TRACER(g_object_new(recovery_tracer_get_type(), nullptr));
    gst_object_ref_sink(tracer);
    gst_object_unref(tracer);
    if (argc < 3 || std::wstring(argv[2]) != L"--encoded-only") {
        verifyRecovery(false);
        verifyRecovery(true);
    }
    verifyEncodedPauseResume();
#endif
    std::cout << "Audio segment recovery tests passed\n";
}
