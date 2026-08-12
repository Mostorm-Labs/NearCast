#include "media/gstreamer/GStreamerRuntime.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <system_error>
#include <utility>

#ifndef NEARCAST_ENABLE_GSTREAMER_RUNTIME
#define NEARCAST_ENABLE_GSTREAMER_RUNTIME 0
#endif

#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <gst/gst.h>
#endif

namespace nearcast::media::gstreamer {
namespace {

std::once_flag gInitializeOnce;
ProbeReport gInitializeReport;

bool versionAtLeast(
    const std::uint32_t major,
    const std::uint32_t minor,
    const std::uint32_t requiredMajor,
    const std::uint32_t requiredMinor) noexcept
{
    return major > requiredMajor ||
        (major == requiredMajor && minor >= requiredMinor);
}

bool fileExists(const std::string& path)
{
    if (path.empty()) {
        return false;
    }
    std::error_code error;
    return std::filesystem::is_regular_file(std::filesystem::u8path(path), error);
}

bool directoryExists(const std::string& path)
{
    if (path.empty()) {
        return false;
    }
    std::error_code error;
    return std::filesystem::is_directory(std::filesystem::u8path(path), error);
}

#if NEARCAST_ENABLE_GSTREAMER_RUNTIME

std::wstring utf8ToWide(const std::string& value)
{
    if (value.empty()) {
        return {};
    }
    const int required = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        value.data(),
        static_cast<int>(value.size()),
        nullptr,
        0);
    if (required <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(required), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8,
            MB_ERR_INVALID_CHARS,
            value.data(),
            static_cast<int>(value.size()),
            result.data(),
            required) != required) {
        return {};
    }
    return result;
}

bool environmentIsSet(const wchar_t* name) noexcept
{
    if (name == nullptr || name[0] == L'\0') {
        return false;
    }
    SetLastError(ERROR_SUCCESS);
    const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
    return required != 0 || GetLastError() != ERROR_ENVVAR_NOT_FOUND;
}

void configureRuntimeBinDirectory(const std::string& binDirectory)
{
    if (binDirectory.empty()) {
        return;
    }

    const std::wstring wideDirectory = utf8ToWide(binDirectory);
    if (wideDirectory.empty()) {
        return;
    }

    // Keep the cookie for the process lifetime.  GStreamer deliberately has
    // process lifetime as well, so removing this directory during shutdown
    // would only create a race for a second consumer (UxPlay or HID).
    AddDllDirectory(wideDirectory.c_str());

    // Update PATH with Win32 APIs before the first GLib call.  glib itself is
    // delay-loaded and must be resolvable before g_getenv/g_setenv can run.
    std::wstring currentPath;
    const DWORD required = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (required > 0) {
        currentPath.resize(required);
        const DWORD written = GetEnvironmentVariableW(
            L"PATH",
            currentPath.data(),
            required);
        if (written > 0 && written < required) {
            currentPath.resize(written);
        } else {
            currentPath.clear();
        }
    }

    std::wstring updatedPath = wideDirectory;
    if (!currentPath.empty()) {
        updatedPath.push_back(L';');
        updatedPath.append(currentPath);
    }
    SetEnvironmentVariableW(L"PATH", updatedPath.c_str());
}

std::uint16_t processMachine() noexcept
{
#if defined(_M_X64) || defined(__x86_64__)
    return 0x8664; // IMAGE_FILE_MACHINE_AMD64
#elif defined(_M_IX86) || defined(__i386__)
    return 0x014c; // IMAGE_FILE_MACHINE_I386
#elif defined(_M_ARM64) || defined(__aarch64__)
    return 0xAA64; // IMAGE_FILE_MACHINE_ARM64
#else
    return 0;
#endif
}

// Returns zero for a non-PE file or when the file cannot be inspected.  The
// GStreamer Windows package uses PE DLLs/executables, so a known mismatch is a
// useful packaging diagnostic while an unknown format remains non-fatal.
std::uint16_t peMachine(const std::string& path)
{
    if (path.empty()) {
        return 0;
    }

    std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
    if (!file) {
        return 0;
    }

    std::uint16_t dosMagic = 0;
    file.read(reinterpret_cast<char*>(&dosMagic), sizeof(dosMagic));
    if (!file || dosMagic != 0x5A4D) { // IMAGE_DOS_SIGNATURE / "MZ"
        return 0;
    }

    file.seekg(0x3c, std::ios::beg);
    std::int32_t peOffset = 0;
    file.read(reinterpret_cast<char*>(&peOffset), sizeof(peOffset));
    if (!file || peOffset <= 0) {
        return 0;
    }

    file.seekg(peOffset, std::ios::beg);
    std::uint32_t peSignature = 0;
    std::uint16_t machine = 0;
    file.read(reinterpret_cast<char*>(&peSignature), sizeof(peSignature));
    file.read(reinterpret_cast<char*>(&machine), sizeof(machine));
    return file && peSignature == 0x00004550 ? machine : 0; // "PE\0\0"
}

