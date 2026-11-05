#include "webcast/TouchbackCapabilities.h"
#include <stdexcept>
using namespace nearcast::webcast;
static void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
    const auto caps = WebCastTouchbackCapabilities();
    check(caps.controlVersion == 1 && caps.profile == "AXTP-TYPED-INPUT-V1" && caps.format=="input-sample-v1", "WebCast advertises the adopted typed profile");
    check(caps.supportsProtocol("webcast") && !caps.supportsProtocol("airplay"), "only WebCast advertises touchback");
    check(caps.maxFrameBytes==4096 && caps.maxDataBytes==4096 && caps.maxContacts==32, "R2 data, frame and actual producer limits are distinct");
    check(caps.contractFingerprint=="feac6fa2a4b9c927708c077746166259ffeb7d5f06dc6972b29f1fc30954c2d0","product context uses exact development input binding");
    check(!AirPlaySupportsTouchback() && TouchbackVersionSupported(1) && !TouchbackVersionSupported(2), "AirPlay and unknown versions reject");
    return 0;
}
