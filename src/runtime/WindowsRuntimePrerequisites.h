#pragma once

#include <cstdint>
#include <string>

namespace nearcast::runtime {

inline constexpr std::uint32_t kMinimumVcRuntimeMajor = 14;
inline constexpr std::uint32_t kMinimumVcRuntimeMinor = 44;
inline constexpr std::uint32_t kMinimumVcRuntimeBuild = 35211;
inline constexpr std::uint32_t kMinimumVcRuntimeRevision = 0;

struct VcRuntimeVersion {
    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    std::uint32_t build = 0;
    std::uint32_t revision = 0;
    bool installed = false;
};

struct VcRuntimeCheck {
    VcRuntimeVersion installedVersion;
    bool registryReadable = false;
    bool versionSufficient = false;
    bool installAttempted = false;
    bool installSucceeded = false;
    bool rebootRequired = false;
    std::uint32_t installerExitCode = 0;
    std::wstring installerPath;
    std::wstring failureReason;
};

bool IsVcRuntimeVersionSufficient(const VcRuntimeVersion& version) noexcept;
VcRuntimeCheck CheckVcRuntimePrerequisite();
VcRuntimeCheck EnsureVcRuntimePrerequisite(const std::wstring& installerPath);
std::wstring FormatVcRuntimeVersion(const VcRuntimeVersion& version);

} // namespace nearcast::runtime
