#include "webcast/TouchbackCapabilities.h"

namespace nearcast::webcast {
TouchbackCapabilitySnapshot WebCastTouchbackCapabilities() { return {}; }
bool AirPlaySupportsTouchback() noexcept { return false; }
bool TouchbackVersionSupported(std::uint32_t version) noexcept { return version == 1; }
}
