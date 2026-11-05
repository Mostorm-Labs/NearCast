#include "webcast/TouchbackCapabilities.h"

namespace nearcast::webcast {
TouchbackCapabilitySnapshot WebCastTouchbackCapabilities() { TouchbackCapabilitySnapshot value;value.contractFingerprint=NEARCAST_INPUT_CONTRACT_FINGERPRINT;return value; }
bool AirPlaySupportsTouchback() noexcept { return false; }
bool TouchbackVersionSupported(std::uint32_t version) noexcept { return version == 1; }
}
