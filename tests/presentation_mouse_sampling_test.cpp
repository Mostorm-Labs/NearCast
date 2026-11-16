#include "ui/PresentationControls.h"
#include <stdexcept>
#include <iostream>
using namespace nearcast::ui;
using namespace nearcast::presentation;
using namespace axent::input;
void check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
int main(){try{
    PresentationControlTarget target{{"mouse",1},0,1,1};
    ControlsFrame frame;frame.regions={{target,{0,0,0,1280,720},false,false}};frame.regions[0].protocol="webcast";
    frame.regions[0].desktopSource=true;frame.regions[0].touchbackSupported=true;frame.regions[0].inputMode=TouchbackInputMode::Native;
    PresentationTouchbackInput input;input.Update(frame,1280,720);
    Limits limits;limits.allow_continuous_wheel=false;limits.modifier_mask=0;
    check(input.SetTargetEnabled(target,true,10,100,limits),"arm mouse and touch target");
    input.Mouse(110,MouseKind::Buttons,640,20,1);check(input.TakeSamples().empty(),"caption is local");
    input.Mouse(120,MouseKind::Move,640,360,1);check(input.TakeSamples().size()==1,"hover can start but preheld button cannot become Down");
    input.Mouse(130,MouseKind::Buttons,640,360,0);check(input.TakeSamples().empty(),"local button Up does not create remote edge");
    input.Mouse(140,MouseKind::Buttons,640,360,1);
    for(unsigned i=0;i<10000;++i)input.Mouse(150+i,MouseKind::Move,641+(i%400),360,1);
    auto samples=input.TakeSamples();
    check(samples.size()==2&&samples[0].mouse.kind==MouseKind::Buttons&&samples[0].mouse.buttons==1&&samples[1].mouse.kind==MouseKind::Move,"10000 adjacent moves coalesce behind button Down");
    check(samples[0].mouse.x==32768&&samples[0].mouse.y==32768,"Mouse uses normalized content coordinates");
    input.Mouse(10200,MouseKind::Buttons,1800,360,0);samples=input.TakeSamples();
    check(samples.size()==1&&samples[0].mouse.x==65535&&samples[0].mouse.buttons==0,"drag Up outside content is clamped and preserved");
    input.Mouse(10210,MouseKind::Wheel,640,360,0,0,120,-240);
    input.Mouse(10220,MouseKind::Buttons,640,360,2);samples=input.TakeSamples();
    check(samples.size()==2&&samples[0].mouse.wheel_x==120&&samples[0].mouse.wheel_y==-240&&samples[1].mouse.wheel_x==0,"wheel directions and following click have independent payloads");
    input.SetInputActive(false);samples=input.TakeSamples();check(samples.size()==1&&samples[0].mouse.kind==MouseKind::Cancel&&input.TargetArmed(target),"pause cancels mouse and retains intent");
    input.SetInputActive(true,10300);input.ArmMouse(2);
    input.Mouse(10310,MouseKind::Move,650,360,2);check(input.TakeSamples().empty(),"held before foreground cannot replay Down");
    input.Mouse(10320,MouseKind::Buttons,650,360,0);input.Mouse(10330,MouseKind::Buttons,650,360,2);samples=input.TakeSamples();
    check(samples.size()==1&&samples[0].mouse.buttons==2,"fresh foreground click resumes without reopening");
    frame.regions[0].sourceAspectRatio=1;input.Update(frame,1280,720);samples=input.TakeSamples();
    check(samples.size()==1&&samples[0].mouse.kind==MouseKind::Cancel,"source geometry cancels old mouse owner");
    input.ArmMouse(0);input.Mouse(10340,MouseKind::Buttons,100,360,1);check(input.TakeSamples().empty(),"letterbox is excluded");
    input.Mouse(10350,MouseKind::Buttons,640,360,0);input.TakeSamples();
    input.Mouse(10360,MouseKind::Buttons,640,360,1);input.Mouse(10370,MouseKind::Move,700,360,1);
    input.Sample(1,10365,{{7,PresentationTouchPhase::Down,640,360}});
    input.Mouse(10380,MouseKind::Move,750,360,1);samples=input.TakeSamples();
    check(samples.size()==4&&samples[2].inputType==Type::Touch&&samples[2].timeUs>=samples[1].timeUs&&samples[3].inputType==Type::Mouse,"coalescing never crosses Touch and native history does not regress shared cursor");
    input.CancelAll();input.TakeSamples();input.ArmMouse(0);
    for(unsigned i=0;i<70&&input.Armed();++i)input.Mouse(10400+i,MouseKind::Wheel,640,360,0,0,0,120);
    samples=input.TakeSamples();check(!input.Armed()&&samples.size()<=65&&samples.back().mouse.kind==MouseKind::Cancel,"edge overload is bounded and releases instead of dropping state");
    input.SetTargetEnabled(target,true,10,11000,limits);input.ArmMouse(0);
    for(unsigned button: {1U,2U,4U,8U,16U}){input.Mouse(11010+button*2,MouseKind::Buttons,640,360,button);input.Mouse(11011+button*2,MouseKind::Buttons,640,360,0);samples=input.TakeSamples();check(samples.size()==2&&samples[0].mouse.buttons==button&&samples[1].mouse.buttons==0,"all five mouse buttons preserve edges");}
    input.SetTargetEnabled(target,false);input.TakeSamples();limits.allow_mouse=false;input.SetTargetEnabled(target,true,10,12000,limits);input.Mouse(12010,MouseKind::Buttons,640,360,1);check(input.TakeSamples().empty(),"Touch-only stream never emits Mouse");

    input.SetTargetEnabled(target,false);input.TakeSamples();limits.allow_mouse=true;limits.allow_chords=false;limits.buttons_mask=3;
    input.SetTargetEnabled(target,true,10,13000,limits);input.ArmMouse(0);
    input.Mouse(13010,MouseKind::Buttons,640,360,1);input.Mouse(13020,MouseKind::Buttons,640,360,3);input.Mouse(13030,MouseKind::Buttons,640,360,1);input.Mouse(13040,MouseKind::Buttons,640,360,0);
    samples=input.TakeSamples();check(samples.size()==2&&samples[0].mouse.buttons==1&&samples[1].mouse.buttons==0,"unnegotiated chord is suppressed without losing first button release");
    input.Mouse(13050,MouseKind::Buttons,640,360,4);check(input.TakeSamples().empty(),"unsupported button never crosses negotiated mask");
    std::cout<<"Mouse mapping, coalescing, mixed samples, pause, button ownership and overload passed\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
