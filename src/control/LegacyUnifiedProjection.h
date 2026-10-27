#pragma once
#include "control/UnifiedControlService.h"
#include <algorithm>

namespace nearcast::control {
// Pure compatibility projections of one committed snapshot. They never choose
// an arbitrary media target, expose credentials, or infer mute from silence.
inline ControlJson LegacyUnifiedAudio(const ControlJson& p,const std::string& id={}) {
    using J=ControlJson;const auto& a=p.at("audioPolicy");
    bool enabled=!a.at("masterMuted").get<bool>();bool effective=!a.at("effectiveAudioSessions").empty();
    if(!id.empty()){
        const auto contains=[&](const char* field){for(const auto& ref:a.at(field))if(ref.at("id")==id)return true;return false;};
        enabled=contains("enabledSessions");effective=contains("effectiveAudioSessions");
    }
    J out={{"enabled",enabled},{"muted",id.empty()?a.at("masterMuted"):J(!enabled)},
        {"effectivePlayback",effective},{"source","unknown"}};
    if(!id.empty())out["sessionId"]=id;return out;
}
inline ControlJson LegacyUnifiedSession(const ControlJson& p,const std::string& id={}) {
    using J=ControlJson;J matches=J::array();
    for(const auto& session:p.at("sessions"))if(id.empty()||session.at("session").at("id")==id)matches.push_back(session);
    if(id.empty()){
        J media=J::array();
        for(const auto& s:matches)if(s.at("presentationEligibility")=="presented")media.push_back(s);
        if(!media.empty())matches=std::move(media);
        else {
            // A receiver device's control connection is not an active cast.
            // Keep explicit ID queries and the new raw snapshot unchanged.
            matches.erase(std::remove_if(matches.begin(),matches.end(),[](const auto& s){
                return s.at("protocol")=="hid"&&s.at("presentationEligibility")=="notEligible"&&
                    (s.at("receiverState")=="opening"||s.at("receiverState")=="open")&&
                    !s.value("videoTrackOpen",false)&&!s.value("audioTrackOpen",false);
            }),matches.end());
        }
    }
    bool presented=false;
    for(const auto& s:matches)presented=presented||s.at("presentationEligibility")=="presented";
    std::string phase=presented?"rendering":"idle",state=presented?"casting":"idle";
    if(!presented&&!matches.empty()){
        const bool live=std::any_of(matches.begin(),matches.end(),[](const auto& s){const auto r=s.at("receiverState");return r!="closed"&&r!="failed"&&r!="stopping";});
        const bool stopping=std::any_of(matches.begin(),matches.end(),[](const auto& s){return s.at("receiverState")=="stopping";});
        phase=live?"streamStarting":stopping?"stopping":"ended";state=live?"preparing":stopping?"stopping":"ended";
    }
    if(!presented&&id.empty()&&p.contains("airplay")){
        for(const auto& a:p.at("airplay").at("attempts")){
            if(a.at("state")=="waitingForPassword"){phase="authenticating";state="waitingForPassword";break;}
            if(a.at("state")=="incoming"){phase="incoming";state="incoming";}
        }
    }
    J out={{"receiverState",p.at("receiver").at("state")},{"receiverPhase",phase},{"sessionState",state}};
    if(matches.size()==1){out["sessionId"]=matches[0].at("session").at("id");out["protocol"]=matches[0].at("protocol")=="webcast"?J("unknown"):matches[0].at("protocol");}
    else out["protocol"]=phase=="incoming"||phase=="authenticating"?"airplay":"unknown";
    return out;
}
inline ControlJson LegacyUnifiedStatus(const ControlJson& p) {
    using J=ControlJson;auto session=LegacyUnifiedSession(p);J receiver=p.at("receiver");
    receiver["receiverPhase"]=session.at("receiverPhase");
    J pin={{"enabled",false},{"hasPinCode",false},{"required",false},{"redacted",true},{"visibility","localUi"}};
    J backend={{"backendType","uxplay"},{"state","disabled"},{"discoverable",false},{"connected",false},{"restartInProgress",false}};
    if(p.contains("airplay")){
        const auto& air=p.at("airplay");bool waiting=false;
        for(const auto& a:air.at("attempts"))waiting=waiting||a.at("state")=="waitingForPassword";
        pin["enabled"]=air.at("randomPasswordEnabled");pin["hasPinCode"]=waiting;pin["required"]=waiting;
        backend["displayName"]=air.at("displayName");backend["discoverable"]=air.at("publishState")=="published";
        backend["state"]=!air.at("enabled").get<bool>()?"disabled":air.at("publishState")=="failed"?"failed":"ready";
        for(const auto& s:p.at("sessions"))if(s.at("protocol")=="airplay")backend["connected"]=true;
    }
    J out={{"receiver",receiver},{"session",session},{"audio",LegacyUnifiedAudio(p)},{"window",p.at("window")},
        {"pinCode",pin},{"backend",backend},{"sampledAt",p.value("sampledAt",std::string{})},{"redacted",true}};
    out["activeProtocol"]=session.at("receiverPhase")=="rendering"?session.at("protocol"):J("none");return out;
}
}
