#include "Log.h"

#include <shlobj.h>
#include <strsafe.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

struct PendingLogLine {
    std::string text;
    Log::LogLevel level = Log::LogLevel::Info;
    bool mandatory = false;
};

constexpr std::size_t kDefaultQueueLimit = 8192;
constexpr std::uint64_t kDefaultMaxSegmentBytes = 10ull * 1024ull * 1024ull;
constexpr std::size_t kDefaultRetainedSegments = 5;
constexpr std::uint64_t kDefaultRetentionDays = 7;
constexpr std::size_t kDefaultRetentionFiles = 100;
constexpr std::uint64_t kDefaultRetentionBytes = 100ull * 1024ull * 1024ull;
constexpr ULONGLONG kFileTimeTicksPerDay = 24ull * 60ull * 60ull * 10000000ull;

std::mutex g_logMutex;
std::mutex g_logFileMutex;
std::condition_variable g_flushCondition;
HANDLE g_logFile = INVALID_HANDLE_VALUE;
std::wstring g_logFilePath;
std::wstring g_logDirectory;
std::wstring g_logFilePrefix;
std::uint64_t g_logSegmentBytes = 0;
std::size_t g_logSegmentIndex = 0;
std::wstring g_lastCheckpoint;
thread_local std::wstring g_threadCheckpoint;
std::atomic_bool g_logInitialized { false };
std::atomic<int> g_minimumLevel { static_cast<int>(Log::LogLevel::Info) };
std::atomic<std::uint64_t> g_droppedLineCount { 0 };
std::thread g_flushThread;
std::vector<PendingLogLine> g_pendingLogLines;
std::uint64_t g_droppedSinceLastSummary = 0;
bool g_flushThreadStop = false;
bool g_fileLoggingEnabled = false;
std::size_t g_queueLimit = kDefaultQueueLimit;
std::uint64_t g_maxSegmentBytes = kDefaultMaxSegmentBytes;
std::size_t g_retainedSegments = kDefaultRetainedSegments;
std::uint64_t g_retentionDays = kDefaultRetentionDays;
std::size_t g_retentionFiles = kDefaultRetentionFiles;
std::uint64_t g_retentionBytes = kDefaultRetentionBytes;

#if defined(NEARCAST_LOG_TESTING)
bool g_hasTestOptions = false;
Log::TestOptions g_testOptions;
#endif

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

std::wstring BuildLogFilePrefix()
{
#if defined(NEARCAST_LOG_TESTING)
    if (g_hasTestOptions && !g_testOptions.filePrefix.empty()) {
        return g_testOptions.filePrefix;
    }
#endif

    SYSTEMTIME now = {};
    GetLocalTime(&now);

    wchar_t name[128] = {};
    StringCchPrintfW(
        name,
        ARRAYSIZE(name),
        L"nearcast-%04u%02u%02u-%02u%02u%02u-%lu",
        now.wYear,
        now.wMonth,
        now.wDay,
        now.wHour,
        now.wMinute,
        now.wSecond,
        GetCurrentProcessId());
    return name;
}

std::wstring BuildSegmentFileName(const std::wstring& prefix, std::size_t segmentIndex)
{
    wchar_t suffix[32] = {};
    StringCchPrintfW(suffix, ARRAYSIZE(suffix), L"-%03zu.log", segmentIndex);
    return prefix + suffix;
}

std::wstring BuildSegmentPath(std::size_t segmentIndex)
{
    const std::wstring fileName = BuildSegmentFileName(g_logFilePrefix, segmentIndex);
    if (g_logDirectory.empty()) {
        return fileName;
    }
    return g_logDirectory + L"\\" + fileName;
}

struct RetentionCandidate {
    std::wstring path;
    FILETIME lastWriteTime = {};
    std::uint64_t bytes = 0;
    DWORD processId = 0;
    bool protectedFile = false;
};

bool IsDecimal(const std::wstring& value)
{
    if (value.empty()) {
        return false;
    }
    for (wchar_t character : value) {
        if (character < L'0' || character > L'9') {
            return false;
        }
    }
    return true;
}

