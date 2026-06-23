#include "App.h"

#include "HResult.h"
#include "MainWindow.h"
#include "CastSourceCoordinator.h"
#include "airplay/AirPlayReceiverHost.h"
#include "audio/IAudioPlayer.h"
#include "audio/WasapiPcmRelay.h"
#include "hid/HidAxtpRuntimeHost.h"
#include "video/IVideoPlayer.h"
#include "video/MfCapturePreviewPlayer.h"
#include "video/SelfTestVideoPlayer.h"
#include "video/SourceReaderD3D11Player.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <vector>
#include <thread>

namespace {

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
#ifndef NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR
#define NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR L""
#endif
#ifndef NEARCAST_AIRPLAY_VCPKG_BIN_DIR
#define NEARCAST_AIRPLAY_VCPKG_BIN_DIR L""
#endif
#ifndef NEARCAST_AIRPLAY_DNSSD_BIN_DIR
#define NEARCAST_AIRPLAY_DNSSD_BIN_DIR L""
#endif
#ifndef NEARCAST_AIRPLAY_DNSSD_DLL
#define NEARCAST_AIRPLAY_DNSSD_DLL L""
#endif

bool IsNonEmptyPath(const wchar_t* path)
{
    return path != nullptr && path[0] != L'\0';
}

void AddUniquePath(std::vector<std::wstring>& paths, const wchar_t* path)
{
    if (!IsNonEmptyPath(path)) {
        return;
    }

    for (const auto& existing : paths) {
        if (_wcsicmp(existing.c_str(), path) == 0) {
            return;
        }
    }
    paths.emplace_back(path);
}

void PrependAirPlayRuntimePath(const std::vector<std::wstring>& paths)
{
    if (paths.empty()) {
        return;
    }

    std::wstring prefix;
    for (const auto& path : paths) {
        if (!prefix.empty()) {
            prefix.push_back(L';');
        }
        prefix.append(path);
    }

    std::wstring currentPath;
    const DWORD required = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (required > 0) {
        currentPath.resize(required);
        const DWORD written = GetEnvironmentVariableW(L"PATH", currentPath.data(), required);
        if (written > 0 && written < required) {
            currentPath.resize(written);
        } else {
            currentPath.clear();
        }
    }

    std::wstring updatedPath = prefix;
    if (!currentPath.empty()) {
        updatedPath.push_back(L';');
        updatedPath.append(currentPath);
    }

    if (!SetEnvironmentVariableW(L"PATH", updatedPath.c_str())) {
        LogHResult(L"SetEnvironmentVariableW(PATH)", HResultFromLastError());
    }
}

void ConfigureAirPlayRuntimeDllSearchPath()
{
    static bool configured = false;
    if (configured) {
        return;
    }
    configured = true;

    std::vector<std::wstring> runtimePaths;
    AddUniquePath(runtimePaths, NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR);
    AddUniquePath(runtimePaths, NEARCAST_AIRPLAY_DNSSD_BIN_DIR);
    AddUniquePath(runtimePaths, NEARCAST_AIRPLAY_VCPKG_BIN_DIR);

    for (const auto& path : runtimePaths) {
        const DLL_DIRECTORY_COOKIE cookie = AddDllDirectory(path.c_str());
        if (cookie == nullptr) {
            LogHResult(L"AddDllDirectory(AirPlay runtime path)", HResultFromLastError());
        }
        Log::Write(L"AirPlay runtime DLL search path enabled: %s", path.c_str());
    }

    PrependAirPlayRuntimePath(runtimePaths);

    if (IsNonEmptyPath(NEARCAST_AIRPLAY_DNSSD_DLL)) {
        if (SetEnvironmentVariableW(L"NEARCAST_DNSSD_DLL", NEARCAST_AIRPLAY_DNSSD_DLL)) {
            Log::Write(L"AirPlay DNSSD runtime pinned: %s", NEARCAST_AIRPLAY_DNSSD_DLL);
        } else {
            LogHResult(L"SetEnvironmentVariableW(NEARCAST_DNSSD_DLL)", HResultFromLastError());
        }
    }
}
#endif

} // namespace

App::App() = default;

App::~App()
{
    Shutdown();
}

