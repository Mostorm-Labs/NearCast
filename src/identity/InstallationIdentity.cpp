#include "identity/InstallationIdentity.h"

#include <windows.h>
#include <Aclapi.h>
#include <shlobj.h>
#include <rpc.h>
#include <sddl.h>

#include <filesystem>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "axent/adapters/axtp_endpoint_identity.hpp"
#include "identity/InstallationIdentitySecurity.h"

namespace nearcast::identity {
namespace {

constexpr int kSchemaVersion = 1;
constexpr wchar_t kIdentityFileName[] = L"installation-identity.json";
constexpr wchar_t kUnprovisionedMarkerFileName[] = L"unprovisioned.marker";
constexpr std::string_view kEndpointKeyPrefix = "app:com.mostormlabs.nearcast:";
constexpr size_t kMaximumIdentityFileBytes = 4096;

InstallationIdentityLoadResult Result(InstallationIdentityState state, std::string detail = {})
{
    return InstallationIdentityLoadResult{state, std::nullopt, std::move(detail)};
}

std::wstring JoinPath(const std::wstring& directory, const wchar_t* leaf)
{
    if (directory.empty()) {
        return {};
    }
    std::filesystem::path path(directory);
    path /= leaf;
    return path.wstring();
}

bool IsCanonicalUuid(std::string_view value)
{
    if (value.size() != 36) {
        return false;
    }
    for (size_t index = 0; index < value.size(); ++index) {
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (value[index] != '-') {
                return false;
            }
            continue;
        }
        if (!(value[index] >= '0' && value[index] <= '9') &&
            !(value[index] >= 'a' && value[index] <= 'f')) {
            return false;
        }
    }
    return true;
}

std::optional<std::string> NewUuid()
{
    UUID uuid{};
    const RPC_STATUS status = UuidCreate(&uuid);
    if (status != RPC_S_OK && status != RPC_S_UUID_LOCAL_ONLY) {
        return std::nullopt;
    }

    RPC_CSTR text = nullptr;
    if (UuidToStringA(&uuid, &text) != RPC_S_OK || text == nullptr) {
        return std::nullopt;
    }
    const std::string result(reinterpret_cast<const char*>(text));
    RpcStringFreeA(&text);
    return result;
}

std::optional<InstallationIdentity> BuildIdentity(std::string persistentInstallationId)
{
    if (!IsCanonicalUuid(persistentInstallationId)) {
        return std::nullopt;
    }

    InstallationIdentity identity;
    identity.persistentInstallationId = std::move(persistentInstallationId);
    identity.endpointKey = std::string(kEndpointKeyPrefix) + identity.persistentInstallationId;
    identity.sourceEndpointId = axent::axtp_endpoint_id_from_key(identity.endpointKey);
    if (identity.sourceEndpointId.empty()) {
        return std::nullopt;
    }
    return identity;
}

nlohmann::json Serialize(const InstallationIdentity& identity)
{
    return {
        {"schemaVersion", kSchemaVersion},
        {"persistentInstallationId", identity.persistentInstallationId},
        {"endpointKey", identity.endpointKey},
        {"sourceEndpointId", identity.sourceEndpointId},
    };
}

InstallationIdentityLoadResult ParseIdentityFile(HANDLE file)
{
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 ||
        size.QuadPart > static_cast<LONGLONG>(kMaximumIdentityFileBytes)) {
        return Result(InstallationIdentityState::Corrupt, "identity file size is invalid");
    }

    LARGE_INTEGER beginning{};
    if (!SetFilePointerEx(file, beginning, nullptr, FILE_BEGIN)) {
        return Result(InstallationIdentityState::Corrupt, "identity file cannot be read");
    }

    std::string body(static_cast<size_t>(size.QuadPart), '\0');
    DWORD bytesRead = 0;
    if (!ReadFile(file, body.data(), static_cast<DWORD>(body.size()), &bytesRead, nullptr) ||
        bytesRead != body.size()) {
        return Result(InstallationIdentityState::Corrupt, "identity file cannot be read");
    }

