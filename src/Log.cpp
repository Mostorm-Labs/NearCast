#include "Log.h"

#include <shlobj.h>
#include <strsafe.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

std::mutex g_logMutex;
std::mutex g_logFileMutex;
std::condition_variable g_flushCondition;
HANDLE g_logFile = INVALID_HANDLE_VALUE;
std::wstring g_logFilePath;
std::wstring g_lastCheckpoint;
thread_local std::wstring g_threadCheckpoint;
std::atomic_bool g_logInitialized { false };
std::thread g_flushThread;
std::vector<std::string> g_pendingLogLines;
bool g_flushThreadStop = false;
bool g_fileLoggingEnabled = false;

bool DirectoryExists(const std::wstring& path)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool EnsureDirectory(const std::wstring& path)
{
    if (path.empty() || DirectoryExists(path)) {
        return true;
    }

    const size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        if (!EnsureDirectory(path.substr(0, slash))) {
            return false;
        }
    }

    if (CreateDirectoryW(path.c_str(), nullptr)) {
        return true;
    }

    const DWORD error = GetLastError();
    return error == ERROR_ALREADY_EXISTS && DirectoryExists(path);
}

std::wstring TrimTrailingSlashes(std::wstring path)
{
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) {
        path.pop_back();
    }
    return path;
}

std::wstring DirectoryName(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return {};
    }

    return path.substr(0, slash);
}

std::wstring ExecutableDirectory()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) {
            return {};
        }

        if (length < path.size()) {
            path.resize(length);
            return DirectoryName(path);
        }

        if (path.size() >= 32768) {
            return {};
        }

        path.resize(path.size() * 2);
    }
}

std::wstring TempDirectory()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetTempPathW(static_cast<DWORD>(path.size()), path.data());
        if (length == 0) {
            return {};
        }

        if (length < path.size()) {
            path.resize(length);
            return TrimTrailingSlashes(path);
        }

        path.resize(static_cast<size_t>(length) + 1);
    }
}

std::wstring EnvironmentDirectory(const wchar_t* name)
{
    const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
    if (required == 0) {
        return {};
    }

    std::wstring path(required, L'\0');
    const DWORD length = GetEnvironmentVariableW(name, path.data(), required);
    if (length == 0 || length >= required) {
        return {};
    }

    path.resize(length);
    return TrimTrailingSlashes(path);
}

std::wstring LocalAppDataDirectory()
{
    const std::wstring environmentPath = EnvironmentDirectory(L"LOCALAPPDATA");
    if (!environmentPath.empty()) {
        return environmentPath;
    }

    PWSTR knownFolderPath = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &knownFolderPath);
    if (SUCCEEDED(hr) && knownFolderPath != nullptr) {
        std::wstring result = TrimTrailingSlashes(knownFolderPath);
        CoTaskMemFree(knownFolderPath);
        return result;
    }

    if (knownFolderPath != nullptr) {
        CoTaskMemFree(knownFolderPath);
    }

    return EnvironmentDirectory(L"LOCALAPPDATA");
}

std::wstring BuildLogFileName()
{
    SYSTEMTIME now = {};
    GetLocalTime(&now);

    wchar_t name[128] = {};
    StringCchPrintfW(
        name,
        ARRAYSIZE(name),
        L"nearcast-%04u%02u%02u-%02u%02u%02u-%lu.log",
        now.wYear,
        now.wMonth,
        now.wDay,
        now.wHour,
        now.wMinute,
        now.wSecond,
        GetCurrentProcessId());
    return name;
}

void AddLogPathCandidate(std::vector<std::wstring>& candidates, const std::wstring& directory, const std::wstring& fileName)
{
    if (directory.empty()) {
        return;
    }

    const std::wstring path = directory + L"\\" + fileName;
    for (const auto& candidate : candidates) {
        if (_wcsicmp(candidate.c_str(), path.c_str()) == 0) {
            return;
        }
    }

    candidates.push_back(path);
}

HANDLE TryOpenLogFileCandidate(const std::wstring& candidate, std::wstring& path)
{
    if (candidate.empty()) {
        return INVALID_HANDLE_VALUE;
    }

    const std::wstring directory = DirectoryName(candidate);
    if (!directory.empty() && !EnsureDirectory(directory)) {
        return INVALID_HANDLE_VALUE;
    }

    HANDLE file = CreateFileW(
        candidate.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        path = candidate;
    }

    return file;
}

HANDLE TryOpenPrimaryLogFile(const std::wstring& fileName, std::wstring& path)
{
    const std::wstring executableDirectory = ExecutableDirectory();
    if (executableDirectory.empty()) {
        return TryOpenLogFileCandidate(fileName, path);
    }

    return TryOpenLogFileCandidate(executableDirectory + L"\\" + fileName, path);
}

