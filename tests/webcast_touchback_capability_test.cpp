#include "webcast/TouchbackCapabilities.h"
#include <stdexcept>
using namespace nearcast::webcast;
static void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
    const auto caps = WebCastTouchbackCapabilities();
    check(caps.controlVersion == 1 && caps.profile == "axtp.touchback.v1", "WebCast advertises the frozen profile");
    check(caps.supportsProtocol("webcast") && !caps.supportsProtocol("airplay"), "only WebCast advertises touchback");
    check(caps.maxFrameBytes == 1024 * 1024 && caps.maxBatchRecords == 1024, "limits are bounded");
    check(!AirPlaySupportsTouchback() && TouchbackVersionSupported(1) && !TouchbackVersionSupported(2), "AirPlay and unknown versions reject");
    return 0;
}
