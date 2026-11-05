#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nearcast::webcast {

struct TouchbackCapabilitySnapshot {
    std::uint32_t controlVersion = 1;
    std::string profile = "AXTP-TYPED-INPUT-V1";
    std::string format = "input-sample-v1";
    std::string contractFingerprint;
    std::size_t maxFrameBytes = 4096;
    std::size_t maxDataBytes = 4096;
    std::size_t maxInFlightFrames = 128;
    std::size_t maxContacts = 32;
    std::size_t maxQueueBytes = 2 * 1024 * 1024;
    bool supportsProtocol(const std::string& protocol) const noexcept { return protocol == "webcast"; }
};

TouchbackCapabilitySnapshot WebCastTouchbackCapabilities();
bool AirPlaySupportsTouchback() noexcept;
bool TouchbackVersionSupported(std::uint32_t version) noexcept;

} // namespace nearcast::webcast
