#include "sources/AxentDeviceInventory.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <set>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#ifdef _WIN32
#include <windows.h>
#include <ShlObj.h>
#endif

namespace nearcast::sources {
namespace {

constexpr std::size_t kDiagnosticHistoryLimit = 64;

bool IsLegacyKey(std::string_view key)
{
    return key.rfind("legacy:", 0) == 0;
}

struct SnapshotGroup {
    std::string key;
    bool stable = false;
    bool identity_collision = false;
    std::vector<const axent::DeviceSnapshot*> claims;
};

const axent::DeviceSnapshot* PreferredSnapshot(
    const SnapshotGroup& group,
    std::string_view eligibleAdapter)
{
    const auto eligibleOnline = std::find_if(
        group.claims.begin(), group.claims.end(), [&](const auto* snapshot) {
            return snapshot->adapter == eligibleAdapter && snapshot->connection.online;
        });
    if (eligibleOnline != group.claims.end()) {
        return *eligibleOnline;
    }
    const auto eligible = std::find_if(
        group.claims.begin(), group.claims.end(), [&](const auto* snapshot) {
            return snapshot->adapter == eligibleAdapter;
        });
    return eligible != group.claims.end() ? *eligible : group.claims.front();
}

bool HasDistinctOnlineClaims(const SnapshotGroup& group)
{
    std::set<std::pair<std::string, std::string>> physicalClaims;
    for (const auto* snapshot : group.claims) {
        if (snapshot->connection.online) {
            physicalClaims.emplace(snapshot->adapter, snapshot->id);
        }
    }
    return physicalClaims.size() > 1;
}

bool HasDistinctAdapters(const SnapshotGroup& group)
{
    std::set<std::string> adapters;
    for (const auto* snapshot : group.claims) {
        adapters.insert(snapshot->adapter);
    }
    return adapters.size() > 1;
}

} // namespace

AxentDeviceInventory::AxentDeviceInventory(std::filesystem::path selectionFilePath,
                                           std::string eligibleAdapter)
    : selection_file_path_(std::move(selectionFilePath)),
      eligible_adapter_(std::move(eligibleAdapter))
{
    LoadSavedSelection();
}

std::filesystem::path AxentDeviceInventory::DefaultSelectionFilePath()
{
#ifdef _WIN32
    PWSTR localAppData = nullptr;
    const HRESULT result = SHGetKnownFolderPath(
        FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &localAppData);
    if (FAILED(result) || localAppData == nullptr) {
        if (localAppData != nullptr) {
            CoTaskMemFree(localAppData);
        }
        return {};
    }
    std::filesystem::path path(localAppData);
    CoTaskMemFree(localAppData);
    return path / L"NearCast" / L"selected-device-endpoint.json";
#else
    return {};
#endif
}

std::string AxentDeviceInventory::KeyFor(const axent::DeviceSnapshot& snapshot)
{
    if (!snapshot.endpoint_id.empty()) {
        return snapshot.endpoint_id;
    }
    return "legacy:" + snapshot.adapter + ":" + snapshot.id;
}

void AxentDeviceInventory::SetSelectionFilePath(
    std::filesystem::path selectionFilePath)
{
    if (selection_file_path_ == selectionFilePath) {
        return;
    }
    selection_file_path_ = std::move(selectionFilePath);
    if (!reconciled_ && selected_key_.empty()) {
        LoadSavedSelection();
    }
}

void AxentDeviceInventory::SetEligibleAdapter(std::string eligibleAdapter)
{
    if (!eligibleAdapter.empty()) {
        eligible_adapter_ = std::move(eligibleAdapter);
    }
}

void AxentDeviceInventory::Reconcile(
    const std::vector<axent::DeviceSnapshot>& snapshots)
{
    ++generation_;
    std::vector<SnapshotGroup> groups;
    std::map<std::string, std::size_t> groupIndexes;
    for (const auto& snapshot : snapshots) {
        const std::string key = KeyFor(snapshot);
        const bool stable = !snapshot.endpoint_id.empty();
        const auto [position, inserted] = groupIndexes.emplace(key, groups.size());
        if (inserted) {
            groups.push_back({key, stable, false, {&snapshot}});
        } else {
            auto& group = groups[position->second];
            group.identity_collision = group.identity_collision || group.stable != stable;
            group.claims.push_back(&snapshot);
        }
    }

    std::set<std::string> observedKeys;
    std::vector<std::string> inventoryOrder;
    inventoryOrder.reserve(groups.size());
    for (const auto& group : groups) {
        observedKeys.insert(group.key);
        inventoryOrder.push_back(group.key);
        const auto* snapshot = PreferredSnapshot(group, eligible_adapter_);
        auto [position, inserted] = contexts_.try_emplace(group.key);
        auto& context = position->second;
        const bool wasOnline = !inserted && context.online;

        context.key = group.key;
        context.snapshot = *snapshot;
        context.stable_identity = group.stable;
        context.eligible = std::any_of(
            group.claims.begin(), group.claims.end(), [&](const auto* claim) {
                return claim->adapter == eligible_adapter_;
            });
        context.online = std::any_of(
            group.claims.begin(), group.claims.end(), [&](const auto* claim) {
                return claim->connection.online;
            });
        context.ambiguous = group.identity_collision ||
            (group.stable &&
                (HasDistinctAdapters(group) || HasDistinctOnlineClaims(group)));
        context.snapshot.connection.online = context.online;
        ++context.diagnostics.refresh_count;
        if (!wasOnline && context.online) {
            context.online_generation = ++online_sequence_;
            ++context.diagnostics.online_transitions;
            RecordEvent(context.key, DeviceDiagnosticEvent::Arrival,
                        inserted ? "inventory-arrival" : "inventory-online");
        } else if (wasOnline && !context.online) {
            ++context.diagnostics.offline_transitions;
            RecordEvent(context.key, DeviceDiagnosticEvent::Offline,
                        "inventory-offline");
        }
    }

    for (auto& [key, context] : contexts_) {
        if (observedKeys.find(key) != observedKeys.end()) {
            continue;
        }
        const bool wasOnline = context.online;
        context.online = false;
        context.ambiguous = false;
        context.snapshot.connection.online = false;
        context.snapshot.connection.last_change_reason = "inventory-missing";
        ++context.diagnostics.refresh_count;
        if (wasOnline) {
            ++context.diagnostics.offline_transitions;
            RecordEvent(context.key, DeviceDiagnosticEvent::Offline,
                        "inventory-missing");
        }
    }

    if (!reconciled_) {
        std::optional<std::string> initialSelection;
        if (saved_endpoint_.has_value()) {
            const auto* saved = Find(*saved_endpoint_);
            if (saved != nullptr && saved->stable_identity && saved->eligible &&
                saved->online && !saved->ambiguous) {
                initialSelection = *saved_endpoint_;
            } else if (persistence_diagnostic_.empty()) {
                persistence_diagnostic_ = "saved-selection-unavailable";
            }
        }
        if (initialSelection.has_value()) {
            ApplySelection(*initialSelection, "saved-stable-endpoint");
        } else if (const auto first = FirstEligibleOnlineKey(inventoryOrder);
                   first.has_value()) {
            ApplySelection(*first, "first-eligible");
        }
        reconciled_ = true;
    } else if (!selected_key_.empty()) {
        const auto* selected = Find(selected_key_);
        if (selected != nullptr && (selected->stable_identity ||
                                    IsLegacyKey(selected->key))) {
            if (!selected->online || !selected->eligible || selected->ambiguous) {
                selection_reason_ = selected->stable_identity
                    ? "preserved-stable-offline" : "preserved-legacy-offline";
            } else if (selection_reason_ == "preserved-stable-offline" ||
                       selection_reason_ == "preserved-legacy-offline") {
                selection_reason_ = "preserved-selection";
            }
        } else if (selected == nullptr || !selected->online ||
                   !selected->eligible || selected->ambiguous) {
            selected_key_.clear();
            selection_reason_.clear();
            if (const auto first = FirstEligibleOnlineKey(inventoryOrder);
                first.has_value()) {
                ApplySelection(*first, "first-eligible");
            }
        }
    } else if (const auto first = FirstEligibleOnlineKey(inventoryOrder);
               first.has_value()) {
        ApplySelection(*first, "first-eligible");
    }

    for (auto& [key, context] : contexts_) {
        context.selected = key == selected_key_;
        context.selection_reason = context.selected ? selection_reason_ : "not-selected";
    }
}

DeviceSelectionResult AxentDeviceInventory::Select(std::string_view key)
{
    const auto position = contexts_.find(std::string(key));
    if (position == contexts_.end()) {
        return {false, false, std::string(key), "unknown-key"};
    }
    const auto& context = position->second;
    if (!context.eligible) {
        return {false, false, context.key, "ineligible"};
    }
    if (!context.online) {
        return {false, false, context.key, "offline"};
    }
    if (context.ambiguous) {
        return {false, false, context.key, "ambiguous"};
    }

    ++generation_;
    ApplySelection(context.key, "explicit");
    const bool persisted = context.stable_identity && SaveStableSelection(context.key);
    return {true, persisted, context.key,
            context.stable_identity ? "explicit" : "explicit-legacy-not-persisted"};
}

bool AxentDeviceInventory::RecordDiagnostic(std::string_view key,
                                            std::string message,
                                            bool transportError)
{
    const auto position = contexts_.find(std::string(key));
    if (position == contexts_.end()) {
        return false;
    }
    auto& diagnostics = position->second.diagnostics;
    ++diagnostics.diagnostic_events;
    if (transportError) {
        ++diagnostics.transport_errors;
        diagnostics.last_error = message;
    }
    diagnostics.history.push_back(std::move(message));
    if (diagnostics.history.size() > kDiagnosticHistoryLimit) {
        diagnostics.history.erase(diagnostics.history.begin());
    }
    return true;
}

bool AxentDeviceInventory::RecordEvent(std::string_view key,
                                       DeviceDiagnosticEvent event,
                                       std::string message,
                                       std::uint64_t count)
{
    const auto position = contexts_.find(std::string(key));
    if (position == contexts_.end()) {
        return false;
    }
    auto& diagnostics = position->second.diagnostics;
    diagnostics.diagnostic_events += count;
    switch (event) {
    case DeviceDiagnosticEvent::Arrival:
        diagnostics.arrival_events += count;
        break;
    case DeviceDiagnosticEvent::Offline:
        diagnostics.offline_events += count;
        break;
    case DeviceDiagnosticEvent::Selection:
        diagnostics.selection_events += count;
        break;
    case DeviceDiagnosticEvent::ReconnectAttempt:
        diagnostics.reconnect_attempts += count;
        break;
    case DeviceDiagnosticEvent::ReconnectSuccess:
        diagnostics.reconnect_successes += count;
        break;
    case DeviceDiagnosticEvent::SessionAcquire:
        diagnostics.session_acquires += count;
        break;
    case DeviceDiagnosticEvent::SessionRelease:
        diagnostics.session_releases += count;
        break;
    case DeviceDiagnosticEvent::LeaseOpenFailure:
        diagnostics.open_failures += count;
        diagnostics.last_error = message;
        break;
    case DeviceDiagnosticEvent::TransportReadError:
        diagnostics.read_errors += count;
        diagnostics.transport_errors += count;
        diagnostics.last_error = message;
        break;
    case DeviceDiagnosticEvent::TransportWriteError:
        diagnostics.write_errors += count;
        diagnostics.transport_errors += count;
        diagnostics.last_error = message;
        break;
    case DeviceDiagnosticEvent::TransportTimeout:
        diagnostics.read_timeouts += count;
        diagnostics.transport_errors += count;
        diagnostics.last_error = message;
        break;
    case DeviceDiagnosticEvent::DroppedReport:
        diagnostics.dropped_reports += count;
        break;
    case DeviceDiagnosticEvent::StaleLeaseRejected:
        diagnostics.stale_lease_rejections += count;
        diagnostics.last_error = message;
        break;
    }
    diagnostics.history.push_back(std::move(message));
    if (diagnostics.history.size() > kDiagnosticHistoryLimit) {
        diagnostics.history.erase(diagnostics.history.begin());
    }
    return true;
}

bool AxentDeviceInventory::RecordTransportDiagnostics(
    std::string_view key,
    const axent::TransportDiagnostics& current,
    const axent::TransportDiagnostics& previous)
{
    if (Find(key) == nullptr) {
        return false;
    }
    const auto delta = [](std::uint64_t value, std::uint64_t baseline) {
        return value >= baseline ? value - baseline : value;
    };
    const std::string error = current.last_error.empty()
        ? "transport-diagnostics"
        : current.last_error;
    const auto readErrors = delta(current.read_errors, previous.read_errors);
    const auto writeErrors = delta(current.write_errors, previous.write_errors);
    const auto droppedReports =
        delta(current.dropped_reports, previous.dropped_reports);
    const auto timeouts =
        delta(current.heartbeat_timeouts, previous.heartbeat_timeouts);
    if (readErrors != 0) {
        RecordEvent(key, DeviceDiagnosticEvent::TransportReadError,
                    error, readErrors);
    }
    if (writeErrors != 0) {
        RecordEvent(key, DeviceDiagnosticEvent::TransportWriteError,
                    error, writeErrors);
    }
    if (droppedReports != 0) {
        RecordEvent(key, DeviceDiagnosticEvent::DroppedReport,
                    "transport-dropped-report", droppedReports);
    }
    if (timeouts != 0) {
        RecordEvent(key, DeviceDiagnosticEvent::TransportTimeout,
                    error, timeouts);
    }
    return true;
}

const std::map<std::string, DeviceContext>&
AxentDeviceInventory::contexts() const noexcept
{
    return contexts_;
}

const DeviceContext* AxentDeviceInventory::Find(std::string_view key) const
{
    const auto position = contexts_.find(std::string(key));
    return position == contexts_.end() ? nullptr : &position->second;
}

std::uint64_t AxentDeviceInventory::generation() const noexcept
{
    return generation_;
}

std::uint64_t AxentDeviceInventory::online_transition_generation() const noexcept
{
    return online_sequence_;
}

std::optional<std::string> AxentDeviceInventory::NewestEligibleOnlineKey() const
{
    return NewestEligibleOnlineKeySince(0);
}

std::optional<std::string> AxentDeviceInventory::NewestEligibleOnlineKeySince(
    std::uint64_t previousOnlineTransitionGeneration) const
{
    const DeviceContext* newest = nullptr;
    for (const auto& [key, context] : contexts_) {
        (void)key;
        if (!context.online || !context.eligible || context.ambiguous ||
            context.online_generation <= previousOnlineTransitionGeneration) {
            continue;
        }
        if (newest == nullptr ||
            context.online_generation > newest->online_generation ||
            (context.online_generation == newest->online_generation &&
             context.key > newest->key)) {
            newest = &context;
        }
    }
    if (newest == nullptr) {
        return std::nullopt;
    }
    return newest->key;
}

std::string AxentDeviceInventory::selected_key() const
{
    return selected_key_;
}

std::optional<axent::DeviceSnapshot>
AxentDeviceInventory::selected_snapshot() const
{
    const auto* selected = Find(selected_key_);
    if (selected == nullptr || !selected->online || !selected->eligible ||
        selected->ambiguous) {
        return std::nullopt;
    }
    return selected->snapshot;
}

std::optional<axent::SessionAcquireRequest>
AxentDeviceInventory::MediaLeaseRequest(std::string clientId) const
{
    const auto captured = CaptureMediaLeaseRequest(std::move(clientId));
    if (!captured.has_value()) {
        return std::nullopt;
    }
    return captured->request;
}

std::optional<DeviceMediaLeaseRequest>
AxentDeviceInventory::CaptureMediaLeaseRequest(std::string clientId) const
{
    const auto snapshot = selected_snapshot();
    if (!snapshot.has_value()) {
        return std::nullopt;
    }
    DeviceMediaLeaseRequest captured;
    captured.request.client_id = std::move(clientId);
    captured.request.device_id = snapshot->id;
    captured.request.media = true;
    captured.inventory_key = selected_key_;
    captured.generation = generation_;
    return captured;
}

bool AxentDeviceInventory::IsMediaLeaseRequestCurrent(
    const DeviceMediaLeaseRequest& captured) const
{
    if (captured.generation != generation_ ||
        captured.inventory_key != selected_key_) {
        return false;
    }
    const auto* context = Find(captured.inventory_key);
    return context != nullptr && context->online && context->eligible &&
        !context->ambiguous &&
        context->snapshot.id == captured.request.device_id;
}

DeviceInventoryStatus AxentDeviceInventory::status() const
{
    return {selected_key_, selection_reason_, persistence_diagnostic_};
}

void AxentDeviceInventory::LoadSavedSelection()
{
    saved_endpoint_.reset();
    persistence_diagnostic_.clear();
    if (selection_file_path_.empty()) {
        persistence_diagnostic_ = "selection-store-unavailable";
        return;
    }

    std::error_code error;
    if (!std::filesystem::exists(selection_file_path_, error)) {
        if (error) {
            persistence_diagnostic_ = "selection-store-unavailable";
        }
        return;
    }

    try {
        std::ifstream stream(selection_file_path_, std::ios::binary);
        if (!stream.good()) {
            persistence_diagnostic_ = "selection-store-unavailable";
            return;
        }
        const auto body = nlohmann::json::parse(stream);
        if (!body.is_object() || !body.contains("schemaVersion") ||
            !body["schemaVersion"].is_number_integer() ||
            body["schemaVersion"].get<int>() != 1 ||
            !body.contains("endpointId") || !body["endpointId"].is_string()) {
            persistence_diagnostic_ = "saved-selection-corrupt";
            return;
        }
        const std::string endpoint = body["endpointId"].get<std::string>();
        if (endpoint.empty()) {
            persistence_diagnostic_ = "saved-selection-corrupt";
            return;
        }
        if (IsLegacyKey(endpoint)) {
            persistence_diagnostic_ = "saved-selection-legacy-rejected";
            return;
        }
        saved_endpoint_ = endpoint;
    } catch (const std::exception&) {
        persistence_diagnostic_ = "saved-selection-corrupt";
    }
}

bool AxentDeviceInventory::SaveStableSelection(std::string_view endpointId)
{
    if (selection_file_path_.empty()) {
        persistence_diagnostic_ = "selection-store-unavailable";
        return false;
    }
    if (endpointId.empty() || IsLegacyKey(endpointId)) {
        persistence_diagnostic_ = "stable-selection-required";
        return false;
    }

    std::error_code error;
    const auto directory = selection_file_path_.parent_path();
    if (!directory.empty()) {
        std::filesystem::create_directories(directory, error);
        if (error) {
            persistence_diagnostic_ = "selection-store-write-failed";
            return false;
        }
    }

    auto temporary = selection_file_path_;
    temporary += ".tmp-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream.good()) {
            persistence_diagnostic_ = "selection-store-write-failed";
            return false;
        }
        stream << nlohmann::json{
            {"schemaVersion", 1},
            {"endpointId", std::string(endpointId)},
        }.dump();
        stream.flush();
        if (!stream.good()) {
            stream.close();
            std::filesystem::remove(temporary, error);
            persistence_diagnostic_ = "selection-store-write-failed";
            return false;
        }
    }