    try {
        const nlohmann::json document = nlohmann::json::parse(body);
        if (!document.is_object() || !document.contains("schemaVersion") ||
            !document.at("schemaVersion").is_number_integer() ||
            document.at("schemaVersion").get<int>() != kSchemaVersion ||
            !document.contains("persistentInstallationId") ||
            !document.at("persistentInstallationId").is_string() ||
            !document.contains("endpointKey") || !document.at("endpointKey").is_string() ||
            !document.contains("sourceEndpointId") || !document.at("sourceEndpointId").is_string()) {
            return Result(InstallationIdentityState::Corrupt, "identity schema is invalid");
        }

        auto identity = BuildIdentity(document.at("persistentInstallationId").get<std::string>());
        if (!identity || document.at("endpointKey").get<std::string>() != identity->endpointKey ||
            document.at("sourceEndpointId").get<std::string>() != identity->sourceEndpointId) {
            return Result(InstallationIdentityState::Corrupt, "identity fields are inconsistent");
        }
        return InstallationIdentityLoadResult{
            InstallationIdentityState::Ready, std::move(identity), {}};
    } catch (const nlohmann::json::exception&) {
        return Result(InstallationIdentityState::Corrupt, "identity JSON is malformed");
    }
}

bool IsMatchingWellKnownSid(PSID sid, WELL_KNOWN_SID_TYPE type)
{
    std::vector<BYTE> buffer(SECURITY_MAX_SID_SIZE);
    DWORD size = static_cast<DWORD>(buffer.size());
    return sid != nullptr && CreateWellKnownSid(type, nullptr, buffer.data(), &size) != FALSE &&
        EqualSid(sid, buffer.data()) != FALSE;
}

bool IsSystemOrAdministrators(PSID sid)
{
    return IsMatchingWellKnownSid(sid, WinLocalSystemSid) ||
        IsMatchingWellKnownSid(sid, WinBuiltinAdministratorsSid);
}

bool IsAuthenticatedUsers(PSID sid)
{
    return IsMatchingWellKnownSid(sid, WinAuthenticatedUserSid);
}

bool IsCreatorOwner(PSID sid)
{
    return IsMatchingWellKnownSid(sid, WinCreatorOwnerSid);
}

bool GetDescriptorDacl(PSECURITY_DESCRIPTOR descriptor, PACL* dacl, SECURITY_DESCRIPTOR_CONTROL* control)
{
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    DWORD revision = 0;
    return descriptor != nullptr &&
        GetSecurityDescriptorDacl(descriptor, &present, dacl, &defaulted) != FALSE &&
        present != FALSE && *dacl != nullptr &&
        GetSecurityDescriptorControl(descriptor, control, &revision) != FALSE;
}

PSID SidFromAccessAllowedAce(const ACCESS_ALLOWED_ACE* ace)
{
    return reinterpret_cast<PSID>(const_cast<DWORD*>(&ace->SidStart));
}

constexpr DWORD kNormalUserReadExecute = FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
constexpr DWORD kUntrustedWriteMask =
    FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY | FILE_DELETE_CHILD | FILE_WRITE_DATA | FILE_APPEND_DATA |
    FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE |
    GENERIC_ALL;

} // namespace

namespace detail {

bool HasTrustedIdentityOwner(PSECURITY_DESCRIPTOR descriptor)
{
    PSID owner = nullptr;
    BOOL defaulted = FALSE;
    return descriptor != nullptr &&
        GetSecurityDescriptorOwner(descriptor, &owner, &defaulted) != FALSE &&
        IsSystemOrAdministrators(owner);
}

bool HasExpectedIdentityAccess(PSECURITY_DESCRIPTOR descriptor, bool directory)
{
    PACL dacl = nullptr;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    if (!HasTrustedIdentityOwner(descriptor) || !GetDescriptorDacl(descriptor, &dacl, &control) ||
        (control & SE_DACL_PROTECTED) == 0) {
        return false;
    }

    bool systemFullAccess = false;
    bool administratorsFullAccess = false;
    bool usersReadExecute = false;
    bool usersReadExecuteInheritable = !directory;
    for (DWORD index = 0; index < dacl->AceCount; ++index) {
        void* rawAce = nullptr;
        if (!GetAce(dacl, index, &rawAce) || rawAce == nullptr) {
            return false;
        }
        const auto* header = static_cast<const ACE_HEADER*>(rawAce);
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE || header->AceSize < sizeof(ACCESS_ALLOWED_ACE)) {
            return false;
        }
        const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(rawAce);
        const PSID sid = SidFromAccessAllowedAce(ace);
        const bool appliesToObject = (header->AceFlags & INHERIT_ONLY_ACE) == 0;
        if (IsMatchingWellKnownSid(sid, WinLocalSystemSid)) {
            if (appliesToObject && ace->Mask == FILE_ALL_ACCESS) {
                systemFullAccess = true;
            } else if (appliesToObject) {
                return false;
            }
        } else if (IsMatchingWellKnownSid(sid, WinBuiltinAdministratorsSid)) {
            if (appliesToObject && ace->Mask == FILE_ALL_ACCESS) {
                administratorsFullAccess = true;
            } else if (appliesToObject) {
                return false;
            }
        } else if (IsAuthenticatedUsers(sid)) {
            if (!appliesToObject || ace->Mask != kNormalUserReadExecute) {
                return false;
            }
            usersReadExecute = true;
            usersReadExecuteInheritable = !directory ||
                ((header->AceFlags & (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE)) ==
                    (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE));
        } else {
            return false;
        }
    }
    return systemFullAccess && administratorsFullAccess && usersReadExecute &&
        usersReadExecuteInheritable;
}

