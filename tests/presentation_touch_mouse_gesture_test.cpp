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
    const auto tapFeedback=input.GestureFeedback(101000);
    check(tapFeedback&&tapFeedback->stage==TouchMouseFeedbackStage::Tap&&tapFeedback->x==640&&tapFeedback->y==360,"a recognized tap stays visible briefly at the release point");
    const auto fadingTap=input.GestureFeedback(221000);
    check(fadingTap&&fadingTap->opacity>0&&fadingTap->opacity<tapFeedback->opacity,"tap feedback fades after release");
    check(!input.GestureFeedback(281000),"tap feedback expires after release");
    check(sample(300000,{{1,PresentationTouchPhase::Down,600,360}}).empty(),"first finger waits");
    check(sample(330000,{{1,PresentationTouchPhase::Move,600,360},{2,PresentationTouchPhase::Down,680,360}}).empty(),"second finger waits without left click");
    check(sample(350000,{{1,PresentationTouchPhase::Up,600,360},{2,PresentationTouchPhase::Move,680,360}}).empty(),"two-finger tap waits for both releases");
    out=sample(370000,{{2,PresentationTouchPhase::Up,680,360}});
    check(out.size()==2&&out[0].mouse.buttons==2&&out[0].mouse.x==32768&&out[1].mouse.buttons==0,"two fingers produce centered right click only");
    const auto twoFingerFeedback=input.GestureFeedback(370000);
    check(twoFingerFeedback&&twoFingerFeedback->stage==TouchMouseFeedbackStage::RightClick&&twoFingerFeedback->x==640&&twoFingerFeedback->y==360,"two-finger right-click feedback appears at the center after both releases");
    sample(400000,{{3,PresentationTouchPhase::Down,640,360}});
    out=sample(450000,{{3,PresentationTouchPhase::Move,640,400}});
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Wheel&&out[0].mouse.buttons==0&&out[0].mouse.wheel_y==120,"default swipe has 1x gesture speed and keeps the reversed wheel direction");
    const auto scrollFeedback=input.GestureFeedback(450000);
    check(scrollFeedback&&scrollFeedback->stage==TouchMouseFeedbackStage::Scrolling&&scrollFeedback->scrollAngleDegrees==90,"a quick vertical swipe shows a vertical arrow while active");
    out=sample(470000,{{3,PresentationTouchPhase::Up,640,400}});check(out.empty(),"scroll release emits no click");
    check(!input.GestureFeedback(470000),"scroll feedback disappears as soon as the finger lifts");
    check(sample(471000,{{40,PresentationTouchPhase::Down,600,360},{41,PresentationTouchPhase::Down,680,360}}).empty(),"two contacts wait for movement before scrolling");
    check(sample(472000,{{40,PresentationTouchPhase::Move,602,400}}).empty(),"a staggered update waits for the second finger to move");
    out=sample(473000,{{41,PresentationTouchPhase::Move,682,400}});
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Wheel&&out[0].mouse.buttons==0&&out[0].mouse.wheel_y==120&&out[0].mouse.wheel_x==0,"two-finger swipe emits the same wheel input as one finger");
    const auto pairFeedback=input.GestureFeedback(473000);
    check(pairFeedback&&pairFeedback->stage==TouchMouseFeedbackStage::Scrolling&&pairFeedback->x==642&&pairFeedback->y==400&&pairFeedback->scrollAngleDegrees==90,"two-finger scroll feedback follows the midpoint");
    check(sample(474000,{{41,PresentationTouchPhase::Up,682,400}}).empty()&&!input.GestureFeedback(474000),"lifting either finger ends the two-finger scroll without a click");
    check(sample(475000,{{40,PresentationTouchPhase::Move,602,460}}).empty(),"the remaining finger cannot continue a two-finger scroll");
    check(sample(476000,{{40,PresentationTouchPhase::Up,602,460}}).empty(),"the remaining finger releases without a click");
    input.Mouse(480000,MouseKind::Wheel,640,360,0,0,120,-240);out=input.TakeSamples();
    check(out.size()==1&&out[0].mouse.wheel_x==120&&out[0].mouse.wheel_y==-240,"physical wheel keeps its direction in gesture mode");
    sample(500000,{{4,PresentationTouchPhase::Down,640,360}});
    const auto fillingArc=input.GestureFeedback(750000);
    check(fillingArc&&fillingArc->progress>0&&fillingArc->progress<1,"the progress arc fills during the hold");
    input.Advance(1499999);
    const auto beforeReady=input.GestureFeedback(1499999);
    check(input.TakeSamples().empty()&&beforeReady&&beforeReady->stage==TouchMouseFeedbackStage::Holding,"selection waits one full second");
    input.Advance(1500000);
    out=input.TakeSamples();
    const auto ready=input.GestureFeedback(1500000);
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Buttons&&out[0].mouse.buttons==1&&out[0].mouse.x==32768,"one second presses left at the stationary touch point");
    check(ready&&ready->stage==TouchMouseFeedbackStage::Dragging,"left button feedback appears as soon as left is pressed");
    input.Advance(3000000);check(input.TakeSamples().empty(),"holding longer does not repeat the press or trigger a right click");
    const auto stillHeld=input.GestureFeedback(3000000);
    check(stillHeld&&stillHeld->stage==TouchMouseFeedbackStage::Dragging,"left button feedback stays visible during a stationary hold");
    check(sample(3010000,{{4,PresentationTouchPhase::Move,640,360}}).empty(),"stationary updates do not move the remote pointer");
    input.Mouse(3020000,MouseKind::Buttons,900,360,2);check(input.TakeSamples().empty(),"physical mouse cannot interrupt the held left button");
    out=sample(3100000,{{4,PresentationTouchPhase::Move,760,400}});
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Move&&out[0].mouse.buttons==1,"movement after a long hold selects with the already pressed left button");
    const auto dragFeedback=input.GestureFeedback(3100000);
    check(dragFeedback&&dragFeedback->stage==TouchMouseFeedbackStage::Dragging&&dragFeedback->x==760&&dragFeedback->y==400,"drag feedback follows the finger");
    out=sample(3200000,{{4,PresentationTouchPhase::Up,760,400}});
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Buttons&&out[0].mouse.buttons==0&&!input.GestureFeedback(3200000),"lifting at the last drag position only releases left and hides its feedback");
    input.Mouse(3210000,MouseKind::Move,900,360,2);check(input.TakeSamples().empty(),"blocked physical press is never replayed");
    input.Mouse(3220000,MouseKind::Buttons,900,360,0);input.Mouse(3230000,MouseKind::Buttons,900,360,2);out=input.TakeSamples();
    check(out.size()==1&&out[0].mouse.buttons==2,"fresh physical mouse press takes ownership");
    check(sample(3240000,{{5,PresentationTouchPhase::Down,640,360}}).empty(),"touch cannot interrupt physical mouse press");
    input.Mouse(3250000,MouseKind::Buttons,900,360,0);input.TakeSamples();
    check(sample(3260000,{{5,PresentationTouchPhase::Up,640,360}}).empty(),"blocked touch does not replay click after mouse release");
    sample(3300000,{{6,PresentationTouchPhase::Down,600,360},{7,PresentationTouchPhase::Down,680,360}});
    check(sample(3330000,{{6,PresentationTouchPhase::Move,550,360}}).empty(),"a staggered pinch starts without scrolling");
    check(sample(3350000,{{7,PresentationTouchPhase::Move,760,360}}).empty(),"opposing finger movement cannot scroll even when the midpoint moves");
    check(sample(3400000,{{6,PresentationTouchPhase::Up,550,360},{7,PresentationTouchPhase::Up,760,360}}).empty(),"pinch emits neither click nor unsupported zoom");
    check(sample(3410000,{{20,PresentationTouchPhase::Down,600,360},{21,PresentationTouchPhase::Down,640,360},{22,PresentationTouchPhase::Down,680,360},{23,PresentationTouchPhase::Down,720,360}}).empty(),"four fingers reject whole gesture");
    check(sample(3450000,{{20,PresentationTouchPhase::Up,600,360},{21,PresentationTouchPhase::Up,640,360},{22,PresentationTouchPhase::Up,680,360},{23,PresentationTouchPhase::Up,720,360}}).empty(),"extra fingers cannot restart a tap in the same frame");
    sample(3500000,{{8,PresentationTouchPhase::Down,640,360}});out=sample(4550000,{{8,PresentationTouchPhase::Move,700,360}});
    check(out.size()==2&&out[0].mouse.kind==MouseKind::Buttons&&out[0].mouse.buttons==1&&out[0].mouse.x==32768&&out[1].mouse.kind==MouseKind::Move&&out[1].mouse.buttons==1,"a move after the deadline queues left down before moving even between polls");
    input.SetInputActive(false);out=input.TakeSamples();check(out.size()==1&&out[0].mouse.kind==MouseKind::Cancel&&input.TargetArmed(target),"background cancels drag while retaining intent");
    input.SetInputActive(true,4600000);check(sample(4650000,{{8,PresentationTouchPhase::Up,640,360}}).empty(),"foreground does not replay held gesture");
    sample(4700000,{{9,PresentationTouchPhase::Down,640,360}});sample(5750000,{{9,PresentationTouchPhase::Move,700,360}});
    input.SetTargetEnabled(target,false);out=input.TakeSamples();check(out.size()==1&&out[0].mouse.kind==MouseKind::Cancel,"disable releases synthetic left button");
    input.SetTargetEnabled(target,true,0,100,limits,TouchbackInputMode::TouchToMouse);
    sample(5800000,{{30,PresentationTouchPhase::Down,640,360}});
    input.Advance(8100000);out=input.TakeSamples();
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Buttons&&out[0].mouse.buttons==1,"a stationary hold presses left before lift");
    out=sample(8200000,{{30,PresentationTouchPhase::Up,640,360}});
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Buttons&&out[0].mouse.buttons==0&&!input.GestureFeedback(8200000),"lifting without movement releases the stationary press and hides feedback");
    TouchMouseSettings settings;settings.feedback=false;
    check(input.SetGestureSettings(target,settings),"disable gesture feedback");
    sample(8300000,{{34,PresentationTouchPhase::Down,640,360}});input.Advance(8600000);
    check(input.TakeSamples().empty()&&!input.GestureFeedback(8600000),"gesture feedback can be disabled");
    sample(8700000,{{34,PresentationTouchPhase::Up,640,360}});
    sample(8800000,{{35,PresentationTouchPhase::Down,640,360}});out=sample(8850000,{{35,PresentationTouchPhase::Move,680,400}});
    check(out.size()==1&&out[0].mouse.wheel_y==120&&out[0].mouse.wheel_x==120,"default reverse setting and gesture speed cover both wheel axes");
    check(!input.GestureFeedback(8850000),"scroll arrows respect the disabled feedback setting");
    sample(8900000,{{35,PresentationTouchPhase::Up,680,400}});
    settings.reverseScroll=false;settings.feedback=true;input.SetGestureSettings(target,settings);
    sample(9000000,{{36,PresentationTouchPhase::Down,640,360}});out=sample(9050000,{{36,PresentationTouchPhase::Move,680,400}});
    check(out.size()==1&&out[0].mouse.wheel_y==-120&&out[0].mouse.wheel_x==-120,"explicit standard setting restores the previous wheel direction at the selected speed");sample(9100000,{{36,PresentationTouchPhase::Up,680,400}});
    sample(9200000,{{37,PresentationTouchPhase::Down,640,360}});sample(10250000,{{37,PresentationTouchPhase::Move,700,360}});
    settings.scrollSpeed=2;input.SetGestureSettings(target,settings);out=input.TakeSamples();
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Cancel&&!input.GestureFeedback(10250000),"configuration change cancels held drag immediately");
    check(sample(10300000,{{37,PresentationTouchPhase::Up,700,360}}).empty(),"settings change cannot replay a held finger");
    sample(10400000,{{38,PresentationTouchPhase::Down,640,360}});
    check(sample(11910000,{{38,PresentationTouchPhase::Cancel,640,360}}).empty()&&!input.GestureFeedback(11910000),"late cancellation cannot commit a pending selection");
    for(const bool reverse:{false,true}){settings.reverseScroll=reverse;const auto parsed=ParseTouchMouseSettings(TouchMouseSettingsJson(settings));check(parsed&&*parsed==settings,"both scroll settings roundtrip without inheriting the new default");}
    check(!ParseTouchMouseSettings(R"({"rightClick":"both","rightHoldMs":18446744073709551615,"scrollDirection":"follow-finger","feedback":true})"),"huge duration cannot wrap");
    check(!ParseTouchMouseSettings(R"({"rightClick":"both","rightHoldMs":500,"scrollDirection":"follow-finger","feedback":true})"),"out-of-range legacy duration is rejected");
    const auto legacy=ParseTouchMouseSettings(R"({"rightClick":"both","rightHoldMs":2000,"scrollDirection":"reverse","feedback":true})");
    check(legacy&&legacy->scrollSpeed==1&&TouchMouseSettingsJson(*legacy).find("\"rightClick\":\"two-finger-tap\"")!=std::string::npos,"legacy settings default to 1x and report two-finger right click");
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

    PresentationTouchbackInput hold;
    hold.Update(frame,1280,720);
    check(hold.SetTargetEnabled(target,true,0,0,limits,TouchbackInputMode::TouchToMouse),"arm stationary hold regression");
    hold.Sample(1,1000,{{1,PresentationTouchPhase::Down,640,360}});
    hold.Sample(2,1001000,{{1,PresentationTouchPhase::Up,640,360}});
    out=hold.TakeSamples();
    check(out.size()==2&&out[0].mouse.kind==MouseKind::Buttons&&out[0].mouse.buttons==1&&out[1].mouse.kind==MouseKind::Buttons&&out[1].mouse.buttons==0,"a complete hold releases left even when lift arrives before the next poll");
    hold.Sample(3,1100000,{{2,PresentationTouchPhase::Down,640,360}});
    hold.Sample(4,2099999,{{2,PresentationTouchPhase::Up,640,360}});
    check(hold.TakeSamples().empty(),"lifting just before the hold deadline sends no button events");
    hold.Sample(5,2200000,{{3,PresentationTouchPhase::Down,640,360}});
    hold.Advance(3200000);out=hold.TakeSamples();
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Buttons&&out[0].mouse.buttons==1,"left is already pressed when cancellation starts");
    hold.Sample(6,3210000,{{3,PresentationTouchPhase::Cancel,640,360}});
    out=hold.TakeSamples();
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Cancel&&!hold.GestureFeedback(3210000),"cancel releases a stationary pressed button and clears its feedback");
    TouchMouseSettings hidden;hidden.feedback=false;
    check(hold.SetGestureSettings(target,hidden),"disable feedback for stationary hold");
    hold.Sample(7,3300000,{{4,PresentationTouchPhase::Down,640,360}});
    hold.Advance(4300000);out=hold.TakeSamples();
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Buttons&&out[0].mouse.buttons==1&&!hold.GestureFeedback(4300000),"stationary left press still works with feedback disabled");
    hold.SetInputActive(false);out=hold.TakeSamples();
    check(out.size()==1&&out[0].mouse.kind==MouseKind::Cancel,"window deactivation cancels a stationary left press");

    // The same swipe must retain its full distance across sparse callbacks,
    // high-frequency native history, receiver DPI and polling boundaries.
    auto swipe=[&](double dpi,double speed,bool reverse,bool dense,bool drain,bool twoFingers){
        PresentationTouchbackInput scroll;scroll.Update(frame,1280*dpi,720*dpi,0,dpi);
        TouchMouseSettings config;config.scrollSpeed=speed;config.reverseScroll=reverse;
        check(scroll.SetTargetEnabled(target,true,0,0,limits,TouchbackInputMode::TouchToMouse,config),"arm scroll regression");
        std::int64_t totalX=0,totalY=0;std::size_t wheels=0;std::uint64_t seq=0;
        auto collect=[&]{for(const auto& s:scroll.TakeSamples()){check(s.inputType==Type::Mouse&&s.mouse.kind==MouseKind::Wheel&&s.mouse.buttons==0&&s.mouse.wheel_unit==WheelUnit::Detent120,"swipe only emits negotiated wheels");totalX+=s.mouse.wheel_x;totalY+=s.mouse.wheel_y;++wheels;}};
        const auto send=[&](std::uint64_t time,PresentationTouchPhase phase,double x,double y){
            std::vector<PresentationTouchPoint> points{{1,phase,(x-(twoFingers?30:0))*dpi,y*dpi}};
            if(twoFingers)points.push_back({2,phase,(x+30)*dpi,y*dpi});
            scroll.Sample(++seq,time,points);
        };
        send(1000,PresentationTouchPhase::Down,200,150);
        const unsigned count=dense?1600:1;
        for(unsigned i=1;i<=count;++i){
            send(1000+i*100,PresentationTouchPhase::Move,200+100.0*i/count,150+400.0*i/count);
            if(drain)collect();
        }
        // Include a fractional final movement on Up, beyond the last Move.
        send(200000,PresentationTouchPhase::Up,300.5,550.5);collect();
        check(scroll.Armed()&&!scroll.GestureFeedback(200000),"dense history does not disable control or leave scroll feedback after release");
        const auto direction=reverse?1:-1;
        check(totalX==0&&totalY==direction*static_cast<std::int64_t>(std::trunc(400.5*3*speed)),"vertical lock filters cross-axis drift and conserves full main-axis distance, gain, direction and sub-unit remainder");
        if(!drain)check(wheels==1,"adjacent same-direction wheels form one bounded sample");
    };
    for(double dpi:{1.0,1.5,2.0})for(double speed:{0.5,1.0,2.0,4.0})for(bool reverse:{false,true})for(bool dense:{false,true})for(bool drain:{false,true})for(bool twoFingers:{false,true})swipe(dpi,speed,reverse,dense,drain,twoFingers);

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
        const auto arrow=locked.GestureFeedback(11000);
        check(arrow&&arrow->stage==TouchMouseFeedbackStage::Scrolling&&arrow->scrollAngleDegrees==(horizontal?0:90),"the feedback arrow follows the locked wheel axis");
        locked.Advance(1100000);
        const auto pausedArrow=locked.GestureFeedback(1100000);
        check(locked.TakeSamples().empty()&&pausedArrow&&pausedArrow->stage==TouchMouseFeedbackStage::Scrolling&&pausedArrow->x==arrow->x&&pausedArrow->y==arrow->y&&pausedArrow->scrollAngleDegrees==arrow->scrollAngleDegrees,"scroll feedback stays visible during a pause beyond the original timeout without emitting input");
        locked.Sample(3,1110000,{point(PresentationTouchPhase::Move,100,-2)});collect();
        locked.Sample(4,1210000,{point(PresentationTouchPhase::Move,80,80)});collect();
        const auto movingArrow=locked.GestureFeedback(1210000);
        check(movingArrow&&movingArrow->stage==TouchMouseFeedbackStage::Scrolling&&movingArrow->x==280*dpi&&movingArrow->y==230*dpi&&movingArrow->scrollAngleDegrees==arrow->scrollAngleDegrees,"continued scrolling moves the arrow with the finger while preserving its axis");
        locked.Sample(5,1310000,{point(PresentationTouchPhase::Up,80.5,85)});collect();
        check(!locked.GestureFeedback(1310000),"continued scroll feedback ends upon release");
        check(total==241,"axis lock preserves main-axis reversals and fractional release distance");
        // A new gesture chooses its own axis rather than inheriting the old lock.
        locked.Sample(6,1320000,{point(PresentationTouchPhase::Down,0,0)});
        locked.Sample(7,1330000,{point(PresentationTouchPhase::Move,0,40)});
        const auto next=locked.TakeSamples();check(next.size()==1&&(horizontal?next[0].mouse.wheel_y:next[0].mouse.wheel_x)==120,"new gesture can scroll the opposite axis");
        locked.Sample(8,1340000,{point(PresentationTouchPhase::Cancel,0,40)});locked.TakeSamples();
        check(!locked.GestureFeedback(1340000),"cancelling a scroll immediately clears its arrow");
        locked.Mouse(1350000,MouseKind::Wheel,640*dpi,360*dpi,0,0,12,120);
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

    PresentationTouchbackInput feedbackInput;
    feedbackInput.Update(frame,1280,720);
    check(feedbackInput.SetTargetEnabled(target,true,0,0,limits,TouchbackInputMode::TouchToMouse),"enable feedback for a gesture target");
    feedbackInput.Sample(1,1000,{{39,PresentationTouchPhase::Down,640,360}});
    feedbackInput.Sample(2,101000,{{39,PresentationTouchPhase::Up,640,360}});
    check(feedbackInput.GestureFeedback(101000).has_value(),"tap feedback remains after releasing ownership");
    feedbackInput.Update(frame,1279,720);
    check(!feedbackInput.GestureFeedback(101000),"a geometry change clears feedback from a released contact");
    std::cout<<"Touch-to-mouse tap, two-finger tap, scroll, long press, native coexistence and cleanup passed\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
