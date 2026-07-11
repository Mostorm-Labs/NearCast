#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include "control/ControlPlane.h"

#include "Log.h"

#include <atomic>
#include <chrono>
#include <ctime>
#include <deque>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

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

std::vector<std::string> LocalLanIpv4Addresses()
{
    constexpr ULONG kFlags = GAA_FLAG_SKIP_ANYCAST |
        GAA_FLAG_SKIP_MULTICAST |
        GAA_FLAG_SKIP_DNS_SERVER |
        GAA_FLAG_SKIP_FRIENDLY_NAME;

    ULONG bufferSize = 15 * 1024;
    std::vector<unsigned char> buffer(bufferSize);
    IP_ADAPTER_ADDRESSES* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    ULONG result = GetAdaptersAddresses(AF_INET, kFlags, nullptr, adapters, &bufferSize);
    if (result == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(bufferSize);
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        result = GetAdaptersAddresses(AF_INET, kFlags, nullptr, adapters, &bufferSize);
    }
    if (result != NO_ERROR) {
        return {};
    }

    std::vector<std::string> addresses;
    for (auto* adapter = adapters; adapter != nullptr; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp ||
            adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK ||
            adapter->FirstUnicastAddress == nullptr) {
            continue;
        }

        for (auto* unicast = adapter->FirstUnicastAddress; unicast != nullptr; unicast = unicast->Next) {
            const auto* socketAddress = unicast->Address.lpSockaddr;
            if (socketAddress == nullptr || socketAddress->sa_family != AF_INET) {
                continue;
            }

            const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(socketAddress);
            const auto raw = ntohl(ipv4->sin_addr.s_addr);
            const unsigned int firstOctet = (raw >> 24) & 0xFF;
            const unsigned int secondOctet = (raw >> 16) & 0xFF;
            if (firstOctet == 0 ||
                firstOctet == 127 ||
                firstOctet >= 224 ||
                (firstOctet == 169 && secondOctet == 254)) {
                continue;
            }

            std::ostringstream text;
            text << ((raw >> 24) & 0xFF) << '.'
                << ((raw >> 16) & 0xFF) << '.'
                << ((raw >> 8) & 0xFF) << '.'
                << (raw & 0xFF);
            addresses.push_back(text.str());
        }
    }
    return addresses;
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

ControlPlaneResult ErrorResult(axtp::ErrorCode code)
{
    return {code, nlohmann::json::object()};
}

bool IncludeSensitive(const nlohmann::json& params)
{
    return params.value("includeSensitive", false);
}

nlohmann::json WithIncludeSensitive(const nlohmann::json& params, bool includeSensitive)
{
    nlohmann::json next = params.is_object() ? params : nlohmann::json::object();
    next["includeSensitive"] = includeSensitive;
    return next;
}

void RegisterService(axtp::BasicBroker<>& broker,
                     std::uint32_t methodId,
                     std::string_view methodName,
                     std::function<ControlPlaneResult(const nlohmann::json&)> service)
{
    RegisterJson(
        broker,
        methodId,
        methodName,
        [service = std::move(service)](const nlohmann::json& params) {
            return service ? service(params) : ErrorResult(axtp::ErrorCode::Unavailable);
        });
}

nlohmann::json Section(const nlohmann::json& status, const char* key)
{
    if (!status.is_object()) {
        return nlohmann::json::object();
    }
    const auto it = status.find(key);
    return it != status.end() && it->is_object() ? *it : nlohmann::json::object();
}

std::string JsonString(const nlohmann::json& value, const char* key, std::string fallback)
{
    if (value.is_object()) {
        const auto it = value.find(key);
        if (it != value.end() && it->is_string()) {
            return it->get<std::string>();
        }
    }
    return fallback;
}

bool JsonBool(const nlohmann::json& value, const char* key, bool fallback)
{
    if (value.is_object()) {
        const auto it = value.find(key);
        if (it != value.end() && it->is_boolean()) {
            return it->get<bool>();
        }
    }
    return fallback;
}

