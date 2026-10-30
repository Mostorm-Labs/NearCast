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
    check(!txt.count("pairCode")&&!txt.count("roomCode")&&!txt.count("token")&&!txt.count("password"),"TXT has no pairing secrets");
    check(HasNearCastCapability(txt.at("capability"),"code-display-v1"),"code-display capability is parsed");
    check(!HasNearCastCapability("webcast, touchback-v1", "code-display-v1"),"missing capability is rejected");

    std::string error;
    auto request=ParseCodeDisplayRequest(Json{{"type","nearcast.code_display.request"},{"version",1},{"deviceId","device-opaque"},{"requestId","request-1"},{"reason","sender-device-selected"}},"device-opaque",error);
    check(request&&request->requestId=="request-1"&&error.empty(),"valid code-display request parses");
    check(!ParseCodeDisplayRequest(Json{{"type","nearcast.code_display.request"},{"version",1},{"deviceId","other"},{"requestId","request-2"}},"device-opaque",error)&&error=="device_id","wrong device is rejected");
    check(!ParseCodeDisplayRequest(Json{{"type","nearcast.code_display.request"},{"version",1},{"deviceId","device-opaque"},{"requestId",std::string(129,'x')}},"device-opaque",error)&&error=="request_id","oversized request id is rejected");

    CodeDisplayRateLimiter limiter(3,10000);
    check(limiter.Allow("192.168.1.4",1000)&&limiter.Allow("192.168.1.4",1001)&&limiter.Allow("192.168.1.4",1002),"first requests are allowed");
    check(!limiter.Allow("192.168.1.4",1003),"fourth request is rate limited");
    check(limiter.Allow("192.168.1.4",11001),"rate limit expires");
    check(limiter.Allow("192.168.1.5",1003),"different source has independent budget");
    std::cout<<"Local WebCast discovery policy passed\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
