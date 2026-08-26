#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "axent/host/axent_host.hpp"

namespace nearcast::sources {

struct DeviceContextDiagnostics {
    std::uint64_t refresh_count = 0;
    std::uint64_t online_transitions = 0;
    std::uint64_t offline_transitions = 0;
    std::uint64_t reconnect_attempts = 0;
    std::uint64_t reconnect_successes = 0;
    std::uint64_t session_acquires = 0;
    std::uint64_t session_releases = 0;
    std::uint64_t media_starts = 0;
    std::uint64_t media_stops = 0;
    std::uint64_t control_requests = 0;
    std::uint64_t diagnostic_events = 0;
    std::uint64_t transport_errors = 0;
    std::string last_error;
    std::vector<std::string> history;
};

struct DeviceContext {
    std::string key;
    axent::DeviceSnapshot snapshot;
    bool online = false;
    bool stable_identity = false;
    bool eligible = false;
    bool ambiguous = false;
    bool selected = false;
    std::string selection_reason = "not-selected";
    DeviceContextDiagnostics diagnostics;
};

struct DeviceSelectionResult {
    bool selected = false;
    bool persisted = false;
    std::string key;
    std::string reason;
};

struct DeviceInventoryStatus {
    std::string selected_key;
    std::string selection_reason;
    std::string persistence_diagnostic;
};

class AxentDeviceInventory {
public:
    explicit AxentDeviceInventory(
        std::filesystem::path selectionFilePath = DefaultSelectionFilePath(),
        std::string eligibleAdapter = "axtp");

    static std::filesystem::path DefaultSelectionFilePath();
    static std::string KeyFor(const axent::DeviceSnapshot& snapshot);

    void SetSelectionFilePath(std::filesystem::path selectionFilePath);
    void SetEligibleAdapter(std::string eligibleAdapter);
    void Reconcile(const std::vector<axent::DeviceSnapshot>& snapshots);

    DeviceSelectionResult Select(std::string_view key);
    bool RecordDiagnostic(std::string_view key,
                          std::string message,
                          bool transportError = false);

    const std::map<std::string, DeviceContext>& contexts() const noexcept;
    const DeviceContext* Find(std::string_view key) const;
    std::string selected_key() const;
    std::optional<axent::DeviceSnapshot> selected_snapshot() const;
    std::optional<axent::SessionAcquireRequest> MediaLeaseRequest(
        std::string clientId) const;
    DeviceInventoryStatus status() const;

private:
    void LoadSavedSelection();
    bool SaveStableSelection(std::string_view endpointId);
    std::optional<std::string> FirstEligibleOnlineKey(
        const std::vector<std::string>& inventoryOrder) const;
    void ApplySelection(std::string key, std::string reason);

    std::filesystem::path selection_file_path_;
    std::string eligible_adapter_;
    std::map<std::string, DeviceContext> contexts_;
    std::optional<std::string> saved_endpoint_;
    std::string selected_key_;
    std::string selection_reason_;
    std::string persistence_diagnostic_;
    bool reconciled_ = false;
};

} // namespace nearcast::sources