#ifdef _WIN32
    if (!MoveFileExW(temporary.c_str(), selection_file_path_.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(temporary, error);
        persistence_diagnostic_ = "selection-store-write-failed";
        return false;
    }
#else
    std::filesystem::rename(temporary, selection_file_path_, error);
    if (error) {
        std::filesystem::remove(temporary, error);
        persistence_diagnostic_ = "selection-store-write-failed";
        return false;
    }
#endif

    saved_endpoint_ = std::string(endpointId);
    persistence_diagnostic_.clear();
    return true;
}

std::optional<std::string> AxentDeviceInventory::FirstEligibleOnlineKey(
    const std::vector<std::string>& inventoryOrder) const
{
    for (const auto& key : inventoryOrder) {
        const auto* context = Find(key);
        if (context != nullptr && context->eligible && context->online &&
            !context->ambiguous) {
            return key;
        }
    }
    return std::nullopt;
}

void AxentDeviceInventory::ApplySelection(std::string key, std::string reason)
{
    selected_key_ = std::move(key);
    selection_reason_ = std::move(reason);
    RecordEvent(selected_key_, DeviceDiagnosticEvent::Selection,
                "selection:" + selection_reason_);
    for (auto& [contextKey, context] : contexts_) {
        context.selected = contextKey == selected_key_;
        context.selection_reason = context.selected ? selection_reason_ : "not-selected";
    }
}

