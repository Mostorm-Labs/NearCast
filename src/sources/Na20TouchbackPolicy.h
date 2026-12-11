#pragma once
#include <axent/core/types.hpp>
#include <array>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace nearcast::sources {
// Axent's HID discovery preserves descriptor VID/PID in its public device ID:
// hid:<four hex VID>:<four hex PID>[:<serial or path>]. Use that physical
// inventory identity, never product labels or the hashed endpoint ID. A
// current input source and successful stream open remain separate gates.
// NA20 + NT10 always captures a complete desktop display, including an
// extended display. This identity does not imply an upstream OS or a primary
// monitor; the input endpoint must map into the actually captured display.
inline bool IsNa20DesktopInputDevice(const axent::DeviceSnapshot& device){
    if(device.adapter!="axtp"||device.connection.transport!="hid"||!device.connection.online)return false;
    const std::string_view id=device.id;
    if(id.size()<13||id.substr(0,4)!="hid:"||id[8]!=':'||(id.size()>13&&(id[13]!=':'||id.size()==14)))return false;
    const auto parse=[](std::string_view value,std::uint16_t& result){
        const auto parsed=std::from_chars(value.data(),value.data()+value.size(),result,16);
        return parsed.ec==std::errc{}&&parsed.ptr==value.data()+value.size();
    };
    std::uint16_t vid=0,pid=0;
    return parse(id.substr(4,4),vid)&&parse(id.substr(9,4),pid)&&vid==0x0581&&pid==0x2582;
}

inline std::string NormalizeNa20UsbHostOs(std::string_view usbHostOs)
{
    std::string platform(usbHostOs);
    for (auto& ch : platform) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    if (platform == "ipados") return "ios";
    if (platform == "windows" || platform == "macos" || platform == "android" ||
        platform == "ios" || platform == "linux") return platform;
    return {};
}

inline std::optional<std::array<std::uint32_t, 5>> ParseTouchbackFirmwareVersion(std::string_view version)
{
    if (!version.empty() && (version.front() == 'V' || version.front() == 'v')) version.remove_prefix(1);
    const auto revision = version.find(".R.");
    if (revision == std::string_view::npos) return {};
    auto components = version.substr(0, revision);
    const auto build = version.substr(revision + 3);
    const auto parse = [](std::string_view text, std::uint32_t& value) {
        if (text.empty()) return false;
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        return result.ec == std::errc{} && result.ptr == text.data() + text.size();
    };
    std::array<std::uint32_t, 5> parts{};
    if (build.size() != 6 || !parse(build, parts.back()) || !parts.back()) return {};
    for (std::size_t i = 0; i < parts.size() - 1; ++i) {
        const auto dot = components.find('.');
        if (!parse(components.substr(0, dot), parts[i])) return {};
        // Three-component firmware omits the fourth, zero-valued component.
        if (dot == std::string_view::npos) return i >= 2 ? std::optional{parts} : std::nullopt;
        components.remove_prefix(dot + 1);
    }
    return {};
}

struct Na20TouchbackFirmwareStatus {
    bool versionKnown = false;
    bool na20Outdated = false;
    bool tailOutdated = false;
};

inline Na20TouchbackFirmwareStatus CheckNa20TouchbackFirmware(std::string_view na20, std::string_view nt10)
{
    constexpr std::array<std::uint32_t, 5> lastUnsupportedNa20{1, 0, 0, 0, 261112};
    constexpr std::array<std::uint32_t, 5> lastUnsupportedNt10{1, 0, 0, 0, 261106};
    const auto na20Version = ParseTouchbackFirmwareVersion(na20);
    const auto tailVersion = ParseTouchbackFirmwareVersion(nt10);
    return {na20Version.has_value() || tailVersion.has_value(),
        na20Version && *na20Version <= lastUnsupportedNa20,
        tailVersion && *tailVersion <= lastUnsupportedNt10};
}
}
