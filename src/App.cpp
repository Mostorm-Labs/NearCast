#include "App.h"

#include "HResult.h"
#include "MainWindow.h"
#include "CastSourceCoordinator.h"
#include "airplay/AirPlayReceiverHost.h"
#include "audio/IAudioPlayer.h"
#include "audio/WasapiPcmRelay.h"
#include "control/ControlPlane.h"
#if defined(NEARCAST_WITH_UNIFIED_HOST)
#include "casting/UnifiedAppConfiguration.h"
#endif
#include "media/gstreamer/GStreamerRuntime.h"
#include "runtime/BonjourInstallRetry.h"
#include "runtime/WindowsRuntimePrerequisites.h"
#if defined(NEARCAST_ENABLE_AXENT_EMBEDDED)
#include "sources/EmbeddedAxentSource.h"
#endif
#include "video/IVideoPlayer.h"
#include "video/MfCapturePreviewPlayer.h"
#include "video/SelfTestVideoPlayer.h"
#include "video/SourceReaderD3D11Player.h"

#include <atomic>
#include <algorithm>
#include <array>
#include <cstdint>
#include <chrono>
#include <ctime>
#include <cwchar>
#include <exception>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <thread>

#include <shellapi.h>
#include <shlobj.h>

#include <nlohmann/json.hpp>

namespace {

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY) || defined(NEARCAST_ENABLE_HID_GSTREAMER)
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
#ifndef NEARCAST_HID_GSTREAMER_BIN_DIR
#define NEARCAST_HID_GSTREAMER_BIN_DIR L""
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

std::wstring NearCastLocalAppDataDirectory()
{
    PWSTR path = nullptr;
    const HRESULT result = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &path);
    if (FAILED(result) || path == nullptr) {
        if (path != nullptr) {
            CoTaskMemFree(path);
        }
        return {};
    }
    std::wstring directory = JoinPath(path, L"NearCast");
    CoTaskMemFree(path);
    CreateDirectoryW(directory.c_str(), nullptr);
    directory = JoinPath(directory, L"gstreamer-registry");
    if (!CreateDirectoryW(directory.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        LogHResult(L"CreateDirectoryW(NearHub Cast GStreamer registry)", HResultFromLastError());
        return {};
    }
    return directory;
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
    Log::Write(L"NearHub Cast product runtime environment: %s=%s", name, value.c_str());
    return true;
}

void PrependProductRuntimePath(const std::vector<std::wstring>& paths)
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
        const std::wstring registryDirectory = NearCastLocalAppDataDirectory();
        if (!registryDirectory.empty()) {
            const std::wstring registry = JoinPath(registryDirectory, L"registry-x86_64.bin");
            SetEnvironmentVariableLogged(L"GST_REGISTRY", registry);
            SetEnvironmentVariableLogged(L"GST_REGISTRY_1_0", registry);
        }
        return;
    }
}

bool SourceNeedsGStreamer(const AppOptions& options)
{
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    const bool airPlayNeedsGStreamer =
        options.sourceMode == AppSourceMode::AirPlay || options.sourceMode == AppSourceMode::All;
#else
    const bool airPlayNeedsGStreamer = false;
#endif
#if defined(NEARCAST_ENABLE_HID_GSTREAMER)
    const bool hidNeedsGStreamer =
        (options.sourceMode == AppSourceMode::Hid || options.sourceMode == AppSourceMode::All) &&
        options.hid.renderBackend == nearcast::media::RenderBackend::GstreamerD3d11;
#else
    const bool hidNeedsGStreamer = false;
#endif
    return airPlayNeedsGStreamer || hidNeedsGStreamer;
}

std::wstring BundledVcRuntimeInstaller()
{
    return JoinPath(JoinPath(ModuleDirectory(), L"runtime\\vcredist"), L"VC_redist.x64.exe");
}

bool EnsureVcRuntimeForGStreamer(const AppOptions& options)
{
    if (!SourceNeedsGStreamer(options)) {
        return true;
    }

    Log::Checkpoint(L"GStreamer VC Runtime prerequisite check");
    const auto initial = nearcast::runtime::CheckVcRuntimePrerequisite();
    Log::Write(
        L"GStreamer VC Runtime detected version=%s installed=%s required=%u.%u.%u.%u status=%s",
        nearcast::runtime::FormatVcRuntimeVersion(initial.installedVersion).c_str(),
        initial.installedVersion.installed ? L"yes" : L"no",
        nearcast::runtime::kMinimumVcRuntimeMajor,
        nearcast::runtime::kMinimumVcRuntimeMinor,
        nearcast::runtime::kMinimumVcRuntimeBuild,
        nearcast::runtime::kMinimumVcRuntimeRevision,
        initial.versionSufficient ? L"ready" : L"upgrade-required");
    if (initial.versionSufficient) {
        return true;
    }

    const std::wstring installer = BundledVcRuntimeInstaller();
    Log::Write(L"GStreamer VC Runtime prerequisite is insufficient; launching bundled installer: %s",
               installer.c_str());
    const auto result = nearcast::runtime::EnsureVcRuntimePrerequisite(installer);
    if (result.versionSufficient) {
        Log::Write(
            L"GStreamer VC Runtime prerequisite ready after install version=%s exitCode=%u rebootRequired=%s",
            nearcast::runtime::FormatVcRuntimeVersion(result.installedVersion).c_str(),
            result.installerExitCode,
            result.rebootRequired ? L"yes" : L"no");
        return true;
    }

    Log::Write(
        L"GStreamer VC Runtime prerequisite failed reason=%s installed=%s exitCode=%u",
        result.failureReason.empty() ? L"unknown" : result.failureReason.c_str(),
        nearcast::runtime::FormatVcRuntimeVersion(result.installedVersion).c_str(),
        result.installerExitCode);
    MessageBoxW(
        nullptr,
        L"NearHub Cast needs Microsoft Visual C++ 2015-2022 Redistributable (x64) 14.44.35211 or newer for GStreamer. The bundled runtime could not be installed. Please allow the administrator prompt and try again.",
        L"NearHub Cast prerequisite required",
        MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    return false;
}

std::wstring EnvironmentVariable(const wchar_t* name)
{
    const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
    if (required == 0) {
        return {};
    }
    std::wstring value(required, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), required);
    if (written == 0 || written >= required) {
        return {};
    }
    value.resize(written);
    return value;
}

bool RunGStreamerD3d11Probe(const std::wstring& inspect, DWORD& exitCode)
{
    exitCode = ERROR_GEN_FAILURE;
    std::wstring commandLine = L"\"" + inspect + L"\" d3d11";
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    if (!CreateProcessW(
            inspect.c_str(),
            commandLine.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NO_WINDOW,
            nullptr,
            nullptr,
            &startup,
            &process)) {
        exitCode = GetLastError();
        return false;
    }

    CloseHandle(process.hThread);
    const DWORD waitResult = WaitForSingleObject(process.hProcess, 60000);
    if (waitResult != WAIT_OBJECT_0) {
        exitCode = waitResult == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
        if (waitResult == WAIT_TIMEOUT) {
            TerminateProcess(process.hProcess, ERROR_TIMEOUT);
            WaitForSingleObject(process.hProcess, 5000);
        }
        CloseHandle(process.hProcess);
        return false;
    }

    const BOOL readExitCode = GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hProcess);
    return readExitCode != FALSE && exitCode == ERROR_SUCCESS;
}

bool EnsureGStreamerD3d11CacheHealthy(const AppOptions& options)
{
    if (!SourceNeedsGStreamer(options)) {
        return true;
    }

    const std::wstring pluginPath = EnvironmentVariable(L"GST_PLUGIN_PATH");
    if (pluginPath.empty()) {
        Log::Write(L"GStreamer startup preflight unavailable because GST_PLUGIN_PATH is empty.");
        return false;
    }

    const std::wstring root = ParentDirectory(ParentDirectory(pluginPath));
    const std::wstring inspect = JoinPath(root, L"bin\\gst-inspect-1.0.exe");
    const std::wstring registry = EnvironmentVariable(L"GST_REGISTRY_1_0");
    if (!PathExists(inspect, false) || registry.empty()) {
        Log::Write(
            L"GStreamer startup preflight unavailable inspect=%s registry=%s",
            PathExists(inspect, false) ? L"present" : L"missing",
            registry.empty() ? L"missing" : registry.c_str());
        return false;
    }

    Log::Checkpoint(L"GStreamer D3D11 startup preflight");
    DWORD exitCode = ERROR_GEN_FAILURE;
    if (RunGStreamerD3d11Probe(inspect, exitCode)) {
        Log::Write(L"GStreamer D3D11 startup preflight passed registry=%s", registry.c_str());
        return true;
    }

    Log::Write(
        L"GStreamer D3D11 startup preflight failed exitCode=%u; refreshing NearHub Cast registry=%s",
        exitCode,
        registry.c_str());
    if (!DeleteFileW(registry.c_str())) {
        const DWORD deleteError = GetLastError();
        if (deleteError != ERROR_FILE_NOT_FOUND) {
            LogHResult(L"DeleteFileW(NearHub Cast GStreamer registry)", HRESULT_FROM_WIN32(deleteError));
            return false;
        }
    }

    exitCode = ERROR_GEN_FAILURE;
    if (RunGStreamerD3d11Probe(inspect, exitCode)) {
        Log::Write(
            L"GStreamer D3D11 startup preflight passed after registry refresh registry=%s",
            registry.c_str());
        return true;
    }

    Log::Write(
        L"GStreamer D3D11 startup preflight failed after registry refresh exitCode=%u registry=%s",
        exitCode,
        registry.c_str());
    return false;
}

