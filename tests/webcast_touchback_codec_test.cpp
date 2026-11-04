#include "webcast/TouchbackCodec.h"
#include <cstdint>
#include <stdexcept>
#include <vector>

using namespace nearcast::webcast;
static void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

int main() {
    TouchbackFrame frame;
    frame.kind = TouchbackFrameKind::Batch;
    frame.flags = 0x0102;
    frame.streamId = 0x01020304;
    frame.epoch = 0x11223344;
    frame.sequence = 100;
    frame.cursor = 0x0102030405060708ULL;
    frame.canvasToken = 0x0a0b0c0d;
    frame.geometryToken = 0x1a1b1c1d;
    frame.records.push_back({7, TouchbackPhase::Down, 3, 0x1234, 0xabcd, 0x0201, -9, 9, 0x0040});
    frame.records.push_back({7, TouchbackPhase::Move, 3, 0x1235, 0xabce, 0x0201, 8, 8, 0x0040});
    const auto encoded = EncodeTouchbackFrame(frame, 4096, 8);
    check(encoded.size() == 16 + 28 + 2 * 16, "encoded frame includes the standard AXTP STREAM header");
    check(encoded[0] == 0x01 && encoded[1] == 0x02 && encoded[2] == 0x03 && encoded[3] == 0x04, "stream id is big-endian");
    check(encoded[4] == 0 && encoded[5] == 0 && encoded[6] == 0 && encoded[7] == 100, "stream sequence is big-endian");
    check(encoded[8] == 0x01 && encoded[9] == 0x02 && encoded[10] == 0x03 && encoded[15] == 0x08, "stream cursor is big-endian");
    check(encoded[16] == 0x54 && encoded[17] == 0x42, "touch batch magic is big-endian TB");
    check(encoded[22] == 0 && encoded[23] == 28, "touch batch header length is big-endian");
    check(encoded[24] == 0x11 && encoded[25] == 0x22 && encoded[26] == 0x33 && encoded[27] == 0x44, "epoch is big-endian");
    check(encoded[28] == 0x0a && encoded[29] == 0x0b && encoded[30] == 0x0c && encoded[31] == 0x0d, "canvas token is encoded");
    check(encoded[32] == 0x1a && encoded[33] == 0x1b && encoded[34] == 0x1c && encoded[35] == 0x1d, "geometry token is encoded");
    check(encoded[38] == 0 && encoded[39] == 32, "payload length matches records");
    const auto decoded = DecodeTouchbackFrame(ByteView{encoded.data(), encoded.size()}, 4096, 8);
    check(decoded.has_value() && decoded->records.size() == 2, "round trip decodes records");
    check(decoded->streamId == frame.streamId && decoded->cursor == frame.cursor && decoded->canvasToken == frame.canvasToken && decoded->geometryToken == frame.geometryToken, "stream and geometry values round trip");
    check(decoded->records[1].phase == TouchbackPhase::Move && decoded->records[1].x == 0x1235 && decoded->records[0].wheel == -9, "record values round trip");

    auto corrupt = encoded;
    corrupt.back() ^= 0x01;
    check(!DecodeTouchbackFrame(ByteView{corrupt.data(), corrupt.size()}, 4096, 8), "crc rejects corruption");
    auto badLength = encoded;
    badLength[20] = 0xff;
    check(!DecodeTouchbackFrame(ByteView{badLength.data(), badLength.size()}, 4096, 8), "declared payload length is checked");
    check(!DecodeTouchbackFrame(ByteView{encoded.data(), encoded.size() - 1}, 4096, 8), "truncated frame is rejected");
    check(EncodeTouchbackFrame(frame, 16 + 28 + 16, 8).empty(), "record count and byte limits reject oversized batch");

    TouchbackFrame control;
    control.kind = TouchbackFrameKind::Bind;
    control.streamId = frame.streamId;
    control.epoch = 9;
    control.controlPayload = {1, 2, 3};
    const auto controlBytes = EncodeTouchbackFrame(control, 4096, 8);
    const auto controlDecoded = DecodeTouchbackFrame(ByteView{controlBytes.data(), controlBytes.size()}, 4096, 8);
    check(controlDecoded.has_value() && controlDecoded->controlPayload == control.controlPayload, "control payload round trips");
    const TouchbackBindPayload bind{"runtime-a", "session-a", "opaque-token", 4, 2, 8, 11};
    const auto bindBytes = EncodeTouchbackBindPayload(bind);
    const auto bindDecoded = DecodeTouchbackBindPayload(ByteView{bindBytes.data(), bindBytes.size()});
    check(bindDecoded.has_value() && bindDecoded->runtimeInstanceId == bind.runtimeInstanceId && bindDecoded->sessionId == bind.sessionId &&
        bindDecoded->bindingToken == bind.bindingToken && bindDecoded->sessionGeneration == 4 && bindDecoded->slotId == 2 &&
        bindDecoded->bindingGeneration == 8 && bindDecoded->lifecycleGeneration == 11, "bind payload fences exact owner");
    return 0;
}
