#include "App.h"

#include "HResult.h"
#include "MainWindow.h"
#include "CastSourceCoordinator.h"
#include "airplay/AirPlayReceiverHost.h"
#include "audio/IAudioPlayer.h"
#include "audio/WasapiPcmRelay.h"
#include "control/ControlPlane.h"
#include "hid/HidAxtpRuntimeHost.h"
#include "video/IVideoPlayer.h"
#include "video/MfCapturePreviewPlayer.h"
#include "video/SelfTestVideoPlayer.h"
#include "video/SourceReaderD3D11Player.h"

#include <atomic>
#include <chrono>
#include <ctime>
#include <cwchar>
#include <exception>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>
#include <thread>

#include <nlohmann/json.hpp>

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

bool PathExists(const std::wstring& path, const bool directory)
{
    if (path.empty()) {
        return false;
    }

    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return false;
    }

    const bool isDirectory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return directory ? isDirectory : !isDirectory;
}

std::wstring JoinPath(const std::wstring& left, const wchar_t* right)
{
    if (left.empty()) {
        return right != nullptr ? std::wstring(right) : std::wstring();
    }

    std::wstring result = left;
    if (result.back() != L'\\' && result.back() != L'/') {
        result.push_back(L'\\');
    }
    if (right != nullptr) {
        result.append(right);
    }
    return result;
}

std::wstring ParentDirectory(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return {};
    }
    return path.substr(0, slash);
}

std::wstring ModuleDirectory()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) {
            return {};
        }
        if (length < path.size()) {
            path.resize(length);
            return ParentDirectory(path);
        }
        if (path.size() >= 32768) {
            return {};
        }
        path.resize(path.size() * 2);
    }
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

void AddUniqueExistingPath(std::vector<std::wstring>& paths, const std::wstring& path)
{
    if (PathExists(path, true)) {
        AddUniquePath(paths, path.c_str());
    }
}

