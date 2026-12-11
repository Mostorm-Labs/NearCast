#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <nlohmann/json.hpp>

namespace nearcast::control {
struct SettingsStoreObservation {
    std::string state = "absent";
    nlohmann::json overrides = nlohmann::json::object();
    std::optional<std::uint64_t> revision;
    std::string identity; // Private store fingerprint, never a wire field.
    bool writable = false;
    bool recoveredFromBackup = false;
    bool backupAvailable = false;
};
enum class SettingsSaveStatus { Stored, Unchanged, ExternalChanged, Busy, Failed };
enum class SettingsRestoreSource { Defaults, Backup };
struct SettingsSaveResult {
    SettingsSaveStatus status = SettingsSaveStatus::Failed;
    SettingsStoreObservation observation;
};
class IPresentationSettingsStore {
public:
    virtual ~IPresentationSettingsStore() = default;
    virtual SettingsStoreObservation Read() = 0;
    virtual SettingsSaveResult Save(const std::string& field, const nlohmann::json& value,
        const std::string& expectedIdentity) = 0;
    virtual SettingsSaveResult SavePatch(const nlohmann::json&, const std::string&) {
        return {SettingsSaveStatus::Failed, Read()};
    }
    virtual SettingsSaveResult Restore(SettingsRestoreSource, const std::string&) {
        return {SettingsSaveStatus::Failed, Read()};
    }
};
// The store holds a cooperative cross-process writer lease for its lifetime.
std::shared_ptr<IPresentationSettingsStore> OpenPresentationSettingsStore(const std::filesystem::path& path);
// The launch probe reads the same preferences without taking a writer lease
// or creating the directory, lock or preferences file.
SettingsStoreObservation ReadPresentationSettingsFile(const std::filesystem::path& path);
std::filesystem::path ReceiverSettingsFilePath();
bool IsPresentationSettingValue(const std::string& field, const nlohmann::json& value);
inline constexpr char kTouchbackMasterPreference[] = "touchbackMasterEnabled";
inline constexpr const char* kTopBarVisibilityFields[]={
    "topBarShowLayout","topBarShowDebug","topBarShowMinimize","topBarShowMaximize","topBarShowCastCode","topBarShowBackground"
};
bool IsTopBarVisibilityField(const std::string& field);
bool IsAirPlayPreferenceValue(const std::string& field, const nlohmann::json& value);
nlohmann::json ResolveAirPlayPreferences(const SettingsStoreObservation& stored,
    const nlohmann::json& startup, bool defaultRandomPassword = false);

inline constexpr std::uint16_t kDefaultReceiverControlPort = 7020;
struct ReceiverControlEndpoint {
    std::uint16_t port = kDefaultReceiverControlPort;
    std::string bindAddress = "127.0.0.1";
    bool ListensOnLan() const { return bindAddress != "127.0.0.1" && bindAddress != "::1"; }
};
bool IsReceiverControlPreferenceValue(const std::string& field, const nlohmann::json& value);
ReceiverControlEndpoint ResolveReceiverControlEndpoint(const SettingsStoreObservation& stored,
    std::optional<std::uint16_t> portOverride = {}, const std::optional<std::string>& bindOverride = {});
} // namespace nearcast::control
