#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>
#include <Aclapi.h>
#include <sddl.h>

#include <nlohmann/json.hpp>

#include "axent/adapters/axtp_endpoint_identity.hpp"
#include "identity/InstallationIdentity.h"
#include "identity/InstallationIdentitySecurity.h"

namespace {

class ScopedTestRoot {
public:
    ScopedTestRoot()
    {
        wchar_t tempPath[MAX_PATH] = {};
        assert(GetTempPathW(MAX_PATH, tempPath) > 0);

        wchar_t tempFile[MAX_PATH] = {};
        assert(GetTempFileNameW(tempPath, L"nci", 0, tempFile) != 0);
        root_ = tempFile;
        std::filesystem::remove(root_);
        std::filesystem::create_directories(root_);
    }

    ~ScopedTestRoot()
    {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }

    const std::filesystem::path& root() const { return root_; }

private:
    std::filesystem::path root_;
};

nearcast::identity::InstallationIdentityStore MakeStore(const ScopedTestRoot& root)
{
    return nearcast::identity::InstallationIdentityStore(root.root().wstring());
}

void WriteFile(const std::filesystem::path& path, const char* body)
{
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    assert(stream.good());
    stream << body;
    assert(stream.good());
}

class ScopedSecurityDescriptor {
public:
    explicit ScopedSecurityDescriptor(const wchar_t* sddl)
    {
        assert(ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl, SDDL_REVISION_1, &descriptor_, nullptr) != FALSE);
    }

    ~ScopedSecurityDescriptor()
    {
        if (descriptor_ != nullptr) {
            LocalFree(descriptor_);
        }
    }

    PSECURITY_DESCRIPTOR get() const { return descriptor_; }

private:
    PSECURITY_DESCRIPTOR descriptor_ = nullptr;
};

void TestIdentitySecurityPolicyAllowsNormalUsersToReadAndExecute()
{
    ScopedSecurityDescriptor descriptor(
        L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200A9;;;AU)");

    assert(nearcast::identity::detail::HasTrustedIdentityOwner(descriptor.get()));
    assert(nearcast::identity::detail::HasExpectedIdentityAccess(descriptor.get(), true));
    assert(!nearcast::identity::detail::HasUntrustedWriteAccess(descriptor.get()));
}

void TestIdentitySecurityPolicyRejectsProtectedDaclThatLetsUsersWrite()
{
    ScopedSecurityDescriptor descriptor(
        L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;AU)");

    assert(nearcast::identity::detail::HasTrustedIdentityOwner(descriptor.get()));
    assert(!nearcast::identity::detail::HasExpectedIdentityAccess(descriptor.get(), true));
    assert(nearcast::identity::detail::HasUntrustedWriteAccess(descriptor.get()));
}

void TestIdentitySecurityPolicyRejectsAdminOwnedPreseedWithBuiltinUsersWrite()
{
    ScopedSecurityDescriptor descriptor(
        L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;BU)");

    assert(nearcast::identity::detail::HasTrustedIdentityOwner(descriptor.get()));
    assert(!nearcast::identity::detail::HasExpectedIdentityAccess(descriptor.get(), true));
    assert(nearcast::identity::detail::HasUntrustedWriteAccess(descriptor.get()));
}

void TestParentSecurityIgnoresCreatorOwnerOnlyInheritedFullAccess()
{
    ScopedSecurityDescriptor descriptor(
        L"O:BAD:PAI(A;OICIIO;FA;;;CO)(A;;FA;;;SY)(A;;FA;;;BA)(A;;0x1200A9;;;AU)");

    assert(!nearcast::identity::detail::HasUntrustedWriteAccess(descriptor.get()));
}

void TestParentSecurityAllowsOnlyOrdinaryChildCreation()
{
    ScopedSecurityDescriptor descriptor(
        L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;0x00000006;;;AU)");
    assert(!nearcast::identity::detail::HasUntrustedTakeoverAccess(descriptor.get()));
}

