#include "axent/host/axent_host.hpp"
#include "axent/version.hpp"

namespace {

int fail()
{
    return 1;
}

} // namespace

int main()
{
    if (axent::product_name() == nullptr) {
        return fail();
    }

    axent::AxentHost host;
    axent::AxentHostOptions options;
    options.enable_mock_adapter = true;
    if (!host.start(options)) {
        return fail();
    }
    if (!host.running()) {
        return fail();
    }

    const auto devices = host.discover_devices();
    if (devices.empty() || devices.front().id != "mock-device-001") {
        return fail();
    }

    host.stop();
    if (host.running()) {
        return fail();
    }
    return 0;
}
