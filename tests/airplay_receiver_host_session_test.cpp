#include "airplay/AirPlayReceiverHost.h"
#include "airplay/uxplay_runtime.h"
#include "CastSourceCoordinator.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <mutex>
#include <thread>

namespace {

std::atomic<unsigned int> stopRequests{0};
std::atomic<bool> windowVisible{false};
std::atomic<bool> discoveryRefreshed{false};
std::mutex stopThreadMutex;
std::thread::id stopThread;
int failures = 0;

void Expect(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

template <typename Predicate>
bool WaitUntil(Predicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

} // namespace

// Exercise the actual host supervisor and event queue with a runtime double.
// As in the captured iOS 27 trace, connection_closed ends the transport but
// leaves its native window visible until StopCurrentSession is requested.
class UxPlayRuntime::Impl {
public:
    UxPlayRuntimeOptions options;
    std::atomic<bool> running{false};
};

UxPlayRuntime::UxPlayRuntime() : impl_(new Impl()) {}
UxPlayRuntime::~UxPlayRuntime() { delete impl_; }
HRESULT UxPlayRuntime::Start(const UxPlayRuntimeOptions& options)
{
    impl_->options = options;
    impl_->running = true;
    return S_OK;
}
int UxPlayRuntime::Join() { return 0; }
void UxPlayRuntime::Destroy() { impl_->running = false; }
HRESULT UxPlayRuntime::RaiseWindowOnce() { return S_OK; }
bool UxPlayRuntime::Running() const { return impl_->running; }
int UxPlayRuntime::ExitCode() const { return 0; }
HRESULT UxPlayRuntime::StopCurrentSession(bool refreshDiscovery)
{
    {
        std::lock_guard<std::mutex> lock(stopThreadMutex);
        stopThread = std::this_thread::get_id();
    }
    discoveryRefreshed = refreshDiscovery;
    windowVisible = false;
    ++stopRequests;
    impl_->options.eventCallback(impl_->options.eventUserdata,
        "cast.sessionTeardownComplete", R"({"reason":"renderer-relaunched"})");
    return S_OK;
}

int main()
{
    AirPlayReceiverHost host;
    CastSourceCoordinator coordinator;
    host.SetSourceCoordinator(&coordinator);
    host.SetDependencyCallbacks([]() { return true; }, []() { return true; });
    std::atomic<unsigned int> stoppedEvents{0};
    std::atomic<unsigned int> backendEvents{0};
    std::atomic<unsigned int> startedEvents{0};
    host.SetControlEventCallback([&](std::wstring_view name, nlohmann::json) {
        if (name == L"cast.sessionStopped") { ++stoppedEvents; }
        if (name == L"cast.backendChanged") { ++backendEvents; }
        if (name == L"cast.sessionStarted") { ++startedEvents; }
    });
    Expect(SUCCEEDED(host.Initialize(AirPlayAppOptions{})), "host initialization");
    std::thread supervisor([&]() { host.Run(); });
    Expect(WaitUntil([&]() { return backendEvents == 1; }), "runtime startup");

    const auto start = [&](unsigned int expected) {
        windowVisible = true;
        host.HandleUxPlayEvent(L"cast.sessionStarted", R"({"sessionId":"current"})");
        Expect(WaitUntil([&]() { return startedEvents == expected; }), "session start event");
        Expect(coordinator.ActiveSource() == CastSource::AirPlay, "AirPlay owns the active source");
    };
    const auto stop = [&](const char* payload, unsigned int expected) {
        host.HandleUxPlayEvent(L"cast.sessionStopped", payload);
        Expect(WaitUntil([&]() { return stoppedEvents == expected; }), "session stop event");
        Expect(coordinator.ActiveSource() == CastSource::None, "stopped session releases its source");
    };

    // iPadOS 26.6.1 sends a typed TEARDOWN and already cleans up its renderer.
    start(1);
    windowVisible = false;
    stop(R"({"sessionId":"current","reason":"teardown"})", 1);
    Expect(stopRequests == 0, "typed TEARDOWN must not request a second renderer reset");

    // iOS 27 sends an empty plist TEARDOWN, followed by connection_closed.
    start(2);
    stop(R"({"sessionId":"current","reason":"connection_closed"})", 2);
    Expect(WaitUntil([&]() { return stopRequests == 1; }),
        "connection_closed must request renderer teardown without a local stop click");
    Expect(!windowVisible, "the disconnected sender's frozen window must close");
    Expect(!discoveryRefreshed, "sender disconnect must preserve receiver discovery");
    {
        std::lock_guard<std::mutex> lock(stopThreadMutex);
        Expect(stopThread == supervisor.get_id(), "renderer stop runs on the host supervisor");
    }
    Expect(WaitUntil([&]() {
        return host.StatusSnapshot(false).at("session").at("sessionState") == "ended";
    }), "renderer teardown must leave the receiver ready for another session");

    stop(R"({"sessionId":"current","reason":"connection_closed"})", 3);
    Expect(stopRequests == 1, "duplicate disconnect must not reset the renderer again");

    // A new sender can start after cleanup. Other explicit stop paths retain
    // their existing teardown ownership.
    start(3);
    windowVisible = false;
    stop(R"({"sessionId":"current","reason":"externalRequest"})", 4);
    Expect(stopRequests == 1, "explicit local stop must not request a second reset");

    // A password challenge during device handoff changes the presentation
    // state while the existing mirror session still owns a native window.
    // UxPlay can relaunch the renderer without announcing a second start.
    start(4);
    host.HandleUxPlayEvent(L"cast.pinCodeRequired", R"({"pinCode":"1234"})");
    Expect(WaitUntil([&]() {
        return host.StatusSnapshot(false).at("session").at("sessionState") == "waitingForPassword";
    }), "handoff password challenge changes presentation state");
    host.HandleUxPlayEvent(L"cast.sessionTeardownComplete", R"({"reason":"renderer-relaunched"})");
    stop(R"({"sessionId":"current","reason":"connection_closed"})", 5);
    Expect(WaitUntil([&]() { return stopRequests == 2; }),
        "disconnect after password handoff must still clean up the mirror renderer");
    Expect(!windowVisible, "password handoff must not leave a disconnected window visible");
    stop(R"({"sessionId":"current","reason":"connection_closed"})", 6);
    Expect(stopRequests == 2, "duplicate handoff disconnect must not reset again");

    // A password prompt without a preceding mirror has no video to reset.
    host.HandleUxPlayEvent(L"cast.pinCodeRequired", R"({"pinCode":"5678"})");
    Expect(WaitUntil([&]() {
        return host.StatusSnapshot(false).at("session").at("sessionState") == "waitingForPassword";
    }), "standalone password challenge");
    stop(R"({"sessionId":"current","reason":"connection_closed"})", 7);
    Expect(stopRequests == 2, "password-only disconnect must not reset a mirror renderer");

    host.Shutdown();
    supervisor.join();
    if (failures != 0) { return 1; }
    std::cout << "AirPlay receiver host session tests passed\n";
    return 0;
}
