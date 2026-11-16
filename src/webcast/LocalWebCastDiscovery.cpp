#include "webcast/LocalWebCastDiscovery.h"
#include <algorithm>
#include <sstream>

namespace nearcast::webcast {
namespace {
std::string bounded(const std::string& value,std::size_t max){return value.size()<=max?value:std::string{};}
std::string capabilityList(bool codeDisplay,bool touchback,bool trustDisplay){
    std::string result="webcast";
    if(codeDisplay)result+=",code-display-v1";
    if(touchback)result+=",touchback-v1";
    if(trustDisplay)result+=",trust-display-v1";
    return result;
}
}
std::map<std::string,std::string> BuildNearCastServiceTxt(const std::string& deviceId,
    const std::string& displayName,std::uint16_t port,bool codeDisplay,bool touchback,
    const std::string& endpointHost,bool trustDisplay){
    if(deviceId.empty()||deviceId.size()>128||displayName.empty()||displayName.size()>128||!port||endpointHost.empty()||endpointHost.size()>255)return {};
    return {{"id",deviceId},{"display",displayName},{"version","1"},{"capability",capabilityList(codeDisplay,touchback,trustDisplay)},
        {"endpoint","https://"+endpointHost+":"+std::to_string(port)},{"ttl","60"}};
}
bool HasNearCastCapability(const std::string& capabilities,const std::string& capability){
    if(capability.empty())return false;
    std::istringstream input(capabilities);std::string item;
    while(std::getline(input,item,',')){item.erase(0,item.find_first_not_of(" \t"));item.erase(item.find_last_not_of(" \t")+1);if(item==capability)return true;}
    return false;
}
std::optional<CodeDisplayRequest> ParseCodeDisplayRequest(const Json& request,
    const std::string& expectedDeviceId,std::string& error){
    error.clear();if(!request.is_object()){error="request";return std::nullopt;}
    for(const auto* key:{"type","deviceId","requestId","reason","backend","runtimeInstanceId"})
        if(request.contains(key)&&!request[key].is_string()){error="field_type";return std::nullopt;}
    if(request.contains("version")&&!request["version"].is_number_integer()){error="version";return std::nullopt;}
    const bool v2=request.contains("version")&&request["version"]==Json(2);
    for(const auto& item:request.items())
        if(item.key()!="type"&&item.key()!="version"&&item.key()!="deviceId"&&item.key()!="requestId"&&item.key()!="reason"&&
            !(v2&&(item.key()=="backend"||item.key()=="runtimeInstanceId"))){error="unknown_field";return std::nullopt;}
    if(request.value("type",std::string{})!=CodeDisplayRequestType||!request.contains("version")||(!v2&&request["version"]!=Json(1))){error="version";return std::nullopt;}
    const auto device=request.value("deviceId",std::string{}),id=request.value("requestId",std::string{}),reason=request.value("reason",std::string{});
    if(device.empty()||device.size()>128||device!=expectedDeviceId){error="device_id";return std::nullopt;}
    if(id.empty()||id.size()>128){error="request_id";return std::nullopt;}
    if(reason.empty()||reason.size()>64){error="reason";return std::nullopt;}
    CodeDisplayRequest result{device,id,reason};
    if(v2){
        result.version=2;result.backend=request.value("backend",std::string{});result.runtimeInstanceId=request.value("runtimeInstanceId",std::string{});
        if((result.backend!="local"&&result.backend!="cloud")||result.runtimeInstanceId.empty()||result.runtimeInstanceId.size()>128){error="backend";return std::nullopt;}
    }
    return result;
}
std::optional<CodeDisplayRequest> ParseTrustDisplayRequest(const Json& request,
    const std::string& expectedDeviceId,std::string& error){
    if(!request.is_object()||!request.contains("type")||request["type"]!=TrustDisplayRequestType||request.value("version",Json{})!=Json(1)||request.contains("reason")){
        error="request";return std::nullopt;
    }
    auto normalized=request;normalized["type"]=CodeDisplayRequestType;normalized["reason"]="device-trust";
    return ParseCodeDisplayRequest(normalized,expectedDeviceId,error);
}
Json MakeCodeDisplayResult(const std::string& requestId,const char* status){
    const std::string id=bounded(requestId,128),value=bounded(status?status:"",32);
    return {{"type",CodeDisplayResultType},{"version",1},{"requestId",id},{"status",value}};
}
Json MakeTrustDisplayResult(const std::string& requestId,const char* status){
    auto result=MakeCodeDisplayResult(requestId,status);result["type"]=TrustDisplayResultType;return result;
}
bool CodeDisplayRateLimiter::Allow(const std::string& source,std::uint64_t nowMs){
    std::lock_guard<std::mutex> lock(mutex_);
    if(source.empty()||!maxRequests_||!windowMs_)return false;
    if(buckets_.size()>=256){for(auto i=buckets_.begin();i!=buckets_.end();)if(nowMs<i->second.windowStart||nowMs-i->second.windowStart>=windowMs_)i=buckets_.erase(i);else ++i;}
    if(buckets_.size()>=256&&!buckets_.count(source))return false;
    auto inserted=buckets_.try_emplace(source,Bucket{nowMs,0});auto& bucket=inserted.first->second;
    if(nowMs<bucket.windowStart||nowMs-bucket.windowStart>=windowMs_){bucket={nowMs,0};}
    if(bucket.count>=maxRequests_)return false;++bucket.count;
    return true;
}
}