bool HasUntrustedWriteAccess(PSECURITY_DESCRIPTOR descriptor)
{
    PACL dacl = nullptr;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    if (!GetDescriptorDacl(descriptor, &dacl, &control)) {
        return true;
    }
    for (DWORD index = 0; index < dacl->AceCount; ++index) {
        void* rawAce = nullptr;
        if (!GetAce(dacl, index, &rawAce) || rawAce == nullptr) {
            return true;
        }
        const auto* header = static_cast<const ACE_HEADER*>(rawAce);
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE || header->AceSize < sizeof(ACCESS_ALLOWED_ACE)) {
            return true;
        }
        const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(rawAce);
        const PSID sid = SidFromAccessAllowedAce(ace);
        if (!IsSystemOrAdministrators(sid) && (ace->Mask & kUntrustedWriteMask) != 0 &&
            !((header->AceFlags & INHERIT_ONLY_ACE) != 0 && IsCreatorOwner(sid))) {
            return true;
        }
    }
    return false;
}

bool HasUntrustedTakeoverAccess(PSECURITY_DESCRIPTOR descriptor)
{
    PACL dacl = nullptr;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    if (!GetDescriptorDacl(descriptor, &dacl, &control)) {
        return true;
    }
    constexpr DWORD takeover = FILE_DELETE_CHILD | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_ALL;
    for (DWORD index = 0; index < dacl->AceCount; ++index) {
        void* rawAce = nullptr;
        if (!GetAce(dacl, index, &rawAce) || rawAce == nullptr) return true;
        const auto* header = static_cast<const ACE_HEADER*>(rawAce);
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE || header->AceSize < sizeof(ACCESS_ALLOWED_ACE)) return true;
        const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(rawAce);
        const PSID sid = SidFromAccessAllowedAce(ace);
        if (!IsSystemOrAdministrators(sid) && (ace->Mask & takeover) != 0 &&
            !((header->AceFlags & INHERIT_ONLY_ACE) != 0 && IsCreatorOwner(sid))) return true;
    }
    return false;
}

} // namespace detail