HRESULT App::Initialize(HINSTANCE instance, int showCommand, const AppOptions& options)
{
    if (initialized_) {
        Log::Write(L"App::Initialize skipped because app is already initialized.");
        return S_OK;
    }

    sourceMode_ = options.sourceMode;
    sourceCoordinator_ = std::make_unique<CastSourceCoordinator>();
    sourceCoordinator_->SetPrivacyMode(options.hid.debugUi ? CastPrivacyMode::Debug : CastPrivacyMode::Product);

    auto startHid = [&]() -> HRESULT {
        Log::Checkpoint(L"App::Initialize HID AXTP source mode");
        hidHost_ = std::make_unique<HidAxtpRuntimeHost>();
        hidHost_->SetSourceCoordinator(sourceCoordinator_.get());
        const HRESULT hr = hidHost_->Initialize(options.hid);
        if (FAILED(hr)) {
            LogHResult(L"HidAxtpRuntimeHost::Initialize", hr);
            hidHost_.reset();
            return hr;
        }
        sourceCoordinator_->RegisterSource(CastSource::Hid, [this](std::wstring_view reason) {
            return hidHost_ ? hidHost_->ForceStopForPrivacy(reason) : S_OK;
        });
        return S_OK;
    };

    auto startAirPlay = [&]() -> HRESULT {
        Log::Checkpoint(L"App::Initialize AirPlay source mode");
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
        ConfigureAirPlayRuntimeDllSearchPath();
#endif
        airPlayHost_ = std::make_unique<AirPlayReceiverHost>();
        airPlayHost_->SetSourceCoordinator(sourceCoordinator_.get());
        const HRESULT hr = airPlayHost_->Initialize(options.airplay);
        if (FAILED(hr)) {
            LogHResult(L"AirPlayReceiverHost::Initialize", hr);
            airPlayHost_.reset();
            return hr;
        }
        sourceCoordinator_->RegisterSource(CastSource::AirPlay, [this](std::wstring_view reason) {
            return airPlayHost_ ? airPlayHost_->ForceStopForPrivacy(reason) : S_OK;
        });
        return S_OK;
    };

    if (sourceMode_ == AppSourceMode::All) {
        Log::Checkpoint(L"App::Initialize source=all supervisor mode");
        bool startedAny = false;
        HRESULT lastFailure = S_OK;

        HRESULT hr = startHid();
        if (SUCCEEDED(hr)) {
            startedAny = true;
        } else {
            lastFailure = hr;
            Log::Write(L"source=all skipped HID receiver because initialization failed: 0x%08X.",
                static_cast<unsigned int>(hr));
        }

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
        hr = startAirPlay();
        if (SUCCEEDED(hr)) {
            startedAny = true;
        } else {
            lastFailure = hr;
            Log::Write(L"source=all skipped AirPlay receiver because initialization failed: 0x%08X.",
                static_cast<unsigned int>(hr));
        }
#else
        Log::Write(L"source=all skipped AirPlay receiver because this build was not compiled with NEARCAST_ENABLE_AIRPLAY_UXPLAY=ON.");
#endif

        Log::Write(L"source=all excludes UVC for now. Use --source uvc to start the legacy UVC path explicitly.");
        if (!startedAny) {
            return FAILED(lastFailure) ? lastFailure : E_FAIL;
        }
        initialized_ = true;
        return S_OK;
    }

    if (sourceMode_ == AppSourceMode::AirPlay) {
        Log::Checkpoint(L"App::Initialize AirPlay source mode");
        const HRESULT hr = startAirPlay();
        if (FAILED(hr)) {
            return hr;
        }
        initialized_ = true;
        return S_OK;
    }

    if (sourceMode_ == AppSourceMode::Hid) {
        const HRESULT hr = startHid();
        if (FAILED(hr)) {
            return hr;
        }
        initialized_ = true;
        return S_OK;
    }

    Log::Checkpoint(L"App::Initialize selecting video backend");
    if (options.videoBackend == VideoBackend::SelfTest) {
        videoPlayer_ = std::make_unique<SelfTestVideoPlayer>();
        Log::Write(L"App created SelfTestVideoPlayer.");
    } else if (options.videoBackend == VideoBackend::SourceReader) {
        videoPlayer_ = std::make_unique<SourceReaderD3D11Player>();
        Log::Write(L"App created SourceReaderD3D11Player.");
    } else {
        videoPlayer_ = std::make_unique<MfCapturePreviewPlayer>();
        Log::Write(L"App created MfCapturePreviewPlayer.");
    }
    audioPlayer_ = std::make_unique<WasapiPcmRelay>();
    mainWindow_ = std::make_unique<MainWindow>();
    Log::Write(L"App created audio player and main window objects.");

    Log::Checkpoint(L"MainWindow::Create");
    RETURN_IF_FAILED_LOG(
        mainWindow_->Create(instance, showCommand, videoPlayer_.get(), audioPlayer_.get(), options.enableOverlay),
        L"MainWindow::Create");
    Log::Write(L"MainWindow created. hwnd=0x%p videoHwnd=0x%p", mainWindow_->Hwnd(), mainWindow_->VideoHwnd());

    VideoStartOptions videoOptions;
    videoOptions.deviceMatch = options.uvcMatch;
    videoOptions.preferH264 = options.preferH264;
    videoOptions.targetVideoFps = options.targetVideoFps;
    videoOptions.previewSinkMode = options.previewSinkMode;

    Log::Checkpoint(L"IVideoPlayer::Start hwndVideo=0x%p", mainWindow_->VideoHwnd());
    HRESULT hr = videoPlayer_->Start(mainWindow_->VideoHwnd(), videoOptions);
    if (FAILED(hr)) {
        LogHResult(L"IVideoPlayer::Start", hr);
        mainWindow_->Destroy();
        return hr;
    }
    Log::Write(L"IVideoPlayer::Start returned successfully.");

    if (options.videoBackend == VideoBackend::SelfTest) {
        Log::Write(L"Self-test video backend selected; skipping audio startup.");
    } else {
        Log::Checkpoint(L"IAudioPlayer::Start");
        hr = audioPlayer_->Start(options.uacMatch);
        if (FAILED(hr)) {
            LogHResult(L"IAudioPlayer::Start", hr);
            Log::Write(L"Audio startup failed; continuing video-only so the receiver window stays available for diagnostics.");
        } else {
            Log::Write(L"IAudioPlayer::Start returned successfully.");
        }
    }

    Log::Checkpoint(L"App::Initialize complete");
    initialized_ = true;
    return S_OK;
}

