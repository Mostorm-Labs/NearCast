#pragma once

#include <windows.h>

#include <string>

namespace EarlyDiagnostics {

void SetFileLoggingEnabled(bool enabled);
void Checkpoint(const wchar_t* message);
void Write(const wchar_t* message);
void WriteFormat(const wchar_t* format, ...);
const wchar_t* LastCheckpoint();
std::wstring WriteMiniDump(EXCEPTION_POINTERS* exceptionPointers);
LONG WINAPI UnhandledExceptionFilter(EXCEPTION_POINTERS* exceptionPointers);

} // namespace EarlyDiagnostics