bool ParseNearCastLogProcessId(const std::wstring& fileName, DWORD& processId)
{
    constexpr wchar_t kPrefix[] = L"nearcast-";
    constexpr std::size_t kPrefixLength = ARRAYSIZE(kPrefix) - 1;
    if (fileName.size() <= kPrefixLength + 4 || fileName.compare(0, kPrefixLength, kPrefix) != 0 ||
        fileName.substr(fileName.size() - 4) != L".log") {
        return false;
    }

    std::wstring stem = fileName.substr(kPrefixLength, fileName.size() - kPrefixLength - 4);
    if (stem.rfind(L"early-", 0) == 0) {
        stem.erase(0, 6);
    }
    const std::size_t dateDash = stem.find(L'-');
    const std::size_t timeDash = dateDash == std::wstring::npos ? std::wstring::npos : stem.find(L'-', dateDash + 1);
    const std::size_t processDash = timeDash == std::wstring::npos ? std::wstring::npos : stem.find(L'-', timeDash + 1);
    if (dateDash != 8 || timeDash != 15 ||
        !IsDecimal(stem.substr(0, dateDash)) || !IsDecimal(stem.substr(dateDash + 1, 6))) {
        return false;
    }

    const std::size_t processEnd = processDash == std::wstring::npos ? stem.size() : processDash;
    const std::wstring processText = stem.substr(timeDash + 1, processEnd - timeDash - 1);
    if (!IsDecimal(processText)) {
        return false;
    }

    const std::wstring suffix = processDash == std::wstring::npos ? std::wstring() : stem.substr(processDash + 1);
    if (!suffix.empty() && !IsDecimal(suffix)) {
        return false;
    }

    try {
        const unsigned long value = std::stoul(processText);
        if (value == 0 || value > std::numeric_limits<DWORD>::max()) {
            return false;
        }
        processId = static_cast<DWORD>(value);
        return true;
    } catch (...) {
        return false;
    }
}

bool IsLiveProcess(DWORD processId)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (process == nullptr) {
        const DWORD error = GetLastError();
        return error == ERROR_ACCESS_DENIED;
    }

    DWORD exitCode = 0;
    const bool running = GetExitCodeProcess(process, &exitCode) != FALSE && exitCode == STILL_ACTIVE;
    CloseHandle(process);
    return running;
}

std::vector<std::wstring> KnownLogDirectories()
{
    std::vector<std::wstring> directories;
    auto add = [&directories](const std::wstring& value) {
        if (value.empty()) {
            return;
        }
        const std::wstring normalized = TrimTrailingSlashes(value);
        for (const auto& existing : directories) {
            if (_wcsicmp(existing.c_str(), normalized.c_str()) == 0) {
                return;
            }
        }
        directories.push_back(normalized);
    };

#if defined(NEARCAST_LOG_TESTING)
    if (g_hasTestOptions && !g_testOptions.directory.empty()) {
        add(g_testOptions.directory);
        return directories;
    }
#endif

    add(ExecutableDirectory());
    const std::wstring localAppData = LocalAppDataDirectory();
    if (!localAppData.empty()) {
        add(localAppData + L"\\nearcast\\logs");
    }
    add(TempDirectory());
    return directories;
}

bool GetFileTimeTicks(const FILETIME& fileTime, ULONGLONG& ticks)
{
    ULARGE_INTEGER value = {};
    value.LowPart = fileTime.dwLowDateTime;
    value.HighPart = fileTime.dwHighDateTime;
    ticks = value.QuadPart;
    return ticks != 0;
}

std::vector<RetentionCandidate> EnumerateRetentionCandidates(const std::wstring& directory)
{
    std::vector<RetentionCandidate> candidates;
    const std::wstring pattern = directory + L"\\nearcast-*.log";
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        return candidates;
    }

    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }
        DWORD processId = 0;
        if (!ParseNearCastLogProcessId(data.cFileName, processId)) {
            continue;
        }

        ULARGE_INTEGER size = {};
        size.LowPart = data.nFileSizeLow;
        size.HighPart = data.nFileSizeHigh;
        RetentionCandidate candidate;
        candidate.path = directory + L"\\" + data.cFileName;
        candidate.lastWriteTime = data.ftLastWriteTime;
        candidate.bytes = size.QuadPart;
        candidate.processId = processId;
        candidate.protectedFile = processId == GetCurrentProcessId() || IsLiveProcess(processId);
        candidates.push_back(std::move(candidate));
    } while (FindNextFileW(find, &data));

    FindClose(find);
    return candidates;
}