int App::Run()
{
    if (sourceMode_ == AppSourceMode::All && hidHost_ && airPlayHost_) {
        Log::Write(L"Entering source=all supervisor loop with HID and AirPlay receivers.");
        std::atomic_bool hostExited{false};
        std::atomic_int exitCode{0};

        auto runHost = [&](const wchar_t* name, auto runFn) {
            const int code = runFn();
            Log::Write(L"%s receiver loop exited with code %d.", name, code);
            if (!hostExited.exchange(true)) {
                exitCode.store(code);
            }
        };

        std::thread hidThread([&]() { runHost(L"HID", [this]() { return hidHost_->Run(); }); });
        std::thread airPlayThread([&]() { runHost(L"AirPlay", [this]() { return airPlayHost_->Run(); }); });

        while (!hostExited.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }

        Log::Write(L"source=all supervisor stopping remaining receivers after one receiver exited.");
        if (hidHost_) {
            hidHost_->Shutdown();
        }
        if (airPlayHost_) {
            airPlayHost_->Shutdown();
        }
        if (hidThread.joinable()) {
            hidThread.join();
        }
        if (airPlayThread.joinable()) {
            airPlayThread.join();
        }
        return exitCode.load();
    }

    if (sourceMode_ == AppSourceMode::AirPlay && airPlayHost_) {
        Log::Write(L"Entering AirPlay receiver runtime loop.");
        return airPlayHost_->Run();
    }

    if (sourceMode_ == AppSourceMode::Hid && hidHost_) {
        Log::Write(L"Entering HID AXTP runtime loop.");
        return hidHost_->Run();
    }

    if (sourceMode_ == AppSourceMode::All && hidHost_) {
        Log::Write(L"Entering source=all supervisor loop with HID receiver only.");
        return hidHost_->Run();
    }

    if (sourceMode_ == AppSourceMode::All && airPlayHost_) {
        Log::Write(L"Entering source=all supervisor loop with AirPlay receiver only.");
        return airPlayHost_->Run();
    }

    Log::Write(L"Entering Win32 message loop.");
    MSG msg = {};
    BOOL result = 0;
    while ((result = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (result == -1) {
        LogHResult(L"GetMessageW", HResultFromLastError());
        return -1;
    }

    Log::Write(L"Win32 message loop received WM_QUIT. wParam=%llu", static_cast<unsigned long long>(msg.wParam));
    return static_cast<int>(msg.wParam);
}

void App::Shutdown()
{
    Log::Checkpoint(L"App::Shutdown stopping media");
    if (hidHost_) {
        Log::Write(L"Stopping HID AXTP runtime host.");
        hidHost_->Shutdown();
        hidHost_.reset();
    }

    if (airPlayHost_) {
        Log::Write(L"Stopping AirPlay receiver host.");
        airPlayHost_->Shutdown();
        airPlayHost_.reset();
    }

    if (audioPlayer_) {
        Log::Write(L"Stopping audio player.");
        audioPlayer_->Stop();
    }

    if (videoPlayer_) {
        Log::Write(L"Stopping video player.");
        videoPlayer_->Stop();
    }

    if (mainWindow_) {
        Log::Write(L"Destroying main window.");
        mainWindow_->Destroy();
    }

    sourceCoordinator_.reset();

    Log::Write(L"App::Shutdown complete.");
    initialized_ = false;
}
