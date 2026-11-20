#include <winsock2.h>
#include <ws2tcpip.h>
#include "App.h"
#include "nearcast-build-version.h"
#include "EarlyDiagnostics.h"
#include "HResult.h"
#include "Log.h"
#include "control/UnifiedControlService.h"

#include <mfapi.h>
#include <shellapi.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <cstdlib>
#include <exception>
#include <intrin.h>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <nlohmann/json.hpp>

namespace {

#ifndef NEARCAST_GIT_SHA
#define NEARCAST_GIT_SHA L"unknown"
#endif

#ifndef NEARCAST_BUILD_TIME_UTC
#define NEARCAST_BUILD_TIME_UTC L"unknown"
#endif

#ifndef NEARCAST_VERSION
#define NEARCAST_VERSION L"unknown"
#endif

constexpr UINT32 kDebugHidVid = 0x0581;
constexpr UINT32 kDebugHidPid = 0x2582;
constexpr UINT32 kDebugHidUsagePage = 0x0081;

UINT32 ParseVideoFpsValue(const std::wstring& value)
{
    wchar_t* end = nullptr;
    const unsigned long parsed = std::wcstoul(value.c_str(), &end, 10);
    if (value.empty() || end == value.c_str() || *end != L'\0' || parsed > 240) {
        Log::Write(L"Invalid --video-fps value ignored: %s", value.c_str());
        return 0;
    }

    return static_cast<UINT32>(parsed);
}

bool ParseUInt32Value(const std::wstring& value, UINT32 maxValue, UINT32* out)
{
    if (out == nullptr) {
        return false;
    }

    wchar_t* end = nullptr;
    const unsigned long parsed = std::wcstoul(value.c_str(), &end, 0);
    if (value.empty() || end == value.c_str() || *end != L'\0' || parsed > maxValue) {
        return false;
    }

    *out = static_cast<UINT32>(parsed);
    return true;
}

bool ParsePositiveUInt32Decimal(const std::wstring& value, UINT32* out)
{
    if (out == nullptr || value.empty()) {
        return false;
    }
    for (const wchar_t ch : value) {
        if (ch < L'0' || ch > L'9') {
            return false;
        }
    }

    wchar_t* end = nullptr;
    errno = 0;
    const unsigned long parsed = std::wcstoul(value.c_str(), &end, 10);
    if (errno == ERANGE || end == value.c_str() || *end != L'\0' || parsed == 0 ||
        parsed > static_cast<unsigned long>(std::numeric_limits<UINT32>::max())) {
        return false;
    }

    *out = static_cast<UINT32>(parsed);
    return true;
}

UINT32 ParseUInt32OrKeep(const wchar_t* optionName, const std::wstring& value, UINT32 current, UINT32 maxValue)
{
    UINT32 parsed = current;
    if (!ParseUInt32Value(value, maxValue, &parsed)) {
        Log::Write(L"Invalid %s value ignored: %s", optionName, value.c_str());
        return current;
    }
    return parsed;
}

HidFlowMode ParseHidFlowModeOrKeep(const std::wstring& value, HidFlowMode current)
{
    if (value == L"off") {
        return HidFlowMode::Off;
    }
    if (value == L"conservative") {
        return HidFlowMode::Conservative;
    }
    if (value == L"realtime") {
        return HidFlowMode::Realtime;
    }

    Log::Write(L"Unknown --hid-flow-mode value ignored: %s", value.c_str());
    return current;
}

HidAvSyncMode ParseHidAvSyncModeOrKeep(const std::wstring& value, HidAvSyncMode current)
{
    if (value == L"independent") {
        return HidAvSyncMode::Independent;
    }
    if (value == L"audio-master") {
        return HidAvSyncMode::AudioMaster;
    }

    Log::Write(L"Unknown --hid-av-sync-mode value ignored: %s", value.c_str());
    return current;
}

HidSessionProbeMode ParseHidSessionProbeModeOrKeep(
    const std::wstring& value,
    HidSessionProbeMode current)
{
    if (value == L"auto") {
        return HidSessionProbeMode::Auto;
    }
    if (value == L"control-heartbeat") {
        return HidSessionProbeMode::ControlHeartbeat;
    }
    if (value == L"legacy-rpc") {
        return HidSessionProbeMode::LegacyRpc;
    }

    Log::Write(L"Unknown --hid-session-probe-mode value ignored: %s", value.c_str());
    return current;
}

const wchar_t* HidFlowModeName(HidFlowMode mode)
{
    switch (mode) {
    case HidFlowMode::Off:
        return L"off";
    case HidFlowMode::Conservative:
        return L"conservative";
    case HidFlowMode::Realtime:
        return L"realtime";
    default:
        return L"conservative";
    }
}

HidMediaDeliveryMode ParseHidMediaDeliveryModeOrKeep(const std::wstring& value, HidMediaDeliveryMode current)
{
    if (value == L"push") {
        return HidMediaDeliveryMode::Push;
    }
    if (value == L"push-async") {
        return HidMediaDeliveryMode::PushAsync;
    }
    if (value == L"relay") {
        return HidMediaDeliveryMode::Relay;
    }
    if (value == L"auto") {
        return HidMediaDeliveryMode::Auto;
    }

    Log::Write(L"Unknown --hid-media-delivery value ignored: %s", value.c_str());
    return current;
}

const wchar_t* HidMediaDeliveryModeName(HidMediaDeliveryMode mode)
{
    switch (mode) {
    case HidMediaDeliveryMode::Push:
        return L"push";
    case HidMediaDeliveryMode::PushAsync:
        return L"push-async";
    case HidMediaDeliveryMode::Relay:
        return L"relay";
    case HidMediaDeliveryMode::Auto:
        return L"auto";
    default:
        return L"push";
    }
}

const wchar_t* HidProviderModeName(HidProviderMode provider)
{
    switch (provider) {
    case HidProviderMode::AxentEmbedded:
        return L"axent-embedded";
    default:
        return L"axent-embedded";
    }
}

HidProviderMode ParseHidProviderModeOrKeep(const std::wstring& value, HidProviderMode current)
{
    if (value == L"axent" || value == L"axent-embedded") {
        return HidProviderMode::AxentEmbedded;
    }

    Log::Write(L"Unknown --hid-provider value ignored: %s", value.c_str());
    return current;
}

nearcast::media::RenderBackend ParseHidRenderBackendOrKeep(
    const std::wstring& value,
    nearcast::media::RenderBackend current)
{
    if (value == L"mf-d3d11") {
        return nearcast::media::RenderBackend::MfD3d11;
    }
    if (value == L"gstreamer-d3d11") {
        return nearcast::media::RenderBackend::GstreamerD3d11;
    }

    Log::Write(L"Unknown --hid-render-backend value ignored: %s", value.c_str());
    return current;
}

const wchar_t* HidRenderBackendName(nearcast::media::RenderBackend backend)
{
    switch (backend) {
    case nearcast::media::RenderBackend::GstreamerD3d11:
        return L"gstreamer-d3d11";
    case nearcast::media::RenderBackend::MfD3d11:
        return L"mf-d3d11";
    case nearcast::media::RenderBackend::SelfTest:
        return L"self-test";
    case nearcast::media::RenderBackend::None:
    default:
        return L"none";
    }
}

constexpr bool HidGstreamerBackendCompiled()
{
#if defined(NEARCAST_ENABLE_HID_GSTREAMER) && NEARCAST_ENABLE_HID_GSTREAMER
    return true;
#else
    return false;
#endif
}

const wchar_t* HidAvSyncModeName(HidAvSyncMode mode)
{
    switch (mode) {
    case HidAvSyncMode::AudioMaster:
        return L"audio-master";
    case HidAvSyncMode::Independent:
    default:
        return L"independent";
    }
}

const wchar_t* HidSessionProbeModeName(HidSessionProbeMode mode)
{
    switch (mode) {
    case HidSessionProbeMode::ControlHeartbeat:
        return L"control-heartbeat";
    case HidSessionProbeMode::LegacyRpc:
        return L"legacy-rpc";
    case HidSessionProbeMode::Auto:
    default:
        return L"auto";
    }
}

HidVideoCodecPreference ParseHidVideoCodecOrKeep(
    const std::wstring& value, HidVideoCodecPreference current)
{
    if (value == L"h264") return HidVideoCodecPreference::H264;
    if (value == L"h265" || value == L"hevc") return HidVideoCodecPreference::H265;
    if (value == L"auto") {
        Log::Write(L"--hid-video-codec auto is deprecated; using h265");
        return HidVideoCodecPreference::H265;
    }
    Log::Write(L"Unknown --hid-video-codec value ignored: %s", value.c_str());
    return current;
}

const wchar_t* HidVideoCodecName(HidVideoCodecPreference value)
{
    switch (value) {
    case HidVideoCodecPreference::H264: return L"h264";
    case HidVideoCodecPreference::H265: return L"h265";
    default: return L"h265";
    }
}

std::wstring NormalizeControlBindAddress(const std::wstring& value)
{
    if (value.empty() || value == L"local" || value == L"localhost" || value == L"loopback") {
        return L"127.0.0.1";
    }
    if (value == L"lan" || value == L"any" || value == L"all") {
        return L"0.0.0.0";
    }
    return value;
}

bool CommandLineHasFlag(const wchar_t* flag)
{
    if (flag == nullptr || flag[0] == L'\0') {
        return false;
    }

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) {
        return false;
    }