namespace {

bool IsMachineIdentityDirectory(const std::wstring& directory)
{
    const std::wstring expected = InstallationIdentityStore::DefaultMachineIdentityDirectory();
    return !expected.empty() && _wcsicmp(expected.c_str(), directory.c_str()) == 0;
}

bool HasSafeAttributes(HANDLE handle, bool directory)
{
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    return GetFileInformationByHandleEx(
            handle, FileAttributeTagInfo, &attributes, sizeof(attributes)) != FALSE &&
        ((attributes.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory &&
        (attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

bool GetHandleSecurityDescriptor(
    HANDLE handle, SECURITY_INFORMATION information, PSECURITY_DESCRIPTOR* descriptor)
{
    return GetSecurityInfo(handle, SE_FILE_OBJECT, information, nullptr, nullptr, nullptr, nullptr,
               descriptor) == ERROR_SUCCESS &&
        *descriptor != nullptr;
}

bool HandleHasTrustedParentSecurity(HANDLE handle)
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const bool trusted = GetHandleSecurityDescriptor(
            handle, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &descriptor) &&
        detail::HasTrustedIdentityOwner(descriptor) && !detail::HasUntrustedTakeoverAccess(descriptor);
    LocalFree(descriptor);
    return trusted;
}

bool HandleHasExpectedIdentitySecurity(HANDLE handle, bool directory)
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const bool trusted = HasSafeAttributes(handle, directory) &&
        GetHandleSecurityDescriptor(
            handle, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &descriptor) &&
        detail::HasExpectedIdentityAccess(descriptor, directory);
    LocalFree(descriptor);
    return trusted;
}

HANDLE OpenDirectoryForInspection(const std::wstring& path)
{
    return CreateFileW(path.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
}

HANDLE OpenFileForInspection(const std::wstring& path, DWORD desiredAccess = 0)
{
    return CreateFileW(path.c_str(), desiredAccess | READ_CONTROL | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
}

PSECURITY_DESCRIPTOR CreateExpectedIdentitySecurityDescriptor(bool directory)
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            directory
                ? L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200A9;;;AU)"
                : L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;0x1200A9;;;AU)",
            SDDL_REVISION_1, &descriptor, nullptr) ||
        descriptor == nullptr) {
        return nullptr;
    }
    return descriptor;
}

bool SetExpectedIdentitySecurity(HANDLE handle, bool directory)
{
    PSECURITY_DESCRIPTOR descriptor = CreateExpectedIdentitySecurityDescriptor(directory);
    if (descriptor == nullptr) {
        return false;
    }
    PSID owner = nullptr;
    PACL dacl = nullptr;
    BOOL ownerDefaulted = FALSE;
    BOOL daclPresent = FALSE;
    BOOL daclDefaulted = FALSE;
    const bool descriptorValid = GetSecurityDescriptorOwner(descriptor, &owner, &ownerDefaulted) != FALSE &&
        GetSecurityDescriptorDacl(descriptor, &daclPresent, &dacl, &daclDefaulted) != FALSE &&
        owner != nullptr && daclPresent != FALSE && dacl != nullptr;
    const DWORD result = descriptorValid
        ? SetSecurityInfo(
            handle, SE_FILE_OBJECT,
            OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION |
                PROTECTED_DACL_SECURITY_INFORMATION,
            owner, nullptr, dacl, nullptr)
        : ERROR_INVALID_SECURITY_DESCR;
    LocalFree(descriptor);
    return result == ERROR_SUCCESS;
}

bool CreateTrustedProductParentDirectory(const std::wstring& path)
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:BA", SDDL_REVISION_1, &descriptor, nullptr) ||
        descriptor == nullptr) {
        return false;
    }
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = descriptor;
    const bool created = CreateDirectoryW(path.c_str(), &attributes) != FALSE;
    const DWORD error = created ? ERROR_SUCCESS : GetLastError();
    LocalFree(descriptor);
    return created || error == ERROR_ALREADY_EXISTS;
}

std::vector<std::filesystem::path> MachineIdentityParentPaths(const std::wstring& directory)
{
    const std::filesystem::path defaultPath(InstallationIdentityStore::DefaultMachineIdentityDirectory());
    const std::filesystem::path programData =
        defaultPath.parent_path().parent_path().parent_path().lexically_normal();
    const std::filesystem::path identityDirectory(directory);
    const std::filesystem::path relative = identityDirectory.lexically_relative(programData);
    const auto firstComponent = relative.begin();
    if (programData.empty() || relative.empty() || relative == L"." ||
        (firstComponent != relative.end() && *firstComponent == L"..")) {
        return {};
    }

    std::vector<std::filesystem::path> parents{programData};
    std::filesystem::path current = programData;
    auto component = relative.begin();
    const auto last = relative.end();
    while (component != last) {
        const auto next = component++;
        if (component == last) {
            break;
        }
        current /= *next;
        parents.push_back(current);
    }
    return parents;
}

bool MachineIdentityParentsAreTrusted(const std::wstring& directory)
{
    const auto parents = MachineIdentityParentPaths(directory);
    if (parents.empty()) {
        return false;
    }
    for (const auto& parent : parents) {
        const std::wstring parentPath = parent.wstring();
        HANDLE handle = OpenDirectoryForInspection(parentPath);
        const bool trusted = handle != INVALID_HANDLE_VALUE && HasSafeAttributes(handle, true) &&
            HandleHasTrustedParentSecurity(handle);
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
        if (!trusted) {
            return false;
        }
    }
    return true;
}

