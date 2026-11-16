#include "webcast/TouchbackCapabilities.h"
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>
using namespace nearcast::webcast;
static void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main(int argc, char** argv) { try {
    check(argc == 2, "protocol input lock path is required");
    std::ifstream input(argv[1]);
    const auto binding = nlohmann::json::parse(input);
    const auto caps = WebCastTouchbackCapabilities();
    check(caps.controlVersion == 1 && caps.profile == "AXTP-TYPED-INPUT-V1" && caps.format=="input-sample-v1", "WebCast advertises the adopted typed profile");
    check(caps.supportsProtocol("webcast") && !caps.supportsProtocol("airplay"), "only WebCast advertises touchback");
    check(caps.maxFrameBytes==4096 && caps.maxDataBytes==4096 && caps.maxContacts==32, "R2 data, frame and actual producer limits are distinct");
    check(caps.contractFingerprint==binding.at("snapshotSha256").get<std::string>(),"product context uses exact development input binding");
    check(!AirPlaySupportsTouchback() && TouchbackVersionSupported(1) && !TouchbackVersionSupported(2), "AirPlay and unknown versions reject");
    return 0;
} catch(const std::exception& error) { std::cerr << error.what() << '\n'; return 1; } }
