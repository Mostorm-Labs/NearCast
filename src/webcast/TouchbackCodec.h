#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace nearcast::webcast {

struct ByteView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

enum class TouchbackFrameKind : std::uint8_t {
    Batch = 0,
    Capability = 1,
    Bind = 2,
    Reset = 3,
    ResetAck = 4,
    Ack = 5,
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
    std::uint16_t dtMs = 0;
    std::uint16_t recordFlags = 0;
};

struct TouchbackFrame {
    TouchbackFrameKind kind = TouchbackFrameKind::Batch;
    std::uint16_t flags = 0;
    std::uint32_t epoch = 0;
    std::uint32_t sequence = 0;
    std::vector<TouchbackRecord> records;
    std::vector<std::uint8_t> controlPayload;
};

// Returns an empty vector when the frame cannot be represented within the
// negotiated bounds. The wire format is little-endian and has no padding.
std::vector<std::uint8_t> EncodeTouchbackFrame(const TouchbackFrame& frame,
                                               std::size_t maxBytes,
                                               std::size_t maxRecords);

// Returns nullopt for malformed, unsupported, corrupted, or over-limit input.
std::optional<TouchbackFrame> DecodeTouchbackFrame(ByteView bytes,
                                                   std::size_t maxBytes,
                                                   std::size_t maxRecords);

} // namespace nearcast::webcast