bool architectureMatches(const std::string& path)
{
    const std::uint16_t expected = processMachine();
    const std::uint16_t actual = peMachine(path);
    return expected == 0 || actual == 0 || expected == actual;
}

std::string environmentValue(const char* name)
{
    const gchar* value = g_getenv(name);
    return value != nullptr ? std::string(value) : std::string();
}

void setEnvironmentIfProvided(const char* name, const std::string& value)
{
    if (!value.empty()) {
        g_setenv(name, value.c_str(), TRUE);
    }
}

void appendFailure(ProbeReport& report, std::string reason)
{
    if (reason.empty()) {
        return;
    }
    if (!report.failureReason.empty()) {
        report.failureReason.push_back(';');
    }
    report.failureReason.append(std::move(reason));
}

FeatureProbe probeFeature(const std::string& factoryName)
{
    FeatureProbe result;
    result.factory = factoryName;

    GstElementFactory* factory = gst_element_factory_find(factoryName.c_str());
    if (factory == nullptr) {
        return result;
    }

    result.registered = true;
    GstPluginFeature* feature = GST_PLUGIN_FEATURE(factory);
    GstPlugin* plugin = gst_plugin_feature_get_plugin(feature);
    if (plugin != nullptr) {
        if (const gchar* name = gst_plugin_get_name(plugin)) {
            result.plugin = name;
        }
        if (const gchar* version = gst_plugin_get_version(plugin)) {
            result.pluginVersion = version;
        }
        if (const gchar* filename = gst_plugin_get_filename(plugin)) {
            result.pluginFile = filename;
            result.fileExists = fileExists(result.pluginFile);
            result.architectureMatches = architectureMatches(result.pluginFile);
        }
        gst_object_unref(plugin);
    }

    gst_object_unref(factory);
    return result;
}

void addRequirement(std::vector<std::string>& names, std::string name)
{
    if (name.empty()) {
        return;
    }
    if (std::find(names.begin(), names.end(), name) == names.end()) {
        names.push_back(std::move(name));
    }
}

std::string firstPathEntry(const std::string& paths)
{
    const auto separator = paths.find(';');
    return separator == std::string::npos ? paths : paths.substr(0, separator);
}

std::string inferRuntimeBinDirectory(
    const std::string& pluginPath,
    const std::string& scannerPath)
{
    const auto inferFromPlugin = [](const std::string& value) {
        if (value.empty()) {
            return std::string();
        }
        std::error_code error;
        auto path = std::filesystem::u8path(firstPathEntry(value));
        path = path.parent_path().parent_path();
        const auto bin = path / "bin";
        return std::filesystem::is_directory(bin, error)
            ? bin.u8string()
            : std::string();
    };
    if (auto result = inferFromPlugin(pluginPath); !result.empty()) {
        return result;
    }

    if (!scannerPath.empty()) {
        std::error_code error;
        auto path = std::filesystem::u8path(scannerPath).parent_path();
        path = path.parent_path().parent_path();
        const auto bin = path / "bin";
        if (std::filesystem::is_directory(bin, error)) {
            return bin.u8string();
        }
    }
    return {};
}

#endif // NEARCAST_ENABLE_GSTREAMER_RUNTIME

} // namespace

const char* runtimeStateName(const RuntimeState state) noexcept
{
    switch (state) {
    case RuntimeState::BuildDisabled:
        return "build-disabled";
    case RuntimeState::Uninitialized:
        return "uninitialized";
    case RuntimeState::Initialized:
        return "initialized";
    case RuntimeState::Failed:
        return "failed";
    }
    return "unknown";
}

