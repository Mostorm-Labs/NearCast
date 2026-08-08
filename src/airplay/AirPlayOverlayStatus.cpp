#include "airplay/AirPlayOverlayStatus.h"

#include <sstream>
#include <string_view>

namespace {

std::string CompactUtf8(std::string_view value, std::size_t maxBytes)
{
    if (value.size() <= maxBytes) {
        return std::string(value);
    }
    if (maxBytes <= 3) {
        return std::string(maxBytes, '.');
    }

    std::size_t cut = maxBytes - 3;
    while (cut > 0 && (static_cast<unsigned char>(value[cut]) & 0xC0U) == 0x80U) {
        --cut;
    }
    return std::string(value.substr(0, cut)) + "...";
}

} // namespace

std::string FormatAirPlayOverlayText(const AirPlayOverlayStatus& status)
{
    std::ostringstream text;
    text << "airplay state/port "
         << CompactUtf8(status.state.empty() ? "disabled" : status.state, 14)
         << "/";
    if (status.servicePort != 0) {
        text << status.servicePort;
    } else {
        text << "----";
    }

    text << "\nmdns/pin "
         << CompactUtf8(status.serviceName.empty() ? "<pending>" : status.serviceName, 20)
         << "/" << (status.pinAvailable && !status.pinCode.empty() ? status.pinCode : "----");
    return text.str();
}