HANDLE TryOpenFallbackLogFile(const std::wstring& fileName, std::wstring& path)
{
    std::vector<std::wstring> candidates;

    const std::wstring localAppDataFromEnvironment = EnvironmentDirectory(L"LOCALAPPDATA");
    if (!localAppDataFromEnvironment.empty()) {
        AddLogPathCandidate(candidates, localAppDataFromEnvironment + L"\\nearcast\\logs", fileName);
    }

    AddLogPathCandidate(candidates, TempDirectory(), fileName);
    candidates.push_back(fileName);
    for (const auto& candidate : candidates) {
        HANDLE file = TryOpenLogFileCandidate(candidate, path);
        if (file != INVALID_HANDLE_VALUE) {
            return file;
        }
    }

    const std::wstring localAppData = LocalAppDataDirectory();
    if (!localAppData.empty()) {
        HANDLE file = TryOpenLogFileCandidate(localAppData + L"\\nearcast\\logs\\" + fileName, path);
        if (file != INVALID_HANDLE_VALUE) {
            return file;
        }
    }

    path.clear();
    return INVALID_HANDLE_VALUE;
}

HANDLE OpenLogFile(std::wstring& path)
{
    const std::wstring fileName = BuildLogFileName();

    HANDLE file = TryOpenPrimaryLogFile(fileName, path);
    if (file != INVALID_HANDLE_VALUE) {
        return file;
    }

    return TryOpenFallbackLogFile(fileName, path);
}

std::string WideToUtf8Line(const wchar_t* text)
{
    if (text == nullptr) {
        return {};
    }

    const int required = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (required <= 1) {
        return "\r\n";
    }

    std::string result(static_cast<size_t>(required), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), required, nullptr, nullptr);
    if (!result.empty()) {
        result.pop_back();
    }
    result.append("\r\n");
    return result;
}

void QueueLineLocked(const wchar_t* line)
{
    if (g_logFile == INVALID_HANDLE_VALUE) {
        return;
    }

    g_pendingLogLines.push_back(WideToUtf8Line(line));
}

void DrainPendingLines(bool forceFlush)
{
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        lines.swap(g_pendingLogLines);
    }

    if (lines.empty()) {
        return;
    }

    std::lock_guard<std::mutex> fileLock(g_logFileMutex);
    if (g_logFile == INVALID_HANDLE_VALUE) {
        return;
    }

    for (const auto& line : lines) {
        DWORD written = 0;
        WriteFile(g_logFile, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    }

    if (forceFlush) {
        FlushFileBuffers(g_logFile);
    }
}

void FlushWorkerThread()
{
    for (;;) {
        bool shouldStop = false;
        {
            std::unique_lock<std::mutex> lock(g_logMutex);
            g_flushCondition.wait_for(lock, std::chrono::seconds(5), []() {
                return g_flushThreadStop;
            });
            shouldStop = g_flushThreadStop;
        }

        DrainPendingLines(shouldStop);
        if (shouldStop) {
            break;
        }
    }
}

void StartFlushThreadLocked()
{
    if (g_logFile == INVALID_HANDLE_VALUE || g_flushThread.joinable()) {
        return;
    }

    g_flushThreadStop = false;
    g_flushThread = std::thread(FlushWorkerThread);
}

void StopFlushThread()
{
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        g_flushThreadStop = true;
    }
    g_flushCondition.notify_all();

    if (g_flushThread.joinable()) {
        g_flushThread.join();
    }
}

void FlushNow()
{
    DrainPendingLines(true);
}

void WriteLineLocked(const wchar_t* line)
{
#if defined(_DEBUG)
    OutputDebugStringW(line);
    OutputDebugStringW(L"\r\n");
#else
    if (IsDebuggerPresent()) {
        OutputDebugStringW(line);
        OutputDebugStringW(L"\r\n");
    }
#endif
    QueueLineLocked(line);
}

void WriteRaw(const wchar_t* format, va_list args, bool forceFlush)
{
    wchar_t message[2048] = {};
    StringCchVPrintfW(message, ARRAYSIZE(message), format, args);

    SYSTEMTIME now = {};
    GetLocalTime(&now);

    wchar_t line[2300] = {};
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
        message);

    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        WriteLineLocked(line);
    }

    if (forceFlush) {
        FlushNow();
    }
}

std::wstring LastCheckpoint()
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    return g_lastCheckpoint;
}

std::wstring LastThreadCheckpoint()
{
    return g_threadCheckpoint;
}

} // namespace

