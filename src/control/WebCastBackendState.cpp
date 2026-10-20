#include "control/WebCastBackendState.h"
#include "axent/control/control_contract.hpp"
#include <algorithm>
#include <string>

namespace nearcast::control {
namespace {
using Json=nlohmann::json;
const char* State(webcast::SignalingState s){
    using S=webcast::SignalingState;
    switch(s){case S::CreatingRoom:return "creatingRoom";case S::AwaitingRestore:return "awaitingRestore";
    case S::Ready:return "ready";case S::Failed:return "failed";case S::Stopped:return "stopped";default:return "offline";}
}
bool Uuid(const std::string& s){
    if(s.size()!=36)return false;
    for(std::size_t i=0;i<s.size();++i)if(i==8||i==13||i==18||i==23){if(s[i]!='-')return false;}
        else if(!((s[i]>='0'&&s[i]<='9')||(s[i]>='a'&&s[i]<='f')))return false;
    return true;
}
}
Json WebCastBackendCapability(){return {{"supportsSnapshot",true},{"supportsEvents",true},
    {"backendTypes",Json::array({"cloud","local"})},{"sequenceModel","independent-full-state"}};}
Json ProjectWebCastBackend(const webcast::WebCastBackendObservation& o){
    using L=webcast::LocalWebCastServiceState;using K=webcast::WebCastBackendKind;
    const auto node=[&](const webcast::WebCastSignalingObservation& n,bool local){
        std::string state=!o.enabled?"disabled":o.stopped?"stopped":State(n.state);
        if(local&&(!o.enabled||!o.fallbackEnabled))state="disabled";
        else if(local&&o.localService==L::Failed)state="failed";
        Json out={{"state",state},{"transportConnected",o.enabled&&!o.stopped&&n.transportConnected},
            {"retainedPeerCount",o.enabled?n.retainedPeers:0},{"connectedPeerCount",o.enabled&&!o.stopped?n.connectedPeers:0}};
        if(n.lastNetworkError)out["lastNetworkError"]=n.lastNetworkError;return out;};
    const char* service=!o.enabled||!o.fallbackEnabled?"disabled":o.stopped?"stopped":o.localService==L::Running?"running":
        o.localService==L::Failed?"failed":"dormant";
    Json local={{"fallbackEnabled",o.enabled&&o.fallbackEnabled},{"serviceState",service},
        {"startAttempts",std::to_string(o.localStartAttempts)},{"signaling",node(o.local,true)}};
    if(local["serviceState"]=="running")local["servicePort"]=o.localPort;
    if(o.lastLocalStartError)local["lastStartError"]=o.lastLocalStartError;
    const auto selected=!o.enabled||o.stopped?K::None:o.selected;
    return {{"enabled",o.enabled},{"state",!o.enabled?"disabled":o.stopped?"stopped":selected!=K::None?"ready":
        o.cloud.state==webcast::SignalingState::Failed||o.localService==L::Failed?"failed":"starting"},
        {"selectedBackend",selected==K::Cloud?"cloud":selected==K::Local?"local":"none"},
        {"cloud",node(o.cloud,false)},{"local",std::move(local)}};
}
bool ValidateWebCastBackendSnapshot(const Json& value){try{
    if(!axent::control::validate_payload("cast.getWebCastBackendState",axent::control::PayloadRole::Response,value))return false;
    const auto& c=value.at("backendContext");const auto& s=value.at("state");const auto& l=s.at("local");
    if(c.at("controlVersion")!=1||!Uuid(c.at("runtimeInstanceId").get<std::string>()))return false;
    for(const auto* key:{"backendRevision","backendEventSequence"})if(!axent::control::parse_decimal_uint64(c.at(key).get<std::string>()))return false;
    if(!axent::control::parse_decimal_uint64(l.at("startAttempts").get<std::string>()))return false;
    for(const auto* n:{&s.at("cloud"),&l.at("signaling")}){
        if(n->at("connectedPeerCount").get<std::uint32_t>()>n->at("retainedPeerCount").get<std::uint32_t>())return false;
        if(n->at("state")=="ready"&&!n->at("transportConnected").get<bool>())return false;
    }
    const bool running=l.at("serviceState")=="running";
    if(running!=l.contains("servicePort") || (running&&(!l.at("fallbackEnabled").get<bool>()||l.at("servicePort").get<std::uint32_t>()<1||l.at("servicePort").get<std::uint32_t>()>65535)))return false;
    const auto selected=s.at("selectedBackend");
    if((s.at("state")=="ready")!=(selected!="none"))return false;
    if(selected=="cloud"&&s.at("cloud").at("state")!="ready")return false;
    if(selected=="local"&&(!running||l.at("signaling").at("state")!="ready"))return false;
    if(!s.at("enabled").get<bool>()&&(s.at("state")!="disabled"||selected!="none"||s.at("cloud").at("state")!="disabled"||
        l.at("serviceState")!="disabled"||l.at("signaling").at("state")!="disabled"||s.at("cloud").at("retainedPeerCount")!=0||l.at("signaling").at("retainedPeerCount")!=0))return false;
    if(s.at("enabled").get<bool>()&&s.at("state")=="disabled")return false;
    if(s.at("state")=="stopped"&&(selected!="none"||s.at("cloud").at("transportConnected").get<bool>()||l.at("signaling").at("transportConnected").get<bool>()||running))return false;
    return true;
}catch(...){return false;}}
}
