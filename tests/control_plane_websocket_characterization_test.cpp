#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <iostream>
#include <mutex>
#include <regex>
#include <stdexcept>
#include <string>
#include <thread>

#include <ixwebsocket/IXWebSocket.h>
#include <ixwebsocket/IXWebSocketMessage.h>
#include <ixwebsocket/IXWebSocketMessageType.h>
#include <nlohmann/json.hpp>

#include "control/ControlPlane.h"
#include "axent/core/adapter.hpp"
#include "axent/host/axent_host.hpp"
#include "core/control_operation_internal.hpp"

namespace {

using namespace std::chrono_literals;
using Json = nlohmann::json;

void Require(bool condition, const std::string& message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void RequireJson(const Json& actual, const Json& expected, const char* label)
{
    if (actual != expected) {
        throw std::runtime_error(
            std::string(label) + " mismatch\nexpected: " + expected.dump() +
            "\nactual:   " + actual.dump());
    }
}

bool IsSessionId(const Json& value)
{
    return value.is_string() &&
        std::regex_match(value.get<std::string>(), std::regex("^[0-9A-F]{8}$"));
}

class WebSocketProbe final {
public:
    explicit WebSocketProbe(std::uint16_t port)
    {
        socket_.setUrl("ws://127.0.0.1:" + std::to_string(port) + "/");
        socket_.disableAutomaticReconnection();
        socket_.setHandshakeTimeout(3);
        socket_.setOnMessageCallback([this](const ix::WebSocketMessagePtr& message) {
            if (!message) {
                return;
            }

            std::lock_guard<std::mutex> lock(mutex_);
            if (message->type == ix::WebSocketMessageType::Open) {
                open_ = true;
                condition_.notify_all();
                return;
            }
            if (message->type == ix::WebSocketMessageType::Message && !message->binary) {
                messages_.push_back(message->str);
                condition_.notify_all();
                return;
            }
            if (message->type == ix::WebSocketMessageType::Close ||
                message->type == ix::WebSocketMessageType::Error) {
                closed_ = true;
                condition_.notify_all();
            }
        });
    }

    ~WebSocketProbe()
    {
        Stop();
    }

    void Start()
    {
        socket_.start();
        std::unique_lock<std::mutex> lock(mutex_);
        const bool completed = condition_.wait_for(lock, 5s, [this] { return open_ || closed_; });
        Require(completed && open_ && !closed_, "WebSocket client did not connect");
    }

    void Stop()
    {
        socket_.stop();
    }

    void Send(const Json& message)
    {
        const auto result = socket_.sendText(message.dump());
        Require(result.success, "WebSocket client failed to send text frame");
    }

    Json TakeMessage(const char* label)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        const bool completed = condition_.wait_for(lock, 5s, [this] {
            return !messages_.empty() || closed_;
        });
        Require(completed && !messages_.empty(), std::string("Timed out waiting for ") + label);

        std::string text = std::move(messages_.front());
        messages_.pop_front();
        lock.unlock();
        try {
            return Json::parse(text);
        } catch (const std::exception& error) {
            throw std::runtime_error(
                std::string("Invalid JSON while waiting for ") + label + ": " + error.what());
        }
    }

    bool HasMessageFor(std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        condition_.wait_for(lock, timeout, [this] {
            return !messages_.empty() || closed_;
        });
        return !messages_.empty();
    }

    void WaitForClose()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        const bool completed = condition_.wait_for(lock, 5s, [this] { return closed_; });
        Require(completed, "WebSocket client did not observe server shutdown");
    }

private:
    ix::WebSocket socket_;
    std::mutex mutex_;
    std::condition_variable condition_;
    bool open_ = false;
    bool closed_ = false;
    std::deque<std::string> messages_;
};

Json Request(std::string sid, std::uint32_t id, const char* method, Json params)
{
    return {
        {"sid", std::move(sid)},
        {"op", 7},
        {"d", {
            {"id", id},
            {"method", method},
            {"params", std::move(params)},
        }},
    };
}

Json RoutedRequest(std::string sid, std::uint32_t id, const char* method,
                   Json params, std::string src, std::string dst)
{
    auto request = Request(std::move(sid), id, method, std::move(params));
    request["m"] = {{"src", std::move(src)}, {"dst", std::move(dst)}};
    return request;
}

