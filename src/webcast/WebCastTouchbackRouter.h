#pragma once
#include "presentation/PresentationControl.h"
#include "webcast/TouchbackCodec.h"
#include "webcast/WebCastSignaling.h"
#include "webcast/WebCastSourceInfo.h"
#include <map>
#include <set>
namespace nearcast::webcast {
enum class TouchbackStreamState { Fenced, Bound, Opening, Active, Closing, Unavailable, CleanupBlocked };
struct TouchbackBinding {
    PeerKey peer;
    nearcast::presentation::PresentationControlTarget target;
    std::string sourceBindingId;
    bool sourceReady=false,transportReady=false,enabled=false;
    bool sourceChanged=false;
    std::string sourceUnavailableReason;
    bool desktopSource=false; // Full-screen native client, including Android.
    Json sourceInfo=UnknownWebCastSource();
    std::uint32_t streamId=0,nextOutgoingSequence=1;
    std::size_t maxDataBytes=4096,maxContacts=32;
    axent::input::Limits limits;
    std::vector<std::string> inputTypes={"touch"};
    std::uint64_t lastCursor=0;
    TouchbackStreamState state=TouchbackStreamState::Bound;
    std::string pendingCommandId,revision,diagnosticReason;
    bool SupportsGestureControl()const{
        return limits.allow_mouse&&(limits.buttons_mask&3)==3&&limits.allow_detent_wheel&&maxDataBytes>=22;
    }
};
inline axent::input::Limits TouchOnlyLimits(){axent::input::Limits value;value.allow_mouse=false;return value;}
class WebCastTouchbackRouter {
public:
    bool Bind(const PeerKey&,const nearcast::presentation::PresentationControlTarget&);
    bool SetSource(const PeerKey&,const std::string& sourceBindingId,bool ready,std::size_t maxContacts,std::size_t maxDataBytes,axent::input::Limits limits=TouchOnlyLimits());
    void SourceChanged(const PeerKey&);
    void SetReady(const PeerKey&,bool);
    void Fence(const PeerKey&);
    TouchbackStreamState State(const PeerKey&)const;
    bool BeginOpen(const PeerKey&,const std::string& commandId,bool mouseOnly=false);
    bool AcceptOpen(const PeerKey&,const std::string& commandId,const Json& result);
    bool BeginClose(const PeerKey&,const std::string& commandId);
    bool AcceptClose(const PeerKey&,const std::string& commandId,const Json& result);
    void Reject(const PeerKey&,const std::string& commandId,const std::string& reason,bool cleanupPending=false);
    void RemoteState(const PeerKey&,std::uint32_t streamId,const std::string& state);
    std::optional<TouchbackBinding> Binding(const PeerKey&)const;
    std::vector<PeerKey> Peers()const;
    std::optional<TouchbackFrame> PrepareOutgoing(const nearcast::presentation::PresentationControlTarget&,TouchbackFrame);
private:
    struct Slot{TouchbackBinding binding;std::set<std::uint32_t> usedStreams;std::set<std::uint16_t> contacts;std::uint32_t mouseButtons=0;};
    std::map<std::pair<std::string,std::uint64_t>,Slot> bindings_;
};
}