nlohmann::json ChangedFields(const nlohmann::json& before,
                             const nlohmann::json& after,
                             std::initializer_list<const char*> fields)
{
    nlohmann::json changed = nlohmann::json::array();
    for (const char* field : fields) {
        const auto oldIt = before.is_object() ? before.find(field) : before.end();
        const auto newIt = after.is_object() ? after.find(field) : after.end();
        const bool oldHas = before.is_object() && oldIt != before.end();
        const bool newHas = after.is_object() && newIt != after.end();
        if (oldHas != newHas || (newHas && *oldIt != *newIt)) {
            changed.push_back(field);
        }
    }
    if (changed.empty() && before != after) {
        changed.push_back("state");
    }
    return changed;
}

nlohmann::json ComparableFields(const nlohmann::json& value, std::initializer_list<const char*> fields)
{
    if (!value.is_object()) {
        return nlohmann::json::object();
    }

    nlohmann::json comparable = nlohmann::json::object();
    for (const char* field : fields) {
        const auto it = value.find(field);
        if (it != value.end()) {
            comparable[field] = *it;
        }
    }
    return comparable;
}

bool SessionIsCasting(const nlohmann::json& session)
{
    const std::string phase = JsonString(session, "receiverPhase", "");
    const std::string state = JsonString(session, "sessionState", "");
    return phase == "rendering" || state == "casting";
}

std::string ReceiverPhase(const nlohmann::json& status, const nlohmann::json& session)
{
    const std::string phase = JsonString(session, "receiverPhase", "");
    if (!phase.empty()) {
        return phase;
    }
    return JsonString(Section(status, "receiver"), "receiverPhase", "idle");
}

bool PinCodeIsRequired(const nlohmann::json& pinCode)
{
    if (JsonBool(pinCode, "visible", false)) {
        return true;
    }
    return JsonString(pinCode, "visibility", "") == "visible";
}

nlohmann::json PinCodeChangeComparable(const nlohmann::json& pinCode)
{
    return ComparableFields(pinCode, {"enabled", "supported", "protocol", "required", "mode", "hasPinCode", "source", "pinCode"});
}

nlohmann::json PinCodeRequiredEventData(const nlohmann::json& status,
                                        const nlohmann::json& pinCode,
                                        const std::string& timestamp)
{
    nlohmann::json data = {
        {"config", pinCode},
        {"sampledAt", timestamp},
        {"requestedAt", timestamp},
        {"visibility", JsonBool(pinCode, "visible", false) ? "both" : "hidden"},
        {"redactionRequired", true},
    };

    const std::string pin = JsonString(pinCode, "pinCode", "");
    if (!pin.empty()) {
        data["pinCode"] = pin;
    }

    const nlohmann::json session = Section(status, "session");
    const std::string sessionId = JsonString(session, "sessionId", "");
    if (!sessionId.empty()) {
        data["sessionId"] = sessionId;
    }

    const std::string protocol = JsonString(session, "protocol", "");
    if (!protocol.empty()) {
        data["source"] = {{"protocol", protocol}};
    }

    return data;
}

nlohmann::json PinCodeChangedEventData(const nlohmann::json& previous,
                                       const nlohmann::json& current,
                                       const std::string& timestamp)
{
    nlohmann::json data = {
        {"changedFields", ChangedFields(previous, current, {"enabled", "supported", "required", "mode", "hasPinCode", "pinCode"})},
        {"config", current},
        {"updatedAt", timestamp},
        {"redactionRequired", true},
    };

    const std::string pin = JsonString(current, "pinCode", "");
    if (!pin.empty()) {
        data["pinCode"] = pin;
    }

    return data;
}

} // namespace