Json ExpectedError(
    std::string sid,
    std::uint32_t id,
    nearcast::control::ControlStatus status,
    const char* name)
{
    return {
        {"sid", std::move(sid)},
        {"op", 8},
        {"d", {
            {"id", id},
            {"status", {
                {"ok", false},
                {"code", status.code},
                {"msg", name},
            }},
        }},
    };
}

std::string Identify(WebSocketProbe& client, std::uint32_t randomSeed)
{
    client.Send({
        {"sid", ""},
        {"op", 2},
        {"d", {
            {"randomSeed", randomSeed},
            {"eventMasks", "cast.*"},
        }},
    });

    const Json identified = client.TakeMessage("Identified");
    Require(identified.is_object() && identified.size() == 3, "Identified envelope shape changed");
    Require(identified.at("op") == 3, "Identified op changed");
    Require(identified.at("d") == Json::object(), "Identified data must remain an empty object");
    Require(IsSessionId(identified.at("sid")), "Identified sid must remain an eight-digit hex string");
    return identified.at("sid").get<std::string>();
}

void RequireHello(WebSocketProbe& client)
{
    RequireJson(
        client.TakeMessage("Hello"),
        {
            {"sid", ""},
            {"op", 0},
            {"d", {{"axtpVersion", "0.13.0"}}},
        },
        "Hello");
}

struct EndpointCallRecord {
    std::string deviceId;
    std::string source;
    std::string destination;
    std::string method;
};

struct EndpointAdapterState {
    std::mutex mutex;
    std::condition_variable condition;
    std::vector<EndpointCallRecord> calls;
    std::shared_ptr<axent::ControlOperationSource> blockedA;
};

bool WaitForCalls(const std::shared_ptr<EndpointAdapterState>& state, std::size_t count)
{
    std::unique_lock<std::mutex> lock(state->mutex);
    return state->condition.wait_for(lock, 5s, [&]() { return state->calls.size() >= count; });
}

class EndpointAdapter final : public axent::Adapter {
public:
    explicit EndpointAdapter(std::shared_ptr<EndpointAdapterState> state)
        : state_(std::move(state)) {}

    axent::AdapterMetadata metadata() const override { return {"axtp", "Endpoint test", true, ""}; }
    std::vector<axent::Capability> capabilities() const override { return {}; }
    std::vector<axent::DeviceSnapshot> discover() override {
        auto make = [](const char* id, const char* endpoint) {
            axent::DeviceSnapshot snapshot;
            snapshot.id = id;
            snapshot.adapter = "axtp";
            snapshot.endpoint_id = endpoint;
            snapshot.endpoint_delivery_mode = axent::EndpointDeliveryMode::NativeRelay;
            snapshot.connection.online = true;
            return snapshot;
        };
        return {make("device-a", "endpoint/device-a"), make("device-b", "endpoint/device-b")};
    }
    axent::ControlResult call(const std::string&, const std::string&, const nlohmann::json&) override {
        return {axent::ControlStatus::Ok, {{"accepted", true}}};
    }
    axent::ControlOperationPtr call_async(const std::string& deviceId,
                                           const std::string& method,
                                           const nlohmann::json&, axent::ControlCallOptions = {}) override {
        return axent::make_completed_control_operation({axent::ControlStatus::Ok, {{"deviceId", deviceId}, {"method", method}}});
    }
    axent::ControlOperationPtr call_async(const axent::AdapterControlRequest& request,
                                           axent::ControlCallOptions = {}) override {
        auto source = std::make_shared<axent::ControlOperationSource>();
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->calls.push_back({request.device_id, request.source_endpoint_id,
                                     request.destination_endpoint_id, request.method});
            if (request.destination_endpoint_id == "endpoint/device-a" && !state_->blockedA) {
                state_->blockedA = source;
            } else {
                source->complete({axent::ControlStatus::Ok, {{"deviceId", request.device_id}}});
            }
            state_->condition.notify_all();
        }
        return source->operation();
    }
    axent::ControlResult start_firmware_update(const std::string&, const std::string&) override {
        return {axent::ControlStatus::Unavailable, nlohmann::json::object()};
    }
private:
    std::shared_ptr<EndpointAdapterState> state_;
};

