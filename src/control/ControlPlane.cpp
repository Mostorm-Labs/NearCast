#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include "control/ControlPlane.h"

#include "Log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <stdexcept>
#include <utility>
#include <vector>

#include "axent/control/axtp_control_endpoint.hpp"
#include "control/UnifiedControlService.h"
#include "axent/host/axent_host.hpp"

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

axent::control::ControlRoute ToAxentRoute(const ControlRouteDefinition& route)
{
    return {
        route.protocolId,
        std::string(route.name),
        route.allowPrivate,
    };
}

const ControlRouteDefinition* FindEventRoute(std::uint32_t eventId)
{
    const auto found = std::find_if(
        kControlPlaneEventRoutes.begin(),
        kControlPlaneEventRoutes.end(),
        [eventId](const ControlRouteDefinition& route) {
            return route.protocolId.has_value() && *route.protocolId == eventId;
        });
    return found != kControlPlaneEventRoutes.end() ? &*found : nullptr;
}

ControlPlaneMethodBinding BindService(
    ControlRouteDefinition route,
    JsonHandler service,
    std::function<std::string()> sourceEndpoint)
{
    return {
        route,
        [service = std::move(service), sourceEndpoint = std::move(sourceEndpoint)](const axent::control::ControlRequest& request) {
            if(!request.params.is_object())return ControlPlaneResult{ControlStatus::invalid_argument(),nlohmann::json::object()};
            if (!request.destination_endpoint_id.empty()) {
                const std::string expected = sourceEndpoint ? sourceEndpoint() : std::string{};
                if (expected.empty() || request.destination_endpoint_id != expected) {
                    return ControlPlaneResult{
                        ControlStatus::invalid_argument(),
                        nlohmann::json::object(),
                    };
                }
            }
            if (!service) {
                return ControlPlaneResult{
                    ControlStatus::unavailable(),
                    nlohmann::json::object(),
                };
            }
            try {
                return service(request.params);
            } catch (const std::invalid_argument&) {
                return ControlPlaneResult{
                    ControlStatus::invalid_argument(),
                    nlohmann::json::object(),
                };
            } catch (const std::exception&) {
                return ControlPlaneResult{
                    ControlStatus::internal_error(),
                    nlohmann::json::object(),
                };
            } catch (...) {
                return ControlPlaneResult{
                    ControlStatus::internal_error(),
                    nlohmann::json::object(),
                };
            }
        },
    };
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

std::vector<ControlPlaneMethodBinding> BuildControlPlaneMethodBindings(ControlPlaneServices services)
{
    std::vector<ControlPlaneMethodBinding> bindings;
    bindings.reserve(kControlPlaneMethodRoutes.size());
    const auto sourceEndpoint = services.installationSourceEndpoint;
    const auto bind = [sourceEndpoint](ControlRouteDefinition route, JsonHandler service) {
        return BindService(route, std::move(service), sourceEndpoint);
    };
    if(services.unifiedControl) {
        for(const auto& route:kUnifiedControlMethodRoutes) {
            bindings.push_back(bind(route,[handler=services.unifiedControl,name=std::string(route.name)](const nlohmann::json& params){return handler(name,params);}));
        }
    }
    bindings.push_back(bind(kCastGetSessionRoute, std::move(services.getSession)));
    bindings.push_back(bind(kCastStopSessionRoute, std::move(services.stopSession)));
    bindings.push_back(bind(kCastGetAirPlayNameRoute, std::move(services.getAirPlayName)));
    bindings.push_back(bind(kCastSetAirPlayNameRoute, std::move(services.setAirPlayName)));
    bindings.push_back(bind(kCastGetAudioRoute, std::move(services.getAudio)));
    bindings.push_back(bind(kCastSetAudioRoute, std::move(services.setAudio)));
    bindings.push_back(bind(kCastSetMutedRoute, std::move(services.setMuted)));
    bindings.push_back(bind(kCastGetPinCodeConfigRoute, std::move(services.getPinCodeConfig)));
    bindings.push_back(bind(kCastSetPinCodeConfigRoute, std::move(services.setPinCodeConfig)));
    bindings.push_back(bind(kCastSetPinCodeRoute, std::move(services.setPinCode)));
    bindings.push_back(bind(kCastGetWindowStateRoute, std::move(services.getWindowState)));
    bindings.push_back(bind(kCastSetWindowStateRoute, std::move(services.setWindowState)));
    bindings.push_back(bind(kCastGetBackendStatusRoute, std::move(services.getBackendStatus)));
    bindings.push_back(bind(kCastRestartBackendRoute, std::move(services.restartBackend)));
    bindings.push_back(bind(kCastGetFlowControlStateRoute, std::move(services.getFlowControlState)));
    bindings.push_back(bind(kCastSetRenderFpsRoute, std::move(services.setRenderFps)));
    bindings.push_back(bind(kCastSetFlowPolicyRoute, std::move(services.setFlowPolicy)));
    bindings.push_back(bind(kCastGetStatusRoute, std::move(services.getStatus)));
    bindings.push_back(bind(kCastSetAudioDelayRoute, std::move(services.setAudioDelay)));
    bindings.push_back(bind(
        kCastSetVideoStreamParamsRoute,
        std::move(services.setVideoStreamParams)));
    bindings.push_back(bind(
        kCastSubscribeEventsRoute,
        [](const nlohmann::json&) {
            return ControlPlaneResult{
                ControlStatus::success(),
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
        }));
    bindings.push_back(bind(kCastGetDevicesRoute, std::move(services.getDevices)));
    bindings.push_back(bind(kCastSelectDeviceRoute, std::move(services.selectDevice)));
    return bindings;
}

std::vector<ControlPlaneEndpointBinding> BuildControlPlaneEndpointBindings(
    ControlPlaneServices services)
{
    std::vector<ControlPlaneEndpointBinding> bindings;
    bindings.reserve(2);
    const auto sourceEndpoint = services.installationSourceEndpoint;
    const auto resolveEndpoint = services.resolveEndpoint;
    const auto selectedEndpoint = services.selectedEndpoint;
    const auto hostProvider = services.axentHost;
    const auto localInfo=services.getLocalDeviceInfo;
    const auto makeHandler = [sourceEndpoint, resolveEndpoint, selectedEndpoint, hostProvider,localInfo](
                                 std::string method) {
        return [sourceEndpoint, resolveEndpoint, selectedEndpoint, hostProvider,localInfo,
                method = std::move(method)](const axent::control::ControlRequest& request)
            -> axent::ControlOperationPtr {
            if(method=="device.getInfo" && localInfo && (request.destination_endpoint_id.empty() ||
                (sourceEndpoint && request.destination_endpoint_id==sourceEndpoint()))) {
                const auto result=localInfo(request.params);
                const auto code=result.status.ok()?axent::ControlStatus::Ok:
                    result.status==ControlStatus::unavailable()?axent::ControlStatus::Unavailable:
                    result.status==ControlStatus::not_supported()?axent::ControlStatus::NotSupported:axent::ControlStatus::InvalidArgument;
                return axent::make_completed_control_operation({code,result.body});
            }
            auto* host = hostProvider ? hostProvider() : nullptr;
            if (host == nullptr) {
                return axent::make_completed_control_operation(
                    {axent::ControlStatus::Unavailable, nlohmann::json::object()});
            }

            std::string source = request.source_endpoint_id;
            std::string destination = request.destination_endpoint_id;
            if (source.empty() && destination.empty()) {
                source = sourceEndpoint ? sourceEndpoint() : std::string{};
                if (selectedEndpoint) {
                    const auto selected = selectedEndpoint();
                    destination = selected.value_or(std::string{});
                }
            } else if (source.empty() || destination.empty()) {
                return axent::make_completed_control_operation(
                    {axent::ControlStatus::InvalidArgument, nlohmann::json::object()});
            } else if (!resolveEndpoint || !resolveEndpoint(destination).has_value()) {
                return axent::make_completed_control_operation(
                    {axent::ControlStatus::Unavailable, nlohmann::json::object()});
            }

            if (source.empty() || destination.empty()) {
                return axent::make_completed_control_operation(
                    {axent::ControlStatus::Unavailable, nlohmann::json::object()});
            }
            try {
                return host->call_endpoint(
                    axent::EndpointControlRequest{
                        std::move(source), std::move(destination), std::move(method), request.params});
            } catch (...) {
                return axent::make_completed_control_operation(
                    {axent::ControlStatus::Unavailable, nlohmann::json::object()});
            }
        };
    };
    bindings.push_back({kDeviceGetInfoRoute, makeHandler("device.getInfo")});
    bindings.push_back({kVideoRequestKeyFrameRoute, makeHandler("video.requestKeyFrame")});
    return bindings;
}

struct ControlPlane::Impl {
    HRESULT Start(std::uint16_t requestedPort, std::string requestedAddress, ControlPlaneServices nextServices)
    {
        std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex);
        if (running.load()) {
            return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        }
        if (requestedAddress.empty()) {
            requestedAddress = "127.0.0.1";
        }
        if(nextServices.unifiedControl && requestedAddress!="127.0.0.1" && requestedAddress!="::1" && requestedAddress!="localhost")
            return E_INVALIDARG;

        bindAddress = std::move(requestedAddress);
        services = std::move(nextServices);
        auto nextEndpoint = std::make_shared<axent::AxtpControlEndpoint>();
        std::vector<axent::control::RegistrationToken> nextRegistrations;
        try {
            auto bindings = BuildControlPlaneMethodBindings(services);
            nextRegistrations.reserve(bindings.size());
            for (auto& binding : bindings) {
                nextRegistrations.push_back(nextEndpoint->register_handler(
                    ToAxentRoute(binding.route),
                    std::move(binding.handler)));
            }
            auto endpointBindings = BuildControlPlaneEndpointBindings(services);
            nextRegistrations.reserve(nextRegistrations.size() + endpointBindings.size());
            for (auto& binding : endpointBindings) {
                nextRegistrations.push_back(nextEndpoint->register_endpoint_handler(
                    ToAxentRoute(binding.route),
                    std::move(binding.handler)));
            }
        } catch (const std::exception& error) {
            Log::Write(Log::LogLevel::Error, Log::LogCategory::Control,
                L"Cast ControlPlane route registration failed: %S",
                error.what());
            services = {};
            return E_FAIL;
        }

        {
            std::lock_guard<std::mutex> endpointLock(endpointMutex);
            endpoint = nextEndpoint;
        }
        registrations = std::move(nextRegistrations);

        const ControlStatus startStatus = nextEndpoint->start({bindAddress, requestedPort});
        if (!startStatus.ok()) {
            Log::Write(Log::LogLevel::Warn, Log::LogCategory::Control, L"Cast ControlPlane WebSocket failed to listen on requested address; port=%u. Casting receivers continue.",
                static_cast<unsigned int>(requestedPort));
            registrations.clear();
            {
                std::lock_guard<std::mutex> endpointLock(endpointMutex);
                endpoint.reset();
            }
            services = {};
            return S_OK;
        }

        running.store(true);
        Log::Write(Log::LogLevel::Info, Log::LogCategory::Control, L"Cast ControlPlane WebSocket listening on ws://%S:%u/",
            bindAddress.c_str(),
            static_cast<unsigned int>(nextEndpoint->local_port()));
        if (bindAddress == "0.0.0.0") {
            const auto lanAddresses = LocalLanIpv4Addresses();
            if (lanAddresses.empty()) {
                Log::Write(Log::LogLevel::Warn, Log::LogCategory::Control, L"Cast ControlPlane LAN debugging is enabled, but no active LAN IPv4 address was found.");
            } else {
                for (const auto& address : lanAddresses) {
                    Log::Write(Log::LogLevel::Info, Log::LogCategory::Control, L"Cast ControlPlane LAN debug URL: ws://%S:%u/",
                        address.c_str(),
                        static_cast<unsigned int>(nextEndpoint->local_port()));
                }
            }
        }
        return S_OK;
    }

    void Stop()
    {
        std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex);
        if (!running.exchange(false)) {
            return;
        }
        auto current = EndpointSnapshot();
        if (current) {
            (void)current->stop();
        }
        registrations.clear();
        {
            std::lock_guard<std::mutex> endpointLock(endpointMutex);
            endpoint.reset();
        }
        pendingStatusChanged.store(false);
        services = {};
        Log::Write(Log::LogLevel::Info, Log::LogCategory::Control, L"Cast ControlPlane WebSocket stopped.");
    }

    void NotifyStatusChanged()
    {
        auto current = EndpointSnapshot();
        if (!current || !current->running() || pendingStatusChanged.exchange(true)) {
            return;
        }
        const ControlStatus postStatus = current->post([this]() {
            pendingStatusChanged.store(false);
            SendStatusChanged();
        });
        if (!postStatus.ok()) {
            pendingStatusChanged.store(false);
        }
    }

    void QueueEvent(std::uint32_t eventId, nlohmann::json data)
    {
        auto current = EndpointSnapshot();
        if (!current || !current->running()) {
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
        SendEvent(eventId, std::move(data));
    }

    std::uint16_t LocalPort() const
    {
        auto current = EndpointSnapshot();
        return current ? current->local_port() : 0;
    }

    void SendStatusChanged()
    {
        auto current = EndpointSnapshot();
        if (!current || !current->running() || !services.getStatus) {
            return;
        }

        const ControlPlaneResult result = services.getStatus(WithIncludeSensitive(nlohmann::json::object(), false));
        if (!result.status.ok() || !result.body.is_object()) {
            return;
        }

        nlohmann::json sensitiveStatus = result.body;
        const ControlPlaneResult sensitiveResult = services.getStatus(WithIncludeSensitive(nlohmann::json::object(), true));
        if (sensitiveResult.status.ok() && sensitiveResult.body.is_object()) {
            sensitiveStatus = sensitiveResult.body;
        }

        SendFeatureEvents(result.body, sensitiveStatus);
        lastStatus = result.body;
        lastSensitiveStatus = std::move(sensitiveStatus);
    }

    void SendEvent(std::uint32_t eventId, nlohmann::json data)
    {
        const auto* route = FindEventRoute(eventId);
        auto current = EndpointSnapshot();
        if (route == nullptr || !current || !current->running()) {
            return;
        }
        (void)current->publish_event(ToAxentRoute(*route), std::move(data));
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
            ComparableFields(previousFlow, {"targetRenderFps", "dropMode", "lateFrameThresholdMs", "overlayEnabled", "mode", "initialBufferMs", "maxQueueLatencyMs", "catchUpRecoveryBufferMs", "videoQueueLimitFrames", "sourceVideo"}) !=
                ComparableFields(currentFlow, {"targetRenderFps", "dropMode", "lateFrameThresholdMs", "overlayEnabled", "mode", "initialBufferMs", "maxQueueLatencyMs", "catchUpRecoveryBufferMs", "videoQueueLimitFrames", "sourceVideo"})) {
            const bool sourceVideoChanged =
                Section(previousFlow, "sourceVideo") != Section(currentFlow, "sourceVideo");
            nlohmann::json data = {
                {"changedFields", ChangedFields(previousFlow, currentFlow, {"targetRenderFps", "dropMode", "initialBufferMs", "maxQueueLatencyMs", "catchUpRecoveryBufferMs", "videoQueueFrames", "lateFrameThresholdMs", "overlayEnabled", "sourceVideo"})},
                {"state", currentFlow},
            };
            if (sourceVideoChanged) {
                const nlohmann::json sourceVideo = Section(currentFlow, "sourceVideo");
                data["reason"] = "videoStreamReconfigure";
                data["sourceVideo"] = sourceVideo;
                const std::string reconfigureId = JsonString(sourceVideo, "reconfigureId", "");
                if (!reconfigureId.empty()) {
                    data["reconfigureId"] = reconfigureId;
                }
            }
            SendEvent(kCastFlowControlChanged, std::move(data));
        }
    }

    std::shared_ptr<axent::AxtpControlEndpoint> EndpointSnapshot() const
    {
        std::lock_guard<std::mutex> lock(endpointMutex);
        return endpoint;
    }

    ControlPlaneServices services;
    std::shared_ptr<axent::AxtpControlEndpoint> endpoint;
    std::vector<axent::control::RegistrationToken> registrations;
    std::string bindAddress = "127.0.0.1";
    std::atomic_bool running{false};
    std::atomic_bool pendingStatusChanged{false};
    std::atomic_bool suppressNextStatusPinEvent{false};
    std::atomic<std::uint32_t> suppressNextStatusSessionEvent{0};
    std::mutex lifecycleMutex;
    mutable std::mutex endpointMutex;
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

bool ControlPlane::PublishUnifiedEvents(std::vector<UnifiedControlEvent> events)
{
    auto endpoint=impl_->EndpointSnapshot();
    if(!endpoint || !endpoint->running())return false;
    std::vector<axent::ControlEvent> batch;
    for(auto& event:events) {
        if(!axent::control::validate_payload(event.name,axent::control::PayloadRole::Event,event.data))return false;
        batch.push_back({{std::nullopt,std::move(event.name),false},std::move(event.data)});
    }
    return endpoint->publish_events(std::move(batch)).ok();
}

std::uint16_t ControlPlane::LocalPort() const
{
    return impl_->LocalPort();
}

} // namespace nearcast::control