void TestParentSecurityRejectsUntrustedTakeoverRights()
{
    for (const wchar_t* right : {L"0x00000040", L"0x00010000", L"0x00040000", L"0x00080000", L"GA"}) {
        const std::wstring sddl = std::wstring(L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;") + right + L";;;AU)";
        ScopedSecurityDescriptor descriptor(sddl.c_str());
        assert(nearcast::identity::detail::HasUntrustedTakeoverAccess(descriptor.get()));
    }
}

void TestIdentitySecurityPolicyRejectsDuplicateAuthenticatedUsersWriteAce()
{
    ScopedSecurityDescriptor descriptor(
        L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;AU)(A;OICI;0x1200A9;;;AU)");

    assert(!nearcast::identity::detail::HasExpectedIdentityAccess(descriptor.get(), true));
    assert(nearcast::identity::detail::HasUntrustedWriteAccess(descriptor.get()));
}

void TestIdentitySecurityPolicyRejectsInheritOnlyAuthenticatedUsersReadAce()
{
    ScopedSecurityDescriptor descriptor(
        L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICIIO;0x1200A9;;;AU)");

    assert(!nearcast::identity::detail::HasExpectedIdentityAccess(descriptor.get(), true));
    assert(!nearcast::identity::detail::HasUntrustedWriteAccess(descriptor.get()));
}

bool IntegrationEnabled()
{
    const char* value = std::getenv("NEARCAST_IDENTITY_INTEGRATION");
    return value != nullptr && std::string(value) == "1";
}

bool IsElevatedAdministratorForTest()
{
    SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
    PSID administrators = nullptr;
    if (!AllocateAndInitializeSid(
            &authority, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
            0, 0, 0, 0, 0, 0, &administrators)) {
        return false;
    }
    BOOL elevated = FALSE;
    const BOOL checked = CheckTokenMembership(nullptr, administrators, &elevated);
    FreeSid(administrators);
    return checked != FALSE && elevated != FALSE;
}

HANDLE CreateStandardUserImpersonationToken()
{
    SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
    PSID administrators = nullptr;
    assert(AllocateAndInitializeSid(
        &authority, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
        0, 0, 0, 0, 0, 0, &administrators) != FALSE);
    SID_AND_ATTRIBUTES disabledAdministrator{administrators, 0};
    HANDLE processToken = nullptr;
    assert(OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &processToken) != FALSE);
    HANDLE restrictedPrimary = nullptr;
    assert(CreateRestrictedToken(
        processToken, DISABLE_MAX_PRIVILEGE, 1, &disabledAdministrator, 0, nullptr, 0, nullptr,
        &restrictedPrimary) != FALSE);
    CloseHandle(processToken);
    FreeSid(administrators);
    HANDLE impersonation = nullptr;
    assert(DuplicateTokenEx(
        restrictedPrimary, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenImpersonation,
        &impersonation) != FALSE);
    CloseHandle(restrictedPrimary);
    return impersonation;
}

