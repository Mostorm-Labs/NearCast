#include "Log.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct ScopedLog {
    ~ScopedLog()
    {
        Log::Shutdown();
        Log::SetMinimumLevel(Log::LogLevel::Info);
    }
};

std::wstring TestDirectory()
{
    std::wstring path(MAX_PATH, L'\0');
    const DWORD length = GetTempPathW(static_cast<DWORD>(path.size()), path.data());
    if (length == 0 || length >= path.size()) {
        return L".";
    }
    path.resize(length);
    if (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) {
        path.pop_back();
    }
    path += L"\\nearcast-log-test-";
    path += std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(path.c_str(), nullptr);
    return path;
}

std::string ReadFileUtf8(const std::wstring& path)
{
    std::ifstream file(path, std::ios::binary);
    std::ostringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

bool Contains(const std::string& text, const std::string& needle)
{
    return text.find(needle) != std::string::npos;
}

void DeleteMatchingFiles(const std::wstring& directory, const std::wstring& prefix)
{
    WIN32_FIND_DATAW data = {};
    const std::wstring pattern = directory + L"\\" + prefix + L"-*.log";
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        DeleteFileW((directory + L"\\" + data.cFileName).c_str());
    } while (FindNextFileW(find, &data));
    FindClose(find);
}

std::vector<std::wstring> MatchingFiles(const std::wstring& directory, const std::wstring& prefix)
{
    std::vector<std::wstring> files;
    WIN32_FIND_DATAW data = {};
    const std::wstring pattern = directory + L"\\" + prefix + L"-*.log";
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        return files;
    }
    do {
        files.push_back(directory + L"\\" + data.cFileName);
    } while (FindNextFileW(find, &data));
    FindClose(find);
    std::sort(files.begin(), files.end());
    return files;
}

void Configure(const std::wstring& directory, const std::wstring& prefix, std::size_t queueLimit, std::uint64_t maxSegmentBytes)
{
    Log::TestOptions options;
    options.directory = directory;
    options.filePrefix = prefix;
    options.queueLimit = queueLimit;
    options.maxSegmentBytes = maxSegmentBytes;
    options.retainedSegments = 5;
    Log::ConfigureForTesting(options);
}

void ConfigureRetention(const std::wstring& directory, std::uint64_t days, std::size_t files, std::uint64_t bytes)
{
    Log::TestOptions options;
    options.directory = directory;
    options.filePrefix = L"retention-current";
    options.queueLimit = 64;
    options.maxSegmentBytes = 1024 * 1024;
    options.retainedSegments = 5;
    options.retentionDays = days;
    options.retentionFiles = files;
    options.retentionBytes = bytes;
    Log::ConfigureForTesting(options);
}

std::wstring RetentionFile(const std::wstring& directory, int index, DWORD processId = 999999)
{
    wchar_t name[160] = {};
    swprintf_s(name, L"nearcast-20200101-000000-%lu-%03d.log", static_cast<unsigned long>(processId), index);
    return directory + L"\\" + name;
}

std::wstring EarlyRetentionFile(const std::wstring& directory, DWORD processId)
{
    wchar_t name[160] = {};
    swprintf_s(name, L"nearcast-early-20200101-000000-%lu.log", static_cast<unsigned long>(processId));
    return directory + L"\\" + name;
}

bool WriteSizedFile(const std::wstring& path, std::size_t bytes)
{
    std::ofstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    std::string data(bytes, 'x');
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
    return file.good();
}