bool ConfigureGStreamerRuntime(const RuntimeConfig& config)
{
    std::call_once(gInitializeOnce, [&config]() {
        gInitializeReport = {};
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
        gInitializeReport.compiledIn = true;

        RuntimeConfig effective = config;
#ifndef NEARCAST_HID_GSTREAMER_BIN_DIR_UTF8
#define NEARCAST_HID_GSTREAMER_BIN_DIR_UTF8 ""
#endif
#ifndef NEARCAST_HID_GSTREAMER_PLUGIN_DIR_UTF8
#define NEARCAST_HID_GSTREAMER_PLUGIN_DIR_UTF8 ""
#endif
#ifndef NEARCAST_HID_GSTREAMER_SCANNER_UTF8
#define NEARCAST_HID_GSTREAMER_SCANNER_UTF8 ""
#endif
        // Packaged builds configure GST_PLUGIN_* and PATH from the runtime
        // next to nearcast.exe before reaching this function.  Compile-time
        // SDK paths are development fallbacks only: blindly overwriting the
        // packaged environment with (for example) D:/GitDeps/... makes a
        // clean-machine package point back at a path that only existed on the
        // build host.
        const bool packagedPluginEnvironment =
            environmentIsSet(L"GST_PLUGIN_PATH") ||
            environmentIsSet(L"GST_PLUGIN_SYSTEM_PATH_1_0") ||
            environmentIsSet(L"GST_PLUGIN_SCANNER");
        if (effective.runtimeBinDirectory.empty() &&
            !packagedPluginEnvironment &&
            directoryExists(NEARCAST_HID_GSTREAMER_BIN_DIR_UTF8)) {
            effective.runtimeBinDirectory = NEARCAST_HID_GSTREAMER_BIN_DIR_UTF8;
        }

        // Resolve the delay-loaded GStreamer DLLs before gst_init_check scans
        // the registry.  This is also harmless for AirPlay, which may have
        // already supplied the same directory through its runtime helper.
        configureRuntimeBinDirectory(effective.runtimeBinDirectory);

        if (effective.pluginPath.empty()) {
            effective.pluginPath = environmentValue("GST_PLUGIN_PATH");
            if (effective.pluginPath.empty() &&
                directoryExists(NEARCAST_HID_GSTREAMER_PLUGIN_DIR_UTF8)) {
                effective.pluginPath = NEARCAST_HID_GSTREAMER_PLUGIN_DIR_UTF8;
            }
        }
        if (effective.pluginSystemPath.empty()) {
            effective.pluginSystemPath = environmentValue("GST_PLUGIN_SYSTEM_PATH_1_0");
            if (effective.pluginSystemPath.empty() &&
                directoryExists(NEARCAST_HID_GSTREAMER_PLUGIN_DIR_UTF8)) {
                effective.pluginSystemPath = NEARCAST_HID_GSTREAMER_PLUGIN_DIR_UTF8;
            }
        }
        if (effective.pluginScanner.empty()) {
            effective.pluginScanner = environmentValue("GST_PLUGIN_SCANNER");
            if (effective.pluginScanner.empty() &&
                fileExists(NEARCAST_HID_GSTREAMER_SCANNER_UTF8)) {
                effective.pluginScanner = NEARCAST_HID_GSTREAMER_SCANNER_UTF8;
            }
        }
        if (effective.registryPath.empty()) {
            effective.registryPath = environmentValue("GST_REGISTRY_1_0");
            if (effective.registryPath.empty()) {
                effective.registryPath = environmentValue("GST_REGISTRY");
            }
        }

        // Environment must be fixed before gst_init_check() scans the registry.
        setEnvironmentIfProvided("GST_PLUGIN_PATH", effective.pluginPath);
        setEnvironmentIfProvided("GST_PLUGIN_SYSTEM_PATH_1_0", effective.pluginSystemPath);
        setEnvironmentIfProvided("GST_PLUGIN_SCANNER", effective.pluginScanner);
        setEnvironmentIfProvided("GST_REGISTRY", effective.registryPath);
        setEnvironmentIfProvided("GST_REGISTRY_1_0", effective.registryPath);

        gInitializeReport.pluginPath = environmentValue("GST_PLUGIN_PATH");
        gInitializeReport.pluginSystemPath =
            environmentValue("GST_PLUGIN_SYSTEM_PATH_1_0");
        gInitializeReport.pluginScanner = environmentValue("GST_PLUGIN_SCANNER");
        gInitializeReport.registryPath = environmentValue("GST_REGISTRY_1_0");
        if (effective.runtimeBinDirectory.empty()) {
            effective.runtimeBinDirectory = inferRuntimeBinDirectory(
                gInitializeReport.pluginPath,
                gInitializeReport.pluginScanner);
        }
        gInitializeReport.runtimeBinDirectory = effective.runtimeBinDirectory;
        gInitializeReport.scannerExists = fileExists(gInitializeReport.pluginScanner);
        if (gInitializeReport.scannerExists) {
            gInitializeReport.scannerArchitectureMatches =
                architectureMatches(gInitializeReport.pluginScanner);
        }

        GError* error = nullptr;
        if (!gst_init_check(nullptr, nullptr, &error)) {
            gInitializeReport.state = RuntimeState::Failed;
            gInitializeReport.failureReason = "gst-init-failed";
            if (error != nullptr) {
                if (error->message != nullptr && error->message[0] != '\0') {
                    gInitializeReport.failureReason.append(":");
                    gInitializeReport.failureReason.append(error->message);
                }
                g_error_free(error);
            }
            return;
        }

        guint major = 0;
        guint minor = 0;
        guint micro = 0;
        guint nano = 0;
        gst_version(&major, &minor, &micro, &nano);
        gInitializeReport.major = major;
        gInitializeReport.minor = minor;
        gInitializeReport.micro = micro;
        gInitializeReport.nano = nano;
        if (const gchar* version = gst_version_string()) {
            gInitializeReport.version = version;
        }
        gInitializeReport.initialized = true;
        gInitializeReport.versionSupported = versionAtLeast(
            major,
            minor,
            kMinimumGStreamerMajor,
            kMinimumGStreamerMinor);
        if (!gInitializeReport.versionSupported) {
            gInitializeReport.state = RuntimeState::Failed;
            gInitializeReport.failureReason = "version-too-old";
            return;
        }

        if (!gInitializeReport.pluginScanner.empty() &&
            !gInitializeReport.scannerExists) {
            gInitializeReport.state = RuntimeState::Failed;
            gInitializeReport.failureReason = "plugin-scanner-missing";
            return;
        }

        if (gInitializeReport.scannerExists &&
            !gInitializeReport.scannerArchitectureMatches) {
            gInitializeReport.state = RuntimeState::Failed;
            gInitializeReport.failureReason = "plugin-scanner-architecture-mismatch";
            return;
        }

        gInitializeReport.state = RuntimeState::Initialized;
#else
        (void)config;
        gInitializeReport.state = RuntimeState::BuildDisabled;
        gInitializeReport.failureReason = "build-disabled";
#endif
    });
    return gInitializeReport.state == RuntimeState::Initialized;
}

