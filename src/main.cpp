#include "App.h"
#include "HResult.h"
#include "Log.h"

#include <mfapi.h>
#include <shellapi.h>
#include <strsafe.h>

#include <cstring>
#include <cstdlib>
#include <exception>
#include <intrin.h>
#include <string>

namespace {

#ifndef USB_CAST_RECEIVER_GIT_SHA
#define USB_CAST_RECEIVER_GIT_SHA L"unknown"
#endif

#ifndef USB_CAST_RECEIVER_BUILD_TIME_UTC
#define USB_CAST_RECEIVER_BUILD_TIME_UTC L"unknown"
#endif

UINT32 ParseVideoFpsValue(const std::wstring& value)
{
    wchar_t* end = nullptr;
    const unsigned long parsed = std::wcstoul(value.c_str(), &end, 10);
    if (value.empty() || end == value.c_str() || *end != L'\0' || parsed == 0 || parsed > 240) {
        Log::Write(L"Invalid --video-fps value ignored: %s", value.c_str());
        return 0;
    }

    return static_cast<UINT32>(parsed);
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

std::wstring DirectoryNameFromPath(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return {};
    }

    return path.substr(0, slash);
}

std::wstring EarlyTracePath()
{
    static std::wstring path;
    if (!path.empty()) {
        return path;
    }

    SYSTEMTIME now = {};
    GetLocalTime(&now);

    wchar_t fileName[128] = {};
    StringCchPrintfW(
        fileName,
        ARRAYSIZE(fileName),
        L"UsbCastReceiver-early-%04u%02u%02u-%02u%02u%02u-%lu.log",
        now.wYear,
        now.wMonth,
        now.wDay,
        now.wHour,
        now.wMinute,
        now.wSecond,
        GetCurrentProcessId());

    const std::wstring modulePath = ModuleFileName();
    const std::wstring moduleDirectory = DirectoryNameFromPath(modulePath);
    if (!moduleDirectory.empty()) {
        path = moduleDirectory + L"\\" + fileName;
        return path;
    }

    wchar_t tempPath[MAX_PATH] = {};
    const DWORD length = GetTempPathW(ARRAYSIZE(tempPath), tempPath);
    if (length != 0 && length < ARRAYSIZE(tempPath)) {
        path = std::wstring(tempPath) + fileName;
        return path;
    }

    path = fileName;
    return path;
}

void WriteEarlyTrace(const wchar_t* message)
{
    SYSTEMTIME now = {};
    GetLocalTime(&now);

    wchar_t line[2048] = {};
    StringCchPrintfW(
        line,
        ARRAYSIZE(line),
        L"%04u-%02u-%02u %02u:%02u:%02u.%03u [tid:%lu] %s",
        now.wYear,
        now.wMonth,
        now.wDay,
        now.wHour,
        now.wMinute,
        now.wSecond,
        now.wMilliseconds,
        GetCurrentThreadId(),
        message != nullptr ? message : L"<null>");

    OutputDebugStringW(line);
    OutputDebugStringW(L"\r\n");

    const std::wstring path = EarlyTracePath();
    HANDLE file = CreateFileW(
        path.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }

    char utf8[4096] = {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, ARRAYSIZE(utf8), nullptr, nullptr);
    if (bytes > 1) {
        DWORD written = 0;
        WriteFile(file, utf8, static_cast<DWORD>(bytes - 1), &written, nullptr);
        WriteFile(file, "\r\n", 2, &written, nullptr);
    }

    FlushFileBuffers(file);
    CloseHandle(file);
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

AppOptions ParseCommandLine()
{
    AppOptions options;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) {
        LogHResult(L"CommandLineToArgvW", HResultFromLastError());
        return options;
    }

    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--uvc-match" && i + 1 < argc) {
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
        } else if (arg == L"--no-overlay") {
            options.enableOverlay = false;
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
        } else {
            Log::Write(L"Unknown argument ignored: %s", arg.c_str());
        }
    }

    LocalFree(argv);
    return options;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand)
{
    WriteEarlyTrace(L"wWinMain entered before Log::Initialize");
    Log::Initialize();
    WriteEarlyTrace(L"Log::Initialize returned");
    SetUnhandledExceptionFilter(Log::UnhandledExceptionFilter);
    std::set_terminate(Log::TerminateHandler);
    WriteEarlyTrace(L"Unhandled exception and terminate handlers installed");
    Log::Checkpoint(L"wWinMain entered. instance=0x%p showCommand=%d", instance, showCommand);
    Log::Write(L"Command line: %s", GetCommandLineW());
    LogStartupEnvironment();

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

    Log::Checkpoint(L"ParseCommandLine");
    const AppOptions options = ParseCommandLine();
    Log::Write(L"UsbCastReceiver build git='%s' built='%s'", USB_CAST_RECEIVER_GIT_SHA, USB_CAST_RECEIVER_BUILD_TIME_UTC);

    const wchar_t* backendName = L"capture";
    if (options.videoBackend == VideoBackend::SourceReader) {
        backendName = L"source-reader";
    } else if (options.videoBackend == VideoBackend::SelfTest) {
        backendName = L"self-test";
    }

    Log::Write(L"Starting UsbCastReceiver. UVC match='%s', UAC match='%s', video-backend='%s', video-format='%s', video-fps=%u, preview-sink='%d', overlay=%s",
        options.uvcMatch.c_str(),
        options.uacMatch.c_str(),
        backendName,
        options.preferH264 ? L"h264" : L"auto",
        options.targetVideoFps,
        static_cast<int>(options.previewSinkMode),
        options.enableOverlay ? L"enabled" : L"disabled");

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
    Log::Write(L"Process exiting. exitCode=%d", exitCode);
    Log::Shutdown();
    return exitCode;
}