void ConfigureProductRuntimeEnvironment()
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
    const bool packagedRuntime = PathExists(packageRuntimeRoot, true);

    std::vector<std::wstring> runtimePaths;
    AddUniqueExistingPath(runtimePaths, JoinPath(packageGStreamerRoot, L"bin"));
    AddUniqueExistingPath(runtimePaths, packageDnssdBin);
    AddUniqueExistingPath(runtimePaths, packageVcpkgBin);
    AddUniqueExistingPath(runtimePaths, packageWebView2Bin);
    if (!packagedRuntime) {
        AddUniqueExistingPath(runtimePaths, NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR);
        AddUniqueExistingPath(runtimePaths, NEARCAST_HID_GSTREAMER_BIN_DIR);
        AddUniqueExistingPath(runtimePaths, NEARCAST_AIRPLAY_DNSSD_BIN_DIR);
        AddUniqueExistingPath(runtimePaths, NEARCAST_AIRPLAY_VCPKG_BIN_DIR);
    }

    for (const auto& path : runtimePaths) {
        const DLL_DIRECTORY_COOKIE cookie = AddDllDirectory(path.c_str());
        if (cookie == nullptr) {
            LogHResult(L"AddDllDirectory(product runtime path)", HResultFromLastError());
        }
        Log::Write(L"NearHub Cast product runtime DLL search path enabled: %s", path.c_str());
    }

    PrependProductRuntimePath(runtimePaths);

    std::vector<std::wstring> gstreamerRoots;
    if (PathExists(packageGStreamerRoot, true)) {
        gstreamerRoots.push_back(packageGStreamerRoot);
    }
    if (!packagedRuntime && IsNonEmptyPath(NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR) &&
        PathExists(NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR, true)) {
        const std::wstring compiledGStreamerRoot = ParentDirectory(NEARCAST_AIRPLAY_GSTREAMER_BIN_DIR);
        if (!compiledGStreamerRoot.empty()) {
            gstreamerRoots.push_back(compiledGStreamerRoot);
        }
    }
    if (!packagedRuntime && IsNonEmptyPath(NEARCAST_HID_GSTREAMER_BIN_DIR) &&
        PathExists(NEARCAST_HID_GSTREAMER_BIN_DIR, true)) {
        const std::wstring hidGStreamerRoot = ParentDirectory(NEARCAST_HID_GSTREAMER_BIN_DIR);
        if (!hidGStreamerRoot.empty()) {
            gstreamerRoots.push_back(hidGStreamerRoot);
        }
    }
    ConfigureGStreamerRuntimeEnvironment(gstreamerRoots);

    if (PathExists(packageDnssdDll, false)) {
        SetEnvironmentVariableLogged(L"NEARCAST_DNSSD_DLL", packageDnssdDll);
    } else if (!packagedRuntime && IsNonEmptyPath(NEARCAST_AIRPLAY_DNSSD_DLL) &&
               PathExists(NEARCAST_AIRPLAY_DNSSD_DLL, false)) {
        if (SetEnvironmentVariableW(L"NEARCAST_DNSSD_DLL", NEARCAST_AIRPLAY_DNSSD_DLL)) {
            Log::Write(L"AirPlay DNSSD runtime pinned: %s", NEARCAST_AIRPLAY_DNSSD_DLL);
        } else {
            LogHResult(L"SetEnvironmentVariableW(NEARCAST_DNSSD_DLL)", HResultFromLastError());
        }
    }
}

HRESULT InitializeProductPrerequisites(const AppOptions& options)
{
    Log::Checkpoint(L"Initialize Product Prerequisites");

    // Product prerequisites run before source hosts and the ControlPlane.
    // Source-specific capability probes remain with their owning source,
    // while process-wide preparation belongs at this stable boundary so
    // future non-media prerequisites can be added without changing startup
    // ordering.
    if (SourceNeedsGStreamer(options)) {
        if (!EnsureVcRuntimeForGStreamer(options)) {
            return HRESULT_FROM_WIN32(ERROR_INSTALL_FAILURE);
        }
        ConfigureProductRuntimeEnvironment();
        if (!EnsureGStreamerD3d11CacheHealthy(options)) {
            MessageBoxW(
                nullptr,
                L"NearHub Cast could not initialize the GStreamer D3D11 plugin after refreshing its cache. Run NearHub Cast GStreamer Diagnostics and check the display driver.",
                L"NearHub Cast GStreamer unavailable",
                MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
            return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
        }
    }

    Log::Write(L"Initialize Product Prerequisites completed.");
    return S_OK;
}

class ScopedServiceHandle {
public:
    ScopedServiceHandle() = default;
    explicit ScopedServiceHandle(SC_HANDLE handle) : handle_(handle) {}
    ~ScopedServiceHandle()
    {
        if (handle_ != nullptr) {
            CloseServiceHandle(handle_);
        }
    }

    ScopedServiceHandle(const ScopedServiceHandle&) = delete;
    ScopedServiceHandle& operator=(const ScopedServiceHandle&) = delete;

    ScopedServiceHandle(ScopedServiceHandle&& other) noexcept : handle_(other.handle_)
    {
        other.handle_ = nullptr;
    }

    ScopedServiceHandle& operator=(ScopedServiceHandle&& other) noexcept
    {
        if (this != &other) {
            if (handle_ != nullptr) {
                CloseServiceHandle(handle_);
            }
            handle_ = other.handle_;
            other.handle_ = nullptr;
        }
        return *this;
    }

    explicit operator bool() const { return handle_ != nullptr; }
    SC_HANDLE get() const { return handle_; }

private:
    SC_HANDLE handle_ = nullptr;
};

const wchar_t* ServiceStateName(DWORD state)
{
    switch (state) {
    case SERVICE_STOPPED:
        return L"stopped";
    case SERVICE_START_PENDING:
        return L"start-pending";
    case SERVICE_STOP_PENDING:
        return L"stop-pending";
    case SERVICE_RUNNING:
        return L"running";
    case SERVICE_CONTINUE_PENDING:
        return L"continue-pending";
    case SERVICE_PAUSE_PENDING:
        return L"pause-pending";
    case SERVICE_PAUSED:
        return L"paused";
    default:
        return L"unknown";
    }
}

bool QueryServiceStatusProcess(SC_HANDLE service, SERVICE_STATUS_PROCESS& status)
{
    DWORD bytesNeeded = 0;
    if (!QueryServiceStatusEx(service,
                              SC_STATUS_PROCESS_INFO,
                              reinterpret_cast<LPBYTE>(&status),
                              sizeof(status),
                              &bytesNeeded)) {
        LogHResult(L"QueryServiceStatusEx(Bonjour)", HResultFromLastError());
        return false;
    }
    return true;
}

DWORD ServiceWaitIntervalMs(DWORD waitHint)
{
    DWORD interval = waitHint / 10;
    if (interval < 250) {
        interval = 250;
    }
    if (interval > 1000) {
        interval = 1000;
    }
    return interval;
}

bool WaitForServiceRunning(SC_HANDLE service, const wchar_t* serviceName, DWORD timeoutMs)
{
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    DWORD lastState = 0;
    for (;;) {
        SERVICE_STATUS_PROCESS status = {};
        if (!QueryServiceStatusProcess(service, status)) {
            return false;
        }

        if (status.dwCurrentState != lastState) {
            Log::Write(L"AirPlay Bonjour service '%s' state: %s",
                       serviceName,
                       ServiceStateName(status.dwCurrentState));
            lastState = status.dwCurrentState;
        }

        if (status.dwCurrentState == SERVICE_RUNNING) {
            return true;
        }
        if (status.dwCurrentState == SERVICE_STOPPED) {
            return false;
        }
        if (GetTickCount64() >= deadline) {
            Log::Write(L"AirPlay Bonjour service '%s' did not reach running state within %u ms.",
                       serviceName,
                       timeoutMs);
            return false;
        }

        Sleep(ServiceWaitIntervalMs(status.dwWaitHint));
    }
}

bool RunElevatedProcessAndWait(const wchar_t* file,
                               const std::wstring& parameters,
                               DWORD timeoutMs,
                               const wchar_t* action,
                               DWORD& exitCode)
{
    exitCode = ERROR_GEN_FAILURE;

    SHELLEXECUTEINFOW execute = {};
    execute.cbSize = sizeof(execute);
    execute.fMask = SEE_MASK_NOCLOSEPROCESS;
    execute.lpVerb = L"runas";
    execute.lpFile = file;
    execute.lpParameters = parameters.c_str();
    execute.nShow = SW_HIDE;

    if (!ShellExecuteExW(&execute)) {
        const DWORD error = GetLastError();
        if (error == ERROR_CANCELLED) {
            Log::Write(L"%s was canceled by the user.", action);
        } else {
            LogHResult(action, HRESULT_FROM_WIN32(error));
        }
        return false;
    }

    if (execute.hProcess == nullptr) {
        Log::Write(L"%s launched without a process handle; continuing with runtime checks.", action);
        exitCode = ERROR_SUCCESS;
        return true;
    }

    const DWORD waitResult = WaitForSingleObject(execute.hProcess, timeoutMs);
    if (waitResult == WAIT_TIMEOUT) {
        CloseHandle(execute.hProcess);
        exitCode = ERROR_TIMEOUT;
        Log::Write(L"%s did not finish within %u ms; AirPlay startup will continue.", action, timeoutMs);
        return false;
    }
    if (waitResult != WAIT_OBJECT_0) {
        const HRESULT hr = HResultFromLastError();
        CloseHandle(execute.hProcess);
        LogHResult(action, hr);
        return false;
    }

    if (!GetExitCodeProcess(execute.hProcess, &exitCode)) {
        const HRESULT hr = HResultFromLastError();
        CloseHandle(execute.hProcess);
        LogHResult(action, hr);
        return false;
    }
    CloseHandle(execute.hProcess);

    Log::Write(L"%s finished with exit code %u.", action, exitCode);
    return true;
}

struct BonjourServiceProbe {
    bool found = false;
    bool running = false;
    bool versionSufficient = false;
    std::wstring executablePath;
    std::array<std::uint16_t, 4> version = {};
};

constexpr std::array<std::uint16_t, 4> kMinimumBonjourVersion = {3, 0, 0, 0};

std::wstring ExecutablePathFromCommandLine(const std::wstring& commandLine)
{
    if (commandLine.empty()) {
        return {};
    }
    if (commandLine.front() == L'"') {
        const size_t closingQuote = commandLine.find(L'"', 1);
        return closingQuote == std::wstring::npos
            ? std::wstring()
            : commandLine.substr(1, closingQuote - 1);
    }
    const size_t separator = commandLine.find_first_of(L" \t");
    return commandLine.substr(0, separator);
}

bool QueryServiceExecutablePath(SC_HANDLE service, std::wstring& path)
{
    DWORD required = 0;
    QueryServiceConfigW(service, nullptr, 0, &required);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || required == 0) {
        LogHResult(L"QueryServiceConfigW(Bonjour size)", HResultFromLastError());
        return false;
    }
    std::vector<BYTE> buffer(required);
    auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer.data());
    if (!QueryServiceConfigW(service, config, required, &required)) {
        LogHResult(L"QueryServiceConfigW(Bonjour)", HResultFromLastError());
        return false;
    }
    path = ExecutablePathFromCommandLine(config->lpBinaryPathName != nullptr
        ? config->lpBinaryPathName
        : L"");
    return !path.empty();
}

bool QueryFileVersion(const std::wstring& path, std::array<std::uint16_t, 4>& version)
{
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (size == 0) {
        return false;
    }
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) {
        return false;
    }
    VS_FIXEDFILEINFO* info = nullptr;
    UINT infoSize = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &infoSize) ||
        info == nullptr || infoSize < sizeof(VS_FIXEDFILEINFO)) {
        return false;
    }
    version = {
        static_cast<std::uint16_t>(HIWORD(info->dwProductVersionMS)),
        static_cast<std::uint16_t>(LOWORD(info->dwProductVersionMS)),
        static_cast<std::uint16_t>(HIWORD(info->dwProductVersionLS)),
        static_cast<std::uint16_t>(LOWORD(info->dwProductVersionLS))};
    return true;
}

