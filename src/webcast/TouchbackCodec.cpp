#include "webcast/TouchbackCodec.h"
#include <axent/input/input_stream.hpp>
#include <set>

namespace nearcast::webcast {
std::vector<std::vector<std::uint8_t>> EncodeTouchbackFrames(const TouchbackFrame& frame,std::size_t maxBytes,std::size_t maxRecords,std::size_t maxDataBytes,axent::input::Limits limits){
    if(frame.inputType==axent::input::Type::Mouse&&!frame.records.empty())return {};
    axent::input::Packet packet;
    packet.stream_id=frame.streamId;packet.sequence=frame.sequence;packet.sample_time_us=frame.cursor;
    packet.sample.type=frame.inputType;packet.sample.mouse=frame.mouse;
    std::set<std::uint16_t> ids;
    for(const auto& record:frame.records){
        if(!ids.insert(record.contactId).second)return {};
        packet.sample.contacts.push_back({record.contactId,static_cast<axent::input::TouchPhase>(record.phase),record.x,record.y});
    }
    limits.max_contacts=maxRecords;limits.max_data_bytes=maxDataBytes;
    axent::input::FramingOptions framing;framing.max_frame_bytes=maxBytes;
    std::vector<std::vector<std::uint8_t>> frames;
    if(!axent::input::encode_frames(packet,frames,framing,limits))return {};
    return frames;
}
std::vector<std::uint8_t> EncodeTouchbackFrame(const TouchbackFrame& frame,std::size_t maxBytes,std::size_t maxRecords){auto frames=EncodeTouchbackFrames(frame,maxBytes,maxRecords);return frames.size()==1?std::move(frames.front()):std::vector<std::uint8_t>{};}
std::optional<TouchbackFrame> DecodeTouchbackFrame(ByteView bytes,std::size_t maxBytes,std::size_t maxRecords){
    if(!bytes.data||!bytes.size||bytes.size>maxBytes)return {};
    axent::input::Limits limits;limits.max_contacts=maxRecords;
    axent::input::FrameDecoder decoder(limits,maxBytes);std::optional<axent::input::Packet> packet;
    if(!decoder.consume({bytes.data,bytes.data+bytes.size},packet)||!packet)return {};
    TouchbackFrame result;result.streamId=packet->stream_id;result.sequence=packet->sequence;result.cursor=packet->sample_time_us;
    result.inputType=packet->sample.type;result.mouse=packet->sample.mouse;
    for(const auto& contact:packet->sample.contacts)
        result.records.push_back({contact.id,contact.phase,contact.x,contact.y});
    return result;
}
}
