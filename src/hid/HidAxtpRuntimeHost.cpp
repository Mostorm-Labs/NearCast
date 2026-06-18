#include "hid/HidAxtpRuntimeHost.h"

#include "Log.h"

#include <windows.h>

#ifdef ERROR
#undef ERROR
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "hid/HidAxtpControlBridge.h"
#include "media/MediaCore.h"
#include "media/protocol/media_host.hpp"
#include "protocol/generated/registry_lookup.h"
#include "protocol/wire/websocket_json_rpc/outbound/json_rpc_encoder.hpp"
#include "runtime/broker/basic_broker.hpp"
#include "runtime/endpoint/axtp_endpoint.hpp"
#include "transports/hidapi/hid_transport.hpp"
#include "transports/websocket/ix/websocket_transport.hpp"
#include "json_rpc/websocket_json_rpc_adapter.hpp"

namespace {

std::wstring Widen(std::string_view value)
{
    if (value.empty()) {
        return {};
    }

    const int required = MultiByteToWideChar(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (required <= 0) {
        return std::wstring(value.begin(), value.end());
    }

    std::wstring output(static_cast<size_t>(required), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), output.data(), required);
    return output;
}

std::string Narrow(const std::wstring& value)
{
    if (value.empty()) {
        return {};
    }

    const int required = WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        std::string fallback;
        fallback.reserve(value.size());
        for (const wchar_t ch : value) {
            fallback.push_back(ch >= 0x20 && ch <= 0x7E ? static_cast<char>(ch) : '?');
        }
        return fallback;
    }

    std::string output(static_cast<size_t>(required), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), output.data(), required, nullptr, nullptr);
    return output;
}

void LogUtf8(std::string_view line)
{
    const std::wstring wide = Widen(line);
    Log::Write(L"%s", wide.c_str());
}

const char* ErrorName(axtp::ErrorCode code)
{
    const auto* descriptor = axtp::RegistryLookup::errorByCode(code);
    return descriptor != nullptr ? descriptor->name : "UNKNOWN_ERROR";
}

std::uint32_t GenerateRandomSeed()
{
    std::random_device device;
    const auto high = static_cast<std::uint32_t>(device()) << 16U;
    const auto low = static_cast<std::uint32_t>(device()) & 0xFFFFU;
    const auto seed = high ^ low;
    return seed == 0 ? 0x12345678U : seed;
}

std::string BytesToString(const axtp::Bytes& bytes)
{
    return std::string(bytes.begin(), bytes.end());
}

axtp::Bytes BytesFromString(std::string_view text)
{
    return axtp::Bytes(text.begin(), text.end());
}

nlohmann::json JsonFromBytesOrObject(const axtp::Bytes& bytes)
{
    if (bytes.empty()) {
        return nlohmann::json::object();
    }
    try {
        auto parsed = nlohmann::json::parse(BytesToString(bytes));
        return parsed.is_object() ? parsed : nlohmann::json::object();
    } catch (const std::exception&) {
        return nlohmann::json::object();
    }
}

axtp::mediahost::H264FeedMode ToAxtpFeedMode(HidH264FeedMode mode)
{
    return mode == HidH264FeedMode::AnnexBAccessUnit
        ? axtp::mediahost::H264FeedMode::AnnexBAccessUnit
        : axtp::mediahost::H264FeedMode::StreamChunk;
}

struct AppReadyResult {
    bool ok = false;
    axtp::ErrorCode status = axtp::ErrorCode::RpcResponseTimeout;
    std::string stage;
    std::string sid;
    std::uint32_t randomSeed = 0;
};

} // namespace

struct HidAxtpRuntimeHost::Impl {
    explicit Impl()
        : mediaCore([](std::string_view line) { LogUtf8(line); })
    {
    }