    bool found = false;
    for (int i = 1; i < argc; ++i) {
        if (_wcsicmp(argv[i], flag) == 0) {
            found = true;
            break;
        }
    }

    LocalFree(argv);
    return found;
}

bool WriteTextToHandle(HANDLE handle, const std::wstring& text)
{
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
        return false;
    }

    DWORD mode = 0;
    if (GetConsoleMode(handle, &mode)) {
        DWORD written = 0;
        return WriteConsoleW(handle, text.c_str(), static_cast<DWORD>(text.size()), &written, nullptr) != FALSE;
    }

    const int required = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        return false;
    }

    std::string utf8(static_cast<size_t>(required), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), utf8.data(), required, nullptr, nullptr);

    DWORD written = 0;
    return WriteFile(handle, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr) != FALSE;
}

void PrintTextAndExit(const std::wstring& text)
{
    HANDLE stdoutHandle = GetStdHandle(STD_OUTPUT_HANDLE);
    if (WriteTextToHandle(stdoutHandle, text)) {
        return;
    }

    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        stdoutHandle = GetStdHandle(STD_OUTPUT_HANDLE);
        WriteTextToHandle(stdoutHandle, text);
        FreeConsole();
        return;
    }

    OutputDebugStringW(text.c_str());
}

void PrintVersionAndExit()
{
    std::wstring text;
    text += L"NearHub Cast ";
    text += NEARCAST_VERSION;
    text += L"\r\n";
    text += L"git: ";
    text += NEARCAST_GIT_SHA;
    text += L"\r\n";
    text += L"built: ";
    text += NEARCAST_BUILD_TIME_UTC;
    text += L"\r\n";

    PrintTextAndExit(text);
}

void PrintHelpAndExit()
{
    std::wstring text;
    text += L"NearHub Cast ";
    text += NEARCAST_VERSION;
    text += LR"(

Usage:
  nearcast.exe [options]

General:
  --help, -h, /?                         Show this help text.
  --version                              Print build version and exit.
  --log                                  Enable UTF-8 file logging.
  --identity-provision                   Explicitly provision this machine, then exit.
  --identity-reprovision --identity-confirm
                                         Explicitly rotate this machine identity, then exit.
  --identity-seal-golden-image --identity-confirm
                                         Remove identity and mark this image unprovisioned, then exit.
  --source all|hid|airplay|uvc           Select receiver source. Default: all (HID + AirPlay; UVC is explicit).
  --profile legacy|unified               Explicit product composition; default: unified.
  --settings-file <path>                 Retired; RX uses its machine settings file.
  --capacity 1|2|4|9|16                   Unified startup capacity. Default: 1.
  --layout fixed-ratio|auto-fit-content   Unified layout. Default: auto-fit-content.
  --audio-control automatic|manual       Unified audio control. Default: manual.
  --audio-mix exclusive|mix              Unified audio mix. Default: exclusive.
  --protocols <list|none>                Comma-separated hid,airplay,webcast; default: hid,airplay.
                                         Requires Unified profile. Launcher supplies startup overrides.
                                         Old --presentation-* names remain compatibility aliases.
  --debug                                Show HID debug UI and raise diagnostic log level.
  --no-overlay                           Disable on-screen overlay controls.

Control plane:
  --control-bind <addr|local|lan|any>    Override the WebSocket binding for this launch.
  --control-lan                          Shortcut for --control-bind 0.0.0.0.
  --control-port <1..65535>              Override the WebSocket port for this launch.

UVC/UAC legacy diagnostics:
  --uvc-match <text>                     Match UVC video device by name substring.
  --uac-match <text>                     Match UAC audio device by name substring.
  --video-backend capture|source-reader|self-test
  --video-format auto|h264
  --video-fps <0..240>
  --preview-sink default|add-stream|rgb32

HID device selection:
  --hid-path <path>, --path <path>
  --hid-serial <serial>
  --hid-vid <hex|dec>, --vid <hex|dec>
  --hid-pid <hex|dec>, --pid <hex|dec>
  --hid-usage-page <hex|dec>, --hid-usagepage <hex|dec>, --usage-page <hex|dec>, --usagepage <hex|dec>
  --hid-usage <hex|dec>, --usage <hex|dec>
  --hid-report-id <0..255>
  --hid-input-report-size <0..65535>
  --hid-output-report-size <0..65535>
  --hid-read-buffer-size <0..1048576>
  --hid-max-reports-per-poll <0..4096>
  --hid-debug                             Select default debug VID/PID/usage page.

HID media and flow:
  --hid-render-backend mf-d3d11|gstreamer-d3d11
                                          HID A/V renderer. Default: GStreamer when compiled in,
                                          otherwise MF-D3D11.
  --hid-video-frame-rate <1..4294967295>
                                          NT10/source encoder FPS for HID openStream.
  --hid-fps-cap <0..240>
                                          HID render FPS cap. 0 means uncapped. Default: 0.
  --hid-gst-playout-delay-ms <0..2000>     Split Gst A/V session-anchor lead. Default: 300.
  --hid-flow-mode off|conservative|realtime
                                          Default: conservative.
  --hid-initial-buffer-ms <0..5000>        Encoded video startup buffer. Profile defaults: conservative=120,
                                          realtime=40, off=120.
  --hid-media-delivery push|push-async|relay|auto
                                          Default: push.
  --hid-max-video-frames <0..4096>        Explicit MediaCore video frame guard. Default: 0 (auto-derived guard).
  --hid-max-queue-latency-ms <0..60000>   Realtime catch-up latency budget. Default: 500.
  --hid-catch-up-recovery-buffer-ms <0..5000>
                                          Decoder/presenter recovery buffer after catch-up. Default: 20.
  --hid-av-sync-mode independent|audio-master
  --hid-h264-feed-mode stream-chunk|annexb-access-unit
  --hid-video-codec h264|h265
                                          Video codec. Default: h265; use h264 for compatibility.
  --hid-media-diagnostics                 Enable detailed HID media diagnostics.
  --hid-session-probe-mode auto|control-heartbeat|legacy-rpc
                                          AXTP session health probe. Default: auto.
  --hid-auto-keyframe-on-drop
  --hid-no-auto-keyframe-on-drop

HID audio/video:
  --hid-no-video
  --hid-no-audio
  --hid-muted
  --hid-unmuted
  --hid-audio-sample-rate <0..384000>     Default: 48000.
  --hid-audio-channels <0..16>            Default: 1.
  --hid-audio-delay-ms <0..1000>          Receiver audio playback delay. Default: 0.
AirPlay:
  --airplay-name <name>                   Receiver display name. Default: nearcast-XXXX using [0-9a-z].
  --airplay-pin [1234]                    Apple-style PIN pairing; random PIN when omitted.
  --airplay-password [1234]               UxPlay password auth; random per connection when omitted.
                                          AirPlay authentication is disabled when neither option is used.
  --airplay-no-audio
  --airplay-video-sink <sink>             Default: d3d11videosink.
  --airplay-ws-port <0..65535>            Embedded UxPlay control/WebSocket port.
  --airplay-debug                         Enable UxPlay/GStreamer diagnostics.
  --airplay-trace-packets                 Enable packet-level AirPlay trace; noisy.

Compatibility aliases:
  --hid-provider axent|axent-embedded     Compatibility selector; only axent-embedded is available.
  --fps-cap <0..240>                      Alias for --hid-fps-cap.
  --hid-catch-up-trigger-ms <0..60000>    Alias for --hid-max-queue-latency-ms.

Notes:
  --internal-debug                      Show the internal receiver settings entry (Unified only).
  --launch-check                        Validate and report JSON without starting services.
  Unknown arguments are reported as not applied and ignored. Numeric HID fields accept decimal or 0x-prefixed hex.
  Runtime HID flow/audio/window controls are also available through the WebSocket ControlPlane.
)";

    PrintTextAndExit(text);
}

std::wstring ModuleFileName()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) {
            return {};
        }

        if (length < path.size()) {
            path.resize(length);
            return path;
        }

        if (path.size() >= 32768) {
            return {};
        }

        path.resize(path.size() * 2);
    }
}

std::wstring CurrentDirectory()
{
    const DWORD required = GetCurrentDirectoryW(0, nullptr);
    if (required == 0) {
        return {};
    }

    std::wstring path(required, L'\0');
    const DWORD length = GetCurrentDirectoryW(static_cast<DWORD>(path.size()), path.data());
    if (length == 0 || length >= path.size()) {
        return {};
    }

    path.resize(length);
    return path;
}

const wchar_t* ProcessorArchitectureName(WORD architecture)
{
    switch (architecture) {
    case PROCESSOR_ARCHITECTURE_AMD64:
        return L"x64";
    case PROCESSOR_ARCHITECTURE_ARM64:
        return L"arm64";
    case PROCESSOR_ARCHITECTURE_INTEL:
        return L"x86";
    default:
        return L"unknown";
    }
}