bool EnsureMachineIdentityParents(const std::wstring& directory)
{
    const auto parents = MachineIdentityParentPaths(directory);
    if (parents.empty()) {
        return false;
    }
    for (size_t index = 0; index < parents.size(); ++index) {
        const std::wstring parentPath = parents[index].wstring();
        HANDLE handle = OpenDirectoryForInspection(parentPath);
        if (handle == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            if (index == 0 || (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) ||
                !CreateTrustedProductParentDirectory(parentPath)) {
                return false;
            }
            handle = OpenDirectoryForInspection(parentPath);
        }
        const bool trusted = handle != INVALID_HANDLE_VALUE && HasSafeAttributes(handle, true) &&
            HandleHasTrustedParentSecurity(handle);
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
        if (!trusted) {
            return false;
        }
    }
    return true;
}

bool MachineIdentityDirectoryIsTrusted(const std::wstring& directory)
{
    if (!MachineIdentityParentsAreTrusted(directory)) {
        return false;
    }
    HANDLE handle = OpenDirectoryForInspection(directory);
    const bool trusted = handle != INVALID_HANDLE_VALUE && HandleHasExpectedIdentitySecurity(handle, true);
    if (handle != INVALID_HANDLE_VALUE) {
        CloseHandle(handle);
    }
    return trusted;
}

InstallationIdentityLoadResult EnsureDirectoryExists(const std::wstring& directory, bool machineIdentityPath)
{
    std::error_code error;
    if (!machineIdentityPath) {
        if (!std::filesystem::create_directories(directory, error) &&
            !std::filesystem::is_directory(directory, error)) {
            return Result(InstallationIdentityState::IoFailure, "identity directory cannot be created");
        }
        return Result(InstallationIdentityState::Ready);
    }

    if (!EnsureMachineIdentityParents(directory)) {
        return Result(InstallationIdentityState::IoFailure,
            "identity parent ownership or access control is unsafe");
    }

    PSECURITY_DESCRIPTOR descriptor = CreateExpectedIdentitySecurityDescriptor(true);
    if (descriptor == nullptr) {
        return Result(InstallationIdentityState::IoFailure, "identity security descriptor cannot be created");
    }
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = descriptor;
    bool created = CreateDirectoryW(directory.c_str(), &attributes) != FALSE;
    LocalFree(descriptor);
    if (!created && GetLastError() != ERROR_ALREADY_EXISTS) {
        return Result(InstallationIdentityState::IoFailure, "identity directory cannot be created");
    }
    HANDLE handle = OpenDirectoryForInspection(directory);
    const bool secured = handle != INVALID_HANDLE_VALUE &&
        HandleHasExpectedIdentitySecurity(handle, true);
    if (handle == INVALID_HANDLE_VALUE || !secured) {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
        return Result(InstallationIdentityState::IoFailure,
            "identity directory ownership or access control is unsafe");
    }
    CloseHandle(handle);
    return Result(InstallationIdentityState::Ready);
}