void CleanupLogRetention()
{
    const std::vector<std::wstring> directories = KnownLogDirectories();
    if (directories.empty()) {
        return;
    }

    std::vector<RetentionCandidate> candidates;
    for (const auto& directory : directories) {
        std::vector<RetentionCandidate> found = EnumerateRetentionCandidates(directory);
        candidates.insert(candidates.end(), found.begin(), found.end());
    }
    if (candidates.empty()) {
        return;
    }

    std::sort(candidates.begin(), candidates.end(), [](const RetentionCandidate& left, const RetentionCandidate& right) {
        const int timeOrder = CompareFileTime(&left.lastWriteTime, &right.lastWriteTime);
        if (timeOrder != 0) {
            return timeOrder < 0;
        }
        return _wcsicmp(left.path.c_str(), right.path.c_str()) < 0;
    });

    FILETIME nowFileTime = {};
    GetSystemTimeAsFileTime(&nowFileTime);
    ULONGLONG nowTicks = 0;
    GetFileTimeTicks(nowFileTime, nowTicks);
    const ULONGLONG ageTicks = g_retentionDays > std::numeric_limits<ULONGLONG>::max() / kFileTimeTicksPerDay
        ? std::numeric_limits<ULONGLONG>::max()
        : static_cast<ULONGLONG>(g_retentionDays) * kFileTimeTicksPerDay;

    std::uint64_t totalBytes = 0;
    std::size_t totalFiles = candidates.size();
    for (auto& candidate : candidates) {
        totalBytes += candidate.bytes;
        ULONGLONG writeTicks = 0;
        const bool olderThanRetention = GetFileTimeTicks(candidate.lastWriteTime, writeTicks) &&
            nowTicks > writeTicks && nowTicks - writeTicks > ageTicks;
        if (!candidate.protectedFile && olderThanRetention && DeleteFileW(candidate.path.c_str()) != FALSE) {
            totalBytes -= candidate.bytes;
            candidate.bytes = 0;
            --totalFiles;
            continue;
        }
    }

    for (auto& candidate : candidates) {
        if (candidate.protectedFile || candidate.bytes == 0 ||
            (totalFiles <= g_retentionFiles && totalBytes <= g_retentionBytes)) {
            continue;
        }
        if (DeleteFileW(candidate.path.c_str()) != FALSE) {
            totalBytes -= candidate.bytes;
            candidate.bytes = 0;
            --totalFiles;
        }
    }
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

HANDLE OpenLogFileForCurrentProcess(std::wstring& path)
{
    g_logFilePrefix = BuildLogFilePrefix();
    g_logSegmentIndex = 0;
    g_logSegmentBytes = 0;

#if defined(NEARCAST_LOG_TESTING)
    if (g_hasTestOptions && !g_testOptions.directory.empty()) {
        g_logDirectory = TrimTrailingSlashes(g_testOptions.directory);
        path = BuildSegmentPath(g_logSegmentIndex);
        return TryOpenLogFileCandidate(path, path);
    }
#endif

    const std::wstring fileName = BuildSegmentFileName(g_logFilePrefix, g_logSegmentIndex);
    HANDLE file = TryOpenPrimaryLogFile(fileName, path);
    if (file == INVALID_HANDLE_VALUE) {
        file = TryOpenFallbackLogFile(fileName, path);
    }

    if (file != INVALID_HANDLE_VALUE) {
        g_logDirectory = DirectoryName(path);
    } else {
        g_logDirectory.clear();
    }
    return file;
}

bool RotateLogFileIfNeededLocked(std::size_t nextLineBytes)
{
    if (g_logFile == INVALID_HANDLE_VALUE || g_maxSegmentBytes == 0) {
        return false;
    }

    if (g_logSegmentBytes == 0 || g_logSegmentBytes + nextLineBytes <= g_maxSegmentBytes) {
        return true;
    }

    CloseHandle(g_logFile);
    g_logFile = INVALID_HANDLE_VALUE;

    ++g_logSegmentIndex;
    std::wstring nextPath = BuildSegmentPath(g_logSegmentIndex);
    g_logFile = TryOpenLogFileCandidate(nextPath, nextPath);
    if (g_logFile == INVALID_HANDLE_VALUE) {
        g_logFilePath.clear();
        g_logSegmentBytes = 0;
        return false;
    }

    g_logFilePath = nextPath;
    g_logSegmentBytes = 0;

    if (g_retainedSegments > 0 && g_logSegmentIndex >= g_retainedSegments) {
        const std::wstring expiredPath = BuildSegmentPath(g_logSegmentIndex - g_retainedSegments);
        DeleteFileW(expiredPath.c_str());
    }

    return true;
}

const wchar_t* LevelName(Log::LogLevel level)
{
    switch (level) {
    case Log::LogLevel::Error:
        return L"ERROR";
    case Log::LogLevel::Warn:
        return L"WARN";
    case Log::LogLevel::Info:
        return L"INFO";
    case Log::LogLevel::Debug:
        return L"DEBUG";
    case Log::LogLevel::Trace:
        return L"TRACE";
    default:
        return L"INFO";
    }
}

const wchar_t* CategoryName(Log::LogCategory category)
{
    switch (category) {
    case Log::LogCategory::General:
        return L"general";
    case Log::LogCategory::App:
        return L"app";
    case Log::LogCategory::Hid:
        return L"hid";
    case Log::LogCategory::AirPlay:
        return L"airplay";
    case Log::LogCategory::Control:
        return L"control";
    case Log::LogCategory::Media:
        return L"media";
    case Log::LogCategory::Audio:
        return L"audio";
    case Log::LogCategory::Render:
        return L"render";
    case Log::LogCategory::Network:
        return L"network";
    default:
        return L"general";
    }
}

std::wstring BuildDecoratedLine(Log::LogLevel level, Log::LogCategory category, const wchar_t* message)
{
    SYSTEMTIME now = {};
    GetLocalTime(&now);

    wchar_t line[2300] = {};
    StringCchPrintfW(
        line,
        ARRAYSIZE(line),
        L"%04u-%02u-%02u %02u:%02u:%02u.%03u [tid:%lu] [%s] [%s] %s",
        now.wYear,
        now.wMonth,
        now.wDay,
        now.wHour,
        now.wMinute,
        now.wSecond,
        now.wMilliseconds,
        GetCurrentThreadId(),
        LevelName(level),
        CategoryName(category),
        message != nullptr ? message : L"");
    return line;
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

bool IsDebugTraceLevel(Log::LogLevel level)
{
    return level == Log::LogLevel::Debug || level == Log::LogLevel::Trace;
}

void RecordDroppedLineLocked()
{
    ++g_droppedSinceLastSummary;
    g_droppedLineCount.fetch_add(1, std::memory_order_relaxed);
}

bool DropOneQueuedLineLocked(bool preferDebugTrace)
{
    auto it = std::find_if(g_pendingLogLines.begin(), g_pendingLogLines.end(), [preferDebugTrace](const PendingLogLine& line) {
        if (line.mandatory) {
            return false;
        }
        return preferDebugTrace ? IsDebugTraceLevel(line.level) : line.level == Log::LogLevel::Info;
    });

    if (it == g_pendingLogLines.end()) {
        return false;
    }

    g_pendingLogLines.erase(it);
    RecordDroppedLineLocked();
    return true;
}

bool MakeRoomForLineLocked(bool mandatory)
{
    if (g_queueLimit == 0 || g_pendingLogLines.size() < g_queueLimit) {
        return true;
    }

    if (DropOneQueuedLineLocked(true) || DropOneQueuedLineLocked(false)) {
        return true;
    }

    if (mandatory) {
        return true;
    }

    return false;
}

void QueueDroppedSummaryIfPossibleLocked()
{
    if (g_droppedSinceLastSummary == 0 || g_logFile == INVALID_HANDLE_VALUE) {
        return;
    }

    if (!MakeRoomForLineLocked(true)) {
        return;
    }

    wchar_t message[256] = {};
    StringCchPrintfW(
        message,
        ARRAYSIZE(message),
        L"Log queue throttled. droppedSinceLastSummary=%llu totalDropped=%llu",
        static_cast<unsigned long long>(g_droppedSinceLastSummary),
        static_cast<unsigned long long>(g_droppedLineCount.load(std::memory_order_relaxed)));
    const std::wstring line = BuildDecoratedLine(Log::LogLevel::Warn, Log::LogCategory::General, message);
    g_pendingLogLines.push_back({ WideToUtf8Line(line.c_str()), Log::LogLevel::Warn, true });
    g_droppedSinceLastSummary = 0;
}

void QueueLineLocked(const wchar_t* line, Log::LogLevel level, bool mandatory)
{
    if (g_logFile == INVALID_HANDLE_VALUE) {
        return;
    }

    QueueDroppedSummaryIfPossibleLocked();

    if (!MakeRoomForLineLocked(mandatory)) {
        RecordDroppedLineLocked();
        return;
    }

    g_pendingLogLines.push_back({ WideToUtf8Line(line), level, mandatory });
}

void DrainPendingLines(bool forceFlush)
{
    std::vector<PendingLogLine> lines;
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        QueueDroppedSummaryIfPossibleLocked();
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
        if (!RotateLogFileIfNeededLocked(line.text.size())) {
            break;
        }
        DWORD written = 0;
        if (WriteFile(g_logFile, line.text.data(), static_cast<DWORD>(line.text.size()), &written, nullptr)) {
            g_logSegmentBytes += written;
        }
    }

    if (forceFlush && g_logFile != INVALID_HANDLE_VALUE) {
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

void WriteLineLocked(const wchar_t* line, Log::LogLevel level, bool mandatory)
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
    QueueLineLocked(line, level, mandatory);
}

void WriteMessage(Log::LogLevel level, Log::LogCategory category, const wchar_t* message, bool forceFlush, bool mandatory)
{
    const std::wstring line = BuildDecoratedLine(level, category, message);
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        WriteLineLocked(line.c_str(), level, mandatory);
    }

    if (forceFlush) {
        FlushNow();
    }
}

void WriteRaw(Log::LogLevel level, Log::LogCategory category, const wchar_t* format, va_list args, bool forceFlush, bool mandatory, bool bypassFilter)
{
    if (!bypassFilter && !Log::Enabled(level, category)) {
        return;
    }

    wchar_t message[2048] = {};
    StringCchVPrintfW(message, ARRAYSIZE(message), format, args);
    WriteMessage(level, category, message, forceFlush, mandatory);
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

void ResetRuntimeStateForFreshInitializeLocked()
{
    g_pendingLogLines.clear();
    g_droppedSinceLastSummary = 0;
    g_droppedLineCount.store(0, std::memory_order_relaxed);
    g_flushThreadStop = false;
    g_logFilePath.clear();
    g_logDirectory.clear();
    g_logFilePrefix.clear();
    g_logSegmentBytes = 0;
    g_logSegmentIndex = 0;
}

void ApplyTestOptionsLocked()
{
#if defined(NEARCAST_LOG_TESTING)
    if (!g_hasTestOptions) {
        g_queueLimit = kDefaultQueueLimit;
        g_maxSegmentBytes = kDefaultMaxSegmentBytes;
        g_retainedSegments = kDefaultRetainedSegments;
        return;
    }

    g_queueLimit = std::max<std::size_t>(1, g_testOptions.queueLimit);
    g_maxSegmentBytes = std::max<std::uint64_t>(1, g_testOptions.maxSegmentBytes);
    g_retainedSegments = std::max<std::size_t>(1, g_testOptions.retainedSegments);
    g_retentionDays = g_testOptions.retentionDays;
    g_retentionFiles = std::max<std::size_t>(1, g_testOptions.retentionFiles);
    g_retentionBytes = std::max<std::uint64_t>(1, g_testOptions.retentionBytes);
#else
    g_queueLimit = kDefaultQueueLimit;
    g_maxSegmentBytes = kDefaultMaxSegmentBytes;
    g_retainedSegments = kDefaultRetainedSegments;
    g_retentionDays = kDefaultRetentionDays;
    g_retentionFiles = kDefaultRetentionFiles;
    g_retentionBytes = kDefaultRetentionBytes;
#endif
}

} // namespace

namespace Log {

void Initialize(bool enableFileLogging)
{
    bool initializedNow = false;
    bool fileLoggingEnabled = false;
    std::wstring logFilePath;
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        if (!g_logInitialized.load()) {
            ResetRuntimeStateForFreshInitializeLocked();
            ApplyTestOptionsLocked();
            g_fileLoggingEnabled = enableFileLogging;
            g_logInitialized.store(true);
            initializedNow = true;
        } else if (enableFileLogging && !g_fileLoggingEnabled) {
            g_fileLoggingEnabled = true;
            initializedNow = true;
        } else {
            return;
        }

        if (g_fileLoggingEnabled) {
            std::lock_guard<std::mutex> fileLock(g_logFileMutex);
            if (g_logFile == INVALID_HANDLE_VALUE) {
                CleanupLogRetention();
                g_logFile = OpenLogFileForCurrentProcess(g_logFilePath);
            }
        } else {
            std::lock_guard<std::mutex> fileLock(g_logFileMutex);
            g_logFile = INVALID_HANDLE_VALUE;
            g_logFilePath.clear();
        }
        fileLoggingEnabled = g_fileLoggingEnabled;
        logFilePath = g_logFilePath;
    }

    if (!fileLoggingEnabled) {
        WriteMessage(LogLevel::Info, LogCategory::General, L"File logging disabled. Pass --log to enable nearcast log files.", true, false);
    } else if (!logFilePath.empty()) {
        std::wstring message = L"Log file: ";
        message += logFilePath;
        WriteMessage(LogLevel::Info, LogCategory::General, message.c_str(), true, false);
    } else {
        WriteMessage(LogLevel::Warn, LogCategory::General, L"Log file could not be opened; falling back to OutputDebugStringW only.", true, true);
    }

    if (initializedNow) {
        std::lock_guard<std::mutex> lock(g_logMutex);
        StartFlushThreadLocked();
    }
}

void Shutdown()
{
    if (g_logInitialized.load()) {
        Write(LogLevel::Info, LogCategory::General, L"Log shutdown.");
    }

    StopFlushThread();
    FlushNow();

    {
        std::lock_guard<std::mutex> fileLock(g_logFileMutex);
        if (g_logFile != INVALID_HANDLE_VALUE) {
            CloseHandle(g_logFile);
            g_logFile = INVALID_HANDLE_VALUE;
        }
        g_logFilePath.clear();
        g_logDirectory.clear();
        g_logFilePrefix.clear();
        g_logSegmentBytes = 0;
        g_logSegmentIndex = 0;
    }

    std::lock_guard<std::mutex> lock(g_logMutex);
    g_pendingLogLines.clear();
    g_droppedSinceLastSummary = 0;
    g_fileLoggingEnabled = false;
    g_logInitialized.store(false);
}

std::wstring FilePath()
{
    std::lock_guard<std::mutex> lock(g_logFileMutex);
    return g_logFilePath;
}

void SetMinimumLevel(LogLevel level)
{
    g_minimumLevel.store(static_cast<int>(level), std::memory_order_relaxed);
}

LogLevel MinimumLevel()
{
    return static_cast<LogLevel>(g_minimumLevel.load(std::memory_order_relaxed));
}

bool Enabled(LogLevel level, LogCategory)
{
    return static_cast<int>(level) <= g_minimumLevel.load(std::memory_order_relaxed);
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

    wchar_t checkpoint[2100] = {};
    StringCchPrintfW(checkpoint, ARRAYSIZE(checkpoint), L"Checkpoint: %s", message);
    WriteMessage(LogLevel::Info, LogCategory::General, checkpoint, true, true);
}

void Write(LogLevel level, LogCategory category, const wchar_t* format, ...)
{
    if (!g_logInitialized.load()) {
        Initialize();
    }

    const bool mandatory = level == LogLevel::Error || level == LogLevel::Warn;
    va_list args;
    va_start(args, format);
    WriteRaw(level, category, format, args, false, mandatory, false);
    va_end(args);
}

void Write(const wchar_t* format, ...)
{
    if (!g_logInitialized.load()) {
        Initialize();
    }

    va_list args;
    va_start(args, format);
    WriteRaw(LogLevel::Info, LogCategory::General, format, args, false, false, false);
    va_end(args);
}

LONG WINAPI UnhandledExceptionFilter(EXCEPTION_POINTERS* exceptionPointers)
{
    const std::wstring threadCheckpoint = LastThreadCheckpoint();
    if (!threadCheckpoint.empty()) {
        Write(LogLevel::Error, LogCategory::General, L"Last checkpoint on crashing thread: %s", threadCheckpoint.c_str());
    }

    const std::wstring checkpoint = LastCheckpoint();
    if (!checkpoint.empty()) {
        Write(LogLevel::Error, LogCategory::General, L"Last checkpoint in process: %s", checkpoint.c_str());
    }

    if (exceptionPointers != nullptr && exceptionPointers->ExceptionRecord != nullptr) {
        Write(
            LogLevel::Error,
            LogCategory::General,
            L"Unhandled exception: code=0x%08X flags=0x%08X address=0x%p",
            static_cast<unsigned int>(exceptionPointers->ExceptionRecord->ExceptionCode),
            static_cast<unsigned int>(exceptionPointers->ExceptionRecord->ExceptionFlags),
            exceptionPointers->ExceptionRecord->ExceptionAddress);
        HMODULE module = nullptr;
        const auto address = exceptionPointers->ExceptionRecord->ExceptionAddress;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                  GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(address), &module)) {
            wchar_t path[32768] = {};
            if (GetModuleFileNameW(module, path, ARRAYSIZE(path))) {
                Write(LogLevel::Error, LogCategory::General,
                      L"Fault module: %s offset=0x%llX", path,
                      static_cast<unsigned long long>(
                          reinterpret_cast<std::uintptr_t>(address) -
                          reinterpret_cast<std::uintptr_t>(module)));
            }
        }
    } else {
        Write(LogLevel::Error, LogCategory::General, L"Unhandled exception: <no exception record>");
    }

    FlushNow();
    Shutdown();
    return EXCEPTION_EXECUTE_HANDLER;
}

