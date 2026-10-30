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
    frame.epoch = 0x11223344;
    frame.sequence = 100;
    frame.records.push_back({7, TouchbackPhase::Down, 3, 0x1234, 0xabcd, 0x0201, 9, 0x0040});
    frame.records.push_back({7, TouchbackPhase::Move, 3, 0x1235, 0xabce, 0x0201, 8, 0x0040});
    const auto encoded = EncodeTouchbackFrame(frame, 4096, 8);
    check(encoded.size() == 28 + 2 * 16, "encoded frame has exact header and record sizes");
    check(encoded[0] == 0x42 && encoded[1] == 0x54, "magic is little-endian TB");
    check(encoded[6] == 28 && encoded[7] == 0, "header length is 28");
    check(encoded[8] == 0x44 && encoded[9] == 0x33 && encoded[10] == 0x22 && encoded[11] == 0x11, "epoch is little-endian");
    check(encoded[12] == 100 && encoded[13] == 0, "sequence is encoded in header");
    check(encoded[20] == 32 && encoded[21] == 0 && encoded[22] == 0 && encoded[23] == 0, "payload length matches records");
    const auto decoded = DecodeTouchbackFrame(ByteView{encoded.data(), encoded.size()}, 4096, 8);
    check(decoded.has_value() && decoded->records.size() == 2, "round trip decodes records");
    check(decoded->records[1].phase == TouchbackPhase::Move && decoded->records[1].x == 0x1235, "record values round trip");

    auto corrupt = encoded;
    corrupt.back() ^= 0x01;
    check(!DecodeTouchbackFrame(ByteView{corrupt.data(), corrupt.size()}, 4096, 8), "crc rejects corruption");
    auto badLength = encoded;
    badLength[20] = 0xff;
    check(!DecodeTouchbackFrame(ByteView{badLength.data(), badLength.size()}, 4096, 8), "declared payload length is checked");
    check(!DecodeTouchbackFrame(ByteView{encoded.data(), encoded.size() - 1}, 4096, 8), "truncated frame is rejected");
    check(EncodeTouchbackFrame(frame, 28 + 16, 8).empty(), "record count and byte limits reject oversized batch");

    TouchbackFrame control;
    control.kind = TouchbackFrameKind::Bind;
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
