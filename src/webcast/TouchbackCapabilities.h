#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nearcast::webcast {

struct TouchbackCapabilitySnapshot {
    std::uint32_t controlVersion = 1;
    std::string profile = "axtp.touchback.v1";
    std::size_t maxFrameBytes = 1024 * 1024;
    std::size_t maxBatchRecords = 1024;
    std::size_t maxInFlightFrames = 128;
    std::size_t maxContacts = 32;
    std::size_t maxQueueBytes = 2 * 1024 * 1024;
    bool supportsProtocol(const std::string& protocol) const noexcept { return protocol == "webcast"; }
};

TouchbackCapabilitySnapshot WebCastTouchbackCapabilities();
bool AirPlaySupportsTouchback() noexcept;
bool TouchbackVersionSupported(std::uint32_t version) noexcept;

} // namespace nearcast::webcast