void AxentDeviceInventory::ProjectLeaseState(std::string_view key,
                                              std::string sessionId, bool active,
                                              bool reconnectPending,
                                              bool mediaActive,
                                              std::uint32_t mediaStreams)
{
    const auto position = contexts_.find(std::string(key));
    if (position == contexts_.end()) {
        return;
    }
    auto& context = position->second;
    if (mediaActive && !context.media_active) {
        ++context.diagnostics.media_starts;
    } else if (!mediaActive && context.media_active) {
        ++context.diagnostics.media_stops;
    }
    context.lease_active = active;
    context.reconnect_pending = reconnectPending;
    context.media_active = mediaActive;
    context.media_streams = mediaStreams;
    context.session_id = active ? std::move(sessionId) : std::string{};
    context.owner_identity = active ? context.key : std::string{};
}

void AxentDeviceInventory::ProjectControlDispatch(std::string_view key,
                                                  std::string request)
{
    const auto position = contexts_.find(std::string(key));
    if (position == contexts_.end()) return;
    auto& context = position->second;
    ++context.diagnostics.control_requests;
    context.last_control_request = std::move(request);
}

void AxentDeviceInventory::ProjectControlResult(std::string_view key,
                                                std::string request,
                                                std::string result)
{
    const auto position = contexts_.find(std::string(key));
    if (position == contexts_.end()) {
        return;
    }
    auto& context = position->second;
    context.last_control_request = std::move(request);
    context.last_control_result = std::move(result);
}

} // namespace nearcast::sources
