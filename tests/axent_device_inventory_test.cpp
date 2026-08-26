#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "sources/AxentDeviceInventory.h"

namespace {

class ScopedTestDirectory {
public:
    ScopedTestDirectory()
        : path_(std::filesystem::temp_directory_path() /
              ("nearcast-device-inventory-" + std::to_string(
                  std::chrono::steady_clock::now().time_since_epoch().count())))
    {
        std::filesystem::create_directories(path_);
    }

    ~ScopedTestDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    std::filesystem::path selection_file() const
    {
        return path_ / "selected-device-endpoint.json";
    }

private:
    std::filesystem::path path_;
};

axent::DeviceSnapshot MakeDevice(std::string id,
                                 std::string adapter,
                                 std::string endpoint,
                                 bool online = true)
{
    axent::DeviceSnapshot snapshot;
    snapshot.id = std::move(id);
    snapshot.adapter = std::move(adapter);
    snapshot.identity.model = "NA20";
    snapshot.connection.online = online;
    snapshot.connection.transport = "hid";
    snapshot.endpoint_id = std::move(endpoint);
    return snapshot;
}

void WriteSelection(const std::filesystem::path& path, const nlohmann::json& body)
{
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    assert(stream.good());
    stream << body.dump();
    assert(stream.good());
}

void TestStableKeysAndFirstEligibleAxtpSelection()
{
    ScopedTestDirectory root;
    nearcast::sources::AxentDeviceInventory inventory(root.selection_file(), "axtp");
    inventory.Reconcile({
        MakeDevice("unrelated", "mock", "endpoint/unrelated"),
        MakeDevice("provider-a", "axtp", "endpoint/device-a"),
        MakeDevice("provider-b", "axtp", "endpoint/device-b"),
    });

    assert(inventory.contexts().size() == 3);
    assert(inventory.Find("endpoint/device-a") != nullptr);
    assert(inventory.Find("endpoint/device-b") != nullptr);
    assert(inventory.Find("endpoint/device-a")->stable_identity);
    assert(inventory.Find("endpoint/device-b")->stable_identity);
    assert(inventory.Find("endpoint/unrelated")->eligible == false);
    assert(inventory.Find("endpoint/unrelated")->online);
    assert(inventory.selected_key() == "endpoint/device-a");
    assert(inventory.selected_snapshot().has_value());
    assert(inventory.selected_snapshot()->id == "provider-a");
}

void TestStableEndpointSurvivesProviderIdChangeAndMissingContextsRemainOffline()
{
    ScopedTestDirectory root;
    nearcast::sources::AxentDeviceInventory inventory(root.selection_file(), "axtp");
    inventory.Reconcile({
        MakeDevice("old-path-a", "axtp", "endpoint/device-a"),
        MakeDevice("provider-b", "axtp", "endpoint/device-b"),
    });

    inventory.Reconcile({
        MakeDevice("new-path-a", "axtp", "endpoint/device-a"),
    });

    assert(inventory.contexts().size() == 2);
    const auto* deviceA = inventory.Find("endpoint/device-a");
    const auto* deviceB = inventory.Find("endpoint/device-b");
    assert(deviceA != nullptr && deviceA->online);
    assert(deviceA->snapshot.id == "new-path-a");
    assert(deviceA->diagnostics.refresh_count == 2);
    assert(deviceB != nullptr && !deviceB->online);
    assert(deviceB->snapshot.id == "provider-b");
    assert(deviceB->diagnostics.offline_transitions == 1);
}

void TestSelectedStableEndpointIsPreservedWhileOffline()
{
    ScopedTestDirectory root;
    nearcast::sources::AxentDeviceInventory inventory(root.selection_file(), "axtp");
    inventory.Reconcile({
        MakeDevice("provider-a", "axtp", "endpoint/device-a"),
        MakeDevice("provider-b", "axtp", "endpoint/device-b"),
    });
    assert(inventory.Select("endpoint/device-b").selected);

    inventory.Reconcile({MakeDevice("provider-a", "axtp", "endpoint/device-a")});

    assert(inventory.selected_key() == "endpoint/device-b");
    assert(!inventory.selected_snapshot().has_value());
    assert(inventory.Find("endpoint/device-b")->selection_reason == "preserved-stable-offline");
}

void TestLegacySelectionUsesCompositeKeyAndIsNeverPersisted()
{
    ScopedTestDirectory root;
    nearcast::sources::AxentDeviceInventory inventory(root.selection_file(), "axtp");
    inventory.Reconcile({MakeDevice("provider-local-7", "axtp", "")});

    const std::string key = "legacy:axtp:provider-local-7";
    const auto* context = inventory.Find(key);
    assert(context != nullptr);
    assert(!context->stable_identity);
    assert(context->snapshot.endpoint_id.empty());
    const auto selection = inventory.Select(key);
    assert(selection.selected);
    assert(!selection.persisted);
    assert(!std::filesystem::exists(root.selection_file()));
}

void TestSavedStableSelectionReloads()
{
    ScopedTestDirectory root;
    {
        nearcast::sources::AxentDeviceInventory inventory(root.selection_file(), "axtp");
        inventory.Reconcile({
            MakeDevice("provider-a", "axtp", "endpoint/device-a"),
            MakeDevice("provider-b", "axtp", "endpoint/device-b"),
        });
        const auto selected = inventory.Select("endpoint/device-b");
        assert(selected.selected && selected.persisted);
    }

    nearcast::sources::AxentDeviceInventory reloaded(root.selection_file(), "axtp");
    reloaded.Reconcile({
        MakeDevice("provider-a", "axtp", "endpoint/device-a"),
        MakeDevice("provider-b", "axtp", "endpoint/device-b"),
    });
    assert(reloaded.selected_key() == "endpoint/device-b");
    assert(reloaded.Find("endpoint/device-b")->selection_reason == "saved-stable-endpoint");
}

void TestMediaLeaseRequestUsesSelectedProviderLocalId()
{
    ScopedTestDirectory root;
    nearcast::sources::AxentDeviceInventory inventory(root.selection_file(), "axtp");
    inventory.Reconcile({
        MakeDevice("provider-a", "axtp", "endpoint/device-a"),
        MakeDevice("provider-b", "axtp", "endpoint/device-b"),
    });
    assert(inventory.Select("endpoint/device-b").selected);

    const auto request = inventory.MediaLeaseRequest("nearcast-hid");
    assert(request.has_value());
    assert(request->client_id == "nearcast-hid");
    assert(request->device_id == "provider-b");
    assert(request->media);
}

void TestLeaseCaptureGenerationRejectsSelectionAndProviderIdChanges()
{
    ScopedTestDirectory root;
    nearcast::sources::AxentDeviceInventory inventory(root.selection_file(), "axtp");
    inventory.Reconcile({
        MakeDevice("provider-a", "axtp", "endpoint/device-a"),
        MakeDevice("provider-b", "axtp", "endpoint/device-b"),
    });

    const auto deviceA = inventory.CaptureMediaLeaseRequest("nearcast-hid");
    assert(deviceA.has_value());
    assert(deviceA->inventory_key == "endpoint/device-a");
    assert(deviceA->request.device_id == "provider-a");
    assert(inventory.IsMediaLeaseRequestCurrent(*deviceA));

    assert(inventory.Select("endpoint/device-b").selected);
    assert(!inventory.IsMediaLeaseRequestCurrent(*deviceA));
    const auto deviceB = inventory.CaptureMediaLeaseRequest("nearcast-hid");
    assert(deviceB.has_value());
    assert(deviceB->inventory_key == "endpoint/device-b");
    assert(deviceB->generation != deviceA->generation);
    assert(inventory.IsMediaLeaseRequestCurrent(*deviceB));

    inventory.Reconcile({
        MakeDevice("provider-a", "axtp", "endpoint/device-a"),
        MakeDevice("provider-b-new-path", "axtp", "endpoint/device-b"),
    });
    assert(!inventory.IsMediaLeaseRequestCurrent(*deviceB));
    const auto migratedB = inventory.CaptureMediaLeaseRequest("nearcast-hid");
    assert(migratedB.has_value());
    assert(migratedB->request.device_id == "provider-b-new-path");
    assert(inventory.IsMediaLeaseRequestCurrent(*migratedB));
}

void TestCorruptAndLegacySavedSelectionsFallBackClosed()
{
    ScopedTestDirectory corruptRoot;
    {
        std::ofstream stream(corruptRoot.selection_file(), std::ios::binary | std::ios::trunc);
        stream << "{not-json";
    }
    nearcast::sources::AxentDeviceInventory corrupt(
        corruptRoot.selection_file(), "axtp");
    corrupt.Reconcile({MakeDevice("provider-a", "axtp", "endpoint/device-a")});
    assert(corrupt.selected_key() == "endpoint/device-a");
    assert(corrupt.status().persistence_diagnostic == "saved-selection-corrupt");

    ScopedTestDirectory wrongSchemaRoot;
    WriteSelection(wrongSchemaRoot.selection_file(), {
        {"schemaVersion", 1.5},
        {"endpointId", "endpoint/device-a"},
    });
    nearcast::sources::AxentDeviceInventory wrongSchema(
        wrongSchemaRoot.selection_file(), "axtp");
    wrongSchema.Reconcile({MakeDevice("provider-a", "axtp", "endpoint/device-a")});
    assert(wrongSchema.status().persistence_diagnostic == "saved-selection-corrupt");

    ScopedTestDirectory legacyRoot;
    WriteSelection(legacyRoot.selection_file(), {
        {"schemaVersion", 1},
        {"endpointId", "legacy:axtp:provider-old"},
    });
    nearcast::sources::AxentDeviceInventory legacy(legacyRoot.selection_file(), "axtp");
    legacy.Reconcile({MakeDevice("provider-a", "axtp", "endpoint/device-a")});
    assert(legacy.selected_key() == "endpoint/device-a");
    assert(legacy.status().persistence_diagnostic == "saved-selection-legacy-rejected");
}

void TestExplicitSelectionFailsClosed()
{
    ScopedTestDirectory root;
    nearcast::sources::AxentDeviceInventory inventory(root.selection_file(), "axtp");
    inventory.Reconcile({
        MakeDevice("provider-a", "axtp", "endpoint/device-a"),
        MakeDevice("provider-offline", "axtp", "endpoint/offline", false),
        MakeDevice("provider-unrelated", "mock", "endpoint/ineligible"),
    });

    assert(inventory.Select("endpoint/missing").reason == "unknown-key");
    assert(inventory.Select("endpoint/offline").reason == "offline");
    assert(inventory.Select("endpoint/ineligible").reason == "ineligible");
    assert(inventory.selected_key() == "endpoint/device-a");
}

void TestDuplicateStableEndpointFailsClosed()
{
    ScopedTestDirectory root;
    nearcast::sources::AxentDeviceInventory inventory(root.selection_file(), "axtp");
    inventory.Reconcile({
        MakeDevice("physical-a", "axtp", "endpoint/duplicate"),
        MakeDevice("physical-b", "axtp", "endpoint/duplicate"),
    });

    const auto* duplicate = inventory.Find("endpoint/duplicate");
    assert(duplicate != nullptr && duplicate->ambiguous);
    assert(inventory.selected_key().empty());
    assert(!inventory.selected_snapshot().has_value());
    assert(inventory.Select("endpoint/duplicate").reason == "ambiguous");
}

void TestCrossAdapterStableClaimCannotMakeAnOfflineAxtpCandidateSelectable()
{
    ScopedTestDirectory root;
    nearcast::sources::AxentDeviceInventory inventory(root.selection_file(), "axtp");
    inventory.Reconcile({
        MakeDevice("offline-axtp", "axtp", "endpoint/shared", false),
        MakeDevice("online-unrelated", "mock", "endpoint/shared"),
    });

    const auto* shared = inventory.Find("endpoint/shared");
    assert(shared != nullptr && shared->ambiguous);
    assert(inventory.selected_key().empty());
    assert(inventory.Select("endpoint/shared").reason == "ambiguous");
}

void TestPerDeviceDiagnosticsAreIsolated()
{
    ScopedTestDirectory root;
    nearcast::sources::AxentDeviceInventory inventory(root.selection_file(), "axtp");
    inventory.Reconcile({
        MakeDevice("provider-a", "axtp", "endpoint/device-a"),
        MakeDevice("provider-b", "axtp", "endpoint/device-b"),
    });

    const auto initialAEvents =
        inventory.Find("endpoint/device-a")->diagnostics.diagnostic_events;
    const auto initialAHistory =
        inventory.Find("endpoint/device-a")->diagnostics.history.size();
    const auto initialBEvents =
        inventory.Find("endpoint/device-b")->diagnostics.diagnostic_events;
    const auto initialBHistory =
        inventory.Find("endpoint/device-b")->diagnostics.history.size();
    assert(inventory.RecordDiagnostic("endpoint/device-a", "transport-timeout", true));
    const auto* deviceA = inventory.Find("endpoint/device-a");
    const auto* deviceB = inventory.Find("endpoint/device-b");
    assert(deviceA->diagnostics.diagnostic_events == initialAEvents + 1);
    assert(deviceA->diagnostics.transport_errors == 1);
    assert(deviceA->diagnostics.last_error == "transport-timeout");
    assert(deviceA->diagnostics.history.size() == initialAHistory + 1);
    assert(deviceB->diagnostics.diagnostic_events == initialBEvents);
    assert(deviceB->diagnostics.transport_errors == 0);
    assert(deviceB->diagnostics.last_error.empty());
    assert(deviceB->diagnostics.history.size() == initialBHistory);
}

void TestLifecycleAndSelectionDiagnosticsRemainPerDevice()
{
    ScopedTestDirectory root;
    nearcast::sources::AxentDeviceInventory inventory(root.selection_file(), "axtp");
    inventory.Reconcile({
        MakeDevice("provider-a", "axtp", "endpoint/device-a"),
        MakeDevice("provider-b", "axtp", "endpoint/device-b"),
    });

    const auto* initialA = inventory.Find("endpoint/device-a");
    const auto* initialB = inventory.Find("endpoint/device-b");
    assert(initialA->diagnostics.arrival_events == 1);
    assert(initialB->diagnostics.arrival_events == 1);

    assert(inventory.Find("endpoint/device-a")->diagnostics.selection_events == 1);
    assert(inventory.Select("endpoint/device-b").selected);
    assert(inventory.RecordEvent("endpoint/device-b",
                                 nearcast::sources::DeviceDiagnosticEvent::LeaseOpenFailure,
                                 "open-failed"));
    assert(inventory.Find("endpoint/device-b")->diagnostics.selection_events == 1);
    assert(inventory.Find("endpoint/device-b")->diagnostics.open_failures == 1);
    assert(inventory.Find("endpoint/device-a")->diagnostics.selection_events == 1);
    assert(inventory.Find("endpoint/device-a")->diagnostics.open_failures == 0);

    const auto bHistoryBeforeAReconnect =
        inventory.Find("endpoint/device-b")->diagnostics.history;
    assert(inventory.MarkOffline("endpoint/device-a", "hotplug-remove"));
    assert(inventory.Find("endpoint/device-a")->diagnostics.offline_events == 1);
    assert(inventory.RecordEvent("endpoint/device-a",
                                 nearcast::sources::DeviceDiagnosticEvent::ReconnectAttempt,
                                 "reconnect-attempt"));
    inventory.Reconcile({
        MakeDevice("provider-a-new", "axtp", "endpoint/device-a"),
        MakeDevice("provider-b", "axtp", "endpoint/device-b"),
    });
    assert(inventory.RecordEvent("endpoint/device-a",
                                 nearcast::sources::DeviceDiagnosticEvent::ReconnectSuccess,
                                 "reconnect-success"));

    const auto* finalA = inventory.Find("endpoint/device-a");
    const auto* finalB = inventory.Find("endpoint/device-b");
    assert(finalA->diagnostics.arrival_events == 2);
    assert(finalA->diagnostics.offline_events == 1);
    assert(finalA->diagnostics.reconnect_attempts == 1);
    assert(finalA->diagnostics.reconnect_successes == 1);
    assert(finalB->diagnostics.arrival_events == 1);
    assert(finalB->diagnostics.offline_events == 0);
    assert(finalB->diagnostics.reconnect_attempts == 0);
    assert(finalB->diagnostics.reconnect_successes == 0);
    assert(finalB->diagnostics.history == bHistoryBeforeAReconnect);
}

} // namespace

int main()
{
    TestStableKeysAndFirstEligibleAxtpSelection();
    TestStableEndpointSurvivesProviderIdChangeAndMissingContextsRemainOffline();
    TestSelectedStableEndpointIsPreservedWhileOffline();
    TestLegacySelectionUsesCompositeKeyAndIsNeverPersisted();
    TestSavedStableSelectionReloads();
    TestMediaLeaseRequestUsesSelectedProviderLocalId();
    TestLeaseCaptureGenerationRejectsSelectionAndProviderIdChanges();
    TestCorruptAndLegacySavedSelectionsFallBackClosed();
    TestExplicitSelectionFailsClosed();
    TestDuplicateStableEndpointFailsClosed();
    TestCrossAdapterStableClaimCannotMakeAnOfflineAxtpCandidateSelectable();
    TestPerDeviceDiagnosticsAreIsolated();
    TestLifecycleAndSelectionDiagnosticsRemainPerDevice();
    return 0;
}
