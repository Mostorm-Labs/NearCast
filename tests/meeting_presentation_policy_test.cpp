#include "presentation/MeetingPresentationPolicy.h"
#include "presentation/AudioPolicyEngine.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
using namespace nearcast::presentation;
namespace {
void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
const SessionKey a{"a",1},b{"b",1},c{"c",1};
void automaticLayoutEntry(){
    for(const auto mode:{MeetingMode::Manual,MeetingMode::Automatic}){
        MeetingPresentationPolicy p;auto settings=p.Settings();settings.autoEnter=true;settings.mode=mode;p.Configure(settings);
        check(p.SetLayout(true)&&p.PresentationSelected()&&!p.Primary(),"startup selects Presentation without inventing a source");
        const auto idleRevision=p.Revision();p.Reconcile({},{});p.Reconcile({},{});
        check(p.PresentationSelected()&&p.Revision()==idleRevision,"idle polls retain startup Layout");
        p.Reconcile({a},{a});check(p.Primary()==a&&p.View()==MeetingView::Sidebar,"first startup source becomes primary in either selection mode");
        p.Reconcile({a,b},{b});check(p.Primary()==(mode==MeetingMode::Automatic?b:a),"primary selection is independent of automatic layout entry");
        check(p.SetLayout(false)&&p.AutoEnterSuppressed(),"operator Grid suspends automatic entry for this round");
        p.Reconcile({a,b,c},{c});check(!p.PresentationSelected(),"later admission cannot override manual Grid");
        p.Reconcile({c},{});p.Reconcile({},{});check(!p.PresentationSelected()&&!p.AutoEnterSuppressed(),"last withdrawal returns Grid and rearms next round");
        p.Reconcile({a},{a});check(!p.Primary(),"next round one source stays Grid");
        p.Reconcile({a,b},{b});check(p.Primary()==b&&p.View()==MeetingView::Sidebar,"second source automatically enters Sidebar even with Manual primary selection");
        p.Reconcile({b},{});check(p.Primary()==b,"one remaining source retains Presentation");
        p.Reconcile({c},{c});check(p.Primary()==c,"departed primary is replaced in Manual as well as Automatic");
        p.SetLayout(false);settings.autoEnter=false;p.Configure(settings);p.Reconcile({a,b},{a,b});
        check(!p.Primary(),"disabled automatic entry leaves Grid");
        settings.autoEnter=true;p.Configure(settings);p.Reconcile({a,b},{});
        check(p.Primary()==b&&!p.AutoEnterSuppressed(),"enabling with two sources enters immediately and clears prior suspension");
        settings.autoEnter=false;p.Configure(settings);p.Reconcile({a,b,c},{c});
        check(p.PresentationSelected()&&p.Primary()==(mode==MeetingMode::Automatic?c:b),"disabling entry neither exits Presentation nor disables primary selection");
    }
    MeetingPresentationPolicy idle;idle.SetLayout(true);idle.SetLayout(false);idle.Reconcile({a},{a});
    check(!idle.PresentationSelected(),"explicit startup Grid cancels the waiting Presentation intent");
}
void automaticDoesNotChooseLayout(){
    MeetingPresentationPolicy p;auto settings=p.Settings();settings.mode=MeetingMode::Automatic;p.Configure(settings);
    p.Reconcile({a,b},{a,b});
    check(!p.Primary()&&p.View()==MeetingView::Split,"Automatic primary selection must not enter Presentation from Grid");
    p.Reconcile({a,b,c},{c});
    check(!p.Primary(),"new admissions preserve the operator's Grid layout");
    check(p.PreferredPrimary()==c,"without a previous primary the Layout selector proposes latest admission");
    check(p.Focus(a,true)&&p.PreferredPrimary()==a,"explicit Layout entry can choose an earlier source");
    check(p.Focus(a,false)&&p.PreferredPrimary()==a,"Grid retains a live previous primary hint without an active primary");
    const SessionKey a2{"a",2};p.Reconcile({b,c,a2},{a2});
    check(!p.Primary()&&p.PreferredPrimary()==a2,"expired primary generation cannot survive a new admission");
}
void sharedPrimarySelection(){
    for(const auto mode:{MeetingMode::Manual,MeetingMode::Automatic}){
        MeetingPresentationPolicy p;auto setting=p.Settings();setting.mode=mode;p.Configure(setting);
        p.Reconcile({a,b},{a,b});check(p.Focus(a,true),"explicit Sidebar entry in either primary mode");
        p.Reconcile({a,b,c},{c});const auto chosen=mode==MeetingMode::Automatic?c:a;
        check(p.Primary()==chosen&&p.View()==MeetingView::Sidebar,"one primary preference governs Sidebar arrivals");
        check(p.SetFocusView(chosen),"selected main enters Focus");
        const SessionKey next{"next",1};p.Reconcile({a,b,c,next},{next});
        check(p.Primary()==(mode==MeetingMode::Automatic?next:a)&&p.View()==MeetingView::Focus,"the same preference governs Focus arrivals without changing view");
        check(p.Settings()==setting,"arrival and Focus transitions do not rewrite user settings");
    }
}
void automaticLayoutDuringTouchback(){
    MeetingPresentationPolicy p;
    auto settings=p.Settings();
    settings.autoEnter=true;
    p.Configure(settings);
    p.Reconcile({a,b},{a,b},{a,b});
    check(p.View()==MeetingView::Split,"automatic entry waits while two Grid sources are controlled");
    p.Reconcile({a,b},{},{a});
    check(p.View()==MeetingView::Sidebar&&p.Primary()==a,"remaining controlled source becomes primary");
    check(p.SetFocusView(a),"controlled primary enters Focus");
    p.Reconcile({a,b,c},{c},{a});
    check(p.View()==MeetingView::Focus&&p.Primary()==a,"automatic arrival keeps the controlled source visible in Focus");
    check(p.Focus(c,true)&&p.Primary()==c,"explicit selection can still change the primary");
}
void autoTouchbackSelections(){
    MeetingPresentationPolicy p;
    auto settings=p.Settings();
    check(settings.autoTouchback,"automatic control defaults on");
    p.SetLayout(true);
    p.Reconcile({a},{a});
    const auto first=p.AutoTouchbackRevision();
    check(first&&first==p.Revision()&&p.Primary()==a,"first actual automatic admission qualifies in Presentation");
    p.Reconcile({a},{});
    p.SetFocusView(a);
    p.Focus(a,true);
    check(p.AutoTouchbackRevision()==first,"polls and changing the same primary's view cannot issue another request");
    p.Reconcile({a,b,c},{b,c});
    const auto newest=p.AutoTouchbackRevision();
    check(newest>first&&p.Primary()==c,"only the winning admission from a burst qualifies");
    p.Reconcile({a,b},{});
    check(p.Primary()==b&&!p.AutoTouchbackRevision(),"disconnect fallback is not a fresh admission");
    p.Reconcile({a,b,c},{c},{b});
    check(p.Primary()==b&&!p.AutoTouchbackRevision(),"protected primary prevents both takeover and delayed control");
    p.Reconcile({a,b,c},{});
    check(!p.AutoTouchbackRevision(),"releasing protection does not replay the skipped admission");
    p.Reconcile({a,b,c},{c});
    check(p.Primary()==c&&p.AutoTouchbackRevision()>newest,"a committed new binding may qualify even with the same session key");
    const auto rebound=p.AutoTouchbackRevision();
    p.Reconcile({a,b,c},{c});
    check(p.AutoTouchbackRevision()>rebound,"re-binding the current primary invalidates the old request");
    settings.mode=MeetingMode::Manual;p.Configure(settings);
    check(!p.AutoTouchbackRevision(),"manual mode cancels a waiting automatic admission");
    p.Reconcile({a,b},{a});
    check(p.Primary()==a&&!p.AutoTouchbackRevision(),"manual mode never enables an arrival even when it must fill a vacancy");
    check(p.Focus(b,true)&&!p.AutoTouchbackRevision(),"ordinary focus and expand are not sidebar double-clicks");
    check(!p.Focus(a,true,42,true)&&!p.AutoTouchbackRevision(),"rejected focus cannot request control");
    check(p.Focus(a,true,{},true)&&p.AutoTouchbackRevision(),"double-clicking a preview qualifies in manual mode");
    const auto manual=p.AutoTouchbackRevision();
    check(p.Focus(a,true,{},true)&&p.AutoTouchbackRevision()==manual,"idempotent selection has no second request");
    settings.autoTouchback=false;p.Configure(settings);
    check(!p.AutoTouchbackRevision()&&p.Focus(b,true,{},true)&&!p.AutoTouchbackRevision(),"Off cancels and gates sidebar selection");
    settings.autoTouchback=true;settings.mode=MeetingMode::Automatic;p.Configure(settings);
    check(!p.AutoTouchbackRevision(),"changing preferences cannot replay an old selection");
    p.SetLayout(false);
    p.Reconcile({a,b,c},{c});
    check(!p.AutoTouchbackRevision()&&p.Focus(a,true,{},true)&&!p.AutoTouchbackRevision(),"Grid arrivals and Grid double-clicks do not qualify");
    p.SetFocusView(a);p.Reconcile({a,b},{b});
    check(p.View()==MeetingView::Focus&&p.Primary()==b&&p.AutoTouchbackRevision(),"Focus remains part of Presentation");
    p.SetLayout(false);p.SetLayout(true);
    check(!p.AutoTouchbackRevision(),"layout round trip does not resume a request");
    p.Reconcile({},{});p.SetLayout(true);p.Reconcile({a},{});
    check(p.Primary()==a&&!p.AutoTouchbackRevision(),"reconciliation alone cannot grant control");
    p.Reconcile({},{});settings.autoEnter=true;p.Configure(settings);
    p.Reconcile({a},{a});p.Reconcile({a,b},{b});
    check(p.Primary()==b&&p.AutoTouchbackRevision(),"second admission can both enter Presentation and win automatic selection");
    p.Reconcile({},{});p.Reconcile({a},{a});p.Reconcile({a,b},{b},{a});
    check(p.Primary()==a&&!p.AutoTouchbackRevision(),"entry preserving a controlled route is not a new selection for input");
}
void policy(){
    MeetingPresentationPolicy p;
    p.Reconcile({a,b},{a,b});
    check(p.Settings().enabled && p.Settings().mode==MeetingMode::Automatic && !p.Primary(),"default is Grid with Automatic primary selection");
    auto manual=p.Settings();manual.mode=MeetingMode::Manual;p.Configure(manual);
    check(p.Focus(b,true),"manual focus");
    auto g=p.Geometry({{0,1,a},{1,2,b}},{1000,500});
    check(g && (*g)[1].width==840 && (*g)[0].x==840,"primary geometry is not slot order, 84/16 right");
    auto o=p.Settings();o.sidebar=MeetingSidebar::Left;p.Configure(o);
    g=p.Geometry({{0,1,a},{1,2,b}},{1000,500});
    check(g && (*g)[1].x==160 && (*g)[0].x==0,"left mirrors geometry");
    p.Reconcile({a,b,c},{c});check(p.Primary()==b,"manual newcomer cannot steal");
    check(p.Focus(b,false) && !p.Primary(),"double main explicit split");
    o.mode=MeetingMode::Automatic;p.Configure(o);check(!p.Primary(),"changing primary preference does not choose a layout");
    check(p.Focus(c,true),"explicit Presentation selection uses latest candidate");
    check(p.Focus(c,false),"auto exit");auto rev=p.Revision();p.Configure(o);
    p.Reconcile({a,b,c},{});check(!p.Primary()&&p.Suspended()&&p.Revision()==rev,"same setting and poll do not resume");
    p.Reconcile({a,c},{});check(p.Suspended(),"departure does not resume");
    const SessionKey b2{"b",2};p.Reconcile({a,c,b2},{b2});check(!p.Primary()&&p.Suspended(),"new admission does not leave Grid");
    check(p.Focus(b2,true),"operator explicitly reenters Presentation");
    check(!p.Focus(b,true),"old generation refused");
    check(p.Focus(b2,false),"suspend before a same-session new binding admission");
    p.Reconcile({a,c,b2},{b2});check(!p.Primary()&&p.Suspended(),"same-session committed readmission cannot select layout");
    p.Reconcile({},{});check(!p.Primary()&&!p.Suspended(),"empty clears transient state");
    o.audioFollow=false;p.Configure(o);p.Reconcile({a,b},{a,b});check(!p.Settings().audioFollow,"entry preserves false preference");
    std::vector<SessionKey> many;std::vector<MeetingSlot> slots;
    for(unsigned i=0;i<16;++i){many.push_back({std::to_string(i),1});slots.push_back({i,1,many.back()});}
    p.Reconcile(many,many);check(p.Focus(many.back(),true),"explicit entry for paging");g=p.Geometry(slots,{1280,720});check(g&&g->size()==16&&p.PageCount()>1,"bounded preview paging retains all bindings");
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
    AudioPolicyEngine master(AudioControlMode::Manual,AudioMixMode::Mix);
    master.ReconcilePresented({a,b},{a,b});master.SetSessionEnabled(a,true);master.SetSessionEnabled(b,true);
    const auto selected=master.EnabledSessions();master.SetMasterMuted(true);
    check(master.Evaluate({{a,true,true},{b,true,true}},{3}).audibleSessions.empty()&&master.EnabledSessions()==selected,"master mute preserves source intentions");
    master.ReconcilePresented({a,b,c},{c});master.SetSessionEnabled(c,true);
    check(master.Evaluate({{a,true,true},{b,true,true},{c,true,true}},{3}).audibleSessions.empty(),"new arrivals cannot bypass master mute");
    master.SetMasterMuted(false);
    check(master.Evaluate({{a,true,true},{b,true,true},{c,true,true}},{3}).audibleSessions.size()==3,"unmute restores retained and newly selected sources");
    AudioPolicyEngine e(AudioControlMode::Manual,AudioMixMode::Mix);
    e.ReconcilePresented({a,b,c},{a,b,c});e.SetSessionEnabled(b,true);e.SetSessionEnabled(c,true);
    e.FollowPrimary(a);auto r=e.Evaluate({{a,true,true},{b,true,true},{c,true,true}},{3});
    check(r.audibleSessions==std::vector<SessionKey>{b,c}&&std::abs(r.gains[0]-.08)<1e-8,
        "manual mix never enables an unselected primary");
    e.SetSessionEnabled(a,true);r=e.Evaluate({{a,true,true},{b,true,true},{c,true,true}},{3});
    check(r.audibleSessions.size()==3 && std::abs(r.gains[0]-.84)<1e-8 && std::abs(r.gains[1]-.08)<1e-8,"84/8/8 final weights");
    e.SetSessionEnabled(a,false);e.FollowPrimary(a);r=e.Evaluate({{a,true,true},{b,true,true},{c,true,true}},{3});
    check(r.audibleSessions.size()==2&&std::abs(r.gains[0]-.08)<1e-8,"explicit main mute not undone, peers never inherit 84 percent");
    e.FollowPrimary(std::nullopt);r=e.Evaluate({{a,true,true},{b,true,true},{c,true,true}},{3});
    check(r.gains.size()==2&&r.gains[0]==.5,"follow off preserves selected peers and returns normal weights");
    AudioPolicyEngine x(AudioControlMode::Manual,AudioMixMode::Exclusive);x.ReconcilePresented({a,b},{a,b});x.FollowPrimary(a);x.FollowPrimary(b);
    check(!x.Focus()&&x.EnabledSessions().empty(),"manual exclusive leaves both sources off until explicitly selected");
    check(x.SetSessionEnabled(b,true)&&x.Focus()==b,"enable the current primary");
    x.FollowPrimary(std::nullopt);check(x.Focus()==b,"off keeps current selection");
    x.FollowPrimary(a);x.SetSessionEnabled(a,true);r=x.Evaluate({{a,true,false},{b,true,true}},{2});check(r.audibleSessions.empty(),"missing main does not fall back to old audio");
    x.SetSessionEnabled(a,false);x.ReconcilePresented({a,b},{a});x.FollowPrimary(a);
    check(x.Evaluate({{a,true,true},{b,true,true}},{2}).audibleSessions.empty(),"recovery ordering hint cannot reset explicit mute or imitate a new binding");
    x.ReconcilePresented({a,b},{a},{a});x.FollowPrimary(a);
    check(x.Evaluate({{a,true,true},{b,true,true}},{2}).audibleSessions.empty(),"a new binding starts with the manual default");
}
void centeredPreviews(){
    MeetingPresentationPolicy p;
    p.Reconcile({a,b,c},{a,b,c});check(p.Focus(a,true),"focus for compact preview fixture");
    const std::vector<MeetingSlot> slots{{0,1,a},{1,1,b},{2,1,c}};
    auto g=p.Geometry(slots,{1920,1080});
    check(g&&g->size()==3,"compact preview geometry exists");
    const auto& upper=(*g)[1];const auto& lower=(*g)[2];
    check(std::abs(upper.height-172.8)<1e-8&&std::abs(lower.height-172.8)<1e-8,
          "landscape previews use compact content height rather than half the canvas");
    check(std::abs(upper.y-355.2)<1e-8&&std::abs(lower.y-552)<1e-8,
          "two previews form a vertically centered stack with one modest 24-pixel gap");
    check(upper.x==1612.8&&lower.x==upper.x&&upper.width==307.2,
          "compact stack preserves the 84/16 division");
    auto settings=p.Settings();settings.sidebar=MeetingSidebar::Left;p.Configure(settings);
    const auto mirrored=p.Geometry(slots,{1920,1080});
    check(mirrored&&(*mirrored)[1].x==0&&(*mirrored)[1].y==upper.y&&(*mirrored)[2].y==lower.y,
          "left and right preview stacks have the same centered vertical geometry");
    auto mixed=slots;mixed[1].displayAspectRatio=16.0/9;mixed[2].displayAspectRatio=9.0/16;
    g=p.Geometry(mixed,{1920,1080});
    check(g&&std::abs((*g)[1].y-168.5333333333333)<1e-8&&std::abs((*g)[2].height-546.1333333333333)<1e-8,
          "mixed portrait and landscape previews use decoded content proportions");
    check(std::abs((*g)[2].y-(*g)[1].y-(*g)[1].height-24)<1e-8&&
          std::abs((*g)[1].y-(1080-(*g)[2].y-(*g)[2].height))<1e-8,
          "mixed content keeps a small gap and balanced outer margins");
    mixed[1].displayAspectRatio=9.0/16;g=p.Geometry(mixed,{1920,1080});
    check(g&&std::abs((*g)[1].y)<1e-8&&std::abs((*g)[1].height-528)<1e-8&&
          std::abs((*g)[2].y-552)<1e-8&&std::abs((*g)[2].height-528)<1e-8,
          "tall previews share the available height without overlap or clipping");
    for(const auto invalid:{0.0,-1.0,std::numeric_limits<double>::infinity(),std::numeric_limits<double>::quiet_NaN()}){
        auto unknown=slots;unknown[1].displayAspectRatio=invalid;unknown[2].displayAspectRatio=invalid;
        check(p.Geometry(unknown,{1920,1080})==mirrored,"unknown source ratios safely use compact 16:9 previews");
    }
    for(unsigned total=2;total<=16;++total){
        MeetingPresentationPolicy paged;std::vector<SessionKey> sessions;std::vector<MeetingSlot> pageSlots;
        for(unsigned i=0;i<total;++i){sessions.push_back({std::to_string(i),1});pageSlots.push_back({i,1,sessions.back(),16.0/9});}
        paged.Reconcile(sessions,sessions);check(paged.Focus(sessions[0],true),"paged compact focus");
        for(unsigned page=0;page<paged.PageCount();++page){
            check(paged.SetPage(page),"compact page is selectable");
            for(const auto size:{SurfaceExtent{1920,1080},SurfaceExtent{1279,719},SurfaceExtent{600,1000},SurfaceExtent{1000,100}}){
                const auto layout=paged.Geometry(pageSlots,size);check(bool(layout),"compact resized page exists");
                double firstTop=-1,lastBottom=0;unsigned visible=0;
                for(const auto& region:*layout){
                    if(region.slotId==0||!region.visible)continue;
                    check(region.width>0&&region.height>0&&region.x>=0&&region.y>=-1e-8&&
                          region.x+region.width<=size.width+1e-8&&region.y+region.height<=size.height+1e-8,
                          "every visible preview stays within the canvas");
                    if(firstTop<0)firstTop=region.y;else check(region.y>=lastBottom,"preview cards never overlap");
                    lastBottom=region.y+region.height;++visible;
                }
                check(visible>0&&visible<=4&&std::abs(firstTop-(size.height-lastBottom))<1e-8,
                      "each page centers its own visible preview stack including the last partial page");
            }
        }
        check(paged.Previews().size()==total-1&&paged.Primary()==sessions[0],"geometry cannot change bindings or primary");
    }
}
}
void focusView(){
    for(unsigned count:{2U,4U,7U,16U}){
        MeetingPresentationPolicy p;std::vector<SessionKey> keys;std::vector<MeetingSlot> slots;
        for(unsigned i=0;i<count;++i){keys.push_back({std::to_string(i),1});slots.push_back({i,1,keys.back(),16.0/9});}
        p.Reconcile(keys,keys);check(!p.SetFocusView(keys[0]),"split has no current primary to expand");
        check(p.Focus(keys[0],true)&&p.SetFocusView(keys[0]),"sidebar expands exact primary");
        const auto settings=p.Settings();const auto revision=p.Revision();
        check(p.SetFocusView(keys[0])&&p.Revision()==revision,"focus retry is idempotent");
        check(!p.SetFocusView(keys[1])&&p.Revision()==revision,"focus cannot silently select a different source");
        for(const auto extent:{SurfaceExtent{1920,1080},SurfaceExtent{600,1000}}){
            auto g=p.Geometry(slots,extent);check(g&&g->size()==count,"focus retains every admitted slot");
            unsigned shown=0;for(const auto& slot:*g)if(slot.visible){++shown;check(slot.slotId==0&&slot.x==0&&slot.y==0&&slot.width==extent.width&&slot.height==extent.height,"focus fills the logical canvas");}
            check(shown==1,"all previews hidden without removing slots");
        }
        check(p.Settings()==settings&&p.Previews().size()==count-1,"view cannot mutate settings or membership");
        check(p.Focus(keys[0],true)&&p.View()==MeetingView::Sidebar,"first return restores sidebar");
        check(p.SetFocusView(keys[0]),"enter Focus before preference change");
        auto preference=p.Settings();preference.focusOnDoubleClick=false;p.Configure(preference);
        check(p.View()==MeetingView::Sidebar&&p.Primary()==keys[0],"disabling Focus double-click restores Sidebar without changing main");
        check(p.Focus(keys[0],false)&&p.View()==MeetingView::Split,"explicit split still restores base layout");
        auto options=p.Settings();options.mode=MeetingMode::Automatic;p.Configure(options);
        check(!p.Primary()&&p.Focus(keys.back(),true)&&p.SetFocusView(keys.back()),"Automatic preference retains Grid until explicit selection, then primary can expand");
        options=p.Settings();options.gridOnDoubleClick=true;p.Configure(options);
        check(p.View()==MeetingView::Focus,"changing only Split cycle preference does not change current view");
        const SessionKey newer{"newer",1};keys.push_back(newer);p.Reconcile(keys,{newer});
        check(p.Primary()==newer&&p.View()==MeetingView::Focus,"automatic admissions change primary without revealing rail");
        p.Reconcile({},{});check(p.View()==MeetingView::Split,"empty presentation clears transient focus");
    }
}
int main(){try{automaticLayoutEntry();automaticDoesNotChooseLayout();sharedPrimarySelection();automaticLayoutDuringTouchback();autoTouchbackSelections();policy();audio();centeredPreviews();focusView();std::cout<<"Meeting presentation policy passed\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
