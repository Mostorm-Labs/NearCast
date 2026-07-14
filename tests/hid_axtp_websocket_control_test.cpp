#include <cassert>
#include <cstdint>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "profiles/media/media_control_bridge.hpp"
#include "profiles/media/media_host.hpp"
#include "core/protocol/generated/axtp_ids_generated.h"
#include "core/runtime/broker/basic_broker.hpp"
#include "transports/websocket/ix/websocket_transport.hpp"

namespace {

axtp::Bytes BytesFromString(const std::string& text)
{
    return axtp::Bytes(text.begin(), text.end());
}

axtp::BrokerResult Dispatch(
    axtp::BasicBroker<>& broker,
    std::uint32_t methodId,
    const char* methodName,
    const char* body)
{
    static std::uint32_t requestId = 9000;

    axtp::BrokerTask task;
    task.type = axtp::BrokerTaskType::RpcRequest;
    task.rpc.encoding = axtp::RpcEncoding::Json;
    task.rpc.op = axtp::RpcOp::Request;
    task.rpc.requestId = ++requestId;
    task.rpc.methodOrEventId = methodId;
    task.rpc.bodyEncoding = axtp::RpcBodyEncoding::None;
    task.rpc.meta.sourceProtocol = axtp::SourceProtocol::JsonRpc;
    task.rpc.meta.jsonSid = "ws-test";
    task.rpc.meta.jsonMethodOrEventName = methodName;
    task.rpc.body = BytesFromString(body);

    broker.submit(std::move(task));
    broker.poll(4);

    auto result = broker.pollResult();
    assert(result.has_value());
    return std::move(*result);
}

nlohmann::json ResponseBody(const axtp::BrokerResult& result)
{
    if (result.rpc.body.empty()) {
        return nlohmann::json::object();
    }
    return nlohmann::json::parse(std::string(result.rpc.body.begin(), result.rpc.body.end()));
}

} // namespace

int main()
{
    // The deprecated 7010 characterization target must still prove that its
    // loopback WebSocket provider can acquire and release an ephemeral port.
    // This is intentionally isolated from the product's Axent 7020 endpoint.
    {
        axtp::WebSocketTransport transport(0, "127.0.0.1");
        transport.open();
        assert(transport.localPort() != 0);
        transport.close();
        assert(transport.localPort() == 0);
    }

    axtp::BasicBroker<> broker;

    int openCalls = 0;
    int closeCalls = 0;
    int keyFrameCalls = 0;
    int forwardCalls = 0;

    axtp::mediahost::MediaControlCallbacks callbacks;
    callbacks.openStream = [&](axtp::mediahost::MediaKind kind, nlohmann::json params) {
        ++openCalls;
        if (kind == axtp::mediahost::MediaKind::Video) {
            assert(params.at("source") == "wireless_cast");
            return axtp::mediahost::MediaControlResult{
                axtp::ErrorCode::Success,
                nlohmann::json{{"streamId", 0x1001}, {"state", "streaming"}}};
        }
        assert(params.at("source") == "wireless_cast_audio");
        return axtp::mediahost::MediaControlResult{
            axtp::ErrorCode::Success,
            nlohmann::json{{"streamId", 0x2001}, {"state", "streaming"}}};
    };
    callbacks.closeStream = [&](axtp::mediahost::MediaKind kind, nlohmann::json params) {
        ++closeCalls;
        assert(kind == axtp::mediahost::MediaKind::Audio);
        assert(params.at("streamId") == 0x2001);
        return axtp::mediahost::MediaControlResult{
            axtp::ErrorCode::Success,
            nlohmann::json{{"streamId", 0x2001}, {"state", "closed"}}};
    };
    callbacks.requestKeyFrame = [&](nlohmann::json params) {
        ++keyFrameCalls;
        assert(params.at("streamId") == 0x1001);
        return axtp::mediahost::MediaControlResult{
            axtp::ErrorCode::Success,
            nlohmann::json{{"accepted", true}, {"streamId", 0x1001}}};
    };
    callbacks.forwardRpc = [&](std::uint16_t methodId, const char* methodName, nlohmann::json params) {
        ++forwardCalls;
        assert(methodId == static_cast<std::uint16_t>(axtp::MethodId::VideoGetStreamState));
        assert(std::string(methodName) == "video.getStreamState");
        assert(params.at("streamId") == 0x1001);
        return axtp::mediahost::MediaControlResult{
            axtp::ErrorCode::Success,
            nlohmann::json{{"streamId", 0x1001}, {"state", "streaming"}}};
    };

    axtp::mediahost::installMediaControlBridge(broker, std::move(callbacks));

    auto videoOpen = Dispatch(
        broker,
        static_cast<std::uint16_t>(axtp::MethodId::VideoOpenStream),
        "video.openStream",
        R"({"source":"wireless_cast"})");
    assert(videoOpen.type == axtp::BrokerResultType::RpcResponse);
    assert(videoOpen.rpc.statusCode == axtp::ErrorCode::Success);
    assert(ResponseBody(videoOpen).at("streamId") == 0x1001);

    auto audioOpen = Dispatch(
        broker,
        static_cast<std::uint16_t>(axtp::MethodId::AudioOpenStream),
        "audio.openStream",
        R"({"source":"wireless_cast_audio"})");
    assert(audioOpen.type == axtp::BrokerResultType::RpcResponse);
    assert(audioOpen.rpc.statusCode == axtp::ErrorCode::Success);
    assert(ResponseBody(audioOpen).at("streamId") == 0x2001);

    auto state = Dispatch(
        broker,
        static_cast<std::uint16_t>(axtp::MethodId::VideoGetStreamState),
        "video.getStreamState",
        R"({"streamId":4097})");
    assert(state.type == axtp::BrokerResultType::RpcResponse);
    assert(state.rpc.statusCode == axtp::ErrorCode::Success);
    assert(ResponseBody(state).at("state") == "streaming");

    auto keyFrame = Dispatch(
        broker,
        static_cast<std::uint16_t>(axtp::MethodId::VideoRequestKeyFrame),
        "video.requestKeyFrame",
        R"({"streamId":4097})");
    assert(keyFrame.type == axtp::BrokerResultType::RpcResponse);
    assert(keyFrame.rpc.statusCode == axtp::ErrorCode::Success);
    assert(ResponseBody(keyFrame).at("accepted") == true);

    auto audioClose = Dispatch(
        broker,
        static_cast<std::uint16_t>(axtp::MethodId::AudioCloseStream),
        "audio.closeStream",
        R"({"streamId":8193})");
    assert(audioClose.type == axtp::BrokerResultType::RpcResponse);
    assert(audioClose.rpc.statusCode == axtp::ErrorCode::Success);
    assert(ResponseBody(audioClose).at("state") == "closed");

    auto privateMethod = Dispatch(
        broker,
        0x7F01,
        "product.startHidStream",
        R"({})");
    assert(privateMethod.type == axtp::BrokerResultType::RpcError);
    assert(privateMethod.rpc.statusCode == axtp::ErrorCode::RpcMethodNotFound);

    assert(openCalls == 2);
    assert(closeCalls == 1);
    assert(keyFrameCalls == 1);
    assert(forwardCalls == 1);
    return 0;
}
