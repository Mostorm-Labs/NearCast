#pragma once

// Process-wide GStreamer bootstrap and feature probing for NearCast.
//
// This header deliberately does not expose GStreamer types.  HID's media
// backend can therefore keep its public contract buildable when the optional
// GStreamer SDK is not present (the normal MF-only build).  When the feature
// is compiled in, ConfigureGStreamerRuntime() must be called before creating
// any Gst object.  Initialization is process-wide and is intentionally never
// undone with gst_deinit(); a second consumer (for example UxPlay) shares the
// same initialized runtime.

#include <cstdint>
#include <string>
#include <vector>

namespace nearcast::media::gstreamer {

inline constexpr std::uint32_t kMinimumGStreamerMajor = 1;
inline constexpr std::uint32_t kMinimumGStreamerMinor = 22;

enum class RuntimeState {
    BuildDisabled,
    Uninitialized,
    Initialized,
    Failed,
};

struct RuntimeConfig {
    // Values are UTF-8 because they are passed to GLib/GStreamer environment
    // variables.  Empty values leave the process environment unchanged.
    std::string runtimeBinDirectory;
    std::string pluginPath;
    std::string pluginSystemPath;
    std::string pluginScanner;
    // A packaged build points this at a NearCast-owned registry under the
    // current user's LocalAppData directory. Empty preserves GStreamer's
    // default registry behavior for developer and test builds.
    std::string registryPath;
};

struct ProbeRequirement {
    // The video set is the HID minimum.  Audio names are supplied by the
    // audio backend after it has selected a decoder/parser for the peer's
    // caps (AAC-ELD is not assumed to be provided by avdec_aac).
    bool requireVideo = true;
    bool requireAudio = false;
    bool requireD3d11 = true;
    // Empty means the legacy H.264 video profile.  The split HID backend sets
    // this to the negotiated codec before probing a codec-specific branch.
    std::string videoCodec;
    std::vector<std::string> audioElements;
    std::uint32_t minimumMajor = kMinimumGStreamerMajor;
    std::uint32_t minimumMinor = kMinimumGStreamerMinor;
};

struct FeatureProbe {
    std::string factory;
    std::string plugin;
    std::string pluginVersion;
    std::string pluginFile;
    bool registered = false;
    bool fileExists = false;
    bool architectureMatches = true;
};

struct ProbeReport {
    RuntimeState state = RuntimeState::Uninitialized;
    bool compiledIn = false;
    bool initialized = false;
    bool versionSupported = false;
    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    std::uint32_t micro = 0;
    std::uint32_t nano = 0;
    std::string version;
    std::string runtimeBinDirectory;
    std::string pluginPath;
    std::string pluginSystemPath;
    std::string pluginScanner;
    std::string registryPath;
    bool scannerExists = false;
    bool scannerArchitectureMatches = true;
    std::vector<FeatureProbe> features;
    std::string failureReason;

    bool ok() const noexcept
    {
        return compiledIn && initialized && versionSupported && failureReason.empty();
    }
};

// Configure process environment and initialize GStreamer exactly once.  The
// function is safe to call from multiple startup paths/threads.  It returns
// true only when the compiled-in runtime initialized successfully.  In a
// MF-only build it returns false and LastProbe().failureReason is
// "build-disabled".
bool ConfigureGStreamerRuntime(const RuntimeConfig& config = {});

// Probe the running registry.  This function never calls gst_deinit and may be
// called repeatedly; each call returns a fresh report.  Callers should invoke
// ConfigureGStreamerRuntime() first.  A failed probe is intended to be used as
// a session-boundary MF fallback reason, not as a playback-time backend switch.
ProbeReport ProbeGStreamerRuntime(const ProbeRequirement& requirement = {});

// Snapshot of the process-wide initialization result.  The returned object is
// immutable after initialization and remains valid for the process lifetime.
const ProbeReport& LastGStreamerProbe();

const char* runtimeStateName(RuntimeState state) noexcept;

} // namespace nearcast::media::gstreamer
