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
    check(HasNearCastCapability(BuildNearCastServiceTxt("device-opaque","Room",8443,true,true,"192.168.1.4",true).at("capability"),"trust-display-v1"),"fingerprint display is an explicit optional product capability");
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
    const Json backendRequest={{"type",CodeDisplayRequestType},{"version",2},{"deviceId","device-opaque"},{"requestId","b1"},{"reason","sender-device-selected"},{"backend","local"},{"runtimeInstanceId","runtime-1"}};
    auto selected=ParseCodeDisplayRequest(backendRequest,"device-opaque",error);
    check(selected&&selected->version==2&&selected->backend=="local"&&selected->runtimeInstanceId=="runtime-1","v2 binds code display to a backend and runtime");
    auto badBackend=backendRequest;badBackend["backend"]="auto";check(!ParseCodeDisplayRequest(badBackend,"device-opaque",error),"no implicit backend fallback");
    badBackend=backendRequest;badBackend["version"]=1;check(!ParseCodeDisplayRequest(badBackend,"device-opaque",error),"old operation rejects new backend fields");
    const Json trust={{"type",TrustDisplayRequestType},{"version",1},{"deviceId","device-opaque"},{"requestId","trust-1"}};
    check(ParseTrustDisplayRequest(trust,"device-opaque",error).has_value(),"fingerprint display accepts only its separate bootstrap contract");
    auto forbidden=trust;forbidden["pinCode"]="1234";
    check(!ParseTrustDisplayRequest(forbidden,"device-opaque",error),"trust bootstrap cannot carry code or arbitrary fields");
    check(!ParseCodeDisplayRequest(trust,"device-opaque",error),"trust operation cannot alias code display");
    check(MakeTrustDisplayResult("trust-1","shown").at("type")==TrustDisplayResultType,"trust acknowledgement has a distinct type");

    CodeDisplayRateLimiter limiter(3,10000);
    check(limiter.Allow("192.168.1.4",1000)&&limiter.Allow("192.168.1.4",1001)&&limiter.Allow("192.168.1.4",1002),"first requests are allowed");
    check(!limiter.Allow("192.168.1.4",1003),"fourth request is rate limited");
    check(limiter.Allow("192.168.1.4",11001),"rate limit expires");
    check(limiter.Allow("192.168.1.5",1003),"different source has independent budget");
    CodeDisplayRateLimiter atZero(1,10000);
    check(atZero.Allow("host",0)&&!atZero.Allow("host",1),"zero clock origin does not reset a rate bucket");
    std::cout<<"Local WebCast discovery policy passed\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