ProbeReport ProbeGStreamerRuntime(const ProbeRequirement& requirement)
{
    ProbeReport report = gInitializeReport;
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    if (report.state == RuntimeState::Uninitialized) {
        report.compiledIn = true;
        report.failureReason = "not-initialized";
        return report;
    }
    if (report.state != RuntimeState::Initialized) {
        return report;
    }

    report.features.clear();
    report.failureReason.clear();
    report.versionSupported = versionAtLeast(
        report.major,
        report.minor,
        requirement.minimumMajor,
        requirement.minimumMinor);
    if (!report.versionSupported) {
        appendFailure(report, "version-too-old");
    }

    std::vector<std::string> names;
    if (requirement.requireVideo) {
        addRequirement(names, "appsrc");
        const auto h265 = requirement.videoCodec == "h265" || requirement.videoCodec == "hevc";
        addRequirement(names, h265 ? "h265parse" : "h264parse");
        addRequirement(names, "queue");
        addRequirement(names, "capsfilter");
        if (requirement.requireD3d11) {
            addRequirement(names, h265 ? "d3d11h265dec" : "d3d11h264dec");
            addRequirement(names, "d3d11convert");
            addRequirement(names, "d3d11videosink");
        }
    }

    if (requirement.requireAudio) {
        // Audio-only HID sessions still build their own appsrc and bounded
        // queue; do not rely on the video requirement to probe these shared
        // factories.
        addRequirement(names, "appsrc");
        addRequirement(names, "queue");
        if (requirement.audioElements.empty()) {
            appendFailure(report, "audio-probe-requires-selected-elements");
        }
        for (const auto& name : requirement.audioElements) {
            addRequirement(names, name);
        }
    }

    for (const auto& name : names) {
        FeatureProbe feature = probeFeature(name);
        if (!feature.registered) {
            appendFailure(report, "missing-element:" + name);
        } else if (!feature.pluginFile.empty() && !feature.fileExists) {
            appendFailure(report, "plugin-file-missing:" + name);
        } else if (!feature.architectureMatches) {
            appendFailure(report, "plugin-architecture-mismatch:" + name);
        }
        report.features.push_back(std::move(feature));
    }

    if (!report.failureReason.empty()) {
        report.state = RuntimeState::Failed;
    }
#else
    (void)requirement;
    if (report.state == RuntimeState::Uninitialized) {
        report.state = RuntimeState::BuildDisabled;
        report.failureReason = "build-disabled";
    }
#endif
    return report;
}

const ProbeReport& LastGStreamerProbe()
{
    return gInitializeReport;
}

} // namespace nearcast::media::gstreamer
