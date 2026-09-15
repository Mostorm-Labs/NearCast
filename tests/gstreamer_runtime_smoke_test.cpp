#include "media/gstreamer/GStreamerRuntime.h"
#include "media/gstreamer/presentation/PresentationWinGstCapabilities.h"

#include <gst/gst.h>

#include <windows.h>

#include <filesystem>
#include <iostream>
#include <iterator>
#include <string>

namespace {

std::string utf8(const std::wstring& value)
{
    if (value.empty()) {
        return {};
    }
    const int required = WideCharToMultiByte(
        CP_UTF8,
        WC_ERR_INVALID_CHARS,
        value.data(),
        static_cast<int>(value.size()),
        nullptr,
        0,
        nullptr,
        nullptr);
    if (required <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(required), '\0');
    if (WideCharToMultiByte(
            CP_UTF8,
            WC_ERR_INVALID_CHARS,
            value.data(),
            static_cast<int>(value.size()),
            result.data(),
            required,
            nullptr,
            nullptr) != required) {
        return {};
    }
    return result;
}

bool popBusError(GstBus* bus, const char* transition)
{
    GstMessage* message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    if (message == nullptr) {
        return false;
    }

    GError* error = nullptr;
    gchar* debug = nullptr;
    gst_message_parse_error(message, &error, &debug);
    std::cerr << transition << " emitted a GStreamer bus error";
    if (error != nullptr && error->message != nullptr) {
        std::cerr << ": " << error->message;
    }
    if (debug != nullptr && debug[0] != '\0') {
        std::cerr << " (" << debug << ")";
    }
    std::cerr << '\n';
    if (error != nullptr) {
        g_error_free(error);
    }
    g_free(debug);
    gst_message_unref(message);
    return true;
}

bool transitionTo(GstElement* pipeline, GstBus* bus, GstState target, const char* name)
{
    const GstStateChangeReturn requested = gst_element_set_state(pipeline, target);
    if (requested == GST_STATE_CHANGE_FAILURE) {
        std::cerr << name << " state request failed\n";
        popBusError(bus, name);
        return false;
    }

    GstState current = GST_STATE_VOID_PENDING;
    GstState pending = GST_STATE_VOID_PENDING;
    const GstStateChangeReturn completed = gst_element_get_state(
        pipeline,
        &current,
        &pending,
        2 * GST_SECOND);
    if (popBusError(bus, name)) {
        return false;
    }
    if (completed == GST_STATE_CHANGE_FAILURE || current != target) {
        std::cerr << name << " did not complete within 2 seconds: result="
                  << static_cast<int>(completed) << " current="
                  << gst_element_state_get_name(current) << " pending="
                  << gst_element_state_get_name(pending) << '\n';
        return false;
    }
    return true;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    std::wstring runtimeRoot;
    if (argc >= 2 && argv[1] != nullptr) {
        runtimeRoot = argv[1];
    } else {
        wchar_t value[32768] = {};
        const DWORD length = GetEnvironmentVariableW(
            L"NEARCAST_GSTREAMER_SMOKE_ROOT",
            value,
            static_cast<DWORD>(std::size(value)));
        if (length > 0 && length < std::size(value)) {
            runtimeRoot.assign(value, length);
        }
    }
    if (runtimeRoot.empty()) {
        std::cerr << "usage: GStreamerRuntimeSmokeTest <gstreamer-root>\n";
        return 2;
    }

    const std::filesystem::path root(runtimeRoot);
    const std::filesystem::path registry =
        std::filesystem::temp_directory_path() /
        (L"nearcast-gstreamer-smoke-" + std::to_wstring(GetCurrentProcessId()) +
         L"-" + std::to_wstring(GetTickCount64()) + L".bin");

    nearcast::media::gstreamer::RuntimeConfig config;
    config.runtimeBinDirectory = utf8((root / L"bin").wstring());
    config.pluginPath = utf8((root / L"lib" / L"gstreamer-1.0").wstring());
    config.pluginSystemPath = config.pluginPath;
    config.pluginScanner = utf8(
        (root / L"libexec" / L"gstreamer-1.0" / L"gst-plugin-scanner.exe").wstring());
    config.registryPath = utf8(registry.wstring());
    if (!nearcast::media::gstreamer::ConfigureGStreamerRuntime(config)) {
        const auto& report = nearcast::media::gstreamer::LastGStreamerProbe();
        std::cerr << "runtime initialization failed: " << report.failureReason << '\n';
        return 1;
    }

    const auto unified =
        nearcast::media::gstreamer::presentation::ProbeUnifiedPresentationCapabilities();
    if (unified.availability !=
            nearcast::media::gstreamer::presentation::FoundationAvailability::Available ||
        !unified.unifiedPresentationAvailable ||
        !unified.d3d11CompositorAvailable ||
        !unified.d3d11CompositorIgnoreInactivePads ||
        !unified.d3d11CompositorAdapterSelectable ||
        !unified.d3d11MemoryCompositionAvailable ||
        !unified.d3d11VideoSinkAvailable ||
        !unified.d3d11VideoSinkAdapterSelectable ||
        !unified.audioMixerAvailable ||
        !unified.audioMixerIgnoreInactivePads ||
        unified.audioSinkFactory.empty() || !unified.d3d11Domain.available ||
        unified.unifiedProfileDefault) {
        std::cerr << "packaged runtime does not satisfy the non-default Unified "
                     "presentation foundation capability profile: "
                  << unified.unavailableReason << '\n';
        return 1;
    }

    GstElement* pipeline = gst_pipeline_new("nearcast-runtime-smoke");
    GstElement* source = gst_element_factory_make("fakesrc", "source");
    GstElement* sink = gst_element_factory_make("fakesink", "sink");
    if (pipeline == nullptr || source == nullptr || sink == nullptr) {
        std::cerr << "failed to create pipeline, fakesrc, or fakesink\n";
        if (pipeline != nullptr) {
            gst_object_unref(pipeline);
        }
        if (source != nullptr) {
            gst_object_unref(source);
        }
        if (sink != nullptr) {
            gst_object_unref(sink);
        }
        return 1;
    }

    gst_bin_add_many(GST_BIN(pipeline), source, sink, nullptr);
    if (!gst_element_link(source, sink)) {
        std::cerr << "failed to link fakesrc to fakesink\n";
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
        return 1;
    }

    GstBus* bus = gst_element_get_bus(pipeline);
    const bool ready = transitionTo(pipeline, bus, GST_STATE_READY, "READY");
    const bool stopped = transitionTo(pipeline, bus, GST_STATE_NULL, "NULL");
    gst_object_unref(bus);
    gst_object_unref(pipeline);

    std::error_code ignored;
    std::filesystem::remove(registry, ignored);
    if (!ready || !stopped) {
        return 1;
    }

    const auto& report = nearcast::media::gstreamer::LastGStreamerProbe();
    if (report.registryPath != config.registryPath) {
        std::cerr << "NearCast registry path was not applied: " << report.registryPath << '\n';
        return 1;
    }
    std::cout << "GStreamer " << report.version
              << " bounded READY-to-NULL smoke passed\n";
    // Deliberately do not call gst_deinit(); the production runtime has
    // process lifetime and may be shared by HID and AirPlay.
    return 0;
}
