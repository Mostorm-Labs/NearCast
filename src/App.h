#pragma once

#include <windows.h>

#include <memory>
#include <string>

#include "airplay/AirPlayOptions.h"
#include "video/IVideoPlayer.h"

class AirPlayReceiverHost;
class CastSourceCoordinator;
class HidAxtpRuntimeHost;
class MainWindow;
class IVideoPlayer;
class IAudioPlayer;
namespace nearcast::control { class ControlPlane; }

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

enum class HidFlowMode {
    Off,
    Conservative,
    Realtime,
};

enum class HidSilentAudioPolicy {
    Observe,
    Recover,
};

enum class HidAvSyncMode {
    Independent,
    AudioMaster,
};

struct HidAppOptions {
    std::wstring path;
    std::wstring serial;
    std::wstring dumpDir;
    UINT32 vid = 0x0581;
    UINT32 pid = 0x2581;
    UINT32 usagePage = 0x0081;
    UINT32 usage = 0;
    UINT32 reportId = 0x05;
    UINT32 inputReportSize = 0;
    UINT32 outputReportSize = 0;
    UINT32 readBufferSize = 4096;
    UINT32 maxReportsPerPoll = 32;
    UINT32 maxVideoFrames = 0;
    HidFlowMode flowMode = HidFlowMode::Conservative;
    UINT32 maxQueueLatencyMs = 1000;
    UINT32 catchUpRecoveryBufferMs = 30;
    UINT32 timeoutMs = 5000;
    UINT32 websocketPort = 7010;
    UINT32 audioSampleRate = 48000;
    UINT32 audioChannels = 1;
    UINT32 audioDelayMs = 250;
    UINT32 renderFpsCap = 25;
    HidSilentAudioPolicy silentAudioPolicy = HidSilentAudioPolicy::Observe;
    HidAvSyncMode avSyncMode = HidAvSyncMode::Independent;
    bool enableVideo = true;
    bool enableAudio = true;
    bool startMuted = true;
    bool enableOverlay = true;
    bool debugUi = false;
    bool mediaDiagnostics = false;
    bool autoKeyframeOnDrop = true;
    HidH264FeedMode h264FeedMode = HidH264FeedMode::StreamChunk;
};

struct AppOptions {
    AppSourceMode sourceMode = AppSourceMode::All;
    std::wstring uvcMatch;
    std::wstring uacMatch;
    std::wstring controlBindAddress = L"127.0.0.1";
    VideoBackend videoBackend = VideoBackend::SourceReader;
    bool preferH264 = true;
    UINT32 targetVideoFps = 0;
    UINT32 controlPort = 7020;
    PreviewSinkMode previewSinkMode = PreviewSinkMode::Default;
    bool enableOverlay = true;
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
    std::unique_ptr<HidAxtpRuntimeHost> hidHost_;
    std::unique_ptr<AirPlayReceiverHost> airPlayHost_;
    std::unique_ptr<MainWindow> mainWindow_;
    AppSourceMode sourceMode_ = AppSourceMode::All;
    bool initialized_ = false;
};
