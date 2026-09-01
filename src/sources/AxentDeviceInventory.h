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

enum class DeviceDiagnosticEvent {
    Arrival,
    Offline,
    Selection,
    ReconnectAttempt,
    ReconnectSuccess,
    SessionAcquire,
    SessionRelease,
    LeaseOpenFailure,
    TransportReadError,
    TransportWriteError,
    TransportTimeout,
    DroppedReport,
    StaleLeaseRejected,
};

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
    std::uint64_t arrival_events = 0;
    std::uint64_t offline_events = 0;
    std::uint64_t selection_events = 0;
    std::uint64_t open_failures = 0;
    std::uint64_t read_errors = 0;
    std::uint64_t write_errors = 0;
    std::uint64_t read_timeouts = 0;
    std::uint64_t dropped_reports = 0;
    std::uint64_t stale_lease_rejections = 0;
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
    bool lease_active = false;
    bool reconnect_pending = false;
    bool media_active = false;
    std::uint32_t media_streams = 0;
    std::string session_id;
    std::string owner_identity;
    std::string last_control_request;
    std::string last_control_result;
    // Monotonic NearCast-local sequence assigned when this endpoint becomes
    // online.  A provider path migration while already online does not
    // change the sequence, so hotplug policy can distinguish a real arrival
    // from a routine inventory refresh.
    std::uint64_t online_generation = 0;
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

struct DeviceMediaLeaseRequest {
    axent::SessionAcquireRequest request;
    std::string inventory_key;
    std::uint64_t generation = 0;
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
    bool RecordEvent(std::string_view key,
                     DeviceDiagnosticEvent event,
                     std::string message,
                     std::uint64_t count = 1);
    bool RecordTransportDiagnostics(
        std::string_view key,
        const axent::TransportDiagnostics& current,
        const axent::TransportDiagnostics& previous);

    const std::map<std::string, DeviceContext>& contexts() const noexcept;
    const DeviceContext* Find(std::string_view key) const;
    std::uint64_t generation() const noexcept;
    std::uint64_t online_transition_generation() const noexcept;
    std::optional<std::string> NewestEligibleOnlineKey() const;
    std::optional<std::string> NewestEligibleOnlineKeySince(
        std::uint64_t previousOnlineTransitionGeneration) const;
    std::string selected_key() const;
    std::optional<axent::DeviceSnapshot> selected_snapshot() const;
    std::optional<axent::SessionAcquireRequest> MediaLeaseRequest(
        std::string clientId) const;
    std::optional<DeviceMediaLeaseRequest> CaptureMediaLeaseRequest(
        std::string clientId) const;
    bool IsMediaLeaseRequestCurrent(
        const DeviceMediaLeaseRequest& request) const;
    void ProjectLeaseState(std::string_view key, std::string sessionId,
                           bool active, bool reconnectPending,
                           bool mediaActive, std::uint32_t mediaStreams);
    void ProjectControlDispatch(std::string_view key, std::string request);
    void ProjectControlResult(std::string_view key, std::string request,
                              std::string result);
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
    std::uint64_t generation_ = 0;
    std::uint64_t online_sequence_ = 0;
};

} // namespace nearcast::sources
