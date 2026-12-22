#include "media/gstreamer/GStreamerRuntime.h"
#include "media/gstreamer/presentation/AudioPresentationPipeline.h"
#include "media/gstreamer/presentation/HidUnifiedPresentationSession.h"
#include "media/gstreamer/presentation/PresentationClockDomainWinGst.h"
#include "media/gstreamer/presentation/PresentationWinGstCapabilities.h"
#include "media/gstreamer/presentation/VideoPresentationPipeline.h"

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <mutex>

#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
#include <gst/gst.h>
#include <gst/video/video.h>
#endif

namespace {

using namespace nearcast::media::gstreamer;
using namespace nearcast::media::gstreamer::presentation;
using nearcast::presentation::MediaKind;
using nearcast::presentation::PresentationClockTarget;
using nearcast::presentation::SessionKey;

constexpr auto kWaitLimit = std::chrono::seconds(5);

struct LayoutFrame {
    int width = 0, height = 0;
    int left = 0, top = 0, right = -1, bottom = -1;
    int nonBlackBackground = 0;
};
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
// Test-side observation of the real compositor output; no production test hooks.
std::mutex layoutCaptureMutex;
bool layoutCaptureEnabled = false;
LayoutFrame layoutFrame;
GstBuffer* layoutBuffer = nullptr;
GstCaps* layoutCaps = nullptr;
GstElement* layoutMixer = nullptr;
bool layoutSetupEnabled = false;
bool nativeWindowCaptureEnabled = false;
GstElement* nativeWindowSink = nullptr;
std::vector<GstElement*> nativeWindowSources;
LayoutFrame nativeWindowFrame;
std::uint64_t nativePresentedFrames = 0;
std::mutex nativeWindowMutex;

void capturePresentedFrame(GstElement*, GstObject*, gpointer renderTarget, gpointer)
{
    using Microsoft::WRL::ComPtr;
    auto* view = static_cast<ID3D11RenderTargetView*>(renderTarget);
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(resource.As(&texture))) return;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
        desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM) return;
    ComPtr<ID3D11Device> device;
    texture->GetDevice(&device);
    ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(&context);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return;
    context->CopyResource(staging.Get(), texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return;
    LayoutFrame observed;
    observed.width = static_cast<int>(desc.Width);
    observed.height = static_cast<int>(desc.Height);
    observed.left = observed.width;
    observed.top = observed.height;
    const int red = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ? 2 : 0;
    for (int y = 0; y < observed.height; ++y) {
        const auto* row = static_cast<const unsigned char*>(mapped.pData) + y * mapped.RowPitch;
        for (int x = 0; x < observed.width; ++x) {
            const auto* pixel = row + x * 4;
            if (pixel[red] > 230 && pixel[1] < 25 && pixel[2 - red] < 25) {
                observed.left = std::min(observed.left, x);
                observed.right = std::max(observed.right, x);
                observed.top = std::min(observed.top, y);
                observed.bottom = std::max(observed.bottom, y);
            }
        }
    }
    context->Unmap(staging.Get(), 0);
    std::lock_guard<std::mutex> lock(nativeWindowMutex);
    nativeWindowFrame = observed;
    ++nativePresentedFrames;
}
bool layoutSourceCaptureEnabled = false;
std::vector<GstElement*> layoutSources;
std::mutex audioCaptureMutex;
bool audioCaptureEnabled=false;
GstElement* capturedAudioMixer=nullptr;
double capturedAudioPeak=0;
void captureMixedAudio(GstTracer*,guint64,GstPad* pad,GstBuffer* buffer) {
    std::lock_guard<std::mutex> lock(audioCaptureMutex);
    if(!audioCaptureEnabled)return;
    GstElement* parent=gst_pad_get_parent_element(pad);
    const bool match=parent&&parent==capturedAudioMixer;
    if(parent)gst_object_unref(parent);
    if(!match)return;
    GstCaps* caps=gst_pad_get_current_caps(pad);
    const auto* structure=caps?gst_caps_get_structure(caps,0):nullptr;
    const auto* format=structure?gst_structure_get_string(structure,"format"):nullptr;
    if(format&&std::string(format)=="F32LE") {
        GstMapInfo mapped{};
        if(gst_buffer_map(buffer,&mapped,GST_MAP_READ)) {
            for(std::size_t i=0;i+sizeof(float)<=mapped.size;i+=sizeof(float)) {
                float value;std::memcpy(&value,mapped.data+i,sizeof(value));
                capturedAudioPeak=std::max(capturedAudioPeak,static_cast<double>(std::abs(value)));
            }
            gst_buffer_unmap(buffer,&mapped);
        }
    }
    if(caps)gst_caps_unref(caps);
}
struct LayoutTracer { GstTracer parent; };
struct LayoutTracerClass { GstTracerClass parent; };
G_DEFINE_TYPE(LayoutTracer, layout_tracer, GST_TYPE_TRACER)

void captureLayoutFrame(GstTracer*, guint64, GstPad* pad, GstBuffer* buffer)
{
    std::lock_guard<std::mutex> lock(layoutCaptureMutex);
    if (!layoutCaptureEnabled) return;
    GstElement* parent = gst_pad_get_parent_element(pad);
    if (!parent) return;
    GstElementFactory* factory = gst_element_get_factory(parent);
    const bool compositor = factory &&
        std::string(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory))) == "d3d11compositor";
    gst_object_unref(parent);
    if (!compositor) return;
    if (layoutBuffer) gst_buffer_unref(layoutBuffer);
    if (layoutCaps) gst_caps_unref(layoutCaps);
    layoutBuffer = gst_buffer_ref(buffer);
    layoutCaps = gst_pad_get_current_caps(pad);
}

LayoutFrame readLayoutFrame()
{
    GstBuffer* buffer = nullptr;
    GstCaps* caps = nullptr;
    {
        std::lock_guard<std::mutex> lock(layoutCaptureMutex);
        if (layoutBuffer) buffer = gst_buffer_ref(layoutBuffer);
        if (layoutCaps) caps = gst_caps_ref(layoutCaps);
    }
    LayoutFrame observed;
    if (!buffer || !caps) {
        if (buffer) gst_buffer_unref(buffer);
        if (caps) gst_caps_unref(caps);
        return observed;
    }
    GstVideoInfo info;
    gst_video_info_init(&info);
    const bool valid = caps && gst_video_info_from_caps(&info, caps);
    if (caps) gst_caps_unref(caps);
    const auto format = GST_VIDEO_INFO_FORMAT(&info);
    const bool wide = format == GST_VIDEO_FORMAT_RGBA64_LE || format == GST_VIDEO_FORMAT_BGRA64_LE;
    const bool bgra = format == GST_VIDEO_FORMAT_BGRA || format == GST_VIDEO_FORMAT_BGRA64_LE;
    if (!valid || (!wide && format != GST_VIDEO_FORMAT_BGRA && format != GST_VIDEO_FORMAT_RGBA)) {
        gst_buffer_unref(buffer);
        return observed;
    }
    GstVideoFrame frame;
    if (!gst_video_frame_map(&frame, &info, buffer, GST_MAP_READ)) {
        gst_buffer_unref(buffer);
        return observed;
    }
    observed.width = GST_VIDEO_INFO_WIDTH(&info);
    observed.height = GST_VIDEO_INFO_HEIGHT(&info);
    observed.left = observed.width;
    observed.top = observed.height;
    const auto* pixels = static_cast<const guint8*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0));
    const int stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
    for (int y = 0; y < observed.height; ++y) {
        for (int x = 0; x < observed.width; ++x) {
            const auto* pixel = pixels + y * stride + x * (wide ? 8 : 4);
            const auto component = [&](int index) {
                return wide ? static_cast<int>(pixel[index * 2] | (pixel[index * 2 + 1] << 8))
                            : static_cast<int>(pixel[index]) * 257;
            };
            if (component(bgra ? 2 : 0) > 61440 && component(1) < 4096 &&
                component(bgra ? 0 : 2) < 4096) {
                observed.left = std::min(observed.left, x);
                observed.top = std::min(observed.top, y);
                observed.right = std::max(observed.right, x);
                observed.bottom = std::max(observed.bottom, y);
            } else if (component(1) > 4096 || component(bgra ? 0 : 2) > 4096) {
                ++observed.nonBlackBackground;
            }
        }
    }
    gst_video_frame_unmap(&frame);
    gst_buffer_unref(buffer);
    return observed;
}
void layout_tracer_class_init(LayoutTracerClass*) {}
void captureLayoutMixer(GstTracer*, guint64, GstElement* element)
{
    if (nativeWindowCaptureEnabled) {
        auto* factory = gst_element_get_factory(element);
        if (factory && std::string(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory))) == "appsrc")
            nativeWindowSources.push_back(GST_ELEMENT(gst_object_ref(element)));
        if (factory && std::string(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory))) == "d3d11videosink") {
            nativeWindowSink = GST_ELEMENT(gst_object_ref(element));
            g_object_set(element, "emit-present", TRUE, "display-format", DXGI_FORMAT_B8G8R8A8_UNORM, nullptr);
            g_signal_connect(element, "present", G_CALLBACK(capturePresentedFrame), nullptr);
        }
    }
    {
        std::lock_guard<std::mutex> lock(audioCaptureMutex);
        auto* factory=gst_element_get_factory(element);
        if(audioCaptureEnabled&&factory&&std::string(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)))=="audiomixer") {
            if(capturedAudioMixer)gst_object_unref(capturedAudioMixer);
            capturedAudioMixer=GST_ELEMENT(gst_object_ref(element));
        }
    }
    std::lock_guard<std::mutex> lock(layoutCaptureMutex);
    if (!layoutSetupEnabled && !layoutSourceCaptureEnabled) return;
    GstElementFactory* factory = gst_element_get_factory(element);
    const std::string name = factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : "";
    // Each earlier canvas case can install a retained tracer. Their hooks may
    // observe the same element; count actual sources, not hook invocations.
    if (layoutSourceCaptureEnabled && name == "appsrc" &&
        std::find(layoutSources.begin(),layoutSources.end(),element)==layoutSources.end()) {
        layoutSources.push_back(GST_ELEMENT(gst_object_ref(element)));
    }
    if (layoutSetupEnabled && name == "d3d11compositor") {
        if (layoutMixer) gst_object_unref(layoutMixer);
        layoutMixer = GST_ELEMENT(gst_object_ref(element));
    }
}
void layout_tracer_init(LayoutTracer* tracer)
{
    gst_tracing_register_hook(GST_TRACER(tracer), "pad-push-pre", G_CALLBACK(captureLayoutFrame));
    gst_tracing_register_hook(GST_TRACER(tracer), "pad-push-pre", G_CALLBACK(captureMixedAudio));
    gst_tracing_register_hook(GST_TRACER(tracer), "element-new", G_CALLBACK(captureLayoutMixer));
}

void clearLayoutCapture()
{
    std::lock_guard<std::mutex> lock(layoutCaptureMutex);
    layoutCaptureEnabled = false;
    for (auto* source : layoutSources) gst_object_unref(source);
    layoutSources.clear();
    if (layoutMixer) gst_object_unref(layoutMixer);
    layoutMixer = nullptr;
    if (layoutBuffer) gst_buffer_unref(layoutBuffer);
    if (layoutCaps) gst_caps_unref(layoutCaps);
    layoutBuffer = nullptr;
    layoutCaps = nullptr;
}
#endif

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

std::string utf8(const std::wstring& value)
{
    if (value.empty()) {
        return {};
    }
    const int required =
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                            static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(required), '\0');
    require(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                                static_cast<int>(value.size()), result.data(), required, nullptr,
                                nullptr) == required,
            "runtime path must convert to UTF-8");
    return result;
}

template <typename Predicate> bool waitUntil(Predicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + kWaitLimit;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
}

PresentationClockTarget targetAt(const ClockDomainSnapshot& clock, std::uint64_t offsetNs,
                                 std::uint64_t durationNs)
{
    PresentationClockTarget target;
    target.presentationClockEpoch = clock.presentationClockEpoch;
    target.sessionGeneration = 1;
    target.trackGeneration = 1;
    target.mapperSegmentId = 1;
    target.mappingRevision = 1;
    target.targetClockTimeNs = clock.nowClockTimeNs + offsetNs;
    target.durationNs = durationNs;
    return target;
}

IngressSample videoSample(const PresentationClockTarget& target)
{
    IngressSample sample;
    sample.target = target;
    sample.payload.resize(64U * 64U * 4U, 0x40);
    return sample;
}

void verifyNativeWindowAdmission()
{
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    // No desktop capture: inspect only this fixture's synthetic red swapchain.
    std::promise<HWND> ready;
    auto nativeWindow = ready.get_future();
    std::thread ui([&]() {
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        WNDCLASSW wc{};
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"NearCastViewportRegression";
        wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM w, LPARAM l) -> LRESULT {
            if (msg == WM_SIZE) {
                if (auto child = GetWindow(hwnd, GW_CHILD))
                    MoveWindow(child, 0, 0, LOWORD(l), HIWORD(l), TRUE);
            } else if (msg == WM_APP) {
                SetWindowPos(hwnd, nullptr, 0, 0, static_cast<int>(w), static_cast<int>(l),
                             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            } else if (msg == WM_CLOSE) {
                DestroyWindow(hwnd);
                PostQuitMessage(0);
                return 0;
            }
            return DefWindowProcW(hwnd, msg, w, l);
        };
        RegisterClassW(&wc);
        auto parent = CreateWindowW(wc.lpszClassName, L"Synthetic viewport regression",
            WS_POPUP, 0, 0, 640, 360, nullptr, nullptr, wc.hInstance, nullptr);
        auto child = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE,
            0, 0, 640, 360, parent, nullptr, wc.hInstance, nullptr);
        ready.set_value(child);
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    });
    HWND child = nativeWindow.get();
    require(child != nullptr, "native viewport fixture must own a real child HWND");
    HWND parent = GetParent(child);
    std::cout << "native host DPI=" << GetDpiForWindow(child) << std::endl;
    // Start the graph at its original small size, then maximize before admission.
    nativeWindowCaptureEnabled = true;
    auto* tracer = GST_TRACER(g_object_new(layout_tracer_get_type(), nullptr));
    gst_object_ref_sink(tracer);
    gst_object_unref(tracer);
    PresentationClockDomainWinGst clock;
    require(clock.Start(), "native viewport clock must start");
    VideoPresentationPipeline video;
    VideoPipelineConfig config;
    config.windowHandle = reinterpret_cast<std::uintptr_t>(child);
    config.syntheticWidth = 64;
    config.syntheticHeight = 36;
    const double canvasWidth = config.presentationWidth;
    const double canvasHeight = config.presentationHeight;
    require(video.Start(clock, config), "native D3D11 output must start");
    SendMessageW(parent, WM_APP, 1920, 1080);
    std::vector<PresentationBranchHandle> handles;
    auto feed = [&]() {
        for (const auto& handle : handles) {
            auto sample = videoSample(targetAt(clock.Snapshot(), 100'000'000ULL, 33'333'333ULL));
            sample.payload.resize(64 * 36 * 4);
            for (std::size_t i = 0; i < sample.payload.size(); i += 4) {
                sample.payload[i] = sample.payload[i + 1] = 0;
                sample.payload[i + 2] = sample.payload[i + 3] = 255;
            }
            video.Submit(handle, std::move(sample));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    };
    auto admit = [&](const char* id, int frameRate) {
        const auto sourceCount = nativeWindowSources.size();
        auto prepared = video.PrepareSyntheticBranch({id, 1}, 1, 1).get();
        require(prepared.accepted && prepared.handle && video.Prime(*prepared.handle).get(),
                "new source must prime on the resized host");
        require(nativeWindowSources.size() == sourceCount + 1,
                "native fixture must observe each actual ingress source");
        // Different input rates force real downstream caps renegotiation on
        // admission/withdrawal, the same streaming-thread resize as real casts.
        GstCaps* caps = nullptr;
        g_object_get(nativeWindowSources.back(), "caps", &caps, nullptr);
        require(caps != nullptr, "synthetic source must have raw video caps");
        caps = gst_caps_make_writable(caps);
        gst_caps_set_simple(caps, "framerate", g_type_from_name("GstFraction"), frameRate, 1, nullptr);
        g_object_set(nativeWindowSources.back(), "caps", caps, nullptr);
        gst_caps_unref(caps);
        handles.push_back(*prepared.handle);
        require(waitUntil([&]() {
            feed();
            return video.Branch(handles.back())->state == BranchLifecycleState::Ready;
        }), "new source must reach its decoded boundary");
    };
    auto checkLayout = [&](const char* phase, int width, int height) {
        std::vector<VideoBranchLayout> layout;
        for (std::size_t i = 0; i < handles.size(); ++i)
            layout.push_back({handles[i], 1, {static_cast<nearcast::presentation::SlotId>(i),
                i * canvasWidth / handles.size(), 0, canvasWidth / handles.size(), canvasHeight}});
        auto committed = video.ApplyLayout(layout).get();
        require(committed.applied, "admission layout must commit");
        handles = committed.handles;
        std::uint64_t before = 0;
        {
            std::lock_guard<std::mutex> lock(nativeWindowMutex);
            nativeWindowFrame = {};
            before = nativePresentedFrames;
        }
        const double scale = std::min(width / canvasWidth, height / canvasHeight);
        const double left = (width - canvasWidth * scale) / 2;
        const double top = (height - canvasHeight * scale) / 2 +
                           (handles.size() == 1 ? 0 : canvasHeight * scale / 4);
        LayoutFrame frame;
        auto stableSince = std::chrono::steady_clock::time_point{};
        const bool correct = waitUntil([&]() {
            feed();
            std::lock_guard<std::mutex> lock(nativeWindowMutex);
            frame = nativeWindowFrame;
            const bool matches = frame.width == width && frame.height == height &&
                   std::abs(frame.left - left) <= 2 &&
                   std::abs(frame.right - (width - left - 1)) <= 2 &&
                   std::abs(frame.top - top) <= 2 &&
                   std::abs(frame.bottom - (height - top - 1)) <= 2;
            if (!matches) stableSince = {};
            else if (stableSince == std::chrono::steady_clock::time_point{})
                stableSince = std::chrono::steady_clock::now();
            return matches && nativePresentedFrames >= before + 3 &&
                              std::chrono::steady_clock::now() - stableSince >=
                              std::chrono::milliseconds(200);
        });
        std::cout << phase << " host=" << width << 'x' << height << " swapchain="
                  << frame.width << 'x' << frame.height << " red=" << frame.left << ','
                  << frame.top << '-' << frame.right << ',' << frame.bottom << std::endl;
        require(correct, "new/rejoined sources must fill the current native viewport without a manual resize");
    };
    auto requireOutputRate = [&](int expected, const char* message) {
        const auto before = video.Snapshot().outputProgress;
        auto* pad = gst_element_get_static_pad(nativeWindowSink, "sink");
        require(pad != nullptr, "native sink exposes its negotiated video caps");
        int numerator = 0, denominator = 0;
        const auto matches = waitUntil([&]() {
            feed();
            auto* caps = gst_pad_get_current_caps(pad);
            const bool correct = caps && gst_structure_get_fraction(
                gst_caps_get_structure(caps, 0), "framerate", &numerator, &denominator) &&
                numerator == expected * denominator;
            if (caps) gst_caps_unref(caps);
            return correct && video.Snapshot().outputProgress >= before + 3;
        });
        gst_object_unref(pad);
        std::cout << "Native video output rate " << numerator << '/' << denominator << std::endl;
        require(matches, message);
    };
    admit("first", 24);
    checkLayout("maximized-first-admission", 1920, 1080);
    require(video.SetFrameRateLimit(30).get(), "apply a live video frame rate limit");
    requireOutputRate(24, "a 30 FPS limit preserves a 24 FPS source cadence");
    require(video.SetFrameRateLimit(0).get(), "clear the live video frame rate limit");
    admit("second", 60);
    checkLayout("maximized-second-admission", 1920, 1080);
    requireOutputRate(60, "native video follows the fastest input with no limit");
    const auto outputBefore = video.Snapshot();
    require(video.SetFrameRateLimit(30).get(), "limit the live 60 FPS scene");
    requireOutputRate(30, "native video negotiates a 30 FPS ceiling and keeps rendering");
    require(video.SetFrameRateLimit(0).get(), "restore the normal presentation rate");
    requireOutputRate(60, "removing the ceiling restores native presentation cadence");
    const auto outputAfter = video.Snapshot();
    require(outputAfter.pipelineEpoch == outputBefore.pipelineEpoch &&
                outputAfter.baseTimeNs == outputBefore.baseTimeNs &&
                std::all_of(handles.begin(), handles.end(), [&](const auto& handle) {
                    const auto branch = video.Branch(handle);
                    return branch && branch->state == BranchLifecycleState::Active;
                }),
            "live frame rate changes preserve the pipeline clock and active branches");
    require(video.Detach(handles.back()).get(), "second source must withdraw");
    handles.pop_back();
    checkLayout("maximized-withdrawal", 1920, 1080);
    admit("rejoined", 24);
    checkLayout("maximized-readmission", 1920, 1080);
    SendMessageW(parent, WM_APP, 960, 540);
    checkLayout("restored", 960, 540);
    SendMessageW(parent, WM_APP, 900, 1200);
    checkLayout("portrait-letterbox", 900, 1200);
    SendMessageW(parent, WM_APP, 2560, 1440);
    checkLayout("fullscreen", 2560, 1440);
    video.Stop();
    nativeWindowCaptureEnabled = false;
    clock.Stop();
    if (nativeWindowSink) gst_object_unref(nativeWindowSink);
    nativeWindowSink = nullptr;
    for (auto* source : nativeWindowSources) gst_object_unref(source);
    nativeWindowSources.clear();
    SendMessageW(parent, WM_CLOSE, 0, 0);
    ui.join();
#endif
}

IngressSample audioSample(const PresentationClockTarget& target)
{
    IngressSample sample;
    sample.target = target;
    sample.payload.resize(480U * 2U * sizeof(float), 0);
    return sample;
}

