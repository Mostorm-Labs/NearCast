#include "airplay/AirPlayOverlayStatus.h"

#include <iostream>
#include <string>

namespace {

bool ExpectEqual(const std::string& actual, const std::string& expected, const char* name)
{
    if (actual == expected) {
        return true;
    }
    std::cerr << name << " mismatch\nexpected: " << expected << "\nactual:   " << actual << "\n";
    return false;
}

} // namespace

int main()
{
    AirPlayOverlayStatus pending;
    pending.state = "registering";
    pending.registrationState = "registering";
    pending.servicePort = 50123;
    if (!ExpectEqual(
            FormatAirPlayOverlayText(pending),
            "airplay state/port registering/50123\nmdns/pin <pending>/----",
            "pending")) {
        return 1;
    }

    AirPlayOverlayStatus ready;
    ready.state = "ready";
    ready.registrationState = "registered";
    ready.serviceName = "nearcast-ab12";
    ready.servicePort = 50123;
    ready.pinCode = "4837";
    ready.pinAvailable = true;
    if (!ExpectEqual(
            FormatAirPlayOverlayText(ready),
            "airplay state/port ready/50123\nmdns/pin nearcast-ab12/4837",
            "ready")) {
        return 1;
    }

    AirPlayOverlayStatus stopped = ready;
    stopped.state = "stopped";
    stopped.serviceName.clear();
    stopped.servicePort = 0;
    stopped.pinAvailable = false;
    if (!ExpectEqual(
            FormatAirPlayOverlayText(stopped),
            "airplay state/port stopped/----\nmdns/pin <pending>/----",
            "stopped")) {
        return 1;
    }

    AirPlayOverlayStatus failed = ready;
    failed.state = "failed";
    failed.registrationState = "failed";
    failed.registrationErrorCode = -65563;
    failed.servicePort = 0;
    failed.pinAvailable = false;
    if (!ExpectEqual(
            FormatAirPlayOverlayText(failed),
            "airplay state/port failed/----\nmdns/pin nearcast-ab12/----",
            "failed")) {
        return 1;
    }

    AirPlayOverlayStatus rotated = ready;
    rotated.pinCode = "7291";
    if (!ExpectEqual(
            FormatAirPlayOverlayText(rotated),
            "airplay state/port ready/50123\nmdns/pin nearcast-ab12/7291",
            "rotated-pin")) {
        return 1;
    }

    AirPlayOverlayStatus unicode = ready;
    unicode.serviceName = "会议室接收端-nearcast-extra";
    const std::string formatted = FormatAirPlayOverlayText(unicode);
    if (formatted.find("\xEF\xBF\xBD") != std::string::npos || formatted.find("...") == std::string::npos) {
        std::cerr << "UTF-8 truncation was not safe or did not truncate\n";
        return 1;
    }

    return 0;
}
