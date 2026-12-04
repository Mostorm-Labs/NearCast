#pragma once
#include "webcast/WebCastSignaling.h"
#include <functional>
#include <map>

namespace nearcast::webcast {
struct LocalSignalDelivery { std::string connection; Json message; bool close=false; };
using LocalSignalDeliveries=std::vector<LocalSignalDelivery>;
// Serialized, bounded single-receiver signaling service. Connection identities
// are authoritative; peer-supplied room/user/target claims never grant access.
class LocalWebCastSignaling {
public:
    explicit LocalWebCastSignaling(std::function<std::string(unsigned)> random);
    void SetDisplayName(std::string name);
    LocalSignalDeliveries Open(const std::string& connection,bool receiver,const std::string& token,std::uint64_t now);
    LocalSignalDeliveries Receive(const std::string& connection,const std::string&,std::uint64_t now);
    LocalSignalDeliveries Closed(const std::string& connection,std::uint64_t now);
    LocalSignalDeliveries Tick(std::uint64_t now);
    void Stop();
    std::size_t Clients()const{return clients_.size();}
private:
    struct Client {std::string id,connection,token,name;bool receiver=false,member=false;std::uint64_t seen=0,closed=0,joinWindow=0;unsigned joins=0;};
    std::function<std::string(unsigned)> random_;
    std::map<std::string,Client> clients_;
    std::map<std::string,std::string> connections_;
    std::string host_,room_,code_,name_,displayName_;
    unsigned maxMembers_=32;
    std::uint64_t pingAt_=0;
    bool stopped_=false;
    void Send(LocalSignalDeliveries&,const std::string& id,Json)const;
    void Error(LocalSignalDeliveries&,const Client&,const char*)const;
    void Remove(LocalSignalDeliveries&,const std::string& id,const char* reason);
    void ClearRoom(LocalSignalDeliveries&);
    void Rotate(LocalSignalDeliveries&);
    const std::string& RoomName()const{return displayName_.empty()?name_:displayName_;}
};
}
