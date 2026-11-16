#pragma once
#include "webcast/WebCastSignaling.h"
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace nearcast::webcast {
// Bonjour takes the registration type and DNS domain as separate arguments.
inline constexpr const char* NearCastMdnsService = "_nearcast._tcp";
inline constexpr const char* NearCastMdnsDomain = "local.";
inline constexpr const char* CodeDisplayRequestType = "nearcast.code_display.request";
inline constexpr const char* CodeDisplayResultType = "nearcast.code_display.result";
inline constexpr const char* TrustDisplayRequestType = "nearcast.trust_display.request";
inline constexpr const char* TrustDisplayResultType = "nearcast.trust_display.result";

struct CodeDisplayRequest {
    std::string deviceId;
    std::string requestId;
    std::string reason;
    unsigned version=1;
    std::string backend,runtimeInstanceId;
};

std::map<std::string,std::string> BuildNearCastServiceTxt(const std::string& deviceId,
    const std::string& displayName,std::uint16_t port,bool codeDisplay,bool touchback,
    const std::string& endpointHost="localhost",bool trustDisplay=false);
bool HasNearCastCapability(const std::string& capabilities,const std::string& capability);
std::optional<CodeDisplayRequest> ParseCodeDisplayRequest(const Json& request,
    const std::string& expectedDeviceId,std::string& error);
Json MakeCodeDisplayResult(const std::string& requestId,const char* status);
std::optional<CodeDisplayRequest> ParseTrustDisplayRequest(const Json& request,
    const std::string& expectedDeviceId,std::string& error);
Json MakeTrustDisplayResult(const std::string& requestId,const char* status);

class CodeDisplayRateLimiter {
public:
    CodeDisplayRateLimiter(unsigned maxRequests,std::uint64_t windowMs):maxRequests_(maxRequests),windowMs_(windowMs){}
    bool Allow(const std::string& source,std::uint64_t nowMs);
private:
    struct Bucket { std::uint64_t windowStart=0; unsigned count=0; };
    unsigned maxRequests_;
    std::uint64_t windowMs_;
    std::mutex mutex_;
    std::map<std::string,Bucket> buckets_;
};
}
