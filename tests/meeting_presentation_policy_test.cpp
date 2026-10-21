#include "presentation/MeetingPresentationPolicy.h"
#include "presentation/AudioPolicyEngine.h"
#include <cmath>
#include <iostream>
#include <stdexcept>
using namespace nearcast::presentation;
namespace {
void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
const SessionKey a{"a",1},b{"b",1},c{"c",1};
void policy(){
    MeetingPresentationPolicy p;
    p.Reconcile({a,b},{a,b});
    check(p.Settings().enabled && p.Settings().mode==MeetingMode::Manual && !p.Primary(),"default manual is armed base split");
    check(p.Focus(b,true),"manual focus");
    auto g=p.Geometry({{0,1,a},{1,2,b}},{1000,500});
    check(g && (*g)[1].width==840 && (*g)[0].x==840,"primary geometry is not slot order, 84/16 right");
    auto o=p.Settings();o.sidebar=MeetingSidebar::Left;p.Configure(o);
    g=p.Geometry({{0,1,a},{1,2,b}},{1000,500});
    check(g && (*g)[1].x==160 && (*g)[0].x==0,"left mirrors geometry");
    p.Reconcile({a,b,c},{c});check(p.Primary()==b,"manual newcomer cannot steal");
    check(p.Focus(b,false) && !p.Primary(),"double main explicit split");
    o.mode=MeetingMode::Automatic;p.Configure(o);check(p.Primary()==c,"enable auto with existing members enters immediately using admission order");
    check(p.Focus(c,false),"auto exit");auto rev=p.Revision();p.Configure(o);
    p.Reconcile({a,b,c},{});check(!p.Primary()&&p.Suspended()&&p.Revision()==rev,"same setting and poll do not resume");
    p.Reconcile({a,c},{});check(p.Suspended(),"departure does not resume");
    const SessionKey b2{"b",2};p.Reconcile({a,c,b2},{b2});check(p.Primary()==b2&&!p.Suspended(),"new exact admission resumes");
    check(!p.Focus(b,true),"old generation refused");
    check(p.Focus(b2,false),"suspend before a same-session new binding admission");
    p.Reconcile({a,c,b2},{b2});check(p.Primary()==b2&&!p.Suspended(),"same-session committed readmission also resumes");
    p.Reconcile({},{});check(!p.Primary()&&!p.Suspended(),"empty clears transient state");
    o.audioFollow=false;p.Configure(o);p.Reconcile({a,b},{a,b});check(!p.Settings().audioFollow,"entry preserves false preference");
    std::vector<SessionKey> many;std::vector<MeetingSlot> slots;
    for(unsigned i=0;i<16;++i){many.push_back({std::to_string(i),1});slots.push_back({i,1,many.back()});}
    p.Reconcile(many,many);g=p.Geometry(slots,{1280,720});check(g&&g->size()==16&&p.PageCount()>1,"bounded preview paging retains all bindings");
    auto before=p.Primary();check(p.SetPage(1)&&p.Primary()==before,"paging does not change primary");
    unsigned visible=0;for(const auto& item:*p.Geometry(slots,{1280,720}))visible+=item.visible?1:0;
    check(visible<=5,"only one bounded preview page is visible");
    MeetingPresentationPolicy base;
    std::vector<SessionKey> five(many.begin(),many.begin()+5);base.Reconcile(five,five);
    const auto unchanged=base.Revision();
    check(!base.Focus(five[0],true,1)&&!base.Primary()&&base.Revision()==unchanged,"focus validates the resulting four-preview rail atomically before mutation");
    check(base.Focus(five[0],true,0)&&!base.Focus(five[0],false,0)&&base.Primary()==five[0],"split rejects a page without changing the current primary");
}
void audio(){
    AudioPolicyEngine e(AudioControlMode::Manual,AudioMixMode::Mix);
    e.ReconcilePresented({a,b,c},{a,b,c});e.SetSessionEnabled(b,true);e.SetSessionEnabled(c,true);
    e.FollowPrimary(a);auto r=e.Evaluate({{a,true,true},{b,true,true},{c,true,true}},{3});
    check(r.audibleSessions.size()==3 && std::abs(r.gains[0]-.84)<1e-8 && std::abs(r.gains[1]-.08)<1e-8,"84/8/8 final weights");
    e.SetSessionEnabled(a,false);e.FollowPrimary(a);r=e.Evaluate({{a,true,true},{b,true,true},{c,true,true}},{3});
    check(r.audibleSessions.size()==2&&std::abs(r.gains[0]-.08)<1e-8,"explicit main mute not undone, peers never inherit 84 percent");
    e.FollowPrimary(std::nullopt);r=e.Evaluate({{a,true,true},{b,true,true},{c,true,true}},{3});
    check(r.gains.size()==2&&r.gains[0]==.5,"follow off preserves selected peers and returns normal weights");
    AudioPolicyEngine x(AudioControlMode::Manual,AudioMixMode::Exclusive);x.ReconcilePresented({a,b},{a,b});x.FollowPrimary(a);x.FollowPrimary(b);
    check(x.ControlMode()==AudioControlMode::Manual&&x.Focus()==b,"follow works with global manual without rewriting mode");
    x.FollowPrimary(std::nullopt);check(x.Focus()==b,"off keeps current selection");
    x.FollowPrimary(a);r=x.Evaluate({{a,true,false},{b,true,true}},{2});check(r.audibleSessions.empty(),"missing main does not fall back to old audio");
    x.SetSessionEnabled(a,false);x.ReconcilePresented({a,b},{a});x.FollowPrimary(a);
    check(x.Evaluate({{a,true,true},{b,true,true}},{2}).audibleSessions.empty(),"recovery ordering hint cannot reset explicit mute or imitate a new binding");
    x.ReconcilePresented({a,b},{a},{a});x.FollowPrimary(a);
    check(x.Evaluate({{a,true,true},{b,true,true}},{2}).audibleSessions==std::vector<SessionKey>{a},"new binding admission starts fresh audio intent without inheriting a prior admission mute");
}
}
int main(){try{policy();audio();std::cout<<"Meeting presentation policy passed\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