void TerminateHandler()
{
    const std::wstring threadCheckpoint = LastThreadCheckpoint();
    if (!threadCheckpoint.empty()) {
        Write(LogLevel::Error, LogCategory::General, L"Last checkpoint on terminating thread: %s", threadCheckpoint.c_str());
    }

    const std::wstring checkpoint = LastCheckpoint();
    if (!checkpoint.empty()) {
        Write(LogLevel::Error, LogCategory::General, L"Last checkpoint in process: %s", checkpoint.c_str());
    }

    Write(LogLevel::Error, LogCategory::General, L"std::terminate called.");
    FlushNow();
    Shutdown();
    std::abort();
}

#if defined(NEARCAST_LOG_TESTING)
void ConfigureForTesting(const TestOptions& options)
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_hasTestOptions = true;
    g_testOptions = options;
    ApplyTestOptionsLocked();
    g_droppedLineCount.store(0, std::memory_order_relaxed);
    g_droppedSinceLastSummary = 0;
    g_pendingLogLines.clear();
}

void FlushForTesting()
{
    FlushNow();
}

std::uint64_t DroppedLineCountForTesting()
{
    return g_droppedLineCount.load(std::memory_order_relaxed);
}

std::size_t PendingLineCountForTesting()
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    return g_pendingLogLines.size();
}
#endif

} // namespace Log