std::wstring CpuBrandString()
{
#if defined(_M_IX86) || defined(_M_X64)
    int cpuInfo[4] = {};
    __cpuid(cpuInfo, 0x80000000);
    const unsigned int maxExtendedId = static_cast<unsigned int>(cpuInfo[0]);
    if (maxExtendedId < 0x80000004) {
        return {};
    }

    char brand[49] = {};
    for (unsigned int leaf = 0; leaf < 3; ++leaf) {
        __cpuid(cpuInfo, static_cast<int>(0x80000002 + leaf));
        std::memcpy(brand + leaf * 16, cpuInfo, 16);
    }
    brand[48] = '\0';

    wchar_t wideBrand[128] = {};
    if (MultiByteToWideChar(CP_ACP, 0, brand, -1, wideBrand, ARRAYSIZE(wideBrand)) == 0) {
        return {};
    }

    std::wstring result = wideBrand;
    const size_t first = result.find_first_not_of(L' ');
    const size_t last = result.find_last_not_of(L' ');
    if (first == std::wstring::npos || last == std::wstring::npos) {
        return {};
    }

    return result.substr(first, last - first + 1);
#else
    return {};
#endif
}

void LogStartupEnvironment()
{
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW os = {};
    os.dwOSVersionInfoSize = sizeof(os);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto rtlGetVersion = ntdll != nullptr
        ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"))
        : nullptr;
    if (rtlGetVersion != nullptr && rtlGetVersion(&os) == 0) {
        Log::Write(L"Windows version: %lu.%lu build %lu platform=%lu csd='%s'",
            os.dwMajorVersion,
            os.dwMinorVersion,
            os.dwBuildNumber,
            os.dwPlatformId,
            os.szCSDVersion);
    }

    SYSTEM_INFO systemInfo = {};
    GetNativeSystemInfo(&systemInfo);
    const std::wstring cpuBrand = CpuBrandString();
    Log::Write(L"CPU: arch=%s processors=%lu activeMask=0x%p pageSize=%lu brand='%s'",
        ProcessorArchitectureName(systemInfo.wProcessorArchitecture),
        systemInfo.dwNumberOfProcessors,
        reinterpret_cast<void*>(systemInfo.dwActiveProcessorMask),
        systemInfo.dwPageSize,
        cpuBrand.empty() ? L"unknown" : cpuBrand.c_str());

    MEMORYSTATUSEX memory = {};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) {
        Log::Write(L"Memory: load=%lu%% totalPhys=%lluMB availPhys=%lluMB totalVirtual=%lluMB availVirtual=%lluMB",
            memory.dwMemoryLoad,
            static_cast<unsigned long long>(memory.ullTotalPhys / (1024 * 1024)),
            static_cast<unsigned long long>(memory.ullAvailPhys / (1024 * 1024)),
            static_cast<unsigned long long>(memory.ullTotalVirtual / (1024 * 1024)),
            static_cast<unsigned long long>(memory.ullAvailVirtual / (1024 * 1024)));
    }

    SYSTEM_POWER_STATUS power = {};
    if (GetSystemPowerStatus(&power)) {
        Log::Write(L"Power: acLine=%u batteryFlag=0x%02X batteryLifePercent=%u systemStatusFlag=%u",
            power.ACLineStatus,
            power.BatteryFlag,
            power.BatteryLifePercent,
            power.SystemStatusFlag);
    }

    BOOL wow64 = FALSE;
    if (IsWow64Process(GetCurrentProcess(), &wow64)) {
        Log::Write(L"Process: pid=%lu tid=%lu wow64=%d consoleSession=%lu monitors=%d remoteSession=%d",
            GetCurrentProcessId(),
            GetCurrentThreadId(),
            wow64 ? 1 : 0,
            WTSGetActiveConsoleSessionId(),
            GetSystemMetrics(SM_CMONITORS),
            GetSystemMetrics(SM_REMOTESESSION));
    }

    Log::Write(L"Executable path: %s", ModuleFileName().c_str());
    Log::Write(L"Current directory: %s", CurrentDirectory().c_str());
}

void EnableDpiAwareness()
{
    if (SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        Log::Write(L"DPI awareness enabled: Per-Monitor V2.");
        return;
    }

    DWORD error = GetLastError();
    if (error == ERROR_ACCESS_DENIED) {
        Log::Write(L"DPI awareness was already set before startup.");
        return;
    }

    LogHResult(L"SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)", HRESULT_FROM_WIN32(error));
    if (SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE)) {
        Log::Write(L"DPI awareness enabled: Per-Monitor.");
        return;
    }

    error = GetLastError();
    if (error == ERROR_ACCESS_DENIED) {
        Log::Write(L"DPI awareness was already set before fallback.");
        return;
    }

    LogHResult(L"SetProcessDpiAwarenessContext(PER_MONITOR_AWARE)", HRESULT_FROM_WIN32(error));
}

const wchar_t* SourceModeName(AppSourceMode mode)
{
    switch (mode) {
    case AppSourceMode::All:
        return L"all";
    case AppSourceMode::Uvc:
        return L"uvc";
    case AppSourceMode::Hid:
        return L"hid";
    case AppSourceMode::AirPlay:
        return L"airplay";
    default:
        return L"unknown";
    }
}

const wchar_t* SetText(const std::wstring& value)
{
    return value.empty() ? L"not-set" : L"set";
}

std::wstring GenerateDefaultAirPlayName()
{
    constexpr wchar_t kAlphabet[] = L"0123456789abcdefghijklmnopqrstuvwxyz";
    constexpr unsigned int kAlphabetLength = ARRAYSIZE(kAlphabet) - 1;
    std::wstring suffix;
    suffix.reserve(4);
    try {
        std::random_device randomDevice;
        std::uniform_int_distribution<unsigned int> distribution(0, kAlphabetLength - 1);
        for (int i = 0; i < 4; ++i) {
            suffix.push_back(kAlphabet[distribution(randomDevice)]);
        }
    } catch (const std::exception&) {
        ULONGLONG state = GetTickCount64() ^ static_cast<ULONGLONG>(GetCurrentProcessId());
        for (int i = 0; i < 4; ++i) {
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
            suffix.push_back(kAlphabet[(state >> 32) % kAlphabetLength]);
        }
    }
    return L"nearcast-" + suffix;
}

struct ParsedCommandLine {
    AppOptions options;
    bool valid = true;
    nlohmann::json ignoredOptions = nlohmann::json::array();
};

struct IdentityMaintenanceCommand {
    enum class Operation {
        None,
        Provision,
        Reprovision,
        SealGoldenImage,
    } operation = Operation::None;
    bool confirmationProvided = false;
    bool valid = true;
};

bool IsElevatedAdministrator()
{
    SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
    PSID administrators = nullptr;
    if (!AllocateAndInitializeSid(
            &authority, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
            0, 0, 0, 0, 0, 0, &administrators)) {
        return false;
    }

    BOOL isAdministrator = FALSE;
    const BOOL checked = CheckTokenMembership(nullptr, administrators, &isAdministrator);
    FreeSid(administrators);
    return checked != FALSE && isAdministrator != FALSE;
}

IdentityMaintenanceCommand ParseIdentityMaintenanceCommand()
{
    IdentityMaintenanceCommand command;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) {
        command.valid = false;
        return command;
    }

    unsigned int operationCount = 0;
    for (int index = 1; index < argc; ++index) {
        const std::wstring argument = argv[index];
        if (argument == L"--identity-provision") {
            command.operation = IdentityMaintenanceCommand::Operation::Provision;
            ++operationCount;
        } else if (argument == L"--identity-reprovision") {
            command.operation = IdentityMaintenanceCommand::Operation::Reprovision;
            ++operationCount;
        } else if (argument == L"--identity-seal-golden-image") {
            command.operation = IdentityMaintenanceCommand::Operation::SealGoldenImage;
            ++operationCount;
        } else if (argument == L"--identity-confirm") {
            command.confirmationProvided = true;
        }
    }
    LocalFree(argv);

    if (operationCount > 1 || (operationCount == 0 && command.confirmationProvided) ||
        ((command.operation == IdentityMaintenanceCommand::Operation::Reprovision ||
          command.operation == IdentityMaintenanceCommand::Operation::SealGoldenImage) &&
         !command.confirmationProvided)) {
        command.valid = false;
    }
    return command;
}

