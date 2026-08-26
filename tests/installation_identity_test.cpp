#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>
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
    assert(nearcast::identity::detail::HasExpectedIdentityAccess(descriptor.get()));
    assert(!nearcast::identity::detail::HasUntrustedWriteAccess(descriptor.get()));
}

void TestIdentitySecurityPolicyRejectsProtectedDaclThatLetsUsersWrite()
{
    ScopedSecurityDescriptor descriptor(
        L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;AU)");

    assert(nearcast::identity::detail::HasTrustedIdentityOwner(descriptor.get()));
    assert(!nearcast::identity::detail::HasExpectedIdentityAccess(descriptor.get()));
    assert(nearcast::identity::detail::HasUntrustedWriteAccess(descriptor.get()));
}

void TestIdentitySecurityPolicyRejectsAdminOwnedPreseedWithBuiltinUsersWrite()
{
    ScopedSecurityDescriptor descriptor(
        L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;BU)");

    assert(nearcast::identity::detail::HasTrustedIdentityOwner(descriptor.get()));
    assert(!nearcast::identity::detail::HasExpectedIdentityAccess(descriptor.get()));
    assert(nearcast::identity::detail::HasUntrustedWriteAccess(descriptor.get()));
}

void TestParentSecurityIgnoresCreatorOwnerOnlyInheritedFullAccess()
{
    ScopedSecurityDescriptor descriptor(
        L"O:BAD:PAI(A;OICIIO;FA;;;CO)(A;;FA;;;SY)(A;;FA;;;BA)(A;;0x1200A9;;;AU)");

    assert(!nearcast::identity::detail::HasUntrustedWriteAccess(descriptor.get()));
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
    TestMissingIdentityIsUnprovisionedWithoutCreatingState();
    TestProvisionCreatesStableEndpointIdentity();
    TestReloadPreservesPersistentIdentityAndEndpoint();
    TestConcurrentProvisionersReloadTheSameWinner();
    TestCorruptAndTruncatedIdentityNeverRotateDuringProvision();
    TestExplicitConfirmedReprovisionRotatesIdentity();
    TestExplicitConfirmedSealRemovesIdentityAndWritesUnprovisionedMarker();
    return 0;
}
