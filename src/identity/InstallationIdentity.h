#pragma once

#include <optional>
#include <string>

namespace nearcast::identity {

enum class InstallationIdentityState {
    Ready,
    Unprovisioned,
    Corrupt,
    ConfirmationRequired,
    IoFailure,
};

// Missing identity is a supported legacy-startup state. Corrupt or unsafe
// identity state remains terminal until an administrator repairs it.
bool AllowsNormalStartup(InstallationIdentityState state);

struct InstallationIdentity {
    std::string persistentInstallationId;
    std::string endpointKey;
    std::string sourceEndpointId;
};

struct InstallationIdentityLoadResult {
    InstallationIdentityState state = InstallationIdentityState::Unprovisioned;
    std::optional<InstallationIdentity> identity;
    std::string detail;

    bool ready() const { return state == InstallationIdentityState::Ready && identity.has_value(); }
};

// A machine-wide identity store. Normal application startup may only call Load;
// mutation is reserved for an explicit deployment or maintenance operation.
class InstallationIdentityStore {
public:
    // Tests may opt into the same ProgramData-backed security policy with a
    // disposable child directory; production uses the default false value.
    explicit InstallationIdentityStore(
        std::wstring identityDirectory,
        bool enforceMachineSecurityPolicyForTesting = false);

    static std::wstring DefaultMachineIdentityDirectory();

    InstallationIdentityLoadResult Load() const;
    InstallationIdentityLoadResult Provision() const;
    InstallationIdentityLoadResult Reprovision(bool confirmed) const;
    InstallationIdentityLoadResult SealGoldenImage(bool confirmed) const;

    std::wstring IdentityFilePath() const;
    std::wstring UnprovisionedMarkerPath() const;

private:
    std::wstring identityDirectory_;
    bool enforceMachineSecurityPolicyForTesting_ = false;
};

const wchar_t* InstallationIdentityStateName(InstallationIdentityState state);

} // namespace nearcast::identity
