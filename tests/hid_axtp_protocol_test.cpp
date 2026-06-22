#include <cassert>
#include <string>
#include <vector>

#include "profiles/media/media_host.hpp"
#include "core/protocol/wire/inbound_processor.hpp"
#include "core/protocol/wire/outbound_processor.hpp"
#include "core/runtime/broker/basic_broker.hpp"
#include "core/runtime/endpoint/axtp_endpoint.hpp"
#include "core/runtime/testing/mock_transport.hpp"
#include "core/support/io/byte_writer_sink.hpp"

namespace {

struct CapturingByteWriter final : axtp::IByteWriter {
    axtp::Bytes bytes;

    void writeBytes(const axtp::Byte* data, std::size_t size) override {
        bytes.insert(bytes.end(), data, data + size);
    }
};

struct CountingMediaSink final : axtp::mediahost::IMediaStreamSink {
    std::vector<axtp::mediahost::MediaStreamInfo> opened;
    std::vector<axtp::StreamPayload> chunks;
    std::vector<std::uint32_t> closed;

    void onStreamOpened(const axtp::mediahost::MediaStreamInfo& info) override {
        opened.push_back(info);
    }

    void onStreamChunk(axtp::mediahost::MediaKind, const axtp::StreamPayload& stream) override {
        chunks.push_back(stream);
    }

    void onStreamClosed(axtp::mediahost::MediaKind, std::uint32_t streamId) override {
        closed.push_back(streamId);
    }
};

axtp::Bytes encodeRpc(axtp::RpcPayload payload) {
    CapturingByteWriter writer;
    axtp::OutboundProcessor outbound(writer);
    outbound.sendRpcRequest(std::move(payload));
    return writer.bytes;
}

axtp::Bytes encodeStream(axtp::StreamPayload payload) {
    CapturingByteWriter writer;
    axtp::OutboundProcessor outbound(writer);
    outbound.sendStream(std::move(payload));
    return writer.bytes;
}

axtp::RpcPayload makeJsonRequest(std::uint32_t requestId,
                                 axtp::MethodId methodId,
                                 const char* methodName,
                                 const char* body) {
    axtp::RpcPayload request;
    request.encoding = axtp::RpcEncoding::Json;
    request.op = axtp::RpcOp::Request;
    request.requestId = requestId;
    request.methodOrEventId = static_cast<std::uint16_t>(methodId);
    request.bodyEncoding = axtp::RpcBodyEncoding::None;
    request.meta.sourceProtocol = axtp::SourceProtocol::JsonRpc;
    request.meta.jsonSid = "test";
    request.meta.jsonMethodOrEventName = methodName;
    request.body.assign(body, body + std::char_traits<char>::length(body));
    return request;
}

} // namespace

int main() {
    CountingMediaSink sink;
    axtp::mediahost::MediaHostOptions options;
    options.openMode = axtp::mediahost::OpenMode::ReceiverPull;
    options.streamSink = &sink;

    axtp::mediahost::MediaStreamRegistry registry(options);
    auto opened = registry.registerPulledOpen(
        axtp::mediahost::MediaKind::Video,
        R"({"streamId":4097,"state":"streaming","source":"wireless_cast_video","peerRole":"transmitter","codec":"h264","streamProfile":"media.video","cursorUnit":"timestampUs"})");
    assert(opened.status == axtp::ErrorCode::Success);
    assert(sink.opened.size() == 1);
    assert(sink.opened.front().streamId == 4097);

    axtp::StreamPayload first;
    first.streamId = 4097;
    first.seqId = 0;
    first.cursor = 1000;
    first.data = {0x00, 0x00, 0x01, 0x65};
    registry.handleStream(first);

    axtp::StreamPayload duplicate = first;
    registry.handleStream(duplicate);

    axtp::StreamPayload gap = first;
    gap.seqId = 3;
    gap.cursor = 4000;
    registry.handleStream(gap);

    auto stats = registry.stats();
    assert(stats.videoChunks == 3);
    assert(stats.videoBytes == 12);
    assert(stats.duplicateSeq == 1);
    assert(stats.seqGaps == 1);
    assert(sink.chunks.size() == 3);

    {
        axtp::BasicBroker<> broker;
        axtp::mediahost::installMediaHostHandlers(broker, registry);
        axtp::AxtpEndpoint endpoint(broker);
        axtp::MockTransport transport;
        endpoint.attachTransport(transport);
        transport.open();

        transport.injectIncoming(encodeRpc(makeJsonRequest(
            77,
            axtp::MethodId::VideoCloseStream,
            "video.closeStream",
            R"({"streamId":4097,"peerRole":"transmitter"})")));
        endpoint.poll(8);
        stats = registry.stats();
        assert(sink.closed.size() == 1);
        assert(sink.closed.front() == 4097);

        transport.injectIncoming(encodeStream(axtp::StreamPayload{4097, 4, 5000, {}, {0x00}}));
        endpoint.poll(8);
        stats = registry.stats();
        assert(stats.unknownChunks == 1);
    }

    return 0;
}
