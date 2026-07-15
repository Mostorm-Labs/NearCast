#pragma once

#include <cstdint>
#include <string>

struct AirPlayOverlayStatus {
    std::string state = "disabled";
    std::string registrationState = "stopped";
    std::string serviceName;
    std::uint16_t servicePort = 0;
    int registrationErrorCode = 0;
    std::string pinCode;
    bool pinAvailable = false;
};

std::string FormatAirPlayOverlayText(const AirPlayOverlayStatus& status);