void RegisterControlPlaneMethods(axtp::BasicBroker<>& broker, ControlPlaneServices services)
{
    RegisterService(broker, kCastGetSession, "cast.getSession", services.getSession);
    RegisterService(broker, kCastStopSession, "cast.stopSession", services.stopSession);
    RegisterService(broker, kCastGetAirPlayName, "cast.getAirPlayName", services.getAirPlayName);
    RegisterService(broker, kCastSetAirPlayName, "cast.setAirPlayName", services.setAirPlayName);
    RegisterService(broker, kCastGetAudio, "cast.getAudio", services.getAudio);
    RegisterService(broker, kCastSetAudio, "cast.setAudio", services.setAudio);
    RegisterService(broker, kCastSetMuted, "cast.setMuted", services.setMuted);
    RegisterService(broker, kCastSetAudioDelay, "cast.setAudioDelay", services.setAudioDelay);
    RegisterService(broker, kCastGetPinCodeConfig, "cast.getPinCodeConfig", services.getPinCodeConfig);
    RegisterService(broker, kCastSetPinCodeConfig, "cast.setPinCodeConfig", services.setPinCodeConfig);
    RegisterService(broker, kCastSetPinCode, "cast.setPinCode", services.setPinCode);
    RegisterService(broker, kCastGetWindowState, "cast.getWindowState", services.getWindowState);
    RegisterService(broker, kCastSetWindowState, "cast.setWindowState", services.setWindowState);
    RegisterService(broker, kCastGetBackendStatus, "cast.getBackendStatus", services.getBackendStatus);
    RegisterService(broker, kCastRestartBackend, "cast.restartBackend", services.restartBackend);
    RegisterService(broker, kCastGetFlowControlState, "cast.getFlowControlState", services.getFlowControlState);
    RegisterService(broker, kCastSetRenderFps, "cast.setRenderFps", services.setRenderFps);
    RegisterService(broker, kCastSetFlowPolicy, "cast.setFlowPolicy", services.setFlowPolicy);
    RegisterService(broker, kCastGetStatus, "cast.getStatus", services.getStatus);

    RegisterJson(
        broker,
        kCastSubscribeEvents,
        "cast.subscribeEvents",
        [](const nlohmann::json&) {
            return ControlPlaneResult{
                axtp::ErrorCode::Success,
                {
                    {"accepted", true},
                    {"mode", "identify-eventMasks"},
                    {"legacy", true},
                    {"events", nlohmann::json::array({
                        "cast.sessionIncoming",
                        "cast.sessionStateChanged",
                        "cast.sessionStarted",
                        "cast.sessionStopped",
                        "cast.sessionFailed",
                        "cast.audioChanged",
                        "cast.pinCodeChanged",
                        "cast.pinCodeRequired",
                        "cast.pinCodeAuthFailed",
                        "cast.windowChanged",
                        "cast.backendChanged",
                        "cast.flowControlChanged",
                    })},
                },
            };
        });
}

struct ControlPlane::Impl {
    struct PendingEvent {
        std::uint32_t eventId = 0;
        nlohmann::json data = nlohmann::json::object();
    };

    HRESULT Start(std::uint16_t requestedPort, std::string requestedAddress, ControlPlaneServices nextServices)
    {
        if (running.load()) {
            return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        }
        if (requestedAddress.empty()) {
            requestedAddress = "127.0.0.1";
        }

        bindAddress = std::move(requestedAddress);
        services = std::move(nextServices);
        broker = std::make_unique<axtp::BasicBroker<>>();
        RegisterControlPlaneMethods(*broker, services);

        transport = std::make_unique<axtp::WebSocketTransport>(requestedPort, bindAddress.c_str());
        endpoint = std::make_unique<axtp::AxtpEndpoint<axtp::BasicBroker<>>>(*broker);
        endpoint->attachTransport(*transport);
        adapter = std::make_unique<axtp::WebSocketJsonRpcAdapter>(*endpoint, *transport);
        transport->bind(*adapter);
        transport->open();

        if (transport->localPort() == 0) {
            Log::Write(Log::LogLevel::Warn, Log::LogCategory::Control, L"Cast ControlPlane WebSocket failed to listen on requested address; port=%u. Casting receivers continue.",
                static_cast<unsigned int>(requestedPort));
            adapter.reset();
            endpoint.reset();
            transport.reset();
            broker.reset();
            return S_OK;
        }

        running.store(true);
        worker = std::thread([this]() { Run(); });
        Log::Write(Log::LogLevel::Info, Log::LogCategory::Control, L"Cast ControlPlane WebSocket listening on ws://%S:%u/",
            bindAddress.c_str(),
            static_cast<unsigned int>(transport->localPort()));
        if (bindAddress == "0.0.0.0") {
            const auto lanAddresses = LocalLanIpv4Addresses();
            if (lanAddresses.empty()) {
                Log::Write(Log::LogLevel::Warn, Log::LogCategory::Control, L"Cast ControlPlane LAN debugging is enabled, but no active LAN IPv4 address was found.");
            } else {
                for (const auto& address : lanAddresses) {
                    Log::Write(Log::LogLevel::Info, Log::LogCategory::Control, L"Cast ControlPlane LAN debug URL: ws://%S:%u/",
                        address.c_str(),
                        static_cast<unsigned int>(transport->localPort()));
                }
            }
        }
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
        Log::Write(Log::LogLevel::Info, Log::LogCategory::Control, L"Cast ControlPlane WebSocket stopped.");
    }