int RunIdentityMaintenanceCommand(const IdentityMaintenanceCommand& command)
{
    if (!command.valid) {
        PrintTextAndExit(
            L"Identity maintenance requires exactly one operation; reprovision and golden-image seal "
            L"also require --identity-confirm.\r\n");
        return static_cast<int>(E_INVALIDARG);
    }
    if (!IsElevatedAdministrator()) {
        PrintTextAndExit(
            L"Machine-wide NearHub Cast identity maintenance requires an elevated Administrator session.\r\n");
        return static_cast<int>(HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED));
    }

    nearcast::identity::InstallationIdentityStore store(
        nearcast::identity::InstallationIdentityStore::DefaultMachineIdentityDirectory());
    nearcast::identity::InstallationIdentityLoadResult result;
    switch (command.operation) {
    case IdentityMaintenanceCommand::Operation::Provision:
        result = store.Provision();
        break;
    case IdentityMaintenanceCommand::Operation::Reprovision:
        result = store.Reprovision(command.confirmationProvided);
        break;
    case IdentityMaintenanceCommand::Operation::SealGoldenImage:
        result = store.SealGoldenImage(command.confirmationProvided);
        break;
    case IdentityMaintenanceCommand::Operation::None:
    default:
        return static_cast<int>(E_INVALIDARG);
    }

    std::wstring message = L"NearHub Cast installation identity maintenance result: ";
    message += nearcast::identity::InstallationIdentityStateName(result.state);
    message += L".\r\n";
    PrintTextAndExit(message);
    return result.state == nearcast::identity::InstallationIdentityState::Ready ||
            result.state == nearcast::identity::InstallationIdentityState::Unprovisioned
        ? 0
        : static_cast<int>(E_FAIL);
}

std::string LaunchUtf8(const std::wstring& value) {
    if(value.empty())return {};
    const int size=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,value.data(),static_cast<int>(value.size()),nullptr,0,nullptr,nullptr);
    if(size<=0)return {};
    std::string text(size,'\0');WideCharToMultiByte(CP_UTF8,0,value.data(),static_cast<int>(value.size()),text.data(),size,nullptr,nullptr);return text;
}

