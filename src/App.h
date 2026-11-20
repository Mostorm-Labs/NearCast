#pragma once

#include <windows.h>

#ifdef ERROR
#undef ERROR
#endif

#include <memory>
#include <optional>
#include <string>

#include "airplay/AirPlayOptions.h"
#include "identity/InstallationIdentity.h"
#include "media/render/win32/MediaRenderHost.h"
#include "video/IVideoPlayer.h"

class AirPlayReceiverHost;
class CastSourceCoordinator;
class MainWindow;
class IVideoPlayer;
class IAudioPlayer;
namespace nearcast::control { class ControlPlane; }
namespace nearcast::casting { class UnifiedCastHost; }
namespace nearcast::sources { class INearCastSource; }

enum class AppSourceMode {
    All,
    Uvc,
    Hid,
    AirPlay,
};

enum class HidH264FeedMode {
    StreamChunk,
    AnnexBAccessUnit,
};

enum class HidVideoCodecPreference {
    H264,
    H265,
};

enum class HidProviderMode {
    AxentEmbedded,
};

enum class HidFlowMode {
    Off,
    Conservative,
    Realtime,
};

enum class HidMediaDeliveryMode {
    Push,
    PushAsync,
    Relay,
    Auto,
};

enum class HidAvSyncMode {
    Independent,
    AudioMaster,
};

enum class HidSessionProbeMode {
    Auto,
    ControlHeartbeat,
    LegacyRpc,
};

struct HidAppOptions {
    // Persistent NearCast installation endpoint used as the AXTP control
    // source for stable-device calls. Legacy devices leave this empty.
    std::string sourceEndpointId;
    std::wstring path;
    std::wstring serial;
    // Empty uses the per-user LocalAppData selection store. Tests may inject
    // an isolated file without touching the user's saved device preference.
    std::wstring selectedDeviceEndpointPath;
    UINT32 vid = 0x0581;
    UINT32 pid = 0x2582;
    UINT32 usagePage = 0x0081;
    UINT32 usage = 0;
    UINT32 reportId = 0x05;
    UINT32 inputReportSize = 0;
    UINT32 outputReportSize = 0;
    UINT32 readBufferSize = 4096;
    UINT32 maxReportsPerPoll = 32;
    UINT32 maxVideoFrames = 0;
    HidFlowMode flowMode = HidFlowMode::Conservative;
    HidMediaDeliveryMode mediaDeliveryMode = HidMediaDeliveryMode::Push;
    UINT32 initialBufferMs = 120;
    UINT32 maxQueueLatencyMs = 500;
    UINT32 catchUpRecoveryBufferMs = 20;
    HidSessionProbeMode sessionProbeMode = HidSessionProbeMode::Auto;
    UINT32 sessionProbeIntervalMs = 5000;
    UINT32 sessionProbeTimeoutMs = 500;
    UINT32 sessionProbeFailureThreshold = 3;
    UINT32 audioSampleRate = 48000;
    UINT32 audioChannels = 1;
    UINT32 audioDelayMs = 0;
    UINT32 renderFpsCap = 0;
    // Common source-clock -> Gst session-anchor lead used by the split HID
    // audio/video pipelines. It is independent from the encoded-video
    // startup buffer and the user-controlled audio-only delay.
    UINT32 gstreamerPlayoutDelayMs = 300;
    std::optional<UINT32> videoFrameRate;
#if defined(NEARCAST_ENABLE_HID_GSTREAMER) && NEARCAST_ENABLE_HID_GSTREAMER
    nearcast::media::RenderBackend renderBackend =
        nearcast::media::RenderBackend::GstreamerD3d11;
#else
    nearcast::media::RenderBackend renderBackend =
        nearcast::media::RenderBackend::MfD3d11;
#endif
    // Records product-policy origin only. The renderer reports the effective
    // backend after the build/runtime probe and any startup fallback.
    bool renderBackendExplicit = false;
    HidAvSyncMode avSyncMode = HidAvSyncMode::Independent;
    bool enableVideo = true;
    bool enableAudio = true;
    // HID starts audible.  Muting is an explicit user action (or the
    // opt-in --hid-muted switch); keeping the product default muted made a
    // healthy Gst/WASAPI branch look like a silent decoder on every session.
    bool startMuted = false;
    bool enableOverlay = true;
    bool debugUi = false;
    bool mediaDiagnostics = false;
    bool autoKeyframeOnDrop = true;
    HidH264FeedMode h264FeedMode = HidH264FeedMode::StreamChunk;
    // H.265 is the product default when the Gst backend is compiled in.
    // H.264 remains an explicit compatibility mode selected with
    // --hid-video-codec h264; MF-only builds retain their H.264 default.
#if defined(NEARCAST_ENABLE_HID_GSTREAMER) && NEARCAST_ENABLE_HID_GSTREAMER
    HidVideoCodecPreference videoCodec = HidVideoCodecPreference::H265;
#else
    HidVideoCodecPreference videoCodec = HidVideoCodecPreference::H264;
#endif
    HidProviderMode provider = HidProviderMode::AxentEmbedded;
};

struct AppOptions {
    // Unified is the default. Legacy requires an explicit launch option.
    std::string presentationProfile;
    std::string presentationStartupOverrides = "{}";
    std::string receiverStartupPreferences = "{}";
    bool legacyCaptureOptionsExplicit = false;
    bool internalDebug = false;
    AppSourceMode sourceMode = AppSourceMode::All;
    std::wstring uvcMatch;
    std::wstring uacMatch;
    std::optional<std::wstring> controlBindAddress;
    VideoBackend videoBackend = VideoBackend::SourceReader;
    bool preferH264 = true;
    UINT32 targetVideoFps = 0;
    std::optional<UINT32> controlPort;
    PreviewSinkMode previewSinkMode = PreviewSinkMode::Default;
    bool enableOverlay = true;
    nearcast::identity::InstallationIdentityState installationIdentityState =
        nearcast::identity::InstallationIdentityState::Unprovisioned;
    nearcast::identity::InstallationIdentity installationIdentity;
    HidAppOptions hid;
    AirPlayAppOptions airplay;
};

class App {
public:
    App();
    ~App();

    HRESULT Initialize(HINSTANCE instance, int showCommand, const AppOptions& options);
    int Run();
    void Shutdown();

private:
    std::unique_ptr<IVideoPlayer> videoPlayer_;
    std::unique_ptr<IAudioPlayer> audioPlayer_;
    std::unique_ptr<CastSourceCoordinator> sourceCoordinator_;
    std::unique_ptr<nearcast::control::ControlPlane> controlPlane_;
    std::unique_ptr<nearcast::sources::INearCastSource> hidSource_;
    std::unique_ptr<AirPlayReceiverHost> airPlayHost_;
    std::unique_ptr<MainWindow> mainWindow_;
    AppSourceMode sourceMode_ = AppSourceMode::All;
    bool initialized_ = false;
#if defined(NEARCAST_WITH_UNIFIED_HOST)
    std::unique_ptr<nearcast::casting::UnifiedCastHost> unifiedHost_;
#endif
};