bool FileExists(const std::wstring& path)
{
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool SetLastWriteTimeOffset(const std::wstring& path, int daysAgo)
{
    HANDLE file = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    FILETIME now = {};
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER value = {};
    value.LowPart = now.dwLowDateTime;
    value.HighPart = now.dwHighDateTime;
    constexpr ULONGLONG kDay = 24ull * 60ull * 60ull * 10000000ull;
    value.QuadPart -= static_cast<ULONGLONG>(daysAgo) * kDay;
    FILETIME adjusted = {};
    adjusted.dwLowDateTime = value.LowPart;
    adjusted.dwHighDateTime = value.HighPart;
    const BOOL ok = SetFileTime(file, nullptr, nullptr, &adjusted);
    CloseHandle(file);
    return ok != FALSE;
}

bool TestLevelFilteringAndCompatibility()
{
    const std::wstring directory = TestDirectory();
    const std::wstring prefix = L"filter";
    DeleteMatchingFiles(directory, prefix);
    Configure(directory, prefix, 16, 1024 * 1024);

    ScopedLog scoped;
    Log::SetMinimumLevel(Log::LogLevel::Info);
    Log::Initialize(true);
    Log::Write(Log::LogLevel::Debug, Log::LogCategory::Hid, L"hidden debug line");
    Log::Write(Log::LogLevel::Info, Log::LogCategory::Hid, L"visible hid line");
    Log::Write(L"legacy info line");
    Log::FlushForTesting();

    const std::string text = ReadFileUtf8(Log::FilePath());
    return !Contains(text, "hidden debug line") &&
        Contains(text, "[INFO] [hid] visible hid line") &&
        Contains(text, "[INFO] [general] legacy info line");
}

bool TestCheckpointFlush()
{
    const std::wstring directory = TestDirectory();
    const std::wstring prefix = L"checkpoint";
    DeleteMatchingFiles(directory, prefix);
    Configure(directory, prefix, 16, 1024 * 1024);

    ScopedLog scoped;
    Log::Initialize(true);
    Log::Checkpoint(L"checkpoint-test");

    const std::string text = ReadFileUtf8(Log::FilePath());
    return Contains(text, "Checkpoint: checkpoint-test");
}

bool TestExceptionModuleAndShutdown()
{
    const std::wstring directory = TestDirectory();
    const std::wstring prefix = L"exception";
    DeleteMatchingFiles(directory, prefix);
    Configure(directory, prefix, 16, 1024 * 1024);

    ScopedLog scoped;
    Log::Initialize(true);
    const auto path = Log::FilePath();
    EXCEPTION_RECORD record = {};
    record.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
    record.ExceptionAddress = reinterpret_cast<void*>(&TestExceptionModuleAndShutdown);
    EXCEPTION_POINTERS pointers = {&record, nullptr};
    const auto result = Log::UnhandledExceptionFilter(&pointers);
    const auto text = ReadFileUtf8(path);
    std::ostringstream offset;
    offset << std::uppercase << std::hex
           << reinterpret_cast<std::uintptr_t>(record.ExceptionAddress) -
                  reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    return result == EXCEPTION_EXECUTE_HANDLER &&
        Contains(text, "Unhandled exception: code=0xC0000005") &&
        Contains(text, "Fault module:") &&
        Contains(text, "LogTest.exe offset=0x" + offset.str()) &&
        Contains(text, "Log shutdown.");
}

bool TestQueueDropsLowPriority()
{
    const std::wstring directory = TestDirectory();
    const std::wstring prefix = L"drops";
    DeleteMatchingFiles(directory, prefix);
    Configure(directory, prefix, 3, 1024 * 1024);

    ScopedLog scoped;
    Log::SetMinimumLevel(Log::LogLevel::Debug);
    Log::Initialize(true);
    Log::Write(Log::LogLevel::Debug, Log::LogCategory::Hid, L"debug drop candidate 1");
    Log::Write(Log::LogLevel::Debug, Log::LogCategory::Hid, L"debug drop candidate 2");
    Log::Write(Log::LogLevel::Info, Log::LogCategory::Hid, L"info drop candidate");
    Log::Write(Log::LogLevel::Warn, Log::LogCategory::Hid, L"mandatory warn line");
    Log::FlushForTesting();

    const std::string text = ReadFileUtf8(Log::FilePath());
    return Log::DroppedLineCountForTesting() > 0 &&
        Contains(text, "[WARN] [hid] mandatory warn line") &&
        Contains(text, "Log queue throttled.");
}

bool TestRotation()
{
    const std::wstring directory = TestDirectory();
    const std::wstring prefix = L"rotate";
    DeleteMatchingFiles(directory, prefix);
    Configure(directory, prefix, 64, 180);

    ScopedLog scoped;
    Log::Initialize(true);
    for (int i = 0; i < 12; ++i) {
        Log::Write(Log::LogLevel::Info, Log::LogCategory::Render, L"rotation line index=%d payload=abcdefghijklmnopqrstuvwxyz", i);
    }
    Log::FlushForTesting();

    const auto files = MatchingFiles(directory, prefix);
    return files.size() >= 2 && files.size() <= 5 && Contains(ReadFileUtf8(files.back()), "[INFO] [render]");
}

bool TestRetentionLimitsAndActiveProtection()
{
    const std::wstring directory = TestDirectory();
    ConfigureRetention(directory, 1, 3, 300);

    const std::wstring oldFile = RetentionFile(directory, 0);
    const std::wstring recent1 = RetentionFile(directory, 1);
    const std::wstring recent2 = RetentionFile(directory, 2);
    const std::wstring recent3 = RetentionFile(directory, 3);
    const std::wstring recent4 = RetentionFile(directory, 4);
    const std::wstring active = RetentionFile(directory, 5, GetCurrentProcessId());
    const std::wstring oldEarly = EarlyRetentionFile(directory, 999998);
    const std::wstring activeEarly = EarlyRetentionFile(directory, GetCurrentProcessId());
    if (!WriteSizedFile(oldFile, 100) || !WriteSizedFile(recent1, 100) || !WriteSizedFile(recent2, 100) ||
        !WriteSizedFile(recent3, 100) || !WriteSizedFile(recent4, 100) || !WriteSizedFile(active, 100) ||
        !WriteSizedFile(oldEarly, 100) || !WriteSizedFile(activeEarly, 100) ||
        !WriteSizedFile(directory + L"\\sentinel.txt", 100) ||
        !SetLastWriteTimeOffset(oldFile, 2) || !SetLastWriteTimeOffset(oldEarly, 2)) {
        return false;
    }

    ScopedLog scoped;
    Log::Initialize(true);
    Log::FlushForTesting();

    const auto files = MatchingFiles(directory, L"nearcast");
    bool hasRecent1 = false;
    bool hasRecent2 = false;
    bool hasRecent3 = false;
    bool hasRecent4 = false;
    for (const auto& file : files) {
        hasRecent1 = hasRecent1 || file == recent1;
        hasRecent2 = hasRecent2 || file == recent2;
        hasRecent3 = hasRecent3 || file == recent3;
        hasRecent4 = hasRecent4 || file == recent4;
    }
    const bool ok = !FileExists(oldFile) &&
        !FileExists(oldEarly) &&
        FileExists(active) &&
        FileExists(activeEarly) &&
        FileExists(directory + L"\\sentinel.txt") &&
        files.size() <= 5 &&
        (hasRecent2 || hasRecent3 || hasRecent4) &&
        !(hasRecent1 && hasRecent2 && hasRecent3 && hasRecent4);
    return ok;
}

bool TestRetentionDeletionFailureDoesNotBlockStartup()
{
    const std::wstring directory = TestDirectory();
    ConfigureRetention(directory, 0, 1, 1);
    const std::wstring protectedFile = RetentionFile(directory, 0);
    if (!WriteSizedFile(protectedFile, 100) || SetFileAttributesW(protectedFile.c_str(), FILE_ATTRIBUTE_READONLY) == FALSE) {
        return false;
    }

    ScopedLog scoped;
    Log::Initialize(true);
    Log::FlushForTesting();
    SetFileAttributesW(protectedFile.c_str(), FILE_ATTRIBUTE_NORMAL);
    return !Log::FilePath().empty() && FileExists(Log::FilePath()) && FileExists(protectedFile);
}

} // namespace

int main()
{
    struct TestCase {
        const char* name;
        bool (*run)();
    };

    const TestCase tests[] = {
        {"level filtering and legacy API", TestLevelFilteringAndCompatibility},
        {"checkpoint flush", TestCheckpointFlush},
        {"exception module and shutdown", TestExceptionModuleAndShutdown},
        {"queue drops low priority", TestQueueDropsLowPriority},
        {"rotation", TestRotation},
        {"retention limits and active protection", TestRetentionLimitsAndActiveProtection},
        {"retention deletion failure does not block startup", TestRetentionDeletionFailureDoesNotBlockStartup},
    };

    for (const auto& test : tests) {
        if (!test.run()) {
            std::cerr << "FAILED: " << test.name << "\n";
            return 1;
        }
        std::cout << "PASSED: " << test.name << "\n";
    }

    return 0;
}