class WorkerTrace final {
public:
    void BeginHandler()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        handlerThread_ = std::this_thread::get_id();
        waitingForSnapshot_ = true;
        snapshotObserved_ = false;
    }

    void ObserveStatusSnapshot()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!waitingForSnapshot_) {
            return;
        }
        statusThread_ = std::this_thread::get_id();
        snapshotObserved_ = true;
        waitingForSnapshot_ = false;
        condition_.notify_all();
    }

    void RequireSerialized()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        const bool observed = condition_.wait_for(lock, 5s, [this] {
            return snapshotObserved_;
        });
        Require(observed, "status diff did not run after the product handler");
        Require(handlerThread_ == statusThread_, "handler and getStatus did not share one endpoint worker");
    }

private:
    std::mutex mutex_;
    std::condition_variable condition_;
    std::thread::id handlerThread_;
    std::thread::id statusThread_;
    bool waitingForSnapshot_ = false;
    bool snapshotObserved_ = false;
};

nearcast::control::ControlPlaneServices MakeServices(
    nearcast::control::ControlPlane& controlPlane,
    axent::AxentHost& host,
    const std::shared_ptr<EndpointAdapterState>& endpointState,
    WorkerTrace& workerTrace,
    std::atomic<int>& statusCalls,
    std::atomic<int>& renameCalls,
    std::atomic<int>& videoParamsCalls,
    std::atomic<int>& videoParamsPhase)
{
    nearcast::control::ControlPlaneServices services;
    services.axentHost = [&host]() { return &host; };
    services.installationSourceEndpoint = []() { return std::string("installation/source"); };
    services.selectedEndpoint = []() { return std::optional<std::string>("endpoint/device-a"); };
    services.resolveEndpoint = [](std::string_view endpoint) {
        if (endpoint == "endpoint/device-a" || endpoint == "endpoint/device-b") {
            return std::optional<std::string>(std::string(endpoint));
        }
        return std::optional<std::string>{};
    };
    services.installationSourceEndpoint = []() {
        return std::string("installation/source");
    };
    services.getStatus = [&statusCalls, &workerTrace, &videoParamsPhase](const Json& params) {
        ++statusCalls;
        Require(params.contains("includeSensitive") && params.at("includeSensitive").is_boolean(),
                "getStatus params were not preserved");
        workerTrace.ObserveStatusSnapshot();
        Json body = {
            {"receiver", {
                {"role", "receiver"},
                {"state", "ready"},
                {"receiverPhase", "idle"},
            }},
            {"sampledAt", "2026-07-12T00:00:00Z"},
        };
        if (videoParamsPhase.load() != 0) {
            body["flowControl"] = {
                {"targetRenderFps", nullptr},
                {"dropMode", "drop-late"},
                {"videoQueueFrames", 1},
                {"lateFrameThresholdMs", nullptr},
                {"overlayEnabled", false},
                {"sourceVideo", {
                    {"sessionId", "hid-session-1"},
                    {"source", "wireless_cast"},
                    {"desiredFrameRate", 15},
                    {"effectiveFrameRate", 30},
                    {"streamProfile", "media.video"},
                    {"reconfigureId", "vr-1"},
                    {"state", "closing"},
                    {"phase", "closing"},
                    {"previousStreamId", 4097},
                    {"rollbackApplied", false},
                    {"changedFields", Json::array({"frameRate"})},
                }},
            };
        }
        return nearcast::control::ControlPlaneResult{
            nearcast::control::ControlStatus::success(),
            std::move(body),
        };
    };
    services.setVideoStreamParams = [
        &controlPlane,
        &videoParamsCalls,
        &videoParamsPhase](const Json& params) {
        ++videoParamsCalls;
        Require(params.at("frameRate") == 15, "frameRate request was not preserved");
        videoParamsPhase.store(1);
        controlPlane.NotifyStatusChanged();
        return nearcast::control::ControlPlaneResult{
            nearcast::control::ControlStatus::success(),
            {
                {"accepted", true},
                {"state", "pending"},
                {"sessionId", "hid-session-1"},
                {"reconfigureId", "vr-1"},
                {"previousStreamId", 4097},
                {"sourceVideo", {
                    {"sessionId", "hid-session-1"},
                    {"desiredFrameRate", 15},
                    {"state", "closing"},
                    {"phase", "closing"},
                }},
            },
        };
    };
    services.setAirPlayName = [&controlPlane, &workerTrace, &renameCalls](const Json& params) {
        ++renameCalls;
        if (!params.contains("displayName")) {
            throw std::invalid_argument("missing displayName");
        }
        workerTrace.BeginHandler();
        controlPlane.QueueEvent(
            nearcast::control::kCastBackendChanged,
            {{"source", "setAirPlayName"}});
        controlPlane.NotifyStatusChanged();
        controlPlane.NotifyStatusChanged();
        controlPlane.NotifyStatusChanged();
        return nearcast::control::ControlPlaneResult{
            nearcast::control::ControlStatus::success(),
            {
                {"displayName", params.at("displayName")},
                {"publishState", "republished"},
            },
        };
    };
    return services;
}

} // namespace

