#include "runtime/WindowsRuntimePrerequisites.h"

#include <windows.h>
#include <shellapi.h>

#include <array>
#include <cwchar>
#include <iterator>

namespace nearcast::runtime {
namespace {

constexpr wchar_t kVcRuntimeRegistryKey[] =
    L"SOFTWARE\\Microsoft\\VisualStudio\\14.0\\VC\\Runtimes\\x64";

bool QueryDword(HKEY key, const wchar_t* name, std::uint32_t& value)
{
    DWORD type = 0;
    DWORD result = 0;
    DWORD size = sizeof(result);
    if (RegQueryValueExW(
            key,
            name,
            nullptr,
            &type,
            reinterpret_cast<BYTE*>(&result),
            &size) != ERROR_SUCCESS ||
        type != REG_DWORD || size != sizeof(result)) {
        return false;
    }
    value = result;
    return true;
}

VcRuntimeCheck ReadInstalledVersion()
{
    VcRuntimeCheck check;
    HKEY key = nullptr;
    const LSTATUS openStatus = RegOpenKeyExW(
        HKEY_LOCAL_MACHINE,
        kVcRuntimeRegistryKey,
        0,
        KEY_QUERY_VALUE | KEY_WOW64_64KEY,
        &key);
    if (openStatus != ERROR_SUCCESS) {
        check.failureReason = openStatus == ERROR_FILE_NOT_FOUND
            ? L"vc-runtime-not-installed"
            : L"vc-runtime-registry-query-failed";
        return check;
    }

    check.registryReadable = true;
    std::uint32_t installed = 0;
    const bool valuesReadable =
        QueryDword(key, L"Installed", installed) &&
        QueryDword(key, L"Major", check.installedVersion.major) &&
        QueryDword(key, L"Minor", check.installedVersion.minor) &&
        QueryDword(key, L"Bld", check.installedVersion.build) &&
        QueryDword(key, L"Rbld", check.installedVersion.revision);
    RegCloseKey(key);

    if (!valuesReadable) {
        check.failureReason = L"vc-runtime-version-unreadable";
        return check;
    }

    check.installedVersion.installed = installed == 1;
    check.versionSufficient = IsVcRuntimeVersionSufficient(check.installedVersion);
    if (!check.versionSufficient) {
        check.failureReason = check.installedVersion.installed
            ? L"vc-runtime-version-too-old"
            : L"vc-runtime-not-installed";
    }
    return check;
}

bool FileExists(const std::wstring& path)
{
    if (path.empty()) {
        return false;
    }
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool RunInstaller(const std::wstring& path, DWORD& exitCode)
{
    exitCode = ERROR_GEN_FAILURE;
    SHELLEXECUTEINFOW execute = {};
    execute.cbSize = sizeof(execute);
    execute.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    execute.lpVerb = L"runas";
    execute.lpFile = path.c_str();
    execute.lpParameters = L"/install /quiet /norestart";
    execute.nShow = SW_HIDE;
    if (!ShellExecuteExW(&execute) || execute.hProcess == nullptr) {
        exitCode = GetLastError();
        return false;
    }

    const DWORD waitStatus = WaitForSingleObject(execute.hProcess, 5 * 60 * 1000);
    if (waitStatus != WAIT_OBJECT_0) {
        exitCode = waitStatus == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
        CloseHandle(execute.hProcess);
        return false;
    }

    const BOOL readExitCode = GetExitCodeProcess(execute.hProcess, &exitCode);
    CloseHandle(execute.hProcess);
    return readExitCode != FALSE;
}

bool InstallerExitCodeSucceeded(const DWORD exitCode)
{
    return exitCode == ERROR_SUCCESS ||
        exitCode == ERROR_SUCCESS_REBOOT_REQUIRED ||
        exitCode == ERROR_SUCCESS_REBOOT_INITIATED;
}

} // namespace

bool IsVcRuntimeVersionSufficient(const VcRuntimeVersion& version) noexcept
{
    if (!version.installed) {
        return false;
    }
    const std::array<std::uint32_t, 4> installed = {
        version.major, version.minor, version.build, version.revision};
    const std::array<std::uint32_t, 4> required = {
        kMinimumVcRuntimeMajor,
        kMinimumVcRuntimeMinor,
        kMinimumVcRuntimeBuild,
        kMinimumVcRuntimeRevision};
    return installed >= required;
}

VcRuntimeCheck CheckVcRuntimePrerequisite()
{
    return ReadInstalledVersion();
}

VcRuntimeCheck EnsureVcRuntimePrerequisite(const std::wstring& installerPath)
{
    VcRuntimeCheck check = ReadInstalledVersion();
    check.installerPath = installerPath;
    if (check.versionSufficient) {
        return check;
    }
    if (!FileExists(installerPath)) {
        check.failureReason = L"vc-runtime-installer-missing";
        return check;
    }

    check.installAttempted = true;
    DWORD exitCode = ERROR_GEN_FAILURE;
    if (!RunInstaller(installerPath, exitCode)) {
        check.installerExitCode = exitCode;
        if (exitCode == ERROR_CANCELLED) {
            check.failureReason = L"vc-runtime-install-cancelled";
        } else if (exitCode == ERROR_TIMEOUT) {
            check.failureReason = L"vc-runtime-install-timeout";
        } else {
            check.failureReason = L"vc-runtime-installer-launch-failed";
        }
        return check;
    }

    check.installerExitCode = exitCode;
    check.installSucceeded = InstallerExitCodeSucceeded(exitCode);
    check.rebootRequired = exitCode == ERROR_SUCCESS_REBOOT_REQUIRED ||
        exitCode == ERROR_SUCCESS_REBOOT_INITIATED;
    if (!check.installSucceeded) {
        check.failureReason = L"vc-runtime-installer-failed";
        return check;
    }

    VcRuntimeCheck refreshed = ReadInstalledVersion();
    refreshed.installerPath = installerPath;
    refreshed.installAttempted = true;
    refreshed.installSucceeded = true;
    refreshed.rebootRequired = check.rebootRequired;
    refreshed.installerExitCode = exitCode;
    if (!refreshed.versionSufficient && refreshed.failureReason.empty()) {
        refreshed.failureReason = L"vc-runtime-version-still-insufficient";
    }
    return refreshed;
}

std::wstring FormatVcRuntimeVersion(const VcRuntimeVersion& version)
{
    wchar_t text[64] = {};
    std::swprintf(
        text,
        std::size(text),
        L"%u.%u.%u.%u",
        version.major,
        version.minor,
        version.build,
        version.revision);
    return text;
}

} // namespace nearcast::runtime
