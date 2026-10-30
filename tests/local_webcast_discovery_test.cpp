#include "webcast/LocalWebCastDiscovery.h"
#include <iostream>
#include <stdexcept>

using namespace nearcast::webcast;
static void check(bool value,const char* message){if(!value)throw std::runtime_error(message);}

int main(){try{
    const auto txt=BuildNearCastServiceTxt("device-opaque","Room",8443,true,true,"192.168.1.4");
    check(txt.at("id")=="device-opaque","device id is published");
    check(txt.at("capability")=="webcast,code-display-v1,touchback-v1","capabilities are canonical");
    check(txt.at("endpoint")=="https://192.168.1.4:8443","endpoint is advertised");
    check(std::string(NearCastMdnsService)=="_nearcast._tcp","Bonjour type excludes the separate local domain");
    check(!txt.count("pairCode")&&!txt.count("roomCode")&&!txt.count("token")&&!txt.count("password"),"TXT has no pairing secrets");
    check(HasNearCastCapability(txt.at("capability"),"code-display-v1"),"code-display capability is parsed");
    check(!HasNearCastCapability("webcast, touchback-v1", "code-display-v1"),"missing capability is rejected");
    check(!HasNearCastCapability("webcast, ,touchback-v1", ""),"empty capability cannot authorize an action");

    std::string error;
    auto request=ParseCodeDisplayRequest(Json{{"type","nearcast.code_display.request"},{"version",1},{"deviceId","device-opaque"},{"requestId","request-1"},{"reason","sender-device-selected"}},"device-opaque",error);
    check(request&&request->requestId=="request-1"&&error.empty(),"valid code-display request parses");
    check(!ParseCodeDisplayRequest(Json{{"type","nearcast.code_display.request"},{"version",1},{"deviceId","other"},{"requestId","request-2"}},"device-opaque",error)&&error=="device_id","wrong device is rejected");
    check(!ParseCodeDisplayRequest(Json{{"type","nearcast.code_display.request"},{"version",1},{"deviceId","device-opaque"},{"requestId",std::string(129,'x')}},"device-opaque",error)&&error=="request_id","oversized request id is rejected");
    check(!ParseCodeDisplayRequest(Json{{"type",17},{"version",1}},"device-opaque",error),"wrong JSON types are rejected without throwing");
    check(!ParseCodeDisplayRequest(Json{{"type",CodeDisplayRequestType},{"version",std::uint64_t{4294967297ULL}},{"deviceId","device-opaque"},{"requestId","r"},{"reason","sender-device-selected"}},"device-opaque",error),"large version cannot narrow into the supported version");
    check(!ParseCodeDisplayRequest(Json{{"type",CodeDisplayRequestType},{"version",1},{"deviceId","device-opaque"},{"requestId","r"},{"reason","sender-device-selected"},{"pairCode","1234"}},"device-opaque",error),"request cannot smuggle credentials");
    check(MakeCodeDisplayResult("r","shown").size()==4,"display acknowledgement contains only its contract fields");

    CodeDisplayRateLimiter limiter(3,10000);
    check(limiter.Allow("192.168.1.4",1000)&&limiter.Allow("192.168.1.4",1001)&&limiter.Allow("192.168.1.4",1002),"first requests are allowed");
    check(!limiter.Allow("192.168.1.4",1003),"fourth request is rate limited");
    check(limiter.Allow("192.168.1.4",11001),"rate limit expires");
    check(limiter.Allow("192.168.1.5",1003),"different source has independent budget");
    CodeDisplayRateLimiter atZero(1,10000);
    check(atZero.Allow("host",0)&&!atZero.Allow("host",1),"zero clock origin does not reset a rate bucket");
    std::cout<<"Local WebCast discovery policy passed\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