namespace Log {

void Initialize(bool enableFileLogging)
{
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        if (g_logInitialized.load()) {
            if (enableFileLogging && !g_fileLoggingEnabled) {
                g_fileLoggingEnabled = true;
                g_logFile = OpenLogFile(g_logFilePath);
                wchar_t line[2300] = {};
                if (g_logFile != INVALID_HANDLE_VALUE) {
                    StringCchPrintfW(line, ARRAYSIZE(line), L"Log file: %s", g_logFilePath.c_str());
                } else {
                    StringCchCopyW(line, ARRAYSIZE(line), L"Log file could not be opened; falling back to OutputDebugStringW only.");
                }
                WriteLineLocked(line);
                StartFlushThreadLocked();
            }
            return;
        }

        g_fileLoggingEnabled = enableFileLogging;
        if (g_fileLoggingEnabled) {
            g_logFile = OpenLogFile(g_logFilePath);
        } else {
            g_logFile = INVALID_HANDLE_VALUE;
            g_logFilePath.clear();
        }
        g_logInitialized.store(true);

        wchar_t line[2300] = {};
        if (!g_fileLoggingEnabled) {
            StringCchCopyW(line, ARRAYSIZE(line), L"File logging disabled. Pass --log to enable nearcast log files.");
        } else if (g_logFile != INVALID_HANDLE_VALUE) {
            StringCchPrintfW(line, ARRAYSIZE(line), L"Log file: %s", g_logFilePath.c_str());
        } else {
            StringCchCopyW(line, ARRAYSIZE(line), L"Log file could not be opened; falling back to OutputDebugStringW only.");
        }

        WriteLineLocked(line);
    }

    FlushNow();

    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        StartFlushThreadLocked();
    }
}

void Shutdown()
{
    if (g_logInitialized.load()) {
        Write(L"Log shutdown.");
    }

    StopFlushThread();
    FlushNow();

    {
        std::lock_guard<std::mutex> fileLock(g_logFileMutex);
        if (g_logFile != INVALID_HANDLE_VALUE) {
            CloseHandle(g_logFile);
            g_logFile = INVALID_HANDLE_VALUE;
        }
    }

    std::lock_guard<std::mutex> lock(g_logMutex);
    g_fileLoggingEnabled = false;
    g_logFilePath.clear();
    g_logInitialized.store(false);
}

std::wstring FilePath()
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    return g_logFilePath;
}

void Checkpoint(const wchar_t* format, ...)
{
    if (!g_logInitialized.load()) {
        Initialize();
    }

    wchar_t message[2048] = {};
    va_list args;
    va_start(args, format);
    StringCchVPrintfW(message, ARRAYSIZE(message), format, args);
    va_end(args);

    g_threadCheckpoint = message;
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        g_lastCheckpoint = message;
    }

    Write(L"Checkpoint: %s", message);
    FlushNow();
}

void Write(const wchar_t* format, ...)
{
    if (!g_logInitialized.load()) {
        Initialize();
    }

    va_list args;
    va_start(args, format);
    WriteRaw(format, args, false);
    va_end(args);
}

LONG WINAPI UnhandledExceptionFilter(EXCEPTION_POINTERS* exceptionPointers)
{
    const std::wstring threadCheckpoint = LastThreadCheckpoint();
    if (!threadCheckpoint.empty()) {
        Write(L"Last checkpoint on crashing thread: %s", threadCheckpoint.c_str());
    }

    const std::wstring checkpoint = LastCheckpoint();
    if (!checkpoint.empty()) {
        Write(L"Last checkpoint in process: %s", checkpoint.c_str());
    }

    if (exceptionPointers != nullptr && exceptionPointers->ExceptionRecord != nullptr) {
        Write(
            L"Unhandled exception: code=0x%08X flags=0x%08X address=0x%p",
            static_cast<unsigned int>(exceptionPointers->ExceptionRecord->ExceptionCode),
            static_cast<unsigned int>(exceptionPointers->ExceptionRecord->ExceptionFlags),
            exceptionPointers->ExceptionRecord->ExceptionAddress);
    } else {
        Write(L"Unhandled exception: <no exception record>");
    }

    FlushNow();
    Shutdown();
    return EXCEPTION_EXECUTE_HANDLER;
}

void TerminateHandler()
{
    const std::wstring threadCheckpoint = LastThreadCheckpoint();
    if (!threadCheckpoint.empty()) {
        Write(L"Last checkpoint on terminating thread: %s", threadCheckpoint.c_str());
    }

    const std::wstring checkpoint = LastCheckpoint();
    if (!checkpoint.empty()) {
        Write(L"Last checkpoint in process: %s", checkpoint.c_str());
    }

    Write(L"std::terminate called.");
    FlushNow();
    Shutdown();
    std::abort();
}

} // namespace Log
