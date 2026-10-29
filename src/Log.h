#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace Log {

enum class LogLevel {
    Error = 0,
    Warn = 1,
    Info = 2,
    Debug = 3,
    Trace = 4,
};

enum class LogCategory {
    General,
    App,
    Hid,
    AirPlay,
    Control,
    Media,
    Audio,
    Render,
    Network,
};

void Initialize(bool enableFileLogging = false);
void Shutdown();
std::wstring FilePath();
void SetMinimumLevel(LogLevel level);
LogLevel MinimumLevel();
bool Enabled(LogLevel level, LogCategory category = LogCategory::General);
void Checkpoint(const wchar_t* format, ...);
void Write(LogLevel level, LogCategory category, const wchar_t* format, ...);
void Write(const wchar_t* format, ...);
LONG WINAPI UnhandledExceptionFilter(EXCEPTION_POINTERS* exceptionPointers);
void TerminateHandler();

#if defined(NEARCAST_LOG_TESTING)
struct TestOptions {
    std::wstring directory;
    std::wstring filePrefix;
    std::size_t queueLimit = 8192;
    std::uint64_t maxSegmentBytes = 10ull * 1024ull * 1024ull;
    std::size_t retainedSegments = 5;
    std::uint64_t retentionDays = 7;
    std::size_t retentionFiles = 100;
    std::uint64_t retentionBytes = 100ull * 1024ull * 1024ull;
};

void ConfigureForTesting(const TestOptions& options);
void FlushForTesting();
std::uint64_t DroppedLineCountForTesting();
std::size_t PendingLineCountForTesting();
#endif

} // namespace Log