void verifyMixedAudioGain() {
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    {std::lock_guard<std::mutex> lock(audioCaptureMutex);audioCaptureEnabled=true;capturedAudioPeak=0;}
    PresentationClockDomainWinGst clock;require(clock.Start(),"mix gain clock starts");
    AudioPresentationPipeline pipeline;AudioPipelineConfig config;config.outputMode=PresentationOutputMode::SyntheticTest;
    require(pipeline.Start(clock,config),"real synthetic-output audio mixer starts");
    auto a=pipeline.PrepareSyntheticBranch({"mix-a",1},1,1).get();
    auto b=pipeline.PrepareSyntheticBranch({"mix-b",1},1,2).get();
    require(a.handle&&b.handle&&pipeline.Prime(*a.handle).get()&&pipeline.Prime(*b.handle).get(),"two PCM branches prime");
    const auto target=targetAt(clock.Snapshot(),300'000'000ULL,10'000'000ULL);
    pipeline.Submit(*a.handle,audioSample(target));pipeline.Submit(*b.handle,audioSample(target));
    require(waitUntil([&]{return pipeline.Branch(*a.handle)->state==BranchLifecycleState::Ready&&pipeline.Branch(*b.handle)->state==BranchLifecycleState::Ready;}),"both mixer branches become ready");
    require(pipeline.ApplyParticipation({{*a.handle,true},{*b.handle,true}}).get(),"enable both inputs");
    const auto gains=[&] {
        std::vector<double> result;
        std::lock_guard<std::mutex> lock(audioCaptureMutex);
        if(!capturedAudioMixer)return result;
        auto* iterator=gst_element_iterate_sink_pads(capturedAudioMixer);GValue item=G_VALUE_INIT;
        while(gst_iterator_next(iterator,&item)==GST_ITERATOR_OK) {
            double value=0;g_object_get(g_value_get_object(&item),"volume",&value,nullptr);result.push_back(value);g_value_reset(&item);
        }
        g_value_unset(&item);gst_iterator_free(iterator);std::sort(result.begin(),result.end());return result;
    };
    require(gains()==std::vector<double>({0.5,0.5}),"mix gain must be 1/N on real mixer pads, not two full-scale inputs");
    require(!pipeline.ApplyParticipation({{*a.handle,false},{*a.handle,true}}).get()&&gains()==std::vector<double>({0.5,0.5}),"duplicate command is rejected before any gain mutation");
    auto stale=*b.handle;++stale.branchGeneration;
    require(!pipeline.ApplyParticipation({{*a.handle,false},{stale,false}}).get()&&gains()==std::vector<double>({0.5,0.5}),"stale command batch cannot partially mute a valid peer");
    require(pipeline.ApplyParticipation({{*b.handle,false}}).get()&&gains()==std::vector<double>({0.0,1.0}),"partial participation retains and renormalizes untouched active input");
    require(pipeline.ApplyParticipation({{*b.handle,true}}).get()&&gains()==std::vector<double>({0.5,0.5}),"reenabling peer safely restores headroom");
    const auto sampleClock=clock.Snapshot();
    for(unsigned i=0;i<20;++i) {
        auto sample=audioSample(targetAt(sampleClock,400'000'000ULL+i*10'000'000ULL,10'000'000ULL));
        const float value=0.8F;
        for(std::size_t j=0;j<sample.payload.size();j+=sizeof(value))std::memcpy(sample.payload.data()+j,&value,sizeof(value));
        pipeline.Submit(*a.handle,sample);pipeline.Submit(*b.handle,std::move(sample));
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(waitUntil([&]{std::lock_guard<std::mutex> lock(audioCaptureMutex);return capturedAudioPeak>0.79;}),"mixed output contains real nonzero PCM");
    {std::lock_guard<std::mutex> lock(audioCaptureMutex);require(capturedAudioPeak<0.81,"coherent normalized mix must not double amplitude");}
    const auto rebuilt=pipeline.Rebuild().get();
    require(rebuilt.rebuilt&&gains()==std::vector<double>({0.5,0.5}),"shared rebuild preserves bounded gains");
    pipeline.Stop();clock.Stop();
    {std::lock_guard<std::mutex> lock(audioCaptureMutex);audioCaptureEnabled=false;if(capturedAudioMixer)gst_object_unref(capturedAudioMixer);capturedAudioMixer=nullptr;}
#endif
}

void verifyRuntimeAudioPolicies() {
    using namespace nearcast::presentation;
    HidConcurrentPresentationRuntime runtime;HidUnifiedPresentationOptions options;
    options.outputMode=PresentationOutputMode::SyntheticTest;options.enableVideo=false;options.presentationCapacity=4;
    require(runtime.Start(options),"policy runtime starts without another audio output owner");
    const ReceiverFence fence{1,1,1};
    auto a=runtime.OpenReceiverSession({"hid","axent","policy-a",1,"endpoint-a"},fence);
    auto b=runtime.OpenReceiverSession({"airplay","uxplay","policy-b",1,"endpoint-b"},fence);
    require(a&&b,"independent protocol-neutral policy sessions open");
    std::uint32_t sequence=0;
    const auto feed=[&](const SessionKey& key) {
        // The coordinator uses videoBufferCapacity for its priming queue,
        // including when audio drives admission in this fixture.
        require(waitUntil([&] {
            const auto session = runtime.SessionSnapshot(key);
            require(session && session->audioBranch, "policy PCM branch must exist before feeding");
            return session->semantic.queuedBuffers < options.videoBufferCapacity &&
                   session->audioBranch->queuedBuffers < options.audioBufferCapacity;
        }), "policy PCM ingress must have room before feeding");
        nearcast::media::EncodedMediaChunk pcm;
        pcm.key = {key.id, 2, 1};
        pcm.seqId = ++sequence;
        pcm.recoveredTimestampValid = true;
        pcm.recoveredTimestampNs = 1'000'000'000'000'000'000ULL + std::uint64_t(sequence) * 10'000'000;
        pcm.data.resize(480 * 2 * 2);
        HidUnifiedSubmissionTiming timing;
        const auto status = runtime.Submit(key, fence, nearcast::media::EncodedMediaKind::Audio,
                                           pcm, 0, 0, &timing);
        if (status != HidUnifiedRouteStatus::Routed) {
            const auto session = runtime.SessionSnapshot(key);
            std::cerr << "PCM " << key.id << " #" << pcm.seqId << " route="
                      << static_cast<int>(status) << " detail=" << timing.ingressDetail
                      << " semantic-queued=" << (session ? session->semantic.queuedBuffers : 0)
                      << " audio-queued=" << (timing.branch ? timing.branch->queuedBuffers : 0)
                      << " audio-state=" << (timing.branch ? static_cast<int>(timing.branch->state) : -1)
                      << '\n';
        }
        require(status == HidUnifiedRouteStatus::Routed, "real PCM routes through session policy runtime");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    };
    const auto open=[&](const SessionKey& key) {
        nearcast::media::EncodedMediaDescriptor pcm;pcm.key={key.id,2,1};pcm.kind=nearcast::media::EncodedMediaKind::Audio;
        pcm.codec="pcm";pcm.transportFormat="s16le";pcm.sampleRate=48000;pcm.channels=2;
        pcm.timingBasis=nearcast::media::MediaTimingBasis::RecoveredLocalNtp;
        require(runtime.OpenStream(key,fence,pcm),"policy PCM stream opens");
    };
    open(*a);
    require(waitUntil([&]{feed(*a);return runtime.Snapshot().audibleSessions==std::vector<SessionKey>{*a};}),"first automatic source sounds");
    open(*b);
    require(waitUntil([&]{feed(*a);feed(*b);return runtime.Snapshot().audibleSessions==std::vector<SessionKey>{*b};}),"second actual presentation takes automatic exclusive sound");
    const auto identity=runtime.Snapshot();
    const auto uiTarget=[&](const SessionKey& session){
        const auto snap=runtime.Snapshot();
        const auto slot=std::find_if(snap.slots.begin(),snap.slots.end(),[&](const auto& s){return s.occupant==session;});
        require(slot!=snap.slots.end(),"UI target requires a currently presented slot");
        return PresentationControlTarget{session,slot->slotId,slot->bindingGeneration,snap.lifecycleGeneration};
    };
    const auto originalA=uiTarget(*a);
    require(runtime.SetAudioControlMode(AudioControlMode::Manual)&&runtime.Snapshot().audibleSessions.empty(),"manual mode atomically disables existing sound");
    require(runtime.SetAudioEnabled(*a,true)&&runtime.SetAudioEnabled(*b,true)&&runtime.Snapshot().audibleSessions==std::vector<SessionKey>{*b},"manual exclusive enable replaces peer");
    require(runtime.SetAudioMixMode(AudioMixMode::Mix)&&runtime.Snapshot().audibleSessions==std::vector<SessionKey>{*b},"live mix change does not resurrect A");
    require(runtime.SetAudioEnabled(*a,true)&&runtime.Snapshot().audibleSessions.size()==2,"manual mixed selection reaches actual graph");
    require(runtime.SessionSnapshot(*a)->audioBranch->audioGain==0.5&&runtime.SessionSnapshot(*b)->audioBranch->audioGain==0.5,"runtime applies normalized two-input gains");
    runtime.PollPresentation();
    require(runtime.SetAudioControlMode(AudioControlMode::Manual)&&runtime.Snapshot().audibleSessions.size()==2,"same manual mode preserves chosen audio");
    require(!runtime.SetAudioEnabled({a->id,a->generation+1},true),"stale UI generation cannot affect a current branch");
    auto invalid=originalA;++invalid.bindingGeneration;
    require(!runtime.ApplyPresentationControl(invalid,PresentationControlAction::StopCasting),"stale slot binding cannot disconnect current peer");
    invalid=originalA;++invalid.lifecycleGeneration;
    require(!runtime.ApplyPresentationControl(invalid,PresentationControlAction::SetAudioEnabled,false),"stale runtime epoch cannot mute current output");
    require(runtime.ApplyPresentationControl(originalA,PresentationControlAction::SetAudioEnabled,false)&&runtime.Snapshot().audibleSessions==std::vector<SessionKey>{*b},"fenced UI mute changes exactly A");
    require(runtime.ApplyPresentationControl(originalA,PresentationControlAction::SetAudioEnabled,true),"fenced UI enable restores A through mix policy");
    require(runtime.QuiesceReceiverSession(*a,fence)&&runtime.Snapshot().enabledAudioSessions==std::vector<SessionKey>{*b},"explicit withdrawal synchronously clears its audio intent");
    open(*a);
    require(waitUntil([&]{feed(*a);feed(*b);return runtime.Snapshot().presentedSessions.size()==2;}),"same session may present again without reconnecting peer");
    require(runtime.Snapshot().enabledAudioSessions==std::vector<SessionKey>{*b},"manual re-presentation with same session identity starts disabled");
    require(!runtime.ApplyPresentationControl(originalA,PresentationControlAction::SetAudioEnabled,true),"old visual binding cannot control same-session re-presentation");
    require(runtime.SetAudioEnabled(*a,true),"explicitly enable re-presented source");
    const auto policyIdentity=runtime.Snapshot();
    require(runtime.SetAudioEnabled(*a,false)&&runtime.SetAudioEnabled(*b,false),"manual can mute every presented source");
    for(int i=0;i<4;++i){feed(*a);feed(*b);runtime.PollPresentation();}
    require(runtime.Snapshot().audibleSessions.empty(),"live PCM and polls do not undo explicit mutes");
    require(runtime.SetAudioControlMode(AudioControlMode::Automatic)&&runtime.Snapshot().audibleSessions.empty(),
        "automatic defaults cannot override two explicit mutes");
    require(runtime.SetAudioEnabled(*a,true)&&runtime.SetAudioEnabled(*b,true)&&runtime.Snapshot().audibleSessions.size()==2,
        "explicit restore re-enables both mixed inputs");
    const auto after=runtime.Snapshot();
    require(after.slots==policyIdentity.slots&&after.audioPipeline.pipelineId==identity.audioPipeline.pipelineId&&
        after.audioPipeline.pipelineEpoch==identity.audioPipeline.pipelineEpoch&&after.audioPipeline.baseTimeNs==identity.audioPipeline.baseTimeNs&&
        after.audioPipeline.presentationClockEpoch==identity.audioPipeline.presentationClockEpoch,"policy changes preserve graph, clock and slot identity");
    const auto meetingIdentity=runtime.Snapshot();
    auto focus=runtime.ApplyPresentationControlDetailed(uiTarget(*a),PresentationControlAction::SetPrimary,false,meetingIdentity.meetingRevision);
    require(focus.status==PresentationMutationStatus::Applied&&runtime.Snapshot().primarySession==a,"exact owner focuses without re-admission");
    require(std::abs(runtime.SessionSnapshot(*a)->audioBranch->audioGain-.84)<1e-8&&std::abs(runtime.SessionSnapshot(*b)->audioBranch->audioGain-.16)<1e-8,"actual shared audio graph applies 84/16 weights, not 1/N twice");
    const auto recoveryBefore=runtime.Snapshot();RuntimeFailureNotification failure;
    failure.observation={FailureSource::AudioMixer,MediaKind::Audio,false,"meeting-weighted-audio-recovery"};
    failure.lifecycleGeneration=recoveryBefore.lifecycleGeneration;failure.presentationClockEpoch=recoveryBefore.audioPipeline.presentationClockEpoch;failure.pipelineEpoch=recoveryBefore.audioPipeline.pipelineEpoch;
    require(runtime.EnqueueFailure(failure)&&runtime.WaitForRecoveryIdle(),"weighted meeting shared audio recovery completes");
    require(waitUntil([&]{feed(*a);feed(*b);const auto left=runtime.SessionSnapshot(*a),right=runtime.SessionSnapshot(*b);return left&&right&&left->audioBranch&&right->audioBranch&&std::abs(left->audioBranch->audioGain-.84)<1e-8&&std::abs(right->audioBranch->audioGain-.16)<1e-8;}),"recovery restores final weighted gains rather than uniform 1/N");
    const auto recoveredIdentity=runtime.Snapshot();require(recoveredIdentity.primarySession==a&&recoveredIdentity.audioPipeline.pipelineEpoch==recoveryBefore.audioPipeline.pipelineEpoch+1&&recoveredIdentity.audioPipeline.presentationClockEpoch==recoveryBefore.audioPipeline.presentationClockEpoch,"audio recovery preserves primary and common clock");
    require(runtime.ApplyPresentationControlDetailed(uiTarget(*b),PresentationControlAction::SetPrimary,false,meetingIdentity.meetingRevision).status==PresentationMutationStatus::StaleTarget,"stale meeting revision cannot switch audio or primary");
    auto meeting=runtime.Snapshot().meeting;meeting.audioFollow=false;require(runtime.SetMeetingSettings(meeting),"follow off applies");
    require(runtime.SessionSnapshot(*a)->audioBranch->audioGain==.5&&runtime.SessionSnapshot(*b)->audioBranch->audioGain==.5,"off restores normal mix gain");
    require(runtime.ApplyPresentationControlDetailed(uiTarget(*b),PresentationControlAction::SetPrimary,false,runtime.Snapshot().meetingRevision).status==PresentationMutationStatus::Applied,"change picture with follow off");
    require(runtime.SessionSnapshot(*a)->audioBranch->audioGain==.5&&runtime.SessionSnapshot(*b)->audioBranch->audioGain==.5,"picture swap with follow off does not alter gains");
    require(runtime.SetAudioControlMode(AudioControlMode::Manual),"global manual remains independent");meeting.audioFollow=true;require(runtime.SetMeetingSettings(meeting),"follow on in manual mode");
    const auto checkAudio=[&](std::vector<SessionKey> expected) {
        runtime.PollPresentation();
        const auto snapshot=runtime.Snapshot();
        require(snapshot.enabledAudioSessions==expected&&snapshot.audibleSessions==expected,
            "ready source toolbar selections and applied output must agree");
        for(const auto& key:{*a,*b}){
            const auto branch=runtime.SessionSnapshot(key)->audioBranch;
            const bool on=std::find(expected.begin(),expected.end(),key)!=expected.end();
            require(branch&&branch->audible==on&&branch->audioGain==(on?1.0:0.0),
                "only the enabled primary reaches the shared graph at unity");
        }
    };
    const auto promote=[&](const SessionKey& key) {
        require(runtime.ApplyPresentationControlDetailed(uiTarget(key),PresentationControlAction::SetPrimary,false,
            runtime.Snapshot().meetingRevision).status==PresentationMutationStatus::Applied,"switch existing primary");
    };
    checkAudio({});
    require(runtime.ApplyPresentationControl(uiTarget(*b),PresentationControlAction::SetAudioEnabled,true),"user enables B");
    checkAudio({*b});
    require(runtime.SetAudioMixMode(AudioMixMode::Exclusive),"exclusive follow switch");
    promote(*a);checkAudio({});
    require(runtime.ApplyPresentationControl(uiTarget(*a),PresentationControlAction::SetAudioEnabled,true),"user enables A");
    checkAudio({*a});
    promote(*b);checkAudio({*b});
    promote(*a);checkAudio({*a});
    require(runtime.ApplyPresentationControl(uiTarget(*a),PresentationControlAction::SetAudioEnabled,false),"user mutes A");
    for(int i=0;i<2;++i){
        promote(*b);checkAudio({*b});
        promote(*a);checkAudio({});
    }
    require(runtime.ApplyPresentationControl(uiTarget(*a),PresentationControlAction::SetAudioEnabled,true),"only explicit enable restores A");
    checkAudio({*a});
    const auto preserved=runtime.Snapshot();require(preserved.slots==meetingIdentity.slots&&preserved.audioPipeline.pipelineEpoch==recoveredIdentity.audioPipeline.pipelineEpoch&&preserved.audioPipeline.baseTimeNs==recoveredIdentity.audioPipeline.baseTimeNs,"meeting controls preserve clock and binding identity");
    require(runtime.ApplyPresentationControlDetailed(uiTarget(*a),PresentationControlAction::EndPrimary,false,preserved.meetingRevision).status==PresentationMutationStatus::Applied,"leave emphasis");
    require(runtime.SetAudioControlMode(AudioControlMode::Automatic),"restore explicit baseline policy for withdrawal check");
    require(runtime.ApplyPresentationControl(uiTarget(*b),PresentationControlAction::StopCasting),"UI Stop retires exactly B");runtime.PollPresentation();
    const auto stopped=runtime.TakeRetentionRequests();
    require(stopped.size()==1&&stopped.front().session==*b&&stopped.front().action==RetentionAction::Disconnect,"UI Stop queues one exact protocol disconnect");
    require(runtime.Snapshot().audibleSessions==std::vector<SessionKey>{*a}&&runtime.SessionSnapshot(*a)->audioBranch->audioGain==1.0,"remaining mixed source regains unity gain");
    require(!runtime.SetAudioEnabled(*b,true),"closed session cannot be reenabled");
    require(runtime.Snapshot().audioPipeline.pipelineEpoch==recoveredIdentity.audioPipeline.pipelineEpoch,"per-view Stop preserves shared pipeline");
    runtime.Stop();require(!runtime.SetAudioControlMode(AudioControlMode::Manual)&&!runtime.SetAudioEnabled(*a,true),"stopped runtime rejects controls");
}

bool hasLifecycleEvent(const std::vector<ExecutionEvent>& events, MediaKind kind,
                       BranchLifecycleState state)
{
    return std::any_of(events.begin(), events.end(), [kind, state](const ExecutionEvent& event) {
        return event.mediaKind == kind && event.branchState == state;
    });
}

void verifySerializedMutationEvents(const std::vector<ExecutionEvent>& events,
                                    std::uint64_t graphThreadToken)
{
    std::uint64_t previous = 0;
    bool observed = false;
    for (const auto& event : events) {
        if (!event.structuralMutation) {
            continue;
        }
        require(event.graphThreadToken == graphThreadToken,
                "every structural event must originate on its owning graph-control "
                "thread");
        require(event.mutationSequence > previous,
                "structural mutation events must be totally ordered by one sequence");
        previous = event.mutationSequence;
        observed = true;
    }
    require(observed, "the integration run must observe structural mutation events");
}

void verifyUnavailableBuild()
{
    const auto capabilities = ProbeUnifiedPresentationCapabilities();
    require(capabilities.availability == FoundationAvailability::BuildDisabled,
            "a no-GStreamer build must report BuildDisabled explicitly");
    require(!capabilities.unifiedPresentationAvailable && !capabilities.unifiedProfileDefault &&
                capabilities.defaultExecutionProfile == "LegacySplitSingleSession",
            "a disabled optional feature must not silently promote or emulate "
            "UnifiedPresentation");

    PresentationClockDomainWinGst clock;
    require(!clock.Start() &&
                clock.Snapshot().availability == FoundationAvailability::BuildDisabled,
            "clock creation must fail closed when the platform feature is "
            "compiled out");
}

void verifyCapabilities(const UnifiedPresentationCapabilities& capabilities)
{
    require(capabilities.availability == FoundationAvailability::Available &&
                capabilities.unifiedPresentationAvailable,
            "the packaged Windows runtime must expose the Unified foundation "
            "profile");
    require(capabilities.gstreamerVersionAtLeast124 && capabilities.appsrcAvailable &&
                capabilities.queueAvailable,
            "Unified capability requires GStreamer 1.24+, appsrc, and queue");
    require(
        capabilities.d3d11CompositorAvailable && capabilities.d3d11CompositorIgnoreInactivePads &&
            capabilities.d3d11CompositorAdapterSelectable &&
            capabilities.d3d11MemoryCompositionAvailable && capabilities.d3d11VideoSinkAvailable &&
            capabilities.d3d11VideoSinkAdapterSelectable,
        "video capability must expose composed D3D11Memory topology and "
        "inactive-pad isolation");
    require(capabilities.audioMixerAvailable && capabilities.audioMixerIgnoreInactivePads &&
                !capabilities.audioSinkFactory.empty(),
            "audio capability must expose audiomixer, inactive-pad isolation, "
            "and a WASAPI sink");
    require(capabilities.audioFormat == "F32LE" && capabilities.audioRate == 48'000 &&
                capabilities.audioChannels == 2 && capabilities.audioLayout == "interleaved" &&
                capabilities.audioSinkSync && !capabilities.audioSinkProvidesClock &&
                capabilities.audioSinkResampleSlave,
            "audio capability must retain the frozen normalized and clock-following "
            "output contract");
    require(capabilities.d3d11Domain.available && !capabilities.d3d11Domain.adapterName.empty() &&
                capabilities.d3d11Domain.adapterLuid != 0,
            "selected D3D11 adapter identity must be observable");
    require(!capabilities.unifiedProfileDefault &&
                capabilities.defaultExecutionProfile == "LegacySplitSingleSession" &&
                capabilities.effectiveExecutionProfile == "UnifiedPresentationFoundation" &&
                capabilities.validatedVideoPresentationCapacity == 1 &&
                capabilities.validatedAudioMixCapacity == 1,
            "the foundation must remain capacity-one and non-default without a "
            "promotion claim");
    require(ParseUnifiedPresentationCapacity("") == 1 &&
                ParseUnifiedPresentationCapacity("1") == 1 &&
                ParseUnifiedPresentationCapacity("2") == 2 &&
                ParseUnifiedPresentationCapacity("4") == 4 &&
                ParseUnifiedPresentationCapacity("9") == 9 &&
                ParseUnifiedPresentationCapacity("16") == 16 &&
                !ParseUnifiedPresentationCapacity("3").has_value() &&
                !ParseUnifiedPresentationCapacity("5").has_value() &&
                !ParseUnifiedPresentationCapacity("17").has_value(),
            "only explicit 1, 2, W4, W9 and W16 engineering capacities may be configured");

    const VideoInputDomain matching{true, capabilities.d3d11Domain.adapterLuid};
    require(EvaluateVideoInputDomain(capabilities, matching) ==
                VideoInputDomainDecision::AcceptedSelectedD3D11Domain,
            "matching selected-adapter D3D11 input must be accepted");
    const VideoInputDomain mismatch{true, capabilities.d3d11Domain.adapterLuid ^ 0x1ULL};
    require(EvaluateVideoInputDomain(capabilities, mismatch) ==
                VideoInputDomainDecision::RejectedCrossAdapter,
            "cross-adapter D3D11 input must fail explicitly");
    require(EvaluateVideoInputDomain(capabilities, VideoInputDomain{false, 0}) ==
                VideoInputDomainDecision::ExplicitSystemMemoryFallbackRequired,
            "system-memory input must be labeled as an explicit fallback, never "
            "silently accepted as the normal path");
}

void verifyCanvasCase(int sourceWidth, int sourceHeight, int canvasWidth, int canvasHeight,
                      nearcast::presentation::SlotGeometry geometry, LayoutFrame expected)
{
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    PresentationClockDomainWinGst clock;
    require(clock.Start(), "layout regression clock must start");
    VideoPresentationPipeline video;
    VideoPipelineConfig config;
    config.outputMode = PresentationOutputMode::SyntheticTest;
    config.syntheticWidth = sourceWidth;
    config.syntheticHeight = sourceHeight;
    config.presentationWidth = canvasWidth;
    config.presentationHeight = canvasHeight;
    // Raw fixture bytes are decoded BGRA, unlike bounded encoded HID access units.
    config.ingressByteCapacity = std::max(config.ingressByteCapacity,
        static_cast<std::size_t>(sourceWidth) * sourceHeight * 4 * 4);
    {
        std::lock_guard<std::mutex> lock(layoutCaptureMutex);
        layoutSetupEnabled = true;
    }
    require(video.Start(clock, config), "layout regression pipeline must start");
    {
        std::lock_guard<std::mutex> lock(layoutCaptureMutex);
        layoutSetupEnabled = false;
        require(layoutMixer != nullptr, "geometry fixture must observe its real compositor");
        // Isolate geometry from raw-fixture first-buffer dropping/inactive-pad EOS.
        // The production ignore-inactive-pads policy and its existing tests are unchanged.
        g_object_set(layoutMixer, "ignore-inactive-pads", FALSE, nullptr);
    }
    auto branch = video.PrepareSyntheticBranch(SessionKey{"layout-source", 1}, 1, 1).get();
    require(branch.accepted && branch.handle && video.Prime(*branch.handle).get(),
            "layout source must prime before committing its geometry");
    auto sample = videoSample(targetAt(clock.Snapshot(), 100'000'000ULL, 33'333'333ULL));
    sample.payload.resize(static_cast<std::size_t>(sourceWidth) * sourceHeight * 4);
    for (std::size_t index = 0; index < sample.payload.size(); index += 4) {
        sample.payload[index] = 0;
        sample.payload[index + 1] = 0;
        sample.payload[index + 2] = 255;
        sample.payload[index + 3] = 255;
    }
    for (int index = 0; index < 3; ++index) {
        sample.target = targetAt(clock.Snapshot(), 100'000'000ULL + index * 33'333'333ULL, 33'333'333ULL);
        require(waitUntil([&]() {
            const auto status = video.Submit(*branch.handle, sample).status;
            require(status == IngressSubmitStatus::Submitted || status == IngressSubmitStatus::WouldBlock,
                    "layout ingress must remain current while waiting for bounded capacity");
            return status == IngressSubmitStatus::Submitted;
        }), "priming must eventually accept each complete fixture frame");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    require(waitUntil([&]() { return video.Branch(*branch.handle)->state == BranchLifecycleState::Ready; }),
            "the real first decoded frame must negotiate before layout commit");
    require(video.Activate(*branch.handle).get(), "source must activate before the late layout update");
    sample.target = targetAt(clock.Snapshot(), 260'000'000ULL, 33'333'333ULL);
    require(waitUntil([&]() {
        return video.Submit(*branch.handle, sample).status == IngressSubmitStatus::Submitted;
    }),
            "source-sized output must negotiate before the regression relayout");
    const auto layout = video.ApplyLayout({{*branch.handle, 1, geometry}}).get();
    require(layout.applied, "single source must commit the full canvas rectangle");
    {
        std::lock_guard<std::mutex> lock(layoutCaptureMutex);
        layoutFrame = {};
        layoutCaptureEnabled = true;
    }
    for (int index = 0; index < 4; ++index) {
        sample.target = targetAt(clock.Snapshot(), 50'000'000ULL + index * 33'333'333ULL, 33'333'333ULL);
        const auto submitted = video.Submit(layout.handles.front(), sample).status;
        require(submitted == IngressSubmitStatus::Submitted || submitted == IngressSubmitStatus::WouldBlock,
                "committed layout must accept subsequent frames");
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    require(waitUntil([]() {
        layoutFrame = readLayoutFrame();
        return layoutFrame.width > 0;
    }), "geometry regression must observe a real output buffer");
    std::cout << "negotiated canvas=" << layoutFrame.width << 'x' << layoutFrame.height << std::endl;
    require(layoutFrame.width == canvasWidth && layoutFrame.height == canvasHeight,
            "compositor output must match the layout canvas, not the primed source size");
    const bool captured = waitUntil([]() {
        layoutFrame = readLayoutFrame();
        return layoutFrame.right >= 0;
    });
    require(captured, "layout regression must observe actual compositor pixels");
    LayoutFrame observed;
    {
        std::lock_guard<std::mutex> lock(layoutCaptureMutex);
        observed = layoutFrame;
        layoutCaptureEnabled = false;
        if (layoutBuffer) gst_buffer_unref(layoutBuffer);
        if (layoutCaps) gst_caps_unref(layoutCaps);
        layoutBuffer = nullptr;
        layoutCaps = nullptr;
    }
    std::cout << "layout source=" << sourceWidth << 'x' << sourceHeight
              << " output=" << observed.width << 'x' << observed.height
              << " content=" << observed.left << ',' << observed.top << '-'
              << observed.right << ',' << observed.bottom << '\n';
    require(observed.width == canvasWidth && observed.height == canvasHeight,
            "compositor output must match the layout canvas, not the primed source size");
    require(std::abs(observed.left - expected.left) <= 2 &&
            std::abs(observed.top - expected.top) <= 2 &&
            std::abs(observed.right - expected.right) <= 2 &&
            std::abs(observed.bottom - expected.bottom) <= 2,
            "content must fit its slot centered without stretching or cropping");
    require(observed.nonBlackBackground == 0,
            "unused canvas and letterboxing must be black, not checkerboard");
    {
        std::lock_guard<std::mutex> lock(layoutCaptureMutex);
        gst_object_unref(layoutMixer);
        layoutMixer = nullptr;
    }
    video.Stop();
    clock.Stop();
#endif
}

void verifySingleViewCanvas()
{
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    auto* tracer = GST_TRACER(g_object_new(layout_tracer_get_type(), nullptr));
    gst_object_ref_sink(tracer);
    gst_object_unref(tracer); // Hooks retain the tracer until gst_deinit.
    // Hand-derived pixel expectations; never calculated by the layout under test.
    verifyCanvasCase(64, 64, 1280, 720, {0, 0, 0, 1280, 720}, {1280, 720, 280, 0, 999, 719});
    verifyCanvasCase(160, 90, 320, 180, {0, 0, 0, 320, 180}, {320, 180, 0, 0, 319, 179});
    verifyCanvasCase(160, 120, 320, 180, {0, 0, 0, 320, 180}, {320, 180, 40, 0, 279, 179});
    verifyCanvasCase(90, 160, 320, 180, {0, 0, 0, 320, 180}, {320, 180, 109, 0, 210, 179});
    verifyCanvasCase(210, 90, 320, 180, {0, 0, 0, 320, 180}, {320, 180, 0, 21, 319, 158});
    verifyCanvasCase(160, 90, 180, 320, {0, 0, 0, 180, 320}, {180, 320, 0, 109, 179, 210});
    verifyCanvasCase(1920, 1080, 1280, 720, {0, 0, 0, 1280, 720}, {1280, 720, 0, 0, 1279, 719});
    verifyCanvasCase(160, 90, 320, 180, {0, 0, 0, 160, 180}, {320, 180, 0, 45, 159, 134});
    verifyCanvasCase(90, 160, 320, 180, {1, 160, 0, 160, 180}, {320, 180, 189, 0, 290, 179});
#endif
}

void verifyAdaptiveCanvasReconfiguration()
{
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    auto* tracer = GST_TRACER(g_object_new(layout_tracer_get_type(), nullptr));
    gst_object_ref_sink(tracer);
    gst_object_unref(tracer);

    PresentationClockDomainWinGst clock;
    require(clock.Start(), "adaptive canvas clock must start");
    VideoPresentationPipeline video;
    VideoPipelineConfig config;
    config.outputMode = PresentationOutputMode::SyntheticTest;
    config.syntheticWidth = 1920;
    config.syntheticHeight = 1080;
    config.presentationWidth = 1280;
    config.presentationHeight = 720;
    config.ingressByteCapacity = 1920U * 1080U * 4U * 4U;
    {
        std::lock_guard<std::mutex> lock(layoutCaptureMutex);
        layoutSetupEnabled = true;
    }
    require(video.Start(clock, config), "adaptive canvas pipeline must start");
    {
        std::lock_guard<std::mutex> lock(layoutCaptureMutex);
        layoutSetupEnabled = false;
        require(layoutMixer != nullptr, "adaptive canvas fixture must observe its compositor");
        g_object_set(layoutMixer, "ignore-inactive-pads", FALSE, nullptr);
    }
    auto branch = video.PrepareSyntheticBranch(SessionKey{"adaptive-source", 1}, 1, 1).get();
    require(branch.accepted && branch.handle && video.Prime(*branch.handle).get(),
            "adaptive canvas source must prime");
    auto sample = videoSample(targetAt(clock.Snapshot(), 100'000'000ULL, 33'333'333ULL));
    sample.payload.resize(1920U * 1080U * 4U);
    for (int index = 0; index < 4; ++index) {
        sample.target = targetAt(clock.Snapshot(),
                                 100'000'000ULL + static_cast<std::uint64_t>(index) * 33'333'333ULL,
                                 33'333'333ULL);
        require(waitUntil([&]() {
            const auto status = video.Submit(*branch.handle, sample).status;
            return status == IngressSubmitStatus::Submitted;
        }), "adaptive canvas source must accept priming frames");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    require(waitUntil([&]() {
        const auto current = video.Branch(*branch.handle);
        return current && current->state == BranchLifecycleState::Ready;
    }), "adaptive canvas source must negotiate before resize");

    const auto resized = video.ReconfigureCanvas(1920, 1080).get();
    require(resized.rebuilt && resized.reattachments.size() == 1,
            "adaptive canvas resize must rebuild and reattach the source");
    const auto resizedHandle = resized.reattachments.front().newHandle;
    sample.target = targetAt(clock.Snapshot(), 300'000'000ULL, 33'333'333ULL);
    require(waitUntil([&]() {
        return video.Submit(resizedHandle, sample).status == IngressSubmitStatus::Submitted;
    }), "reattached source must accept its first resized frame");
    require(waitUntil([&]() {
        const auto current = video.Branch(resizedHandle);
        return current && current->state == BranchLifecycleState::Ready;
    }), "reattached source must negotiate after resize");
    require(video.ApplyLayout({{resizedHandle, 1, {0, 0, 0, 1920, 1080}}}).get().applied,
            "adaptive canvas resize must accept the new full-surface layout");
    {
        std::lock_guard<std::mutex> lock(layoutCaptureMutex);
        layoutFrame = {};
        layoutCaptureEnabled = true;
    }
    sample.target = targetAt(clock.Snapshot(), 400'000'000ULL, 33'333'333ULL);
    require(waitUntil([&]() {
        return video.Submit(resizedHandle, sample).status == IngressSubmitStatus::Submitted;
    }), "resized source must accept a frame");
    require(waitUntil([]() {
        layoutFrame = readLayoutFrame();
        return layoutFrame.width > 0;
    }), "adaptive canvas must expose a compositor frame");
    const auto observed = readLayoutFrame();
    require(observed.width == 1920 && observed.height == 1080,
            "adaptive canvas must preserve the negotiated source surface");
    {
        std::lock_guard<std::mutex> lock(layoutCaptureMutex);
        layoutCaptureEnabled = false;
        if (layoutMixer) {
            gst_object_unref(layoutMixer);
            layoutMixer = nullptr;
        }
    }
    video.Stop();
    clock.Stop();
#endif
}

void verifyCompactPreviewCanvas()
{
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    auto* tracer = GST_TRACER(g_object_new(layout_tracer_get_type(), nullptr));
    gst_object_ref_sink(tracer);
    gst_object_unref(tracer);
    nearcast::presentation::MeetingPresentationPolicy meeting;
    const SessionKey main{"compact-main",1},upper{"compact-upper",1},lower{"compact-lower",1};
    meeting.Reconcile({main,upper,lower},{main,upper,lower});
    require(meeting.Focus(main,true),"compact compositor fixture has a main source");
    const std::vector<nearcast::presentation::MeetingSlot> slots{
        {0,1,main,16.0/9},{1,1,upper,16.0/9},{2,1,lower,16.0/9}};
    auto compact=meeting.Geometry(slots,{1920,1080});require(bool(compact),"compact right stack exists");
    verifyCanvasCase(160,90,1920,1080,(*compact)[1],{1920,1080,1613,355,1919,527});
    verifyCanvasCase(160,90,1920,1080,(*compact)[2],{1920,1080,1613,552,1919,724});
    auto settings=meeting.Settings();settings.sidebar=nearcast::presentation::MeetingSidebar::Left;meeting.Configure(settings);
    compact=meeting.Geometry(slots,{1920,1080});require(bool(compact),"compact left stack exists");
    verifyCanvasCase(160,90,1920,1080,(*compact)[1],{1920,1080,0,355,306,527});
    verifyCanvasCase(160,90,1920,1080,(*compact)[2],{1920,1080,0,552,306,724});
#endif
}

void verifyAdaptiveRuntimeCanvasAspect()
{
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    HidConcurrentPresentationRuntime runtime;
    HidUnifiedPresentationOptions options;
    options.outputMode = PresentationOutputMode::SyntheticTest;
    options.enableAudio = false;
    options.presentationCapacity = 2;
    options.presentationSurfaceWidth = options.canvasBaseWidth = 320;
    options.presentationSurfaceHeight = options.canvasBaseHeight = 180;
    options.canvasMaxWidth = 800;
    options.canvasMaxHeight = 450;
    require(runtime.Start(options), "adaptive aspect fixture must start");
    const nearcast::presentation::ReceiverFence fence{1, 1, 1};
    const auto portrait = runtime.OpenReceiverSession({"webcast", "webcast", "canvas-portrait", 1, "portrait"}, fence);
    const auto landscape = runtime.OpenReceiverSession({"webcast", "webcast", "canvas-desktop", 1, "desktop"}, fence);
    require(portrait && landscape, "canvas fixture must keep two receiver sessions");
    nearcast::media::EncodedMediaDescriptor descriptor;
    descriptor.key = {portrait->id, 1, 1};
    descriptor.kind = nearcast::media::EncodedMediaKind::Video;
    descriptor.codec = "h264";
    descriptor.width = 180;
    descriptor.height = 400;
    require(runtime.OpenStream(*portrait, fence, descriptor), "portrait descriptor must grow the canvas");
    auto snapshot = runtime.Snapshot();
    require(snapshot.presentationSurfaceWidth == 712 && snapshot.presentationSurfaceHeight == 400,
            "portrait input must increase canvas resolution without changing its configured 16:9 aspect");
    descriptor.key = {landscape->id, 1, 1};
    descriptor.width = 640;
    descriptor.height = 360;
    require(runtime.OpenStream(*landscape, fence, descriptor), "desktop must open after portrait input");
    snapshot = runtime.Snapshot();
    require(snapshot.presentationSurfaceWidth == 712 && snapshot.presentationSurfaceHeight == 400,
            "a later desktop must keep the rounded landscape canvas without accumulating padding");
    descriptor.key.generation = 2;
    descriptor.width = 1000;
    descriptor.height = 100;
    require(runtime.OpenStream(*landscape, fence, descriptor), "bounded ultrawide descriptor must open");
    snapshot = runtime.Snapshot();
    require(snapshot.presentationSurfaceWidth == 800 && snapshot.presentationSurfaceHeight == 450,
            "adaptive growth must apply both configured limits with one common scale");
    descriptor.key = {portrait->id, 1, 2};
    descriptor.width = descriptor.height = 100;
    require(runtime.OpenStream(*portrait, fence, descriptor), "smaller replacement must reopen");
    snapshot = runtime.Snapshot();
    require(snapshot.presentationSurfaceWidth == 800 && snapshot.presentationSurfaceHeight == 450,
            "smaller input must not shrink or repeatedly grow the active canvas");
    runtime.Stop();
    options.canvasMode = PresentationCanvasMode::Fixed;
    require(runtime.Start(options), "fixed canvas fixture must start");
    const auto fixed = runtime.OpenReceiverSession({"webcast", "webcast", "canvas-fixed", 1, "fixed"}, fence);
    require(bool(fixed), "fixed canvas receiver must open");
    descriptor.key = {fixed->id, 1, 1};
    descriptor.width = 180;
    descriptor.height = 360;
    require(runtime.OpenStream(*fixed, fence, descriptor), "fixed canvas must accept portrait input");
    snapshot = runtime.Snapshot();
    require(snapshot.presentationSurfaceWidth == 320 && snapshot.presentationSurfaceHeight == 180,
            "fixed canvas dimensions must remain exact");
    runtime.Stop();

    HidUnifiedPresentationOptions fullHd;
    fullHd.outputMode = PresentationOutputMode::SyntheticTest;
    fullHd.enableAudio = false;
    require(runtime.Start(fullHd), "RX canvas must start with its default limits");
    snapshot = runtime.Snapshot();
    require(snapshot.presentationSurfaceWidth == 1920 && snapshot.presentationSurfaceHeight == 1080 &&
            snapshot.canvasMaxWidth == 1920 && snapshot.canvasMaxHeight == 1080,
            "RX compositor starts at Full HD before receiving any source");
    require(!runtime.SetCanvasDimension("maxWidth", 1921) && !runtime.SetCanvasDimension("maxHeight", 1081),
            "canvas setters reject sizes beyond the product ceiling");
    const auto largeSource = runtime.OpenReceiverSession({"webcast", "webcast", "canvas-4k", 1, "desktop"}, fence);
    require(bool(largeSource), "4K source session must open");
    descriptor.key = {largeSource->id, 1, 1};
    descriptor.width = 3840;
    descriptor.height = 2160;
    require(runtime.OpenStream(*largeSource, fence, descriptor), "4K input must stay admissible");
    snapshot = runtime.Snapshot();
    require(snapshot.presentationSurfaceWidth == 1920 && snapshot.presentationSurfaceHeight == 1080,
            "large inputs keep the output canvas at the Full HD limit");
    runtime.Stop();
#endif
}

void verifyFixedTwoViewLayout(bool adaptive = false)
{
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    {
        std::lock_guard<std::mutex> lock(layoutCaptureMutex);
        layoutSetupEnabled = layoutSourceCaptureEnabled = true;
        layoutCaptureEnabled = true;
    }
    HidConcurrentPresentationRuntime runtime;
    HidUnifiedPresentationOptions options;
    options.outputMode = PresentationOutputMode::SyntheticTest;
    options.layoutMode = adaptive ? nearcast::presentation::LayoutMode::AutoFitContent
                                 : nearcast::presentation::LayoutMode::FixedRatio;
    options.enableAudio = adaptive;
    options.presentationCapacity = 2;
    options.presentationSurfaceWidth = 1000;
    options.presentationSurfaceHeight = 600;
    require(runtime.Start(options), "mixed-aspect shared pipeline must start");
    const nearcast::presentation::ReceiverFence fence{1, 1, 1};
    const auto a = runtime.OpenReceiverSession({"hid", "axent", "aspect-a", 1, "aspect-a"}, fence);
    const auto b = runtime.OpenReceiverSession({"hid", "axent", "aspect-b", 1, "aspect-b"}, fence);
    require(a && b, "mixed-aspect fixture must have independent sessions");
    nearcast::media::EncodedMediaDescriptor da, db;
    da.key = {a->id, 1, 1};
    da.kind = nearcast::media::EncodedMediaKind::Video;
    da.codec = "h264";
    db = da;
    db.key.sessionId = b->id;
    require(runtime.OpenStream(*a, fence, da) && runtime.OpenStream(*b, fence, db),
            "mixed-aspect sessions must prepare independent branches");
    {
        std::lock_guard<std::mutex> lock(layoutCaptureMutex);
        layoutSetupEnabled = layoutSourceCaptureEnabled = false;
        require(layoutSources.size() == 2, "fixture must observe real production ingress sources");
        // A clocked output prevents a synthetic sink racing ahead during idle.
        auto* parent = GST_ELEMENT(gst_object_get_parent(GST_OBJECT(layoutMixer)));
        auto* iterator = gst_bin_iterate_sinks(GST_BIN(parent));
        GValue value = G_VALUE_INIT;
        if (gst_iterator_next(iterator, &value) == GST_ITERATOR_OK) {
            g_object_set(g_value_get_object(&value), "sync", TRUE, nullptr);
            g_value_unset(&value);
        }
        gst_iterator_free(iterator);
        gst_object_unref(parent);
    }
    auto setAspect = [&](std::size_t index, int numerator, int denominator) {
        // Keep the 64x64 raw payload fixed, use valid non-square-pixel CAPS to
        // exercise the real negotiated display ratio, not descriptor guesses.
        const auto text = std::string("video/x-raw,format=BGRA,width=64,height=64,framerate=30/1,pixel-aspect-ratio=") +
            std::to_string(numerator) + "/" + std::to_string(denominator);
        auto* caps = gst_caps_from_string(text.c_str());
        g_object_set(layoutSources[index], "caps", caps, nullptr);
        gst_caps_unref(caps);
    };
    setAspect(0, 16, 9);
    setAspect(1, 9, 16);
    nearcast::media::EncodedMediaDescriptor sound;
    if (adaptive) {
        // Real PCM branch, not an encoded mock or an audio-only counter on video.
        sound.key={a->id,2,1}; sound.kind=nearcast::media::EncodedMediaKind::Audio;
        sound.codec="pcm";sound.transportFormat="s16le";sound.sampleRate=48000;sound.channels=2;
        sound.timingBasis=nearcast::media::MediaTimingBasis::RecoveredLocalNtp;
        require(runtime.OpenStream(*a,fence,sound),"adaptive fixture must prepare real PCM audio");
    }
    std::uint32_t sequence = 0;
    bool feedA = true, feedB = true;
    const auto feed = [&] {
        ++sequence;
        if (adaptive && feedA) {
            nearcast::media::EncodedMediaChunk pcm;pcm.key=sound.key;pcm.seqId=sequence;
            pcm.recoveredTimestampValid=true;
            pcm.recoveredTimestampNs=1'000'000'000'000'000'000ULL+std::uint64_t(sequence)*33'333'333;
            pcm.data.resize(1600*2*2); // 1600 stereo S16 samples = 1/30 second at 48kHz.
            require(runtime.Submit(*a,fence,nearcast::media::EncodedMediaKind::Audio,pcm)==HidUnifiedRouteStatus::Routed,
                    "real PCM must continue routing during video layout animation");
        }
        for (const auto& source : {std::make_pair(*a, da), std::make_pair(*b, db)}) {
            if ((source.first == *a && !feedA) || (source.first == *b && !feedB)) continue;
            nearcast::media::EncodedMediaChunk frame;
            frame.key = source.second.key;
            frame.seqId = sequence;
            frame.sourceTimestampUs = frame.cursor = std::uint64_t(sequence) * 33'333;
            frame.sourceTimestampValid = true;
            frame.flags = nearcast::media::EncodedMediaChunkFlag::KeyFrame |
                          nearcast::media::EncodedMediaChunkFlag::Config;
            frame.data.resize(64 * 64 * 4);
            for (std::size_t i = 0; i < frame.data.size(); i += 4) {
                frame.data[i] = 0;
                frame.data[i + 1] = source.first == *b ? 255 : 0;
                frame.data[i + 2] = source.first == *a ? 255 : 0;
                frame.data[i + 3] = 255;
            }
            require(runtime.Submit(source.first, fence, nearcast::media::EncodedMediaKind::Video,
                                   frame) == HidUnifiedRouteStatus::Routed,
                    "both aspect sources must continue routing");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(34));
    };
    require(waitUntil([&] { feed(); return runtime.Snapshot().presentedSessions.size() == 2; }),
            "both mixed-aspect video branches must become presented");
    require(waitUntil([&] {
        feed();
        const auto sourceA = runtime.SessionSnapshot(*a);
        const auto sourceB = runtime.SessionSnapshot(*b);
        return sourceA && sourceB && sourceA->videoBranch && sourceB->videoBranch &&
            std::abs(sourceA->videoBranch->decodedVideoDisplayAspectRatio - 16.0 / 9) < 0.001 &&
            std::abs(sourceB->videoBranch->decodedVideoDisplayAspectRatio - 9.0 / 16) < 0.001;
    }), "source-side aspect diagnostics must expose both orientations before any converter/padding");
    const std::vector<nearcast::presentation::SlotGeometry> equalHalves{
        {0, 0, 0, 500, 600}, {1, 500, 0, 500, 600}};
    const auto feedStableCategory = [&] {
        const auto start = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(1200)) feed();
    };
    if (adaptive) {
        require(waitUntil([&] {
            feed();runtime.SetAudioFocus(*a);const auto s=runtime.Snapshot();
            return s.slotGeometry.size()==2 && std::abs(s.slotGeometry[0].width-662.5)<0.01 &&
                s.audibleSessions==std::vector<SessionKey>{*a};
        }),"Auto Fit Content must use decoded PAR and preserve active audio instead of fixed equal halves");
        require(waitUntil([&] {
            feed();const auto pixels=readLayoutFrame();
            return pixels.width==1000 && pixels.height==600 && std::abs(pixels.left)<=2 &&
                std::abs(pixels.right-662)<=2 && std::abs(pixels.top-114)<=3 &&
                std::abs(pixels.bottom-485)<=3;
        }),"adaptive geometry must reach actual compositor pixels, contain and center landscape content");
        const auto beforeAutoFocus=runtime.Snapshot();
        const auto autoSlot=std::find_if(beforeAutoFocus.slots.begin(),beforeAutoFocus.slots.end(),[&](const auto& slot){return slot.occupant==*a;});
        require(autoSlot!=beforeAutoFocus.slots.end(),"adaptive focus has exact admission");
        const nearcast::presentation::PresentationControlTarget autoTarget{*a,autoSlot->slotId,autoSlot->bindingGeneration,beforeAutoFocus.lifecycleGeneration};
        require(runtime.ApplyPresentationControlDetailed(autoTarget,nearcast::presentation::PresentationControlAction::SetPrimary,false,beforeAutoFocus.meetingRevision).status==PresentationMutationStatus::Applied,"Auto Fit enters sidebar through same owner");
        require(runtime.ApplyPresentationControlDetailed(autoTarget,nearcast::presentation::PresentationControlAction::SetFocusView,false,runtime.Snapshot().meetingRevision).status==PresentationMutationStatus::Applied,"Auto Fit enters Focus without changing base mode");
        require(waitUntil([&]{feed();const auto pixels=readLayoutFrame();return pixels.width==1000&&pixels.height==600&&std::abs(pixels.left)<=3&&std::abs(pixels.right-999)<=3&&std::abs(pixels.top-19)<=3&&std::abs(pixels.bottom-580)<=3;}),"actual adaptive Focus primary fills canvas width without crop or stretch");
        require(runtime.ApplyPresentationControlDetailed(autoTarget,nearcast::presentation::PresentationControlAction::EndPrimary,false,runtime.Snapshot().meetingRevision).status==PresentationMutationStatus::Applied,"Auto Fit focus can return to Split explicitly");
        require(waitUntil([&]{feed();const auto state=runtime.Snapshot();return !state.layoutSettling&&state.slotGeometry==beforeAutoFocus.slotGeometry;}),"Split restores Auto Fit computed proportions rather than forced 50/50");
        require(runtime.Snapshot().layoutMode==beforeAutoFocus.layoutMode&&runtime.Snapshot().slots==beforeAutoFocus.slots&&runtime.Snapshot().videoPipeline.pipelineEpoch==beforeAutoFocus.videoPipeline.pipelineEpoch&&runtime.Snapshot().videoPipeline.baseTimeNs==beforeAutoFocus.videoPipeline.baseTimeNs,"adaptive view roundtrip preserves base layout, slots and clocks");
        const auto beforeMode=runtime.Snapshot();
        require(runtime.SetAudioControlMode(nearcast::presentation::AudioControlMode::Manual)&&runtime.Snapshot().audibleSessions.empty()&&
            runtime.SetAudioMixMode(nearcast::presentation::AudioMixMode::Mix)&&runtime.SetAudioEnabled(*a,true),"live audio controls apply alongside adaptive video");
        require(runtime.Snapshot().videoPipeline.pipelineEpoch==beforeMode.videoPipeline.pipelineEpoch&&
            runtime.Snapshot().videoPipeline.baseTimeNs==beforeMode.videoPipeline.baseTimeNs&&runtime.Snapshot().slots==beforeMode.slots,"audio-only policy mutation must not disturb video geometry/clock/slots");
        require(runtime.SetLayoutMode(nearcast::presentation::LayoutMode::FixedRatio) && waitUntil([&] {
            feed();const auto s=runtime.Snapshot();
            return s.layoutMode==nearcast::presentation::LayoutMode::FixedRatio && s.slotGeometry==equalHalves;
        }),"live mode selection must restore Fixed Ratio without restarting the receiver");
        require(!runtime.SetLayoutMode(static_cast<nearcast::presentation::LayoutMode>(99)),
                "unknown live layout category must be rejected without changing current mode");
        require(runtime.SetLayoutMode(nearcast::presentation::LayoutMode::AutoFitContent) && waitUntil([&] {
            feed();const auto s=runtime.Snapshot();
            return s.layoutMode==nearcast::presentation::LayoutMode::AutoFitContent &&
                !s.layoutSettling && s.slotGeometry.size()==2 && std::abs(s.slotGeometry[0].width-662.5)<0.01;
        }),"live selector must resume content fitting and settle its animation");
        require(runtime.Snapshot().audioFocus==beforeMode.audioFocus &&
                runtime.Snapshot().slots==beforeMode.slots &&
                runtime.Snapshot().videoPipeline.pipelineEpoch==beforeMode.videoPipeline.pipelineEpoch,
                "mode selection may not reset graph ownership, slots or audio focus");
        const auto identity=runtime.Snapshot();
        const auto beforeA=runtime.SessionSnapshot(*a);const auto beforeB=runtime.SessionSnapshot(*b);
        setAspect(1,3,4);
        bool intermediate=false;
        require(waitUntil([&] {
            feed();const auto s=runtime.Snapshot();
            if(s.slotGeometry.size()!=2) return false;
            const auto w=s.slotGeometry[0].width;
            intermediate=intermediate || (w>551 && w<661);
            return std::abs(w-550)<0.01;
        }),"stable wider portrait must converge to its actual full-height width");
        require(intermediate,"real control lane must publish intermediate animation frames, not one jump");
        require(waitUntil([&] {
            feed();const auto pixels=readLayoutFrame();
            return std::abs(pixels.left)<=2 && std::abs(pixels.right-549)<=2 &&
                std::abs(pixels.top-145)<=3 && std::abs(pixels.bottom-454)<=3;
        }),"animated resizing must update real pixels without cropping or stretching the unchanged peer");
        const auto after=runtime.Snapshot();
        const auto afterA=runtime.SessionSnapshot(*a);const auto afterB=runtime.SessionSnapshot(*b);
        require(after.slots==identity.slots && after.audioFocus==identity.audioFocus &&
                after.audibleSessions==identity.audibleSessions &&
                after.videoPipeline.pipelineEpoch==identity.videoPipeline.pipelineEpoch &&
                after.videoPipeline.baseTimeNs==identity.videoPipeline.baseTimeNs &&
                after.audioPipeline.pipelineEpoch==identity.audioPipeline.pipelineEpoch &&
                after.audioPipeline.baseTimeNs==identity.audioPipeline.baseTimeNs &&
                afterA->videoBranchHandle==beforeA->videoBranchHandle &&
                afterB->videoBranchHandle==beforeB->videoBranchHandle &&
                afterA->audioBranchHandle==beforeA->audioBranchHandle,
                "layout animation must preserve slots, branch handles, both graph timelines and audio focus");
        require(runtime.CloseStream(*a,fence,nearcast::media::EncodedMediaKind::Video,da.key),
                "adaptive fixture A may leave without disconnecting B");feedA=false;
        bool expandedIntermediate=false;
        require(waitUntil([&] {
            feed();const auto s=runtime.Snapshot();
            if(s.slotGeometry.size()!=1) return false;
            expandedIntermediate=expandedIntermediate || (s.slotGeometry[0].x>1 && s.slotGeometry[0].x<549);
            return s.slotGeometry==std::vector<nearcast::presentation::SlotGeometry>{{1,0,0,1000,600}};
        }),"remaining portrait must expand to full canvas on its existing slot");
        require(expandedIntermediate,"two-to-one expansion must also be smooth");
        require(runtime.Snapshot().videoPipeline.pipelineEpoch==identity.videoPipeline.pipelineEpoch,
                "survivor expansion may not rebuild shared video");
        runtime.Stop();
        require(!runtime.SetLayoutMode(nearcast::presentation::LayoutMode::FixedRatio),
                "a stopped runtime may not accept stale layout control");
        clearLayoutCapture();
        std::cout<<"Auto Fit Content real geometry, pixels, live selection, survivor animation and audio isolation passed\n";
        return;
    }
    feedStableCategory(); // Exceeds the retired orientation debounce, not just its initial fallback.
    require(runtime.Snapshot().slotGeometry == equalHalves,
            "stable landscape plus portrait must retain fixed equal halves");
    require(waitUntil([&] {
        feed();
        const auto pixels = readLayoutFrame();
        return pixels.width == 1000 && pixels.height == 600 &&
            std::abs(pixels.left) <= 2 && std::abs(pixels.right - 499) <= 2 &&
            std::abs(pixels.top - 159) <= 2 && std::abs(pixels.bottom - 440) <= 2;
    }), "actual landscape pixels must remain centered/uncropped inside their fixed half");
    const auto beforeMeeting=runtime.Snapshot();
    const auto focusTarget=[&](const SessionKey& key){const auto s=runtime.Snapshot();
        const auto slot=std::find_if(s.slots.begin(),s.slots.end(),[&](const auto& x){return x.occupant==key;});
        require(slot!=s.slots.end(),"meeting pixel fixture has exact slot");
        return nearcast::presentation::PresentationControlTarget{key,slot->slotId,slot->bindingGeneration,s.lifecycleGeneration};};
    require(runtime.ApplyPresentationControlDetailed(focusTarget(*a),nearcast::presentation::PresentationControlAction::SetPrimary,false,beforeMeeting.meetingRevision).status==PresentationMutationStatus::Applied,"meeting primary A applies on actual video graph");
    require(waitUntil([&]{feed();const auto s=runtime.Snapshot();
        const auto preview=std::find_if(s.slotGeometry.begin(),s.slotGeometry.end(),[&](const auto& item){return item.slotId==focusTarget(*b).slotId;});
        return preview!=s.slotGeometry.end()&&std::abs(preview->height-284.4444444444444)<0.01&&std::abs(preview->y-157.7777777777778)<0.01;
    }),"shared runtime packs the portrait preview using the real decoded ratio");
    require(waitUntil([&]{feed();const auto pixels=readLayoutFrame();return pixels.width==1000&&pixels.height==600&&std::abs(pixels.left)<=3&&std::abs(pixels.right-839)<=3&&std::abs(pixels.top-64)<=3&&std::abs(pixels.bottom-535)<=3;}),"real compositor red A pixels fit 84 percent main region");
    require(runtime.ApplyPresentationControlDetailed(focusTarget(*b),nearcast::presentation::PresentationControlAction::SetPrimary,false,runtime.Snapshot().meetingRevision).status==PresentationMutationStatus::Applied,"meeting primary B swaps without reconnect");
    require(waitUntil([&]{feed();const auto pixels=readLayoutFrame();return std::abs(pixels.left-840)<=3&&std::abs(pixels.right-999)<=3&&std::abs(pixels.top-255)<=3&&std::abs(pixels.bottom-344)<=3;}),"real compositor red A moves to 16 percent preview without crop");
    auto meetingPolicy=runtime.Snapshot().meeting;meetingPolicy.sidebar=nearcast::presentation::MeetingSidebar::Left;
    require(runtime.SetMeetingSettings(meetingPolicy),"meeting rail mirrors live");
    require(waitUntil([&]{feed();const auto pixels=readLayoutFrame();return std::abs(pixels.left)<=3&&std::abs(pixels.right-159)<=3&&std::abs(pixels.top-255)<=3&&std::abs(pixels.bottom-344)<=3;}),"real compositor preview follows left rail");
    const auto beforeFocusView=runtime.Snapshot();
    require(runtime.ApplyPresentationControlDetailed(focusTarget(*b),nearcast::presentation::PresentationControlAction::SetFocusView,false,beforeFocusView.meetingRevision).status==PresentationMutationStatus::Applied,"focus view applies through exact runtime owner");
    require(waitUntil([&]{feed();const auto pixels=readLayoutFrame();return pixels.width==1000&&pixels.height==600&&pixels.right<0;}),"actual compositor hides red preview pixels in focus");
    const auto focusedView=runtime.Snapshot();
    require(focusedView.meetingView==nearcast::presentation::MeetingView::Focus&&focusedView.slots==beforeFocusView.slots&&focusedView.presentedSessions==beforeFocusView.presentedSessions&&focusedView.layoutMode==beforeFocusView.layoutMode&&focusedView.audibleSessions==beforeFocusView.audibleSessions&&focusedView.audioGains==beforeFocusView.audioGains&&focusedView.videoPipeline.pipelineEpoch==beforeFocusView.videoPipeline.pipelineEpoch&&focusedView.videoPipeline.baseTimeNs==beforeFocusView.videoPipeline.baseTimeNs,"focus preserves admissions, layout strategy, audio and graph clock");
    require(runtime.ApplyPresentationControlDetailed(focusTarget(*b),nearcast::presentation::PresentationControlAction::SetPrimary,false,focusedView.meetingRevision).status==PresentationMutationStatus::Applied,"focus restores existing sidebar");
    require(waitUntil([&]{feed();const auto pixels=readLayoutFrame();return std::abs(pixels.left)<=3&&std::abs(pixels.right-159)<=3;}),"actual compositor restores live red preview without reconnect");
    require(runtime.ApplyPresentationControlDetailed(focusTarget(*b),nearcast::presentation::PresentationControlAction::SetFocusView,false,runtime.Snapshot().meetingRevision).status==PresentationMutationStatus::Applied,"enter Focus before live preference disable");
    auto focusPreference=runtime.Snapshot().meeting;focusPreference.focusOnDoubleClick=false;
    require(runtime.SetMeetingSettings(focusPreference)&&runtime.Snapshot().meetingView==nearcast::presentation::MeetingView::Sidebar,"live preference disable restores Sidebar through the real owner");
    require(waitUntil([&]{feed();const auto pixels=readLayoutFrame();return std::abs(pixels.left)<=3&&std::abs(pixels.right-159)<=3;}),"disabling Focus preference restores actual preview pixels");
    require(runtime.Snapshot().slots==focusedView.slots&&runtime.Snapshot().audioGains==focusedView.audioGains&&runtime.Snapshot().videoPipeline.pipelineEpoch==focusedView.videoPipeline.pipelineEpoch,"preference disable preserves media bindings, audio and graph epoch");
    require(runtime.ApplyPresentationControlDetailed(focusTarget(*b),nearcast::presentation::PresentationControlAction::EndPrimary,false,runtime.Snapshot().meetingRevision).status==PresentationMutationStatus::Applied,"meeting returns to unchanged fixed split");
    require(runtime.Snapshot().slotGeometry==equalHalves&&runtime.Snapshot().slots==beforeMeeting.slots&&runtime.Snapshot().videoPipeline.pipelineEpoch==beforeMeeting.videoPipeline.pipelineEpoch&&runtime.Snapshot().videoPipeline.baseTimeNs==beforeMeeting.videoPipeline.baseTimeNs,"meeting geometry changes preserve actual graph clocks and bindings");
    const auto identity = runtime.Snapshot();
    setAspect(1, 3, 4);
    require(waitUntil([&] {
        feed();
        const auto branch = runtime.SessionSnapshot(*b);
        return branch && branch->videoBranch &&
            std::abs(branch->videoBranch->videoDisplayAspectRatio - 0.75) < 0.001;
    }), "changed portrait CAPS must be observed on the real decoded branch");
    require(runtime.Snapshot().slotGeometry == identity.slotGeometry,
            "changing portrait photo proportions must not resize the landscape peer");
    feedStableCategory();
    require(runtime.Snapshot().slotGeometry == equalHalves,
            "stable portrait photo changes must not repartition either half");
    setAspect(1, 4, 3);
    const auto rotationStart = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - rotationStart < std::chrono::milliseconds(300)) feed();
    require(runtime.Snapshot().slotGeometry == identity.slotGeometry,
            "a landscape CAPS change must not immediately resize the peer");
    feedStableCategory();
    require(runtime.Snapshot().slotGeometry == equalHalves,
            "two landscape streams must retain fixed equal halves");
    setAspect(0, 9, 16);
    require(waitUntil([&] {
        feed();
        const auto branch = runtime.SessionSnapshot(*a);
        return branch && branch->videoBranch &&
            std::abs(branch->videoBranch->videoDisplayAspectRatio - 9.0 / 16) < 0.001;
    }), "the reversed landscape/portrait combination must be genuinely negotiated");
    feedStableCategory();
    require(runtime.Snapshot().slotGeometry == equalHalves,
            "portrait left plus landscape right must also retain fixed equal halves");
    // This PAR-only mutation proves region stability, not dynamic scaler correctness.
    // Independent square-pixel portrait fixtures above verify contained pixel bounds.
    require(runtime.Snapshot().videoPipeline.pipelineEpoch == identity.videoPipeline.pipelineEpoch &&
                runtime.Snapshot().videoPipeline.baseTimeNs == identity.videoPipeline.baseTimeNs &&
                runtime.Snapshot().slots == identity.slots,
            "aspect-only relayout must preserve slots, shared graph and timeline");
    require(runtime.CloseStream(*a, fence, nearcast::media::EncodedMediaKind::Video, da.key),
            "A must close without closing its receiver");
    feedA = false;
    require(waitUntil([&] {
        feed();
        const auto s = runtime.Snapshot();
        return s.presentedSessions == std::vector<SessionKey>{*b} &&
            s.slotGeometry == std::vector<nearcast::presentation::SlotGeometry>{{1, 0, 0, 1000, 600}};
    }), "two-to-one must expand B to the whole canvas, regardless of its slot index");
    require(runtime.CloseStream(*b, fence, nearcast::media::EncodedMediaKind::Video, db.key),
            "B must close without closing its receiver");
    feedB = false;
    require(waitUntil([&] {
        const auto s = runtime.Snapshot();
        return s.presentedSessions.empty() && s.slotGeometry.empty() &&
            std::none_of(s.slots.begin(), s.slots.end(), [](const auto& slot) { return slot.occupant.has_value(); });
    }), "two-to-zero must release both presentation slots");
    ++db.key.generation;
    require(runtime.OpenStream(*b, fence, db), "B may reopen on its retained receiver");
    feedB = true;
    require(waitUntil([&] {
        feed();
        const auto s = runtime.Snapshot();
        return s.presentedSessions == std::vector<SessionKey>{*b} && s.slots[0].occupant == b &&
            !s.slots[1].occupant &&
            s.slotGeometry == std::vector<nearcast::presentation::SlotGeometry>{{0, 0, 0, 1000, 600}};
    }), "B must reuse the first free slot after zero-to-one, never its historical right slot");
    require(runtime.Snapshot().videoPipeline.pipelineEpoch == identity.videoPipeline.pipelineEpoch &&
                runtime.Snapshot().videoPipeline.baseTimeNs == identity.videoPipeline.baseTimeNs,
            "off/on relayout must not rebuild the shared pipeline or clock");
    runtime.Stop();
    {
        std::lock_guard<std::mutex> lock(layoutCaptureMutex);
        layoutCaptureEnabled = false;
        for (auto* source : layoutSources) gst_object_unref(source);
        layoutSources.clear();
        gst_object_unref(layoutMixer);
        layoutMixer = nullptr;
        if (layoutBuffer) gst_buffer_unref(layoutBuffer);
        if (layoutCaps) gst_caps_unref(layoutCaps);
        layoutBuffer = nullptr;
        layoutCaps = nullptr;
    }
#endif
}

void verifyExecutionFoundation()
{
    const auto capabilities = ProbeUnifiedPresentationCapabilities();
    verifyCapabilities(capabilities);

    PresentationClockDomainWinGst clock;
    require(clock.Start(), "the shared presentation GstSystemClock must start");
    const auto clockSnapshot = clock.Snapshot();
    require(clockSnapshot.availability == FoundationAvailability::Available &&
                clockSnapshot.presentationClockEpoch != 0 && !clockSnapshot.clockIdentity.empty() &&
                clockSnapshot.nowClockTimeNs != 0,
            "clock identity, epoch, and current absolute time must be observable");

    VideoPresentationPipeline video;
    VideoPipelineConfig videoConfig;
    videoConfig.outputMode = PresentationOutputMode::SyntheticTest;
    videoConfig.syntheticWidth = 64;
    videoConfig.syntheticHeight = 64;
    videoConfig.ingressBufferCapacity = 4;
    videoConfig.ingressByteCapacity = 8U * 1024U * 1024U;
    require(video.Start(clock, videoConfig), "the synthetic video product pipeline must start");

    std::this_thread::sleep_for(std::chrono::milliseconds(10));

    AudioPresentationPipeline audio;
    AudioPipelineConfig audioConfig;
    audioConfig.outputMode = PresentationOutputMode::SyntheticTest;
    audioConfig.ingressBufferCapacity = 16;
    audioConfig.ingressByteCapacity = 2U * 1024U * 1024U;
    require(audio.Start(clock, audioConfig), "the synthetic audio product pipeline must start");

    const SessionKey sessionA{"session-a", 1};
    const SessionKey sessionB{"session-b", 1};
    auto videoA = video.PrepareSyntheticBranch(sessionA, 1, 5).get();
    auto audioA = audio.PrepareSyntheticBranch(sessionA, 1, 5).get();
    require(videoA.accepted && videoA.handle && audioA.accepted && audioA.handle,
            "one video and audio branch must build inside their shared product "
            "pipelines");
    require(video.Branch(*videoA.handle)->state == BranchLifecycleState::AttachedBlocked &&
                audio.Branch(*audioA.handle)->state == BranchLifecycleState::AttachedBlocked,
            "new branches must attach blocked before priming");

    require(video.Prime(*videoA.handle).get() && audio.Prime(*audioA.handle).get(),
            "both branches must enter Priming on their owning graph-control threads");
    const auto commonTarget = targetAt(clock.Snapshot(), 250'000'000ULL, 33'333'333ULL);
    auto videoFirst = videoSample(commonTarget);
    auto audioFirst = audioSample(commonTarget);
    require(video.Submit(*videoA.handle, std::move(videoFirst)).status ==
                    IngressSubmitStatus::Submitted &&
                audio.Submit(*audioA.handle, std::move(audioFirst)).status ==
                    IngressSubmitStatus::Submitted,
            "receiver-style ingress must enqueue current fenced media without "
            "structural mutation");
    require(waitUntil([&]() {
                const auto state = video.Branch(*videoA.handle);
                return state && state->state == BranchLifecycleState::Ready;
            }) &&
                waitUntil([&]() {
                    const auto state = audio.Branch(*audioA.handle);
                    return state && state->state == BranchLifecycleState::Ready;
                }),
            "a real buffer reaching each blocked branch boundary must publish Ready");

    const auto videoReady = *video.Branch(*videoA.handle);
    const auto audioReady = *audio.Branch(*audioA.handle);
    const auto videoPipeline = video.Snapshot();
    const auto audioPipeline = audio.Snapshot();
    require(videoPipeline.clockIdentity == clockSnapshot.clockIdentity &&
                audioPipeline.clockIdentity == clockSnapshot.clockIdentity &&
                videoPipeline.presentationClockEpoch == clockSnapshot.presentationClockEpoch &&
                audioPipeline.presentationClockEpoch == clockSnapshot.presentationClockEpoch,
            "video and audio product pipelines must bind the same presentation "
            "clock identity");
    require(videoPipeline.pipelineId != audioPipeline.pipelineId && videoPipeline.baseTimeNs != 0 &&
                audioPipeline.baseTimeNs != 0 &&
                videoPipeline.baseTimeNs != audioPipeline.baseTimeNs,
            "video and audio must remain separate GstPipelines with independent "
            "base-times");
    require(videoReady.lastPipelinePtsNs + videoPipeline.baseTimeNs ==
                    commonTarget.targetClockTimeNs &&
                audioReady.lastPipelinePtsNs + audioPipeline.baseTimeNs ==
                    commonTarget.targetClockTimeNs,
            "each pipeline-local PTS plus its own base-time must reconstruct the "
            "common absolute target");

    require(video.Activate(*videoA.handle).get() && audio.Activate(*audioA.handle).get(),
            "Ready branches must activate through serialized graph control");
    require(waitUntil([&]() {
                return video.Branch(*videoA.handle)->state == BranchLifecycleState::Active &&
                       audio.Branch(*audioA.handle)->state == BranchLifecycleState::Active;
            }),
            "activated branch state must be observable");

    auto nextVideoTarget = targetAt(clock.Snapshot(), 260'000'000ULL, 33'333'333ULL);
    auto nextAudioTarget = targetAt(clock.Snapshot(), 260'000'000ULL, 10'000'000ULL);
    require(video.Submit(*videoA.handle, videoSample(nextVideoTarget)).status ==
                    IngressSubmitStatus::Submitted &&
                audio.Submit(*audioA.handle, audioSample(nextAudioTarget)).status ==
                    IngressSubmitStatus::Submitted,
            "active branches must continue accepting bounded ingress");
    require(waitUntil([&]() {
                return video.Snapshot().outputProgress > 0 && audio.Snapshot().outputProgress > 0;
            }),
            "both synthetic shared outputs must make real GStreamer progress");

    const auto videoProgressBeforeInactive = video.Snapshot().outputProgress;
    const auto audioProgressBeforeInactive = audio.Snapshot().outputProgress;
    auto videoB = video.PrepareSyntheticBranch(sessionB, 1, 6).get();
    auto audioB = audio.PrepareSyntheticBranch(sessionB, 1, 6).get();
    require(videoB.accepted && videoB.handle && audioB.accepted && audioB.handle,
            "a second branch may be prepared to prove inactive-pad isolation "
            "without product-capacity promotion");
    for (std::uint64_t index = 0; index < 4; ++index) {
        const auto offset = 300'000'000ULL + index * 35'000'000ULL;
        require(video.Submit(*videoA.handle,
                             videoSample(targetAt(clock.Snapshot(), offset, 33'333'333ULL)))
                        .status == IngressSubmitStatus::Submitted,
                "active video ingress must remain available beside an unready "
                "requested pad");
        require(audio.Submit(*audioA.handle,
                             audioSample(targetAt(clock.Snapshot(), offset, 10'000'000ULL)))
                        .status == IngressSubmitStatus::Submitted,
                "active audio ingress must remain available beside an unready "
                "requested pad");
    }
    require(waitUntil([&]() {
                return video.Snapshot().outputProgress > videoProgressBeforeInactive &&
                       audio.Snapshot().outputProgress > audioProgressBeforeInactive;
            }),
            "inactive compositor/mixer inputs must not stall already-active "
            "branches");

    require(video.Prime(*videoB.handle).get() && audio.Prime(*audioB.handle).get(),
            "backpressure fixtures must enter Priming while remaining "
            "output-blocked");
    bool videoWouldBlock = false;
    bool audioWouldBlock = false;
    const auto boundedStart = std::chrono::steady_clock::now();
    for (std::uint64_t index = 0; index < 256; ++index) {
        const auto offset = 500'000'000ULL + index * 35'000'000ULL;
        videoWouldBlock =
            videoWouldBlock ||
            video.Submit(*videoB.handle,
                         videoSample(targetAt(clock.Snapshot(), offset, 33'333'333ULL)))
                    .status == IngressSubmitStatus::WouldBlock;
        audioWouldBlock =
            audioWouldBlock ||
            audio.Submit(*audioB.handle,
                         audioSample(targetAt(clock.Snapshot(), offset, 10'000'000ULL)))
                    .status == IngressSubmitStatus::WouldBlock;
        if (videoWouldBlock && audioWouldBlock) {
            break;
        }
    }
    const auto boundedElapsed = std::chrono::steady_clock::now() - boundedStart;
    require(videoWouldBlock && audioWouldBlock && boundedElapsed < std::chrono::seconds(1),
            "full branch ingress must return WouldBlock promptly for both media "
            "domains");

    const auto concurrentVideoProgress = video.Snapshot().outputProgress;
    const auto concurrentAudioProgress = audio.Snapshot().outputProgress;
    auto videoFuture = std::async(std::launch::async, [&]() {
        return video.Submit(*videoA.handle,
                            videoSample(targetAt(clock.Snapshot(), 900'000'000ULL, 33'333'333ULL)));
    });
    auto audioFuture = std::async(std::launch::async, [&]() {
        return audio.Submit(*audioA.handle,
                            audioSample(targetAt(clock.Snapshot(), 900'000'000ULL, 10'000'000ULL)));
    });
    require(videoFuture.get().status == IngressSubmitStatus::Submitted &&
                audioFuture.get().status == IngressSubmitStatus::Submitted && waitUntil([&]() {
                    return video.Snapshot().outputProgress > concurrentVideoProgress &&
                           audio.Snapshot().outputProgress > concurrentAudioProgress;
                }),
            "a full Session B branch must not block concurrent Session A video or "
            "audio progress");

    const auto blockedVideoB = video.Branch(*videoB.handle);
    const auto blockedAudioB = audio.Branch(*audioB.handle);
    require(blockedVideoB && blockedAudioB &&
                blockedVideoB->wouldBlockCount > 0 &&
                blockedAudioB->wouldBlockCount > 0,
            "per-branch snapshots must expose bounded backpressure observations");
    const std::vector<VideoBranchLayout> twoBranchLayout{
        {*videoA.handle, 7, nearcast::presentation::SlotGeometry{0, 0, 0, 640, 720}},
        {*videoB.handle, 8, nearcast::presentation::SlotGeometry{1, 640, 0, 640, 720}},
    };
    const auto graphControlStart = std::chrono::steady_clock::now();
    const auto appliedLayout = video.ApplyLayout(twoBranchLayout).get();
    require(appliedLayout.applied && appliedLayout.handles.size() == 2 &&
                audio.ApplyParticipation({
                    AudioBranchParticipation{*audioA.handle, true},
                    AudioBranchParticipation{*audioB.handle, false}}).get() &&
                std::chrono::steady_clock::now() - graphControlStart <
                    std::chrono::seconds(1),
            "deep media ingress must not starve serialized layout/audio graph control");
    videoA.handle = appliedLayout.handles[0];
    videoB.handle = appliedLayout.handles[1];
    require(waitUntil([&]() {
                return video.Submit(
                    *videoB.handle,
                    videoSample(targetAt(clock.Snapshot(), 950'000'000ULL, 33'333'333ULL)))
                    .status == IngressSubmitStatus::Submitted;
            }),
            "a newly active branch must receive bounded service after its full queue is skipped");
    require(waitUntil([&]() {
                const auto branchA = video.Branch(*videoA.handle);
                const auto branchB = video.Branch(*videoB.handle);
                return branchA && branchB && branchA->visible && branchB->visible &&
                    branchB->serviceCount > blockedVideoB->serviceCount;
            }) && audio.Branch(*audioA.handle)->audible &&
                !audio.Branch(*audioB.handle)->audible,
            "round-robin service must advance the newly active B branch while SingleFocus keeps B muted");

    const auto videoEpochBeforeBranchRecovery = video.Snapshot().pipelineEpoch;
    const auto audioHandleBeforeBranchRecovery = *audioB.handle;
    const auto oldVideoB = *videoB.handle;
    const auto rebuiltVideoB = video.RebuildBranch(oldVideoB).get();
    require(rebuiltVideoB.accepted && rebuiltVideoB.handle &&
                rebuiltVideoB.handle->branchGeneration == oldVideoB.branchGeneration + 1 &&
                rebuiltVideoB.handle->pipelineEpoch == videoEpochBeforeBranchRecovery &&
                !video.Branch(oldVideoB).has_value() &&
                audio.Branch(audioHandleBeforeBranchRecovery).has_value(),
            "branch recovery must advance only the affected branch generation");
    videoB.handle = rebuiltVideoB.handle;
    require(video.Submit(*videoB.handle,
                         videoSample(targetAt(clock.Snapshot(), 975'000'000ULL,
                                              33'333'333ULL))).status ==
                    IngressSubmitStatus::Submitted &&
                waitUntil([&]() {
                    const auto branch = video.Branch(*videoB.handle);
                    return branch && branch->state == BranchLifecycleState::Ready;
                }),
            "a rebuilt video branch must reacquire a safe media boundary before readiness");
    const auto relayout = video.ApplyLayout({
        {*videoA.handle, 7, nearcast::presentation::SlotGeometry{0, 0, 0, 640, 720}},
        {*videoB.handle, 8, nearcast::presentation::SlotGeometry{1, 640, 0, 640, 720}},
    }).get();
    require(relayout.applied && relayout.handles.size() == 2,
            "recovered branch must reactivate in its committed slot");
    videoA.handle = relayout.handles[0];
    videoB.handle = relayout.handles[1];

    const auto audioBeforeVideoRecovery = audio.Snapshot();
    const auto sharedVideoRecovery = video.Rebuild().get();
    require(sharedVideoRecovery.rebuilt &&
                sharedVideoRecovery.newPipelineEpoch ==
                    sharedVideoRecovery.oldPipelineEpoch + 1 &&
                sharedVideoRecovery.newBaseTimeNs != 0 &&
                sharedVideoRecovery.reattachments.size() == 2 &&
                audio.Snapshot().pipelineEpoch == audioBeforeVideoRecovery.pipelineEpoch,
            "shared-video recovery must rebind only the video graph and both current branches");
    for (const auto& reattachment : sharedVideoRecovery.reattachments) {
        if (reattachment.oldHandle == *videoA.handle) videoA.handle = reattachment.newHandle;
        if (reattachment.oldHandle == *videoB.handle) videoB.handle = reattachment.newHandle;
    }
    require(video.Branch(*videoA.handle)->geometry ==
                std::optional<nearcast::presentation::SlotGeometry>{
                    nearcast::presentation::SlotGeometry{0, 0, 0, 640, 720}} &&
                video.Branch(*videoB.handle)->geometry ==
                    std::optional<nearcast::presentation::SlotGeometry>{
                        nearcast::presentation::SlotGeometry{1, 640, 0, 640, 720}},
            "shared-video recovery must preserve committed slot geometry");

    const auto videoBeforeAudioRecovery = video.Snapshot();
    const auto oldAudioA = *audioA.handle;
    const auto oldAudioB = *audioB.handle;
    const auto sharedAudioRecovery = audio.Rebuild().get();
    require(sharedAudioRecovery.rebuilt &&
                sharedAudioRecovery.newPipelineEpoch ==
                    sharedAudioRecovery.oldPipelineEpoch + 1 &&
                sharedAudioRecovery.reattachments.size() == 2 &&
                video.Snapshot().pipelineEpoch == videoBeforeAudioRecovery.pipelineEpoch,
            "shared-audio recovery must rebind only the audio graph");
    for (const auto& reattachment : sharedAudioRecovery.reattachments) {
        if (reattachment.oldHandle == oldAudioA) audioA.handle = reattachment.newHandle;
        if (reattachment.oldHandle == oldAudioB) audioB.handle = reattachment.newHandle;
    }
    require(audio.Branch(*audioA.handle)->audible &&
                !audio.Branch(*audioB.handle)->audible,
            "shared-audio recovery must restore SingleFocus participation");

    auto staleVideoHandle = *videoA.handle;
    --staleVideoHandle.pipelineEpoch;
    require(video.Submit(staleVideoHandle, videoSample(commonTarget)).status ==
                IngressSubmitStatus::Stale,
            "stale pipeline generation must fail closed before submission");
    auto staleAudioHandle = *audioA.handle;
    --staleAudioHandle.branchGeneration;
    require(audio.Submit(staleAudioHandle, audioSample(commonTarget)).status ==
                IngressSubmitStatus::Stale,
            "stale branch generation must fail closed before submission");
    auto staleClockTarget = commonTarget;
    --staleClockTarget.presentationClockEpoch;
    require(video.Submit(*videoA.handle, videoSample(staleClockTarget)).status ==
                IngressSubmitStatus::Stale,
            "stale presentation-clock generation must fail closed before timestamp mapping");

    const auto videoEpochBeforeDetach = video.Snapshot().pipelineEpoch;
    const auto audioEpochBeforeDetach = audio.Snapshot().pipelineEpoch;
    require(video.Detach(*videoB.handle).get() && audio.Detach(*audioB.handle).get() &&
                video.Detach(*videoA.handle).get() && audio.Detach(*audioA.handle).get(),
            "video and audio branches must detach on their graph-control owners");
    require(!video.Branch(*videoA.handle) && !audio.Branch(*audioA.handle) &&
                video.Snapshot().pipelineEpoch == videoEpochBeforeDetach &&
                audio.Snapshot().pipelineEpoch == audioEpochBeforeDetach &&
                !video.Snapshot().wholePipelineEosEmitted &&
                !audio.Snapshot().wholePipelineEosEmitted,
            "branch detach must invalidate handles without EOS or whole-pipeline "
            "restart");

    const auto audioEpochBeforeVideoRebuild = audio.Snapshot().pipelineEpoch;
    const auto videoRebuild = video.Rebuild().get();
    require(videoRebuild.rebuilt &&
                videoRebuild.newPipelineEpoch == videoRebuild.oldPipelineEpoch + 1 &&
                audio.Snapshot().pipelineEpoch == audioEpochBeforeVideoRebuild &&
                video.Snapshot().clockIdentity == clockSnapshot.clockIdentity,
            "video rebuild must advance only video epoch and rebind the shared "
            "clock");
    const auto videoEpochBeforeAudioRebuild = video.Snapshot().pipelineEpoch;
    const auto audioRebuild = audio.Rebuild().get();
    require(audioRebuild.rebuilt &&
                audioRebuild.newPipelineEpoch == audioRebuild.oldPipelineEpoch + 1 &&
                video.Snapshot().pipelineEpoch == videoEpochBeforeAudioRebuild &&
                audio.Snapshot().clockIdentity == clockSnapshot.clockIdentity,
            "audio rebuild must advance only audio epoch and rebind the shared "
            "clock");

    const auto videoEvents = video.Events();
    const auto audioEvents = audio.Events();
    require(hasLifecycleEvent(videoEvents, MediaKind::Video, BranchLifecycleState::Ready) &&
                hasLifecycleEvent(videoEvents, MediaKind::Video, BranchLifecycleState::Active) &&
                hasLifecycleEvent(videoEvents, MediaKind::Video, BranchLifecycleState::Detached) &&
                hasLifecycleEvent(audioEvents, MediaKind::Audio, BranchLifecycleState::Ready) &&
                hasLifecycleEvent(audioEvents, MediaKind::Audio, BranchLifecycleState::Active) &&
                hasLifecycleEvent(audioEvents, MediaKind::Audio, BranchLifecycleState::Detached),
            "structured lifecycle events must cover Ready, Active, and Detached "
            "for both branches");
    require(video.Snapshot().lastFailureScope == FailureScope::None &&
                audio.Snapshot().lastFailureScope == FailureScope::None,
            "healthy foundation snapshots must report explicit no-failure scope");
    verifySerializedMutationEvents(videoEvents, video.Snapshot().graphThreadToken);
    verifySerializedMutationEvents(audioEvents, audio.Snapshot().graphThreadToken);
    require(video.Snapshot().graphThreadToken != audio.Snapshot().graphThreadToken,
            "video and audio structural mutation authorities must use "
            "independent execution contexts");

    audio.Stop();
    video.Stop();
    clock.Stop();

    HidUnifiedPresentationSession hid;
    HidUnifiedPresentationOptions hidOptions;
    hidOptions.outputMode = PresentationOutputMode::SyntheticTest;
    hidOptions.presentationLeadMs = 300;
    require(hid.Start(SessionKey{"hid-runtime-session", 1}, hidOptions),
            "the non-default Unified HID capacity-one runtime must start on the product pipelines");

    nearcast::media::EncodedMediaDescriptor hidVideo;
    hidVideo.key = {"hid-runtime-session", 0x1001, 7};
    hidVideo.kind = nearcast::media::EncodedMediaKind::Video;
    hidVideo.codec = "h264";
    hidVideo.transportFormat = "annexb";
    hidVideo.alignment = "au";
    hidVideo.frameRate = 30;
    nearcast::media::EncodedMediaDescriptor hidAudio;
    hidAudio.key = {"hid-runtime-session", 0x2001, 9};
    hidAudio.kind = nearcast::media::EncodedMediaKind::Audio;
    hidAudio.codec = "aac";
    hidAudio.transportFormat = "adts";
    hidAudio.sampleRate = 48'000;
    hidAudio.channels = 2;
    require(hid.OpenStream(hidVideo),
            "the encoded HID video descriptor must build its session branch");
    require(hid.OpenStream(hidAudio),
            "the encoded HID audio descriptor must build its session branch");

    nearcast::media::EncodedMediaChunk unsafeVideo;
    unsafeVideo.key = hidVideo.key;
    unsafeVideo.seqId = 1;
    unsafeVideo.cursor = 1'000'000;
    unsafeVideo.sourceTimestampUs = 1'000'000;
    unsafeVideo.sourceTimestampValid = true;
    unsafeVideo.data = {0x00, 0x00, 0x01, 0x41, 0x00};
    require(hid.Submit(nearcast::media::EncodedMediaKind::Video, unsafeVideo) ==
                HidUnifiedRouteStatus::AwaitingSafeKeyFrame,
            "the runtime seam must preserve safe-IDR gating before appsrc submission");

    auto safeVideo = unsafeVideo;
    safeVideo.seqId = 2;
    safeVideo.sourceTimestampUs = 1'033'333;
    safeVideo.cursor = safeVideo.sourceTimestampUs;
    safeVideo.flags = nearcast::media::EncodedMediaChunkFlag::KeyFrame |
        nearcast::media::EncodedMediaChunkFlag::Config;
    safeVideo.data = {
        0x00, 0x00, 0x01, 0x67, 0x42, 0x00,
        0x00, 0x00, 0x01, 0x68, 0xCE,
        0x00, 0x00, 0x01, 0x65, 0x88,
    };
    nearcast::media::EncodedMediaChunk firstAudio;
    firstAudio.key = hidAudio.key;
    firstAudio.seqId = 1;
    firstAudio.cursor = safeVideo.sourceTimestampUs;
    firstAudio.sourceTimestampUs = safeVideo.sourceTimestampUs;
    firstAudio.sourceTimestampValid = true;
    firstAudio.data = {0xFF, 0xF1, 0x50, 0x80, 0x01, 0x3F, 0xFC, 0x00, 0x00};
    require(hid.Submit(nearcast::media::EncodedMediaKind::Video, safeVideo) ==
                    HidUnifiedRouteStatus::Routed &&
                hid.Submit(nearcast::media::EncodedMediaKind::Audio, firstAudio) ==
                    HidUnifiedRouteStatus::Routed,
            "encoded HID audio/video must enter their Unified session bins through one adapter mapping");
    const auto hidSnapshot = hid.Snapshot();
    require(hidSnapshot.started && hidSnapshot.model.videoTrackOpen &&
                hidSnapshot.model.audioTrackOpen &&
                hidSnapshot.videoPipeline.pipelineId != hidSnapshot.audioPipeline.pipelineId &&
                hidSnapshot.videoPipeline.baseTimeNs != hidSnapshot.audioPipeline.baseTimeNs,
            "the HID runtime must retain one logical session over independent video/audio pipeline base-times");

    require(hid.CloseStream(nearcast::media::EncodedMediaKind::Video, hidVideo.key),
            "the current HID video generation must detach from its product pipeline");
    require(hid.Submit(nearcast::media::EncodedMediaKind::Video, safeVideo) ==
                HidUnifiedRouteStatus::TrackNotOpen,
            "late callbacks after branch detach must fail the generation fence");
    hid.Stop();
    require(hid.Start(SessionKey{"hid-runtime-session", 2}, hidOptions) &&
                !hid.Snapshot().model.videoTrackOpen &&
                !hid.Snapshot().model.audioTrackOpen,
            "a physical reconnect must start a clean capacity-one generation");
    hid.Stop();

    HidConcurrentPresentationRuntime concurrent;
    HidUnifiedPresentationOptions concurrentOptions;
    concurrentOptions.outputMode = PresentationOutputMode::SyntheticTest;
    concurrentOptions.enableAudio = true;
    concurrentOptions.presentationLeadMs = 300;
    require(concurrent.Start(concurrentOptions),
            "the non-default concurrent HID runtime must start one shared product pipeline");
    const nearcast::presentation::ReceiverFence receiverA{1, 1, 1};
    const nearcast::presentation::ReceiverFence receiverB{1, 1, 1};
    const auto concurrentA = concurrent.OpenReceiverSession(
        nearcast::presentation::ReceiverBinding{"hid", "axent", "concurrent-a", 1,
                                                "endpoint-a"},
        receiverA);
    const auto concurrentB = concurrent.OpenReceiverSession(
        nearcast::presentation::ReceiverBinding{"hid", "axent", "concurrent-b", 1,
                                                "endpoint-b"},
        receiverB);
    require(concurrentA && concurrentB,
            "two independent Axent-backed receiver projections must coexist");

    auto descriptorA = hidVideo;
    descriptorA.key.sessionId = concurrentA->id;
    auto descriptorB = hidVideo;
    descriptorB.key.sessionId = concurrentB->id;
    auto audioDescriptorA = hidAudio;
    audioDescriptorA.key.sessionId = concurrentA->id;
    auto audioDescriptorB = hidAudio;
    audioDescriptorB.key.sessionId = concurrentB->id;
    require(concurrent.OpenStream(*concurrentA, receiverA, descriptorA) &&
                concurrent.OpenStream(*concurrentA, receiverA, audioDescriptorA) &&
                concurrent.OpenStream(*concurrentB, receiverB, descriptorB) &&
                concurrent.OpenStream(*concurrentB, receiverB, audioDescriptorB),
            "both sessions must prepare video and audio branches inside the shared product pipelines");
    const auto sharedBefore = concurrent.Snapshot();
    const auto sessionBeforeA = concurrent.SessionSnapshot(*concurrentA);
    const auto sessionBeforeB = concurrent.SessionSnapshot(*concurrentB);
    require(sharedBefore.sessionCount == 2 &&
                !sharedBefore.presentedSession.has_value() &&
                !sharedBefore.videoPipeline.pipelineId.empty() &&
                !sharedBefore.audioPipeline.pipelineId.empty() &&
                sessionBeforeA && sessionBeforeA->videoBranch &&
                sessionBeforeA->semantic.eligibility ==
                    nearcast::presentation::PresentationEligibility::Priming &&
                sessionBeforeB && sessionBeforeB->videoBranch &&
                sessionBeforeB->semantic.eligibility ==
                    nearcast::presentation::PresentationEligibility::Priming,
            "presence and priming must keep both sessions alive without selecting a renderer");

    auto concurrentFrameA = safeVideo;
    concurrentFrameA.key = descriptorA.key;
    concurrentFrameA.data.assign(64U * 64U * 4U, 0x20);
    auto concurrentFrameB = safeVideo;
    concurrentFrameB.key = descriptorB.key;
    concurrentFrameB.data.assign(64U * 64U * 4U, 0x60);
    require(concurrent.Submit(*concurrentA, receiverA,
                              nearcast::media::EncodedMediaKind::Video,
                              concurrentFrameA) == HidUnifiedRouteStatus::Routed,
            "session A safe media must enter only A's branch");
    const bool sessionAPresented = waitUntil([&]() {
                return concurrent.Snapshot().presentedSession == concurrentA;
            });
    if (!sessionAPresented) {
        const auto diagnostic = concurrent.SessionSnapshot(*concurrentA);
        std::cerr << "session-a branch-state="
                  << (diagnostic && diagnostic->videoBranch
                          ? static_cast<int>(diagnostic->videoBranch->state)
                          : -1)
                  << " semantic-eligibility="
                  << (diagnostic
                          ? static_cast<int>(diagnostic->semantic.eligibility)
                          : -1)
                  << " queued="
                  << (diagnostic ? diagnostic->semantic.queuedBuffers : 0)
                  << " control-events=" << concurrent.ControlEvents().size() << '\n';
    }
    require(sessionAPresented,
            "only A reaching MediaReady must commit A to the capacity-one slot");
    auto concurrentAudioA = firstAudio;
    concurrentAudioA.key = audioDescriptorA.key;
    concurrentAudioA.data.assign(480U * 2U * sizeof(float), 0);
    const auto audioAStatus = concurrent.Submit(
        *concurrentA, receiverA, nearcast::media::EncodedMediaKind::Audio,
        concurrentAudioA);
    const auto audioAActive = waitUntil([&]() {
        const auto session = concurrent.SessionSnapshot(*concurrentA);
        return session && session->audioBranch &&
            session->audioBranch->state == BranchLifecycleState::Active;
    });
    if (audioAStatus != HidUnifiedRouteStatus::Routed || !audioAActive) {
        const auto session = concurrent.SessionSnapshot(*concurrentA);
        const auto snapshot = concurrent.Snapshot();
        std::cerr << "audio A status=" << static_cast<int>(audioAStatus)
                  << " branch=" << (session && session->audioBranch
                        ? static_cast<int>(session->audioBranch->state) : -1)
                  << " service=" << (session && session->audioBranch
                        ? session->audioBranch->serviceCount : 0)
                  << " target=" << (session ? session->model.audioTrackGeneration : 0)
                  << " audioFailure=" << static_cast<int>(snapshot.audioPipeline.lastFailureScope)
                  << " recoveryEvents=" << concurrent.RecoveryEvents().size() << '\n';
    }
    require(audioAStatus == HidUnifiedRouteStatus::Routed && audioAActive,
            "presented A audio must activate asynchronously without changing the slot owner");

    require(concurrent.Submit(*concurrentB, receiverB,
                              nearcast::media::EncodedMediaKind::Video,
                              concurrentFrameB) == HidUnifiedRouteStatus::Routed,
            "session B safe media must progress while A remains active");
    require(waitUntil([&]() {
                return concurrent.Snapshot().presentedSession == concurrentB;
            }),
            "later MediaReady B must replace A through the capacity-one controller");
    auto concurrentAudioB = firstAudio;
    concurrentAudioB.key = audioDescriptorB.key;
    concurrentAudioB.data.assign(480U * 2U * sizeof(float), 0);
    const auto audioBStatus = concurrent.Submit(
        *concurrentB, receiverB, nearcast::media::EncodedMediaKind::Audio,
        concurrentAudioB);
    const auto audioBActive = waitUntil([&]() {
        const auto session = concurrent.SessionSnapshot(*concurrentB);
        return session && session->audioBranch &&
            session->audioBranch->state == BranchLifecycleState::Active;
    });
    if (audioBStatus != HidUnifiedRouteStatus::Routed || !audioBActive) {
        const auto session = concurrent.SessionSnapshot(*concurrentB);
        const auto snapshot = concurrent.Snapshot();
        std::cerr << "audio B status=" << static_cast<int>(audioBStatus)
                  << " branch=" << (session && session->audioBranch
                        ? static_cast<int>(session->audioBranch->state) : -1)
                  << " service=" << (session && session->audioBranch
                        ? session->audioBranch->serviceCount : 0)
                  << " audioFailure=" << static_cast<int>(snapshot.audioPipeline.lastFailureScope)
                  << " recoveryEvents=" << concurrent.RecoveryEvents().size() << '\n';
    }
    require(audioBStatus == HidUnifiedRouteStatus::Routed && audioBActive,
            "late B audio readiness must activate only B's branch after video cutover");
    const auto sharedAfter = concurrent.Snapshot();
    const auto concurrentRetention = concurrent.TakeRetentionRequests();
    require(sharedAfter.sessionCount == 2 &&
                sharedAfter.videoPipeline.pipelineId ==
                    sharedBefore.videoPipeline.pipelineId &&
                sharedAfter.videoPipeline.pipelineEpoch ==
                    sharedBefore.videoPipeline.pipelineEpoch &&
                sharedAfter.audioPipeline.pipelineId ==
                    sharedBefore.audioPipeline.pipelineId &&
                sharedAfter.audioPipeline.pipelineEpoch ==
                    sharedBefore.audioPipeline.pipelineEpoch &&
                concurrentRetention.size() == 1 &&
                concurrentRetention.front().session == *concurrentA,
            "cutover must reuse one shared pipeline and defer displaced-session disconnect to the provider boundary");
    auto replacementB = descriptorB;
    ++replacementB.key.generation;
    auto replacementFrameB = concurrentFrameB;
    replacementFrameB.key = replacementB.key;
    ++replacementFrameB.seqId;
    bool replacementOpened = false;
    auto replacementStatus = HidUnifiedRouteStatus::TrackNotOpen;
    bool replacementActive = false;
    const bool replacementCurrent =
        (replacementOpened = concurrent.OpenStream(*concurrentB, receiverB, replacementB)) &&
        (replacementStatus = concurrent.Submit(
            *concurrentB, receiverB, nearcast::media::EncodedMediaKind::Video,
            replacementFrameB)) == HidUnifiedRouteStatus::Routed &&
        (replacementActive = waitUntil([&]() {
            const auto session = concurrent.SessionSnapshot(*concurrentB);
            return session && session->videoBranch &&
                session->videoBranch->state == BranchLifecycleState::Active;
        })) &&
        concurrent.Snapshot().presentedSession == concurrentB &&
        concurrent.Snapshot().videoPipeline.pipelineEpoch ==
            sharedAfter.videoPipeline.pipelineEpoch;
    if (!replacementCurrent) {
        const auto session = concurrent.SessionSnapshot(*concurrentB);
        const auto replacementSnapshot = concurrent.Snapshot();
        std::cerr << "replacement B opened=" << replacementOpened
                  << " status=" << static_cast<int>(replacementStatus)
                  << " active=" << replacementActive
                  << " branch=" << (session && session->videoBranch
                        ? static_cast<int>(session->videoBranch->state) : -1)
                  << " service=" << (session && session->videoBranch
                        ? session->videoBranch->serviceCount : 0)
                  << " queued=" << (session && session->videoBranch
                        ? session->videoBranch->queuedBuffers : 0)
                  << " lastPts=" << (session && session->videoBranch
                        ? session->videoBranch->lastPipelinePtsNs : 0)
                  << " successfulService=" << (session && session->videoBranch
                        ? session->videoBranch->lastServiceSequence : 0)
                  << " eligibility=" << (session
                        ? static_cast<int>(session->semantic.eligibility) : -1)
                  << " presented=" << (replacementSnapshot.presentedSession == concurrentB)
                  << " videoEpoch=" << replacementSnapshot.videoPipeline.pipelineEpoch
                  << " previousEpoch=" << sharedAfter.videoPipeline.pipelineEpoch << '\n';
    }
    require(replacementCurrent,
            "a presented receiver may replace its track generation without rebinding the slot or rebuilding the pipeline");
    require(concurrent.CloseReceiverSession(*concurrentA, receiverA) &&
                concurrent.Snapshot().sessionCount == 1 &&
                concurrent.Snapshot().presentedSession == concurrentB,
            "provider retention must close only the displaced receiver session");
    concurrent.Stop();

    HidConcurrentPresentationRuntime twoView;
    auto twoViewOptions = concurrentOptions;
    twoViewOptions.presentationCapacity = 2;
    twoViewOptions.presentationSurfaceWidth = 1280;
    twoViewOptions.presentationSurfaceHeight = 720;
    require(twoView.Start(twoViewOptions),
            "the explicit non-default W2 control must start capacity two");
    HidConcurrentPresentationRuntime invalidCapacity;
    auto invalidCapacityOptions = concurrentOptions;
    invalidCapacityOptions.presentationCapacity = 17;
    require(!invalidCapacity.Start(invalidCapacityOptions),
            "the implementation control must fail closed above capacity nine");
    HidConcurrentPresentationRuntime fourViewCapacity;
    auto fourViewOptions = concurrentOptions;
    fourViewOptions.presentationCapacity = 4;
    require(fourViewCapacity.Start(fourViewOptions),
            "the explicit non-default W4 control must start capacity four");
    fourViewCapacity.Stop();
    const auto openTwoView = [&](const char* id) {
        return twoView.OpenReceiverSession(
            nearcast::presentation::ReceiverBinding{
                "hid", "axent", id, 1, std::string("endpoint-") + id},
            receiverA);
    };
    const auto twoA = openTwoView("two-a");
    const auto twoB = openTwoView("two-b");
    const auto twoC = openTwoView("two-c");
    require(twoA && twoB && twoC,
            "capacity two must retain independent A/B/C receiver projections");

    const auto openTwoViewTracks = [&](const SessionKey& session) {
        auto videoDescriptor = hidVideo;
        videoDescriptor.key.sessionId = session.id;
        auto audioDescriptor = hidAudio;
        audioDescriptor.key.sessionId = session.id;
        require(twoView.OpenStream(session, receiverA, videoDescriptor) &&
                    twoView.OpenStream(session, receiverA, audioDescriptor),
                "each W2 receiver must prepare branches in the shared pair");
        return std::make_pair(videoDescriptor, audioDescriptor);
    };
    const auto tracksA = openTwoViewTracks(*twoA);
    const auto tracksB = openTwoViewTracks(*twoB);
    const auto tracksC = openTwoViewTracks(*twoC);
    const auto initialW2 = twoView.Snapshot();

    const auto submitTwoView = [&](const SessionKey& session,
                                   const nearcast::media::EncodedMediaDescriptor& videoDescriptor,
                                   const nearcast::media::EncodedMediaDescriptor& audioDescriptor,
                                   std::uint8_t fill, bool includeAudio = true) {
        auto frame = safeVideo;
        frame.key = videoDescriptor.key;
        frame.data.assign(64U * 64U * 4U, fill);
        auto audioFrame = firstAudio;
        audioFrame.key = audioDescriptor.key;
        audioFrame.data.assign(480U * 2U * sizeof(float), 0);
        require((!includeAudio || twoView.Submit(session, receiverA,
                               nearcast::media::EncodedMediaKind::Audio,
                               audioFrame) == HidUnifiedRouteStatus::Routed) &&
                    twoView.Submit(session, receiverA,
                                   nearcast::media::EncodedMediaKind::Video,
                                   frame) == HidUnifiedRouteStatus::Routed,
                "W2 media must route independently into its session branches");
    };
    submitTwoView(*twoA, tracksA.first, tracksA.second, 0x20);
    require(waitUntil([&]() {
                const auto state=twoView.Snapshot();
                return state.presentedSessions==std::vector<SessionKey>{*twoA} &&
                    state.audibleSessions==std::vector<SessionKey>{*twoA};
            }),"commit A before admitting video-only B so latest-admission expectations are deterministic");
    // Video and audio readiness are independent: deliberately let B's video
    // arrive first instead of relying on the scheduler to expose this order.
    submitTwoView(*twoB, tracksB.first, tracksB.second, 0x60, false);
    require(waitUntil([&]() {
                const auto snapshot = twoView.Snapshot();
                return snapshot.presentedSessions.size() == 2 &&
                    snapshot.audioFocus == twoB && snapshot.audibleSessions.empty();
            }),
            "latest B video presentation takes selection but must remain silent until its own audio is ready");
    require(twoView.Snapshot().audioPipeline.activeBranchCount == 1,
            "B video readiness must not fabricate readiness for its delayed audio");
    auto delayedBAudio = firstAudio;
    delayedBAudio.key = tracksB.second.key;
    delayedBAudio.data.assign(480U * 2U * sizeof(float), 0);
    require(twoView.Submit(*twoB, receiverA,
                           nearcast::media::EncodedMediaKind::Audio,
                           delayedBAudio) == HidUnifiedRouteStatus::Routed &&
                waitUntil([&]() {
                    const auto snapshot = twoView.Snapshot();
                    return snapshot.videoPipeline.activeBranchCount == 2 &&
                        snapshot.audioPipeline.activeBranchCount == 2;
                }),
            "both W2 audio branches must settle independently before topology assertions");
    const auto ab = twoView.Snapshot();
    std::cout << "W2 snapshot capacity=" << ab.presentationCapacity
              << " slots=" << ab.slots.size() << " geometry=" << ab.slotGeometry.size()
              << " videoBranches=" << ab.videoPipeline.branchCount
              << " videoActive=" << ab.videoPipeline.activeBranchCount
              << " audioBranches=" << ab.audioPipeline.branchCount
              << " audioActive=" << ab.audioPipeline.activeBranchCount << std::endl;
    require(ab.presentationCapacity == 2 && ab.slots.size() == 2 &&
                ab.slotGeometry.size() == 2 &&
                ab.videoPipeline.pipelineId == initialW2.videoPipeline.pipelineId &&
                ab.audioPipeline.pipelineId == initialW2.audioPipeline.pipelineId &&
                ab.videoPipeline.branchCount == 3 &&
                ab.videoPipeline.activeBranchCount == 2 &&
                ab.audioPipeline.branchCount == 3 &&
                ab.audioPipeline.activeBranchCount == 2 &&
                ab.slotGeometry[0].width == 640.0 &&
                ab.slotGeometry[1].width == 640.0,
            "W2 must expose two stable half-surface slots on one shared pipeline pair");
    const auto slotsBeforeFocus = ab.slots;
    const auto geometryBeforeFocus = ab.slotGeometry;
    require(twoView.SetAudioFocus(*twoA) && waitUntil([&]() {
                const auto snapshot = twoView.Snapshot();
                return snapshot.audibleSessions.size() == 1 &&
                    snapshot.audibleSessions.front() == *twoA;
            }),
            "SingleFocus must make the FIFO victim A the explicitly focused audible session");
    require(twoView.Snapshot().slots == slotsBeforeFocus &&
                twoView.Snapshot().slotGeometry == geometryBeforeFocus,
            "an audio focus change must not mutate video slots or geometry");

    const auto aBeforeReplacement = twoView.SessionSnapshot(*twoA);
    const auto bBeforeReplacement = twoView.SessionSnapshot(*twoB);
    const auto audioEventsBeforeReplacement =
        twoView.PipelineEvents(MediaKind::Audio).size();
    submitTwoView(*twoC, tracksC.first, tracksC.second, 0xA0);
    require(waitUntil([&]() {
                const auto snapshot = twoView.Snapshot();
                return snapshot.presentedSessions.size() == 2 &&
                    snapshot.presentedSessions[0] == *twoC &&
                    snapshot.presentedSessions[1] == *twoB;
            }),
            "C must replace the FIFO victim A while B remains presented");
    require(waitUntil([&]() {
                const auto snapshot = twoView.Snapshot();
                return snapshot.audibleSessions.size() == 1 &&
                    snapshot.audibleSessions.front() == *twoC;
            }),
            "a delayed C audio branch must inherit the displaced focus after readiness");
    const auto bc = twoView.Snapshot();
    const auto bAfterReplacement = twoView.SessionSnapshot(*twoB);
    const auto retentionW2 = twoView.TakeRetentionRequests();
    require(retentionW2.size() == 1 && retentionW2.front().session == *twoA &&
                bc.slots[0].slotId == slotsBeforeFocus[0].slotId &&
                bc.slots[0].occupant == twoC && bc.slots[1] == slotsBeforeFocus[1] &&
                bc.slotGeometry[1] == geometryBeforeFocus[1] &&
                bBeforeReplacement && bAfterReplacement &&
                bBeforeReplacement->videoBranch && bAfterReplacement->videoBranch &&
                bBeforeReplacement->videoBranch->serviceCount <=
                    bAfterReplacement->videoBranch->serviceCount &&
                bc.videoPipeline.pipelineEpoch == initialW2.videoPipeline.pipelineEpoch &&
                !bc.videoPipeline.wholePipelineEosEmitted,
            "full replacement must reuse only A's slot and leave B plus the shared pipeline current");
    require(aBeforeReplacement && aBeforeReplacement->videoBranch &&
                !twoView.SessionSnapshot(*twoA)->videoBranch.has_value(),
            "ordinary victim detach must be branch-local and stale A execution state must disappear");

    const auto replacementAudioEvents = twoView.PipelineEvents(MediaKind::Audio);
    std::vector<SessionKey> audibleDuringReplacement{*twoA};
    std::uint64_t victimMuteSequence = 0;
    std::uint64_t candidateAudibleSequence = 0;
    for (std::size_t index = audioEventsBeforeReplacement;
         index < replacementAudioEvents.size(); ++index) {
        const auto& event = replacementAudioEvents[index];
        if (event.kind != ExecutionEventKind::AudioParticipation ||
            !event.audible.has_value()) {
            continue;
        }
        const auto session = event.sessionId == twoA->id
            ? *twoA
            : (event.sessionId == twoB->id ? *twoB : *twoC);
        audibleDuringReplacement.erase(
            std::remove(audibleDuringReplacement.begin(), audibleDuringReplacement.end(),
                        session),
            audibleDuringReplacement.end());
        if (*event.audible) {
            audibleDuringReplacement.push_back(session);
        }
        require(audibleDuringReplacement.size() <= 1,
                "SingleFocus replacement must never expose two audible branches");
        if (session == *twoA && !*event.audible) {
            victimMuteSequence = event.mutationSequence;
        }
        if (session == *twoC && *event.audible) {
            candidateAudibleSequence = event.mutationSequence;
        }
    }
    require(victimMuteSequence != 0 && candidateAudibleSequence != 0 &&
                victimMuteSequence < candidateAudibleSequence &&
                bc.audibleSessions.size() == 1 && bc.audibleSessions.front() == *twoC,
            "focused victim must be muted before its replacement becomes audible");

    const auto bBeforeReset = twoView.SessionSnapshot(*twoB);
    const auto cBeforeReset = twoView.SessionSnapshot(*twoC);
    const auto slotsBeforeReset = twoView.Snapshot().slots;
    const auto videoEpochBeforeReset = twoView.Snapshot().videoPipeline.pipelineEpoch;
    const auto audioEpochBeforeReset = twoView.Snapshot().audioPipeline.pipelineEpoch;
    auto resetAudioB = firstAudio;
    resetAudioB.key = tracksB.second.key;
    resetAudioB.seqId = 2;
    resetAudioB.sourceTimestampUs += 21'333;
    resetAudioB.cursor = resetAudioB.sourceTimestampUs;
    resetAudioB.flags = nearcast::media::EncodedMediaChunkFlag::Discontinuity;
    resetAudioB.data.assign(480U * 2U * sizeof(float), 0);
    const auto resetSubmit = twoView.Submit(*twoB, receiverA,
                                           nearcast::media::EncodedMediaKind::Audio,
                                           resetAudioB);
    const bool resetReady = resetSubmit == HidUnifiedRouteStatus::Routed &&
                waitUntil([&]() {
                    const auto current = twoView.SessionSnapshot(*twoB);
                    return current && current->audioBranch && current->audioBranchHandle &&
                        current->audioBranch->state == BranchLifecycleState::Active &&
                        bBeforeReset && bBeforeReset->audioBranchHandle &&
                        current->audioBranchHandle->opaqueId !=
                            bBeforeReset->audioBranchHandle->opaqueId;
                });
    if (!resetReady) {
        const auto current = twoView.SessionSnapshot(*twoB);
        std::cerr << "ResetBranch diagnostic submit=" << static_cast<int>(resetSubmit)
                  << " branch=" << (current && current->audioBranch ?
                        static_cast<int>(current->audioBranch->state) : -1)
                  << " service=" << (current && current->audioBranch ?
                        current->audioBranch->serviceCount : 0)
                  << " queued=" << (current && current->audioBranch ?
                        current->audioBranch->queuedBuffers : 0)
                  << " lastPts=" << (current && current->audioBranch ?
                        current->audioBranch->lastPipelinePtsNs : 0)
                  << " successfulService=" << (current && current->audioBranch ?
                        current->audioBranch->lastServiceSequence : 0)
                  << " oldHandle=" << (bBeforeReset && bBeforeReset->audioBranchHandle ?
                        bBeforeReset->audioBranchHandle->opaqueId : 0)
                  << " newHandle=" << (current && current->audioBranchHandle ?
                        current->audioBranchHandle->opaqueId : 0) << '\n';
    }
    require(resetReady, "ResetBranch must rebuild only B audio and return it to Active");
    const auto bAfterReset = twoView.SessionSnapshot(*twoB);
    const auto cAfterReset = twoView.SessionSnapshot(*twoC);
    const auto afterReset = twoView.Snapshot();
    require(bBeforeReset && bAfterReset && cBeforeReset && cAfterReset &&
                bBeforeReset->model.session == bAfterReset->model.session &&
                bBeforeReset->model.audioTrackGeneration ==
                    bAfterReset->model.audioTrackGeneration &&
                cBeforeReset->videoBranchHandle == cAfterReset->videoBranchHandle &&
                cBeforeReset->audioBranchHandle == cAfterReset->audioBranchHandle &&
                afterReset.slots == slotsBeforeReset &&
                afterReset.videoPipeline.pipelineEpoch == videoEpochBeforeReset &&
                afterReset.audioPipeline.pipelineEpoch == audioEpochBeforeReset &&
                !afterReset.videoPipeline.wholePipelineEosEmitted &&
                !afterReset.audioPipeline.wholePipelineEosEmitted,
            "branch recovery must preserve both slots, C identity, and shared pipeline epochs");

    const auto bBeforeSupervisedRecovery = twoView.SessionSnapshot(*twoB);
    const auto cBeforeSupervisedRecovery = twoView.SessionSnapshot(*twoC);
    const auto enqueueCurrentFailure = [&twoView](RuntimeFailureNotification notification) {
        const auto current = twoView.Snapshot();
        notification.lifecycleGeneration = current.lifecycleGeneration;
        notification.presentationClockEpoch =
            current.videoPipeline.presentationClockEpoch;
        const auto disposition = ClassifyPresentationFailure(notification.observation);
        notification.pipelineEpoch = notification.branch
            ? notification.branch->pipelineEpoch
            : disposition.scope == FailureScope::SharedAudio
                ? current.audioPipeline.pipelineEpoch
                : current.videoPipeline.pipelineEpoch;
        return twoView.EnqueueFailure(std::move(notification));
    };
    require(bBeforeSupervisedRecovery && bBeforeSupervisedRecovery->videoBranchHandle &&
                cBeforeSupervisedRecovery && cBeforeSupervisedRecovery->videoBranchHandle,
            "supervised branch recovery fixture requires two current video branches");
    RuntimeFailureNotification branchFailure;
    branchFailure.observation = {FailureSource::BranchParser, MediaKind::Video, false,
                                 "fixture-parser-error"};
    branchFailure.branch = bBeforeSupervisedRecovery->videoBranchHandle;
    require(enqueueCurrentFailure(branchFailure) && twoView.WaitForRecoveryIdle(),
            "a product branch failure callback must enqueue and complete asynchronously");
    const auto bAfterSupervisedRecovery = twoView.SessionSnapshot(*twoB);
    const auto cAfterSupervisedRecovery = twoView.SessionSnapshot(*twoC);
    require(bAfterSupervisedRecovery && bAfterSupervisedRecovery->videoBranchHandle &&
                bAfterSupervisedRecovery->videoBranchHandle->branchGeneration ==
                    bBeforeSupervisedRecovery->videoBranchHandle->branchGeneration + 1 &&
                cAfterSupervisedRecovery &&
                cAfterSupervisedRecovery->videoBranchHandle ==
                    cBeforeSupervisedRecovery->videoBranchHandle &&
                twoView.Snapshot().videoPipeline.pipelineEpoch == videoEpochBeforeReset &&
                twoView.Snapshot().audioPipeline.pipelineEpoch == audioEpochBeforeReset,
            "supervised parser recovery must advance only B video branch generation");

    const auto beforeSharedVideo = twoView.Snapshot();
    RuntimeFailureNotification sharedVideoFailure;
    sharedVideoFailure.observation = {FailureSource::VideoCompositor, MediaKind::Video,
                                      false, "fixture-compositor-error"};
    require(enqueueCurrentFailure(sharedVideoFailure) && twoView.WaitForRecoveryIdle(),
            "shared-video recovery must complete on the recovery control lane");
    const auto afterSharedVideo = twoView.Snapshot();
    require(afterSharedVideo.videoPipeline.pipelineEpoch ==
                beforeSharedVideo.videoPipeline.pipelineEpoch + 1 &&
                afterSharedVideo.audioPipeline.pipelineEpoch ==
                    beforeSharedVideo.audioPipeline.pipelineEpoch &&
                afterSharedVideo.slots == beforeSharedVideo.slots &&
                afterSharedVideo.slotGeometry == beforeSharedVideo.slotGeometry,
            "shared-video recovery must preserve slots and leave audio current");
    auto unsafeAfterVideoRecovery = safeVideo;
    unsafeAfterVideoRecovery.key = tracksB.first.key;
    unsafeAfterVideoRecovery.flags = nearcast::media::EncodedMediaChunkFlag::None;
    unsafeAfterVideoRecovery.seqId += 100;
    unsafeAfterVideoRecovery.sourceTimestampUs += 15'000'000;
    require(twoView.Submit(*twoB, receiverA,
                           nearcast::media::EncodedMediaKind::Video,
                           unsafeAfterVideoRecovery) ==
                HidUnifiedRouteStatus::AwaitingSafeKeyFrame,
            "shared-video recovery must quarantine delta frames until a new safe keyframe");
    auto safeAfterVideoRecovery = unsafeAfterVideoRecovery;
    safeAfterVideoRecovery.flags = nearcast::media::EncodedMediaChunkFlag::KeyFrame |
        nearcast::media::EncodedMediaChunkFlag::Config;
    safeAfterVideoRecovery.key = tracksB.first.key;
    ++safeAfterVideoRecovery.seqId;
    require(twoView.Submit(*twoB, receiverA,
                           nearcast::media::EncodedMediaKind::Video,
                           safeAfterVideoRecovery) == HidUnifiedRouteStatus::Routed,
            "a safe B keyframe must resume B on the rebuilt shared graph");
    safeAfterVideoRecovery.key = tracksC.first.key;
    const auto safeCStatus = twoView.Submit(*twoC, receiverA,
        nearcast::media::EncodedMediaKind::Video, safeAfterVideoRecovery);
    const auto recoveredBranchesActive = waitUntil([&]() {
                    const auto b = twoView.SessionSnapshot(*twoB);
                    const auto c = twoView.SessionSnapshot(*twoC);
                    return b && c && b->videoBranch && c->videoBranch &&
                        b->videoBranch->state == BranchLifecycleState::Active &&
                        c->videoBranch->state == BranchLifecycleState::Active;
                });
    if (safeCStatus != HidUnifiedRouteStatus::Routed || !recoveredBranchesActive) {
        const auto b = twoView.SessionSnapshot(*twoB);
        const auto c = twoView.SessionSnapshot(*twoC);
        std::cerr << "recovered video C status=" << static_cast<int>(safeCStatus)
                  << " B=" << (b && b->videoBranch
                        ? static_cast<int>(b->videoBranch->state) : -1)
                  << " C=" << (c && c->videoBranch
                        ? static_cast<int>(c->videoBranch->state) : -1)
                  << " Bservice=" << (b && b->videoBranch
                        ? b->videoBranch->serviceCount : 0)
                  << " Cservice=" << (c && c->videoBranch
                        ? c->videoBranch->serviceCount : 0)
                  << " videoFailure="
                  << static_cast<int>(twoView.Snapshot().videoPipeline.lastFailureScope)
                  << " recoveryEvents=" << twoView.RecoveryEvents().size() << '\n';
    }
    require(safeCStatus == HidUnifiedRouteStatus::Routed && recoveredBranchesActive,
            "both committed video slots must reattach after their own safe keyframes");

    const auto beforeSharedAudio = twoView.Snapshot();
    RuntimeFailureNotification sharedAudioFailure;
    sharedAudioFailure.observation = {FailureSource::DefaultAudioEndpoint, MediaKind::Audio,
                                      false, "fixture-endpoint-change"};
    sharedAudioFailure.observation.endpointInvalid = true;
    require(enqueueCurrentFailure(sharedAudioFailure) && twoView.WaitForRecoveryIdle(),
            "default-endpoint recovery must complete on the recovery control lane");
    const auto afterSharedAudio = twoView.Snapshot();
    require(afterSharedAudio.audioPipeline.pipelineEpoch ==
                beforeSharedAudio.audioPipeline.pipelineEpoch + 1 &&
                afterSharedAudio.videoPipeline.pipelineEpoch ==
                    beforeSharedAudio.videoPipeline.pipelineEpoch &&
                afterSharedAudio.audibleSessions == beforeSharedAudio.audibleSessions,
            "shared-audio recovery must restore SingleFocus without touching video");

    const auto beforeClockObservation = twoView.Snapshot();
    RuntimeFailureNotification ordinaryClockLost;
    ordinaryClockLost.observation = {FailureSource::ClockLost, MediaKind::Video, false,
                                     "fixture-ordinary-clock-lost"};
    require(enqueueCurrentFailure(ordinaryClockLost) &&
                twoView.Snapshot().videoPipeline.presentationClockEpoch ==
                    beforeClockObservation.videoPipeline.presentationClockEpoch,
            "ordinary CLOCK_LOST must not authorize global recovery");
    RuntimeFailureNotification commonClockLost;
    commonClockLost.observation = {FailureSource::ClockLost, MediaKind::Video, true,
                                   "fixture-common-clock-invalid"};
    require(enqueueCurrentFailure(commonClockLost) && twoView.WaitForRecoveryIdle(),
            "confirmed common clock invalidity must execute explicit replacement");
    const auto afterClockReplacement = twoView.Snapshot();
    require(afterClockReplacement.videoPipeline.presentationClockEpoch !=
                beforeClockObservation.videoPipeline.presentationClockEpoch &&
                afterClockReplacement.videoPipeline.presentationClockEpoch ==
                    afterClockReplacement.audioPipeline.presentationClockEpoch &&
                afterClockReplacement.videoPipeline.pipelineEpoch ==
                    beforeClockObservation.videoPipeline.pipelineEpoch + 1 &&
                afterClockReplacement.audioPipeline.pipelineEpoch ==
                    beforeClockObservation.audioPipeline.pipelineEpoch + 1 &&
                twoView.SessionSnapshot(*twoB)->model.clockRenewalGeneration == 1 &&
                twoView.SessionSnapshot(*twoC)->model.clockRenewalGeneration == 1,
            "clock replacement must renew both domains and every current mapper");

    const auto recoveryEvents = twoView.RecoveryEvents();
    require(std::any_of(recoveryEvents.begin(), recoveryEvents.end(),
                        [](const RecoveryEvent& event) {
                            return event.scope == FailureScope::SessionVideo &&
                                event.phase == RecoveryPhase::Completed;
                        }) &&
                std::any_of(recoveryEvents.begin(), recoveryEvents.end(),
                            [](const RecoveryEvent& event) {
                                return event.scope == FailureScope::SharedVideo &&
                                    event.phase == RecoveryPhase::Completed &&
                                    event.baseTimeRebound &&
                                    event.branchReattachCount == 2;
                            }) &&
                std::any_of(recoveryEvents.begin(), recoveryEvents.end(),
                            [](const RecoveryEvent& event) {
                                return event.scope == FailureScope::PresentationClock &&
                                    event.phase == RecoveryPhase::Completed;
                            }),
            "structured Recovery evidence must reconstruct scoped and clock recovery");

    // This recovery fixture intentionally leaves quiet video branches Priming.
    // Live two-to-one geometry is exercised separately with flowing sources.
    const auto videoEventsBeforeEos = twoView.PipelineEvents(MediaKind::Video).size();
    const auto bBeforeEos = twoView.SessionSnapshot(*twoB);
    require(twoView.CloseStream(*twoC, receiverA,
                                nearcast::media::EncodedMediaKind::Video,
                                tracksC.first.key),
            "C video EOS must close the exact current branch");
    const bool eosRelayout = waitUntil([&]() {
                const auto current = twoView.Snapshot();
                const auto closed = twoView.SessionSnapshot(*twoC);
                return current.presentedSessions == std::vector<SessionKey>{*twoB} &&
                    current.audibleSessions == std::vector<SessionKey>{*twoB} &&
                    closed && closed->audioBranch && !closed->audioBranch->audible;
            });
    if (!eosRelayout) {
        const auto current = twoView.Snapshot();
        const auto b = twoView.SessionSnapshot(*twoB);
        const auto c = twoView.SessionSnapshot(*twoC);
        std::cerr << "EOS relayout presented=" << current.presentedSessions.size()
                  << " geometry=" << current.slotGeometry.size()
                  << " audible=" << current.audibleSessions.size()
                  << " BAudioState=" << (b && b->audioBranch ? static_cast<int>(b->audioBranch->state) : -1)
                  << " BAudioAudible=" << (b && b->audioBranch && b->audioBranch->audible)
                  << " CAudioState=" << (c && c->audioBranch ? static_cast<int>(c->audioBranch->state) : -1)
                  << " CAudioAudible=" << (c && c->audioBranch && c->audioBranch->audible) << '\n';
        for (const auto& geometry : current.slotGeometry) {
            std::cerr << "slot=" << geometry.slotId << " xy=" << geometry.x << ',' << geometry.y
                      << " wh=" << geometry.width << ',' << geometry.height << '\n';
        }
    }
    require(eosRelayout,
            "video EOS must withdraw presentation and mute its surviving audio even after clock recovery");
    const auto cAfterEos = twoView.SessionSnapshot(*twoC);
    const auto bAfterEos = twoView.SessionSnapshot(*twoB);
    const auto afterEos = twoView.Snapshot();
    const auto videoEventsAfterEos = twoView.PipelineEvents(MediaKind::Video);
    require(std::any_of(
                videoEventsAfterEos.begin() +
                    static_cast<std::ptrdiff_t>(videoEventsBeforeEos),
                videoEventsAfterEos.end(), [&](const ExecutionEvent& event) {
                    return event.kind == ExecutionEventKind::BranchEndOfStream &&
                        event.sessionId == twoC->id;
                }) &&
                cAfterEos && !cAfterEos->videoBranch.has_value() &&
                bBeforeEos && bAfterEos &&
                bBeforeEos->videoBranchHandle == bAfterEos->videoBranchHandle &&
                !afterEos.slots[0].occupant &&
                afterEos.slots[1] == afterReset.slots[1] &&
                afterEos.videoPipeline.pipelineEpoch ==
                    afterClockReplacement.videoPipeline.pipelineEpoch &&
                !afterEos.videoPipeline.wholePipelineEosEmitted,
            "branch EOS must be observed and detached without changing B or the shared pipeline");
    require(twoView.CloseStream(*twoB, receiverA,
                                nearcast::media::EncodedMediaKind::Video,
                                tracksB.first.key) && waitUntil([&]() {
                const auto current = twoView.Snapshot();
                const auto b = twoView.SessionSnapshot(*twoB);
                const auto c = twoView.SessionSnapshot(*twoC);
                return current.presentedSessions.empty() && current.slotGeometry.empty() &&
                    current.audibleSessions.empty() &&
                    std::none_of(current.slots.begin(), current.slots.end(),
                                 [](const auto& slot) { return slot.occupant.has_value(); }) &&
                    b && b->audioBranch && !b->audioBranch->audible &&
                    c && c->audioBranch && !c->audioBranch->audible;
            }),
            "two-to-zero must release all slots and silence still-open audio branches");
    twoView.Stop();
    const auto stoppedGeneration = afterClockReplacement.lifecycleGeneration;
    require(twoView.Start(twoViewOptions),
            "a stopped recovery owner must allow a fresh lifecycle");
    RuntimeFailureNotification lateBus;
    lateBus.observation = {FailureSource::VideoCompositor, MediaKind::Video,
                           false, "old-lifecycle-bus-error"};
    lateBus.lifecycleGeneration = stoppedGeneration;
    lateBus.presentationClockEpoch =
        afterClockReplacement.videoPipeline.presentationClockEpoch;
    lateBus.pipelineEpoch = afterClockReplacement.videoPipeline.pipelineEpoch;
    const auto freshLifecycle = twoView.Snapshot();
    require(!twoView.EnqueueFailure(lateBus) &&
                twoView.Snapshot().videoPipeline.pipelineEpoch ==
                    freshLifecycle.videoPipeline.pipelineEpoch &&
                twoView.Snapshot().sessionCount == 0,
            "late bus callbacks from a stopped lifecycle must not resurrect state");
    twoView.Stop();

    HidConcurrentPresentationRuntime fourView;
    auto w4Options = concurrentOptions;
    w4Options.presentationCapacity = 4;
    w4Options.presentationSurfaceWidth = 1280;
    w4Options.presentationSurfaceHeight = 720;
    require(fourView.Start(w4Options), "explicit W4 runtime must start");
    std::vector<SessionKey> w4Sessions;
    std::vector<nearcast::media::EncodedMediaDescriptor> w4Video;
    std::vector<nearcast::media::EncodedMediaDescriptor> w4Audio;
    for (int index = 0; index < 5; ++index) {
        const auto name = std::string("w4-") + std::to_string(index);
        const auto session = fourView.OpenReceiverSession(
            nearcast::presentation::ReceiverBinding{"hid", "axent", name, 1,
                                                    "endpoint-" + name}, receiverA);
        require(session.has_value(), "W4 must retain five independent receiver projections");
        w4Sessions.push_back(*session);
        auto videoDescriptor = hidVideo;
        videoDescriptor.key.sessionId = session->id;
        auto audioDescriptor = hidAudio;
        audioDescriptor.key.sessionId = session->id;
        require(fourView.OpenStream(*session, receiverA, videoDescriptor) &&
                    fourView.OpenStream(*session, receiverA, audioDescriptor),
                "each W4 receiver must prepare video and audio in the shared pair");
        w4Video.push_back(videoDescriptor);
        w4Audio.push_back(audioDescriptor);
    }
    const auto w4Initial = fourView.Snapshot();
    const auto submitW4 = [&](int index) {
        auto frame = safeVideo;
        frame.key = w4Video[index].key;
        frame.data.assign(64U * 64U * 4U, static_cast<std::uint8_t>(index + 1));
        auto sound = firstAudio;
        sound.key = w4Audio[index].key;
        sound.data.assign(480U * 2U * sizeof(float), 0);
        require(fourView.Submit(w4Sessions[index], receiverA,
                                nearcast::media::EncodedMediaKind::Audio, sound) ==
                        HidUnifiedRouteStatus::Routed &&
                    fourView.Submit(w4Sessions[index], receiverA,
                                    nearcast::media::EncodedMediaKind::Video, frame) ==
                        HidUnifiedRouteStatus::Routed,
                "W4 media must enter independent branches");
    };
    // FIFO is ordered by committed MediaReady admission, not Submit calls on
    // independent asynchronous branches. Establish this fixture's order before
    // asserting an exact victim and unchanged survivor bindings below.
    for (int index = 0; index < 4; ++index) {
        submitW4(index);
        require(waitUntil([&]() {
            const auto state = fourView.Snapshot();
            return state.presentedSessions.size() == static_cast<std::size_t>(index + 1) &&
                state.slots[index].occupant == w4Sessions[index];
        }), "W4 FIFO fixture must commit each receiver in its expected slot");
    }
    require(waitUntil([&]() {
                const auto state = fourView.Snapshot();
                return state.presentedSessions.size() == 4 &&
                    state.audibleSessions.size() == 1 &&
                    state.videoPipeline.activeBranchCount == 4 &&
                    state.audioPipeline.activeBranchCount == 4;
            }), "W4 must present four sessions with only one audible");
    const auto w4Before = fourView.Snapshot();
    const bool w4GridReady = w4Before.presentationCapacity == 4 && w4Before.slots.size() == 4 &&
                w4Before.slotGeometry.size() == 4 &&
                w4Before.videoPipeline.pipelineId == w4Initial.videoPipeline.pipelineId &&
                w4Before.audioPipeline.pipelineId == w4Initial.audioPipeline.pipelineId &&
                w4Before.videoPipeline.activeBranchCount == 4 &&
                w4Before.audioPipeline.activeBranchCount == 4 &&
                std::all_of(w4Before.slotGeometry.begin(), w4Before.slotGeometry.end(),
                            [](const auto& geometry) {
                                return geometry.width == 640.0 && geometry.height == 360.0;
                            });
    if (!w4GridReady) {
        std::cerr << "W4 grid capacity=" << w4Before.presentationCapacity
                  << " slots=" << w4Before.slots.size()
                  << " geometry=" << w4Before.slotGeometry.size()
                  << " videoBranches=" << w4Before.videoPipeline.activeBranchCount
                  << " audioBranches=" << w4Before.audioPipeline.activeBranchCount
                  << " videoPipelineStable="
                  << (w4Before.videoPipeline.pipelineId == w4Initial.videoPipeline.pipelineId)
                  << " audioPipelineStable="
                  << (w4Before.audioPipeline.pipelineId == w4Initial.audioPipeline.pipelineId)
                  << '\n';
    }
    require(w4GridReady,
            "W4 must use a stable 2x2 grid on one shared pipeline pair");
    for (int index = 0; index < 4; ++index) {
        const auto& session = w4Sessions[index];
        const auto state = fourView.SessionSnapshot(session);
        require(state && state->videoBranch && state->audioBranch &&
                    state->videoBranch->lastServiceSequence > 0 &&
                    state->audioBranch->lastServiceSequence > 0 &&
                    state->videoBranch->maximumEligibleServiceGap <= 3 &&
                    state->audioBranch->maximumEligibleServiceGap <= 3,
                "W4 service diagnostics must prove independent bounded feeder progress");
    }
    require(fourView.SetAudioFocus(w4Sessions[0]) && waitUntil([&]() {
                const auto state = fourView.Snapshot();
                return state.audibleSessions.size() == 1 &&
                    state.audibleSessions.front() == w4Sessions[0];
            }) && fourView.Snapshot().slots == w4Before.slots &&
                fourView.Snapshot().slotGeometry == w4Before.slotGeometry,
            "W4 focus must not mutate video layout");
    submitW4(4);
    require(waitUntil([&]() {
                const auto state = fourView.Snapshot();
                return state.presentedSessions.size() == 4 &&
                    state.presentedSessions.front() == w4Sessions[4];
            }), "fifth W4 MediaReady candidate must replace FIFO victim");
    const auto w4After = fourView.Snapshot();
    require(w4After.slots[0].occupant == w4Sessions[4] &&
                w4After.slots[0].slotId == w4Before.slots[0].slotId &&
                w4After.slots[0].bindingGeneration ==
                    w4Before.slots[0].bindingGeneration + 1 &&
                w4After.slotGeometry == w4Before.slotGeometry &&
                w4After.videoPipeline.pipelineEpoch == w4Before.videoPipeline.pipelineEpoch &&
                w4After.audioPipeline.pipelineEpoch == w4Before.audioPipeline.pipelineEpoch,
            "fifth W4 session must reuse exact victim slot without rebuilding shared pipelines");
    for (int index = 1; index < 4; ++index) {
        require(w4After.slots[index] == w4Before.slots[index],
                "three unrelated W4 slot bindings must remain identical");
    }
    const bool w4FocusInherited = waitUntil([&]() {
                const auto state = fourView.Snapshot();
                return state.audibleSessions.size() == 1 &&
                    state.audibleSessions.front() == w4Sessions[4];
            });
    if (!w4FocusInherited) {
        const auto state = fourView.Snapshot();
        const auto incoming = fourView.SessionSnapshot(w4Sessions[4]);
        std::cerr << "W4 focus diagnostic selected="
                  << (state.audioFocus == w4Sessions[4])
                  << " audibleCount=" << state.audibleSessions.size()
                  << " incomingAudible="
                  << (state.audibleSessions.size() == 1 &&
                      state.audibleSessions.front() == w4Sessions[4])
                  << " incomingAudioState="
                  << (incoming && incoming->audioBranch
                        ? static_cast<int>(incoming->audioBranch->state) : -1)
                  << " incomingAudioService="
                  << (incoming && incoming->audioBranch
                        ? incoming->audioBranch->serviceCount : 0)
                  << " incomingAudioQueued="
                  << (incoming && incoming->audioBranch
                        ? incoming->audioBranch->queuedBuffers : 0)
                  << " incomingAudioLastPts="
                  << (incoming && incoming->audioBranch
                        ? incoming->audioBranch->lastPipelinePtsNs : 0)
                  << '\n';
    }
    require(w4FocusInherited, "replacement must inherit victim focus without dual audibility");
    const auto w4Retention = fourView.TakeRetentionRequests();
    if (w4Retention.size() != 1 || w4Retention.front().session != w4Sessions[0]) {
        std::cerr << "W4 expected victim=" << w4Sessions[0].id
                  << " actual oldest=" << w4Before.slots[0].occupant->id;
        for (const auto& request : w4Retention) std::cerr << " retained=" << request.session.id;
        std::cerr << '\n';
    }
    require(w4Retention.size() == 1 && w4Retention.front().session == w4Sessions[0],
            "W4 retention must name only displaced receiver session");
    const auto w4BranchBefore = fourView.SessionSnapshot(w4Sessions[1]);
    const auto w4UnrelatedBefore = fourView.SessionSnapshot(w4Sessions[2]);
    require(w4BranchBefore && w4BranchBefore->videoBranchHandle && w4UnrelatedBefore,
            "W4 branch recovery fixture must expose current branch fences");
    const auto enqueueW4Failure = [&fourView](RuntimeFailureNotification notification) {
        const auto current = fourView.Snapshot();
        notification.lifecycleGeneration = current.lifecycleGeneration;
        notification.presentationClockEpoch = current.videoPipeline.presentationClockEpoch;
        notification.pipelineEpoch = notification.branch
            ? notification.branch->pipelineEpoch
            : ClassifyPresentationFailure(notification.observation).scope ==
                    FailureScope::SharedAudio
                ? current.audioPipeline.pipelineEpoch : current.videoPipeline.pipelineEpoch;
        return fourView.EnqueueFailure(std::move(notification));
    };
    RuntimeFailureNotification w4BranchFailure;
    w4BranchFailure.observation = {FailureSource::BranchParser, MediaKind::Video, false,
                                   "w4-branch-parser"};
    w4BranchFailure.branch = w4BranchBefore->videoBranchHandle;
    require(enqueueW4Failure(w4BranchFailure) && fourView.WaitForRecoveryIdle() &&
                fourView.SessionSnapshot(w4Sessions[1])->videoBranchHandle->branchGeneration ==
                    w4BranchBefore->videoBranchHandle->branchGeneration + 1 &&
                fourView.SessionSnapshot(w4Sessions[2])->videoBranchHandle ==
                    w4UnrelatedBefore->videoBranchHandle,
            "W4 branch recovery must preserve unrelated branch generations");
    const auto w4RecoveryBefore = fourView.Snapshot();
    RuntimeFailureNotification w4SharedVideo;
    w4SharedVideo.observation = {FailureSource::VideoCompositor, MediaKind::Video,
                                 false, "w4-shared-video"};
    require(enqueueW4Failure(w4SharedVideo) && fourView.WaitForRecoveryIdle(),
            "W4 shared-video recovery must complete");
    const auto w4VideoRebound = fourView.Snapshot();
    require(w4VideoRebound.videoPipeline.pipelineEpoch ==
                w4RecoveryBefore.videoPipeline.pipelineEpoch + 1 &&
                w4VideoRebound.audioPipeline.pipelineEpoch ==
                    w4RecoveryBefore.audioPipeline.pipelineEpoch &&
                w4VideoRebound.videoPipeline.presentationClockEpoch ==
                    w4RecoveryBefore.videoPipeline.presentationClockEpoch &&
                w4VideoRebound.slots == w4RecoveryBefore.slots &&
                w4VideoRebound.videoPipeline.branchCount == 4,
            "W4 shared-video rebuild must reattach four current branches without clock change");
    RuntimeFailureNotification w4SharedAudio;
    w4SharedAudio.observation = {FailureSource::AudioMixer, MediaKind::Audio,
                                 false, "w4-shared-audio"};
    require(enqueueW4Failure(w4SharedAudio) && fourView.WaitForRecoveryIdle(),
            "W4 shared-audio recovery must complete");
    const auto w4AudioRebound = fourView.Snapshot();
    require(w4AudioRebound.audioPipeline.pipelineEpoch ==
                w4VideoRebound.audioPipeline.pipelineEpoch + 1 &&
                w4AudioRebound.videoPipeline.pipelineEpoch ==
                    w4VideoRebound.videoPipeline.pipelineEpoch &&
                w4AudioRebound.audioPipeline.branchCount == 4 &&
                w4AudioRebound.audibleSessions.size() <= 1,
            "W4 shared-audio rebuild must preserve video and SingleFocus");
    fourView.Stop();

    HidConcurrentPresentationRuntime nineView;
    auto w9Options = concurrentOptions;
    w9Options.presentationCapacity = 9;
    w9Options.presentationSurfaceWidth = 1440;
    w9Options.presentationSurfaceHeight = 810;
    require(nineView.Start(w9Options), "explicit W9 runtime must start one shared pair");
    std::vector<SessionKey> w9Sessions;
    std::vector<nearcast::media::EncodedMediaDescriptor> w9Video;
    std::vector<nearcast::media::EncodedMediaDescriptor> w9Audio;
    for (int index = 0; index < 10; ++index) {
        const auto name = std::string("w9-") + std::to_string(index);
        const auto session = nineView.OpenReceiverSession(
            nearcast::presentation::ReceiverBinding{"hid", "axent", name, 1,
                                                    "endpoint-" + name}, receiverA);
        require(session.has_value(), "W9 must retain ten independent receiver projections");
        w9Sessions.push_back(*session);
        auto videoDescriptor = hidVideo;
        videoDescriptor.key.sessionId = session->id;
        auto audioDescriptor = hidAudio;
        audioDescriptor.key.sessionId = session->id;
        require(nineView.OpenStream(*session, receiverA, videoDescriptor) &&
                    nineView.OpenStream(*session, receiverA, audioDescriptor),
                "each W9 receiver must prepare video and audio in the shared pair");
        w9Video.push_back(videoDescriptor);
        w9Audio.push_back(audioDescriptor);
    }
    const auto w9Initial = nineView.Snapshot();
    const auto submitW9 = [&](int index) {
        auto frame = safeVideo;
        frame.key = w9Video[index].key;
        frame.data.assign(64U * 64U * 4U, static_cast<std::uint8_t>(index + 1));
        auto sound = firstAudio;
        sound.key = w9Audio[index].key;
        sound.data.assign(480U * 2U * sizeof(float), 0);
        require(nineView.Submit(w9Sessions[index], receiverA,
                                nearcast::media::EncodedMediaKind::Audio, sound) ==
                        HidUnifiedRouteStatus::Routed &&
                    nineView.Submit(w9Sessions[index], receiverA,
                                    nearcast::media::EncodedMediaKind::Video, frame) ==
                        HidUnifiedRouteStatus::Routed,
                "W9 media must enter independent branches");
    };
    for (int index = 0; index < 9; ++index) {
        submitW9(index);
        require(waitUntil([&]() {
            const auto state = nineView.Snapshot();
            return state.presentedSessions.size() == static_cast<std::size_t>(index + 1) &&
                state.slots[index].occupant == w9Sessions[index];
        }), "W9 FIFO fixture must commit each receiver in its expected slot");
    }
    require(waitUntil([&]() {
                const auto state = nineView.Snapshot();
                return state.presentedSessions.size() == 9 &&
                    state.audibleSessions.size() == 1 &&
                    state.videoPipeline.activeBranchCount == 9 &&
                    state.audioPipeline.activeBranchCount == 9;
            }), "W9 must present nine independent branches with one audible");
    const auto w9Before = nineView.Snapshot();
    require(w9Before.presentationCapacity == 9 && w9Before.slots.size() == 9 &&
                w9Before.slotGeometry.size() == 9 &&
                w9Before.videoPipeline.pipelineId == w9Initial.videoPipeline.pipelineId &&
                w9Before.audioPipeline.pipelineId == w9Initial.audioPipeline.pipelineId,
            "W9 must retain one shared pipeline pair and nine stable slots");
    for (int index = 0; index < 9; ++index) {
        const auto& geometry = w9Before.slotGeometry[index];
        const auto state = nineView.SessionSnapshot(w9Sessions[index]);
        require(geometry.width == 480.0 && geometry.height == 270.0 &&
                    geometry.x == static_cast<double>((index % 3) * 480) &&
                    geometry.y == static_cast<double>((index / 3) * 270) &&
                    state && state->videoBranch && state->audioBranch &&
                    state->videoBranch->lastServiceSequence > 0 &&
                    state->audioBranch->lastServiceSequence > 0 &&
                    state->videoBranch->maximumEligibleServiceGap <= 8 &&
                    state->audioBranch->maximumEligibleServiceGap <= 8,
                "nine W9 slots must have deterministic 3x3 geometry and bounded service");
    }
    require(nineView.SetAudioFocus(w9Sessions[8]) && waitUntil([&]() {
                const auto state = nineView.Snapshot();
                return state.audibleSessions.size() == 1 &&
                    state.audibleSessions.front() == w9Sessions[8];
            }) && nineView.Snapshot().slots == w9Before.slots &&
                nineView.Snapshot().slotGeometry == w9Before.slotGeometry,
            "nine ready audio branches must permit SingleFocus without video mutation");
    require(nineView.SetAudioFocus(w9Sessions[0]) && waitUntil([&]() {
                const auto state = nineView.Snapshot();
                return state.audibleSessions.size() == 1 &&
                    state.audibleSessions.front() == w9Sessions[0];
            }), "W9 victim must be focused before replacement");
    std::atomic<bool> keepW9MediaRunning{true};
    std::atomic<std::uint64_t> w9MediaProgress{0};
    std::thread w9MediaLoad([&]() {
        std::uint32_t sequence = 3;
        while (keepW9MediaRunning.load(std::memory_order_acquire)) {
            for (int index = 1; index < 9; ++index) {
                auto frame = safeVideo;
                frame.key = w9Video[index].key;
                frame.seqId = sequence;
                frame.sourceTimestampUs += static_cast<std::uint64_t>(sequence) * 33'333;
                frame.cursor = frame.sourceTimestampUs;
                frame.data.assign(64U * 64U * 4U, static_cast<std::uint8_t>(index + 1));
                auto sound = firstAudio;
                sound.key = w9Audio[index].key;
                sound.seqId = sequence;
                sound.sourceTimestampUs = frame.sourceTimestampUs;
                sound.cursor = sound.sourceTimestampUs;
                sound.data.assign(480U * 2U * sizeof(float), 0);
                if (nineView.Submit(w9Sessions[index], receiverA,
                                    nearcast::media::EncodedMediaKind::Video, frame) ==
                    HidUnifiedRouteStatus::Routed) {
                    w9MediaProgress.fetch_add(1, std::memory_order_relaxed);
                }
                if (nineView.Submit(w9Sessions[index], receiverA,
                                    nearcast::media::EncodedMediaKind::Audio, sound) ==
                    HidUnifiedRouteStatus::Routed) {
                    w9MediaProgress.fetch_add(1, std::memory_order_relaxed);
                }
            }
            ++sequence;
            std::this_thread::sleep_for(std::chrono::milliseconds(33));
        }
    });
    require(waitUntil([&]() { return w9MediaProgress.load() >= 16; }),
            "eight unrelated W9 branches must continue accepting media before cutover");
    const auto w9UnrelatedServiceBefore =
        nineView.SessionSnapshot(w9Sessions[2])->videoBranch->serviceCount;
    const auto w9AudioEventsBeforeReplacement =
        nineView.PipelineEvents(MediaKind::Audio).size();
    submitW9(9);
    require(waitUntil([&]() {
                const auto state = nineView.Snapshot();
                return state.presentedSessions.size() == 9 &&
                    state.presentedSessions.front() == w9Sessions[9];
            }), "tenth W9 MediaReady candidate must replace the FIFO victim");
    const auto w9After = nineView.Snapshot();
    require(w9After.slots[0].occupant == w9Sessions[9] &&
                w9After.slots[0].slotId == w9Before.slots[0].slotId &&
                w9After.slots[0].bindingGeneration ==
                    w9Before.slots[0].bindingGeneration + 1 &&
                w9After.slotGeometry == w9Before.slotGeometry &&
                w9After.videoPipeline.pipelineEpoch == w9Before.videoPipeline.pipelineEpoch &&
                w9After.audioPipeline.pipelineEpoch == w9Before.audioPipeline.pipelineEpoch,
            "tenth W9 session must reuse the exact victim slot without pipeline rebuild");
    for (int index = 1; index < 9; ++index) {
        require(w9After.slots[index] == w9Before.slots[index],
                "eight unrelated W9 slot bindings must remain identical");
    }
    require(waitUntil([&]() {
                const auto state = nineView.Snapshot();
                return state.audibleSessions.size() == 1 &&
                    state.audibleSessions.front() == w9Sessions[9];
            }), "W9 replacement must inherit victim focus without dual audibility");
    const auto w9ReplacementAudioEvents = nineView.PipelineEvents(MediaKind::Audio);
    std::vector<SessionKey> w9AudibleDuringReplacement{w9Sessions[0]};
    std::uint64_t w9VictimMuteSequence = 0;
    std::uint64_t w9CandidateAudibleSequence = 0;
    for (std::size_t index = w9AudioEventsBeforeReplacement;
         index < w9ReplacementAudioEvents.size(); ++index) {
        const auto& event = w9ReplacementAudioEvents[index];
        if (event.kind != ExecutionEventKind::AudioParticipation || !event.audible) {
            continue;
        }
        const auto session = std::find_if(w9Sessions.begin(), w9Sessions.end(),
                                          [&event](const SessionKey& candidate) {
                                              return candidate.id == event.sessionId;
                                          });
        require(session != w9Sessions.end(), "W9 focus event must name a current receiver");
        w9AudibleDuringReplacement.erase(
            std::remove(w9AudibleDuringReplacement.begin(), w9AudibleDuringReplacement.end(),
                        *session), w9AudibleDuringReplacement.end());
        if (*event.audible) w9AudibleDuringReplacement.push_back(*session);
        require(w9AudibleDuringReplacement.size() <= 1,
                "W9 focus handoff must never expose two audible branches");
        if (*session == w9Sessions[0] && !*event.audible) {
            w9VictimMuteSequence = event.mutationSequence;
        }
        if (*session == w9Sessions[9] && *event.audible) {
            w9CandidateAudibleSequence = event.mutationSequence;
        }
    }
    require(w9VictimMuteSequence != 0 && w9CandidateAudibleSequence != 0 &&
                w9VictimMuteSequence < w9CandidateAudibleSequence,
            "W9 focused victim must mute before the tenth receiver becomes audible");
    const auto w9Retention = nineView.TakeRetentionRequests();
    require(w9Retention.size() == 1 && w9Retention.front().session == w9Sessions[0],
            "W9 retention must name only the displaced receiver session");
    require(waitUntil([&]() {
                const auto unrelated = nineView.SessionSnapshot(w9Sessions[2]);
                return unrelated && unrelated->videoBranch &&
                    unrelated->videoBranch->serviceCount > w9UnrelatedServiceBefore;
            }), "W9 cutover must not starve unrelated media service");
    const auto w9BranchBefore = nineView.SessionSnapshot(w9Sessions[1]);
    const auto w9UnrelatedBefore = nineView.SessionSnapshot(w9Sessions[2]);
    require(w9BranchBefore && w9BranchBefore->videoBranchHandle &&
                w9UnrelatedBefore && w9UnrelatedBefore->videoBranchHandle,
            "W9 branch recovery fixture must expose current branch fences");
    const auto enqueueW9Failure = [&nineView](RuntimeFailureNotification notification) {
        const auto current = nineView.Snapshot();
        notification.lifecycleGeneration = current.lifecycleGeneration;
        notification.presentationClockEpoch = current.videoPipeline.presentationClockEpoch;
        notification.pipelineEpoch = notification.branch
            ? notification.branch->pipelineEpoch
            : ClassifyPresentationFailure(notification.observation).scope ==
                    FailureScope::SharedAudio
                ? current.audioPipeline.pipelineEpoch : current.videoPipeline.pipelineEpoch;
        return nineView.EnqueueFailure(std::move(notification));
    };
    RuntimeFailureNotification w9BranchFailure;
    w9BranchFailure.observation = {FailureSource::BranchParser, MediaKind::Video, false,
                                   "w9-branch-parser-under-load"};
    w9BranchFailure.branch = w9BranchBefore->videoBranchHandle;
    require(enqueueW9Failure(w9BranchFailure) && nineView.WaitForRecoveryIdle() &&
                nineView.SessionSnapshot(w9Sessions[1])->videoBranchHandle->branchGeneration ==
                    w9BranchBefore->videoBranchHandle->branchGeneration + 1 &&
                nineView.SessionSnapshot(w9Sessions[2])->videoBranchHandle ==
                    w9UnrelatedBefore->videoBranchHandle,
            "W9 branch recovery under load must preserve eight unrelated generations");
    const auto w9RecoveryBefore = nineView.Snapshot();
    RuntimeFailureNotification w9SharedVideo;
    w9SharedVideo.observation = {FailureSource::VideoCompositor, MediaKind::Video, false,
                                 "w9-shared-video-under-load"};
    require(enqueueW9Failure(w9SharedVideo) && nineView.WaitForRecoveryIdle(),
            "W9 shared-video recovery must complete under continuous media load");
    const auto w9VideoRebound = nineView.Snapshot();
    const auto w9VideoRecoveryEvents = nineView.RecoveryEvents();
    require(w9VideoRebound.videoPipeline.pipelineEpoch ==
                w9RecoveryBefore.videoPipeline.pipelineEpoch + 1 &&
                w9VideoRebound.audioPipeline.pipelineEpoch ==
                    w9RecoveryBefore.audioPipeline.pipelineEpoch &&
                w9VideoRebound.videoPipeline.presentationClockEpoch ==
                    w9RecoveryBefore.videoPipeline.presentationClockEpoch &&
                w9VideoRebound.slots == w9RecoveryBefore.slots &&
                w9VideoRebound.videoPipeline.branchCount == 9 &&
                std::any_of(w9VideoRecoveryEvents.begin(), w9VideoRecoveryEvents.end(),
                            [](const RecoveryEvent& event) {
                                return event.scope == FailureScope::SharedVideo &&
                                    event.phase == RecoveryPhase::Completed &&
                                    event.branchReattachCount == 9;
                            }),
            "W9 shared-video recovery must reattach nine branches without clock change");
    RuntimeFailureNotification w9SharedAudio;
    w9SharedAudio.observation = {FailureSource::AudioMixer, MediaKind::Audio, false,
                                 "w9-shared-audio-under-load"};
    require(enqueueW9Failure(w9SharedAudio) && nineView.WaitForRecoveryIdle(),
            "W9 shared-audio recovery must complete under continuous media load");
    const auto w9AudioRebound = nineView.Snapshot();
    const auto w9AudioRecoveryEvents = nineView.RecoveryEvents();
    require(w9AudioRebound.audioPipeline.pipelineEpoch ==
                w9VideoRebound.audioPipeline.pipelineEpoch + 1 &&
                w9AudioRebound.videoPipeline.pipelineEpoch ==
                    w9VideoRebound.videoPipeline.pipelineEpoch &&
                w9AudioRebound.audioPipeline.branchCount == 9 &&
                w9AudioRebound.audibleSessions.size() <= 1 &&
                std::any_of(w9AudioRecoveryEvents.begin(), w9AudioRecoveryEvents.end(),
                            [](const RecoveryEvent& event) {
                                return event.scope == FailureScope::SharedAudio &&
                                    event.phase == RecoveryPhase::Completed &&
                                    event.branchReattachCount == 9;
                            }),
            "W9 shared-audio recovery must preserve video and SingleFocus");
    const auto w9RebuiltServiceBaseline =
        nineView.SessionSnapshot(w9Sessions[2])->videoBranch->serviceCount;
    const bool w9UnrelatedAdvanced = waitUntil([&]() {
                const auto unrelated = nineView.SessionSnapshot(w9Sessions[2]);
                return unrelated && unrelated->videoBranch &&
                    unrelated->videoBranch->serviceCount > w9RebuiltServiceBaseline;
            });
    if (!w9UnrelatedAdvanced) {
        const auto unrelated = nineView.SessionSnapshot(w9Sessions[2]);
        std::cerr << "W9 load diagnostic routed=" << w9MediaProgress.load()
                  << " beforeService=" << w9UnrelatedServiceBefore
                  << " rebuiltBaseline=" << w9RebuiltServiceBaseline
                  << " afterService=" << (unrelated && unrelated->videoBranch
                        ? unrelated->videoBranch->serviceCount : 0)
                  << " branchState=" << (unrelated && unrelated->videoBranch
                        ? static_cast<int>(unrelated->videoBranch->state) : -1)
                  << " queue=" << (unrelated && unrelated->videoBranch
                        ? unrelated->videoBranch->queuedBuffers : 0)
                  << " beforeEpoch=" << w9Before.videoPipeline.pipelineEpoch
                  << " afterEpoch=" << nineView.Snapshot().videoPipeline.pipelineEpoch << '\n';
        for (int index = 1; index < 10; ++index) {
            const auto current = nineView.SessionSnapshot(w9Sessions[index]);
            std::cerr << "W9 branch " << index << " state="
                      << (current && current->videoBranch
                              ? static_cast<int>(current->videoBranch->state) : -1)
                      << " queue=" << (current && current->videoBranch
                              ? current->videoBranch->queuedBuffers : 0)
                      << " service=" << (current && current->videoBranch
                              ? current->videoBranch->serviceCount : 0) << '\n';
        }
    }
    require(w9UnrelatedAdvanced,
            "W9 control and recovery must not starve unrelated media service");
    keepW9MediaRunning.store(false, std::memory_order_release);
    w9MediaLoad.join();
    const auto w9ClockBefore = nineView.Snapshot();
    RuntimeFailureNotification w9CommonClockLost;
    w9CommonClockLost.observation = {FailureSource::ClockLost, MediaKind::Video, true,
                                     "w9-common-clock-invalid"};
    require(enqueueW9Failure(w9CommonClockLost) && nineView.WaitForRecoveryIdle(),
            "W9 common-clock replacement must complete with nine current branches");
    const auto w9ClockAfter = nineView.Snapshot();
    bool w9MappersRenewed = true;
    for (int index = 1; index < 10; ++index) {
        const auto current = nineView.SessionSnapshot(w9Sessions[index]);
        w9MappersRenewed = w9MappersRenewed && current &&
            current->model.clockRenewalGeneration == 1;
    }
    const auto w9RecoveryEvents = nineView.RecoveryEvents();
    require(w9ClockAfter.videoPipeline.presentationClockEpoch !=
                w9ClockBefore.videoPipeline.presentationClockEpoch &&
                w9ClockAfter.videoPipeline.presentationClockEpoch ==
                    w9ClockAfter.audioPipeline.presentationClockEpoch &&
                w9ClockAfter.videoPipeline.pipelineEpoch ==
                    w9ClockBefore.videoPipeline.pipelineEpoch + 1 &&
                w9ClockAfter.audioPipeline.pipelineEpoch ==
                    w9ClockBefore.audioPipeline.pipelineEpoch + 1 &&
                w9ClockAfter.slots == w9ClockBefore.slots && w9MappersRenewed &&
                std::any_of(w9RecoveryEvents.begin(), w9RecoveryEvents.end(),
                            [](const RecoveryEvent& event) {
                                return event.scope == FailureScope::PresentationClock &&
                                    event.phase == RecoveryPhase::Completed &&
                                    event.branchReattachCount == 18;
                            }),
            "W9 common clock must renew nine current mappers and both shared domains");
    nineView.Stop();

    HidConcurrentPresentationRuntime sixteenView;
    auto w16Options = concurrentOptions;
    w16Options.presentationCapacity = 16;
    w16Options.presentationSurfaceWidth = 1920;
    w16Options.presentationSurfaceHeight = 1080;
    require(sixteenView.Start(w16Options), "explicit W16 runtime must start one shared pair");
    std::vector<SessionKey> w16Sessions;
    std::vector<nearcast::media::EncodedMediaDescriptor> w16Video;
    std::vector<nearcast::media::EncodedMediaDescriptor> w16Audio;
    for (int index = 0; index < 17; ++index) {
        const auto name = std::string("w16-") + std::to_string(index);
        const auto session = sixteenView.OpenReceiverSession(
            nearcast::presentation::ReceiverBinding{"hid", "axent", name, 1,
                                                    "endpoint-" + name}, receiverA);
        require(session.has_value(), "W16 must retain seventeen receiver projections");
        w16Sessions.push_back(*session);
        auto videoDescriptor = hidVideo;
        videoDescriptor.key.sessionId = session->id;
        auto audioDescriptor = hidAudio;
        audioDescriptor.key.sessionId = session->id;
        require(sixteenView.OpenStream(*session, receiverA, videoDescriptor) &&
                    sixteenView.OpenStream(*session, receiverA, audioDescriptor),
                "W16 receiver must prepare independent streams in the shared pair");
        w16Video.push_back(videoDescriptor);
        w16Audio.push_back(audioDescriptor);
    }
    const auto w16Initial = sixteenView.Snapshot();
    const auto submitW16 = [&](int index) {
        auto frame = safeVideo;
        frame.key = w16Video[index].key;
        frame.data.assign(64U * 64U * 4U, static_cast<std::uint8_t>(index + 1));
        auto sound = firstAudio;
        sound.key = w16Audio[index].key;
        sound.data.assign(480U * 2U * sizeof(float), 0);
        require(sixteenView.Submit(w16Sessions[index], receiverA,
                                  nearcast::media::EncodedMediaKind::Audio, sound) ==
                        HidUnifiedRouteStatus::Routed &&
                    sixteenView.Submit(w16Sessions[index], receiverA,
                                      nearcast::media::EncodedMediaKind::Video, frame) ==
                        HidUnifiedRouteStatus::Routed,
                "W16 media must enter independent branches");
    };
    for (int index = 0; index < 16; ++index) {
        submitW16(index);
        require(waitUntil([&]() {
            const auto state = sixteenView.Snapshot();
            return state.presentedSessions.size() == static_cast<std::size_t>(index + 1) &&
                state.slots[index].occupant == w16Sessions[index];
        }), "W16 FIFO fixture must commit each receiver in its expected slot");
    }
    require(waitUntil([&]() {
                const auto state = sixteenView.Snapshot();
                return state.presentedSessions.size() == 16 &&
                    state.videoPipeline.activeBranchCount == 16 &&
                    state.audioPipeline.activeBranchCount == 16 &&
                    state.audibleSessions.size() == 1;
            }), "W16 must present sixteen branches with only one audible");
    const auto w16Before = sixteenView.Snapshot();
    require(w16Before.slots.size() == 16 && w16Before.slotGeometry.size() == 16 &&
                w16Before.videoPipeline.pipelineId == w16Initial.videoPipeline.pipelineId &&
                w16Before.audioPipeline.pipelineId == w16Initial.audioPipeline.pipelineId,
            "W16 must use one shared pipeline pair and sixteen stable slots");
    for (int index = 0; index < 16; ++index) {
        const auto& geometry = w16Before.slotGeometry[index];
        const auto state = sixteenView.SessionSnapshot(w16Sessions[index]);
        require(geometry.width == 480.0 && geometry.height == 270.0 &&
                    geometry.x == static_cast<double>((index % 4) * 480) &&
                    geometry.y == static_cast<double>((index / 4) * 270) &&
                    state && state->videoBranch && state->audioBranch &&
                    state->videoBranch->lastServiceSequence > 0 &&
                    state->audioBranch->lastServiceSequence > 0 &&
                    state->videoBranch->maximumEligibleServiceGap <= 15 &&
                    state->audioBranch->maximumEligibleServiceGap <= 15,
                "W16 4x4 geometry and both feeder domains must remain bounded");
    }
    require(sixteenView.SetAudioFocus(w16Sessions[15]) && waitUntil([&]() {
                const auto state = sixteenView.Snapshot();
                return state.audibleSessions.size() == 1 &&
                    state.audibleSessions.front() == w16Sessions[15];
            }) && sixteenView.Snapshot().slots == w16Before.slots &&
                sixteenView.Snapshot().slotGeometry == w16Before.slotGeometry,
            "W16 focus change must not mutate video slots");
    require(sixteenView.SetAudioFocus(w16Sessions[0]) && waitUntil([&]() {
                const auto state = sixteenView.Snapshot();
                return state.audibleSessions.size() == 1 &&
                    state.audibleSessions.front() == w16Sessions[0];
            }), "W16 victim must be focused before replacement");
    std::atomic<bool> keepW16MediaRunning{true};
    std::atomic<std::uint64_t> w16MediaProgress{0};
    std::thread w16MediaLoad([&]() {
        std::uint32_t sequence = 3;
        while (keepW16MediaRunning.load(std::memory_order_acquire)) {
            for (int index = 1; index < 16; ++index) {
                auto frame = safeVideo;
                frame.key = w16Video[index].key;
                frame.seqId = sequence;
                frame.sourceTimestampUs += static_cast<std::uint64_t>(sequence) * 33'333;
                frame.cursor = frame.sourceTimestampUs;
                frame.data.assign(64U * 64U * 4U, static_cast<std::uint8_t>(index + 1));
                auto sound = firstAudio;
                sound.key = w16Audio[index].key;
                sound.seqId = sequence;
                sound.sourceTimestampUs = frame.sourceTimestampUs;
                sound.cursor = sound.sourceTimestampUs;
                sound.data.assign(480U * 2U * sizeof(float), 0);
                if (sixteenView.Submit(w16Sessions[index], receiverA,
                                       nearcast::media::EncodedMediaKind::Video, frame) ==
                    HidUnifiedRouteStatus::Routed) {
                    w16MediaProgress.fetch_add(1, std::memory_order_relaxed);
                }
                if (sixteenView.Submit(w16Sessions[index], receiverA,
                                       nearcast::media::EncodedMediaKind::Audio, sound) ==
                    HidUnifiedRouteStatus::Routed) {
                    w16MediaProgress.fetch_add(1, std::memory_order_relaxed);
                }
            }
            ++sequence;
            std::this_thread::sleep_for(std::chrono::milliseconds(33));
        }
    });
    require(waitUntil([&]() { return w16MediaProgress.load() >= 30; }),
            "fifteen unrelated W16 branches must accept media before cutover");
    const auto w16ServiceBefore =
        sixteenView.SessionSnapshot(w16Sessions[2])->videoBranch->serviceCount;
    const auto w16AudioEventIndex = sixteenView.PipelineEvents(MediaKind::Audio).size();
    submitW16(16);
    require(waitUntil([&]() {
                const auto state = sixteenView.Snapshot();
                return state.presentedSessions.size() == 16 &&
                    state.presentedSessions.front() == w16Sessions[16] &&
                    state.audibleSessions.size() == 1 &&
                    state.audibleSessions.front() == w16Sessions[16];
            }), "seventeenth W16 MediaReady candidate must replace focused FIFO victim");
    const auto w16After = sixteenView.Snapshot();
    require(w16After.slots[0].occupant == w16Sessions[16] &&
                w16After.slots[0].slotId == w16Before.slots[0].slotId &&
                w16After.slots[0].bindingGeneration ==
                    w16Before.slots[0].bindingGeneration + 1 &&
                w16After.slotGeometry == w16Before.slotGeometry &&
                w16After.videoPipeline.pipelineEpoch == w16Before.videoPipeline.pipelineEpoch &&
                w16After.audioPipeline.pipelineEpoch == w16Before.audioPipeline.pipelineEpoch,
            "W16 candidate must reuse exact victim slot without rebuilding shared pair");
    for (int index = 1; index < 16; ++index) {
        require(w16After.slots[index] == w16Before.slots[index],
                "fifteen unrelated W16 slot bindings must remain unchanged");
    }
    const auto w16AudioEvents = sixteenView.PipelineEvents(MediaKind::Audio);
    std::vector<std::string> w16AudibleDuringReplacement{w16Sessions[0].id};
    std::uint64_t victimMute = 0;
    std::uint64_t candidateAudible = 0;
    for (std::size_t index = w16AudioEventIndex; index < w16AudioEvents.size(); ++index) {
        const auto& event = w16AudioEvents[index];
        if (event.kind != ExecutionEventKind::AudioParticipation || !event.audible) continue;
        w16AudibleDuringReplacement.erase(
            std::remove(w16AudibleDuringReplacement.begin(),
                        w16AudibleDuringReplacement.end(), event.sessionId),
            w16AudibleDuringReplacement.end());
        if (*event.audible) w16AudibleDuringReplacement.push_back(event.sessionId);
        require(w16AudibleDuringReplacement.size() <= 1,
                "W16 focus handoff must never expose two audible branches");
        if (event.sessionId == w16Sessions[0].id && !*event.audible)
            victimMute = event.mutationSequence;
        if (event.sessionId == w16Sessions[16].id && *event.audible)
            candidateAudible = event.mutationSequence;
    }
    require(victimMute != 0 && candidateAudible != 0 && victimMute < candidateAudible,
            "W16 focused victim must mute before candidate becomes audible");
    const auto w16Retention = sixteenView.TakeRetentionRequests();
    require(w16Retention.size() == 1 && w16Retention.front().session == w16Sessions[0],
            "W16 retention must name only displaced receiver");
    require(waitUntil([&]() {
                const auto state = sixteenView.SessionSnapshot(w16Sessions[2]);
                return state && state->videoBranch &&
                    state->videoBranch->serviceCount > w16ServiceBefore;
            }), "W16 cutover must not starve unrelated media service");
    const auto enqueueW16Failure = [&sixteenView](RuntimeFailureNotification notification) {
        const auto current = sixteenView.Snapshot();
        notification.lifecycleGeneration = current.lifecycleGeneration;
        notification.presentationClockEpoch = current.videoPipeline.presentationClockEpoch;
        notification.pipelineEpoch = notification.branch
            ? notification.branch->pipelineEpoch
            : ClassifyPresentationFailure(notification.observation).scope ==
                    FailureScope::SharedAudio
                ? current.audioPipeline.pipelineEpoch : current.videoPipeline.pipelineEpoch;
        return sixteenView.EnqueueFailure(std::move(notification));
    };
    const auto branchBefore = sixteenView.SessionSnapshot(w16Sessions[1]);
    const auto unrelatedBefore = sixteenView.SessionSnapshot(w16Sessions[2]);
    require(branchBefore && branchBefore->videoBranchHandle && unrelatedBefore &&
                unrelatedBefore->videoBranchHandle,
            "W16 branch recovery needs current generation fences");
    RuntimeFailureNotification w16BranchFailure;
    w16BranchFailure.observation = {FailureSource::BranchParser, MediaKind::Video, false,
                                    "w16-branch-parser-under-load"};
    w16BranchFailure.branch = branchBefore->videoBranchHandle;
    require(enqueueW16Failure(w16BranchFailure) && sixteenView.WaitForRecoveryIdle() &&
                sixteenView.SessionSnapshot(w16Sessions[1])->videoBranchHandle->branchGeneration ==
                    branchBefore->videoBranchHandle->branchGeneration + 1 &&
                sixteenView.SessionSnapshot(w16Sessions[2])->videoBranchHandle ==
                    unrelatedBefore->videoBranchHandle,
            "W16 branch recovery must preserve fifteen unrelated generations");
    const auto recoveryBefore = sixteenView.Snapshot();
    RuntimeFailureNotification w16SharedVideo;
    w16SharedVideo.observation = {FailureSource::VideoCompositor, MediaKind::Video, false,
                                  "w16-shared-video-under-load"};
    require(enqueueW16Failure(w16SharedVideo) && sixteenView.WaitForRecoveryIdle(),
            "W16 shared video must recover under media load");
    const auto videoRebound = sixteenView.Snapshot();
    const auto w16VideoRecoveryEvents = sixteenView.RecoveryEvents();
    require(videoRebound.videoPipeline.pipelineEpoch == recoveryBefore.videoPipeline.pipelineEpoch + 1 &&
                videoRebound.audioPipeline.pipelineEpoch == recoveryBefore.audioPipeline.pipelineEpoch &&
                videoRebound.videoPipeline.presentationClockEpoch ==
                    recoveryBefore.videoPipeline.presentationClockEpoch &&
                videoRebound.slots == recoveryBefore.slots &&
                videoRebound.videoPipeline.branchCount == 16 &&
                std::any_of(w16VideoRecoveryEvents.begin(), w16VideoRecoveryEvents.end(), [](const RecoveryEvent& event) {
                    return event.scope == FailureScope::SharedVideo &&
                        event.phase == RecoveryPhase::Completed &&
                        event.branchReattachCount == 16;
                }), "W16 video recovery must reattach sixteen branches only");
    RuntimeFailureNotification w16SharedAudio;
    w16SharedAudio.observation = {FailureSource::AudioMixer, MediaKind::Audio, false,
                                  "w16-shared-audio-under-load"};
    require(enqueueW16Failure(w16SharedAudio) && sixteenView.WaitForRecoveryIdle(),
            "W16 shared audio must recover under media load");
    const auto audioRebound = sixteenView.Snapshot();
    const auto w16AudioRecoveryEvents = sixteenView.RecoveryEvents();
    require(audioRebound.audioPipeline.pipelineEpoch == videoRebound.audioPipeline.pipelineEpoch + 1 &&
                audioRebound.videoPipeline.pipelineEpoch == videoRebound.videoPipeline.pipelineEpoch &&
                audioRebound.audioPipeline.branchCount == 16 &&
                audioRebound.audibleSessions.size() <= 1 &&
                std::any_of(w16AudioRecoveryEvents.begin(), w16AudioRecoveryEvents.end(), [](const RecoveryEvent& event) {
                    return event.scope == FailureScope::SharedAudio &&
                        event.phase == RecoveryPhase::Completed &&
                        event.branchReattachCount == 16;
                }), "W16 audio recovery must preserve video and SingleFocus");
    const auto serviceAfterRecovery =
        sixteenView.SessionSnapshot(w16Sessions[2])->videoBranch->serviceCount;
    require(waitUntil([&]() {
                const auto state = sixteenView.SessionSnapshot(w16Sessions[2]);
                return state && state->videoBranch &&
                    state->videoBranch->serviceCount > serviceAfterRecovery;
            }), "W16 control and recovery must not starve unrelated media");
    keepW16MediaRunning.store(false, std::memory_order_release);
    w16MediaLoad.join();
    const auto clockBefore = sixteenView.Snapshot();
    RuntimeFailureNotification w16ClockLost;
    w16ClockLost.observation = {FailureSource::ClockLost, MediaKind::Video, true,
                                "w16-common-clock-invalid"};
    require(enqueueW16Failure(w16ClockLost) && sixteenView.WaitForRecoveryIdle(),
            "W16 common clock replacement must complete");
    const auto clockAfter = sixteenView.Snapshot();
    bool renewed = true;
    for (int index = 1; index < 17; ++index) {
        const auto state = sixteenView.SessionSnapshot(w16Sessions[index]);
        renewed = renewed && state && state->model.clockRenewalGeneration == 1;
    }
    const auto clockEvents = sixteenView.RecoveryEvents();
    require(clockAfter.videoPipeline.presentationClockEpoch !=
                clockBefore.videoPipeline.presentationClockEpoch &&
                clockAfter.videoPipeline.presentationClockEpoch ==
                    clockAfter.audioPipeline.presentationClockEpoch &&
                clockAfter.videoPipeline.pipelineEpoch == clockBefore.videoPipeline.pipelineEpoch + 1 &&
                clockAfter.audioPipeline.pipelineEpoch == clockBefore.audioPipeline.pipelineEpoch + 1 &&
                clockAfter.slots == clockBefore.slots && renewed &&
                std::any_of(clockEvents.begin(), clockEvents.end(), [](const RecoveryEvent& event) {
                    return event.scope == FailureScope::PresentationClock &&
                        event.phase == RecoveryPhase::Completed &&
                        event.branchReattachCount == 32;
                }), "W16 common clock must renew sixteen mappers and both shared domains");
    sixteenView.Stop();
}

void verifyFeederFairness(int capacity)
{
    PresentationClockDomainWinGst clock;
    require(clock.Start(), "capacity feeder fixture must start one common clock");
    VideoPresentationPipeline video;
    VideoPipelineConfig videoConfig;
    videoConfig.outputMode = PresentationOutputMode::SyntheticTest;
    videoConfig.syntheticWidth = 64;
    videoConfig.syntheticHeight = 64;
    videoConfig.ingressBufferCapacity = 32;
    videoConfig.ingressByteCapacity = 8U * 1024U * 1024U;
    AudioPresentationPipeline audio;
    AudioPipelineConfig audioConfig;
    audioConfig.outputMode = PresentationOutputMode::SyntheticTest;
    audioConfig.ingressBufferCapacity = 32;
    audioConfig.ingressByteCapacity = 2U * 1024U * 1024U;
    require(video.Start(clock, videoConfig) && audio.Start(clock, audioConfig),
            "capacity feeder fixture must share one pipeline per media domain");
    std::vector<PresentationBranchHandle> videoBranches;
    std::vector<PresentationBranchHandle> audioBranches;
    for (int index = 0; index < capacity; ++index) {
        const SessionKey session{"fair-" + std::to_string(capacity) + "-" +
                                     std::to_string(index), 1};
        auto videoBranch = video.PrepareSyntheticBranch(session, 1, index + 1).get();
        auto audioBranch = audio.PrepareSyntheticBranch(session, 1, index + 1).get();
        require(videoBranch.accepted && videoBranch.handle && audioBranch.accepted &&
                    audioBranch.handle && video.Prime(*videoBranch.handle).get() &&
                    audio.Prime(*audioBranch.handle).get(),
                "capacity feeder must prepare eligible branches in both media domains");
        videoBranches.push_back(*videoBranch.handle);
        audioBranches.push_back(*audioBranch.handle);
    }
    for (int index = 0; index < capacity; ++index) {
        const auto target = targetAt(clock.Snapshot(), 250'000'000ULL, 10'000'000ULL);
        require(video.Submit(videoBranches[index], videoSample(target)).status ==
                    IngressSubmitStatus::Submitted &&
                audio.Submit(audioBranches[index], audioSample(target)).status ==
                    IngressSubmitStatus::Submitted,
                "capacity feeder branches must receive a boundary sample before activation");
    }
    require(waitUntil([&]() {
                for (int index = 0; index < capacity; ++index) {
                    const auto v = video.Branch(videoBranches[index]);
                    const auto a = audio.Branch(audioBranches[index]);
                    if (!v || !a || v->state != BranchLifecycleState::Ready ||
                        a->state != BranchLifecycleState::Ready) return false;
                }
                return true;
            }), "capacity feeder branches must become Ready before activation");
    for (int index = 0; index < capacity; ++index) {
        require(video.Activate(videoBranches[index]).get() &&
                    audio.Activate(audioBranches[index]).get(),
                "capacity feeder branches must enter Active before sustained service");
    }
    for (int round = 0; round < 8; ++round) {
        for (int index = 0; index < capacity; ++index) {
            const auto target = targetAt(clock.Snapshot(),
                250'000'000ULL + static_cast<std::uint64_t>(round) * 35'000'000ULL,
                10'000'000ULL);
            require(video.Submit(videoBranches[index], videoSample(target)).status ==
                        IngressSubmitStatus::Submitted &&
                    audio.Submit(audioBranches[index], audioSample(target)).status ==
                        IngressSubmitStatus::Submitted,
                    "all capacity branches must accept queued media in each feeder domain");
        }
    }
    const bool allServiced = waitUntil([&]() {
                for (int index = 0; index < capacity; ++index) {
                    const auto v = video.Branch(videoBranches[index]);
                    const auto a = audio.Branch(audioBranches[index]);
                    if (!v || !a || v->serviceCount < 9 || a->serviceCount < 9) return false;
                }
                return true;
            });
    if (!allServiced) {
        for (int index = 0; index < capacity; ++index) {
            const auto v = video.Branch(videoBranches[index]);
            const auto a = audio.Branch(audioBranches[index]);
            std::cerr << "capacity " << capacity << " feeder " << index << " video="
                      << (v ? v->serviceCount : 0) << "/" << (v ? v->queuedBuffers : 0)
                      << " audio=" << (a ? a->serviceCount : 0) << "/"
                      << (a ? a->queuedBuffers : 0) << '\n';
        }
    }
    require(allServiced, "video and audio feeder domains must service every queued branch");
    for (int index = 0; index < capacity; ++index) {
        const auto v = video.Branch(videoBranches[index]);
        const auto a = audio.Branch(audioBranches[index]);
        require(v->lastServiceSequence > 0 && a->lastServiceSequence > 0 &&
                    v->maximumEligibleServiceGap <= static_cast<std::uint64_t>(capacity - 1) &&
                    a->maximumEligibleServiceGap <= static_cast<std::uint64_t>(capacity - 1),
                "continuously eligible branches must wait at most capacity-minus-one services");
    }
    const auto blockedVideo = video.RebuildBranch(videoBranches[0]).get();
    const auto blockedAudio = audio.RebuildBranch(audioBranches[0]).get();
    require(blockedVideo.accepted && blockedVideo.handle && blockedAudio.accepted &&
                blockedAudio.handle,
            "backpressure fixture must rebuild one branch while others stay active");
    videoBranches[0] = *blockedVideo.handle;
    audioBranches[0] = *blockedAudio.handle;
    // Ready branches accept ingress but are not eligible for feeder service until
    // activation. Prime each rebuilt branch with one boundary sample and wait for
    // Ready before filling its queue; racing an active Priming feeder made the
    // fixture depend on the relative speed of the producer and CI worker.
    const auto boundaryTarget = targetAt(clock.Snapshot(), 600'000'000ULL, 10'000'000ULL);
    require(video.Submit(videoBranches[0], videoSample(boundaryTarget)).status ==
                IngressSubmitStatus::Submitted &&
            audio.Submit(audioBranches[0], audioSample(boundaryTarget)).status ==
                IngressSubmitStatus::Submitted,
            "rebuilt branches must accept a boundary sample");
    require(waitUntil([&]() {
                const auto v = video.Branch(videoBranches[0]);
                const auto a = audio.Branch(audioBranches[0]);
                return v && a && v->state == BranchLifecycleState::Ready &&
                    a->state == BranchLifecycleState::Ready;
            }), "rebuilt branches must reach Ready before the backpressure fixture");
    bool videoWouldBlock = false;
    bool audioWouldBlock = false;
    for (int index = 0; index < 2048 && !(videoWouldBlock && audioWouldBlock); ++index) {
        const auto target = targetAt(clock.Snapshot(),
            600'000'000ULL + static_cast<std::uint64_t>(index) * 35'000'000ULL,
            10'000'000ULL);
        if (!videoWouldBlock) {
            videoWouldBlock = video.Submit(videoBranches[0], videoSample(target)).status ==
                IngressSubmitStatus::WouldBlock;
        }
        if (!audioWouldBlock) {
            audioWouldBlock = audio.Submit(audioBranches[0], audioSample(target)).status ==
                IngressSubmitStatus::WouldBlock;
        }
    }
    if (!videoWouldBlock || !audioWouldBlock) {
        const auto v = video.Branch(videoBranches[0]);
        const auto a = audio.Branch(audioBranches[0]);
        std::cerr << "capacity " << capacity << " backpressure videoWouldBlock=" << videoWouldBlock
                  << " audioWouldBlock=" << audioWouldBlock << " video="
                  << (v ? v->serviceCount : 0) << "/" << (v ? v->queuedBuffers : 0)
                  << " audio=" << (a ? a->serviceCount : 0) << "/"
                  << (a ? a->queuedBuffers : 0) << '\n';
    }
    require(videoWouldBlock && audioWouldBlock &&
                video.Branch(videoBranches[0])->wouldBlockCount > 0 &&
                audio.Branch(audioBranches[0])->wouldBlockCount > 0,
            "one branch must expose bounded WouldBlock in both media domains");
    std::vector<std::uint64_t> healthyVideoBefore;
    std::vector<std::uint64_t> healthyAudioBefore;
    for (int index = 1; index < capacity; ++index) {
        healthyVideoBefore.push_back(video.Branch(videoBranches[index])->serviceCount);
        healthyAudioBefore.push_back(audio.Branch(audioBranches[index])->serviceCount);
        const auto target = targetAt(clock.Snapshot(),
            750'000'000ULL + static_cast<std::uint64_t>(index) * 35'000'000ULL,
            10'000'000ULL);
        require(video.Submit(videoBranches[index], videoSample(target)).status ==
                    IngressSubmitStatus::Submitted &&
                audio.Submit(audioBranches[index], audioSample(target)).status ==
                    IngressSubmitStatus::Submitted,
                "healthy branches must accept ingress beside a full branch");
    }
    require(waitUntil([&]() {
                for (int index = 1; index < capacity; ++index) {
                    const auto v = video.Branch(videoBranches[index]);
                    const auto a = audio.Branch(audioBranches[index]);
                    if (!v || !a || v->serviceCount <= healthyVideoBefore[index - 1] ||
                        a->serviceCount <= healthyAudioBefore[index - 1]) return false;
                }
                return true;
            }), "a WouldBlocked branch must not starve any healthy branch in either feeder");
    audio.Stop();
    video.Stop();
    clock.Stop();
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    std::wstring runtimeRoot;
    if (argc >= 2 && argv[1] != nullptr) {
        runtimeRoot = argv[1];
    }

    RuntimeConfig config;
    if (!runtimeRoot.empty()) {
        const std::filesystem::path root(runtimeRoot);
        const auto registry =
            std::filesystem::temp_directory_path() /
            (L"nearcast-unified-foundation-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
             std::to_wstring(GetTickCount64()) + L".bin");
        config.runtimeBinDirectory = utf8((root / L"bin").wstring());
        config.pluginPath = utf8((root / L"lib" / L"gstreamer-1.0").wstring());
        config.pluginSystemPath = config.pluginPath;
        config.pluginScanner =
            utf8((root / L"libexec" / L"gstreamer-1.0" / L"gst-plugin-scanner.exe").wstring());
        config.registryPath = utf8(registry.wstring());
    }

    if (!ConfigureGStreamerRuntime(config)) {
        const auto& report = LastGStreamerProbe();
        if (report.state == RuntimeState::BuildDisabled) {
            verifyUnavailableBuild();
            std::cout << "Unified Windows execution foundation unavailable profile "
                         "passed\n";
            return 0;
        }
        std::cerr << "runtime initialization failed: " << report.failureReason << '\n';
        return 1;
    }

    if (argc > 2 && std::wstring(argv[2]) == L"--audio-policy-only") {
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        auto* tracer=GST_TRACER(g_object_new(layout_tracer_get_type(),nullptr));
        gst_object_ref_sink(tracer);gst_object_unref(tracer);
#endif
        verifyMixedAudioGain();
        verifyRuntimeAudioPolicies();
        std::cout << "Real audio policy/gain/runtime tests passed\n";
        return 0;
    }
    if (argc > 2 && std::wstring(argv[2]) == L"--compact-preview-only") {
        verifyCompactPreviewCanvas();
        std::cout << "Compact centered preview compositor pixels passed\n";
        return 0;
    }
    if (argc > 2 && std::wstring(argv[2]) == L"--adaptive-runtime-canvas-only") {
        verifyAdaptiveRuntimeCanvasAspect();
        std::cout << "Adaptive runtime canvas aspect and bounded growth passed\n";
        return 0;
    }
    if (argc > 2 && std::wstring(argv[2]) == L"--adaptive-canvas-only") {
        verifyAdaptiveCanvasReconfiguration();
        std::cout << "Adaptive canvas compositor pixels passed\n";
        return 0;
    }
    if (argc > 2 && std::wstring(argv[2]) == L"--native-window-only") {
        verifyNativeWindowAdmission();
        return 0;
    }
    if (argc > 2 && std::wstring(argv[2]) == L"--fixed-layout-only") {
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        auto* tracer = GST_TRACER(g_object_new(layout_tracer_get_type(), nullptr));
        gst_object_ref_sink(tracer);
        gst_object_unref(tracer);
#endif
        verifyFixedTwoViewLayout();
        return 0;
    }
    if (argc > 2 && std::wstring(argv[2]) == L"--auto-layout-only") {
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        auto* tracer=GST_TRACER(g_object_new(layout_tracer_get_type(),nullptr));
        gst_object_ref_sink(tracer);gst_object_unref(tracer);
#endif
        verifyFixedTwoViewLayout(true);
        return 0;
    }
    HidConcurrentPresentationRuntime nineViewCapacity;
    HidUnifiedPresentationOptions nineViewOptions;
    nineViewOptions.outputMode = PresentationOutputMode::SyntheticTest;
    nineViewOptions.enableAudio = true;
    nineViewOptions.presentationCapacity = 9;
    require(nineViewCapacity.Start(nineViewOptions),
            "the explicit non-default W9 control must start capacity nine");
    nineViewCapacity.Stop();

    HidConcurrentPresentationRuntime sixteenViewCapacity;
    auto sixteenViewOptions = nineViewOptions;
    sixteenViewOptions.presentationCapacity = 16;
    require(sixteenViewCapacity.Start(sixteenViewOptions),
            "the explicit non-default W16 characterization must start capacity sixteen");
    sixteenViewCapacity.Stop();

    verifySingleViewCanvas();
    verifyAdaptiveCanvasReconfiguration();
    verifyExecutionFoundation();
    verifyFixedTwoViewLayout();
    verifyFixedTwoViewLayout(true);
    verifyFeederFairness(4);
    verifyFeederFairness(9);
    verifyFeederFairness(16);
    std::cout << "Unified Windows execution foundation tests passed\n";
    return 0;
}