    HRESULT Initialize(const HidAppOptions& nextOptions)
    {
        options = nextOptions;
        stopRequested.store(false);
        shutdownStarted.store(false);

        if (options.path.empty() && (options.vid == 0 || options.pid == 0)) {
            Log::Write(L"HID mode requires --hid-path or both --hid-vid and --hid-pid.");
            return E_INVALIDARG;
        }

        axtp::mediahost::MediaRenderHostOptions renderOptions;
        renderOptions.backend = axtp::mediahost::RenderBackend::MfD3d11;
        renderOptions.h264FeedMode = ToAxtpFeedMode(options.h264FeedMode);
        renderOptions.enableVideo = options.enableVideo;
        renderOptions.enableAudio = options.enableAudio;
        renderOptions.startMuted = options.startMuted;
        renderOptions.overlayEnabled = options.enableOverlay;
        if (!mediaCore.start(renderOptions)) {
            Log::Write(L"HID MediaCore failed to start.");
            return E_FAIL;
        }
        mediaCore.setStatusText("HID AXTP receiver starting...");

        broker = std::make_unique<axtp::BasicBroker<>>();

        axtp::mediahost::MediaHostOptions mediaOptions;
        mediaOptions.acceptVideo = options.enableVideo;
        mediaOptions.acceptAudio = options.enableAudio;
        mediaOptions.openMode = axtp::mediahost::OpenMode::ReceiverPull;
        mediaOptions.source = "wireless_cast";
        mediaOptions.audioFormat = "adts";
        mediaOptions.audioSampleRate = options.audioSampleRate;
        mediaOptions.audioChannels = options.audioChannels;
        mediaOptions.streamSink = &mediaCore;

        registry = std::make_unique<axtp::mediahost::MediaStreamRegistry>(
            mediaOptions, [](std::string_view line) { LogUtf8(line); });
        closeCoordinator = std::make_unique<axtp::mediahost::MediaCloseCoordinator>(
            "", std::chrono::milliseconds(options.timeoutMs), [](std::string_view line) { LogUtf8(line); });

        axtp::mediahost::installMediaHostHandlers(*broker, *registry);
        broker->registerEventHandler([this](const axtp::BrokerContext&, const axtp::RpcPayload& event) {
            std::ostringstream out;
            out << "HID event id=0x" << std::hex << std::uppercase << event.methodOrEventId;
            if (!event.meta.jsonMethodOrEventName.empty()) {
                out << " name=" << event.meta.jsonMethodOrEventName;
            }
            if (!event.body.empty()) {
                out << " body=" << BytesToString(event.body);
            }
            LogUtf8(out.str());
            BroadcastWsEvent(event);
        });

        axtp::HidTransportOptions hidOptions;
        hidOptions.vendorId = static_cast<std::uint16_t>(options.vid);
        hidOptions.productId = static_cast<std::uint16_t>(options.pid);
        hidOptions.devicePath = Narrow(options.path);
        hidOptions.serialNumber = Narrow(options.serial);
        hidOptions.reportId = static_cast<std::uint8_t>(options.reportId);
        hidOptions.inputReportSize = static_cast<size_t>(options.inputReportSize);
        hidOptions.outputReportSize = static_cast<size_t>(options.outputReportSize);
        hidOptions.readBufferSize = static_cast<size_t>(options.readBufferSize);
        hidOptions.maxReportsPerPoll = static_cast<size_t>(options.maxReportsPerPoll);
        hidOptions.useReadThread = true;
        hidOptions.readThreadTimeoutMs = 1000;

        transport = std::make_unique<axtp::HidTransport>(hidOptions);
        endpoint = std::make_unique<axtp::AxtpEndpoint<axtp::BasicBroker<>>>(*broker);
        endpoint->attachTransport(*transport);

        std::ostringstream openLog;
        openLog << "Opening HID AXTP path=" << hidOptions.devicePath
                << " vid=" << axtp::mediahost::toHexU32(options.vid)
                << " pid=" << axtp::mediahost::toHexU32(options.pid)
                << " reportId=0x" << std::hex << std::uppercase << options.reportId
                << std::dec
                << " inputReportSize=" << options.inputReportSize
                << " outputReportSize=" << options.outputReportSize
                << " readBufferSize=" << options.readBufferSize;
        LogUtf8(openLog.str());

        transport->open();
        if (!transport->isOpen()) {
            Log::Write(L"Failed to open HID AXTP device.");
            Shutdown();
            return E_FAIL;
        }

        if (options.websocketPort != 0) {
            StartWebSocket();
        }

        const auto ready = EnsureAppReady();
        if (!ready.ok) {
            LogUtf8("HID APP_READY failed stage=" + ready.stage + " status=" + ErrorName(ready.status));
            Shutdown();
            return E_FAIL;
        }
        sid = ready.sid;
        closeCoordinator->setSid(sid);
        LogUtf8("HID APP_READY ok sid=" + sid + " randomSeed=" + axtp::mediahost::toHexU32(ready.randomSeed));

        if (options.enableVideo) {
            const auto result = OpenStream(axtp::mediahost::MediaKind::Video, DefaultOpenParams(axtp::mediahost::MediaKind::Video));
            if (result.status != axtp::ErrorCode::Success) {
                LogUtf8("video.openStream failed status=" + std::string(ErrorName(result.status)));
                Shutdown();
                return E_FAIL;
            }
        }
        if (options.enableAudio) {
            const auto result = OpenStream(axtp::mediahost::MediaKind::Audio, DefaultOpenParams(axtp::mediahost::MediaKind::Audio));
            if (result.status != axtp::ErrorCode::Success) {
                LogUtf8("audio.openStream failed status=" + std::string(ErrorName(result.status)));
                Shutdown();
                return E_FAIL;
            }
        }

        initialized = true;
        return S_OK;
    }