bool SetEnvironmentVariableLogged(const wchar_t* name, const std::wstring& value)
{
    if (name == nullptr || name[0] == L'\0' || value.empty()) {
        return false;
    }
    if (!SetEnvironmentVariableW(name, value.c_str())) {
        LogHResult((std::wstring(L"SetEnvironmentVariableW(") + name + L")").c_str(), HResultFromLastError());
        return false;
    }
    Log::Write(L"AirPlay runtime environment: %s=%s", name, value.c_str());
    return true;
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

void ConfigureGStreamerRuntimeEnvironment(const std::vector<std::wstring>& candidateRoots)
{
    for (const auto& root : candidateRoots) {
        if (root.empty()) {
            continue;
        }

        const std::wstring pluginDir = JoinPath(root, L"lib\\gstreamer-1.0");
        if (!PathExists(pluginDir, true)) {
            continue;
        }

        SetEnvironmentVariableLogged(L"GST_PLUGIN_PATH", pluginDir);
        SetEnvironmentVariableLogged(L"GST_PLUGIN_SYSTEM_PATH_1_0", pluginDir);

        const std::wstring scanner = JoinPath(root, L"libexec\\gstreamer-1.0\\gst-plugin-scanner.exe");
        if (PathExists(scanner, false)) {
            SetEnvironmentVariableLogged(L"GST_PLUGIN_SCANNER", scanner);
        }
        return;
    }
}

void ConfigureAirPlayRuntimeDllSearchPath()
{
    static bool configured = false;
    if (configured) {
        return;
    }
    configured = true;

    const std::wstring exeDir = ModuleDirectory();
    const std::wstring packageRuntimeRoot = JoinPath(exeDir, L"runtime");
    const std::wstring packageGStreamerRoot = JoinPath(packageRuntimeRoot, L"gstreamer");
    const std::wstring packageVcpkgBin = JoinPath(packageRuntimeRoot, L"vcpkg\\bin");
    const std::wstring packageDnssdBin = JoinPath(packageRuntimeRoot, L"dnssd\\Bin");
    const std::wstring packageDnssdDll = JoinPath(packageDnssdBin, L"dnssd.dll");
    const std::wstring packageWebView2Bin = JoinPath(packageRuntimeRoot, L"webview2");

    std::vector<std::wstring> runtimePaths;
    AddUniqueExistingPath(runtimePaths, JoinPath(packageGStreamerRoot, L"bin"));
    AddUniqueExistingPath(runtimePaths, packageDnssdBin);
    AddUniqueExistingPath(runtimePaths, packageVcpkgBin);
    AddUniqueExistingPath(runtimePaths, packageWebView2Bin);
    AddUniqueExistingPath(runtimePaths, NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR);
    AddUniqueExistingPath(runtimePaths, NEARCAST_AIRPLAY_DNSSD_BIN_DIR);
    AddUniqueExistingPath(runtimePaths, NEARCAST_AIRPLAY_VCPKG_BIN_DIR);

    for (const auto& path : runtimePaths) {
        const DLL_DIRECTORY_COOKIE cookie = AddDllDirectory(path.c_str());
        if (cookie == nullptr) {
            LogHResult(L"AddDllDirectory(AirPlay runtime path)", HResultFromLastError());
        }
        Log::Write(L"AirPlay runtime DLL search path enabled: %s", path.c_str());
    }

    PrependAirPlayRuntimePath(runtimePaths);

    std::vector<std::wstring> gstreamerRoots;
    if (PathExists(packageGStreamerRoot, true)) {
        gstreamerRoots.push_back(packageGStreamerRoot);
    }
    if (IsNonEmptyPath(NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR) &&
        PathExists(NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR, true)) {
        const std::wstring compiledGStreamerRoot = ParentDirectory(NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR);
        if (!compiledGStreamerRoot.empty()) {
            gstreamerRoots.push_back(compiledGStreamerRoot);
        }
    }
    ConfigureGStreamerRuntimeEnvironment(gstreamerRoots);

    if (PathExists(packageDnssdDll, false)) {
        SetEnvironmentVariableLogged(L"NEARCAST_DNSSD_DLL", packageDnssdDll);
    } else if (IsNonEmptyPath(NEARCAST_AIRPLAY_DNSSD_DLL) &&
               PathExists(NEARCAST_AIRPLAY_DNSSD_DLL, false)) {
        if (SetEnvironmentVariableW(L"NEARCAST_DNSSD_DLL", NEARCAST_AIRPLAY_DNSSD_DLL)) {
            Log::Write(L"AirPlay DNSSD runtime pinned: %s", NEARCAST_AIRPLAY_DNSSD_DLL);
        } else {
            LogHResult(L"SetEnvironmentVariableW(NEARCAST_DNSSD_DLL)", HResultFromLastError());
        }
    }
}
#endif

std::string SourceName(CastSource source)
{
    switch (source) {
    case CastSource::None:
        return "none";
    case CastSource::Hid:
        return "hid";
    case CastSource::AirPlay:
        return "airplay";
    }
    return "unknown";
}

std::string NowIsoUtc()
{
    const auto now = std::chrono::system_clock::now();
    const std::time_t time = std::chrono::system_clock::to_time_t(now);
    std::tm utc = {};
    gmtime_s(&utc, &time);
    char buffer[32] = {};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return buffer;
}

nlohmann::json Unsupported(std::string capability)
{
    return {
        {"supported", false},
        {"reason", "unsupported"},
        {"capability", std::move(capability)},
    };
}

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

    auto startControlPlane = [&]() -> void {
        if (controlPlane_) {
            return;
        }

        controlPlane_ = std::make_unique<nearcast::control::ControlPlane>();
        auto notifyControl = [this]() {
            if (controlPlane_) {
                controlPlane_->NotifyStatusChanged();
            }
        };
        if (sourceCoordinator_) {
            sourceCoordinator_->SetStatusChangedCallback(notifyControl);
        }
        if (hidHost_) {
            hidHost_->SetStatusChangedCallback(notifyControl);
        }
        if (airPlayHost_) {
            airPlayHost_->SetStatusChangedCallback(notifyControl);
        }

        nearcast::control::ControlPlaneServices services;
        services.getStatus = [this](bool includeSensitive) {
            const CastSource active =
                sourceCoordinator_ ? sourceCoordinator_->ActiveSource() : CastSource::None;
            nlohmann::json protocols = nlohmann::json::array();
            nlohmann::json sources = nlohmann::json::object();
            nlohmann::json activeSnapshot = nlohmann::json::object();

            if (hidHost_) {
                protocols.push_back("hid");
                sources["hid"] = hidHost_->StatusSnapshot(includeSensitive);
                if (active == CastSource::Hid) {
                    activeSnapshot = sources["hid"];
                }
            }
            if (airPlayHost_) {
                protocols.push_back("airplay");
                sources["airplay"] = airPlayHost_->StatusSnapshot(includeSensitive);
                if (active == CastSource::AirPlay) {
                    activeSnapshot = sources["airplay"];
                }
            }

            const bool hasActiveSnapshot = activeSnapshot.is_object() && !activeSnapshot.empty();
            nlohmann::json session = hasActiveSnapshot && activeSnapshot.contains("session")
                ? activeSnapshot["session"]
                : nlohmann::json(nullptr);
            nlohmann::json audio = hasActiveSnapshot && activeSnapshot.contains("audio")
                ? activeSnapshot["audio"]
                : nlohmann::json::object();
            nlohmann::json window = hasActiveSnapshot && activeSnapshot.contains("window")
                ? activeSnapshot["window"]
                : nlohmann::json::object();
            nlohmann::json backend = hasActiveSnapshot && activeSnapshot.contains("backend")
                ? activeSnapshot["backend"]
                : nlohmann::json::object();
            nlohmann::json flow = hasActiveSnapshot && activeSnapshot.contains("flowControl")
                ? activeSnapshot["flowControl"]
                : Unsupported("flowControl");

            return nlohmann::json{
                {"receiver", {
                    {"role", "receiver"},
                    {"protocols", protocols},
                    {"state", protocols.empty() ? "disabled" : "ready"},
                    {"receiverPhase", hasActiveSnapshot && activeSnapshot.contains("receiver")
                        ? activeSnapshot["receiver"].value("receiverPhase", "ready")
                        : "ready"},
                }},
                {"activeSource", SourceName(active)},
                {"sources", sources},
                {"session", session},
                {"pinCode", airPlayHost_ ? airPlayHost_->PinCodeConfig(includeSensitive) : Unsupported("airplay.pinCode")},
                {"audio", audio},
                {"window", window},
                {"backend", backend},
                {"flowControl", flow},
                {"sampledAt", NowIsoUtc()},
            };
        };
        services.getPinCodeConfig = [this](bool includeSensitive) {
            return airPlayHost_ ? airPlayHost_->PinCodeConfig(includeSensitive) : Unsupported("airplay.pinCode");
        };
        services.setAirPlayName = [this](const nlohmann::json& params) {
            if (!airPlayHost_) {
                return nearcast::control::ControlPlaneResult{axtp::ErrorCode::Success, Unsupported("airplay.name")};
            }
            return nearcast::control::ControlPlaneResult{
                axtp::ErrorCode::Success,
                airPlayHost_->SetAirPlayNameFromControl(params),
            };
        };
        services.getFlowControlState = [this](const nlohmann::json&) {
            const CastSource active =
                sourceCoordinator_ ? sourceCoordinator_->ActiveSource() : CastSource::None;
            if (active == CastSource::Hid && hidHost_) {
                return nearcast::control::ControlPlaneResult{axtp::ErrorCode::Success, hidHost_->FlowControlState()};
            }
            if (active == CastSource::AirPlay && airPlayHost_) {
                return nearcast::control::ControlPlaneResult{axtp::ErrorCode::Success, airPlayHost_->FlowControlState()};
            }
            return nearcast::control::ControlPlaneResult{axtp::ErrorCode::Success, Unsupported("flowControl")};
        };
        services.requestKeyFrame = [this](const nlohmann::json& params) {
            const CastSource active =
                sourceCoordinator_ ? sourceCoordinator_->ActiveSource() : CastSource::None;
            if (active == CastSource::Hid && hidHost_) {
                return nearcast::control::ControlPlaneResult{
                    axtp::ErrorCode::Success,
                    hidHost_->RequestKeyFrameFromControl(params),
                };
            }
            return nearcast::control::ControlPlaneResult{axtp::ErrorCode::Success, Unsupported("requestKeyFrame")};
        };
        services.stopSession = [this](const nlohmann::json& params) {
            const CastSource active =
                sourceCoordinator_ ? sourceCoordinator_->ActiveSource() : CastSource::None;
            if (active == CastSource::Hid && hidHost_) {
                return nearcast::control::ControlPlaneResult{axtp::ErrorCode::Success, hidHost_->StopSessionFromControl(params)};
            }
            if (active == CastSource::AirPlay && airPlayHost_) {
                return nearcast::control::ControlPlaneResult{axtp::ErrorCode::Success, airPlayHost_->StopSessionFromControl(params)};
            }
            return nearcast::control::ControlPlaneResult{
                axtp::ErrorCode::Success,
                {
                    {"accepted", false},
                    {"reason", "no-active-session"},
                },
            };
        };

        LOG_IF_FAILED(controlPlane_->Start(7020, std::move(services)), L"ControlPlane::Start");
        controlPlane_->NotifyStatusChanged();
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
        startControlPlane();
        initialized_ = true;
        return S_OK;
    }

    if (sourceMode_ == AppSourceMode::AirPlay) {
        Log::Checkpoint(L"App::Initialize AirPlay source mode");
        const HRESULT hr = startAirPlay();
        if (FAILED(hr)) {
            return hr;
        }
        startControlPlane();
        initialized_ = true;
        return S_OK;
    }

    if (sourceMode_ == AppSourceMode::Hid) {
        const HRESULT hr = startHid();
        if (FAILED(hr)) {
            return hr;
        }
        startControlPlane();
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
        Log::Checkpoint(L"Entering source=all supervisor loop with HID and AirPlay receivers");
        std::atomic_bool hostExited{false};
        std::atomic_int exitCode{0};

        auto runHost = [&](const wchar_t* name, auto runFn) {
            int code = 0;
            try {
                code = runFn();
                Log::Write(L"%s receiver loop exited with code %d.", name, code);
            } catch (const std::exception& ex) {
                code = static_cast<int>(E_FAIL);
                Log::Write(L"%s receiver loop threw exception: %S", name, ex.what());
            } catch (...) {
                code = static_cast<int>(E_FAIL);
                Log::Write(L"%s receiver loop threw an unknown exception.", name);
            }
            if (!hostExited.exchange(true)) {
                exitCode.store(code);
            }
        };

        std::thread hidThread;
        std::thread airPlayThread;
        try {
            hidThread = std::thread([&]() { runHost(L"HID", [this]() { return hidHost_->Run(); }); });
            airPlayThread = std::thread([&]() { runHost(L"AirPlay", [this]() { return airPlayHost_->Run(); }); });
        } catch (const std::system_error& ex) {
            Log::Write(
                L"source=all supervisor failed to start receiver thread: code=%d message=%S",
                ex.code().value(),
                ex.what());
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
            return static_cast<int>(HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY));
        } catch (const std::exception& ex) {
            Log::Write(L"source=all supervisor failed to start receiver thread: %S", ex.what());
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
            return static_cast<int>(E_FAIL);
        } catch (...) {
            Log::Write(L"source=all supervisor failed to start receiver thread with an unknown exception.");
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
            return static_cast<int>(E_FAIL);
        }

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
    if (controlPlane_) {
        Log::Write(L"Stopping Cast ControlPlane.");
        controlPlane_->Stop();
        controlPlane_.reset();
    }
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
