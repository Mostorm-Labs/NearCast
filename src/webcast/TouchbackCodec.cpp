#include "webcast/TouchbackCodec.h"

#include <algorithm>
#include <limits>

namespace nearcast::webcast {
namespace {
constexpr std::uint16_t kMagic = 0x5442;
constexpr std::uint8_t kVersion = 1;
constexpr std::size_t kHeaderBytes = 28;
constexpr std::size_t kRecordBytes = 16;

bool validKind(std::uint8_t value) { return value <= static_cast<std::uint8_t>(TouchbackFrameKind::Ack); }
bool validPhase(std::uint8_t value) { return value <= static_cast<std::uint8_t>(TouchbackPhase::Cancel); }

void put16(std::vector<std::uint8_t>& out, std::size_t offset, std::uint16_t value) {
    out[offset] = static_cast<std::uint8_t>(value);
    out[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}
void put32(std::vector<std::uint8_t>& out, std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i != 4; ++i) out[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
}
std::uint16_t get16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>(data[0]) | static_cast<std::uint16_t>(data[1]) << 8;
}
std::uint32_t get32(const std::uint8_t* data) {
    return static_cast<std::uint32_t>(data[0]) |
           static_cast<std::uint32_t>(data[1]) << 8 |
           static_cast<std::uint32_t>(data[2]) << 16 |
           static_cast<std::uint32_t>(data[3]) << 24;
}
std::uint32_t crc32(ByteView bytes) {
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0; i < bytes.size; ++i) {
        crc ^= bytes.data[i];
        for (unsigned bit = 0; bit != 8; ++bit) {
            const auto mask = static_cast<std::uint32_t>(-(static_cast<std::int32_t>(crc & 1u)));
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }
    return ~crc;
}
bool checkedAdd(std::size_t a, std::size_t b, std::size_t& result) {
    if (b > std::numeric_limits<std::size_t>::max() - a) return false;
    result = a + b;
    return true;
}
void put64(std::vector<std::uint8_t>& out, std::size_t offset, std::uint64_t value) {
    for (unsigned i = 0; i != 8; ++i) out[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
}
std::uint64_t get64(const std::uint8_t* data) {
    std::uint64_t value = 0;
    for (unsigned i = 0; i != 8; ++i) value |= static_cast<std::uint64_t>(data[i]) << (i * 8);
    return value;
}
bool validString(const std::string& value, std::size_t max) {
    return !value.empty() && value.size() <= max && value.find('\0') == std::string::npos;
}
}

std::vector<std::uint8_t> EncodeTouchbackFrame(const TouchbackFrame& frame,
                                               std::size_t maxBytes,
                                               std::size_t maxRecords) {
    const auto kind = static_cast<std::uint8_t>(frame.kind);
    const bool batch = frame.kind == TouchbackFrameKind::Batch;
    if (!validKind(kind) || (batch && frame.records.size() > maxRecords) || frame.records.size() > 0xffffu ||
        frame.controlPayload.size() > std::numeric_limits<std::uint32_t>::max()) return {};
    if (batch && !frame.controlPayload.empty()) return {};
    if (!batch && !frame.records.empty()) return {};
    if (batch) for (const auto& record : frame.records) if (!validPhase(static_cast<std::uint8_t>(record.phase))) return {};
    std::size_t payloadSize = frame.controlPayload.size();
    if (batch) {
        if (frame.records.size() > std::numeric_limits<std::size_t>::max() / kRecordBytes) return {};
        payloadSize = frame.records.size() * kRecordBytes;
    }
    std::size_t total = 0;
    if (!checkedAdd(kHeaderBytes, payloadSize, total) || total > maxBytes || total > std::numeric_limits<std::uint32_t>::max()) return {};
    std::vector<std::uint8_t> out(total, 0);
    put16(out, 0, kMagic);
    out[2] = kVersion;
    out[3] = kind;
    put16(out, 4, frame.flags);
    put16(out, 6, static_cast<std::uint16_t>(kHeaderBytes));
    put32(out, 8, frame.epoch);
    put32(out, 12, frame.sequence);
    put16(out, 16, static_cast<std::uint16_t>(frame.records.size()));
    put16(out, 18, 0);
    put32(out, 20, static_cast<std::uint32_t>(payloadSize));
    if (batch) {
        std::size_t offset = kHeaderBytes;
        for (const auto& record : frame.records) {
            put16(out, offset, record.contactId);
            out[offset + 2] = static_cast<std::uint8_t>(record.phase);
            out[offset + 3] = record.buttons;
            put16(out, offset + 4, record.x);
            put16(out, offset + 6, record.y);
            put16(out, offset + 8, record.modifiers);
            put16(out, offset + 10, record.dtMs);
            put16(out, offset + 12, record.recordFlags);
            put16(out, offset + 14, 0);
            offset += kRecordBytes;
        }
    } else {
        std::copy(frame.controlPayload.begin(), frame.controlPayload.end(), out.begin() + kHeaderBytes);
    }
    put32(out, 24, 0);
    put32(out, 24, crc32(ByteView{out.data(), out.size()}));
    return out;
}

std::optional<TouchbackFrame> DecodeTouchbackFrame(ByteView bytes,
                                                   std::size_t maxBytes,
                                                   std::size_t maxRecords) {
    if (!bytes.data || bytes.size < kHeaderBytes || bytes.size > maxBytes) return std::nullopt;
    if (get16(bytes.data) != kMagic || bytes.data[2] != kVersion || !validKind(bytes.data[3]) ||
        get16(bytes.data + 6) != kHeaderBytes || get16(bytes.data + 18) != 0) return std::nullopt;
    const auto kind = static_cast<TouchbackFrameKind>(bytes.data[3]);
    const auto count = get16(bytes.data + 16);
    const auto payload = get32(bytes.data + 20);
    const bool batch = kind == TouchbackFrameKind::Batch;
    if (count > maxRecords || (!batch && count != 0)) return std::nullopt;
    std::size_t expected = 0;
    const auto expectedPayload = batch ? static_cast<std::size_t>(count) * kRecordBytes : static_cast<std::size_t>(payload);
    if (!checkedAdd(kHeaderBytes, expectedPayload, expected) || expected != bytes.size || payload != expectedPayload) return std::nullopt;
    auto mutableCopy = std::vector<std::uint8_t>(bytes.data, bytes.data + bytes.size);
    const auto expectedCrc = get32(bytes.data + 24);
    put32(mutableCopy, 24, 0);
    if (crc32(ByteView{mutableCopy.data(), mutableCopy.size()}) != expectedCrc) return std::nullopt;
    TouchbackFrame frame;
    frame.kind = kind;
    frame.flags = get16(bytes.data + 4);
    frame.epoch = get32(bytes.data + 8);
    frame.sequence = get32(bytes.data + 12);
    if (batch) {
        frame.records.reserve(count);
        for (std::size_t offset = kHeaderBytes; offset < bytes.size; offset += kRecordBytes) {
            if (!validPhase(bytes.data[offset + 2]) || get16(bytes.data + offset + 14) != 0) return std::nullopt;
            frame.records.push_back({get16(bytes.data + offset), static_cast<TouchbackPhase>(bytes.data[offset + 2]),
                bytes.data[offset + 3], get16(bytes.data + offset + 4), get16(bytes.data + offset + 6),
                get16(bytes.data + offset + 8), get16(bytes.data + offset + 10), get16(bytes.data + offset + 12)});
        }
    } else {
        frame.controlPayload.assign(bytes.data + kHeaderBytes, bytes.data + bytes.size);
    }
    return frame;
}

std::vector<std::uint8_t> EncodeTouchbackBindPayload(const TouchbackBindPayload& payload) {
    if (!validString(payload.runtimeInstanceId, 128) || !validString(payload.sessionId, 128) ||
        !validString(payload.bindingToken, 128) || payload.sessionGeneration == 0 || payload.bindingGeneration == 0 ||
        payload.lifecycleGeneration == 0) return {};
    const auto size = std::size_t{6} + payload.runtimeInstanceId.size() + payload.sessionId.size() + payload.bindingToken.size() +
        std::size_t{8} + 4 + 8 + 8;
    if (size > 1024) return {};
    std::vector<std::uint8_t> out(size, 0); std::size_t offset = 0;
    const auto putString = [&](const std::string& value) { put16(out, offset, static_cast<std::uint16_t>(value.size())); offset += 2; std::copy(value.begin(), value.end(), out.begin() + offset); offset += value.size(); };
    putString(payload.runtimeInstanceId); putString(payload.sessionId); putString(payload.bindingToken);
    put64(out, offset, payload.sessionGeneration); offset += 8; put32(out, offset, payload.slotId); offset += 4;
    put64(out, offset, payload.bindingGeneration); offset += 8; put64(out, offset, payload.lifecycleGeneration);
    return out;
}

std::optional<TouchbackBindPayload> DecodeTouchbackBindPayload(ByteView bytes) {
    if (!bytes.data || bytes.size < 6 + 8 + 4 + 8 + 8 || bytes.size > 1024) return std::nullopt;
    std::size_t offset = 0;
    const auto readString = [&]() -> std::optional<std::string> {
        if (offset + 2 > bytes.size) return std::nullopt; const auto length = get16(bytes.data + offset); offset += 2;
        if (!length || length > 128 || offset + length > bytes.size) return std::nullopt;
        std::string value(reinterpret_cast<const char*>(bytes.data + offset), length); offset += length; return value;
    };
    auto runtime = readString(); auto session = readString(); auto token = readString();
    if (!runtime || !session || !token || offset + 8 + 4 + 8 + 8 != bytes.size || !validString(*runtime, 128) || !validString(*session, 128) || !validString(*token, 128)) return std::nullopt;
    TouchbackBindPayload out{*runtime, *session, *token, get64(bytes.data + offset), 0, 0, 0}; offset += 8;
    out.slotId = get32(bytes.data + offset); offset += 4; out.bindingGeneration = get64(bytes.data + offset); offset += 8; out.lifecycleGeneration = get64(bytes.data + offset);
    if (!out.sessionGeneration || !out.bindingGeneration || !out.lifecycleGeneration) return std::nullopt;
    return out;
}
}