int main()
{
    try {
        std::atomic<int> statusCalls{0};
        std::atomic<int> renameCalls{0};
        std::atomic<int> videoParamsCalls{0};
        std::atomic<int> videoParamsPhase{0};
        auto endpointState = std::make_shared<EndpointAdapterState>();
        axent::AxentHost host;
        axent::AxentHostOptions hostOptions;
        hostOptions.enable_mock_adapter = false;
        hostOptions.enable_axtp_adapter = true;
        hostOptions.axtp_adapter_factory = [endpointState](axent::AxtpAdapterConfig) {
            return std::make_unique<EndpointAdapter>(endpointState);
        };
        Require(host.start(hostOptions), "Endpoint AxentHost failed to start");
        nearcast::control::ControlPlane controlPlane;
        WorkerTrace workerTrace;

        const HRESULT started = controlPlane.Start(
            0,
            "127.0.0.1",
            MakeServices(
                controlPlane,
                host,
                endpointState,
                workerTrace,
                statusCalls,
                renameCalls,
                videoParamsCalls,
                videoParamsPhase));
        Require(SUCCEEDED(started), "ControlPlane failed to start");
        const std::uint16_t port = controlPlane.LocalPort();
        Require(port != 0, "ControlPlane did not expose its ephemeral port");

        std::string firstSid;
        {
            WebSocketProbe first(port);
            first.Start();
            RequireHello(first);

            first.Send(Request("", 1000, "cast.getStatus", Json::object()));
            const Json beforeIdentify = first.TakeMessage("pre-identify error");
            Require(IsSessionId(beforeIdentify.at("sid")), "Pre-identify error sid must be a string");
            RequireJson(
                beforeIdentify,
                ExpectedError(
                    beforeIdentify.at("sid").get<std::string>(),
                    1000,
                    nearcast::control::ControlStatus::from_protocol_code(0x0024),
                    "CONTROL_OPEN_REQUIRED"),
                "Pre-identify error");
            Require(statusCalls.load() == 0, "Pre-identify request reached the product handler");

            firstSid = Identify(first, 0x12345678U);

            first.Send(Request(
                firstSid,
                1001,
                "cast.getStatus",
                {{"includeSensitive", true}}));
            RequireJson(
                first.TakeMessage("successful response"),
                {
                    {"sid", firstSid},
                    {"op", 8},
                    {"d", {
                        {"id", 1001},
                        {"status", {{"ok", true}, {"code", 0}}},
                        {"result", {
                            {"receiver", {
                                {"role", "receiver"},
                                {"state", "ready"},
                                {"receiverPhase", "idle"},
                            }},
                            {"sampledAt", "2026-07-12T00:00:00Z"},
                        }},
                    }},
                },
                "Successful response");

            first.Send(Request(firstSid, 1002, "cast.setAirPlayName", Json::object()));
            RequireJson(
                first.TakeMessage("handler error"),
                ExpectedError(
                    firstSid,
                    1002,
                    nearcast::control::ControlStatus::invalid_argument(),
                    "INVALID_ARGUMENT"),
                "Handler error");

            first.Send(RoutedRequest(firstSid, 1006, "cast.getStatus", Json::object(),
                                     "client/a", "wrong/local-destination"));
            const Json wrongLocalDestination = first.TakeMessage("wrong local cast destination");
            Require(wrongLocalDestination.at("d").at("status").at("code") ==
                        nearcast::control::ControlStatus::invalid_argument().code,
                    "cast handler accepted a non-local destination");

            first.Send(RoutedRequest(firstSid, 1007, "cast.getStatus", Json::object(),
                                     "client/a", "installation/source"));
            const Json reversed = first.TakeMessage("reversed cast response");
            Require(reversed.contains("m"), "routed response omitted endpoint metadata");
            Require(reversed.at("m").at("src") == "installation/source" &&
                        reversed.at("m").at("dst") == "client/a",
                    "routed response did not reverse endpoint metadata");

            first.Send(Request(
                firstSid,
                1003,
                "cast.setAirPlayName",
                {{"displayName", "NearCast Room"}}));
            RequireJson(
                first.TakeMessage("handler response before event"),
                {
                    {"sid", firstSid},
                    {"op", 8},
                    {"d", {
                        {"id", 1003},
                        {"status", {{"ok", true}, {"code", 0}}},
                        {"result", {
                            {"displayName", "NearCast Room"},
                            {"publishState", "republished"},
                        }},
                    }},
                },
                "Handler response");
            RequireJson(
                first.TakeMessage("event after handler response"),
                {
                    {"sid", firstSid},
                    {"op", 6},
                    {"d", {
                        {"event", "cast.backendChanged"},
                        {"data", {{"source", "setAirPlayName"}}},
                    }},
                },
                "Handler event");
            workerTrace.RequireSerialized();

            first.Send(Request(
                firstSid,
                1014,
                "cast.setVideoStreamParams",
                {{"frameRate", 15}}));
            RequireJson(
                first.TakeMessage("video params pending response"),
                {
                    {"sid", firstSid},
                    {"op", 8},
                    {"d", {
                        {"id", 1014},
                        {"status", {{"ok", true}, {"code", 0}}},
                        {"result", {
                            {"accepted", true},
                            {"state", "pending"},
                            {"sessionId", "hid-session-1"},
                            {"reconfigureId", "vr-1"},
                            {"previousStreamId", 4097},
                            {"sourceVideo", {
                                {"sessionId", "hid-session-1"},
                                {"desiredFrameRate", 15},
                                {"state", "closing"},
                                {"phase", "closing"},
                            }},
                        }},
                    }},
                },
                "Video params pending response");
            const Json videoParamsEvent = first.TakeMessage("video params state event");
            Require(videoParamsEvent.at("sid") == firstSid,
                    "Video params event used the wrong sid");
            Require(videoParamsEvent.at("op") == 6,
                    "Video params event used the wrong op");
            const Json& videoParamsData = videoParamsEvent.at("d").at("data");
            Require(videoParamsEvent.at("d").at("event") == "cast.flowControlChanged",
                    "Video params emitted the wrong event");
            Require(videoParamsData.at("reason") == "videoStreamReconfigure",
                    "Video params event omitted its reason");
            Require(videoParamsData.at("reconfigureId") == "vr-1",
                    "Video params event omitted its operation id");
            Require(videoParamsData.at("sourceVideo").at("phase") == "closing",
                    "Video params event omitted its phase");
            Require(videoParamsData.at("state").at("sourceVideo").at("desiredFrameRate") == 15,
                    "Video params event omitted sourceVideo from flow state");

            first.Send(Request(firstSid, 1004, "cast.unknown", Json::object()));
            RequireJson(
                first.TakeMessage("unknown method error"),
                ExpectedError(
                    firstSid,
                    1004,
                    nearcast::control::ControlStatus::from_protocol_code(0x0036),
                    "RPC_METHOD_NOT_FOUND"),
                "Unknown method error");

            controlPlane.QueueEvent(
                nearcast::control::kCastSessionStarted,
                {
                    {"sessionId", "session-golden"},
                    {"receiverPhase", "rendering"},
                });
            RequireJson(
                first.TakeMessage("active event"),
                {
                    {"sid", firstSid},
                    {"op", 6},
                    {"d", {
                        {"event", "cast.sessionStarted"},
                        {"data", {
                            {"sessionId", "session-golden"},
                            {"receiverPhase", "rendering"},
                        }},
                    }},
                },
                "Active event");
            first.Stop();
        }

        WebSocketProbe reconnected(port);
        reconnected.Start();
        RequireHello(reconnected);
        const std::string secondSid = Identify(reconnected, 0x12345679U);
        Require(secondSid != firstSid, "Reconnect reused the previous generated sid");

        reconnected.Send(Request(
            secondSid,
            1005,
            "cast.getStatus",
            {{"includeSensitive", true}}));
        const Json reconnectedResponse = reconnected.TakeMessage("reconnected response");
        Require(reconnectedResponse.at("sid") == secondSid, "Reconnect response used a stale sid");
        Require(reconnectedResponse.at("op") == 8, "Reconnect response op changed");
        Require(reconnectedResponse.at("d").at("id") == 1005, "Reconnect response id changed");
        Require(reconnectedResponse.at("d").at("status") == Json({{"ok", true}, {"code", 0}}),
                "Reconnect response status changed");

        Require(statusCalls.load() == 7, "Unexpected getStatus handler call count");
        Require(renameCalls.load() == 2, "Unexpected setAirPlayName handler call count");
        Require(videoParamsCalls.load() == 1, "Unexpected setVideoStreamParams handler call count");

        WebSocketProbe passive(port);
        passive.Start();
        RequireHello(passive);
        Require(!reconnected.HasMessageFor(250ms),
                "Existing client received another client's Hello");
        const std::string sharedSid = Identify(passive, 0x1234567AU);
        Require(sharedSid == secondSid,
                "Additional client did not join the active shared sid");
        Require(!passive.HasMessageFor(250ms),
                "Identify produced more than one Identified response");
        Require(!reconnected.HasMessageFor(250ms),
                "Existing client received another client's Identified response");

        reconnected.Send(RoutedRequest(secondSid, 2000, "device.getInfo", Json::object(),
                                       "client/a", "endpoint/device-a"));
        Require(WaitForCalls(endpointState, 1), "A endpoint request was not captured");
        passive.Send(RoutedRequest(sharedSid, 2001, "device.getInfo", Json::object(),
                                   "client/b", "endpoint/device-b"));
        Require(WaitForCalls(endpointState, 2), "B endpoint request was not captured");
        const Json bResponse = passive.TakeMessage("B endpoint response");
        Require(bResponse.at("d").at("id") == 2001, "B response id changed");
        Require(bResponse.at("m").at("src") == "endpoint/device-b" &&
                    bResponse.at("m").at("dst") == "client/b",
                "B response metadata did not reverse");
        Require(!reconnected.HasMessageFor(250ms),
                "A deferred response leaked to another client");
        std::shared_ptr<axent::ControlOperationSource> blockedA;
        {
            std::lock_guard<std::mutex> lock(endpointState->mutex);
            blockedA = endpointState->blockedA;
        }
        Require(blockedA != nullptr, "A request was not held for deferred completion");
        Require(blockedA->complete({axent::ControlStatus::Ok, {{"deviceId", "device-a"}}}),
                "A deferred completion failed");
        const Json aResponse = reconnected.TakeMessage("A endpoint response");
        Require(aResponse.at("d").at("id") == 2000, "A response id changed");
        Require(aResponse.at("m").at("src") == "endpoint/device-a" &&
                    aResponse.at("m").at("dst") == "client/a",
                "A response metadata did not reverse");

        reconnected.Send(Request(secondSid, 2002, "device.getInfo", Json::object()));
        const Json metadataFree = reconnected.TakeMessage("metadata-free endpoint response");
        Require(metadataFree.at("d").at("id") == 2002,
                "metadata-free response id changed");
        {
            std::lock_guard<std::mutex> lock(endpointState->mutex);
            Require(endpointState->calls.back().source == "installation/source" &&
                        endpointState->calls.back().destination == "endpoint/device-a" &&
                        endpointState->calls.back().method == "device.getInfo",
                    "metadata-free request did not use selected endpoint/source");
        }

        controlPlane.QueueEvent(
            nearcast::control::kCastSessionIncoming,
            {{"broadcast", true}});
        const Json expectedBroadcast = {
            {"sid", sharedSid},
            {"op", 6},
            {"d", {
                {"event", "cast.sessionIncoming"},
                {"data", {{"broadcast", true}}},
            }},
        };
        RequireJson(reconnected.TakeMessage("first broadcast event"), expectedBroadcast, "First broadcast event");
        RequireJson(passive.TakeMessage("second broadcast event"), expectedBroadcast, "Second broadcast event");

        controlPlane.Stop();
        host.stop();
        Require(controlPlane.LocalPort() == 0, "ControlPlane retained a local port after Stop");
        reconnected.WaitForClose();
        passive.WaitForClose();

        const int callsAfterStop = statusCalls.load();
        controlPlane.NotifyStatusChanged();
        controlPlane.QueueEvent(
            nearcast::control::kCastSessionStopped,
            {{"receiverPhase", "idle"}});
        Require(statusCalls.load() == callsAfterStop, "Stop allowed a status callback to escape");
        controlPlane.Stop();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ControlPlane WebSocket characterization failed: " << error.what() << '\n';
        return 1;
    }
}
