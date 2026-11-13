#pragma once
#include <axent/core/types.hpp>
#include <charconv>
#include <cstdint>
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
}