    int Run()
    {
        auto nextUiUpdate = std::chrono::steady_clock::now();
        while (!stopRequested.load()) {
            PollHid(64);
            PollWebSocket();
            if (closeCoordinator && endpoint) {
                closeCoordinator->poll(*endpoint);
            }

            if (!mediaCore.running()) {
                Log::Write(L"HID MediaCore window closed; exiting.");
                break;
            }

            if (mediaCore.consumeStopCastingRequested()) {
                StopActiveStreams("renderer-stop");
                mediaCore.setStatusText("Casting stopped. HID AXTP session remains open.");
            }

            const auto now = std::chrono::steady_clock::now();
            if (now >= nextUiUpdate) {
                UpdateRendererStatus();
                nextUiUpdate = now + std::chrono::milliseconds(250);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Shutdown();
        return 0;
    }

    void Shutdown()
    {
        if (shutdownStarted.exchange(true)) {
            return;
        }
        stopRequested.store(true);
        Log::Checkpoint(L"HidAxtpRuntimeHost::Shutdown");

        if (wsTransport) {
            wsTransport->close();
        }
        wsAdapter.reset();
        wsEndpoint.reset();
        wsBroker.reset();
        wsTransport.reset();

        if (transport) {
            transport->close();
        }
        endpoint.reset();
        transport.reset();
        closeCoordinator.reset();
        registry.reset();
        broker.reset();
        mediaCore.stop();
        initialized = false;
    }

    AppReadyResult EnsureAppReady()
    {
        AppReadyResult result;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(options.timeoutMs);
        const auto profile = transport->profile();
        endpoint->core().configure(profile);

        if (profile.wireMode == axtp::AxtpWireMode::FramedBinary) {
            result.stage = "control-open";
            constexpr std::uint16_t kControlId = 1;
            endpoint->sendControlOpen(kControlId);
            while (std::chrono::steady_clock::now() < deadline) {
                endpoint->poll(32);
                if (auto accept = endpoint->tryTakeControlNotice(axtp::ControlOpcode::Accept)) {
                    if (accept->controlId == kControlId &&
                        accept->statusCode == axtp::ErrorCode::Success &&
                        endpoint->core().controlSessionOpen()) {
                        break;
                    }
                    result.status = accept->statusCode == axtp::ErrorCode::Success
                        ? axtp::ErrorCode::ControlOpenRejected
                        : accept->statusCode;
                    return result;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (!endpoint->core().controlSessionOpen()) {
                result.status = axtp::ErrorCode::RpcResponseTimeout;
                return result;
            }
        }

        result.stage = "hello";
        bool gotHello = false;
        while (std::chrono::steady_clock::now() < deadline) {
            endpoint->poll(32);
            if (endpoint->tryTakeSessionRpc(axtp::RpcOp::Hello)) {
                gotHello = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!gotHello) {
            result.status = axtp::ErrorCode::RpcResponseTimeout;
            return result;
        }

        result.randomSeed = GenerateRandomSeed();
        result.stage = "identify";
        endpoint->sendRpcSession(axtp::JsonRpcEncoder::makeIdentify(result.randomSeed, ""));

        result.stage = "identified";
        while (std::chrono::steady_clock::now() < deadline) {
            endpoint->poll(32);
            if (auto identified = endpoint->tryTakeSessionRpc(axtp::RpcOp::Identified)) {
                result.sid = identified->meta.jsonSid;
                if (result.sid.empty()) {
                    result.status = axtp::ErrorCode::RpcPayloadInvalid;
                    return result;
                }
                result.ok = true;
                result.status = axtp::ErrorCode::Success;
                result.stage = "app-ready";
                return result;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        result.status = axtp::ErrorCode::RpcResponseTimeout;
        return result;
    }

    nlohmann::json DefaultOpenParams(axtp::mediahost::MediaKind kind) const
    {
        if (kind == axtp::mediahost::MediaKind::Video) {
            return nlohmann::json{
                {"source", "wireless_cast_video"},
                {"peerRole", "transmitter"},
                {"codec", "h264"},
                {"streamProfile", "media.video"},
                {"cursorUnit", "timestampUs"},
            };
        }

        return nlohmann::json{
            {"source", "wireless_cast_audio"},
            {"peerRole", "transmitter"},
            {"codec", "aac"},
            {"transportFormat", "adts"},
            {"sampleRate", options.audioSampleRate},
            {"channels", options.audioChannels},
            {"streamProfile", "media.audio"},
            {"cursorUnit", "timestampUs"},
        };
    }

    std::uint32_t NextRequestId()
    {
        const auto id = nextRequestId++;
        if (nextRequestId == 0) {
            nextRequestId = 0x20000000U;
        }
        return id == 0 ? NextRequestId() : id;
    }

    axtp::RpcPayload MakeRequest(std::uint16_t methodId, const char* methodName, const nlohmann::json& params)
    {
        const auto text = params.dump();
        axtp::RpcPayload request;
        request.encoding = axtp::RpcEncoding::Json;
        request.op = axtp::RpcOp::Request;
        request.requestId = NextRequestId();
        request.methodOrEventId = methodId;
        request.statusCode = axtp::ErrorCode::Success;
        request.bodyEncoding = axtp::RpcBodyEncoding::None;
        request.meta.sourceProtocol = axtp::SourceProtocol::JsonRpc;
        request.meta.jsonSid = sid;
        request.meta.jsonMethodOrEventName = methodName;
        request.body = BytesFromString(text);
        return request;
    }

    std::optional<axtp::RpcPayload> SendRequestAndWait(axtp::RpcPayload request)
    {
        const auto requestId = request.requestId;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(options.timeoutMs);
        endpoint->sendRpcRequest(std::move(request));
        while (std::chrono::steady_clock::now() < deadline) {
            PollHid(64);
            if (auto response = endpoint->tryTakeRpcResponse(requestId)) {
                return response;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return std::nullopt;
    }

    axtp::mediahost::OpenStreamResult OpenStream(axtp::mediahost::MediaKind kind, nlohmann::json params)
    {
        const auto methodId = static_cast<std::uint16_t>(
            kind == axtp::mediahost::MediaKind::Video ? axtp::MethodId::VideoOpenStream : axtp::MethodId::AudioOpenStream);
        const char* methodName = kind == axtp::mediahost::MediaKind::Video ? "video.openStream" : "audio.openStream";
        auto response = SendRequestAndWait(MakeRequest(methodId, methodName, params));
        if (!response) {
            return {axtp::ErrorCode::RpcResponseTimeout, nlohmann::json::object()};
        }
        if (response->statusCode != axtp::ErrorCode::Success) {
            return {response->statusCode, JsonFromBytesOrObject(response->body)};
        }
        const auto responseText = BytesToString(response->body);
        auto result = registry->registerPulledOpen(kind, responseText);
        if (result.status == axtp::ErrorCode::Success) {
            BroadcastStreamEvent(kind, result.body, "streaming");
        }
        return result;
    }

    axtp::mediahost::OpenStreamResult CloseStream(axtp::mediahost::MediaKind kind, nlohmann::json params)
    {
        if (!params.contains("streamId")) {
            for (const auto& stream : registry->activeStreamsSnapshot()) {
                if (stream.kind == kind) {
                    params["streamId"] = stream.streamId;
                    break;
                }
            }
        }
        if (!params.contains("streamId")) {
            return {axtp::ErrorCode::StreamNotOpen,
                    nlohmann::json{{"alreadyClosed", true}, {"state", "closed"}}};
        }
        if (!params.contains("peerRole")) {
            params["peerRole"] = "transmitter";
        }

        const auto methodId = static_cast<std::uint16_t>(
            kind == axtp::mediahost::MediaKind::Video ? axtp::MethodId::VideoCloseStream : axtp::MethodId::AudioCloseStream);
        const char* methodName = kind == axtp::mediahost::MediaKind::Video ? "video.closeStream" : "audio.closeStream";
        auto response = SendRequestAndWait(MakeRequest(methodId, methodName, params));
        if (!response) {
            return {axtp::ErrorCode::RpcResponseTimeout, nlohmann::json::object()};
        }
        auto local = registry->close(kind, params.dump());
        if (local.status == axtp::ErrorCode::Success) {
            BroadcastStreamEvent(kind, local.body, "closed");
        }
        if (response->statusCode != axtp::ErrorCode::Success) {
            return {response->statusCode, JsonFromBytesOrObject(response->body)};
        }
        return local;
    }

    axtp::mediahost::OpenStreamResult RequestKeyFrame(nlohmann::json params)
    {
        if (!params.contains("streamId")) {
            for (const auto& stream : registry->activeStreamsSnapshot()) {
                if (stream.kind == axtp::mediahost::MediaKind::Video) {
                    params["streamId"] = stream.streamId;
                    break;
                }
            }
        }
        if (!params.contains("streamId")) {
            return {axtp::ErrorCode::StreamNotOpen, nlohmann::json::object()};
        }
        if (!params.contains("reason")) {
            params["reason"] = "manual";
        }

        auto response = SendRequestAndWait(MakeRequest(
            static_cast<std::uint16_t>(axtp::MethodId::VideoRequestKeyFrame),
            "video.requestKeyFrame",
            params));
        if (!response) {
            return {axtp::ErrorCode::RpcResponseTimeout, nlohmann::json::object()};
        }
        return {response->statusCode, JsonFromBytesOrObject(response->body)};
    }

    axtp::mediahost::OpenStreamResult ForwardRpc(std::uint16_t methodId, const char* methodName, nlohmann::json params)
    {
        auto response = SendRequestAndWait(MakeRequest(methodId, methodName, params));
        if (!response) {
            return {axtp::ErrorCode::RpcResponseTimeout, nlohmann::json::object()};
        }
        return {response->statusCode, JsonFromBytesOrObject(response->body)};
    }

    void StopActiveStreams(std::string_view reason)
    {
        auto streams = registry->activeStreamsSnapshot();
        std::sort(streams.begin(), streams.end(), [](const auto& lhs, const auto& rhs) {
            return static_cast<int>(lhs.kind) > static_cast<int>(rhs.kind);
        });
        for (const auto& stream : streams) {
            nlohmann::json params{{"streamId", stream.streamId}, {"peerRole", "transmitter"}, {"reason", reason}};
            (void)CloseStream(stream.kind, std::move(params));
        }
    }

    void PollHid(std::size_t maxTasks)
    {
        if (endpoint) {
            endpoint->poll(maxTasks);
        }
    }

    void StartWebSocket()
    {
        wsBroker = std::make_unique<axtp::BasicBroker<>>();
        RegisterWebSocketMethods();
        wsTransport = std::make_unique<axtp::WebSocketTransport>(static_cast<std::uint16_t>(options.websocketPort), "127.0.0.1");
        wsEndpoint = std::make_unique<axtp::AxtpEndpoint<axtp::BasicBroker<>>>(*wsBroker);
        wsEndpoint->attachTransport(*wsTransport);
        wsAdapter = std::make_unique<axtp::WebSocketJsonRpcAdapter>(*wsEndpoint, *wsTransport);
        wsTransport->bind(*wsAdapter);
        wsTransport->open();
        if (wsTransport->localPort() != 0) {
            Log::Write(L"HID AXTP WebSocket control listening on ws://127.0.0.1:%u/",
                static_cast<unsigned int>(wsTransport->localPort()));
        } else {
            Log::Write(L"HID AXTP WebSocket control failed to start on port %u.",
                static_cast<unsigned int>(options.websocketPort));
        }
    }

    void PollWebSocket()
    {
        if (wsAdapter && wsTransport) {
            wsAdapter->poll(*wsTransport);
        }
    }

    void RegisterWebSocketMethods()
    {
        hid::HidAxtpControlCallbacks callbacks;
        callbacks.openStream = [this](axtp::mediahost::MediaKind kind, nlohmann::json params) {
            if (params.empty()) {
                params = DefaultOpenParams(kind);
            }
            return OpenStream(kind, std::move(params));
        };
        callbacks.closeStream = [this](axtp::mediahost::MediaKind kind, nlohmann::json params) {
            return CloseStream(kind, std::move(params));
        };
        callbacks.requestKeyFrame = [this](nlohmann::json params) {
            return RequestKeyFrame(std::move(params));
        };
        callbacks.forwardRpc = [this](std::uint16_t methodId, const char* methodName, nlohmann::json params) {
            return ForwardRpc(methodId, methodName, std::move(params));
        };
        hid::RegisterHidAxtpControlMethods(*wsBroker, std::move(callbacks));
    }

    void BroadcastWsEvent(const axtp::RpcPayload& event)
    {
        if (!wsAdapter) {
            return;
        }
        axtp::RpcPayload copy = event;
        wsAdapter->sendEvent(std::move(copy));
    }

    void BroadcastStreamEvent(axtp::mediahost::MediaKind kind, const nlohmann::json& body, std::string_view state)
    {
        if (!wsAdapter) {
            return;
        }
        axtp::RpcPayload event;
        event.encoding = axtp::RpcEncoding::Json;
        event.op = axtp::RpcOp::Event;
        event.methodOrEventId = static_cast<std::uint16_t>(
            kind == axtp::mediahost::MediaKind::Video ? axtp::EventId::VideoStreamStateChanged : axtp::EventId::AudioStreamStateChanged);
        event.bodyEncoding = axtp::RpcBodyEncoding::None;
        event.meta.sourceProtocol = axtp::SourceProtocol::JsonRpc;
        event.meta.jsonMethodOrEventName =
            kind == axtp::mediahost::MediaKind::Video ? "video.streamStateChanged" : "audio.streamStateChanged";

        nlohmann::json data = body.is_object() ? body : nlohmann::json::object();
        data["state"] = std::string(state);
        const auto text = data.dump();
        event.body = BytesFromString(text);
        wsAdapter->sendEvent(std::move(event));
    }

    void UpdateRendererStatus()
    {
        if (!registry) {
            return;
        }
        const auto stats = registry->stats();
        std::ostringstream status;
        status << "HID AXTP Receiver\n"
               << "sid: " << sid << "\n"
               << "active streams: " << registry->activeStreamCount() << "\n"
               << "muted: " << (mediaCore.isMuted() ? "true" : "false") << "\n"
               << "video: " << stats.videoChunks << " chunks, " << stats.videoBytes << " bytes\n"
               << "audio: " << stats.audioChunks << " chunks, " << stats.audioBytes << " bytes\n"
               << "unknown: " << stats.unknownChunks << " seqGaps: " << stats.seqGaps
               << " duplicateSeq: " << stats.duplicateSeq << "\n";
        const auto coreStats = mediaCore.stats();
        status << "core delivered v/a: " << coreStats.videoDelivered << "/" << coreStats.audioDelivered
               << " dropped queue/late: " << coreStats.videoQueueDropped << "/" << coreStats.videoLateDropped
               << "\n";
        if (coreStats.hasAvDelta) {
            status << "a/v cursor delta: " << coreStats.lastAvDeltaUs << " us\n";
        }
        if (wsTransport && wsTransport->localPort() != 0) {
            status << "ws: 127.0.0.1:" << wsTransport->localPort() << "\n";
        }
        mediaCore.setStatusText(status.str());
    }

    HidAppOptions options;
    bool initialized = false;
    std::atomic_bool stopRequested{false};
    std::atomic_bool shutdownStarted{false};
    std::uint32_t nextRequestId = 0x20000000U;
    std::string sid;

    MediaCore mediaCore;
    std::unique_ptr<axtp::BasicBroker<>> broker;
    std::unique_ptr<axtp::mediahost::MediaStreamRegistry> registry;
    std::unique_ptr<axtp::mediahost::MediaCloseCoordinator> closeCoordinator;
    std::unique_ptr<axtp::HidTransport> transport;
    std::unique_ptr<axtp::AxtpEndpoint<axtp::BasicBroker<>>> endpoint;

    std::unique_ptr<axtp::BasicBroker<>> wsBroker;
    std::unique_ptr<axtp::WebSocketTransport> wsTransport;
    std::unique_ptr<axtp::AxtpEndpoint<axtp::BasicBroker<>>> wsEndpoint;
    std::unique_ptr<axtp::WebSocketJsonRpcAdapter> wsAdapter;
};

HidAxtpRuntimeHost::HidAxtpRuntimeHost()
    : impl_(new Impl())
{
}

HidAxtpRuntimeHost::~HidAxtpRuntimeHost()
{
    Shutdown();
    delete impl_;
    impl_ = nullptr;
}

HRESULT HidAxtpRuntimeHost::Initialize(const HidAppOptions& options)
{
    return impl_->Initialize(options);
}

int HidAxtpRuntimeHost::Run()
{
    return impl_->Run();
}

void HidAxtpRuntimeHost::Shutdown()
{
    if (impl_ != nullptr) {
        impl_->Shutdown();
    }
}
