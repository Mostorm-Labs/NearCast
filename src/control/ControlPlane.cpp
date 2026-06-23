#include "control/ControlPlane.h"

#include "Log.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <stdexcept>
#include <thread>
#include <utility>

#include "core/runtime/endpoint/axtp_endpoint.hpp"
#include "json_rpc/websocket_json_rpc_adapter.hpp"
#include "transports/websocket/ix/websocket_transport.hpp"

namespace nearcast::control {
namespace {

using JsonHandler = std::function<ControlPlaneResult(const nlohmann::json&)>;

std::string NowIsoUtc()
{
    const auto now = std::chrono::system_clock::now();
    const std::time_t time = std::chrono::system_clock::to_time_t(now);
    std::tm utc = {};
    gmtime_s(&utc, &time);
    char buffer[32] = {};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return buffer;
}

axtp::Bytes BytesFromJson(const nlohmann::json& value)
{
    const auto text = value.dump();
    return axtp::Bytes(text.begin(), text.end());
}

nlohmann::json JsonFromBytes(const axtp::Bytes& bytes)
{
    if (bytes.empty()) {
        return nlohmann::json::object();
    }
    try {
        const std::string text(bytes.begin(), bytes.end());
        auto parsed = nlohmann::json::parse(text);
        return parsed.is_object() ? parsed : nlohmann::json::object();
    } catch (const std::exception&) {
        return nlohmann::json::object();
    }
}

void RegisterMethodName(axtp::BasicBroker<>& broker, std::uint32_t methodId, std::string_view methodName)
{
    broker.registry().addMethod(methodId, std::string(methodName));
}

void RegisterJson(axtp::BasicBroker<>& broker,
                  std::uint32_t methodId,
                  std::string_view methodName,
                  JsonHandler handler)
{
    RegisterMethodName(broker, methodId, methodName);
    broker.registerRawMethod(
        methodId,
        [handler = std::move(handler)](const axtp::RpcContext&, const axtp::RpcRequestView& request) {
            ControlPlaneResult result;
            try {
                result = handler(JsonFromBytes(request.body));
            } catch (const std::invalid_argument&) {
                result.statusCode = axtp::ErrorCode::InvalidArgument;
            } catch (const std::exception&) {
                result.statusCode = axtp::ErrorCode::InternalError;
            }

            axtp::RpcResponseData response;
            response.encoding = axtp::RpcEncoding::Json;
            response.overrideEncoding = true;
            response.statusCode = result.statusCode;
            response.overrideStatus = true;
            response.body = BytesFromJson(result.body.is_null() ? nlohmann::json::object() : result.body);
            return response;
        });
}

ControlPlaneResult Unsupported(std::string_view capability)
{
    return {
        axtp::ErrorCode::Success,
        {
            {"supported", false},
            {"reason", "unsupported"},
            {"capability", std::string(capability)},
        },
    };
}

bool IncludeSensitive(const nlohmann::json& params)
{
    return params.value("includeSensitive", false);
}

} // namespace

void RegisterControlPlaneMethods(axtp::BasicBroker<>& broker, ControlPlaneServices services)
{
    RegisterJson(
        broker,
        kCastGetStatus,
        "cast.getStatus",
        [services](const nlohmann::json& params) {
            if (!services.getStatus) {
                return ControlPlaneResult{axtp::ErrorCode::Unavailable, nlohmann::json::object()};
            }
            return ControlPlaneResult{axtp::ErrorCode::Success, services.getStatus(IncludeSensitive(params))};
        });

    RegisterJson(
        broker,
        kCastGetPinCodeConfig,
        "cast.getPinCodeConfig",
        [services](const nlohmann::json& params) {
            if (!services.getPinCodeConfig) {
                return ControlPlaneResult{axtp::ErrorCode::Unavailable, nlohmann::json::object()};
            }
            return ControlPlaneResult{axtp::ErrorCode::Success, services.getPinCodeConfig(IncludeSensitive(params))};
        });

    RegisterJson(
        broker,
        kCastSetAirPlayName,
        "cast.setAirPlayName",
        [services](const nlohmann::json& params) {
            return services.setAirPlayName ? services.setAirPlayName(params) : Unsupported("airplay.name");
        });

    RegisterJson(
        broker,
        kCastSubscribeEvents,
        "cast.subscribeEvents",
        [](const nlohmann::json&) {
            return ControlPlaneResult{
                axtp::ErrorCode::Success,
                {
                    {"accepted", true},
                    {"mode", "broadcast-all"},
                    {"events", nlohmann::json::array({"cast.statusChanged"})},
                },
            };
        });

    RegisterJson(
        broker,
        kCastGetFlowControlState,
        "cast.getFlowControlState",
        [services](const nlohmann::json& params) {
            return services.getFlowControlState ? services.getFlowControlState(params) : Unsupported("flowControl");
        });

    RegisterJson(
        broker,
        kCastRequestKeyFrame,
        "cast.requestKeyFrame",
        [services](const nlohmann::json& params) {
            return services.requestKeyFrame ? services.requestKeyFrame(params) : Unsupported("requestKeyFrame");
        });

    RegisterJson(
        broker,
        kCastStopSession,
        "cast.stopSession",
        [services](const nlohmann::json& params) {
            return services.stopSession ? services.stopSession(params) : Unsupported("stopSession");
        });

    RegisterJson(
        broker,
        kCastSetRenderFps,
        "cast.setRenderFps",
        [](const nlohmann::json&) {
            return Unsupported("setRenderFps");
        });

    RegisterJson(
        broker,
        kCastSetFlowPolicy,
        "cast.setFlowPolicy",
        [](const nlohmann::json&) {
            return Unsupported("setFlowPolicy");
        });
}

struct ControlPlane::Impl {
    HRESULT Start(std::uint16_t requestedPort, ControlPlaneServices nextServices)
    {
        if (running.load()) {
            return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        }

        services = std::move(nextServices);
        broker = std::make_unique<axtp::BasicBroker<>>();
        RegisterControlPlaneMethods(*broker, services);

        transport = std::make_unique<axtp::WebSocketTransport>(requestedPort, "127.0.0.1");
        endpoint = std::make_unique<axtp::AxtpEndpoint<axtp::BasicBroker<>>>(*broker);
        endpoint->attachTransport(*transport);
        adapter = std::make_unique<axtp::WebSocketJsonRpcAdapter>(*endpoint, *transport);
        transport->bind(*adapter);
        transport->open();

        if (transport->localPort() == 0) {
            Log::Write(L"Cast ControlPlane WebSocket failed to listen on ws://127.0.0.1:%u/; casting receivers continue.",
                static_cast<unsigned int>(requestedPort));
            adapter.reset();
            endpoint.reset();
            transport.reset();
            broker.reset();
            return S_OK;
        }

        running.store(true);
        worker = std::thread([this]() { Run(); });
        Log::Write(L"Cast ControlPlane WebSocket listening on ws://127.0.0.1:%u/",
            static_cast<unsigned int>(transport->localPort()));
        return S_OK;
    }

