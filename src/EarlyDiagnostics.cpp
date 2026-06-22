#include "EarlyDiagnostics.h"

#include <dbghelp.h>
#include <strsafe.h>

#include <cstdarg>
#include <string>

namespace {

wchar_t g_lastCheckpoint[512] = L"process startup";
bool g_fileLoggingEnabled = false;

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

std::wstring ExecutableDirectory()
{
    return DirectoryNameFromPath(ModuleFileName());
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
        L"nearcast-early-%04u%02u%02u-%02u%02u%02u-%lu.log",
        now.wYear,
        now.wMonth,
        now.wDay,
        now.wHour,
        now.wMinute,
        now.wSecond,
        GetCurrentProcessId());

    const std::wstring moduleDirectory = ExecutableDirectory();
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

    if (CreateDirectoryW(path.c_str(), nullptr)) {
        return true;
    }

    const DWORD error = GetLastError();
    return error == ERROR_ALREADY_EXISTS && DirectoryExists(path);
}

std::wstring EarlyDumpPath()
{
    SYSTEMTIME now = {};
    GetLocalTime(&now);

    wchar_t fileName[128] = {};
    StringCchPrintfW(
        fileName,
        ARRAYSIZE(fileName),
        L"nearcast-early-%04u%02u%02u-%02u%02u%02u-%lu.dmp",
        now.wYear,
        now.wMonth,
        now.wDay,
        now.wHour,
        now.wMinute,
        now.wSecond,
        GetCurrentProcessId());

    const std::wstring moduleDirectory = ExecutableDirectory();
    if (!moduleDirectory.empty()) {
        const std::wstring dumpDirectory = moduleDirectory + L"\\dumps";
        if (EnsureDirectory(dumpDirectory)) {
            return dumpDirectory + L"\\" + fileName;
        }
    }

    return fileName;
}

} // namespace

namespace EarlyDiagnostics {

void SetFileLoggingEnabled(bool enabled)
{
    g_fileLoggingEnabled = enabled;
}

void Write(const wchar_t* message)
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

    if (!g_fileLoggingEnabled) {
        return;
    }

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

void WriteFormat(const wchar_t* format, ...)
{
    wchar_t message[1536] = {};

    va_list args;
    va_start(args, format);
    StringCchVPrintfW(message, ARRAYSIZE(message), format, args);
    va_end(args);

    Write(message);
}

void Checkpoint(const wchar_t* message)
{
    StringCchCopyW(g_lastCheckpoint, ARRAYSIZE(g_lastCheckpoint), message != nullptr ? message : L"<null>");
    Write(message);
}

const wchar_t* LastCheckpoint()
{
    return g_lastCheckpoint;
}

std::wstring WriteMiniDump(EXCEPTION_POINTERS* exceptionPointers)
{
    const std::wstring dumpPath = EarlyDumpPath();
    HANDLE dumpFile = CreateFileW(
        dumpPath.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (dumpFile == INVALID_HANDLE_VALUE) {
        WriteFormat(L"Early minidump file could not be created: path='%s' error=%lu", dumpPath.c_str(), GetLastError());
        return {};
    }

    HMODULE dbghelp = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (dbghelp == nullptr) {
        dbghelp = LoadLibraryW(L"dbghelp.dll");
    }

    if (dbghelp == nullptr) {
        WriteFormat(L"Early minidump skipped because dbghelp.dll could not be loaded. error=%lu", GetLastError());
        CloseHandle(dumpFile);
        DeleteFileW(dumpPath.c_str());
        return {};
    }

    using MiniDumpWriteDumpFn = BOOL(WINAPI*)(
        HANDLE,
        DWORD,
        HANDLE,
        MINIDUMP_TYPE,
        PMINIDUMP_EXCEPTION_INFORMATION,
        PMINIDUMP_USER_STREAM_INFORMATION,
        PMINIDUMP_CALLBACK_INFORMATION);

    auto miniDumpWriteDump = reinterpret_cast<MiniDumpWriteDumpFn>(GetProcAddress(dbghelp, "MiniDumpWriteDump"));
    if (miniDumpWriteDump == nullptr) {
        WriteFormat(L"Early minidump skipped because MiniDumpWriteDump was not found. error=%lu", GetLastError());
        FreeLibrary(dbghelp);
        CloseHandle(dumpFile);
        DeleteFileW(dumpPath.c_str());
        return {};
    }

    MINIDUMP_EXCEPTION_INFORMATION exceptionInfo = {};
    exceptionInfo.ThreadId = GetCurrentThreadId();
    exceptionInfo.ExceptionPointers = exceptionPointers;
    exceptionInfo.ClientPointers = FALSE;

    const MINIDUMP_TYPE dumpType = static_cast<MINIDUMP_TYPE>(
        MiniDumpWithFullMemory |
        MiniDumpWithHandleData |
        MiniDumpWithThreadInfo |
        MiniDumpWithUnloadedModules);

    const BOOL written = miniDumpWriteDump(
        GetCurrentProcess(),
        GetCurrentProcessId(),
        dumpFile,
        dumpType,
        exceptionPointers != nullptr ? &exceptionInfo : nullptr,
        nullptr,
        nullptr);
    const DWORD error = written ? ERROR_SUCCESS : GetLastError();

    FreeLibrary(dbghelp);
    CloseHandle(dumpFile);

    if (!written) {
        WriteFormat(L"Early minidump write failed: path='%s' error=%lu", dumpPath.c_str(), error);
        DeleteFileW(dumpPath.c_str());
        return {};
    }

    return dumpPath;
}

LONG WINAPI UnhandledExceptionFilter(EXCEPTION_POINTERS* exceptionPointers)
{
    if (exceptionPointers != nullptr && exceptionPointers->ExceptionRecord != nullptr) {
        const EXCEPTION_RECORD* record = exceptionPointers->ExceptionRecord;
        WriteFormat(
            L"Early unhandled exception: code=0x%08X flags=0x%08X address=0x%p lastCheckpoint='%s'",
            static_cast<unsigned int>(record->ExceptionCode),
            static_cast<unsigned int>(record->ExceptionFlags),
            record->ExceptionAddress,
            LastCheckpoint());
    } else {
        WriteFormat(L"Early unhandled exception: <no exception record> lastCheckpoint='%s'", LastCheckpoint());
    }

    if (g_fileLoggingEnabled) {
        const std::wstring dumpPath = WriteMiniDump(exceptionPointers);
        if (!dumpPath.empty()) {
            WriteFormat(L"Early minidump created: %s", dumpPath.c_str());
        }
    }

    return EXCEPTION_EXECUTE_HANDLER;
}

} // namespace EarlyDiagnostics