bool RestrictedTokenHasAccess(HANDLE restrictedToken, const std::filesystem::path& path, DWORD desiredAccess)
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const DWORD descriptorResult = GetNamedSecurityInfoW(
        const_cast<wchar_t*>(path.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
        nullptr, nullptr, nullptr, nullptr, &descriptor);
    assert(descriptorResult == ERROR_SUCCESS && descriptor != nullptr);

    GENERIC_MAPPING mapping{FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
    PRIVILEGE_SET privileges{};
    DWORD privilegeBytes = sizeof(privileges);
    DWORD requested = desiredAccess;
    MapGenericMask(&requested, &mapping);
    DWORD granted = 0;
    BOOL access = FALSE;
    assert(AccessCheck(
        descriptor, restrictedToken, requested, &mapping, &privileges, &privilegeBytes, &granted, &access) !=
        FALSE);
    LocalFree(descriptor);
    return access != FALSE;
}

bool CreateTestSymlink(const std::filesystem::path& link, const std::filesystem::path& target, bool directory)
{
    const DWORD flags = (directory ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0) |
        SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
    return CreateSymbolicLinkW(link.c_str(), target.c_str(), flags) != FALSE;
}

void TestMachineProvisionCreatesProtectedIdentityDirectory()
{
    if (!IntegrationEnabled() || !IsElevatedAdministratorForTest()) {
        std::cout << "SKIP TestMachineProvisionCreatesProtectedIdentityDirectory: "
                     "set NEARCAST_IDENTITY_INTEGRATION=1 and run elevated.\n";
        return;
    }

    const std::filesystem::path programData =
        std::filesystem::path(nearcast::identity::InstallationIdentityStore::DefaultMachineIdentityDirectory())
            .parent_path().parent_path().parent_path();
    wchar_t temporaryName[MAX_PATH] = {};
    assert(GetTempFileNameW(programData.c_str(), L"nci", 0, temporaryName) != 0);
    std::filesystem::path disposableRoot(temporaryName);
    std::filesystem::remove(disposableRoot);
    std::filesystem::create_directories(disposableRoot);
    const auto identityDirectory = disposableRoot / L"identity";
    const nearcast::identity::InstallationIdentityStore store(identityDirectory.wstring(), true);

    const auto provisioned = store.Provision();
    assert(provisioned.ready());
    assert(std::filesystem::is_directory(identityDirectory));
    HANDLE standardUser = CreateStandardUserImpersonationToken();
    assert(RestrictedTokenHasAccess(standardUser, identityDirectory, FILE_GENERIC_READ | FILE_GENERIC_EXECUTE));
    assert(!RestrictedTokenHasAccess(standardUser, identityDirectory, FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY));
    assert(RestrictedTokenHasAccess(standardUser, store.IdentityFilePath(), FILE_GENERIC_READ));
    assert(!RestrictedTokenHasAccess(standardUser, store.IdentityFilePath(), FILE_GENERIC_WRITE | DELETE));
    assert(SetThreadToken(nullptr, standardUser) != FALSE);
    assert(store.Load().ready());
    const auto deniedChild = identityDirectory / L"normal-user-denied.tmp";
    assert(CreateFileW(deniedChild.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr) ==
        INVALID_HANDLE_VALUE);
    assert(CreateFileW(store.IdentityFilePath().c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr) == INVALID_HANDLE_VALUE);
    assert(DeleteFileW(store.IdentityFilePath().c_str()) == FALSE);
    assert(RevertToSelf() != FALSE);
    CloseHandle(standardUser);

    const auto targetDirectory = disposableRoot / L"reparse-target";
    std::filesystem::create_directories(targetDirectory);
    const auto directoryReparse = disposableRoot / L"identity-reparse";
    if (CreateTestSymlink(directoryReparse, targetDirectory, true)) {
        const nearcast::identity::InstallationIdentityStore reparseStore(directoryReparse.wstring(), true);
        assert(reparseStore.Provision().state == nearcast::identity::InstallationIdentityState::IoFailure);
    } else {
        std::cout << "SKIP directory-reparse integration case: symbolic-link creation is unavailable.\n";
    }

    std::filesystem::remove(store.IdentityFilePath());
    const auto fileTarget = disposableRoot / L"reparse-target.json";
    WriteFile(fileTarget, "{}\n");
    if (CreateTestSymlink(store.IdentityFilePath(), fileTarget, false)) {
        assert(store.Load().state == nearcast::identity::InstallationIdentityState::Corrupt);
    } else {
        std::cout << "SKIP file-reparse integration case: symbolic-link creation is unavailable.\n";
    }

    std::error_code error;
    std::filesystem::remove_all(disposableRoot, error);
    assert(!error);
}

void TestMissingIdentityIsUnprovisionedWithoutCreatingState()
{
    ScopedTestRoot root;
    const auto store = MakeStore(root);

    const auto loaded = store.Load();

    assert(loaded.state == nearcast::identity::InstallationIdentityState::Unprovisioned);
    assert(!loaded.identity.has_value());
    assert(!std::filesystem::exists(store.IdentityFilePath()));
}

void TestUnprovisionedIdentityAllowsLegacyStartup()
{
    assert(nearcast::identity::AllowsNormalStartup(
        nearcast::identity::InstallationIdentityState::Unprovisioned));
    assert(nearcast::identity::AllowsNormalStartup(
        nearcast::identity::InstallationIdentityState::Ready));
    assert(!nearcast::identity::AllowsNormalStartup(
        nearcast::identity::InstallationIdentityState::Corrupt));
    assert(!nearcast::identity::AllowsNormalStartup(
        nearcast::identity::InstallationIdentityState::IoFailure));
}

void TestProvisionCreatesStableEndpointIdentity()
{
    ScopedTestRoot root;
    const auto store = MakeStore(root);

    const auto provisioned = store.Provision();

    assert(provisioned.state == nearcast::identity::InstallationIdentityState::Ready);
    assert(provisioned.identity.has_value());
    const auto& identity = *provisioned.identity;
    assert(identity.endpointKey ==
        "app:com.mostormlabs.nearcast:" + identity.persistentInstallationId);
    assert(identity.sourceEndpointId == axent::axtp_endpoint_id_from_key(identity.endpointKey));
    assert(std::filesystem::exists(store.IdentityFilePath()));

    const auto json = nlohmann::json::parse(std::ifstream(store.IdentityFilePath()));
    assert(json.at("schemaVersion") == 1);
    assert(json.at("persistentInstallationId") == identity.persistentInstallationId);
}

void TestReloadPreservesPersistentIdentityAndEndpoint()
{
    ScopedTestRoot root;
    const auto store = MakeStore(root);
    const auto first = store.Provision();
    const auto reload = MakeStore(root).Load();

    assert(first.state == nearcast::identity::InstallationIdentityState::Ready);
    assert(reload.state == nearcast::identity::InstallationIdentityState::Ready);
    assert(first.identity->persistentInstallationId == reload.identity->persistentInstallationId);
    assert(first.identity->endpointKey == reload.identity->endpointKey);
    assert(first.identity->sourceEndpointId == reload.identity->sourceEndpointId);
}

void TestConcurrentProvisionersReloadTheSameWinner()
{
    ScopedTestRoot root;
    constexpr size_t kProvisionerCount = 8;
    std::vector<nearcast::identity::InstallationIdentityLoadResult> results(kProvisionerCount);
    std::vector<std::thread> provisioners;
    provisioners.reserve(kProvisionerCount);

    for (size_t index = 0; index < kProvisionerCount; ++index) {
        provisioners.emplace_back([&root, &results, index]() {
            results[index] = MakeStore(root).Provision();
        });
    }
    for (auto& provisioner : provisioners) {
        provisioner.join();
    }

    const auto winner = MakeStore(root).Load();
    assert(winner.state == nearcast::identity::InstallationIdentityState::Ready);
    for (const auto& result : results) {
        assert(result.state == nearcast::identity::InstallationIdentityState::Ready);
        assert(result.identity->persistentInstallationId == winner.identity->persistentInstallationId);
        assert(result.identity->endpointKey == winner.identity->endpointKey);
        assert(result.identity->sourceEndpointId == winner.identity->sourceEndpointId);
    }
}

void TestCorruptAndTruncatedIdentityNeverRotateDuringProvision()
{
    ScopedTestRoot root;
    const auto store = MakeStore(root);
    assert(store.Provision().state == nearcast::identity::InstallationIdentityState::Ready);

    WriteFile(store.IdentityFilePath(), "{\"schemaVersion\":1");
    const auto corrupt = store.Load();
    const auto provision = store.Provision();
    assert(corrupt.state == nearcast::identity::InstallationIdentityState::Corrupt);
    assert(provision.state == nearcast::identity::InstallationIdentityState::Corrupt);
    assert(std::filesystem::file_size(store.IdentityFilePath()) == std::string("{\"schemaVersion\":1").size());

    WriteFile(store.IdentityFilePath(),
        "{\"schemaVersion\":1,\"persistentInstallationId\":\"not-a-uuid\"}");
    assert(store.Load().state == nearcast::identity::InstallationIdentityState::Corrupt);

    WriteFile(store.IdentityFilePath(),
        "{\"schemaVersion\":1,\"persistentInstallationId\":\"00000000-0000-0000-0000-000000000001\","
        "\"endpointKey\":\"app:com.mostormlabs.nearcast:00000000-0000-0000-0000-000000000002\","
        "\"sourceEndpointId\":\"inconsistent\"}");
    assert(store.Load().state == nearcast::identity::InstallationIdentityState::Corrupt);
}

void TestExplicitConfirmedReprovisionRotatesIdentity()
{
    ScopedTestRoot root;
    const auto store = MakeStore(root);
    const auto before = store.Provision();

    assert(store.Reprovision(false).state == nearcast::identity::InstallationIdentityState::ConfirmationRequired);
    assert(store.Load().identity->persistentInstallationId == before.identity->persistentInstallationId);

    const auto after = store.Reprovision(true);
    assert(after.state == nearcast::identity::InstallationIdentityState::Ready);
    assert(after.identity->persistentInstallationId != before.identity->persistentInstallationId);
}

void TestExplicitConfirmedSealRemovesIdentityAndWritesUnprovisionedMarker()
{
    ScopedTestRoot root;
    const auto store = MakeStore(root);
    assert(store.Provision().state == nearcast::identity::InstallationIdentityState::Ready);

    assert(store.SealGoldenImage(false).state == nearcast::identity::InstallationIdentityState::ConfirmationRequired);
    assert(std::filesystem::exists(store.IdentityFilePath()));

    const auto sealed = store.SealGoldenImage(true);
    assert(sealed.state == nearcast::identity::InstallationIdentityState::Unprovisioned);
    assert(!std::filesystem::exists(store.IdentityFilePath()));
    assert(std::filesystem::exists(store.UnprovisionedMarkerPath()));
    assert(store.Load().state == nearcast::identity::InstallationIdentityState::Unprovisioned);
}

} // namespace

