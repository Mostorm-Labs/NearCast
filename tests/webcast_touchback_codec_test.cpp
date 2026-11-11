#include "webcast/TouchbackCodec.h"
#include <iostream>
#include <stdexcept>
using namespace nearcast::webcast;
static void check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
int main(){try{
    TouchbackFrame sample;sample.streamId=9;sample.sequence=1;sample.cursor=123;
    TouchbackRecord first;first.contactId=7;first.phase=TouchbackPhase::Down;first.x=0x1234;first.y=0xabcd;
    TouchbackRecord second=first;second.contactId=8;second.x=0x3456;
    sample.records={first,second};
    const auto bytes=EncodeTouchbackFrame(sample,4096,10);
    check(bytes.size()==45,"one complete two-contact sample must be Standard Frame12 + STREAM16 + type1 + 7x2 + CRC16");
    check(bytes[12]==0&&bytes[15]==9&&bytes[27]==123,"STREAM header is inside the full frame");
    check(bytes[28]==1&&bytes[29]==0&&bytes[30]==7&&bytes[31]==0&&bytes[32]==0x12&&bytes[33]==0x34&&bytes[34]==0xab&&bytes[35]==0xcd,"typed contact uses reviewed packed 7-byte layout");
    const auto decoded=DecodeTouchbackFrame({bytes.data(),bytes.size()},4096,10);
    check(decoded&&decoded->records.size()==2&&decoded->records[1].contactId==8&&decoded->records[1].x==0x3456&&decoded->cursor==123,"multi-contact sample crosses the production codec boundary intact");
    auto corrupt=bytes;corrupt.back()^=1;
    check(!DecodeTouchbackFrame({corrupt.data(),corrupt.size()},4096,10),"outer CRC rejects corruption");
    check(!DecodeTouchbackFrame({bytes.data()+12,bytes.size()-14},4096,10),"old bare STREAM is never accepted");
    check(!DecodeTouchbackFrame({bytes.data(),bytes.size()-1},4096,10),"truncation is rejected");
    check(EncodeTouchbackFrame(sample,4096,1).empty(),"negotiated contact budget cannot be exceeded");
    sample.records[1].contactId=7;
    check(EncodeTouchbackFrame(sample,4096,10).empty(),"same sample cannot repeat a contact");

    TouchbackFrame mouse;mouse.streamId=9;mouse.sequence=2;mouse.cursor=124;mouse.inputType=axent::input::Type::Mouse;mouse.mouse.kind=axent::input::MouseKind::Buttons;mouse.mouse.buttons=1;mouse.mouse.x=0x1234;mouse.mouse.y=0xabcd;
    const auto encoded=EncodeTouchbackFrame(mouse,4096,0);
    check(encoded.size()==42&&encoded[28]==2&&encoded[29]==1&&encoded[35]==1&&encoded[36]==0x12&&encoded[37]==0x34&&encoded[38]==0xab&&encoded[39]==0xcd,"Mouse discriminator, kind, button and coordinates use frozen big endian layout");
    const auto decodedMouse=DecodeTouchbackFrame({encoded.data(),encoded.size()},4096,0);
    check(decodedMouse&&decodedMouse->inputType==axent::input::Type::Mouse&&decodedMouse->mouse.buttons==1&&decodedMouse->records.empty(),"Mouse codec roundtrip with zero touch contacts");
    std::cout<<"R2 production Touch codec: full framing, 7xN, bounds and CRC passed\n";
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
