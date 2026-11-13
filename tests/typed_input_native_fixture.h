#pragma once
#include "webcast/TouchbackCodec.h"
#include "webcast/TouchbackCapabilities.h"
#include <nlohmann/json.hpp>
#include <functional>
#include <set>
#include <stdexcept>
#include <optional>
namespace typed_input_fixture {
using namespace nearcast::webcast;
using Bytes=std::vector<std::uint8_t>;
inline void require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
inline std::uint16_t crc(const Bytes& bytes){std::uint16_t c=0xffff;for(auto b:bytes){c^=std::uint16_t(b)<<8;for(unsigned bit=0;bit<8;++bit)c=std::uint16_t((c<<1)^((c&0x8000)?0x1021:0));}return c;}
inline Bytes frame(unsigned type,const Bytes& payload){
    Bytes bytes={0x41,0x58,1,std::uint8_t(type),std::uint8_t(payload.size()>>8),std::uint8_t(payload.size()),0,0,0,1,0,1};bytes.insert(bytes.end(),payload.begin(),payload.end());
    const auto sum=crc(bytes);bytes.push_back(std::uint8_t(sum>>8));bytes.push_back(std::uint8_t(sum));return bytes;
}
struct Server {
    std::function<void(const Bytes&)> send;
    std::vector<TouchbackFrame> samples;
    std::set<std::uint16_t> contacts;
    Json target;std::string runtime,sid="native-session-1";
    std::string sourceBindingId="native-source",geometryRevision="geometry-1";
    bool sourceAvailable=true,mouseSupported=false;
    std::vector<Json> openedTypes;std::uint32_t mouseButtons=0;
    std::string sourceDisabledReason="NATIVE_GEOMETRY_UNAVAILABLE";
    bool ready=false;unsigned nextStream=9,activeStream=0,nextSequence=1;
    std::uint32_t nextProductRequest=40000;
    Json productResponses=Json::array();
    Json consentRequest;
    bool holdOpenResponse=false;std::optional<Json> heldOpenResponse;
    explicit Server(std::function<void(const Bytes&)> output):send(std::move(output)){}
    void rpc(const Json& value){const auto text=value.dump();Bytes payload={1};payload.insert(payload.end(),text.begin(),text.end());send(frame(2,payload));}
    Json sourceInfo()const{return {{"action","nearcast-source"},{"data",{{"version",1},{"roomId","r"},{"senderUserId","s"},{"receiverUserId","h"},{"revision","1"},
        {"source",{{"platform","windows"},{"clientKind","desktop"},{"product","nearhub-cast"},{"displaySurface","monitor"}}}}}};}
    Json source()const{auto result=Json {{"action","nearcast-input-source"},{"data",{{"version",1},{"contractFingerprint",WebCastTouchbackCapabilities().contractFingerprint},
        {"sourceBindingId",sourceAvailable?Json(sourceBindingId):Json(nullptr)},{"roomId","r"},{"senderUserId","s"},{"receiverUserId","h"},{"geometryRevision",sourceAvailable?Json(geometryRevision):Json(nullptr)},{"available",sourceAvailable},{"disabledReason",sourceAvailable?Json(nullptr):Json(sourceDisabledReason)},
        {"inputCapability",{{"capability","input.stream"},{"direction","receiver_to_source"},{"reliability","ordered_reliable"},{"profiles",{"AXTP-TYPED-INPUT-V1"}},{"formats",{"input-sample-v1"}},{"inputTypes",{"touch"}},{"maxDataBytes",4096},{"touch",{{"maxContacts",10}}}}}}}};
        if(mouseSupported){auto& cap=result["data"]["inputCapability"];cap["inputTypes"]={"touch","mouse"};cap["mouse"]={{"buttonsMask",3},{"modifierMask",0},{"allowChords",true},{"wheelUnits",{"detent120"}},{"continuousScroll",false}};}return result;}
    void product(const Json& message){if(message.value("action",std::string{})!="nearcast-input-target")return;
        require(message.at("data").at("contractFingerprint")==WebCastTouchbackCapabilities().contractFingerprint,"fixture target uses same exact contract");target=message.at("data").at("target");runtime=message.at("data").at("runtimeInstanceId").get<std::string>();if(message.at("data").contains("controlRequest"))consentRequest=message.at("data").at("controlRequest");}
    void consume(const Bytes& bytes){
        require(bytes.size()>=14&&bytes[0]==0x41&&bytes[1]==0x58&&bytes.size()==14+((std::size_t(bytes[4])<<8)|bytes[5]),"fixture receives whole Standard Frame");
        const Bytes checked(bytes.begin(),bytes.end()-2);require(crc(checked)==std::uint16_t((unsigned(bytes[bytes.size()-2])<<8)|bytes.back()),"fixture independent CRC validation");
        if(bytes[3]==1){const auto op=bytes[12];Bytes payload(bytes.begin()+12,bytes.end()-2);
            if(op==1){payload[0]=2;for(std::size_t offset=5;offset+2<=payload.size();){if(payload[offset]==8)payload[offset]=0x1e;offset+=2+payload[offset+1];}
                send(frame(1,payload));rpc({{"sid",""},{"op",0},{"d",{{"axtpVersion","0.18.0-dev.feac6fa2a4b9"}}}});
            }else if(op==4){payload[0]=5;send(frame(1,payload));}
            else require(false,"unexpected fixture control opcode");return;
        }
        if(bytes[3]==3){require(ready&&activeStream,"STREAM only after owned open");const auto sample=DecodeTouchbackFrame({bytes.data(),bytes.size()},4096,10);
            require(sample&&sample->streamId==activeStream&&sample->sequence==nextSequence++,"fixture stream identity and packet sequence");
            if(sample->inputType==axent::input::Type::Mouse){require(mouseSupported,"Mouse requires advertised support");mouseButtons=sample->mouse.kind==axent::input::MouseKind::Cancel?0:sample->mouse.buttons;samples.push_back(*sample);return;}
            std::set<std::uint16_t> present,next=contacts;
            for(const auto& contact:sample->records){require(present.insert(contact.contactId).second,"fixture duplicate contact");
                if(contact.phase==TouchbackPhase::Down){require(!contacts.count(contact.contactId),"fixture duplicate Down");next.insert(contact.contactId);}
                else {require(contacts.count(contact.contactId)!=0,"fixture orphan contact");if(contact.phase==TouchbackPhase::Up||contact.phase==TouchbackPhase::Cancel)next.erase(contact.contactId);}
            }
            for(auto contact:contacts)require(present.count(contact)!=0,"fixture complete sample omits active finger");contacts=std::move(next);samples.push_back(*sample);return;
        }
        require(bytes[3]==2&&bytes[12]==1,"fixture framed JSON RPC encoding");const auto message=Json::parse(bytes.begin()+13,bytes.end()-2);const auto op=message.at("op").get<unsigned>();
        if(op==2){require(message.at("d").at("eventMasks")=="050101","fixture event mask subscription");ready=true;rpc({{"sid",sid},{"op",3},{"d",Json::object()}});return;}
        if(op==8){require(ready&&message.at("sid")==sid,"fixture product response session fence");productResponses.push_back(message.at("d"));return;}
        require(ready&&message.at("sid")==sid&&op==7,"fixture RPC session fence");const auto& d=message.at("d");const auto method=d.at("method").get<std::string>();const auto params=d.at("params");Json result;
        if(method=="input.openStream"){
            require(sourceAvailable&&!activeStream&&params.at("target")==target&&params.at("runtimeInstanceId")==runtime&&params.at("sourceBindingId")==sourceBindingId&&(params.at("inputTypes")==Json::array({"touch"})||(mouseSupported&&(params.at("inputTypes")==Json::array({"mouse"})||params.at("inputTypes")==Json::array({"touch","mouse"})))),"fixture opens current typed source and exact target");
            openedTypes.push_back(params.at("inputTypes"));activeStream=nextStream++;nextSequence=1;contacts.clear();mouseButtons=0;result={{"accepted",true},{"streamId",activeStream},{"format","input-sample-v1"},{"acceptedInputTypes",{"touch"}},{"maxDataBytes",4096},{"touch",{{"maxContacts",10}}},{"revision","1"}};
            if(mouseSupported){result["acceptedInputTypes"]=params.at("inputTypes");if(params.at("inputTypes")==Json::array({"mouse"}))result.erase("touch");result["mouse"]={{"buttonsMask",3},{"modifierMask",0},{"allowChords",true},{"wheelUnits",{"detent120"}},{"continuousScroll",false}};}
        }else if(method=="input.closeStream"){
            require(params.at("streamId")==activeStream,"fixture closes owned context");const auto old=activeStream;contacts.clear();mouseButtons=0;activeStream=0;
            rpc({{"sid",sid},{"op",6},{"d",{{"event","stream.stateChanged"},{"data",{{"streamId",old},{"state",{{"streamId",old},{"state","closed"}}}}}}}});
            result={{"streamId",old},{"closed",true},{"revision","2"}};
        }else if(method=="stream.getState")result={{"streamId",activeStream},{"state",activeStream?"streaming":"closed"}};
        else throw std::runtime_error("fixture received unsupported method");
        Json response={{"sid",sid},{"op",8},{"d",{{"id",d.at("id")},{"status",{{"ok",true},{"code",0}}},{"result",result}}}};
        if(method=="input.openStream"&&holdOpenResponse)heldOpenResponse=response;else rpc(response);
    }
    void requestControl(bool enabled){rpc({{"sid",sid},{"op",7},{"d",{{"id",++nextProductRequest},{"method","cast.setTouchbackEnabled"},{"params",{{"target",target},{"enabled",enabled},{"commandId","sender-request-"+std::to_string(nextProductRequest)}}}}}});}
};
}
