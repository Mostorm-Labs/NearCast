#include "airplay/AirPlayReceiverHost.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

namespace {

bool Expect(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << message << '\n';
        return false;
    }
    return true;
}

} // namespace

int main()
{
    AirPlayReceiverHost host;
    AirPlayAppOptions options;
    options.name = L"NearCast";

    std::atomic<std::size_t> ensureCalls{0};
    std::atomic<std::size_t> probeCalls{0};
    std::mutex runtimeStartMutex;
    std::wstring runtimeStartName;
    host.SetDependencyCallbacks(
        [&ensureCalls]() {
            ++ensureCalls;
            return true;
        },
        [&probeCalls]() {
            ++probeCalls;
            return true;
        });
    host.SetRuntimeStartObserverForTesting(
        [&runtimeStartMutex, &runtimeStartName](std::wstring_view displayName) {
            std::lock_guard<std::mutex> lock(runtimeStartMutex);
            runtimeStartName.assign(displayName);
        });

    bool ok = true;
    ok &= Expect(SUCCEEDED(host.Initialize(options)),
                 "pending AirPlay host initialization must only validate configuration");

    const nlohmann::json initial = host.StatusSnapshot(false);
    ok &= Expect(initial.at("receiver").at("protocols") == nlohmann::json::array({"airplay"}),
                 "pending status must advertise the AirPlay protocol");
    ok &= Expect(initial.at("receiver").at("state") == "starting",
                 "pending receiver state must be starting");
    ok &= Expect(initial.at("receiver").at("receiverPhase") == "idle",
                 "pending receiver phase must remain the existing idle protocol value");
    ok &= Expect(initial.at("backend").at("state") == "starting",
                 "pending backend state must be starting");
    ok &= Expect(!initial.at("backend").at("discoverable").get<bool>(),
                 "pending backend must not be discoverable");

    const auto beforeRename = std::chrono::steady_clock::now();
    const nlohmann::json rename = host.SetAirPlayNameFromControl({{"displayName", "Living Room"}});
    const auto renameElapsed = std::chrono::steady_clock::now() - beforeRename;
    ok &= Expect(rename.at("accepted").get<bool>(),
                 "pending AirPlay rename must be accepted");
    ok &= Expect(rename.at("publishState") == "pending",
                 "pending AirPlay rename must remain pending");
    ok &= Expect(rename.at("apply") == "onNextBackendStart",
                 "pending AirPlay rename must apply on the first backend start");
    ok &= Expect(renameElapsed < std::chrono::seconds(1),
                 "pending AirPlay rename must return without a restart wait");
    ok &= Expect(host.StatusSnapshot(false).at("backend").at("displayName") == "Living Room",
                 "the saved name must be visible before the first publish");

    std::thread runThread([&host]() { (void)host.Run(); });
    const auto startupDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(runtimeStartMutex);
            if (!runtimeStartName.empty()) {
                break;
            }
        }
        if (std::chrono::steady_clock::now() >= startupDeadline) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ok &= Expect(ensureCalls.load() == 1 && probeCalls.load() == 0,
                 "the runtime thread must run one install-capable dependency ensure");
    {
        std::lock_guard<std::mutex> lock(runtimeStartMutex);
        ok &= Expect(runtimeStartName == L"Living Room",
                     "the first UxPlay runtime must use the name saved while pending");
    }

    host.HandleUxPlayEvent(
        L"airplay.registrationChanged",
        R"({"state":"registered","serviceName":"nearcast-r4nd","port":7000,"errorCode":0})");
    const auto eventDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (host.OverlayStatusSnapshot().serviceName != "nearcast-r4nd" &&
           std::chrono::steady_clock::now() < eventDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ok &= Expect(host.OverlayStatusSnapshot().serviceName == "nearcast-r4nd",
                 "the backend registration name must remain available for diagnostics");
    ok &= Expect(host.StatusSnapshot(false).at("backend").at("displayName") == "Living Room",
                 "a backend-generated registration name must not replace the saved display name");

    host.Shutdown();
    runThread.join();
    return ok ? 0 : 1;
}
