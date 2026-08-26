#ifdef NDEBUG
#undef NDEBUG
#endif

#include <algorithm>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "axent/core/adapter.hpp"
#include "sources/AxentDeviceInventory.h"

namespace {

axent::DeviceSnapshot MakeDevice(std::string id, std::string endpoint)
{
    axent::DeviceSnapshot snapshot;
    snapshot.id = std::move(id);
    snapshot.adapter = "axtp";
    snapshot.identity.model = "NA20";
    snapshot.connection.online = true;
    snapshot.connection.transport = "hid";
    snapshot.endpoint_id = std::move(endpoint);
    return snapshot;
}

struct DiscoveryState {
    std::size_t batch = 0;
};

class SequencedDiscoveryAdapter final : public axent::Adapter {
public:
    explicit SequencedDiscoveryAdapter(std::shared_ptr<DiscoveryState> state)
        : state_(std::move(state))
    {
    }

    axent::AdapterMetadata metadata() const override
    {
        return {"axtp", "NearCast inventory Host test", true, ""};
    }

    std::vector<axent::Capability> capabilities() const override
    {
        return {};
    }

    std::vector<axent::DeviceSnapshot> discover() override
    {
        switch (state_->batch++) {
        case 0:
            return {MakeDevice("provider-old", "endpoint/device-a")};
        case 1:
            return {MakeDevice("provider-new", "endpoint/device-a")};
        default:
            return {
                MakeDevice("physical-a", "endpoint/duplicate"),
                MakeDevice("physical-b", "endpoint/duplicate"),
            };
        }
    }

    axent::ControlResult call(const std::string&,
                              const std::string&,
                              const nlohmann::json&) override
    {
        return {axent::ControlStatus::NotFound, {}};
    }

    axent::ControlResult start_firmware_update(const std::string&,
                                               const std::string&) override
    {
        return {axent::ControlStatus::Unavailable, {}};
    }

private:
    std::shared_ptr<DiscoveryState> state_;
};

} // namespace

int main()
{
    auto state = std::make_shared<DiscoveryState>();
    axent::AxentHostOptions options;
    options.enable_mock_adapter = false;
    options.enable_axtp_adapter = true;
    options.axtp_adapter_factory = [state](axent::AxtpAdapterConfig) {
        return std::make_unique<SequencedDiscoveryAdapter>(state);
    };

    axent::AxentHost host;
    assert(host.start(options));
    nearcast::sources::AxentDeviceInventory inventory({}, "axtp");
    inventory.Reconcile(host.discover_devices());
    assert(inventory.Find("endpoint/device-a") != nullptr);
    assert(inventory.Find("endpoint/device-a")->snapshot.id == "provider-old");

    const auto migrated = host.refresh_devices();
    assert(migrated.size() == 1);
    assert(migrated.front().id == "provider-new");
    assert(migrated.front().endpoint_id == "endpoint/device-a");
    inventory.Reconcile(migrated);
    assert(inventory.contexts().size() == 1);
    assert(inventory.Find("endpoint/device-a")->snapshot.id == "provider-new");
    assert(inventory.selected_key() == "endpoint/device-a");

    const auto duplicateClaims = host.refresh_devices();
    assert(std::count_if(
        duplicateClaims.begin(), duplicateClaims.end(), [](const auto& snapshot) {
            return snapshot.endpoint_id == "endpoint/duplicate" &&
                snapshot.connection.online;
        }) == 2);
    inventory.Reconcile(duplicateClaims);
    const auto* duplicate = inventory.Find("endpoint/duplicate");
    assert(duplicate != nullptr);
    assert(duplicate->ambiguous);
    assert(inventory.Select("endpoint/duplicate").reason == "ambiguous");
    assert(!inventory.CaptureMediaLeaseRequest("nearcast-hid").has_value());

    host.stop();
    return 0;
}
