#pragma once
#include <axent/input/input_stream.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>
namespace nearcast::webcast {
struct ByteView{const std::uint8_t* data=nullptr;std::size_t size=0;};
using TouchbackPhase=axent::input::TouchPhase;
struct TouchbackRecord{
    std::uint16_t contactId=0;
    TouchbackPhase phase=TouchbackPhase::Move;
    std::uint16_t x=0,y=0;
};
// One complete OS sample, never a drain of independent pointer callbacks.
struct TouchbackFrame{
    std::uint32_t streamId=0;
    std::uint64_t cursor=0;
    std::uint32_t sequence=0;
    std::vector<TouchbackRecord> records;
    axent::input::Type inputType=axent::input::Type::Touch;
    axent::input::Mouse mouse;
};
std::vector<std::uint8_t> EncodeTouchbackFrame(const TouchbackFrame&,std::size_t maxFrameBytes,std::size_t maxContacts);
std::vector<std::vector<std::uint8_t>> EncodeTouchbackFrames(const TouchbackFrame&,std::size_t maxFrameBytes,std::size_t maxContacts,std::size_t maxDataBytes=4096,axent::input::Limits limits={});
std::optional<TouchbackFrame> DecodeTouchbackFrame(ByteView,std::size_t maxFrameBytes,std::size_t maxContacts);
}
