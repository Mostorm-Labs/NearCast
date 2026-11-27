#pragma once
#include "webcast/WebCastTouchbackRouter.h"
#include <axent/control/framed_client.hpp>
#include <functional>
namespace nearcast::webcast {
class WebCastInputPeer {
public:
    using SendBinary=std::function<bool(const std::vector<std::uint8_t>&)>;
    using SendText=std::function<bool(const Json&)>;
    using Control=std::function<void(const Json&)>;
    using Fault=std::function<void()>;
    WebCastInputPeer(PeerKey,std::string runtime,SendBinary,SendText,Control,Fault);
    bool Start(std::uint64_t nowMs,std::uint32_t randomSeed);
    bool Started() const { return started_; }
    bool Present(const nearcast::presentation::PresentationControlTarget&);
    bool Source(const Json& descriptor);
    bool SourceInfo(const Json&);
    bool RequestConsent(const nearcast::presentation::PresentationControlTarget&,const std::string& requestId,bool cancel=false);
    bool Receive(const std::vector<std::uint8_t>&,std::uint64_t nowMs);
    void Tick(std::uint64_t nowMs);
    bool Open(const nearcast::presentation::PresentationControlTarget&,const std::string& commandId,bool mouseOnly=false);
    bool Close(const nearcast::presentation::PresentationControlTarget&,const std::string& commandId,const std::string& reason);
    bool Send(const nearcast::presentation::PresentationControlTarget&,TouchbackFrame);
    bool Respond(const std::string& id,const std::string& method,const Json& result,const Json& error);
    std::optional<TouchbackBinding> Binding()const;
    void Retire();
private:
    struct Pending{std::string command,method;std::uint32_t stream=0;};
    PeerKey peer_;std::string runtime_;SendBinary send_;SendText text_;Control control_;Fault fault_;
    axent::control::FramedClient client_;
    WebCastTouchbackRouter router_;
    Json source_;
    Json sourceInfo_=UnknownWebCastSource();
    std::map<std::uint32_t,Pending> pending_;
    std::uint64_t now_=0,nextQuery_=0;
    std::uint32_t nextRequest_=0;
    bool started_=false,failed_=false,sourceChanged_=false;
    bool Fail();
    bool Flush();
    bool ApplySource();
    void Messages();
    bool Request(const std::string&,const std::string&,const Json&,std::uint32_t stream=0);
    Json Target()const;
};
}
