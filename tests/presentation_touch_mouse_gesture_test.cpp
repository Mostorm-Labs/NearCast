#include "ui/PresentationControls.h"
#include <iostream>
#include <stdexcept>
using namespace nearcast::ui;
using namespace nearcast::presentation;
using namespace axent::input;
void check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
int main(){try{
    PresentationControlTarget target{{"gesture",1},0,1,1};ControlsFrame frame;
    frame.regions={{target,{0,0,0,1280,720},false,false}};frame.regions[0].protocol="webcast";
    frame.regions[0].desktopSource=true;frame.regions[0].touchbackSupported=true;
    PresentationTouchbackInput input;input.Update(frame,1280,720);Limits limits;limits.allow_touch=false;limits.modifier_mask=0;limits.allow_continuous_wheel=false;
    check(input.SetTargetEnabled(target,true,0,100,limits,TouchbackInputMode::TouchToMouse),"arm conversion on Mouse-only stream");
    std::uint64_t id=0;
    auto sample=[&](std::uint64_t time,std::vector<PresentationTouchPoint> points){input.Sample(++id,time,points);return input.TakeSamples();};
    check(sample(1000,{{1,PresentationTouchPhase::Down,640,360}}).empty(),"Down cannot emit a speculative click");
    auto out=sample(101000,{{1,PresentationTouchPhase::Up,640,360}});
    check(out.size()==2&&out[0].inputType==Type::Mouse&&out[0].mouse.kind==MouseKind::Buttons&&out[0].mouse.buttons==1&&out[1].mouse.buttons==0,"tap emits only left Down/Up");
    check(sample(200000,{{1,PresentationTouchPhase::Down,600,360}}).empty(),"first finger waits");
    check(sample(250000,{{1,PresentationTouchPhase::Move,600,360},{2,PresentationTouchPhase::Down,680,360}}).empty(),"second finger waits without left click");
    check(sample(300000,{{1,PresentationTouchPhase::Up,600,360},{2,PresentationTouchPhase::Move,680,360}}).empty(),"two-finger tap waits for both releases");
    out=sample(320000,{{2,PresentationTouchPhase::Up,680,360}});
    check(out.size()==2&&out[0].mouse.buttons==2&&out[0].mouse.x==32768&&out[1].mouse.buttons==0,"two fingers produce centered right click only");
    sample(400000,{{3,PresentationTouchPhase::Down,640,360}});
    out=sample(450000,{{3,PresentationTouchPhase::Move,640,400}});
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Wheel&&out[0].mouse.buttons==0&&out[0].mouse.wheel_y==120,"default swipe has 1x gesture speed and keeps the reversed wheel direction");
    out=sample(470000,{{3,PresentationTouchPhase::Up,640,400}});check(out.empty(),"scroll release emits no click");
    input.Mouse(480000,MouseKind::Wheel,640,360,0,0,120,-240);out=input.TakeSamples();
    check(out.size()==1&&out[0].mouse.wheel_x==120&&out[0].mouse.wheel_y==-240,"physical wheel keeps its direction in gesture mode");
    sample(500000,{{4,PresentationTouchPhase::Down,640,360}});input.Advance(1000000);out=input.TakeSamples();
    check(out.empty()&&input.GestureFeedback(1000000)->stage==TouchMouseFeedbackStage::Armed,"500 ms arms drag with green halo and no speculative left Down");
    input.Advance(1100000);check(input.TakeSamples().empty(),"long press does not duplicate Down");
    input.Mouse(1101000,MouseKind::Buttons,900,360,2);check(input.TakeSamples().empty(),"physical mouse cannot interrupt touch drag");
    out=sample(1150000,{{4,PresentationTouchPhase::Move,760,400}});
    check(out.size()==2&&out[0].mouse.kind==MouseKind::Buttons&&out[0].mouse.buttons==1&&out[1].mouse.kind==MouseKind::Move&&out[1].mouse.buttons==1,"move after green starts drag with left Down then Move");
    check(input.GestureFeedback(1150000)->stage==TouchMouseFeedbackStage::Dragging,"drag halo is distinct");
    out=sample(1200000,{{4,PresentationTouchPhase::Up,760,400}});
    check(out.back().mouse.kind==MouseKind::Buttons&&out.back().mouse.buttons==0,"drag releases on Up");
    input.Mouse(1210000,MouseKind::Move,900,360,2);check(input.TakeSamples().empty(),"blocked physical press is never replayed");
    input.Mouse(1220000,MouseKind::Buttons,900,360,0);input.Mouse(1230000,MouseKind::Buttons,900,360,2);out=input.TakeSamples();
    check(out.size()==1&&out[0].mouse.buttons==2,"fresh physical mouse press takes ownership");
    check(sample(1240000,{{5,PresentationTouchPhase::Down,640,360}}).empty(),"touch cannot interrupt physical mouse press");
    input.Mouse(1250000,MouseKind::Buttons,900,360,0);input.TakeSamples();
    check(sample(1260000,{{5,PresentationTouchPhase::Up,640,360}}).empty(),"blocked touch does not replay click after mouse release");
    sample(1300000,{{6,PresentationTouchPhase::Down,600,360},{7,PresentationTouchPhase::Down,680,360}});
    sample(1350000,{{6,PresentationTouchPhase::Move,550,360},{7,PresentationTouchPhase::Move,730,360}});
    check(sample(1400000,{{6,PresentationTouchPhase::Up,550,360},{7,PresentationTouchPhase::Up,730,360}}).empty(),"pinch emits neither click nor unsupported zoom");
    check(sample(1410000,{{20,PresentationTouchPhase::Down,600,360},{21,PresentationTouchPhase::Down,640,360},{22,PresentationTouchPhase::Down,680,360},{23,PresentationTouchPhase::Down,720,360}}).empty(),"four fingers reject whole gesture");
    check(sample(1450000,{{20,PresentationTouchPhase::Up,600,360},{21,PresentationTouchPhase::Up,640,360},{22,PresentationTouchPhase::Up,680,360},{23,PresentationTouchPhase::Up,720,360}}).empty(),"extra fingers cannot restart a tap in the same frame");
    sample(1500000,{{8,PresentationTouchPhase::Down,640,360}});input.Advance(2000000);sample(2050000,{{8,PresentationTouchPhase::Move,700,360}});
    input.SetInputActive(false);out=input.TakeSamples();check(out.size()==1&&out[0].mouse.kind==MouseKind::Cancel&&input.TargetArmed(target),"background cancels drag while retaining intent");
    input.SetInputActive(true,2100000);check(sample(2200000,{{8,PresentationTouchPhase::Up,640,360}}).empty(),"foreground does not replay held gesture");
    sample(2300000,{{9,PresentationTouchPhase::Down,640,360}});input.Advance(2800000);sample(2850000,{{9,PresentationTouchPhase::Move,700,360}});
    input.SetTargetEnabled(target,false);out=input.TakeSamples();check(out.size()==1&&out[0].mouse.kind==MouseKind::Cancel,"disable releases synthetic left button");
    input.SetTargetEnabled(target,true,0,100,limits,TouchbackInputMode::TouchToMouse);
    sample(2860000,{{30,PresentationTouchPhase::Down,640,360}});
    check(input.GestureFeedback(2860000)->stage==TouchMouseFeedbackStage::Holding,"initial halo is holding");
    input.Advance(3360000);check(input.TakeSamples().empty(),"armed halo cannot press a button");
    input.Advance(3760000);check(input.TakeSamples().empty(),"old 900 ms threshold no longer triggers right click");
    input.Advance(4859999);check(input.TakeSamples().empty(),"right click waits entire 2000 ms");
    input.Advance(4860000);out=input.TakeSamples();
    check(out.size()==2&&out[0].mouse.buttons==2&&out[1].mouse.buttons==0,"2000 ms stationary sends right click down/up");
    check(input.GestureFeedback(4860000)->stage==TouchMouseFeedbackStage::RightClick,"right-click feedback remains until release");
    input.Advance(5100000);check(input.TakeSamples().empty(),"right click fires once");
    check(sample(5200000,{{30,PresentationTouchPhase::Move,760,400}}).empty(),"right-click gesture cannot turn into drag");
    check(sample(5300000,{{30,PresentationTouchPhase::Up,760,400}}).empty()&&!input.GestureFeedback(5300000),"right release does not add a left click and hides halo");
    TouchMouseSettings settings;settings.rightClick=TouchMouseRightClick::LongPress;settings.rightHoldMs=700;
    check(input.SetGestureSettings(target,settings),"apply long-press-only and custom duration");
    sample(5400000,{{31,PresentationTouchPhase::Down,640,360},{32,PresentationTouchPhase::Down,680,360}});
    check(sample(5500000,{{31,PresentationTouchPhase::Up,640,360},{32,PresentationTouchPhase::Up,680,360}}).empty(),"long-press-only disables two-finger right tap");
    sample(5600000,{{33,PresentationTouchPhase::Down,640,360}});input.Advance(6300000);out=input.TakeSamples();
    check(out.size()==2&&out[0].mouse.buttons==2,"configured 700 ms threshold applied");sample(6400000,{{33,PresentationTouchPhase::Up,640,360}});
    settings.rightClick=TouchMouseRightClick::TwoFingerTap;settings.reverseScroll=true;settings.feedback=false;input.SetGestureSettings(target,settings);
    sample(6500000,{{34,PresentationTouchPhase::Down,640,360}});input.Advance(8600000);
    check(input.TakeSamples().empty()&&!input.GestureFeedback(8600000),"two-finger-only has no stationary right click even after two seconds and halo can be disabled");
    sample(8700000,{{34,PresentationTouchPhase::Up,640,360}});
    sample(8800000,{{35,PresentationTouchPhase::Down,640,360}});out=sample(8850000,{{35,PresentationTouchPhase::Move,680,400}});
    check(out.size()==1&&out[0].mouse.wheel_y==120&&out[0].mouse.wheel_x==120,"default reverse setting and gesture speed cover both wheel axes");sample(8900000,{{35,PresentationTouchPhase::Up,680,400}});
    settings.reverseScroll=false;settings.feedback=true;input.SetGestureSettings(target,settings);
    sample(9000000,{{36,PresentationTouchPhase::Down,640,360}});out=sample(9050000,{{36,PresentationTouchPhase::Move,680,400}});
    check(out.size()==1&&out[0].mouse.wheel_y==-120&&out[0].mouse.wheel_x==-120,"explicit standard setting restores the previous wheel direction at the selected speed");sample(9100000,{{36,PresentationTouchPhase::Up,680,400}});
    sample(9200000,{{37,PresentationTouchPhase::Down,640,360}});sample(9750000,{{37,PresentationTouchPhase::Move,700,360}});
    settings.rightHoldMs=1000;input.SetGestureSettings(target,settings);out=input.TakeSamples();
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Cancel&&!input.GestureFeedback(9750000),"configuration change cancels held drag immediately");
    check(sample(9800000,{{37,PresentationTouchPhase::Up,700,360}}).empty(),"settings change cannot replay a held finger");
    settings.rightClick=TouchMouseRightClick::Both;settings.rightHoldMs=2000;input.SetGestureSettings(target,settings);
    sample(9810000,{{38,PresentationTouchPhase::Down,640,360}});
    check(sample(11910000,{{38,PresentationTouchPhase::Cancel,640,360}}).empty()&&!input.GestureFeedback(11910000),"late cancellation cannot commit pending right click");
    for(const bool reverse:{false,true}){settings.reverseScroll=reverse;const auto parsed=ParseTouchMouseSettings(TouchMouseSettingsJson(settings));check(parsed&&*parsed==settings,"both scroll settings roundtrip without inheriting the new default");}
    check(!ParseTouchMouseSettings(R"({"rightClick":"both","rightHoldMs":18446744073709551615,"scrollDirection":"follow-finger","feedback":true})"),"huge duration cannot wrap");
    check(!ParseTouchMouseSettings(R"({"rightClick":"both","rightHoldMs":500,"scrollDirection":"follow-finger","feedback":true})"),"right click must follow drag readiness");
    const auto legacy=ParseTouchMouseSettings(R"({"rightClick":"both","rightHoldMs":2000,"scrollDirection":"reverse","feedback":true})");
    check(legacy&&legacy->scrollSpeed==1,"settings without scroll speed use the product default of 1x");
    for(double speed:{0.5,1.0,2.0,4.0}){settings.scrollSpeed=speed;const auto parsed=ParseTouchMouseSettings(TouchMouseSettingsJson(settings));check(parsed&&*parsed==settings,"supported scroll speeds roundtrip");}
    for(double speed:{0.0,0.49,4.01,1e100}){settings.scrollSpeed=speed;check(!ParseTouchMouseSettings(TouchMouseSettingsJson(settings)),"out-of-range scroll speed rejected");}
    settings.scrollSpeed=2;
    limits.allow_touch=true;input.SetTargetEnabled(target,true,10,2900000,limits,TouchbackInputMode::Native);
    out=sample(12000000,{{10,PresentationTouchPhase::Down,640,360}});check(out.size()==1&&out[0].inputType==Type::Touch,"native mode is exclusive and still sends real Touch");
    check(!input.GestureFeedback(12000000),"native input never displays a gesture halo");
    input.CancelAll();input.TakeSamples();input.SetTargetEnabled(target,false);input.TakeSamples();
    limits.allow_touch=false;input.SetTargetEnabled(target,true,0,3100000,limits,TouchbackInputMode::TouchToMouse);
    sample(12200000,{{11,PresentationTouchPhase::Down,640,360}});
    for(unsigned i=1;i<90&&input.Armed();++i)input.Sample(++id,12200000+i*1000,{{11,PresentationTouchPhase::Move,640,360+double(i%2?12:0)}});
    out=input.TakeSamples();check(!input.Armed()&&out.size()<=64,"unmergeable gesture wheel overload stops instead of accumulating unbounded samples");

    // The same swipe must retain its full distance across sparse callbacks,
    // high-frequency native history, receiver DPI and polling boundaries.
    auto swipe=[&](double dpi,double speed,bool reverse,bool dense,bool drain){
        PresentationTouchbackInput scroll;scroll.Update(frame,1280*dpi,720*dpi,0,dpi);
        TouchMouseSettings config;config.scrollSpeed=speed;config.reverseScroll=reverse;
        check(scroll.SetTargetEnabled(target,true,0,0,limits,TouchbackInputMode::TouchToMouse,config),"arm scroll regression");
        std::int64_t totalX=0,totalY=0;std::size_t wheels=0;std::uint64_t seq=0;
        auto collect=[&]{for(const auto& s:scroll.TakeSamples()){check(s.inputType==Type::Mouse&&s.mouse.kind==MouseKind::Wheel&&s.mouse.buttons==0&&s.mouse.wheel_unit==WheelUnit::Detent120,"swipe only emits negotiated wheels");totalX+=s.mouse.wheel_x;totalY+=s.mouse.wheel_y;++wheels;}};
        scroll.Sample(++seq,1000,{{1,PresentationTouchPhase::Down,200*dpi,150*dpi}});
        const unsigned count=dense?1600:1;
        for(unsigned i=1;i<=count;++i){
            scroll.Sample(++seq,1000+i*100,{{1,PresentationTouchPhase::Move,(200+100.0*i/count)*dpi,(150+400.0*i/count)*dpi}});
            if(drain)collect();
        }
        // Include a fractional final movement on Up, beyond the last Move.
        scroll.Sample(++seq,200000,{{1,PresentationTouchPhase::Up,300.5*dpi,550.5*dpi}});collect();
        check(scroll.Armed()&&!scroll.GestureFeedback(200000),"dense history does not disable control or leave a gesture");
        const auto direction=reverse?1:-1;
        check(totalX==0&&totalY==direction*static_cast<std::int64_t>(std::trunc(400.5*3*speed)),"vertical lock filters cross-axis drift and conserves full main-axis distance, gain, direction and sub-unit remainder");
        if(!drain)check(wheels==1,"adjacent same-direction wheels form one bounded sample");
    };
    for(double dpi:{1.0,1.5,2.0})for(double speed:{0.5,1.0,2.0,4.0})for(bool reverse:{false,true})for(bool dense:{false,true})for(bool drain:{false,true})swipe(dpi,speed,reverse,dense,drain);

    // Once a clear direction is chosen, jitter, reversals and a curved tail
    // cannot start a second native wheel axis inside the same gesture.
    for(const bool horizontal:{false,true})for(const double dpi:{1.0,1.5,2.0}){
        PresentationTouchbackInput locked;locked.Update(frame,1280*dpi,720*dpi,0,dpi);
        check(locked.SetTargetEnabled(target,true,0,0,limits,TouchbackInputMode::TouchToMouse),"arm axis lock");
        auto point=[&](PresentationTouchPhase phase,double main,double cross){return PresentationTouchPoint{1,phase,(200+(horizontal?main:cross))*dpi,(150+(horizontal?cross:main))*dpi};};
        locked.Sample(1,1000,{point(PresentationTouchPhase::Down,0,0)});
        std::int64_t total=0;
        const auto collect=[&]{for(const auto& s:locked.TakeSamples()){
            check(s.mouse.kind==MouseKind::Wheel&&(horizontal?s.mouse.wheel_y:s.mouse.wheel_x)==0,"minor axis remains suppressed");
            total+=horizontal?s.mouse.wheel_x:s.mouse.wheel_y;
        }};
        locked.Sample(2,11000,{point(PresentationTouchPhase::Move,12,1)});collect();
        locked.Sample(3,21000,{point(PresentationTouchPhase::Move,100,-2)});collect();
        locked.Sample(4,31000,{point(PresentationTouchPhase::Move,80,80)});collect();
        locked.Sample(5,41000,{point(PresentationTouchPhase::Up,80.5,85)});collect();
        check(total==241,"axis lock preserves main-axis reversals and fractional release distance");
        // A new gesture chooses its own axis rather than inheriting the old lock.
        locked.Sample(6,51000,{point(PresentationTouchPhase::Down,0,0)});
        locked.Sample(7,61000,{point(PresentationTouchPhase::Move,0,40)});
        const auto next=locked.TakeSamples();check(next.size()==1&&(horizontal?next[0].mouse.wheel_y:next[0].mouse.wheel_x)==120,"new gesture can scroll the opposite axis");
        locked.Sample(8,71000,{point(PresentationTouchPhase::Cancel,0,40)});locked.TakeSamples();
        locked.Mouse(81000,MouseKind::Wheel,640*dpi,360*dpi,0,0,12,120);
        const auto physical=locked.TakeSamples();check(physical.size()==1&&physical[0].mouse.wheel_x==12&&physical[0].mouse.wheel_y==120,"axis lock never filters real two-axis mouse wheel input");
    }

    PresentationTouchbackInput reversal;reversal.Update(frame,1280,720);
    reversal.SetTargetEnabled(target,true,0,0,limits,TouchbackInputMode::TouchToMouse);
    reversal.Sample(1,1000,{{1,PresentationTouchPhase::Down,640,300}});
    reversal.Sample(2,11000,{{1,PresentationTouchPhase::Move,640,340}});
    reversal.Sample(3,21000,{{1,PresentationTouchPhase::Move,640,380}});
    reversal.Sample(4,31000,{{1,PresentationTouchPhase::Move,640,360}});
    reversal.Sample(5,41000,{{1,PresentationTouchPhase::Up,640,350}});
    out=reversal.TakeSamples();
    check(out.size()==2&&out[0].mouse.wheel_y==240&&out[1].mouse.wheel_y==-90&&out[0].timeUs==11000&&out[1].timeUs==31000,"wheel merging preserves reversal barriers and oldest sample time");
    std::cout<<"Touch-to-mouse tap, two-finger tap, scroll, long press, native coexistence and cleanup passed\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
