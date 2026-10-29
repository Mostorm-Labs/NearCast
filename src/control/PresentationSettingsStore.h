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
};
enum class SettingsSaveStatus { Stored, Unchanged, ExternalChanged, Busy, Failed };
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
};
// Per-user product storage; caller supplies its own isolated path in tests.
// Lifetime owns a cooperative cross-process single-writer lease.
std::shared_ptr<IPresentationSettingsStore> OpenPresentationSettingsStore(const std::filesystem::path& path);
bool IsPresentationSettingValue(const std::string& field, const nlohmann::json& value);
} // namespace nearcast::control
