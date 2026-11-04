#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nearcast::webcast {

struct ByteView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

enum class TouchbackFrameKind : std::uint8_t {
    Batch = 0,
    Reset = 1,
    Close = 2,
    Bind = 3,
    Capability = 4,
};

enum class TouchbackPhase : std::uint8_t {
    Down = 0,
    Move = 1,
    Up = 2,
    Cancel = 3,
};

struct TouchbackRecord {
    std::uint16_t contactId = 0;
    TouchbackPhase phase = TouchbackPhase::Move;
    std::uint8_t buttons = 0;
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    std::uint16_t modifiers = 0;
    std::int16_t wheel = 0;
    std::uint16_t dtMs = 0;
    std::uint16_t recordFlags = 0;
};

struct TouchbackFrame {
    TouchbackFrameKind kind = TouchbackFrameKind::Batch;
    std::uint32_t streamId = 0;
    std::uint64_t cursor = 0;
    std::uint16_t flags = 0;
    std::uint32_t epoch = 0;
    std::uint32_t sequence = 0;
    std::uint32_t canvasToken = 0;
    std::uint32_t geometryToken = 0;
    std::vector<TouchbackRecord> records;
    std::vector<std::uint8_t> controlPayload;
};

// The bind control payload is a compact, length-prefixed little-endian
// descriptor. It keeps the authenticated DataChannel binary while allowing a
// sender to verify the exact presentation owner without relying on a peer
// supplied array index or display name.
struct TouchbackBindPayload {
    std::string runtimeInstanceId;
    std::string sessionId;
    std::string bindingToken;
    std::uint64_t sessionGeneration = 0;
    std::uint32_t slotId = 0;
    std::uint64_t bindingGeneration = 0;
    std::uint64_t lifecycleGeneration = 0;
};

std::vector<std::uint8_t> EncodeTouchbackBindPayload(const TouchbackBindPayload& payload);
std::optional<TouchbackBindPayload> DecodeTouchbackBindPayload(ByteView bytes);

// Returns an empty vector when the frame cannot be represented within the
// negotiated bounds. The AXTP STREAM and TouchBatch wire fields are big-endian.
std::vector<std::uint8_t> EncodeTouchbackFrame(const TouchbackFrame& frame,
                                               std::size_t maxBytes,
                                               std::size_t maxRecords);

// Returns nullopt for malformed, unsupported, corrupted, or over-limit input.
std::optional<TouchbackFrame> DecodeTouchbackFrame(ByteView bytes,
                                                   std::size_t maxBytes,
                                                   std::size_t maxRecords);

} // namespace nearcast::webcast