InstallationIdentityLoadResult WriteAtomically(
    const std::wstring& destination,
    const InstallationIdentity& identity,
    bool replaceExisting,
    bool machineIdentityPath)
{
    if (replaceExisting && machineIdentityPath) {
        HANDLE existing = OpenFileForInspection(destination);
        if (existing != INVALID_HANDLE_VALUE) {
            const bool expected = HandleHasExpectedIdentitySecurity(existing, false);
            CloseHandle(existing);
            if (!expected) {
                return Result(InstallationIdentityState::IoFailure,
                    "identity file ownership or access control is unsafe");
            }
        } else {
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
                return Result(InstallationIdentityState::IoFailure, "identity file cannot be inspected");
            }
        }
    }

    const auto temporarySuffix = NewUuid();
    if (!temporarySuffix) {
        return Result(InstallationIdentityState::IoFailure, "identity UUID generation failed");
    }
    const std::wstring temporary = destination + L"." +
        std::wstring(temporarySuffix->begin(), temporarySuffix->end()) + L".tmp";
    const std::string body = Serialize(identity).dump(2) + "\n";
    if (body.size() > static_cast<size_t>(std::numeric_limits<DWORD>::max())) {
        return Result(InstallationIdentityState::IoFailure, "identity document is too large");
    }

    HANDLE file = CreateFileW(
        temporary.c_str(), GENERIC_WRITE | READ_CONTROL | WRITE_DAC | WRITE_OWNER, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return Result(InstallationIdentityState::IoFailure, "identity temporary file cannot be created");
    }

    if (machineIdentityPath &&
        (!HasSafeAttributes(file, false) || !SetExpectedIdentitySecurity(file, false) ||
            !HandleHasExpectedIdentitySecurity(file, false))) {
        CloseHandle(file);
        DeleteFileW(temporary.c_str());
        return Result(InstallationIdentityState::IoFailure,
            "identity temporary file ownership or access control is unsafe");
    }

    DWORD written = 0;
    const bool wrote = WriteFile(
        file, body.data(), static_cast<DWORD>(body.size()), &written, nullptr) != FALSE &&
        written == body.size();
    const bool flushed = wrote && FlushFileBuffers(file) != FALSE;
    CloseHandle(file);
    if (!flushed) {
        DeleteFileW(temporary.c_str());
        return Result(InstallationIdentityState::IoFailure, "identity temporary file cannot be written");
    }

    DWORD moveFlags = MOVEFILE_WRITE_THROUGH;
    if (replaceExisting) {
        moveFlags |= MOVEFILE_REPLACE_EXISTING;
    }
    if (!MoveFileExW(temporary.c_str(), destination.c_str(), moveFlags)) {
        const DWORD error = GetLastError();
        DeleteFileW(temporary.c_str());
        if (!replaceExisting && (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS)) {
            return Result(InstallationIdentityState::Unprovisioned, "identity was created by another provisioner");
        }
        return Result(InstallationIdentityState::IoFailure, "identity atomic publish failed");
    }
    if (machineIdentityPath) {
        HANDLE published = OpenFileForInspection(destination);
        const bool expected = published != INVALID_HANDLE_VALUE &&
            HandleHasExpectedIdentitySecurity(published, false);
        if (published != INVALID_HANDLE_VALUE) {
            CloseHandle(published);
        }
        if (!expected) {
            return Result(InstallationIdentityState::IoFailure,
                "published identity file ownership or access control is unsafe");
        }
    }
    return InstallationIdentityLoadResult{InstallationIdentityState::Ready, identity, {}};
}

bool MachineIdentityChildIsSafeIfPresent(const std::wstring& path)
{
    HANDLE handle = OpenFileForInspection(path);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    }
    const bool expected = HandleHasExpectedIdentitySecurity(handle, false);
    CloseHandle(handle);
    return expected;
}

bool DeleteMachineIdentityChild(const std::wstring& path)
{
    HANDLE handle = OpenFileForInspection(path, DELETE);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    }
    const bool safe = HandleHasExpectedIdentitySecurity(handle, false);
    FILE_DISPOSITION_INFO disposition{};
    disposition.DeleteFile = TRUE;
    const bool deleted = safe &&
        SetFileInformationByHandle(handle, FileDispositionInfo, &disposition, sizeof(disposition)) != FALSE;
    CloseHandle(handle);
    return deleted;
}

InstallationIdentityLoadResult WriteUnprovisionedMarker(
    const std::wstring& path,
    bool machineIdentityPath)
{
    if (machineIdentityPath && !MachineIdentityChildIsSafeIfPresent(path)) {
        return Result(InstallationIdentityState::IoFailure,
            "unprovisioned marker ownership or access control is unsafe");
    }

    const char marker[] = "{\"schemaVersion\":1,\"state\":\"unprovisioned\"}\n";
    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_WRITE | READ_CONTROL | WRITE_DAC | WRITE_OWNER, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return Result(InstallationIdentityState::IoFailure, "unprovisioned marker cannot be written");
    }
    const bool protectedFile = !machineIdentityPath ||
        (HasSafeAttributes(file, false) && SetExpectedIdentitySecurity(file, false) &&
            HandleHasExpectedIdentitySecurity(file, false));
    DWORD written = 0;
    const bool success = protectedFile &&
        WriteFile(file, marker, sizeof(marker) - 1, &written, nullptr) != FALSE &&
        written == sizeof(marker) - 1 && FlushFileBuffers(file) != FALSE;
    CloseHandle(file);
    if (!success) {
        return Result(InstallationIdentityState::IoFailure, "unprovisioned marker cannot be written");
    }
    return Result(InstallationIdentityState::Unprovisioned, "identity removed for golden-image seal");
}

} // namespace

