#include "webcast/WebCastTouchbackRouter.h"
#include <iostream>
#include <stdexcept>
using namespace nearcast::webcast;
void check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
Json opened(unsigned id){return {{"accepted",true},{"streamId",id},{"format","input-sample-v1"},{"acceptedInputTypes",Json::array({"touch"})},{"maxDataBytes",4096},{"touch",{{"maxContacts",10}}},{"revision","1"}};}
int main(){try{
    WebCastTouchbackRouter router;const PeerKey peer{"sender",1};
    const nearcast::presentation::PresentationControlTarget target{{"share",1},0,1,1};
    check(router.Bind(peer,target),"current complete presentation target binds");
    check(!router.BeginOpen(peer,"not-ready"),"target without APP_READY and trusted source cannot open");
    router.SetReady(peer,true);check(router.SetSource(peer,"source",true,10,4096),"trusted source installs bounded context");
    check(router.BeginOpen(peer,"open"),"ready touch-only open starts");
    check(!router.AcceptOpen(peer,"late",opened(5)),"unmatched late result cannot activate");
    check(router.AcceptOpen(peer,"open",opened(5)),"matching result activates typed context");
    check(router.SetSource(peer,"source",true,32,4096)&&router.Binding(peer)->maxContacts==10,"later capability additions cannot expand an accepted stream");
    check(!router.SetSource(peer,"source",true,2,4096),"narrowed native limits invalidate the existing context");
    TouchbackFrame frame;frame.cursor=100;TouchbackRecord a;a.contactId=7;a.phase=TouchbackPhase::Down;a.x=100;a.y=200;
    TouchbackRecord b=a;b.contactId=8;frame.records={a,b};
    auto first=router.PrepareOutgoing(target,frame);check(first&&first->streamId==5&&first->sequence==1,"new stream starts at seq1, independent of slot");
    frame.cursor=101;frame.records[0].phase=TouchbackPhase::Up;frame.records[1].phase=TouchbackPhase::Move;
    auto terminal=router.PrepareOutgoing(target,frame);check(terminal&&terminal->sequence==2&&terminal->records.size()==2,"complete terminal sample advances one sequence");
    check(router.BeginClose(peer,"close"),"close fences input immediately");check(!router.PrepareOutgoing(target,frame),"closing cannot emit");
    router.Reject(peer,"close","CLEANUP_PENDING");check(!router.BeginOpen(peer,"bypass"),"unconfirmed release blocks reopen");
    check(router.BeginClose(peer,"retry"),"blocked close can retry owned cleanup");
    check(router.AcceptClose(peer,"retry",{{"streamId",5},{"closed",true},{"revision","2"}}),"confirmed native release completes close");
    check(router.BeginOpen(peer,"reopen")&&router.AcceptOpen(peer,"reopen",opened(6)),"fresh stream ID activates");
    frame.cursor=102;frame.records={a};check(router.PrepareOutgoing(target,frame).has_value(),"fresh owner starts fresh contact lifecycle");
    frame.cursor=103;frame.records={b};
    check(!router.PrepareOutgoing(target,frame),"omitting an existing active contact faults the complete sample");
    check(router.State(peer)==TouchbackStreamState::CleanupBlocked,"malformed sample retains cleanup responsibility");
    check(router.BeginClose(peer,"fault-close")&&router.AcceptClose(peer,"fault-close",{{"streamId",6},{"closed",true},{"revision","3"}}),"faulted sample releases through the owned close path");
    check(router.BeginOpen(peer,"reuse")&&!router.AcceptOpen(peer,"reuse",opened(5))&&router.State(peer)==TouchbackStreamState::CleanupBlocked,"retired stream ID cannot be reused in same authenticated session");

    WebCastTouchbackRouter mixed;axent::input::Limits limits;limits.modifier_mask=0;limits.allow_continuous_wheel=false;
    check(mixed.Bind(peer,target)&&mixed.SetSource(peer,"mixed",true,10,4096,limits),"mixed source advertised");mixed.SetReady(peer,true);
    auto both=opened(20);both["acceptedInputTypes"]={"touch","mouse"};both["mouse"]={{"buttonsMask",31},{"modifierMask",0},{"allowChords",true},{"wheelUnits",{"detent120"}},{"continuousScroll",false}};
    check(mixed.BeginOpen(peer,"mixed")&&mixed.AcceptOpen(peer,"mixed",both),"mixed accepted context");
    TouchbackFrame t;t.cursor=100;t.records={a};check(mixed.PrepareOutgoing(target,t)->sequence==1,"touch starts shared sequence");
    TouchbackFrame m;m.cursor=101;m.inputType=axent::input::Type::Mouse;m.mouse.kind=axent::input::MouseKind::Buttons;m.mouse.buttons=1;
    auto mouse=mixed.PrepareOutgoing(target,m);check(mouse&&mouse->sequence==2,"Mouse interleaves without clearing Touch state");
    t.cursor=102;t.records[0].phase=TouchbackPhase::Up;check(mixed.PrepareOutgoing(target,t)->sequence==3,"Touch Up after Mouse retains own lifecycle");
    m.cursor=103;m.mouse.buttons=0;check(mixed.PrepareOutgoing(target,m)->sequence==4,"Mouse Up keeps shared sequence");
    m.cursor=104;m.mouse.kind=axent::input::MouseKind::Move;m.mouse.buttons=1;check(!mixed.PrepareOutgoing(target,m),"Move cannot invent button Down");
    WebCastTouchbackRouter only;limits.allow_touch=false;
    check(only.Bind(peer,target)&&only.SetSource(peer,"mouse",true,0,4096,limits),"Mouse-only source has no contacts");only.SetReady(peer,true);
    auto accepted=both;accepted["streamId"]=21;accepted["acceptedInputTypes"]={"mouse"};accepted.erase("touch");
    check(only.BeginOpen(peer,"mouse")&&only.AcceptOpen(peer,"mouse",accepted)&&only.Binding(peer)->inputTypes==std::vector<std::string>{"mouse"},"Mouse-only accepted types are truthful");
    m.mouse.buttons=0;check(only.PrepareOutgoing(target,m).has_value(),"Mouse-only hover sends");
    t.cursor=105;check(!only.PrepareOutgoing(target,t),"unnegotiated Touch is fenced");
    std::cout<<"Typed context, sequence, contact lifecycle, retired IDs and cleanup fencing passed\n";
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