int main()
{
    TestIdentitySecurityPolicyAllowsNormalUsersToReadAndExecute();
    TestIdentitySecurityPolicyRejectsProtectedDaclThatLetsUsersWrite();
    TestIdentitySecurityPolicyRejectsAdminOwnedPreseedWithBuiltinUsersWrite();
    TestParentSecurityIgnoresCreatorOwnerOnlyInheritedFullAccess();
    TestParentSecurityAllowsOnlyOrdinaryChildCreation();
    TestParentSecurityRejectsUntrustedTakeoverRights();
    TestIdentitySecurityPolicyRejectsDuplicateAuthenticatedUsersWriteAce();
    TestIdentitySecurityPolicyRejectsInheritOnlyAuthenticatedUsersReadAce();
    TestMachineProvisionCreatesProtectedIdentityDirectory();
    TestMissingIdentityIsUnprovisionedWithoutCreatingState();
    TestUnprovisionedIdentityAllowsLegacyStartup();
    TestProvisionCreatesStableEndpointIdentity();
    TestReloadPreservesPersistentIdentityAndEndpoint();
    TestConcurrentProvisionersReloadTheSameWinner();
    TestCorruptAndTruncatedIdentityNeverRotateDuringProvision();
    TestExplicitConfirmedReprovisionRotatesIdentity();
    TestExplicitConfirmedSealRemovesIdentityAndWritesUnprovisionedMarker();
    return 0;
}