ParsedCommandLine ParseCommandLine()
{
    ParsedCommandLine parsed;
    AppOptions& options = parsed.options;
    options.presentationProfile = "unified";
    std::optional<UINT32> initialBufferOverride;
    std::optional<UINT32> maxQueueLatencyOverride;
    std::optional<UINT32> catchUpRecoveryBufferOverride;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) {
        LogHResult(L"CommandLineToArgvW", HResultFromLastError());
        parsed.valid = false;
        return parsed;
    }

    // Classify historical capture options independently of profile order.
    bool unifiedArguments = true;
    for (int j = 1; j + 1 < argc; ++j) {
        const std::wstring key = argv[j];
        if (key == L"--profile" || key == L"--presentation-profile")
            unifiedArguments = std::wstring(argv[j + 1]) != L"legacy";
    }

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        const auto equals = arg.find(L'=');
        const auto legacyName = arg.substr(0, equals);
        if(legacyName==L"--airplay-password" && equals!=std::wstring::npos) {
            parsed.valid=false;break;
        }
        const bool optionalValue = legacyName==L"--capacity" || legacyName==L"--presentation-capacity" ||
            legacyName==L"--profile" || legacyName==L"--presentation-profile" || legacyName==L"--protocols" ||
            legacyName==L"--presentation-protocols" || legacyName==L"--settings-file" || legacyName==L"--presentation-settings-file" ||
            legacyName==L"--layout" || legacyName==L"--content-adaptation" || legacyName==L"--audio-control" ||
            legacyName==L"--presentation-layout" || legacyName==L"--presentation-audio-control" ||
            legacyName==L"--audio-mix" || legacyName==L"--presentation-audio-mix" || legacyName==L"--airplay-name" || legacyName==L"--control-port" ||
            legacyName==L"--control-bind" || legacyName==L"--presentation-mode" || legacyName==L"--presentation-sidebar" ||
            legacyName==L"--presentation-auto-enter" || legacyName==L"--presentation-audio-follow" ||
            legacyName==L"--presentation-focus-on-double-click" || legacyName==L"--presentation-grid-on-double-click" ||
            legacyName==L"--presentation-split-on-double-click" || legacyName==L"--presentation-enabled";
        if(unifiedArguments && optionalValue && equals==std::wstring::npos &&
           (i+1>=argc || std::wstring(argv[i+1]).rfind(L"--",0)==0)) {
            parsed.ignoredOptions.push_back({{"option",LaunchUtf8(legacyName)},{"reason","missingValue"},{"applied",false}});
            continue;
        }
        const bool legacySwitch = legacyName == L"--debug" || legacyName == L"--no-overlay" ||
            legacyName == L"--airplay-no-audio" || legacyName == L"--airplay-debug" ||
            legacyName == L"--airplay-trace-packets" || legacyName == L"--hid-debug" ||
            legacyName == L"--hid-no-video" || legacyName == L"--hid-no-audio" ||
            legacyName == L"--hid-muted" || legacyName == L"--hid-unmuted" ||
            legacyName == L"--hid-media-diagnostics" || legacyName == L"--hid-auto-keyframe-on-drop" ||
            legacyName == L"--hid-no-auto-keyframe-on-drop";
        const bool legacyValue = legacyName == L"--source" || legacyName == L"--uvc-match" ||
            legacyName == L"--uac-match" || legacyName == L"--preview-sink" ||
            legacyName == L"--airplay-video-sink" || legacyName == L"--airplay-ws-port" ||
            legacyName.rfind(L"--video-", 0) == 0 ||
            (legacyName.rfind(L"--hid-", 0) == 0 && !legacySwitch);
        if (unifiedArguments && (legacySwitch || legacyValue)) {
            parsed.ignoredOptions.push_back({{"option",LaunchUtf8(legacyName)}, {"reason","unsupportedByUnified"}, {"applied",false}});
            if (legacyValue && equals == std::wstring::npos && i + 1 < argc && argv[i + 1][0] != L'-') ++i;
            continue;
        }
        const bool legacyPresentationAlias = arg==L"--presentation-profile" || arg==L"--presentation-capacity" ||
            arg==L"--presentation-protocols" || arg==L"--presentation-layout" || arg==L"--presentation-audio-control" ||
            arg==L"--presentation-audio-mix" || arg==L"--presentation-settings-file";
        if (legacyPresentationAlias) arg = L"--" + arg.substr(15);
        if(arg.rfind(L"--hid-",0)==0 || arg.rfind(L"--video-",0)==0 || arg==L"--debug" || arg==L"--no-overlay" ||
            arg==L"--uvc-match" || arg==L"--uac-match" || arg==L"--preview-sink" || arg==L"--airplay-no-audio" ||
            arg==L"--airplay-video-sink" || arg==L"--airplay-ws-port" || arg==L"--airplay-debug" || arg==L"--airplay-trace-packets")
            options.legacyCaptureOptionsExplicit=true;
        const std::map<std::wstring,std::string> meetingFields={
            {L"--presentation-auto-enter","presentationAutoEnter"},
            {L"--presentation-mode","presentationMode"},
            {L"--presentation-sidebar","presentationSidebar"},{L"--presentation-audio-follow","presentationAudioFollow"},
            {L"--presentation-focus-on-double-click","presentationFocusOnDoubleClick"},
            {L"--presentation-split-on-double-click","presentationGridOnDoubleClick"},
            {L"--presentation-grid-on-double-click","presentationGridOnDoubleClick"}};
        const auto meetingField=meetingFields.find(arg);
        if(arg==L"--internal-debug") {
            options.internalDebug=true;
        } else if(meetingField!=meetingFields.end()) {
            if(i+1>=argc){parsed.valid=false;break;}
            const std::wstring value=argv[++i];const std::string text(value.begin(),value.end());
            nlohmann::json setting;
            if(meetingField->second=="presentationMode" || meetingField->second=="presentationSidebar")setting=text;
            else if(text=="true" || text=="false")setting=text=="true";
            else {
                if(!unifiedArguments){parsed.valid=false;break;}
                parsed.ignoredOptions.push_back({{"option",LaunchUtf8(arg)},{"reason","invalidValue"},{"applied",false}});continue;
            }
            if(!nearcast::control::IsPresentationSettingValue(meetingField->second,setting)){
                if(!unifiedArguments){parsed.valid=false;break;}
                parsed.ignoredOptions.push_back({{"option",LaunchUtf8(arg)},{"reason","invalidValue"},{"applied",false}});continue;
            }
            auto startup=nlohmann::json::parse(options.presentationStartupOverrides);startup[meetingField->second]=setting;
            options.presentationStartupOverrides=startup.dump();
        } else if(arg==L"--presentation-enabled") {
            if(i+1>=argc || argv[i+1][0]==L'-'){parsed.valid=false;break;}
            const std::wstring value=argv[++i];
            parsed.ignoredOptions.push_back({{"option","--presentation-enabled"},{"reason",(value==L"true" || value==L"false")?"layoutFeatureGateRemoved":"invalidValue"},{"applied",false}});
        } else if(legacyPresentationAlias || arg==L"--profile" || arg==L"--settings-file" || arg==L"--capacity" ||
            arg==L"--protocols" || arg==L"--layout" || arg==L"--content-adaptation" || arg==L"--audio-control" || arg==L"--audio-mix") {
            if(i+1>=argc){parsed.valid=false;break;}
            const std::wstring value=argv[++i];
            const std::string text(value.begin(),value.end());
            auto startup=nlohmann::json::parse(options.presentationStartupOverrides);
            if(arg==L"--profile") {
                if(text!="legacy" && text!="unified"){
                    parsed.ignoredOptions.push_back({{"option","--profile"},{"reason","invalidValue"},{"applied",false},{"fallback","unified"}});
                    options.presentationProfile="unified";continue;
                }
                options.presentationProfile=text;
            } else if(arg==L"--settings-file") {
                // Accepted as a retired argument, but it cannot affect startup.
                parsed.ignoredOptions.push_back({{"option","--settings-file"},{"reason","legacySettingsFileIgnored"},{"applied",false}});
            }
            else if(arg==L"--capacity") {
                UINT32 capacity=0;if(!ParsePositiveUInt32Decimal(value,&capacity) ||
                    (capacity!=1 && capacity!=2 && capacity!=4 && capacity!=9 && capacity!=16)){
                    if(!unifiedArguments){parsed.valid=false;break;}
                    parsed.ignoredOptions.push_back({{"option","--capacity"},{"reason","invalidValue"},{"applied",false}});
                    continue;
                }
                startup["capacity"]=capacity;
            } else if(arg==L"--protocols") {
                auto protocols=nlohmann::json::array();std::size_t start=0;bool bad=false;
                if(text!="none")for(;;) {
                    const auto end=text.find(',',start);const auto item=text.substr(start,end==std::string::npos?end:end-start);
                    if((item!="hid" && item!="airplay" && item!="webcast") || std::find(protocols.begin(),protocols.end(),item)!=protocols.end()){bad=true;break;}
                    protocols.push_back(item);if(end==std::string::npos)break;start=end+1;
                }
                if(bad){
                    if(!unifiedArguments){parsed.valid=false;break;}
                    parsed.ignoredOptions.push_back({{"option","--protocols"},{"reason","invalidValue"},{"applied",false}});continue;
                }
                startup["enabledProtocols"]=std::move(protocols);
            } else {
                const auto key=(arg==L"--layout"||arg==L"--content-adaptation")?"contentAdaptation":arg==L"--audio-control"?"audioControlMode":arg==L"--audio-mix"?"audioMixMode":"";
                const bool valid=std::string(key)=="contentAdaptation"?(text=="fixed-ratio" || text=="auto-fit-content" || text=="fixed" || text=="auto-fit"):
                    std::string(key)=="audioControlMode"?(text=="automatic" || text=="manual"):
                    std::string(key)=="audioMixMode"?(text=="exclusive" || text=="mix"):false;
                if(!valid){
                    if(!unifiedArguments){parsed.valid=false;break;}
                    parsed.ignoredOptions.push_back({{"option",LaunchUtf8(arg)},{"reason","invalidValue"},{"applied",false}});continue;
                }startup[key]=text=="fixed-ratio"?"fixed":text=="auto-fit-content"?"auto-fit":text;
            }
            options.presentationStartupOverrides=startup.dump();
        } else if (arg == L"--hid-debug") {
            options.sourceMode = AppSourceMode::Hid;
            options.hid.vid = kDebugHidVid;
            options.hid.pid = kDebugHidPid;
            options.hid.usagePage = kDebugHidUsagePage;
        } else if (arg == L"--source" && i + 1 < argc) {
            const std::wstring value = argv[++i];
            if (value == L"uvc" || value == L"usb") {
                options.sourceMode = AppSourceMode::Uvc;
            } else if (value == L"all") {
                options.sourceMode = AppSourceMode::All;
            } else if (value == L"hid") {
                options.sourceMode = AppSourceMode::Hid;
            } else if (value == L"airplay") {
                options.sourceMode = AppSourceMode::AirPlay;
            } else {
                Log::Write(L"Unknown --source value ignored: %s", value.c_str());
            }
        } else if (arg == L"--uvc-match" && i + 1 < argc) {
            options.uvcMatch = argv[++i];
        } else if (arg == L"--uac-match" && i + 1 < argc) {
            options.uacMatch = argv[++i];
        } else if (arg == L"--video-backend" && i + 1 < argc) {
            const std::wstring value = argv[++i];
            if (value == L"capture") {
                options.videoBackend = VideoBackend::CaptureEngine;
            } else if (value == L"source-reader") {
                options.videoBackend = VideoBackend::SourceReader;
            } else if (value == L"self-test") {
                options.videoBackend = VideoBackend::SelfTest;
            } else {
                Log::Write(L"Unknown --video-backend value ignored: %s", value.c_str());
            }
        } else if (arg == L"--video-format" && i + 1 < argc) {
            const std::wstring value = argv[++i];
            if (value == L"auto") {
                options.preferH264 = false;
            } else if (value == L"h264") {
                options.preferH264 = true;
            } else {
                Log::Write(L"Unknown --video-format value ignored: %s", value.c_str());
            }
        } else if (arg == L"--video-fps" && i + 1 < argc) {
            options.targetVideoFps = ParseVideoFpsValue(argv[++i]);
        } else if (arg == L"--control-bind" && i + 1 < argc) {
            const auto address=NormalizeControlBindAddress(argv[++i]);
            IN_ADDR ipv4{}; IN6_ADDR ipv6{};
            if(unifiedArguments && InetPtonW(AF_INET,address.c_str(),&ipv4)!=1 && InetPtonW(AF_INET6,address.c_str(),&ipv6)!=1) {
                options.controlBindAddress=L"127.0.0.1";
                parsed.ignoredOptions.push_back({{"option","--control-bind"},{"reason","invalidValue"},{"applied",false},{"fallback","local"}});
            } else options.controlBindAddress=address;
        } else if (arg == L"--control-lan") {
            options.controlBindAddress = L"0.0.0.0";
        } else if (arg == L"--control-port" && i + 1 < argc) {
            UINT32 value=0;
            if(unifiedArguments && (!ParseUInt32Value(argv[i+1],65535,&value) || value==0)) {
                ++i;options.controlPort=7020;
                parsed.ignoredOptions.push_back({{"option","--control-port"},{"reason","invalidValue"},{"applied",false},{"fallback",7020}});
            } else options.controlPort = ParseUInt32OrKeep(L"--control-port", argv[++i], options.controlPort.value_or(7020), 65535);
        } else if (arg == L"--no-overlay") {
            options.enableOverlay = false;
            options.hid.enableOverlay = false;
        } else if (arg == L"--preview-sink" && i + 1 < argc) {
            const std::wstring value = argv[++i];
            if (value == L"default") {
                options.previewSinkMode = PreviewSinkMode::Default;
            } else if (value == L"add-stream") {
                options.previewSinkMode = PreviewSinkMode::AutoAddStream;
            } else if (value == L"rgb32") {
                options.previewSinkMode = PreviewSinkMode::Rgb32AddStream;
            } else {
                Log::Write(L"Unknown --preview-sink value ignored: %s", value.c_str());
            }
        } else if ((arg == L"--hid-path" || arg == L"--path") && i + 1 < argc) {
            options.hid.path = argv[++i];
        } else if (arg == L"--hid-serial" && i + 1 < argc) {
            options.hid.serial = argv[++i];
        } else if (arg == L"--hid-dump-dir" || arg == L"--dump-dir") {
            if (i + 1 < argc) {
                ++i;
            }
            parsed.valid = false;
            Log::Write(L"%s has been removed; use the external Windows crash-dump tooling instead.", arg.c_str());
        } else if (arg == L"--hid-provider" && i + 1 < argc) {
            const std::wstring value = argv[++i];
            if (value == L"legacy") {
                parsed.valid = false;
                Log::Write(L"--hid-provider legacy has been removed; use axent-embedded and the 7020 ControlPlane.");
            } else {
                options.hid.provider = ParseHidProviderModeOrKeep(value, options.hid.provider);
            }
        } else if (arg == L"--hid-render-backend" && i + 1 < argc) {
            const std::wstring value = argv[++i];
            if (value == L"mf-d3d11" || value == L"gstreamer-d3d11") {
                options.hid.renderBackendExplicit = true;
            }
            options.hid.renderBackend =
                ParseHidRenderBackendOrKeep(value, options.hid.renderBackend);
        } else if ((arg == L"--hid-vid" || arg == L"--vid") && i + 1 < argc) {
            options.hid.vid = ParseUInt32OrKeep(arg.c_str(), argv[++i], options.hid.vid, 0xFFFF);
        } else if ((arg == L"--hid-pid" || arg == L"--pid") && i + 1 < argc) {
            options.hid.pid = ParseUInt32OrKeep(arg.c_str(), argv[++i], options.hid.pid, 0xFFFF);
        } else if ((arg == L"--hid-usage-page" || arg == L"--hid-usagepage" ||
                    arg == L"--usage-page" || arg == L"--usagepage") &&
                   i + 1 < argc) {
            options.hid.usagePage = ParseUInt32OrKeep(arg.c_str(), argv[++i], options.hid.usagePage, 0xFFFF);
        } else if ((arg == L"--hid-usage" || arg == L"--usage") && i + 1 < argc) {
            options.hid.usage = ParseUInt32OrKeep(arg.c_str(), argv[++i], options.hid.usage, 0xFFFF);
        } else if (arg == L"--hid-report-id" && i + 1 < argc) {
            options.hid.reportId = ParseUInt32OrKeep(L"--hid-report-id", argv[++i], options.hid.reportId, 0xFF);
        } else if (arg == L"--hid-input-report-size" && i + 1 < argc) {
            options.hid.inputReportSize = ParseUInt32OrKeep(L"--hid-input-report-size", argv[++i], options.hid.inputReportSize, 65535);
        } else if (arg == L"--hid-output-report-size" && i + 1 < argc) {
            options.hid.outputReportSize = ParseUInt32OrKeep(L"--hid-output-report-size", argv[++i], options.hid.outputReportSize, 65535);
        } else if (arg == L"--hid-read-buffer-size" && i + 1 < argc) {
            options.hid.readBufferSize = ParseUInt32OrKeep(L"--hid-read-buffer-size", argv[++i], options.hid.readBufferSize, 1024 * 1024);
        } else if (arg == L"--hid-max-reports-per-poll" && i + 1 < argc) {
            options.hid.maxReportsPerPoll = ParseUInt32OrKeep(L"--hid-max-reports-per-poll", argv[++i], options.hid.maxReportsPerPoll, 4096);
        } else if (arg == L"--hid-max-video-frames" && i + 1 < argc) {
            options.hid.maxVideoFrames = ParseUInt32OrKeep(L"--hid-max-video-frames", argv[++i], options.hid.maxVideoFrames, 4096);
        } else if (arg == L"--hid-flow-mode" && i + 1 < argc) {
            options.hid.flowMode = ParseHidFlowModeOrKeep(argv[++i], options.hid.flowMode);
        } else if (arg == L"--hid-initial-buffer-ms" && i + 1 < argc) {
            UINT32 value = options.hid.initialBufferMs;
            if (ParseUInt32Value(argv[++i], 5000, &value)) {
                initialBufferOverride = value;
            } else {
                Log::Write(L"Invalid --hid-initial-buffer-ms value ignored: %s", argv[i]);
            }
        } else if (arg == L"--hid-media-delivery" && i + 1 < argc) {
            options.hid.mediaDeliveryMode =
                ParseHidMediaDeliveryModeOrKeep(argv[++i], options.hid.mediaDeliveryMode);
        } else if (arg == L"--hid-max-queue-latency-ms" && i + 1 < argc) {
            UINT32 value = options.hid.maxQueueLatencyMs;
            if (ParseUInt32Value(argv[++i], 60000, &value)) {
                maxQueueLatencyOverride = value;
            } else {
                Log::Write(L"Invalid --hid-max-queue-latency-ms value ignored: %s", argv[i]);
            }
        } else if (arg == L"--hid-catch-up-trigger-ms" && i + 1 < argc) {
            UINT32 value = options.hid.maxQueueLatencyMs;
            if (ParseUInt32Value(argv[++i], 60000, &value)) {
                maxQueueLatencyOverride = value;
            } else {
                Log::Write(L"Invalid --hid-catch-up-trigger-ms value ignored: %s", argv[i]);
            }
        } else if (arg == L"--hid-catch-up-recovery-buffer-ms" && i + 1 < argc) {
            UINT32 value = options.hid.catchUpRecoveryBufferMs;
            if (ParseUInt32Value(argv[++i], 5000, &value)) {
                catchUpRecoveryBufferOverride = value;
            } else {
                Log::Write(L"Invalid --hid-catch-up-recovery-buffer-ms value ignored: %s", argv[i]);
            }
        } else if (arg == L"--hid-session-probe-mode" && i + 1 < argc) {
            options.hid.sessionProbeMode =
                ParseHidSessionProbeModeOrKeep(argv[++i], options.hid.sessionProbeMode);
        } else if (arg == L"--hid-timeout-ms") {
            if (i + 1 < argc) {
                ++i;
            }
            parsed.valid = false;
            Log::Write(L"--hid-timeout-ms has been removed; HID transport health uses the session probe settings.");
        } else if (arg == L"--hid-video-frame-rate") {
            UINT32 value = 0;
            if (i + 1 >= argc || !ParsePositiveUInt32Decimal(argv[++i], &value)) {
                Log::Write(L"--hid-video-frame-rate requires an integer in range 1..4294967295.");
                parsed.valid = false;
            } else {
                options.hid.videoFrameRate = value;
            }
        } else if ((arg == L"--fps-cap" || arg == L"--hid-fps-cap") && i + 1 < argc) {
            options.hid.renderFpsCap = ParseUInt32OrKeep(arg.c_str(), argv[++i], options.hid.renderFpsCap, 240);
        } else if (arg == L"--hid-gst-playout-delay-ms" && i + 1 < argc) {
            options.hid.gstreamerPlayoutDelayMs = ParseUInt32OrKeep(
                L"--hid-gst-playout-delay-ms", argv[++i],
                options.hid.gstreamerPlayoutDelayMs, 2000);
        } else if (arg == L"--hid-silent-audio-policy") {
            if (i + 1 < argc) {
                ++i;
            }
            parsed.valid = false;
            Log::Write(L"--hid-silent-audio-policy has been removed; source silence is handled by the audio segment recovery policy.");
        } else if (arg == L"--hid-av-sync-mode" && i + 1 < argc) {
            options.hid.avSyncMode = ParseHidAvSyncModeOrKeep(argv[++i], options.hid.avSyncMode);
        } else if (arg == L"--hid-ws-port" && i + 1 < argc) {
            ++i;
            parsed.valid = false;
            Log::Write(L"--hid-ws-port has been removed; use the Axent-backed 7020 ControlPlane.");
        } else if (arg == L"--hid-ws-port") {
            parsed.valid = false;
            Log::Write(L"--hid-ws-port has been removed; use the Axent-backed 7020 ControlPlane.");
        } else if (arg == L"--hid-audio-sample-rate" && i + 1 < argc) {
            options.hid.audioSampleRate = ParseUInt32OrKeep(L"--hid-audio-sample-rate", argv[++i], options.hid.audioSampleRate, 384000);
        } else if (arg == L"--hid-audio-channels" && i + 1 < argc) {
            options.hid.audioChannels = ParseUInt32OrKeep(L"--hid-audio-channels", argv[++i], options.hid.audioChannels, 16);
        } else if (arg == L"--hid-audio-delay-ms" && i + 1 < argc) {
            options.hid.audioDelayMs = ParseUInt32OrKeep(L"--hid-audio-delay-ms", argv[++i], options.hid.audioDelayMs, 1000);
        } else if (arg == L"--hid-h264-feed-mode" && i + 1 < argc) {
            const std::wstring value = argv[++i];
            if (value == L"stream-chunk") {
                options.hid.h264FeedMode = HidH264FeedMode::StreamChunk;
            } else if (value == L"annexb-access-unit") {
                options.hid.h264FeedMode = HidH264FeedMode::AnnexBAccessUnit;
            } else {
                Log::Write(L"Unknown --hid-h264-feed-mode value ignored: %s", value.c_str());
            }
        } else if (arg == L"--hid-video-codec" && i + 1 < argc) {
            options.hid.videoCodec = ParseHidVideoCodecOrKeep(argv[++i], options.hid.videoCodec);
        } else if (arg == L"--hid-no-video") {
            options.hid.enableVideo = false;
        } else if (arg == L"--hid-no-audio") {
            options.hid.enableAudio = false;
        } else if (arg == L"--hid-muted") {
            options.hid.startMuted = true;
        } else if (arg == L"--hid-unmuted") {
            options.hid.startMuted = false;
        } else if (arg == L"--debug") {
            options.hid.debugUi = true;
        } else if (arg == L"--hid-media-diagnostics") {
            options.hid.mediaDiagnostics = true;
        } else if (arg == L"--hid-auto-keyframe-on-drop") {
            options.hid.autoKeyframeOnDrop = true;
        } else if (arg == L"--hid-no-auto-keyframe-on-drop") {
            options.hid.autoKeyframeOnDrop = false;
        } else if (arg == L"--airplay-name") {
            if(i+1>=argc || !argv[i+1][0] || std::wstring(argv[i+1]).rfind(L"--",0)==0){
                if(!unifiedArguments){parsed.valid=false;break;}
                if(i+1<argc && !argv[i+1][0]) ++i;
                parsed.ignoredOptions.push_back({{"option","--airplay-name"},{"reason","missingValue"},{"applied",false}});continue;
            }
            options.airplay.name = argv[++i];
        } else if (arg == L"--airplay-pin") {
            if (options.airplay.authMode != AirPlayAuthMode::None) {
                parsed.valid = false;
                Log::Write(L"--airplay-pin and --airplay-password may be specified only once and are mutually exclusive.");
            } else {
                options.airplay.authMode = AirPlayAuthMode::Pin;
                if (i + 1 < argc && argv[i + 1][0] != L'-') {
                    options.airplay.pin = argv[++i];
                }
            }
        } else if (arg == L"--airplay-password") {
            if (options.airplay.authMode != AirPlayAuthMode::None) {
                parsed.valid = false;
                Log::Write(L"--airplay-pin and --airplay-password may be specified only once and are mutually exclusive.");
            } else if (i + 1 < argc && argv[i + 1][0] != L'-') {
                options.airplay.authMode = AirPlayAuthMode::FixedPassword;
                options.airplay.password = argv[++i];
            } else {
                options.airplay.authMode = AirPlayAuthMode::RandomPassword;
            }
        } else if (arg == L"--airplay-no-audio") {
            options.airplay.enableAudio = false;
        } else if (arg == L"--airplay-video-sink" && i + 1 < argc) {
            options.airplay.videoSink = argv[++i];
        } else if (arg == L"--airplay-ws-port" && i + 1 < argc) {
            options.airplay.websocketPort = ParseUInt32OrKeep(L"--airplay-ws-port", argv[++i], options.airplay.websocketPort, 65535);
        } else if (arg == L"--airplay-debug") {
            options.airplay.debug = true;
        } else if (arg == L"--airplay-trace-packets") {
            options.airplay.debug = true;
            options.airplay.tracePackets = true;
        } else if (arg == L"--launch-check") {
            // Non-launch validation is handled before identity/media/UI setup.
        } else if (arg == L"--version") {
            // Handled before app startup; accepted here so it is not reported as unknown.
        } else if (arg == L"--log") {
            // Handled before Log::Initialize; accepted here so it is not reported as unknown.
        } else {
            const auto end=arg.find(L'=');const auto name=arg.substr(0,end);
            if(name.rfind(L"-",0)==0)parsed.ignoredOptions.push_back({{"option",LaunchUtf8(name)},{"reason","unknownOption"}});
            Log::Write(L"Unknown argument ignored (not applied).");
        }
    }

    LocalFree(argv);
    switch (options.hid.flowMode) {
    case HidFlowMode::Realtime:
        options.hid.initialBufferMs = 40;
        options.hid.maxQueueLatencyMs = 250;
        options.hid.catchUpRecoveryBufferMs = 15;
        break;
    case HidFlowMode::Off:
        options.hid.initialBufferMs = 120;
        options.hid.maxQueueLatencyMs = 0;
        options.hid.catchUpRecoveryBufferMs = 20;
        break;
    case HidFlowMode::Conservative:
    default:
        options.hid.initialBufferMs = 120;
        options.hid.maxQueueLatencyMs = 500;
        options.hid.catchUpRecoveryBufferMs = 20;
        break;
    }
    if (initialBufferOverride.has_value()) {
        options.hid.initialBufferMs = *initialBufferOverride;
    }
    if (maxQueueLatencyOverride.has_value()) {
        options.hid.maxQueueLatencyMs = *maxQueueLatencyOverride;
    }
    if (catchUpRecoveryBufferOverride.has_value()) {
        options.hid.catchUpRecoveryBufferMs = *catchUpRecoveryBufferOverride;
    }
    if(options.presentationProfile=="unified") {
        auto preferences=nlohmann::json::object();
        const auto overrides=nlohmann::json::parse(options.presentationStartupOverrides);
        for(const auto* field:{"capacity","enabledProtocols"})
            if(overrides.contains(field))preferences[field]=overrides.at(field);
        if(preferences.contains("enabledProtocols"))
            std::sort(preferences["enabledProtocols"].begin(),preferences["enabledProtocols"].end());
        if(!options.airplay.name.empty()) {
            const auto name=LaunchUtf8(options.airplay.name);
            if(!name.empty() && nearcast::control::IsAirPlayPreferenceValue("airplayName",name))
                preferences["airplayName"]=name;
            else parsed.ignoredOptions.push_back({{"option","--airplay-name"},{"reason","invalidValue"},{"applied",false}});
        }
        if(options.airplay.authMode==AirPlayAuthMode::RandomPassword)preferences["airplayRandomPassword"]=true;
        options.receiverStartupPreferences=preferences.dump();
        options.airplay.name=GenerateDefaultAirPlayName(); // Fallback when neither a saved nor an explicit name is set.
    } else if (options.airplay.name.empty()) {
        options.airplay.name = GenerateDefaultAirPlayName();
        Log::Write(L"AirPlay name not specified; generated receiver name '%s'.",
            options.airplay.name.c_str());
    }
    return parsed;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand)
{
    if (CommandLineHasFlag(L"--help") || CommandLineHasFlag(L"-h") || CommandLineHasFlag(L"/?")) {
        PrintHelpAndExit();
        return 0;
    }

    if (CommandLineHasFlag(L"--version")) {
        PrintVersionAndExit();
        return 0;
    }

    if (CommandLineHasFlag(L"--launch-check")) {
        const auto parsed=ParseCommandLine();
        const auto profile=parsed.options.presentationProfile.empty()?"unified":parsed.options.presentationProfile;
        const bool unified=profile=="unified";
        const auto stored=unified?nearcast::control::ReadPresentationSettingsFile(nearcast::control::ReceiverSettingsFilePath()):
            nearcast::control::SettingsStoreObservation{};
        const auto overrides=nlohmann::json::parse(parsed.options.presentationStartupOverrides);
        auto startup=nearcast::control::ResolvePresentationSettings(nearcast::control::DefaultUnifiedControlOptions().defaults,
            stored,overrides,unified&&parsed.options.internalDebug);
        startup["profileHint"]=profile;
        const bool supported=profile=="legacy"?overrides.empty():(!parsed.options.legacyCaptureOptionsExplicit &&
            parsed.options.sourceMode==AppSourceMode::All && parsed.options.airplay.authMode!=AirPlayAuthMode::FixedPassword &&
            parsed.options.airplay.authMode!=AirPlayAuthMode::Pin);
        const bool valid=parsed.valid && supported;
        const auto preferences=nearcast::control::ResolveAirPlayPreferences(stored,
            nlohmann::json::parse(parsed.options.receiverStartupPreferences));
        const auto name=unified && preferences["airplayName"]!=""?preferences["airplayName"].get<std::string>():LaunchUtf8(parsed.options.airplay.name);
        const auto auth=unified?(preferences["airplayRandomPassword"].get<bool>()?"randomPerConnection":"none"):
            parsed.options.airplay.authMode==AirPlayAuthMode::RandomPassword?"randomPerConnection":
            parsed.options.airplay.authMode==AirPlayAuthMode::None?"none":"legacyOnly";
        std::optional<std::uint16_t> portOverride;
        std::optional<std::string> bindOverride;
        if(parsed.options.controlPort)portOverride=static_cast<std::uint16_t>(*parsed.options.controlPort);
        if(parsed.options.controlBindAddress)bindOverride=LaunchUtf8(*parsed.options.controlBindAddress);
        const auto endpoint=nearcast::control::ResolveReceiverControlEndpoint(stored,portOverride,bindOverride);
        const nlohmann::json report={{"schemaVersion",1},{"valid",valid},{"profile",profile},
            {"startup",startup},{"settingsPersistence",unified},{"settingsStorageState",unified?stored.state:"unavailable"},
            {"controlPort",endpoint.port},{"controlBindAddress",endpoint.bindAddress},
            {"ignoredOptions",parsed.ignoredOptions},{"airplayAuthentication",auth},{"airplayName",name},
            {"internalDebug",parsed.options.internalDebug},{"runtimeInitialized",false}};
        const auto json=report.dump(-1,' ',true)+"\n";
        PrintTextAndExit(std::wstring(json.begin(),json.end()));return valid?0:2;
    }

    const IdentityMaintenanceCommand identityMaintenance = ParseIdentityMaintenanceCommand();
    if (identityMaintenance.operation != IdentityMaintenanceCommand::Operation::None ||
        !identityMaintenance.valid) {
        return RunIdentityMaintenanceCommand(identityMaintenance);
    }

    const bool fileLoggingEnabled = CommandLineHasFlag(L"--log");
    EarlyDiagnostics::SetFileLoggingEnabled(fileLoggingEnabled);
    EarlyDiagnostics::Checkpoint(L"wWinMain entered before early exception handler");
    SetUnhandledExceptionFilter(EarlyDiagnostics::UnhandledExceptionFilter);
    EarlyDiagnostics::Checkpoint(L"Early unhandled exception filter installed before Log::Initialize");
    EarlyDiagnostics::Checkpoint(L"Before Log::Initialize");
    Log::Initialize(fileLoggingEnabled);
    EarlyDiagnostics::Checkpoint(L"Log::Initialize returned");
    SetUnhandledExceptionFilter(+[](EXCEPTION_POINTERS* pointers) -> LONG {
        // The normal logger replaces the early handler after startup. Keep
        // its dump capture too, before Shutdown joins any faulting workers.
        if (CommandLineHasFlag(L"--log")) {
            const auto path = EarlyDiagnostics::WriteMiniDump(pointers);
            if (!path.empty()) {
                Log::Write(Log::LogLevel::Error, Log::LogCategory::General,
                           L"Crash minidump created: %s", path.c_str());
            }
        }
        return Log::UnhandledExceptionFilter(pointers);
    });
    std::set_terminate(Log::TerminateHandler);
    EarlyDiagnostics::Checkpoint(L"Unhandled exception and terminate handlers installed");
    Log::Checkpoint(L"wWinMain entered. instance=0x%p showCommand=%d", instance, showCommand);
    Log::Write(L"Command line: %s", GetCommandLineW());
    LogStartupEnvironment();

    Log::Checkpoint(L"ParseCommandLine before media initialization");
    const ParsedCommandLine parsedCommandLine = ParseCommandLine();
    for (const auto& item : parsedCommandLine.ignoredOptions) {
        const auto name = item.value("option", std::string());
        const auto reason = item.value("reason", std::string());
        Log::Write(L"Startup option not applied: %hs (%hs)", name.c_str(), reason.c_str());
    }
    if (!parsedCommandLine.valid) {
        Log::Shutdown();
        return static_cast<int>(E_INVALIDARG);
    }

    AppOptions options = parsedCommandLine.options;
    nearcast::identity::InstallationIdentityStore identityStore(
        nearcast::identity::InstallationIdentityStore::DefaultMachineIdentityDirectory());
    const auto identityLoad = identityStore.Load();
    options.installationIdentityState = identityLoad.state;
    if (!nearcast::identity::AllowsNormalStartup(identityLoad.state)) {
        Log::Write(L"NearHub Cast installation identity state=%s; refusing startup before window/media initialization.",
            nearcast::identity::InstallationIdentityStateName(identityLoad.state));
        Log::Shutdown();
        return static_cast<int>(HRESULT_FROM_WIN32(ERROR_NOT_READY));
    }
    if (identityLoad.ready()) {
        options.installationIdentity = *identityLoad.identity;
        Log::Write(L"NearHub Cast installation identity state=ready sourceEndpointId=%hs",
            options.installationIdentity.sourceEndpointId.c_str());
    } else {
        Log::Write(L"NearHub Cast installation identity state=unprovisioned; continuing with legacy endpoint behavior.");
    }

    Log::Checkpoint(L"EnableDpiAwareness");
    EnableDpiAwareness();

    Log::Checkpoint(L"CoInitializeEx(COINIT_MULTITHREADED)");
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        LogHResult(L"CoInitializeEx", hr);
        Log::Shutdown();
        return static_cast<int>(hr);
    }
    Log::Write(L"CoInitializeEx succeeded.");

    Log::Checkpoint(L"MFStartup");
    hr = MFStartup(MF_VERSION);
    if (FAILED(hr)) {
        LogHResult(L"MFStartup", hr);
        CoUninitialize();
        Log::Shutdown();
        return static_cast<int>(hr);
    }
    Log::Write(L"MFStartup succeeded. MF_VERSION=0x%08X", static_cast<unsigned int>(MF_VERSION));

    if (options.hid.debugUi) {
        Log::SetMinimumLevel(Log::LogLevel::Debug);
        Log::Write(Log::LogLevel::Info, Log::LogCategory::App, L"Log level raised to debug by --debug.");
    }
    Log::Write(L"nearcast build git='%s' built='%s'", NEARCAST_GIT_SHA, NEARCAST_BUILD_TIME_UTC);

    HANDLE singleInstanceMutex = CreateMutexW(nullptr, TRUE, L"Local\\MostormLabs.NearCast.Instance");
    if (!singleInstanceMutex) {
        LogHResult(L"CreateMutexW(single instance)", HResultFromLastError());
    } else if (GetLastError() == ERROR_ALREADY_EXISTS) {
        Log::Write(L"Another NearHub Cast instance is already running; exiting this duplicate launch.");
        CloseHandle(singleInstanceMutex);
        Log::Checkpoint(L"MFShutdown");
        LOG_IF_FAILED(MFShutdown(), L"MFShutdown");
        Log::Checkpoint(L"CoUninitialize");
        CoUninitialize();
        Log::Shutdown();
        return 0;
    }

    const wchar_t* backendName = L"capture";
    if (options.videoBackend == VideoBackend::SourceReader) {
        backendName = L"source-reader";
    } else if (options.videoBackend == VideoBackend::SelfTest) {
        backendName = L"self-test";
    }

    Log::Write(L"Starting NearHub Cast. source='%s', UVC match='%s', UAC match='%s', video-backend='%s', video-format='%s', video-fps=%u, preview-sink='%d', overlay=%s",
        SourceModeName(options.sourceMode),
        options.uvcMatch.c_str(),
        options.uacMatch.c_str(),
        backendName,
        options.preferH264 ? L"h264" : L"auto",
        options.targetVideoFps,
        static_cast<int>(options.previewSinkMode),
        options.enableOverlay ? L"enabled" : L"disabled");
    if (options.sourceMode == AppSourceMode::Hid || options.sourceMode == AppSourceMode::All) {
        const std::wstring inputReportSizeText =
            options.hid.inputReportSize == 0 ? L"auto" : std::to_wstring(options.hid.inputReportSize);
        const std::wstring outputReportSizeText =
            options.hid.outputReportSize == 0 ? L"auto" : std::to_wstring(options.hid.outputReportSize);
        Log::Write(
            L"HID renderer selection: configured=%s origin=%s compiled=%s fallback=mf-d3d11",
            HidRenderBackendName(options.hid.renderBackend),
            options.hid.renderBackendExplicit ? L"cli" : L"default",
            HidGstreamerBackendCompiled() ? L"yes" : L"no");
        Log::Write(L"HID options: provider=%s renderBackend=%s videoCodec=%s path='%s' serial='%s' vid=0x%04X pid=0x%04X usagePage=0x%04X usage=0x%04X reportId=0x%02X inputReportSize=%s outputReportSize=%s readBufferSize=%u maxReportsPerPoll=%u configuredMaxVideoFrames=%u flowMode=%s mediaDelivery=%s initialBufferMs=%u maxQueueLatencyMs=%u catchUpRecoveryBufferMs=%u sessionProbeMode=%s sessionProbeIntervalMs=%u sessionProbeTimeoutMs=%u sessionProbeFailureThreshold=%u fpsCap=%u gstPlayoutDelayMs=%u avSyncMode=%s mediaDiagnostics=%s h264FeedMode='%s' video=%s audio=%s audio=%uHz/%uch audioDelayMs=%u muted=%s uiMode=%s autoKeyframeOnDrop=%s",
            HidProviderModeName(options.hid.provider),
            HidRenderBackendName(options.hid.renderBackend),
            HidVideoCodecName(options.hid.videoCodec),
            options.hid.path.c_str(),
            options.hid.serial.c_str(),
            options.hid.vid,
            options.hid.pid,
            options.hid.usagePage,
            options.hid.usage,
            options.hid.reportId,
            inputReportSizeText.c_str(),
            outputReportSizeText.c_str(),
            options.hid.readBufferSize,
            options.hid.maxReportsPerPoll,
            options.hid.maxVideoFrames,
            HidFlowModeName(options.hid.flowMode),
            HidMediaDeliveryModeName(options.hid.mediaDeliveryMode),
            options.hid.initialBufferMs,
            options.hid.maxQueueLatencyMs,
            options.hid.catchUpRecoveryBufferMs,
            HidSessionProbeModeName(options.hid.sessionProbeMode),
            options.hid.sessionProbeIntervalMs,
            options.hid.sessionProbeTimeoutMs,
            options.hid.sessionProbeFailureThreshold,
            options.hid.renderFpsCap,
            options.hid.gstreamerPlayoutDelayMs,
            HidAvSyncModeName(options.hid.avSyncMode),
            options.hid.mediaDiagnostics ? L"enabled" : L"disabled",
            options.hid.h264FeedMode == HidH264FeedMode::AnnexBAccessUnit ? L"annexb-access-unit" : L"stream-chunk",
            options.hid.enableVideo ? L"enabled" : L"disabled",
            options.hid.enableAudio ? L"enabled" : L"disabled",
            options.hid.audioSampleRate,
            options.hid.audioChannels,
            options.hid.audioDelayMs,
            options.hid.startMuted ? L"true" : L"false",
            options.hid.debugUi ? L"debug" : L"product",
            options.hid.autoKeyframeOnDrop ? L"true" : L"false");
    }
    if (options.sourceMode == AppSourceMode::AirPlay || options.sourceMode == AppSourceMode::All) {
        Log::Write(L"AirPlay options: name='%s' authMode=%d pin=%s password=%s audio=%s videoSink='%s' wsPort=%u debug=%s packetTrace=%s",
            options.airplay.name.c_str(),
            static_cast<int>(options.airplay.authMode),
            SetText(options.airplay.pin),
            SetText(options.airplay.password),
            options.airplay.enableAudio ? L"enabled" : L"disabled",
            options.airplay.videoSink.c_str(),
            options.airplay.websocketPort,
            options.airplay.debug ? L"true" : L"false",
            options.airplay.tracePackets ? L"true" : L"false");
    }

    int exitCode = 0;
    {
        App app;
        Log::Checkpoint(L"App::Initialize");
        hr = app.Initialize(instance, showCommand, options);
        if (SUCCEEDED(hr)) {
            Log::Checkpoint(L"App::Run message loop");
            exitCode = app.Run();
            Log::Write(L"Message loop exited. exitCode=%d", exitCode);
        } else {
            LogHResult(L"App::Initialize", hr);
            exitCode = static_cast<int>(hr);
        }
        Log::Checkpoint(L"App::Shutdown");
        app.Shutdown();
    }

    Log::Checkpoint(L"MFShutdown");
    LOG_IF_FAILED(MFShutdown(), L"MFShutdown");
    Log::Checkpoint(L"CoUninitialize");
    CoUninitialize();
    if (singleInstanceMutex) {
        CloseHandle(singleInstanceMutex);
    }
    Log::Write(L"Process exiting. exitCode=%d", exitCode);
    Log::Shutdown();
    return exitCode;
}