    void NotifyStatusChanged()
    {
        if (running.load()) {
            pendingStatusChanged.store(true);
        }
    }

    void QueueEvent(std::uint32_t eventId, nlohmann::json data)
    {
        if (!running.load()) {
            return;
        }
        if (eventId == kCastPinCodeRequired || eventId == kCastPinCodeChanged) {
            suppressNextStatusPinEvent.store(true);
            Log::Write(Log::LogLevel::Info, Log::LogCategory::Control, L"Cast ControlPlane queued direct PIN event id=0x%04X.",
                static_cast<unsigned int>(eventId));
        }
        if (eventId == kCastSessionStarted || eventId == kCastSessionStopped) {
            suppressNextStatusSessionEvent.store(eventId);
            Log::Write(Log::LogLevel::Info, Log::LogCategory::Control, L"Cast ControlPlane queued direct session event id=0x%04X.",
                static_cast<unsigned int>(eventId));
        }
        {
            std::lock_guard<std::mutex> lock(eventMutex);
            pendingEvents.push_back(PendingEvent{eventId, std::move(data)});
        }
        pendingDirectEvent.store(true);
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
            if (pendingDirectEvent.exchange(false)) {
                SendQueuedEvents();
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

        const ControlPlaneResult result = services.getStatus(WithIncludeSensitive(nlohmann::json::object(), false));
        if (result.statusCode != axtp::ErrorCode::Success || !result.body.is_object()) {
            return;
        }

        nlohmann::json sensitiveStatus = result.body;
        const ControlPlaneResult sensitiveResult = services.getStatus(WithIncludeSensitive(nlohmann::json::object(), true));
        if (sensitiveResult.statusCode == axtp::ErrorCode::Success && sensitiveResult.body.is_object()) {
            sensitiveStatus = sensitiveResult.body;
        }

        SendFeatureEvents(result.body, sensitiveStatus);
        lastStatus = result.body;
        lastSensitiveStatus = std::move(sensitiveStatus);
    }

    void SendEvent(std::uint32_t eventId, nlohmann::json data)
    {
        axtp::RpcPayload event;
        event.encoding = axtp::RpcEncoding::Json;
        event.op = axtp::RpcOp::Event;
        event.methodOrEventId = eventId;
        event.bodyEncoding = axtp::RpcBodyEncoding::None;
        event.meta.sourceProtocol = axtp::SourceProtocol::JsonRpc;
        event.body = BytesFromJson(std::move(data));
        adapter->sendEvent(std::move(event));
    }

    void SendQueuedEvents()
    {
        if (!adapter) {
            return;
        }

        std::deque<PendingEvent> events;
        {
            std::lock_guard<std::mutex> lock(eventMutex);
            events.swap(pendingEvents);
        }
        for (auto& event : events) {
            SendEvent(event.eventId, std::move(event.data));
        }
    }

    void SendSessionEvent(const nlohmann::json& status,
                          const nlohmann::json& previous,
                          const nlohmann::json& current,
                          std::uint32_t suppressEventId = 0)
    {
        const bool hadPrevious = previous.is_object() && !previous.empty();
        const bool wasCasting = hadPrevious && SessionIsCasting(previous);
        const bool isCasting = SessionIsCasting(current);
        const std::string phase = ReceiverPhase(status, current);

        nlohmann::json data = current.is_object() ? current : nlohmann::json::object();
        data["receiverPhase"] = phase;
        if (isCasting && !wasCasting) {
            if (!data.contains("sessionId") || data["sessionId"].is_null()) {
                data["sessionId"] = "current";
            }
            if (suppressEventId == kCastSessionStarted) {
                return;
            }
            SendEvent(kCastSessionStarted, std::move(data));
            return;
        }
        if (!isCasting && wasCasting) {
            if (suppressEventId == kCastSessionStopped) {
                return;
            }
            SendEvent(kCastSessionStopped, nlohmann::json{{"receiverPhase", phase}});
            return;
        }
        if (JsonString(current, "sessionState", "") == "failed" || phase == "failed") {
            SendEvent(kCastSessionFailed, std::move(data));
            return;
        }
        SendEvent(kCastSessionStateChanged, std::move(data));
    }

    void SendFeatureEvents(const nlohmann::json& status, const nlohmann::json& sensitiveStatus)
    {
        const bool firstSnapshot = !lastStatus.is_object() || lastStatus.empty();
        const nlohmann::json previousSession = Section(lastStatus, "session");
        const nlohmann::json currentSession = Section(status, "session");
        const nlohmann::json previousPin = Section(lastSensitiveStatus, "pinCode");
        const nlohmann::json currentPin = Section(sensitiveStatus, "pinCode");
        const nlohmann::json previousAudio = Section(lastStatus, "audio");
        const nlohmann::json currentAudio = Section(status, "audio");
        const nlohmann::json previousWindow = Section(lastStatus, "window");
        const nlohmann::json currentWindow = Section(status, "window");
        const nlohmann::json previousBackend = Section(lastStatus, "backend");
        const nlohmann::json currentBackend = Section(status, "backend");
        const nlohmann::json previousFlow = Section(lastStatus, "flowControl");
        const nlohmann::json currentFlow = Section(status, "flowControl");
        const bool activeProtocolChanged =
            JsonString(lastStatus, "activeProtocol", "") != JsonString(status, "activeProtocol", "");

        if (firstSnapshot) {
            return;
        }

        const bool wasPinRequired = PinCodeIsRequired(previousPin);
        const bool isPinRequired = PinCodeIsRequired(currentPin);
        if (previousSession != currentSession && !(isPinRequired && !SessionIsCasting(currentSession))) {
            SendSessionEvent(
                status,
                previousSession,
                currentSession,
                suppressNextStatusSessionEvent.exchange(0));
        }

        const bool pinChanged = PinCodeChangeComparable(previousPin) != PinCodeChangeComparable(currentPin);
        const std::string timestamp = JsonString(status, "sampledAt", NowIsoUtc());
        const bool suppressStatusPinEvent = suppressNextStatusPinEvent.exchange(false);
        const bool sentPinRequired = isPinRequired && (!wasPinRequired || pinChanged);
        if (sentPinRequired && !suppressStatusPinEvent) {
            SendEvent(kCastPinCodeRequired, PinCodeRequiredEventData(sensitiveStatus, currentPin, timestamp));
        }
        if (pinChanged && !sentPinRequired && !suppressStatusPinEvent) {
            SendEvent(kCastPinCodeChanged, PinCodeChangedEventData(previousPin, currentPin, timestamp));
        }
        if (!activeProtocolChanged &&
            ComparableFields(previousAudio, {"enabled", "muted", "effectivePlayback", "audioDelayMs"}) !=
                ComparableFields(currentAudio, {"enabled", "muted", "effectivePlayback", "audioDelayMs"})) {
            SendEvent(
                kCastAudioChanged,
                {
                    {"changedFields", ChangedFields(previousAudio, currentAudio, {"enabled", "muted", "effectivePlayback", "audioDelayMs"})},
                    {"state", currentAudio},
                });
        }
        if (!activeProtocolChanged &&
            ComparableFields(previousWindow, {"hasWindow", "visible", "mode", "fullscreen", "alwaysOnTop"}) !=
                ComparableFields(currentWindow, {"hasWindow", "visible", "mode", "fullscreen", "alwaysOnTop"})) {
            SendEvent(
                kCastWindowChanged,
                {
                    {"changedFields", ChangedFields(previousWindow, currentWindow, {"hasWindow", "visible", "mode", "fullscreen", "alwaysOnTop"})},
                    {"state", currentWindow},
                });
        }
        if (!activeProtocolChanged &&
            ComparableFields(previousBackend, {"backendType", "state", "discoverable", "restartInProgress", "connected", "displayName"}) !=
                ComparableFields(currentBackend, {"backendType", "state", "discoverable", "restartInProgress", "connected", "displayName"})) {
            SendEvent(
                kCastBackendChanged,
                {
                    {"changedFields", ChangedFields(previousBackend, currentBackend, {"backendType", "state", "discoverable", "restartInProgress"})},
                    {"state", currentBackend},
                });
        }
        if (!activeProtocolChanged &&
            ComparableFields(previousFlow, {"targetRenderFps", "dropMode", "lateFrameThresholdMs", "overlayEnabled", "mode", "maxQueueLatencyMs", "videoQueueLimitFrames"}) !=
                ComparableFields(currentFlow, {"targetRenderFps", "dropMode", "lateFrameThresholdMs", "overlayEnabled", "mode", "maxQueueLatencyMs", "videoQueueLimitFrames"})) {
            SendEvent(
                kCastFlowControlChanged,
                {
                    {"changedFields", ChangedFields(previousFlow, currentFlow, {"targetRenderFps", "dropMode", "videoQueueFrames", "lateFrameThresholdMs", "overlayEnabled"})},
                    {"state", currentFlow},
                });
        }
    }

    ControlPlaneServices services;
    std::unique_ptr<axtp::BasicBroker<>> broker;
    std::unique_ptr<axtp::WebSocketTransport> transport;
    std::unique_ptr<axtp::AxtpEndpoint<axtp::BasicBroker<>>> endpoint;
    std::unique_ptr<axtp::WebSocketJsonRpcAdapter> adapter;
    std::string bindAddress = "127.0.0.1";
    std::thread worker;
    std::atomic_bool running{false};
    std::atomic_bool pendingStatusChanged{false};
    std::atomic_bool pendingDirectEvent{false};
    std::atomic_bool suppressNextStatusPinEvent{false};
    std::atomic<std::uint32_t> suppressNextStatusSessionEvent{0};
    std::mutex eventMutex;
    std::deque<PendingEvent> pendingEvents;
    nlohmann::json lastStatus = nlohmann::json::object();
    nlohmann::json lastSensitiveStatus = nlohmann::json::object();
};

ControlPlane::ControlPlane()
    : impl_(std::make_unique<Impl>())
{
}

ControlPlane::~ControlPlane()
{
    Stop();
}

HRESULT ControlPlane::Start(std::uint16_t port, std::string bindAddress, ControlPlaneServices services)
{
    return impl_->Start(port, std::move(bindAddress), std::move(services));
}

void ControlPlane::Stop()
{
    impl_->Stop();
}

void ControlPlane::NotifyStatusChanged()
{
    impl_->NotifyStatusChanged();
}

void ControlPlane::QueueEvent(std::uint32_t eventId, nlohmann::json data)
{
    impl_->QueueEvent(eventId, std::move(data));
}

std::uint16_t ControlPlane::LocalPort() const
{
    return impl_->LocalPort();
}

} // namespace nearcast::control