InstallationIdentityStore::InstallationIdentityStore(
    std::wstring identityDirectory,
    bool enforceMachineSecurityPolicyForTesting)
    : identityDirectory_(std::move(identityDirectory)),
      enforceMachineSecurityPolicyForTesting_(enforceMachineSecurityPolicyForTesting)
{
}

std::wstring InstallationIdentityStore::DefaultMachineIdentityDirectory()
{
    PWSTR programData = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramData, KF_FLAG_DEFAULT, nullptr, &programData)) ||
        programData == nullptr) {
        if (programData != nullptr) {
            CoTaskMemFree(programData);
        }
        return {};
    }
    const std::wstring directory = JoinPath(JoinPath(programData, L"Mostorm Labs"), L"NearCast\\identity");
    CoTaskMemFree(programData);
    return directory;
}

std::wstring InstallationIdentityStore::IdentityFilePath() const
{
    return JoinPath(identityDirectory_, kIdentityFileName);
}

std::wstring InstallationIdentityStore::UnprovisionedMarkerPath() const
{
    return JoinPath(identityDirectory_, kUnprovisionedMarkerFileName);
}

InstallationIdentityLoadResult InstallationIdentityStore::Load() const
{
    const std::wstring path = IdentityFilePath();
    if (path.empty()) {
        return Result(InstallationIdentityState::IoFailure, "identity directory is unavailable");
    }

    const bool machineIdentityPath = IsMachineIdentityDirectory(identityDirectory_) ||
        enforceMachineSecurityPolicyForTesting_;
    if (machineIdentityPath) {
        HANDLE directory = OpenDirectoryForInspection(identityDirectory_);
        if (directory == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
                return Result(InstallationIdentityState::Unprovisioned, "identity is not provisioned");
            }
            return Result(InstallationIdentityState::IoFailure, "identity directory cannot be inspected");
        }
        CloseHandle(directory);
    }
    if (machineIdentityPath && !MachineIdentityDirectoryIsTrusted(identityDirectory_)) {
        return Result(InstallationIdentityState::IoFailure,
            "identity directory ownership or access control is unsafe");
    }
    if (machineIdentityPath && !MachineIdentityChildIsSafeIfPresent(UnprovisionedMarkerPath())) {
        return Result(InstallationIdentityState::IoFailure,
            "unprovisioned marker ownership or access control is unsafe");
    }

    HANDLE file = OpenFileForInspection(path, GENERIC_READ);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            return Result(InstallationIdentityState::Unprovisioned, "identity is not provisioned");
        }
        return Result(InstallationIdentityState::Corrupt, "identity file cannot be inspected");
    }
    if ((machineIdentityPath && !HandleHasExpectedIdentitySecurity(file, false)) ||
        (!machineIdentityPath && !HasSafeAttributes(file, false))) {
        CloseHandle(file);
        return Result(InstallationIdentityState::Corrupt, "identity file ownership, type, or access control is unsafe");
    }
    const auto parsed = ParseIdentityFile(file);
    CloseHandle(file);
    return parsed;
}

InstallationIdentityLoadResult InstallationIdentityStore::Provision() const
{
    const auto existing = Load();
    if (existing.state != InstallationIdentityState::Unprovisioned) {
        return existing;
    }

    const bool machineIdentityPath = IsMachineIdentityDirectory(identityDirectory_) ||
        enforceMachineSecurityPolicyForTesting_;
    const auto directoryResult = EnsureDirectoryExists(identityDirectory_, machineIdentityPath);
    if (directoryResult.state != InstallationIdentityState::Ready) {
        return directoryResult;
    }
    if (machineIdentityPath &&
        !MachineIdentityChildIsSafeIfPresent(UnprovisionedMarkerPath())) {
        return Result(InstallationIdentityState::IoFailure,
            "unprovisioned marker ownership or access control is unsafe");
    }

    const auto uuid = NewUuid();
    const auto identity = uuid ? BuildIdentity(*uuid) : std::nullopt;
    if (!identity) {
        return Result(InstallationIdentityState::IoFailure, "identity generation failed");
    }

    const auto published = WriteAtomically(IdentityFilePath(), *identity, false, machineIdentityPath);
    if (published.state == InstallationIdentityState::Unprovisioned) {
        return Load();
    }
    if (published.state == InstallationIdentityState::Ready) {
        const bool removed = machineIdentityPath
            ? DeleteMachineIdentityChild(UnprovisionedMarkerPath())
            : (DeleteFileW(UnprovisionedMarkerPath().c_str()) != FALSE ||
                GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND);
        if (!removed) {
            return Result(InstallationIdentityState::IoFailure, "unprovisioned marker cannot be removed");
        }
    }
    return published;
}