    void Stop()
    {
        if (!running.exchange(false)) {
            return;
        }
        if (worker.joinable()) {
            worker.join();
        }
        if (transport) {
            transport->close();
        }
        adapter.reset();
        endpoint.reset();
        broker.reset();
        transport.reset();
        Log::Write(L"Cast ControlPlane WebSocket stopped.");
    }

    void NotifyStatusChanged()
    {
        if (running.load()) {
            pendingStatusChanged.store(true);
        }
    }

    std::uint16_t LocalPort() const
    {
        return transport ? transport->localPort() : 0;
    }

    void Run()
    {
        while (running.load()) {
            if (adapter && transport) {
                adapter->poll(*transport);
            }
            if (pendingStatusChanged.exchange(false)) {
                SendStatusChanged();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    void SendStatusChanged()
    {
        if (!adapter || !services.getStatus) {
            return;
        }

        nlohmann::json data = {
            {"changedSections", nlohmann::json::array({
                "receiver",
                "session",
                "pinCode",
                "audio",
                "window",
                "backend",
                "flowControl",
            })},
            {"status", services.getStatus(false)},
            {"sampledAt", NowIsoUtc()},
        };

        axtp::RpcPayload event;
        event.encoding = axtp::RpcEncoding::Json;
        event.op = axtp::RpcOp::Event;
        event.methodOrEventId = kCastStatusChanged;
        event.bodyEncoding = axtp::RpcBodyEncoding::None;
        event.meta.sourceProtocol = axtp::SourceProtocol::JsonRpc;
        event.meta.jsonMethodOrEventName = "cast.statusChanged";
        event.body = BytesFromJson(data);
        adapter->sendEvent(std::move(event));
    }

    ControlPlaneServices services;
    std::unique_ptr<axtp::BasicBroker<>> broker;
    std::unique_ptr<axtp::WebSocketTransport> transport;
    std::unique_ptr<axtp::AxtpEndpoint<axtp::BasicBroker<>>> endpoint;
    std::unique_ptr<axtp::WebSocketJsonRpcAdapter> adapter;
    std::thread worker;
    std::atomic_bool running{false};
    std::atomic_bool pendingStatusChanged{false};
};

ControlPlane::ControlPlane()
    : impl_(std::make_unique<Impl>())
{
}

ControlPlane::~ControlPlane()
{
    Stop();
}

HRESULT ControlPlane::Start(std::uint16_t port, ControlPlaneServices services)
{
    return impl_->Start(port, std::move(services));
}

void ControlPlane::Stop()
{
    impl_->Stop();
}

void ControlPlane::NotifyStatusChanged()
{
    impl_->NotifyStatusChanged();
}

std::uint16_t ControlPlane::LocalPort() const
{
    return impl_->LocalPort();
}

} // namespace nearcast::control