BonjourServiceProbe QueryBonjourServiceByName(SC_HANDLE serviceManager,
                                               const wchar_t* serviceName,
                                               bool allowStart)
{
    BonjourServiceProbe probe = {};
    bool canStart = allowStart;
    const DWORD requestedAccess = SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG |
        (allowStart ? SERVICE_START : 0);
    ScopedServiceHandle service(OpenServiceW(serviceManager,
                                             serviceName,
                                             requestedAccess));
    if (!service) {
        const DWORD openError = GetLastError();
        if (openError == ERROR_SERVICE_DOES_NOT_EXIST) {
            return probe;
        }

        if (!allowStart) {
            if (openError == ERROR_ACCESS_DENIED) {
                Log::Write(L"AirPlay Bonjour service '%s' exists but cannot be queried by this user.",
                           serviceName);
                probe.found = true;
            } else {
                LogHResult((std::wstring(L"OpenServiceW(") + serviceName + L")").c_str(),
                           HRESULT_FROM_WIN32(openError));
            }
            return probe;
        }

        canStart = false;
        service = ScopedServiceHandle(OpenServiceW(
            serviceManager, serviceName, SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG));
        if (!service) {
            if (openError == ERROR_ACCESS_DENIED) {
                Log::Write(L"AirPlay Bonjour service '%s' exists but cannot be queried by this user.",
                           serviceName);
                probe.found = true;
            } else {
                LogHResult((std::wstring(L"OpenServiceW(") + serviceName + L")").c_str(),
                           HRESULT_FROM_WIN32(openError));
            }
            return probe;
        }
    }

    probe.found = true;

    if (!QueryServiceExecutablePath(service.get(), probe.executablePath) ||
        !QueryFileVersion(probe.executablePath, probe.version)) {
        Log::Write(L"AirPlay Bonjour service '%s' version could not be determined from %s.",
                   serviceName,
                   probe.executablePath.empty() ? L"<unknown>" : probe.executablePath.c_str());
        return probe;
    }
    probe.versionSufficient = probe.version >= kMinimumBonjourVersion;
    Log::Write(L"AirPlay Bonjour service '%s' executable=%s version=%u.%u.%u.%u minimum=3.0.0.0",
               serviceName,
               probe.executablePath.c_str(),
               probe.version[0], probe.version[1], probe.version[2], probe.version[3]);
    if (!probe.versionSufficient) {
        Log::Write(L"AirPlay Bonjour service '%s' requires an upgrade before it can be used.", serviceName);
        return probe;
    }

    SERVICE_STATUS_PROCESS status = {};
    if (!QueryServiceStatusProcess(service.get(), status)) {
        return probe;
    }

    Log::Write(L"AirPlay Bonjour service '%s' detected: state=%s",
               serviceName,
               ServiceStateName(status.dwCurrentState));

    if (status.dwCurrentState == SERVICE_RUNNING) {
        probe.running = true;
        return probe;
    }

    if (status.dwCurrentState == SERVICE_START_PENDING) {
        probe.running = WaitForServiceRunning(service.get(), serviceName, 12000);
        return probe;
    }

    if (status.dwCurrentState != SERVICE_STOPPED && status.dwCurrentState != SERVICE_PAUSED) {
        probe.running = WaitForServiceRunning(service.get(), serviceName, 12000);
        return probe;
    }

    if (!allowStart) {
        return probe;
    }

    bool localStartAttempted = false;
    if (canStart) {
        if (StartServiceW(service.get(), 0, nullptr)) {
            localStartAttempted = true;
            Log::Write(L"AirPlay Bonjour service '%s' start requested.", serviceName);
        } else {
            const DWORD startError = GetLastError();
            if (startError == ERROR_SERVICE_ALREADY_RUNNING) {
                probe.running = true;
                return probe;
            }
            if (startError == ERROR_ACCESS_DENIED) {
                canStart = false;
                Log::Write(L"AirPlay Bonjour service '%s' requires elevation to start.", serviceName);
            } else {
                LogHResult((std::wstring(L"StartServiceW(") + serviceName + L")").c_str(),
                           HRESULT_FROM_WIN32(startError));
            }
        }
    }

    if (!localStartAttempted && !canStart) {
        const std::wstring params = std::wstring(L"start \"") + serviceName + L"\"";
        DWORD exitCode = ERROR_GEN_FAILURE;
        RunElevatedProcessAndWait(L"sc.exe",
                                  params,
                                  30000,
                                  L"Elevated Bonjour service start",
                                  exitCode);
    }

    probe.running = WaitForServiceRunning(service.get(), serviceName, 15000);
    return probe;
}

bool ProbeBonjourServiceAvailable()
{
    Log::Checkpoint(L"AirPlay Bonjour read-only service probe");
    ScopedServiceHandle serviceManager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!serviceManager) {
        LogHResult(L"OpenSCManagerW(Bonjour probe)", HResultFromLastError());
        return false;
    }

    for (const wchar_t* serviceName : {L"Bonjour Service", L"mDNSResponder"}) {
        const BonjourServiceProbe probe =
            QueryBonjourServiceByName(serviceManager.get(), serviceName, false);
        if (probe.versionSufficient && probe.running) {
            Log::Write(L"AirPlay Bonjour read-only probe ready: service=%s version=%u.%u.%u.%u.",
                       serviceName,
                       probe.version[0], probe.version[1], probe.version[2], probe.version[3]);
            return true;
        }
    }
    Log::Write(L"AirPlay Bonjour read-only probe did not find a running service at version 3.0.0.0 or newer.");
    return false;
}

std::wstring FindBundledBonjourInstaller()
{
    const std::wstring bonjourDir = JoinPath(JoinPath(ModuleDirectory(), L"runtime"), L"bonjour");
    const std::wstring bonjour64 = JoinPath(bonjourDir, L"Bonjour64.msi");
    if (PathExists(bonjour64, false)) {
        return bonjour64;
    }
    return {};
}

bool EnsureBonjourServiceAvailable()
{
    Log::Checkpoint(L"AirPlay Bonjour service check");

    ScopedServiceHandle serviceManager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!serviceManager) {
        LogHResult(L"OpenSCManagerW(Bonjour)", HResultFromLastError());
        Log::Write(L"AirPlay discovery may fail because Bonjour service state could not be checked.");
        return false;
    }

    bool anyServiceFound = false;
    bool anyCompatibleServiceFound = false;
    for (const wchar_t* serviceName : {L"Bonjour Service", L"mDNSResponder"}) {
        const BonjourServiceProbe probe =
            QueryBonjourServiceByName(serviceManager.get(), serviceName, true);
        anyServiceFound = anyServiceFound || probe.found;
        anyCompatibleServiceFound = anyCompatibleServiceFound || probe.versionSufficient;
        if (probe.versionSufficient && probe.running) {
            Log::Write(L"AirPlay Bonjour service ready: %s", serviceName);
            return true;
        }
    }

    if (anyCompatibleServiceFound) {
        Log::Write(L"AirPlay Bonjour service is installed but not running; AirPlay discovery may fail.");
        return false;
    }

    const std::wstring installer = FindBundledBonjourInstaller();
    if (installer.empty()) {
        Log::Write(L"AirPlay Bonjour service is missing or older than 3.0.0.0 and runtime\\bonjour\\Bonjour64.msi was not found.");
        return false;
    }

    Log::Write(L"AirPlay Bonjour service is %s; launching bundled x64 installer: %s",
               anyServiceFound ? L"older than 3.0.0.0" : L"not installed",
               installer.c_str());
    const std::wstring params = std::wstring(L"/i \"") + installer + L"\" /qn /norestart";
    const std::vector<std::uint32_t> retryDelaysMilliseconds = {5000, 15000, 30000};
    nearcast::runtime::BonjourInstallRetryCallbacks callbacks;
    callbacks.install = [&](std::size_t, std::size_t) {
        DWORD exitCode = ERROR_GEN_FAILURE;
        const bool installerFinished = RunElevatedProcessAndWait(L"msiexec.exe",
                                                                 params,
                                                                 120000,
                                                                 L"Bonjour installer",
                                                                 exitCode);
        return nearcast::runtime::BonjourInstallerAttempt{installerFinished, exitCode};
    };
    callbacks.serviceReady = [&]() {
        for (const wchar_t* serviceName : {L"Bonjour Service", L"mDNSResponder"}) {
            const BonjourServiceProbe probe =
                QueryBonjourServiceByName(serviceManager.get(), serviceName, false);
            if (probe.versionSufficient && probe.running) {
                Log::Write(L"AirPlay Bonjour service ready during installer recovery: service=%s version=%u.%u.%u.%u.",
                           serviceName,
                           probe.version[0], probe.version[1], probe.version[2], probe.version[3]);
                return true;
            }
        }
        return false;
    };
    callbacks.serviceReadyAfterInstall = [&]() {
        for (const wchar_t* serviceName : {L"Bonjour Service", L"mDNSResponder"}) {
            const BonjourServiceProbe probe =
                QueryBonjourServiceByName(serviceManager.get(), serviceName, true);
            if (probe.versionSufficient && probe.running) {
                Log::Write(L"AirPlay Bonjour service ready after installer success: service=%s version=%u.%u.%u.%u.",
                           serviceName,
                           probe.version[0], probe.version[1], probe.version[2], probe.version[3]);
                return true;
            }
        }
        return false;
    };
    callbacks.sleep = [](std::uint32_t delayMilliseconds) { Sleep(delayMilliseconds); };
    callbacks.observe = [](const nearcast::runtime::BonjourInstallRetryEvent& event) {
        using EventKind = nearcast::runtime::BonjourInstallRetryEventKind;
        switch (event.kind) {
        case EventKind::AttemptStarting:
            Log::Write(L"Bonjour installer attempt %zu/%zu starting.",
                       event.attempt,
                       event.maximumAttempts);
            break;
        case EventKind::BusyImmediateProbe:
            Log::Write(L"Bonjour installer attempt %zu/%zu returned 1618; immediate service probe ready=%s.",
                       event.attempt,
                       event.maximumAttempts,
                       event.serviceReady ? L"true" : L"false");
            break;
        case EventKind::RetryWaiting:
            Log::Write(L"Another Windows installation is running; Bonjour installer attempt %zu/%zu will retry in %u seconds.",
                       event.attempt,
                       event.maximumAttempts,
                       event.delayMilliseconds / 1000);
            break;
        case EventKind::BusyDelayedProbe:
            Log::Write(L"Bonjour service probe after waiting %u seconds for attempt %zu/%zu ready=%s.",
                       event.delayMilliseconds / 1000,
                       event.attempt,
                       event.maximumAttempts,
                       event.serviceReady ? L"true" : L"false");
            break;
        case EventKind::ReadyAfterInstall:
            Log::Write(L"Bonjour installer attempt %zu/%zu completed and the service is ready; exitCode=%u.",
                       event.attempt,
                       event.maximumAttempts,
                       event.exitCode);
            break;
        case EventKind::InstallerFailed:
            Log::Write(L"Bonjour installer attempt %zu/%zu failed without retry; finished=%s exitCode=%u.",
                       event.attempt,
                       event.maximumAttempts,
                       event.installerFinished ? L"true" : L"false",
                       event.exitCode);
            break;
        case EventKind::ServiceUnavailableAfterInstall:
            Log::Write(L"Bonjour installer attempt %zu/%zu completed with exitCode=%u, but Bonjour 3.0.0.0 or newer is still unavailable.",
                       event.attempt,
                       event.maximumAttempts,
                       event.exitCode);
            break;
        case EventKind::BusyRetriesExhausted:
            Log::Write(L"Bonjour installer busy retries exhausted: attempts=%zu lastExitCode=%u.",
                       event.attempt,
                       event.exitCode);
            break;
        case EventKind::AttemptFinished:
            break;
        }
    };

    const nearcast::runtime::BonjourInstallRetryResult installResult =
        nearcast::runtime::RunBonjourInstallWithRetry(retryDelaysMilliseconds, callbacks);
    if (installResult.success) {
        return true;
    }

    Log::Write(L"Bonjour service is still unavailable after bounded install attempts; attempts=%zu lastExitCode=%u. AirPlay discovery may fail.",
               installResult.attempts,
               installResult.lastExitCode);
    return false;
}
#endif