InstallationIdentityLoadResult InstallationIdentityStore::Reprovision(bool confirmed) const
{
    if (!confirmed) {
        return Result(InstallationIdentityState::ConfirmationRequired,
            "reprovision requires explicit confirmation");
    }
    const bool machineIdentityPath = IsMachineIdentityDirectory(identityDirectory_) ||
        enforceMachineSecurityPolicyForTesting_;
    const auto directoryResult = EnsureDirectoryExists(identityDirectory_, machineIdentityPath);
    if (directoryResult.state != InstallationIdentityState::Ready) {
        return directoryResult;
    }
    if (machineIdentityPath &&
        !MachineIdentityChildIsSafeIfPresent(UnprovisionedMarkerPath())) {
        return Result(InstallationIdentityState::IoFailure,
            "unprovisioned marker ownership or access control is unsafe");
    }

    const auto uuid = NewUuid();
    const auto identity = uuid ? BuildIdentity(*uuid) : std::nullopt;
    if (!identity) {
        return Result(InstallationIdentityState::IoFailure, "identity generation failed");
    }
    const auto published = WriteAtomically(IdentityFilePath(), *identity, true, machineIdentityPath);
    if (published.state == InstallationIdentityState::Ready) {
        const bool removed = machineIdentityPath
            ? DeleteMachineIdentityChild(UnprovisionedMarkerPath())
            : (DeleteFileW(UnprovisionedMarkerPath().c_str()) != FALSE ||
                GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND);
        if (!removed) {
            return Result(InstallationIdentityState::IoFailure, "unprovisioned marker cannot be removed");
        }
    }
    return published;
}

InstallationIdentityLoadResult InstallationIdentityStore::SealGoldenImage(bool confirmed) const
{
    if (!confirmed) {
        return Result(InstallationIdentityState::ConfirmationRequired,
            "golden-image seal requires explicit confirmation");
    }
    const bool machineIdentityPath = IsMachineIdentityDirectory(identityDirectory_) ||
        enforceMachineSecurityPolicyForTesting_;
    const auto directoryResult = EnsureDirectoryExists(identityDirectory_, machineIdentityPath);
    if (directoryResult.state != InstallationIdentityState::Ready) {
        return directoryResult;
    }
    if (machineIdentityPath &&
        !MachineIdentityChildIsSafeIfPresent(UnprovisionedMarkerPath())) {
        return Result(InstallationIdentityState::IoFailure,
            "unprovisioned marker ownership or access control is unsafe");
    }

    const bool deleted = machineIdentityPath
        ? DeleteMachineIdentityChild(IdentityFilePath())
        : (DeleteFileW(IdentityFilePath().c_str()) != FALSE ||
            GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND);
    if (!deleted) {
        return Result(InstallationIdentityState::IoFailure, "identity cannot be removed for golden-image seal");
    }
    return WriteUnprovisionedMarker(UnprovisionedMarkerPath(), machineIdentityPath);
}

bool AllowsNormalStartup(InstallationIdentityState state)
{
    return state == InstallationIdentityState::Ready ||
        state == InstallationIdentityState::Unprovisioned;
}

const wchar_t* InstallationIdentityStateName(InstallationIdentityState state)
{
    switch (state) {
    case InstallationIdentityState::Ready:
        return L"ready";
    case InstallationIdentityState::Unprovisioned:
        return L"unprovisioned";
    case InstallationIdentityState::Corrupt:
        return L"corrupt";
    case InstallationIdentityState::ConfirmationRequired:
        return L"confirmation-required";
    case InstallationIdentityState::IoFailure:
    default:
        return L"io-failure";
    }
}

} // namespace nearcast::identity
