#include "Log.h"

#include <windows.h>

#include <algorithm>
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
        {"queue drops low priority", TestQueueDropsLowPriority},
        {"rotation", TestRotation},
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