#if !defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY) && !defined(NEARCAST_ENABLE_HID_GSTREAMER)
HRESULT InitializeProductPrerequisites(const AppOptions& options)
{
    (void)options;
    Log::Checkpoint(L"Initialize Product Prerequisites");
    Log::Write(L"Initialize Product Prerequisites completed; no optional runtime prerequisites enabled.");
    return S_OK;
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

nlohmann::json ObjectSection(const nlohmann::json& value, const char* key)
{
    if (!value.is_object()) {
        return nlohmann::json::object();
    }
    const auto it = value.find(key);
    return it != value.end() && it->is_object() ? *it : nlohmann::json::object();
}

std::string JsonString(const nlohmann::json& value, const char* key, std::string fallback)
{
    if (value.is_object()) {
        const auto it = value.find(key);
        if (it != value.end() && it->is_string()) {
            return it->get<std::string>();
        }
    }
    return fallback;
}

bool JsonBool(const nlohmann::json& value, const char* key, bool fallback)
{
    if (value.is_object()) {
        const auto it = value.find(key);
        if (it != value.end() && it->is_boolean()) {
            return it->get<bool>();
        }
    }
    return fallback;
}

std::uint32_t JsonU32(const nlohmann::json& value, const char* key, std::uint32_t fallback)
{
    if (!value.is_object()) {
        return fallback;
    }
    const auto it = value.find(key);
    if (it == value.end()) {
        return fallback;
    }
    if (it->is_number_unsigned()) {
        const auto raw = it->get<std::uint64_t>();
        return raw <= static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max())
            ? static_cast<std::uint32_t>(raw)
            : fallback;
    }
    if (it->is_number_integer()) {
        const auto signedValue = it->get<std::int64_t>();
        return signedValue >= 0 ? static_cast<std::uint32_t>(signedValue) : fallback;
    }
    return fallback;
}

nlohmann::json JsonValueOrNull(const nlohmann::json& value, const char* key)
{
    if (value.is_object()) {
        const auto it = value.find(key);
        if (it != value.end()) {
            return *it;
        }
    }
    return nlohmann::json(nullptr);
}

CastSource SourceFromControlParam(const nlohmann::json& params, CastSource active)
{
    const std::string source = params.value("source", std::string("active"));
    if (source == "hid") {
        return CastSource::Hid;
    }
    if (source == "airplay") {
        return CastSource::AirPlay;
    }
    if (source == "none") {
        return CastSource::None;
    }
    return active;
}

nlohmann::json NormalizeSessionState(const nlohmann::json& snapshot)
{
    const nlohmann::json receiver = ObjectSection(snapshot, "receiver");
    const nlohmann::json session = ObjectSection(snapshot, "session");
    const std::string receiverState = JsonString(receiver, "state", "disabled");
    const std::string receiverPhase =
        JsonString(session, "receiverPhase", JsonString(receiver, "receiverPhase", "idle"));

    nlohmann::json result = {
        {"receiverState", receiverState},
        {"receiverPhase", receiverPhase},
    };
    if (session.contains("sessionId")) {
        result["sessionId"] = session["sessionId"];
    }
    if (session.contains("sessionState")) {
        result["sessionState"] = session["sessionState"];
    }
    if (session.contains("protocol")) {
        result["protocol"] = session["protocol"];
    }
    if (session.contains("sourceName")) {
        result["source"] = session["sourceName"];
    }
    const nlohmann::json backend = ObjectSection(snapshot, "backend");
    if (backend.contains("displayName")) {
        result["airPlayName"] = backend["displayName"];
    }
    return result;
}

nlohmann::json NormalizePinCodeConfig(const nlohmann::json& raw)
{
    const bool enabled = JsonBool(raw, "supported", false) && !JsonBool(raw, "notApplicable", false);
    const bool hasPinCode = JsonBool(raw, "hasPinCode", false);
    nlohmann::json result = {
        {"enabled", enabled},
        {"hasPinCode", hasPinCode},
    };
    const nlohmann::json pinCode = JsonValueOrNull(raw, "pinCode");
    if (!pinCode.is_null()) {
        result["pinCode"] = pinCode;
    }
    if (raw.contains("redacted")) {
        result["redacted"] = raw["redacted"];
    }
    if (raw.contains("visible")) {
        result["visibility"] = JsonBool(raw, "visible", false) ? "visible" : "hidden";
    }
    if (raw.contains("mode")) {
        result["generatedBy"] = raw["mode"];
    }
    return result;
}

nlohmann::json NormalizeAudioState(const nlohmann::json& raw)
{
    const bool enabled = JsonBool(raw, "enabled", false);
    const bool muted = JsonBool(raw, "muted", false);
    const bool effectivePlayback = JsonBool(raw, "effectivePlayback", enabled && !muted);
    const bool supportsAudioDelay = JsonBool(raw, "supportsAudioDelay", false);
    return {
        {"enabled", enabled},
        {"muted", muted},
        {"effectivePlayback", effectivePlayback},
        {"audioDelayMs", JsonU32(raw, "audioDelayMs", 0)},
        {"supportsAudioDelay", supportsAudioDelay},
        {"defaultAudioDelayMs", JsonU32(raw, "defaultAudioDelayMs", 0)},
        {"maxAudioDelayMs", JsonU32(raw, "maxAudioDelayMs", supportsAudioDelay ? 1000 : 0)},
    };
}

nlohmann::json NormalizeWindowState(const nlohmann::json& raw)
{
    const bool hasWindow = JsonBool(raw, "hasWindow", false);
    const bool visible = JsonBool(raw, "visible", false);
    return {
        {"hasWindow", hasWindow},
        {"visible", visible},
        {"mode", JsonString(raw, "mode", hasWindow ? "normal" : "hidden")},
        {"fullscreen", JsonBool(raw, "fullscreen", false)},
        {"alwaysOnTop", JsonBool(raw, "alwaysOnTop", false)},
    };
}

nlohmann::json NormalizeBackendStatus(const nlohmann::json& raw, std::string backendType)
{
    const bool connected = JsonBool(raw, "connected", false);
    const bool discoverable = JsonBool(raw, "discoverable", connected);
    nlohmann::json result = {
        {"backendType", JsonString(raw, "backendType", std::move(backendType))},
        {"state", JsonString(raw, "state", "disabled")},
        {"discoverable", discoverable},
        {"restartInProgress", JsonBool(raw, "restartInProgress", false)},
    };
    if (raw.contains("displayName")) {
        result["displayName"] = raw["displayName"];
    }
    if (raw.contains("connected")) {
        result["connected"] = raw["connected"];
    }
    if (raw.contains("websocketPort")) {
        result["websocketPort"] = raw["websocketPort"];
    }
    return result;
}

