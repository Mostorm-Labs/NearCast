#include "ui/PresentationControls.h"
#include <iostream>
#include <stdexcept>
using namespace nearcast::ui;
using namespace nearcast::presentation;
void check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
int main(){try{
    check(PresentationTouchSampleTimeUs(4'680'719'708'348,4'680'719'711'190,10'000'000)==std::optional<std::uint64_t>(468'071'970'834),"high-resolution native timestamp must not be rejected by a slower coarse tick clock");
    check(PresentationTouchSampleTimeUs(4'684'350'543'418,4'684'350'543'096,10'000'000)==std::optional<std::uint64_t>(468'435'054'341),"Windows 0.1ms input timestamp quantization must not cancel a valid terminal sample");
    check(PresentationTouchSampleTimeUs(101'289,100'000,10'000'000)==std::optional<std::uint64_t>(10'128),"observed 128.9us Windows timestamp conversion offset remains a valid terminal event");
    check(!PresentationTouchSampleTimeUs(120'000,100'000,10'000'000),"future timestamps beyond the 1ms native conversion tolerance remain invalid");
    check(!PresentationTouchSampleTimeUs(0,100,10)&&!PresentationTouchSampleTimeUs(100,99,10)&&!PresentationTouchSampleTimeUs(1,1000,10)&&!PresentationTouchSampleTimeUs(1,1,0),"missing, future, stale and invalid native clocks are fenced");
    check(!PresentationTouchSampleTimeUs(UINT64_MAX,UINT64_MAX,1),"clock conversion cannot wrap the microsecond cursor");
    const PresentationControlTarget target{{"sample",1},0,1,1};
    ControlsFrame frame;frame.regions={{target,{0,0,0,1280,720},false,false}};frame.regions[0].protocol="webcast";
    PresentationTouchbackInput input;input.Update(frame,1280,720);check(input.SetTargetEnabled(target,true),"target opt-in");
    input.Sample(1,100,{{70000,PresentationTouchPhase::Down,320,360},{90000,PresentationTouchPhase::Down,960,360}});
    auto samples=input.TakeSamples();
    check(samples.size()==1&&samples[0].timeUs==100&&samples[0].contacts.size()==2,"two pointers in the same OS frame must form one complete two-contact sample");
    const auto left=samples[0].contacts[0].contactId,right=samples[0].contacts[1].contactId;
    check(left!=right&&samples[0].contacts[0].x==0.25&&samples[0].contacts[1].x==0.75,"large native pointer IDs map to distinct logical contacts and content coordinates");
    input.Sample(1,100,{{70000,PresentationTouchPhase::Down,320,360}});
    check(input.TakeSamples().empty(),"duplicate WM_POINTER callbacks for one OS sample must not duplicate Down");
    input.Sample(1,101,{{70000,PresentationTouchPhase::Move,320,360},{90000,PresentationTouchPhase::Move,960,360}});
    check(input.TakeSamples().empty(),"one frame ID remains one sample even when another pointer callback reports a different timestamp");
    input.Sample(2,110,{{70000,PresentationTouchPhase::Up,330,360}});samples=input.TakeSamples();
    check(samples.size()==1&&samples[0].contacts.size()==2&&samples[0].contacts[0].contactId==left&&samples[0].contacts[0].phase==PresentationTouchPhase::Up&&samples[0].contacts[1].contactId==right&&samples[0].contacts[1].phase==PresentationTouchPhase::Move,"terminal contact and stationary active finger share the same sample");
    input.Sample(3,120,{{90000,PresentationTouchPhase::Move,950,360}});samples=input.TakeSamples();
    check(samples.size()==1&&samples[0].contacts.size()==1&&samples[0].contacts[0].contactId==right,"terminal finger disappears only in the next sample");
    input.Sample(2,110,{{70000,PresentationTouchPhase::Up,330,360}});
    check(input.Enabled()&&input.TakeSamples().empty(),"repeated coalesced history frames must not replay or cancel a newer sample");
    input.SetTargetEnabled(target,false);samples=input.TakeSamples();
    check(samples.size()==1&&samples[0].contacts.size()==1&&samples[0].contacts[0].phase==PresentationTouchPhase::Cancel,"disabling sends the remaining contact terminal state");
    check(input.SetTargetEnabled(target,true,1,200),"arm with negotiated contact limit and time");
    input.Sample(4,190,{{1,PresentationTouchPhase::Down,320,360}});
    check(input.TakeSamples().empty(),"coalesced Down from before stream activation is not a fresh press");
    input.Sample(5,210,{{1,PresentationTouchPhase::Move,320,360},{2,PresentationTouchPhase::Down,960,360}});
    samples=input.TakeSamples();check(samples.size()==1&&samples[0].contacts.size()==1,"orphan Move is ignored and fresh Down is admitted");
    input.Sample(6,220,{{3,PresentationTouchPhase::Down,320,360}});
    check(input.TakeSamples().empty(),"negotiated per-target contact limit cannot be exceeded");
    input.SetEnabled(false);input.TakeSamples();input.SetEnabled(true);
    input.Sample(7,230,{{4,PresentationTouchPhase::Down,320,360},{5,PresentationTouchPhase::Down,960,360}});
    samples=input.TakeSamples();check(samples.size()==1&&samples[0].contacts.size()==2,"global reset clears retired per-target contact limits");
    PresentationTouchbackInput capture;capture.Update(frame,1280,720);capture.SetTargetEnabled(target,true);
    capture.Sample(10,300,{{70000,PresentationTouchPhase::Down,320,360},{90000,PresentationTouchPhase::Down,960,360}});capture.TakeSamples();
    capture.CancelPointer(70000);samples=capture.TakeSamples();
    check(samples.size()==1&&samples[0].contacts.size()==2&&samples[0].contacts[0].phase==PresentationTouchPhase::Cancel&&samples[0].contacts[1].phase==PresentationTouchPhase::Move,"capture loss releases only its owning pointer and preserves the other active finger");
    capture.CancelPointer(70000);check(capture.TakeSamples().empty(),"late capture loss for an ended finger cannot cancel another contact");
    capture.Sample(11,310,{{90000,PresentationTouchPhase::Up,960,360}});samples=capture.TakeSamples();
    check(samples.size()==1&&samples[0].contacts.size()==1&&samples[0].contacts[0].phase==PresentationTouchPhase::Up,"unaffected finger retains its own final Up");
    std::cout<<"OS sample aggregation, pointer mapping, stationary and terminal contacts passed\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