nlohmann::json NormalizeFlowControlState(const nlohmann::json& raw)
{
    nlohmann::json result = {
        {"targetRenderFps", JsonValueOrNull(raw, "targetRenderFps")},
        {"dropMode", JsonString(raw, "dropMode", "drop-late")},
        {"videoQueueFrames", raw.value("videoQueueFrames", 0)},
        {"lateFrameThresholdMs", JsonValueOrNull(raw, "lateFrameThresholdMs")},
        {"overlayEnabled", JsonBool(raw, "overlayEnabled", false)},
    };

    constexpr std::string_view optionalFields[] = {
        "source",
        "sourceVideo",
        "provider",
        "configuredVideoCodec",
        "requestedVideoCodec",
        "negotiatedVideoCodec",
        "deviceVideoCodecs",
        "runtimeVideoCodecs",
        "videoOpenRequestCodec",
        "videoDecodeCodec",
        "videoCodecDecodeBypassed",
        "videoCodecCapabilitiesBypassed",
        "videoCapabilitiesLastStatus",
        "videoCapabilitiesLastError",
        "videoOpenStreamAttempts",
        "videoOpenLastStatus",
        "videoOpenLastError",
        "videoOpenLastRequest",
        "videoCodecFallbackReason",
        "mediaLease",
        "mode",
        "configuredRenderBackend",
        "effectiveRenderBackend",
        "fallbackReason",
        "fallbackCount",
        "fallbackEpoch",
        "pipelineState",
        "videoPipelineState",
        "audioPipelineState",
        "backendSessionSerial",
        "backendHandoffEpoch",
        "gstreamerPlayoutDelayMs",
        "pipelineCaps",
        "pipelineMemoryType",
        "pipelineGpuAdapter",
        "pipelineGpuAdapterLuid",
        "gpuMemoryBudgetBytes",
        "gpuMemoryUsageBytes",
        "deviceRemovedReason",
        "gstreamerVersion",
        "appsrcBackpressure",
        // Keep the complete non-blocking Gst funnel visible to the control
        // plane.  These fields are produced from relaxed snapshots by the
        // media status path; filtering them here made the overlay/control
        // clients report only input/render rates even though decode and sink
        // counters were being collected correctly.
        "submitted",
        "decoded",
        "videoInput",
        "videoSubmitted",
        "videoDecoded",
        "videoSink",
        "videoCorrelatedPresented",
        "videoPresentSignals",
        "videoSinkRendered",
        "videoSinkDropped",
        "videoCorrelationDropped",
        "videoInputKeyframes",
        "videoSubmittedKeyframes",
        "videoDecodedKeyframes",
        "videoSinkKeyframes",
        "videoPresentedKeyframes",
        "videoTimestampClamps",
        "videoUnsafeDiscontinuities",
        "rendered",
        "dropped",
        "backendDropped",
        "qos",
        "backendQueuedBuffers",
        "backendQueuedBytes",
        "videoAppsrcLevelBuffers",
        "videoAppsrcLevelBytes",
        "audioAppsrcLevelBuffers",
        "audioAppsrcLevelBytes",
        "audioAppsrcQueueMs",
        "audioInput",
        "audioSubmitted",
        "audioDecoded",
        "audioSink",
        "audioInputFps",
        "audioSubmitFps",
        "audioDecodeFps",
        "audioSinkFps",
        "audioBackpressure",
        "audioQueueLevelBuffers",
        "audioQueueLevelBytes",
        "audioQueueLevelTimeNs",
        "audioGstQueueMs",
        "audioSinkRendered",
        "audioSinkDropped",
        "audioSinkStatsValid",
        "audioPtsMonotonicClamps",
        "audioRecoveryAction",
        "audioSegmentId",
        "audioSegmentFirstCursorUs",
        "audioSegmentFirstSamples",
        "audioDeviceTimestampJumps",
        "audioTimelineReanchors",
        "audioDevicePhaseErrorNs",
        "audioClockState",
        "audioGapReason",
        "audioPhaseErrorMs",
        "audioSourcePhaseDebtMs",
        "audioPlayoutQueueMs",
        "audioSinkStallMs",
        "audioRateEstimatePpm",
        "audioRateCorrectionPpm",
        "audioRephaseCount",
        "audioCatchupCount",
        "audioCatchupDroppedAu",
        "audioLastPacketAgeMs",
        "audioFeederQueueMs",
        "audioCoreQueueMs",
        "lastBackendAudioPtsNs",
        "lastBackendAudioSinkPtsNs",
        "pendingTimestampDepth",
        "presentReadyDepth",
        "lastBackendVideoSourceTimestampUs",
        "lastBackendVideoPtsNs",
        "lastBackendVideoDurationNs",
        "lastBackendSinkPtsNs",
        "lastBackendPresentedPtsNs",
        "pipelineRunningTimeNs",
        "videoPtsAheadNs",
        "sinkPtsAheadNs",
        "sourceToSubmitMs",
        "submitToDecodeMs",
        "decodeToPresentMs",
        "initialBufferMs",
        "inputFps",
        "submitFps",
        "decodeFps",
        "sinkFps",
        "correlatedRenderFps",
        "renderFps",
        "videoQueueBytes",
        "videoQueueDepth",
        "videoQueueLimitFrames",
        "maxQueueLatencyMs",
        "catchUpRecoveryBufferMs",
        "queueLatencyMs",
        "frontQueueAgeMs",
        "frontLateMs",
        "queueSpanMs",
        "maxObservedVideoQueueFrames",
        "droppedFrames",
        "queueDroppedFrames",
        "lateFrames",
        "resyncs",
        "catchUps",
        "lastCatchUpDroppedFrames",
        "lastCatchUpDroppedBytes",
        "lastCatchUpLateMs",
        "lastCatchUpQueueSpanMs",
        "waitingForVideoKeyframe",
        "videoRecoveryState",
        "lastRecoveryReason",
        "videoSequenceGaps",
        "videoSequenceDrops",
        "explicitDiscontinuities",
        "videoTimestampDiscontinuities",
        "eofCompletedFrames",
        "recoveryRequests",
        "decoderFlushRecoveries",
        "decoderRecreateFallbacks",
        "decodedQueueDepth",
        "decodedQueueCapacity",
        "decodedFramesDropped",
        "presentBusyDrops",
        "codecApiLowLatencyEnabled",
        "mfLowLatencyEnabled",
        "auAssemblyMs",
        "queueLatencyWindowMs",
        "decodeMs",
        "presentCallMs",
        "presentIntervalMs",
        "rendererWaitingForVideoStream",
        "productStopLatched",
        "productStopReason",
        "productStopVideoStreamId",
        "productStopAudioStreamId",
        "handoffEpoch",
        "handoffState",
        "handoffWaitMs",
        "handoffDroppedAudioAu",
        "handoffDroppedVideoAu",
        "handoffResetVideoEpoch",
        "handoffResetAudioEpoch",
        "handoffFirstVideoCursor",
        "handoffFirstAudioCursor",
        "handoffLatestVideoCursor",
        "handoffBoundaryCursor",
        "handoffVideoReady",
        "handoffAudioReady",
        "mediaDispatchLockWaitMs",
        "mediaDispatchLockMaxWaitMs",
        "openedVideoStreamId",
        "openedAudioStreamId",
        "lateKeyframeRebases",
        "videoKeyframes",
        "lastKeyframeIntervalMs",
        "maxKeyframeIntervalMs",
        "lastKeyframeBytes",
        "maxKeyframeBytes",
        "slowVideoDeliveries",
        "lastVideoDeliveryMs",
        "maxVideoDeliveryMs",
        "lastLateDropMs",
        "maxLateDropMs",
        "lastLateKeyframeRebaseMs",
        "maxLateKeyframeRebaseMs",
        "lastLateDropQueueFrames",
        "lastLateDropBytes",
        "lastLateDropCursor",
        "lastLateDropKeyframe",
        "mediaCoreVideoReceived",
        "mediaCoreAudioReceived",
        "mediaCoreVideoDelivered",
        "mediaCoreAudioDelivered",
        "lastVideoAgeMs",
        "lastAudioAgeMs",
        "lastVideoCursor",
        "lastAudioCursor",
        "avDeltaUs",
        "avSyncMode",
        "latestPacketAvDeltaUs",
        "inputAvDeltaUs",
        "mediaAvDeltaUs",
        "playoutAvDeltaUs",
        "audioBufferedMs",
        "audioSinkBufferTimeUs",
        "audioSinkLatencyTimeUs",
        "audioClockDriftPpm",
        "audioClockStatsValid",
        "audioPlaybackClockValid",
        "audioMasterFallback",
        "audioPlaybackMediaUs",
        "lastAudioMediaUs",
        "lastVideoMediaUs",
        "lastPresentedVideoMediaUs",
        "keyframeRequestCount",
        "hidQueuedReports",
        "hidReadReports",
        "hidWriteReports",
        "hidDrainMode",
        "lastHidDrainPasses",
        "maxObservedHidDrainPasses",
        "hidConnected",
        "hidPlugArrivals",
        "hidPlugRemovals",
        "hidHotplugArrivals",
        "hidHotplugRemovals",
        "hidDisconnectCleanups",
        "hidReconnects",
        "hidOpenFailures",
        "hidOpenSuccesses",
        "hidReadErrors",
        "hidWriteErrors",
        "hidReadTimeouts",
        "hidDroppedReportIds",
        "hidLastDeviceEvent",
        "hidLastDeviceReason",
        "hidLastDeviceEventAgeSec",
        "bridgeVideoFrames",
        "bridgeAudioFrames",
        "bridgeUnsupportedKindDrops",
        "bridgeUnsupportedCodecDrops",
        "relayPublishedFrames",
        "relayReadFrames",
        "relayDroppedFrames",
        "relayDroppedBytes",
        "relayQueuedFrames",
        "relayQueuedBytes",
        "relayQueueLimitFrames",
        "consumedFrames",
        "mediaLifecycleGateAvailable",
        "mediaLifecycleTerminalActions",
        "mediaLifecycleReplacementActions",
        "mediaLifecycleStaleFrameDrops",
        "mediaLifecycleAwaitingVideoKeyFrame",
        "transportOpen",
        "transportQueuedReports",
        "transportReadReports",
        "transportWriteReports",
        "transportReadErrors",
        "transportWriteErrors",
        "transportDroppedReports",
        "transportNegotiatedInputReportSize",
        "transportNegotiatedOutputReportSize",
        "transportReadBufferSize",
        "transportPreferredFrameSize",
        "transportLastEvent",
        "transportLastError",
        "transportActiveVideoStreamId",
        "transportActiveAudioStreamId",
        "transportActiveMediaStreams",
        "transportLastMediaSourceEventId",
        "transportLastMediaSourceEventName",
        "transportLastMediaSourceEventSource",
        "transportLastMediaSourceEventState",
        "transportLastMediaSourceEventReason",
        "transportLastMediaSourceEventHasActiveStreamId",
        "transportLastMediaSourceEventActiveStreamId",
        "audioDelayMs",
        "audioDelayBufferedBytes",
        "audioDelayBufferedMs",
        "audioDelayActualMs",
        "audioDelayTargetBytes",
        "audioDelayTargetMs",
        "audioDelayBacklogBytes",
        "audioDelayBacklogMs",
        "audioDelayMaxBufferedBytes",
        "audioDelayMaxBufferedMs",
        "audioDelayQueueCapBytes",
        "audioDelayQueueCapMs",
        "audioDelayMaxObservedBufferedBytes",
        "audioDelayMaxObservedBufferedMs",
        "audioDelayTrimDrops",
        "audioDelayTrimmedBytes",
        "audioDelayPrimed",
        "audioDelayBacklogActive",
        "audioWasapiOverflowActive",
        "audioWasapiOverflowDropsTotal",
        "seqGaps",
        "unknownChunks",
    };
    for (const auto field : optionalFields) {
        if (raw.contains(field)) {
            result[std::string(field)] = raw.at(field);
        }
    }
    return result;
}

std::string PublishStateFromBackend(const nlohmann::json& backend)
{
    const std::string state = JsonString(backend, "state", "disabled");
    if (JsonBool(backend, "restartInProgress", false) || state == "restarting") {
        return "republishing";
    }
    if (JsonBool(backend, "discoverable", false) || state == "ready") {
        return "published";
    }
    if (state == "starting") {
        return "pending";
    }
    return "unpublished";
}

std::string WideToUtf8(const std::wstring& value)
{
    if (value.empty()) {
        return {};
    }

    const int required = WideCharToMultiByte(
        CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        return {};
    }

    std::string result(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), result.data(), required, nullptr, nullptr);
    return result;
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
    const bool identityReady =
        options.installationIdentityState == nearcast::identity::InstallationIdentityState::Ready;
    const bool identityFieldsValid =
        !options.installationIdentity.persistentInstallationId.empty() &&
        !options.installationIdentity.endpointKey.empty() &&
        !options.installationIdentity.sourceEndpointId.empty();
    if (!nearcast::identity::AllowsNormalStartup(options.installationIdentityState) ||
        (identityReady && !identityFieldsValid)) {
        Log::Write(L"NearHub Cast installation identity is not ready; refusing normal startup.");
        return HRESULT_FROM_WIN32(ERROR_NOT_READY);
    }
    if (!identityReady) {
        Log::Write(L"NearHub Cast installation identity is unprovisioned; using legacy endpoint behavior.");
    }
#if defined(NEARCAST_WITH_UNIFIED_HOST)
    try {
        if(nearcast::casting::SelectUnifiedProfile(options)) {
            // Unified shares the product's owned DLL paths, without running
            // legacy source admission/installer policy for disabled protocols.
            if(!EnsureVcRuntimeForGStreamer(options))return HRESULT_FROM_WIN32(ERROR_INSTALL_FAILURE);
            ConfigureProductRuntimeEnvironment();
            auto unified=nearcast::casting::MakeUnifiedAppOptions(options,showCommand,nearcast::control::ReceiverSettingsFilePath());
            unified.webcast.diagnostic=[](const std::string& reason){
                Log::Write(Log::LogLevel::Error,Log::LogCategory::Network,L"WebCast receiver failure: %hs",reason.c_str());
            };
            unified.webcast.nativeDiagnostic=[](const std::string& detail){
                Log::Write(Log::LogLevel::Error,Log::LogCategory::Network,L"WebCast native error: %hs",detail.c_str());
            };
            const auto runtimeRoot=JoinPath(ModuleDirectory(),L"runtime");
            if(PathExists(runtimeRoot,true))
                unified.gstreamerRoot=WideToUtf8(JoinPath(runtimeRoot,L"gstreamer"));
            unifiedHost_=std::make_unique<nearcast::casting::UnifiedCastHost>();
            std::string error;
            if(!unifiedHost_->Start(std::move(unified),error)) {
                Log::Write(L"Unified App startup failed: %hs",error.c_str());unifiedHost_.reset();return E_FAIL;
            }
            const auto snapshot=unifiedHost_->Control()->Call("cast.getStatus",{{"controlVersion",1},
                {"include",nlohmann::json::array({"unifiedControl","presentationSettings","airplay"})}});
            if(snapshot.status.ok()) {
                const auto& settings=snapshot.body.at("presentationSettings");
                if(settings.contains("persistError"))
                    Log::Write(L"Receiver startup preferences could not be saved: %hs",settings.at("persistError").get_ref<const std::string&>().c_str());
            }
            // Private startup handshake for the co-versioned Launcher only.
            // No pairing secrets, source identities or media data are exported.
            wchar_t reportPath[32768]{};
            const auto reportLength=GetEnvironmentVariableW(L"NEARCAST_STARTUP_RESULT_PATH",reportPath,32768);
            if(reportLength>0 && reportLength<32768) {
                if(snapshot.status.ok()) {
                    const auto& settings=snapshot.body.at("presentationSettings");
                    const auto& airplay=snapshot.body.at("airplay");
                    nlohmann::json report={{"schemaVersion",1},{"status",unifiedHost_->ControlPort()?"controlReady":"controlUnavailable"},
                        {"runtimeInstanceId",unifiedHost_->Control()->RuntimeInstanceId()},
                        {"controlPort",unifiedHost_->ControlPort()},{"controlBindAddress",unifiedHost_->ControlBindAddress()},
                        {"airplayName",airplay.at("displayName")},{"airplayAuthentication",airplay.at("randomPasswordEnabled").get<bool>()?"randomPerConnection":"none"},
                        {"configured",settings.at("configured")},{"applied",settings.at("applied")},{"settingsStorageState",settings.at("storageState")}};
                    if(settings.contains("persistError"))report["settingsPersistError"]=settings.at("persistError");
                    const auto payload=report.dump();const auto temporary=std::wstring(reportPath)+L".writing";
                    const HANDLE file=CreateFileW(temporary.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
                    if(file!=INVALID_HANDLE_VALUE) {
                        DWORD written=0;const bool saved=WriteFile(file,payload.data(),static_cast<DWORD>(payload.size()),&written,nullptr)
                            && written==payload.size() && FlushFileBuffers(file);
                        CloseHandle(file);
                        if(!saved || !MoveFileW(temporary.c_str(),reportPath))DeleteFileW(temporary.c_str());
                    }
                }
            }
            initialized_=true;return S_OK;
        }
        if(options.presentationStartupOverrides!="{}")return E_INVALIDARG;
    } catch(const std::exception& error) {Log::Write(L"Invalid Unified App configuration: %hs",error.what());return E_INVALIDARG;}
#else
    if(options.presentationProfile=="unified")return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
#endif
    const HRESULT prerequisitesHr = InitializeProductPrerequisites(options);
    if (FAILED(prerequisitesHr)) {
        return prerequisitesHr;
    }
    sourceMode_ = options.sourceMode;
    sourceCoordinator_ = std::make_unique<CastSourceCoordinator>();
    sourceCoordinator_->SetPrivacyMode(options.hid.debugUi ? CastPrivacyMode::Debug : CastPrivacyMode::Product);

    auto startHid = [&]() -> HRESULT {
        Log::Checkpoint(L"App::Initialize HID source mode");
#if defined(NEARCAST_ENABLE_HID_GSTREAMER)
        if (options.hid.renderBackend == nearcast::media::RenderBackend::GstreamerD3d11) {
            // Initialize the process-wide runtime before MediaCore starts its
            // backend. ConfigureGStreamerRuntime() supplies the HID SDK
            // paths emitted by CMake and uses call_once; AirPlay shares the
            // same lifetime when both receivers are present.
            if (!nearcast::media::gstreamer::ConfigureGStreamerRuntime()) {
                const auto& report = nearcast::media::gstreamer::LastGStreamerProbe();
                Log::Write(L"HID GStreamer runtime unavailable: %hs",
                           report.failureReason.empty()
                               ? "runtime-init-failed"
                               : report.failureReason.c_str());
            }
        }
#endif
#if !defined(NEARCAST_ENABLE_AXENT_EMBEDDED)
        Log::Write(L"HID source mode requires NEARCAST_ENABLE_AXENT_EMBEDDED=ON.");
        return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
#endif
#if defined(NEARCAST_ENABLE_AXENT_EMBEDDED)
        hidSource_ = std::make_unique<nearcast::sources::EmbeddedAxentSource>();
#endif
        hidSource_->SetSourceCoordinator(sourceCoordinator_.get());
        HidAppOptions hidOptions = options.hid;
        hidOptions.sourceEndpointId = options.installationIdentity.sourceEndpointId;
        const HRESULT hr = hidSource_->Initialize(hidOptions);
        if (FAILED(hr)) {
            LogHResult(L"HID source Initialize", hr);
            hidSource_.reset();
            return hr;
        }
        sourceCoordinator_->RegisterSource(CastSource::Hid, [this](std::wstring_view reason) {
            return hidSource_ ? hidSource_->ForceStopForPrivacy(reason) : S_OK;
        });
        return S_OK;
    };

    auto startAirPlay = [&]() -> HRESULT {
        Log::Checkpoint(L"App::Initialize AirPlay source mode");
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
        if (!nearcast::media::gstreamer::ConfigureGStreamerRuntime()) {
            const auto& report = nearcast::media::gstreamer::LastGStreamerProbe();
            Log::Write(L"AirPlay GStreamer runtime unavailable: %hs",
                       report.failureReason.empty()
                           ? "runtime-init-failed"
                           : report.failureReason.c_str());
            // UxPlay creates its audio/video GStreamer branches during
            // initialization.  Continuing after a failed process bootstrap
            // leaves those branches to construct against a missing/foreign
            // registry (the historical `no element` -> stream-error race).
            // Fail the source at the session boundary so the caller can
            // report a deterministic startup error instead of entering a
            // partially initialized AirPlay runtime.
            return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
        } else {
            nearcast::media::gstreamer::ProbeRequirement requirement;
            requirement.requireVideo = options.airplay.videoSink != L"0";
            requirement.requireD3d11 =
                options.airplay.videoSink.find(L"d3d11") != std::wstring::npos;
            requirement.requireAudio = options.airplay.enableAudio;
            if (requirement.requireAudio) {
                // UxPlay's AAC-ELD path currently uses avdec_aac when it is
                // registered. Probe the exact features before its audio
                // renderer starts so a missing decoder cannot trigger a
                // malformed video/audio rebuild race.
                requirement.audioElements = {
                    "avdec_aac", "audioconvert", "audioresample", "volume",
                    "level", "autoaudiosink"};
            }
            const auto report =
                nearcast::media::gstreamer::ProbeGStreamerRuntime(requirement);
            if (!report.ok()) {
                Log::Write(L"AirPlay GStreamer element probe failed: %hs",
                           report.failureReason.c_str());
                return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
            }
        }
#endif
        airPlayHost_ = std::make_unique<AirPlayReceiverHost>();
        airPlayHost_->SetSourceCoordinator(sourceCoordinator_.get());
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
        airPlayHost_->SetDependencyCallbacks(
            []() { return EnsureBonjourServiceAvailable(); },
            []() { return ProbeBonjourServiceAvailable(); });
#endif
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
        using ControlStatus = nearcast::control::ControlStatus;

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
        if (hidSource_) {
            hidSource_->SetStatusChangedCallback(notifyControl);
        }
        if (airPlayHost_) {
            auto publishAirPlayOverlay = [this, notifyControl]() {
                if (airPlayHost_ && hidSource_) {
                    auto* embedded = dynamic_cast<nearcast::sources::EmbeddedAxentSource*>(hidSource_.get());
                    if (embedded != nullptr) {
                        embedded->SetAirPlayOverlayStatus(airPlayHost_->OverlayStatusSnapshot());
                    }
                }
                notifyControl();
            };
            airPlayHost_->SetStatusChangedCallback(publishAirPlayOverlay);
            airPlayHost_->SetControlEventCallback([this](std::wstring_view eventName, nlohmann::json data) {
                if (!controlPlane_) {
                    return;
                }
                std::uint32_t eventId = 0;
                if (eventName == L"cast.pinCodeRequired") {
                    eventId = nearcast::control::kCastPinCodeRequired;
                } else if (eventName == L"cast.pinCodeChanged") {
                    eventId = nearcast::control::kCastPinCodeChanged;
                } else if (eventName == L"cast.sessionStarted") {
                    eventId = nearcast::control::kCastSessionStarted;
                } else if (eventName == L"cast.sessionStopped") {
                    eventId = nearcast::control::kCastSessionStopped;
                } else if (eventName == L"cast.backendChanged") {
                    // source=all needs an explicit AirPlay event because the
                    // aggregate top-level backend remains HID until handoff.
                    // airplay-only uses this direct path too, avoiding a race
                    // where status coalescing would miss the starting snapshot.
                    eventId = nearcast::control::kCastBackendChanged;
                } else {
                    return;
                }
                controlPlane_->QueueEvent(eventId, std::move(data));
            });
            publishAirPlayOverlay();
        }

        auto activeSource = [this]() {
            return sourceCoordinator_ ? sourceCoordinator_->ActiveSource() : CastSource::None;
        };
        auto fallbackSource = [this, activeSource]() {
            const CastSource active = activeSource();
            if (active != CastSource::None) {
                return active;
            }
            if (hidSource_) {
                return CastSource::Hid;
            }
            if (airPlayHost_) {
                return CastSource::AirPlay;
            }
            return CastSource::None;
        };
        auto requestedSource = [activeSource, fallbackSource](const nlohmann::json& params) {
            const CastSource requested = SourceFromControlParam(params, activeSource());
            return requested != CastSource::None ? requested : fallbackSource();
        };
        auto snapshotForSource = [this](CastSource source, bool includeSensitive) {
            if (source == CastSource::Hid && hidSource_) {
                return hidSource_->StatusSnapshot(includeSensitive);
            }
            if (source == CastSource::AirPlay && airPlayHost_) {
                return airPlayHost_->StatusSnapshot(includeSensitive);
            }
            return nlohmann::json::object();
        };
        auto backendForSource = [snapshotForSource](CastSource source) {
            const nlohmann::json raw = ObjectSection(snapshotForSource(source, false), "backend");
            return NormalizeBackendStatus(raw, source == CastSource::AirPlay ? "uxplay" : "hid-axtp");
        };
        auto flowForSource = [this, snapshotForSource](CastSource source) {
            if (source == CastSource::Hid && hidSource_) {
                return NormalizeFlowControlState(hidSource_->FlowControlState());
            }
            if (source == CastSource::AirPlay && airPlayHost_) {
                return NormalizeFlowControlState(airPlayHost_->FlowControlState());
            }
            return NormalizeFlowControlState(ObjectSection(snapshotForSource(source, false), "flowControl"));
        };
        auto getSessionResult = [snapshotForSource](CastSource source, bool includeSensitive) {
            const nlohmann::json snapshot = snapshotForSource(source, includeSensitive);
            if (snapshot.empty()) {
                return nlohmann::json{
                    {"receiverState", "disabled"},
                    {"receiverPhase", "idle"},
                };
            }
            return NormalizeSessionState(snapshot);
        };

        nearcast::control::ControlPlaneServices services;
        // Product cast routes are addressed to the provisioned installation
        // Endpoint even when HID is unavailable (for example AirPlay-only
        // mode or source=all with a failed HID startup). Keep this identity
        // plumbing independent from the optional HID source callbacks below.
        const std::string installationSourceEndpoint =
            options.installationIdentity.sourceEndpointId;
        services.installationSourceEndpoint =
            [installationSourceEndpoint]() { return installationSourceEndpoint; };
        services.getStatus = [this, activeSource, fallbackSource, snapshotForSource, backendForSource, flowForSource](const nlohmann::json& params) {
            const bool includeSensitive = params.value("includeSensitive", false);
            const CastSource selected = fallbackSource();
            const nlohmann::json selectedSnapshot = snapshotForSource(selected, includeSensitive);
            nlohmann::json protocols = nlohmann::json::array();
            nlohmann::json backends = nlohmann::json::object();

            if (hidSource_) {
                protocols.push_back("hid");
                backends["hid"] = backendForSource(CastSource::Hid);
            }
            if (airPlayHost_) {
                protocols.push_back("airplay");
                backends["airplay"] = backendForSource(CastSource::AirPlay);
            }

            std::string aggregateReceiverState = protocols.empty() ? "disabled" : "ready";
            if (!hidSource_ && airPlayHost_) {
                aggregateReceiverState = JsonString(
                    ObjectSection(selectedSnapshot, "receiver"), "state", "starting");
            }
            nlohmann::json receiver = {
                {"role", "receiver"},
                {"protocols", protocols},
                {"state", aggregateReceiverState},
                {"receiverPhase", selectedSnapshot.empty()
                    ? "idle"
                    : NormalizeSessionState(selectedSnapshot).value("receiverPhase", "idle")},
            };

            nlohmann::json status = {
                {"receiver", receiver},
                {"sampledAt", NowIsoUtc()},
            };
            if (!selectedSnapshot.empty()) {
                status["session"] = NormalizeSessionState(selectedSnapshot);
                status["audio"] = NormalizeAudioState(ObjectSection(selectedSnapshot, "audio"));
                status["window"] = NormalizeWindowState(ObjectSection(selectedSnapshot, "window"));
                status["backend"] = backendForSource(selected);
                status["flowControl"] = flowForSource(selected);
            } else {
                status["session"] = NormalizeSessionState(nlohmann::json::object());
                status["audio"] = NormalizeAudioState(nlohmann::json::object());
                status["window"] = NormalizeWindowState(nlohmann::json::object());
                status["backend"] = NormalizeBackendStatus(nlohmann::json::object(), "none");
                status["flowControl"] = NormalizeFlowControlState(nlohmann::json::object());
            }
            if (airPlayHost_) {
                status["pinCode"] = NormalizePinCodeConfig(airPlayHost_->PinCodeConfig(includeSensitive));
            } else {
                status["pinCode"] = NormalizePinCodeConfig(nlohmann::json::object());
            }
            status["backends"] = std::move(backends);
            status["activeProtocol"] = SourceName(activeSource());
            return nearcast::control::ControlPlaneResult{ControlStatus::success(), std::move(status)};
        };
        services.getSession = [requestedSource, getSessionResult](const nlohmann::json& params) {
            return nearcast::control::ControlPlaneResult{
                ControlStatus::success(),
                getSessionResult(requestedSource(params), params.value("includeSensitive", false)),
            };
        };
        services.stopSession = [this, requestedSource](const nlohmann::json& params) {
            const CastSource target = requestedSource(params);
            if (target == CastSource::Hid && hidSource_) {
                const nlohmann::json raw = hidSource_->StopSessionFromControl(params);
                return nearcast::control::ControlPlaneResult{
                    ControlStatus::success(),
                    {
                        {"accepted", JsonBool(raw, "accepted", false)},
                        {"receiverPhase", JsonBool(raw, "accepted", false) ? "stopping" : "idle"},
                    },
                };
            }
            if (target == CastSource::AirPlay && airPlayHost_) {
                const nlohmann::json raw = airPlayHost_->StopSessionFromControl(params);
                return nearcast::control::ControlPlaneResult{
                    ControlStatus::success(),
                    {
                        {"accepted", JsonBool(raw, "accepted", false)},
                        {"receiverPhase", JsonBool(raw, "accepted", false) ? "stopping" : "idle"},
                    },
                };
            }
            return nearcast::control::ControlPlaneResult{
                ControlStatus::success(),
                {
                    {"accepted", false},
                    {"receiverPhase", "idle"},
                },
            };
        };
        services.getAirPlayName = [this, backendForSource](const nlohmann::json&) {
            if (!airPlayHost_) {
                return nearcast::control::ControlPlaneResult{ControlStatus::unavailable(), nlohmann::json::object()};
            }
            const nlohmann::json backend = backendForSource(CastSource::AirPlay);
            return nearcast::control::ControlPlaneResult{
                ControlStatus::success(),
                {
                    {"displayName", JsonValueOrNull(backend, "displayName")},
                    {"publishState", PublishStateFromBackend(backend)},
                },
            };
        };
        services.setAirPlayName = [this](const nlohmann::json& params) {
            if (!airPlayHost_) {
                return nearcast::control::ControlPlaneResult{ControlStatus::unavailable(), nlohmann::json::object()};
            }
            const nlohmann::json raw = airPlayHost_->SetAirPlayNameFromControl(params);
            if (!JsonBool(raw, "accepted", true)) {
                const std::string publishState = JsonString(raw, "publishState", "failed");
                const ControlStatus code = publishState == "busy"
                    ? ControlStatus::busy()
                    : (publishState == "timeout" ? ControlStatus::timeout() : ControlStatus::internal_error());
                return nearcast::control::ControlPlaneResult{code, nlohmann::json::object()};
            }
            return nearcast::control::ControlPlaneResult{
                ControlStatus::success(),
                {
                    {"displayName", JsonValueOrNull(raw, "displayName")},
                    {"apply", JsonString(raw, "apply", "immediate")},
                    {"publishState", JsonString(raw, "publishState", "published")},
                },
            };
        };
        services.getAudio = [requestedSource, snapshotForSource](const nlohmann::json& params) {
            return nearcast::control::ControlPlaneResult{
                ControlStatus::success(),
                NormalizeAudioState(ObjectSection(snapshotForSource(requestedSource(params), false), "audio")),
            };
        };
        services.setAudio = [](const nlohmann::json&) {
            return nearcast::control::ControlPlaneResult{ControlStatus::not_supported(), nlohmann::json::object()};
        };
        services.setMuted = [](const nlohmann::json&) {
            return nearcast::control::ControlPlaneResult{ControlStatus::not_supported(), nlohmann::json::object()};
        };
        services.setAudioDelay = [this, requestedSource](const nlohmann::json& params) {
            const CastSource target = requestedSource(params);
            if (target == CastSource::Hid && hidSource_) {
                const nlohmann::json raw = hidSource_->SetAudioDelayFromControl(params);
                if (!JsonBool(raw, "accepted", false)) {
                    return nearcast::control::ControlPlaneResult{
                        ControlStatus::from_protocol_code(raw.value(
                            "statusCode",
                            ControlStatus::invalid_argument().code)),
                        nlohmann::json::object(),
                    };
                }
                return nearcast::control::ControlPlaneResult{
                    ControlStatus::success(),
                    NormalizeAudioState(raw),
                };
            }
            if (target == CastSource::AirPlay && airPlayHost_) {
                return nearcast::control::ControlPlaneResult{
                    ControlStatus::not_supported(),
                    nlohmann::json{{"notApplicable", true}, {"source", "airplay"}},
                };
            }
            return nearcast::control::ControlPlaneResult{ControlStatus::unavailable(), nlohmann::json::object()};
        };
        services.getPinCodeConfig = [this](const nlohmann::json& params) {
            if (!airPlayHost_) {
                return nearcast::control::ControlPlaneResult{ControlStatus::unavailable(), nlohmann::json::object()};
            }
            return nearcast::control::ControlPlaneResult{
                ControlStatus::success(),
                NormalizePinCodeConfig(airPlayHost_->PinCodeConfig(params.value("includeSensitive", false))),
            };
        };
        services.setPinCodeConfig = [](const nlohmann::json&) {
            return nearcast::control::ControlPlaneResult{ControlStatus::not_supported(), nlohmann::json::object()};
        };
        services.setPinCode = [](const nlohmann::json&) {
            return nearcast::control::ControlPlaneResult{ControlStatus::not_supported(), nlohmann::json::object()};
        };
        services.getWindowState = [requestedSource, snapshotForSource](const nlohmann::json& params) {
            return nearcast::control::ControlPlaneResult{
                ControlStatus::success(),
                NormalizeWindowState(ObjectSection(snapshotForSource(requestedSource(params), false), "window")),
            };
        };
        services.setWindowState = [this, activeSource, fallbackSource](const nlohmann::json& params) {
            const bool explicitSource = params.is_object() && params.contains("source");
            std::vector<CastSource> targets;
            const auto addTarget = [&targets](CastSource target) {
                if (target == CastSource::Hid || target == CastSource::AirPlay) {
                    if (std::find(targets.begin(), targets.end(), target) == targets.end()) {
                        targets.push_back(target);
                    }
                }
            };

            if (explicitSource) {
                addTarget(SourceFromControlParam(params, activeSource()));
            } else {
                // A source-less raise is a product-wide window action. Try
                // the active source first, then the configured fallback and
                // finally the other provider if the first one has no window.
                addTarget(activeSource());
                addTarget(fallbackSource());
                addTarget(CastSource::Hid);
                addTarget(CastSource::AirPlay);
            }

            nlohmann::json acceptedWithoutWindow = nlohmann::json::object();
            CastSource acceptedWithoutWindowSource = CastSource::None;
            for (const CastSource target : targets) {
                nlohmann::json raw = nlohmann::json::object();
                if (target == CastSource::Hid && hidSource_) {
                    raw = hidSource_->SetWindowStateFromControl(params);
                } else if (target == CastSource::AirPlay && airPlayHost_) {
                    raw = airPlayHost_->SetWindowStateFromControl(params);
                } else {
                    continue;
                }

                if (!JsonBool(raw, "accepted", false)) {
                    const ControlStatus status = ControlStatus::from_protocol_code(raw.value(
                        "statusCode",
                        ControlStatus::invalid_argument().code));
                    if (explicitSource || status.code == ControlStatus::invalid_argument().code) {
                        return nearcast::control::ControlPlaneResult{
                            status,
                            nlohmann::json::object(),
                        };
                    }
                    continue;
                }

                const bool requestRaise = JsonBool(params, "alwaysOnTop", false);
                if (!explicitSource && requestRaise && !JsonBool(raw, "hasWindow", false)) {
                    if (acceptedWithoutWindow.empty()) {
                        acceptedWithoutWindow = std::move(raw);
                        acceptedWithoutWindowSource = target;
                    }
                    continue;
                }

                nlohmann::json state = NormalizeWindowState(raw);
                if (controlPlane_) {
                    controlPlane_->QueueEvent(
                        nearcast::control::kCastWindowChanged,
                        {
                            {"changedFields", nlohmann::json::array({"raise"})},
                            {"state", state},
                            {"source", target == CastSource::AirPlay ? "airplay" : "hid"},
                            {"action", JsonString(raw, "action", "raise-once")},
                        });
                }
                return nearcast::control::ControlPlaneResult{
                    ControlStatus::success(),
                    std::move(state),
                };
            }

            if (!acceptedWithoutWindow.empty()) {
                nlohmann::json state = NormalizeWindowState(acceptedWithoutWindow);
                if (controlPlane_) {
                    controlPlane_->QueueEvent(
                        nearcast::control::kCastWindowChanged,
                        {
                            {"changedFields", nlohmann::json::array({"raise"})},
                            {"state", state},
                            {"source", acceptedWithoutWindowSource == CastSource::AirPlay ? "airplay" : "hid"},
                            {"action", JsonString(acceptedWithoutWindow, "action", "raise-once")},
                        });
                }
                return nearcast::control::ControlPlaneResult{
                    ControlStatus::success(),
                    std::move(state),
                };
            }
            return nearcast::control::ControlPlaneResult{ControlStatus::unavailable(), nlohmann::json::object()};
        };
        services.getBackendStatus = [requestedSource, backendForSource](const nlohmann::json& params) {
            return nearcast::control::ControlPlaneResult{
                ControlStatus::success(),
                backendForSource(requestedSource(params)),
            };
        };
        services.restartBackend = [](const nlohmann::json&) {
            return nearcast::control::ControlPlaneResult{ControlStatus::not_supported(), nlohmann::json::object()};
        };
        services.getFlowControlState = [requestedSource, flowForSource](const nlohmann::json& params) {
            return nearcast::control::ControlPlaneResult{
                ControlStatus::success(),
                flowForSource(requestedSource(params)),
            };
        };
        services.setRenderFps = [this, requestedSource](const nlohmann::json& params) {
            const CastSource target = requestedSource(params);
            if (target == CastSource::Hid && hidSource_) {
                const nlohmann::json raw = hidSource_->SetRenderFpsFromControl(params);
                if (!JsonBool(raw, "accepted", false)) {
                    return nearcast::control::ControlPlaneResult{
                        ControlStatus::from_protocol_code(raw.value(
                            "statusCode",
                            ControlStatus::invalid_argument().code)),
                        nlohmann::json::object(),
                    };
                }
                return nearcast::control::ControlPlaneResult{
                    ControlStatus::success(),
                    NormalizeFlowControlState(raw),
                };
            }
            if (target == CastSource::AirPlay && airPlayHost_) {
                return nearcast::control::ControlPlaneResult{
                    ControlStatus::not_supported(),
                    nlohmann::json::object(),
                };
            }
            return nearcast::control::ControlPlaneResult{ControlStatus::unavailable(), nlohmann::json::object()};
        };
        services.setVideoStreamParams = [this, requestedSource](const nlohmann::json& params) {
            const CastSource target = requestedSource(params);
            if (target == CastSource::Hid && hidSource_) {
                nlohmann::json raw = hidSource_->SetVideoStreamParamsFromControl(params);
                const ControlStatus status = ControlStatus::from_protocol_code(raw.value(
                    "statusCode",
                    ControlStatus::invalid_argument().code));
                raw.erase("statusCode");
                if (!status.ok()) {
                    return nearcast::control::ControlPlaneResult{status, std::move(raw)};
                }
                return nearcast::control::ControlPlaneResult{
                    ControlStatus::success(),
                    std::move(raw),
                };
            }
            if (target == CastSource::AirPlay && airPlayHost_) {
                return nearcast::control::ControlPlaneResult{
                    ControlStatus::not_supported(),
                    nlohmann::json{{"notApplicable", true}, {"source", "airplay"}},
                };
            }
            return nearcast::control::ControlPlaneResult{
                ControlStatus::unavailable(),
                nlohmann::json::object(),
            };
        };
        services.setFlowPolicy = [this, requestedSource](const nlohmann::json& params) {
            const CastSource target = requestedSource(params);
            if (target == CastSource::Hid && hidSource_) {
                const nlohmann::json raw = hidSource_->SetFlowPolicyFromControl(params);
                if (!JsonBool(raw, "accepted", false)) {
                    return nearcast::control::ControlPlaneResult{
                        ControlStatus::from_protocol_code(raw.value(
                            "statusCode",
                            ControlStatus::invalid_argument().code)),
                        nlohmann::json::object(),
                    };
                }
                return nearcast::control::ControlPlaneResult{
                    ControlStatus::success(),
                    NormalizeFlowControlState(raw),
                };
            }
            if (target == CastSource::AirPlay && airPlayHost_) {
                return nearcast::control::ControlPlaneResult{
                    ControlStatus::not_supported(),
                    nlohmann::json{{"notApplicable", true}, {"source", "airplay"}},
                };
            }
            return nearcast::control::ControlPlaneResult{ControlStatus::unavailable(), nlohmann::json::object()};
        };

        if (hidSource_) {
            if (auto* embedded = dynamic_cast<nearcast::sources::EmbeddedAxentSource*>(hidSource_.get());
                embedded != nullptr) {
                services.resolveEndpoint = [embedded](std::string_view endpoint) {
                    return embedded->ResolveControlEndpoint(endpoint);
                };
                services.selectedEndpoint = [embedded]() {
                    return embedded->SelectedControlEndpoint();
                };
                services.axentHost = [embedded]() {
                    return embedded->ControlHost();
                };
                services.getDevices = [embedded](const nlohmann::json&) {
                    nlohmann::json devices = nlohmann::json::array();
                    for (const auto& context : embedded->DeviceInventorySnapshot()) {
                        devices.push_back({
                            {"key", context.key},
                            {"inventoryKey", context.key},
                            {"endpointId", context.snapshot.endpoint_id.empty()
                                ? nlohmann::json(nullptr)
                                : nlohmann::json(context.snapshot.endpoint_id)},
                            {"providerDeviceId", context.snapshot.id},
                            {"adapter", context.snapshot.adapter},
                            {"online", context.online},
                            {"eligible", context.eligible},
                            {"ambiguous", context.ambiguous},
                            {"selected", context.selected},
                            {"selectionReason", context.selection_reason},
                            {"leaseActive", context.lease_active},
                            {"mediaActive", context.media_active},
                            {"mediaStreams", context.media_streams},
                            {"sessionId", context.session_id.empty()
                                ? nlohmann::json(nullptr)
                                : nlohmann::json(context.session_id)},
                        });
                    }
                    const auto state = embedded->DeviceInventoryState();
                    return nearcast::control::ControlPlaneResult{
                        ControlStatus::success(),
                        {
                            {"selectedKey", state.selected_key.empty()
                                ? nlohmann::json(nullptr)
                                : nlohmann::json(state.selected_key)},
                            {"selectionReason", state.selection_reason},
                            {"persistenceDiagnostic", state.persistence_diagnostic},
                            {"devices", std::move(devices)},
                        },
                    };
                };
                services.selectDevice = [embedded](const nlohmann::json& params) {
                    const char* keyField = params.is_object() && params.contains("inventoryKey")
                        ? "inventoryKey" : "key";
                    if (!params.is_object() || !params.contains(keyField) ||
                        !params.at(keyField).is_string()) {
                        return nearcast::control::ControlPlaneResult{
                            ControlStatus::invalid_argument(), nlohmann::json::object()};
                    }
                    const auto result = embedded->SelectDeviceByInventoryKey(
                        params.at(keyField).get<std::string>());
                    if (!result.selected) {
                        return nearcast::control::ControlPlaneResult{
                            ControlStatus::not_found(),
                            {{"selected", false}, {"reason", result.reason}, {"key", result.key}},
                        };
                    }
                    return nearcast::control::ControlPlaneResult{
                        ControlStatus::success(),
                        {{"selected", true}, {"persisted", result.persisted},
                         {"key", result.key}, {"reason", result.reason}},
                    };
                };
            }
        }

        const HRESULT controlStartHr = controlPlane_->Start(
            static_cast<std::uint16_t>(options.controlPort.value_or(7020)),
            WideToUtf8(options.controlBindAddress.value_or(L"127.0.0.1")),
            std::move(services));
        if (FAILED(controlStartHr)) {
            LogHResult(L"ControlPlane::Start", controlStartHr);
            if (sourceCoordinator_) {
                sourceCoordinator_->SetStatusChangedCallback({});
            }
            if (hidSource_) {
                hidSource_->SetStatusChangedCallback({});
            }
            if (airPlayHost_) {
                airPlayHost_->SetStatusChangedCallback({});
                airPlayHost_->SetControlEventCallback({});
            }
            controlPlane_.reset();
            return;
        }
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
#if defined(NEARCAST_WITH_UNIFIED_HOST)
    if(unifiedHost_) {
        while(unifiedHost_->Poll()) {
            MSG message{};
            while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) {
                if(message.message==WM_QUIT)return static_cast<int>(message.wParam);
                TranslateMessage(&message);DispatchMessageW(&message);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        return 0;
    }
#endif
    if (sourceMode_ == AppSourceMode::All && hidSource_ && airPlayHost_) {
        Log::Checkpoint(L"Entering source=all supervisor loop with HID and AirPlay receivers");
        std::atomic_bool hostExited{false};
        std::atomic_int exitCode{0};

        auto runHost = [&](const wchar_t* name, bool terminatesSupervisor, auto runFn) {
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
            if (terminatesSupervisor && !hostExited.exchange(true)) {
                exitCode.store(code);
            } else if (!terminatesSupervisor) {
                Log::Write(L"%s receiver is unavailable; source=all continues with the remaining receiver.",
                           name);
            }
        };

        std::thread hidThread;
        std::thread airPlayThread;
        try {
            hidThread = std::thread([&]() {
                runHost(L"HID", true, [this]() { return hidSource_->Run(); });
            });
            airPlayThread = std::thread([&]() {
                runHost(L"AirPlay", false, [this]() { return airPlayHost_->Run(); });
            });
        } catch (const std::system_error& ex) {
            Log::Write(
                L"source=all supervisor failed to start receiver thread: code=%d message=%S",
                ex.code().value(),
                ex.what());
            if (hidSource_) {
                hidSource_->Shutdown();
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
            if (hidSource_) {
                hidSource_->Shutdown();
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
            if (hidSource_) {
                hidSource_->Shutdown();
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
        if (hidSource_) {
            hidSource_->Shutdown();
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

    if (sourceMode_ == AppSourceMode::Hid && hidSource_) {
        Log::Write(L"Entering HID source runtime loop.");
        return hidSource_->Run();
    }

    if (sourceMode_ == AppSourceMode::All && hidSource_) {
        Log::Write(L"Entering source=all supervisor loop with HID receiver only.");
        return hidSource_->Run();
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
#if defined(NEARCAST_WITH_UNIFIED_HOST)
    if(unifiedHost_){unifiedHost_->Stop();unifiedHost_.reset();initialized_=false;return;}
#endif
    Log::Checkpoint(L"App::Shutdown stopping media");
    if (controlPlane_) {
        Log::Write(L"Stopping Cast ControlPlane.");
        controlPlane_->Stop();
        controlPlane_.reset();
    }
    if (airPlayHost_) {
        airPlayHost_->SetStatusChangedCallback({});
        airPlayHost_->SetControlEventCallback({});
    }
    if (hidSource_) {
        Log::Write(L"Stopping HID source runtime host.");
        hidSource_->Shutdown();
        hidSource_.reset();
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
