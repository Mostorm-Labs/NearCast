#include "ui/PresentationControls.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <set>
#include <limits>
#include <cstdlib>
#include <cstdio>

namespace nearcast::ui {
namespace {
constexpr std::uint64_t selectionHoldUs=TouchMouseSelectionHoldMs*1000ULL;
constexpr std::uint64_t tapFeedbackUs=180'000,tapFadeUs=120'000;
constexpr std::uint64_t rightClickFeedbackUs=400'000;

std::uint64_t ElapsedUs(std::uint64_t time,std::uint64_t start){
    return time>=start?time-start:0;
}
}

PresentationInputNotice TakeTouchbackCompatibilityNotice(const ControlsRegion& region, std::uint64_t& announcedActivation)
{
    const auto& platform = region.touchbackSourcePlatform;
    if (!region.touchbackEffective || !region.touchbackActivation ||
        region.touchbackActivation == announcedActivation) return {};
    if (!region.touchbackFirmwareNotice.empty()) {
        announcedActivation = region.touchbackActivation;
        return {region.touchbackFirmwareNotice};
    }
    if (platform.empty() || platform == "windows" || (platform == "macos" && region.protocol != "hid")) return {};
    announcedActivation = region.touchbackActivation;
    if (platform == "macos") {
        // Tail can report this value for Macs, iPhones, and iPads.
        return {{}, "noticeAppleTailTouchback", true};
    }
    return {{}, "noticeTouchbackLimited"};
}

std::string TouchMouseSettingsJson(const TouchMouseSettings& settings){
    // The control contract requires a right-hold duration even for two-finger tap.
    return nlohmann::json{{"rightClick","two-finger-tap"},{"rightHoldMs",1500},
        {"scrollDirection",settings.reverseScroll?"reverse":"follow-finger"},{"scrollSpeed",settings.scrollSpeed},{"feedback",settings.feedback}}.dump();
}
std::optional<TouchMouseSettings> ParseTouchMouseSettings(const std::string& text){
    const auto j=nlohmann::json::parse(text,nullptr,false);
    if(!j.is_object()||j.size()!=4+j.count("scrollSpeed")||!j.contains("rightClick")||!j["rightClick"].is_string()||!j.contains("rightHoldMs")||!j["rightHoldMs"].is_number_integer()||
        !j.contains("scrollDirection")||!j["scrollDirection"].is_string()||!j.contains("feedback")||!j["feedback"].is_boolean())return {};
    if(j["rightHoldMs"]<600||j["rightHoldMs"]>2000)return {};
    if(j["rightClick"]!="two-finger-tap"&&j["rightClick"]!="long-press"&&j["rightClick"]!="both")return {};
    TouchMouseSettings value;value.feedback=j["feedback"].get<bool>();
    if(j.contains("scrollSpeed")){
        if(!j["scrollSpeed"].is_number())return {};
        value.scrollSpeed=j["scrollSpeed"].get<double>();
        if(!std::isfinite(value.scrollSpeed)||value.scrollSpeed<0.5||value.scrollSpeed>4)return {};
    }
    if(j["scrollDirection"]=="reverse")value.reverseScroll=true;else if(j["scrollDirection"]=="follow-finger")value.reverseScroll=false;else return {};
    return value;
}
std::optional<std::uint64_t> PresentationTouchSampleTimeUs(std::uint64_t event,std::uint64_t now,std::uint64_t frequency){
    constexpr auto maximum=std::numeric_limits<std::uint64_t>::max();
    if(!event||!frequency||frequency>maximum/1'000'000)return {};
    if(event>now?event-now>frequency*PresentationTouchClockToleranceUs/1'000'000:now-event>frequency*60)return {};
    const auto seconds=event/frequency;if(seconds>maximum/1'000'000)return {};
    const auto whole=seconds*1'000'000,fraction=(event%frequency)*1'000'000/frequency;
    if(fraction>maximum-whole)return {};return whole+fraction;
}
void PresentationTouchbackInput::EmitSample(std::uint64_t timeUs,const std::vector<PresentationTouchEvent>& changes){
    if(changes.empty())return;
    std::vector<PresentationTouchSample> complete;
    auto group=[&](const PresentationTouchEvent& event)->PresentationTouchSample&{
        const auto found=std::find_if(complete.begin(),complete.end(),[&](const auto& sample){return sample.target==event.target;});
        if(found!=complete.end())return *found;
        complete.push_back({event.target,timeUs,{}});return complete.back();
    };
    for(const auto& entry:contacts_){auto event=entry.second.event;event.phase=PresentationTouchPhase::Move;group(event).contacts.push_back(event);}
    for(const auto& event:changes){auto& contacts=group(event).contacts;
        const auto found=std::find_if(contacts.begin(),contacts.end(),[&](const auto& value){return value.contactId==event.contactId;});
        if(found==contacts.end())contacts.push_back(event);else *found=event;
    }
    for(auto& sample:complete){
        std::sort(sample.contacts.begin(),sample.contacts.end(),[](const auto& a,const auto& b){return a.contactId<b.contactId;});
        samples_.push_back(std::move(sample));
    }
}
void PresentationTouchbackInput::Sample(std::uint64_t frameId,std::uint64_t timeUs,const std::vector<PresentationTouchPoint>& points){
    if(!events_.empty()){auto pending=DrainChanges();EmitSample(lastSampleTime_,pending);}
    // frameId identifies the whole OS sample. Per-pointer history callbacks
    // may report a different timestamp for that same frame.
    if(!Enabled()||std::find(recentSamples_.begin(),recentSamples_.end(),frameId)!=recentSamples_.end()||timeUs<lastTouchTime_){if(std::getenv("NEARCAST_TRACE_NATIVE_INPUT"))std::fprintf(stderr,"[input-trace] reject-sample frame=%llu time=%llu last=%llu enabled=%d\n",frameId,timeUs,lastTouchTime_,Enabled());return;}
    std::set<std::uint32_t> unique;
    if(points.size()>256||std::any_of(points.begin(),points.end(),[&](const auto& p){return !std::isfinite(p.x)||!std::isfinite(p.y)||!unique.insert(p.pointerId).second;})){
        SetEnabled(false);return;
    }
    if(samples_.size()>=64){SetEnabled(false);return;}
    // Native Touch history can precede a Mouse message already dispatched on
    // this UI lane. Fence Touch history on its own clock, then keep the shared
    // wire cursor nondecreasing without reordering button/contact lifecycles.
    lastTouchTime_=touchCaptureTime_=timeUs;lastSampleTime_=std::max(timeUs,lastSampleTime_);
    recentSamples_.push_back(frameId);if(recentSamples_.size()>256)recentSamples_.pop_front();
    std::vector<PresentationTouchPoint> nativePoints;ConvertSample(timeUs,points,nativePoints);
    for(auto it=nativeContacts_.begin();it!=nativeContacts_.end();)if(!contacts_.count(it->second))it=nativeContacts_.erase(it);else ++it;
    for(const auto& point:nativePoints){
        auto found=nativeContacts_.find(point.pointerId);
        if(point.phase==PresentationTouchPhase::Down&&found==nativeContacts_.end()){
            std::uint32_t logical=point.pointerId<=0xffff?point.pointerId:0;
            while(logical<=0xffff&&contacts_.count(logical))++logical;
            if(logical>0xffff)continue;
            Pointer(point.phase,logical,point.x,point.y);
            if(contacts_.count(logical))nativeContacts_[point.pointerId]=static_cast<std::uint16_t>(logical);
        }else if(found!=nativeContacts_.end())Pointer(point.phase,found->second,point.x,point.y);
    }
    const auto changes=DrainChanges();EmitSample(lastSampleTime_,changes);
}
std::vector<PresentationTouchSample> PresentationTouchbackInput::TakeSamples(){
    const auto changes=DrainChanges();EmitSample(lastSampleTime_,changes);
    std::vector<PresentationTouchSample> result;result.swap(samples_);return result;
}
ControlRect PresentationTouchbackInput::Area(const ControlsRegion& region) const {
    if(!(frame_.canvasWidth>0&&frame_.canvasHeight>0&&width_>0&&height_>0))return {};
    const auto scale=std::min(width_/frame_.canvasWidth,height_/frame_.canvasHeight);
    const auto& g=region.geometry;
    ControlRect area{(width_-frame_.canvasWidth*scale)/2+g.x*scale,
        (height_-frame_.canvasHeight*scale)/2+g.y*scale,g.width*scale,g.height*scale};
    const auto ratio=region.sourceAspectRatio;
    if(std::isfinite(ratio)&&ratio>0.0&&area.width>0.0&&area.height>0.0){
        const auto sourceRatio=area.width/area.height;
        if(sourceRatio>ratio){
            const auto visibleWidth=area.height*ratio;area.x+=(area.width-visibleWidth)/2;area.width=visibleWidth;
        }else if(sourceRatio<ratio){
            const auto visibleHeight=area.width/ratio;area.y+=(area.height-visibleHeight)/2;area.height=visibleHeight;
        }
    }
    return area;
}
void PresentationTouchbackInput::Update(const ControlsFrame& frame,double width,double height,double headerHeight,double dpiScale){
    const auto* feedbackTarget=gesture_?&gesture_->target:gestureNotice_?&gestureNotice_->target:nullptr;
    if(feedbackTarget){
        const auto old=std::find_if(frame_.regions.begin(),frame_.regions.end(),[&](const auto& r){return r.target==*feedbackTarget;});
        const auto current=std::find_if(frame.regions.begin(),frame.regions.end(),[&](const auto& r){return r.target==*feedbackTarget&&SupportsTouchback(r)&&r.geometry.visible;});
        if(width!=width_||height!=height_||headerHeight!=headerHeight_||dpiScale!=dpiScale_||frame.canvasWidth!=frame_.canvasWidth||frame.canvasHeight!=frame_.canvasHeight||old==frame_.regions.end()||current==frame.regions.end()||!(old->geometry==current->geometry)||old->sourceAspectRatio!=current->sourceAspectRatio)CancelGesture();
    }
    if(mouse_){
        const auto old=std::find_if(frame_.regions.begin(),frame_.regions.end(),[&](const auto& r){return r.target==mouse_->target;});
        const auto current=std::find_if(frame.regions.begin(),frame.regions.end(),[&](const auto& r){return r.target==mouse_->target&&SupportsTouchback(r)&&r.geometry.visible;});
        if(width!=width_||height!=height_||headerHeight!=headerHeight_||frame.canvasWidth!=frame_.canvasWidth||frame.canvasHeight!=frame_.canvasHeight||old==frame_.regions.end()||current==frame.regions.end()||!(old->geometry==current->geometry)||old->sourceAspectRatio!=current->sourceAspectRatio)CancelMouse();
    }
    // Cancel against the old binding/coordinates before replacing the frame.
    for(auto it=contacts_.begin();it!=contacts_.end();){
        const auto current=std::find_if(frame.regions.begin(),frame.regions.end(),[&](const auto& r){return r.target==it->second.event.target&&SupportsTouchback(r)&&r.geometry.visible;});
        const auto old=std::find_if(frame_.regions.begin(),frame_.regions.end(),[&](const auto& r){return r.target==it->second.event.target;});
        if(width!=width_||height!=height_||headerHeight!=headerHeight_||frame.canvasWidth!=frame_.canvasWidth||frame.canvasHeight!=frame_.canvasHeight||
            current==frame.regions.end()||old==frame_.regions.end()||!(current->geometry==old->geometry)){
            auto event=it->second.event;event.phase=PresentationTouchPhase::Cancel;events_.push_back(event);it=contacts_.erase(it);
        }else ++it;
    }
    enabledTargets_.erase(std::remove_if(enabledTargets_.begin(),enabledTargets_.end(),[&](const auto& t){
        return std::none_of(frame.regions.begin(),frame.regions.end(),[&](const auto& r){return r.target==t&&SupportsTouchback(r)&&r.geometry.visible;});
    }),enabledTargets_.end());
    targetLimits_.erase(std::remove_if(targetLimits_.begin(),targetLimits_.end(),[&](const auto& limit){return std::find(enabledTargets_.begin(),enabledTargets_.end(),limit.target)==enabledTargets_.end();}),targetLimits_.end());
    if(targetScoped_&&enabledTargets_.empty())enabled_=false;
    frame_=frame;width_=width;height_=height;headerHeight_=headerHeight;dpiScale_=std::isfinite(dpiScale)&&dpiScale>0?dpiScale:1;
    eligible_=std::isfinite(frame.canvasWidth)&&std::isfinite(frame.canvasHeight)&&frame.canvasWidth>0&&frame.canvasHeight>0&&
        std::any_of(frame.regions.begin(),frame.regions.end(),[](const auto& r){const auto& g=r.geometry;
            return SupportsTouchback(r)&&g.visible&&std::isfinite(g.x)&&std::isfinite(g.y)&&std::isfinite(g.width)&&std::isfinite(g.height)&&g.width>0&&g.height>0;});
    available_=frame_.touchbackMasterEnabled&&eligible_&&std::isfinite(width)&&std::isfinite(height)&&width>0&&height>headerHeight;
    if(!eligible_||!frame_.touchbackMasterEnabled)SetEnabled(false);else if(!available_)CancelAll();
}
bool PresentationTouchbackInput::SetEnabled(bool enabled){
    enabled_=enabled&&eligible_&&frame_.touchbackMasterEnabled;targetScoped_=false;enabledTargets_.clear();targetLimits_.clear();if(!enabled_)CancelAll();return enabled_;
}
void PresentationTouchbackInput::SetInputActive(bool active,std::uint64_t resumedAtUs){
    if(inputActive_&&!active)CancelAll();
    if(!inputActive_&&active)for(auto& limit:targetLimits_)limit.armedAt=std::max(limit.armedAt,resumedAtUs);
    inputActive_=active;
}
bool PresentationTouchbackInput::TargetEnabled(const nearcast::presentation::PresentationControlTarget& target) const {
    return Enabled()&&TargetArmed(target);
}
bool PresentationTouchbackInput::TargetArmed(const nearcast::presentation::PresentationControlTarget& target) const {
    return enabled_&&(!targetScoped_||std::find(enabledTargets_.begin(),enabledTargets_.end(),target)!=enabledTargets_.end());
}
bool PresentationTouchbackInput::SetTargetEnabled(const nearcast::presentation::PresentationControlTarget& target,bool enabled,std::size_t maxContacts,std::uint64_t armedAtUs,axent::input::Limits limits,TouchbackInputMode mode,TouchMouseSettings settings) {
    if(enabled&&(!frame_.touchbackMasterEnabled||!eligible_||std::none_of(frame_.regions.begin(),frame_.regions.end(),[&](const auto& r){return r.target==target&&SupportsTouchback(r)&&r.geometry.visible;})))return false;
    if((gesture_&&gesture_->target==target)||(gestureNotice_&&gestureNotice_->target==target))CancelGesture();
    targetScoped_=true;
    enabledTargets_.erase(std::remove(enabledTargets_.begin(),enabledTargets_.end(),target),enabledTargets_.end());
    targetLimits_.erase(std::remove_if(targetLimits_.begin(),targetLimits_.end(),[&](const auto& limit){return limit.target==target;}),targetLimits_.end());
    if(enabled){enabled_=true;enabledTargets_.push_back(target);limits.max_contacts=std::min<std::size_t>(32,maxContacts);targetLimits_.push_back({target,limits.max_contacts,armedAtUs,limits,mode,settings});return true;}
    if(mouse_&&mouse_->target==target)CancelMouse();
    for(auto it=contacts_.begin();it!=contacts_.end();) {
        if(it->second.event.target==target){auto event=it->second.event;event.phase=PresentationTouchPhase::Cancel;events_.push_back(event);it=contacts_.erase(it);} else ++it;
    }
    enabled_=!enabledTargets_.empty();return true;
}
void PresentationTouchbackInput::CancelAll(){
    CancelGesture();CancelMouse();
    for(const auto& entry:contacts_){auto event=entry.second.event;event.phase=PresentationTouchPhase::Cancel;events_.push_back(event);}
    contacts_.clear();
    nativeContacts_.clear();
}
void PresentationTouchbackInput::CancelPointer(std::uint32_t pointerId){
    if(gesture_&&gesture_->fingers.count(pointerId))CancelGesture();
    ignoredTouches_.erase(pointerId);
    const auto mapped=nativeContacts_.find(pointerId);if(mapped==nativeContacts_.end())return;
    const auto contact=contacts_.find(mapped->second);
    if(contact!=contacts_.end()){auto terminal=contact->second.event;terminal.phase=PresentationTouchPhase::Cancel;events_.push_back(terminal);contacts_.erase(contact);}
    nativeContacts_.erase(mapped);
}
void PresentationTouchbackInput::Pointer(PresentationTouchPhase phase,std::uint32_t contactId,double x,double y){
    if(!Enabled()||contactId>0xffff||!std::isfinite(x)||!std::isfinite(y))return;
    auto found=contacts_.find(contactId);
    if(events_.size()>=96){SetEnabled(false);return;}
    if(phase==PresentationTouchPhase::Down){
        if(found!=contacts_.end()||contacts_.size()>=32||y<headerHeight_)return;
        for(const auto& region:frame_.regions){
            if(!SupportsTouchback(region)||!region.geometry.visible||!TargetEnabled(region.target))continue;
            const auto area=Area(region);
            if(!(area.width>0&&area.height>0&&x>=area.x&&x<area.x+area.width&&y>=area.y&&y<area.y+area.height))continue;
            const auto limit=std::find_if(targetLimits_.begin(),targetLimits_.end(),[&](const auto& value){return value.target==region.target;});
            if(std::getenv("NEARCAST_TRACE_NATIVE_INPUT"))std::fprintf(stderr,"[input-trace] down-check capture=%llu armed=%llu touch=%d max=%zu active=%zu\n",touchCaptureTime_,limit==targetLimits_.end()?0:limit->armedAt,limit==targetLimits_.end()?true:limit->input.allow_touch,limit==targetLimits_.end()?32:limit->contacts,contacts_.size());
            if(limit!=targetLimits_.end()&&(!limit->input.allow_touch||touchCaptureTime_<limit->armedAt||std::count_if(contacts_.begin(),contacts_.end(),[&](const auto& entry){return entry.second.event.target==region.target;})>=static_cast<std::ptrdiff_t>(limit->contacts)))continue;
            found=contacts_.emplace(contactId,Contact{{region.target,phase,static_cast<std::uint16_t>(contactId)},area}).first;break;
        }
    }
    if(found==contacts_.end())return; // Never turn an orphan Move/Up into a Down.
    auto& contact=found->second;
    contact.event.phase=phase;contact.event.x=std::clamp((x-contact.area.x)/contact.area.width,0.0,1.0);
    contact.event.y=std::clamp((y-contact.area.y)/contact.area.height,0.0,1.0);
    // Reserve 32 terminal records. An overloaded owner exits rather than
    // dropping Down/Up and leaving an injected contact stuck on the sender.
    events_.push_back(contact.event);
    if(phase==PresentationTouchPhase::Up||phase==PresentationTouchPhase::Cancel)contacts_.erase(found);
}
std::vector<PresentationTouchEvent> PresentationTouchbackInput::DrainChanges(){
    std::vector<PresentationTouchEvent> result;result.swap(events_);return result;
}
void PresentationTouchbackInput::ArmMouse(std::uint32_t buttons){ignoredMouseButtons_=buttons&31;}
void PresentationTouchbackInput::EmitMouse(std::uint64_t time,axent::input::Mouse event){
    if(!mouse_)return;
    // Coalesce only adjacent moves before sequence allocation. Never cross an
    // edge, wheel, modifier, Touch sample or target boundary.
    if(event.kind==axent::input::MouseKind::Move&&!samples_.empty()){
        auto& last=samples_.back();
        if(last.inputType==axent::input::Type::Mouse&&last.target==mouse_->target&&last.mouse.kind==event.kind&&last.mouse.buttons==event.buttons&&last.mouse.modifiers==event.modifiers){last.timeUs=time;last.mouse=event;return;}
    }
    PresentationTouchSample sample;sample.target=mouse_->target;sample.timeUs=time;sample.inputType=axent::input::Type::Mouse;sample.mouse=event;samples_.push_back(std::move(sample));
}
void PresentationTouchbackInput::CancelMouse(){
    if(!mouse_)return;
    axent::input::Mouse cancel;cancel.kind=axent::input::MouseKind::Cancel;
    EmitMouse(lastSampleTime_,cancel);ignoredMouseButtons_|=mouse_->state.buttons;mouse_.reset();
}
void PresentationTouchbackInput::Mouse(std::uint64_t time,axent::input::MouseKind kind,double x,double y,std::uint32_t buttons,std::uint16_t modifiers,std::int32_t wheelX,std::int32_t wheelY){
    using namespace axent::input;
    ignoredMouseButtons_&=buttons;
    if(gesture_){ignoredMouseButtons_|=buttons;return;}
    if(!Enabled()||!std::isfinite(x)||!std::isfinite(y))return;
    const auto changes=DrainChanges();EmitSample(lastSampleTime_,changes);
    lastSampleTime_=std::max(time,lastSampleTime_);
    if(kind==MouseKind::Cancel){CancelMouse();return;}
    const bool inside=mouse_&&x>=mouse_->area.x&&x<mouse_->area.x+mouse_->area.width&&y>=std::max(mouse_->area.y,headerHeight_)&&y<mouse_->area.y+mouse_->area.height;
    if(mouse_&&!inside&&!mouse_->state.buttons)CancelMouse();
    if(!mouse_){
        if(kind==MouseKind::Modifiers||ignoredMouseButtons_||y<headerHeight_)return;
        for(const auto& region:frame_.regions){
            if(!SupportsTouchback(region)||!region.geometry.visible||!TargetEnabled(region.target))continue;
            const auto limit=std::find_if(targetLimits_.begin(),targetLimits_.end(),[&](const auto& l){return l.target==region.target;});
            if(limit==targetLimits_.end()||!limit->input.allow_mouse||time<limit->armedAt)continue;
            const auto area=Area(region);
            if(area.width>0&&area.height>0&&x>=area.x&&x<area.x+area.width&&y>=area.y&&y<area.y+area.height){mouse_=MouseOwner{region.target,area,limit->input,{}};break;}
        }
    }
    if(!mouse_)return;
    auto event=mouse_->state;const auto& limits=mouse_->limits;
    event.wheel_x=event.wheel_y=0;event.wheel_unit=WheelUnit::Detent120;event.wheel_phase=WheelPhase::None;
    event.kind=kind;event.modifiers=modifiers&limits.modifier_mask;
    event.x=static_cast<std::uint16_t>(std::lround(std::clamp((x-mouse_->area.x)/mouse_->area.width,0.0,1.0)*65535));
    event.y=static_cast<std::uint16_t>(std::lround(std::clamp((y-mouse_->area.y)/mouse_->area.height,0.0,1.0)*65535));
    const auto logical=(buttons&~ignoredMouseButtons_)&limits.buttons_mask;
    if(kind==MouseKind::Buttons){
        if(logical==event.buttons)return;
        if(!limits.allow_chords&&logical&&(logical&(logical-1))){ignoredMouseButtons_|=buttons&~event.buttons;return;}
        event.buttons=logical;
    }else if(logical!=event.buttons){
        // A held button that began on local chrome cannot become remote Down.
        if((logical&event.buttons)!=event.buttons){CancelMouse();ignoredMouseButtons_|=buttons;return;}
        ignoredMouseButtons_|=logical&~event.buttons;
    }
    if(kind==MouseKind::Wheel){if(!limits.allow_detent_wheel||(!wheelX&&!wheelY))return;event.wheel_unit=WheelUnit::Detent120;event.wheel_phase=WheelPhase::None;event.wheel_x=wheelX;event.wheel_y=wheelY;}
    if(kind==MouseKind::Modifiers&&event.modifiers==mouse_->state.modifiers)return;
    if(kind==MouseKind::Move&&event.x==mouse_->state.x&&event.y==mouse_->state.y&&event.modifiers==mouse_->state.modifiers)return;
    const bool coalesces=kind==MouseKind::Move&&!samples_.empty()&&samples_.back().inputType==Type::Mouse&&samples_.back().target==mouse_->target&&samples_.back().mouse.kind==kind&&samples_.back().mouse.buttons==event.buttons&&samples_.back().mouse.modifiers==event.modifiers;
    if(samples_.size()>=64&&!coalesces){SetEnabled(false);return;} // close/release, never silently drop a button edge.
    EmitMouse(lastSampleTime_,event);mouse_->state=event;
}
void PresentationTouchbackInput::GestureMouse(std::uint64_t time,axent::input::MouseKind kind,double x,double y,std::uint32_t buttons,std::int32_t wheelX,std::int32_t wheelY){
    if(!gesture_)return;
    using namespace axent::input;
    axent::input::Mouse event;event.kind=kind;event.buttons=buttons;
    event.x=static_cast<std::uint16_t>(std::lround(std::clamp((x-gesture_->area.x)/gesture_->area.width,0.0,1.0)*65535));
    event.y=static_cast<std::uint16_t>(std::lround(std::clamp((y-gesture_->area.y)/gesture_->area.height,0.0,1.0)*65535));
    event.wheel_x=wheelX;event.wheel_y=wheelY;
    if(kind==MouseKind::Wheel){
        ++scrollGenerated_.samples;
        (wheelX>=0?scrollGenerated_.positiveX:scrollGenerated_.negativeX)+=std::abs(double(wheelX));
        (wheelY>=0?scrollGenerated_.positiveY:scrollGenerated_.negativeY)+=std::abs(double(wheelY));
    }
    lastSampleTime_=std::max(lastSampleTime_,time);
    if(kind==MouseKind::Move&&!samples_.empty()){
        auto& last=samples_.back();
        if(last.inputType==Type::Mouse&&last.target==gesture_->target&&last.mouse.kind==kind&&last.mouse.buttons==buttons){last.mouse=event;last.timeUs=lastSampleTime_;return;}
    }
    if(kind==MouseKind::Wheel&&!samples_.empty()){
        auto& last=samples_.back();const auto& previous=last.mouse;
        const auto sameDirection=[](std::int32_t a,std::int32_t b){return !a||!b||(a>0)==(b>0);};
        const auto dx=std::int64_t(previous.wheel_x)+wheelX,dy=std::int64_t(previous.wheel_y)+wheelY;
        // Native pointer history can contain many tiny deltas in one callback.
        // Add adjacent wheels before sequence allocation; keep reversal/edge
        // barriers and the oldest timestamp, rather than discarding movement.
        if(last.inputType==Type::Mouse&&last.target==gesture_->target&&previous.kind==kind&&previous.buttons==buttons&&
            previous.modifiers==event.modifiers&&previous.wheel_unit==event.wheel_unit&&previous.wheel_phase==event.wheel_phase&&
            previous.x==event.x&&previous.y==event.y&&sameDirection(previous.wheel_x,wheelX)&&sameDirection(previous.wheel_y,wheelY)&&
            dx>=INT32_MIN&&dx<=INT32_MAX&&dy>=INT32_MIN&&dy<=INT32_MAX){
            last.mouse.wheel_x=static_cast<std::int32_t>(dx);last.mouse.wheel_y=static_cast<std::int32_t>(dy);return;
        }
    }
    if(kind!=MouseKind::Cancel&&samples_.size()>=63){SetEnabled(false);return;}
    PresentationTouchSample sample;sample.target=gesture_->target;sample.inputType=Type::Mouse;sample.timeUs=lastSampleTime_;sample.mouse=event;samples_.push_back(std::move(sample));
}
void PresentationTouchbackInput::CancelGesture(){
    gestureNotice_.reset();
    if(!gesture_)return;
    for(const auto& [id,finger]:gesture_->fingers)if(finger.active)ignoredTouches_.insert(id);
    if(gesture_->kind==GestureKind::Drag)GestureMouse(lastSampleTime_,axent::input::MouseKind::Cancel,0,0);
    gesture_.reset();
}
bool PresentationTouchbackInput::SetGestureSettings(const nearcast::presentation::PresentationControlTarget& target,const TouchMouseSettings& settings){
    if(!ParseTouchMouseSettings(TouchMouseSettingsJson(settings)))return false;
    if((gesture_&&gesture_->target==target)||(gestureNotice_&&gestureNotice_->target==target))CancelGesture();
    for(auto& limit:targetLimits_)if(limit.target==target)limit.settings=settings;
    return true;
}
void PresentationTouchbackInput::ShowGestureNotice(TouchMouseFeedback feedback,std::uint64_t time,std::uint64_t duration){
    if(gesture_&&gesture_->settings.feedback)
        gestureNotice_=GestureNotice{gesture_->target,feedback,time,duration};
}

std::optional<TouchMouseFeedback> PresentationTouchbackInput::GestureFeedback(std::uint64_t time) const {
    if(!Enabled())return {};
    if(gestureNotice_){
        const auto elapsed=ElapsedUs(time,gestureNotice_->started);
        if(elapsed>=gestureNotice_->duration)return {};
        auto feedback=gestureNotice_->feedback;
        if(feedback.stage==TouchMouseFeedbackStage::Tap)
            feedback.opacity=std::min(1.0,double(gestureNotice_->duration-elapsed)/tapFadeUs);
        return feedback;
    }
    if(!gesture_||!gesture_->settings.feedback)return {};
    const auto& g=*gesture_;double x=0,y=0;unsigned active=0;
    for(const auto& [id,finger]:g.fingers)if(finger.active){x+=finger.x;y+=finger.y;++active;}
    if(!active)return {};
    TouchMouseFeedback feedback;feedback.x=x/active;feedback.y=y/active;
    const auto elapsed=ElapsedUs(time,g.started);
    switch(g.kind){
    case GestureKind::Candidate:
        feedback.progress=std::min(1.0,double(elapsed)/selectionHoldUs);
        break;
    case GestureKind::Scroll:
        feedback.stage=TouchMouseFeedbackStage::Scrolling;
        feedback.scrollAngleDegrees=g.scrollAngleDegrees;
        break;
    case GestureKind::Drag:
        feedback.stage=TouchMouseFeedbackStage::Dragging;
        break;
    case GestureKind::TwoTap:
        feedback.stage=TouchMouseFeedbackStage::TwoFinger;
        break;
    default:
        return {};
    }
    return feedback;
}
void PresentationTouchbackInput::Advance(std::uint64_t time){
    if(gestureNotice_&&ElapsedUs(time,gestureNotice_->started)>=gestureNotice_->duration)
        gestureNotice_.reset();
    if(!Enabled()||!gesture_||gesture_->kind!=GestureKind::Candidate||ElapsedUs(time,gesture_->started)<selectionHoldUs)return;
    auto& g=*gesture_;
    if(g.fingers.size()!=1||!g.fingers.begin()->second.active)return;
    if(samples_.size()>=63){SetEnabled(false);return;}
    const auto& finger=g.fingers.begin()->second;
    g.kind=GestureKind::Drag;
    g.lastX=finger.x;g.lastY=finger.y;
    GestureMouse(time,axent::input::MouseKind::Buttons,g.lastX,g.lastY,1);
}
bool PresentationTouchbackInput::ConvertSample(std::uint64_t time,const std::vector<PresentationTouchPoint>& points,std::vector<PresentationTouchPoint>& native){
    using axent::input::MouseKind;
    const auto terminal=[](PresentationTouchPhase phase){return phase==PresentationTouchPhase::Up||phase==PresentationTouchPhase::Cancel;};
    const double slop=10*dpiScale_;
    // A late cancellation must never commit a pending long press.
    if(std::none_of(points.begin(),points.end(),[](const auto& point){return point.phase==PresentationTouchPhase::Cancel;}))Advance(time);
    bool touched=false,canceled=false;
    for(const auto& point:points){
        if(ignoredTouches_.count(point.pointerId)){if(terminal(point.phase))ignoredTouches_.erase(point.pointerId);continue;}
        if(!gesture_){
            if(point.phase==PresentationTouchPhase::Down)gestureNotice_.reset();
            const auto limit=std::find_if(targetLimits_.begin(),targetLimits_.end(),[&](const auto& l){
                if(l.mode!=TouchbackInputMode::TouchToMouse||!TargetEnabled(l.target))return false;
                const auto region=std::find_if(frame_.regions.begin(),frame_.regions.end(),[&](const auto& r){return r.target==l.target;});
                if(region==frame_.regions.end())return false;const auto area=Area(*region);
                return point.y>=headerHeight_&&point.x>=area.x&&point.x<area.x+area.width&&point.y>=area.y&&point.y<area.y+area.height;
            });
            if(limit==targetLimits_.end()){native.push_back(point);continue;}
            // Conversion owns physical contacts locally, even on a Mouse-only stream.
            if(point.phase!=PresentationTouchPhase::Down)continue;
            if(time<limit->armedAt||!limit->input.allow_mouse||(limit->input.buttons_mask&3)!=3||!limit->input.allow_detent_wheel||limit->input.max_data_bytes<22||MouseHeld()){
                ignoredTouches_.insert(point.pointerId);continue;
            }
            CancelMouse();
            const auto region=std::find_if(frame_.regions.begin(),frame_.regions.end(),[&](const auto& r){return r.target==limit->target;});
            Gesture g;g.target=limit->target;g.area=Area(*region);g.limits=limit->input;g.started=time;
            g.settings=limit->settings;g.anchorX=g.lastX=point.x;g.anchorY=g.lastY=point.y;gesture_=std::move(g);
        }
        auto& g=*gesture_;auto found=g.fingers.find(point.pointerId);
        if(found==g.fingers.end()){
            if(point.phase!=PresentationTouchPhase::Down){native.push_back(point);continue;}
            if(point.y<headerHeight_||point.x<g.area.x||point.x>=g.area.x+g.area.width||point.y<g.area.y||point.y>=g.area.y+g.area.height||(!g.fingers.empty()&&(g.kind!=GestureKind::Candidate||g.fingers.size()!=1||time-g.started>150'000||!g.fingers.begin()->second.active))){
                CancelGesture();
                // Reject the whole simultaneous gesture; a fourth Down in this
                // same OS sample must not become a new single-finger click.
                for(const auto& blocked:points)if(!terminal(blocked.phase))ignoredTouches_.insert(blocked.pointerId);
                return true;
            }
            found=g.fingers.emplace(point.pointerId,GestureFinger{point.x,point.y,point.x,point.y,true}).first;
            if (g.fingers.size() == 2) {
                const auto& first = g.fingers.begin()->second;
                const auto& second = g.fingers.rbegin()->second;
                g.kind = GestureKind::TwoTap;
                g.anchorX = g.lastX = (first.startX + second.startX) / 2;
                g.anchorY = g.lastY = (first.startY + second.startY) / 2;
            }
        }
        touched=true;auto& finger=found->second;
        finger.x=point.x;finger.y=point.y;
        if(std::hypot(point.x-finger.startX,point.y-finger.startY)>slop){
            if(g.kind==GestureKind::TwoTap)g.kind=GestureKind::TwoFingerMotion;
            else if(g.kind==GestureKind::Candidate)g.kind=GestureKind::Scroll;
        }
        if(point.phase==PresentationTouchPhase::Cancel)canceled=true;
        if(terminal(point.phase))finger.active=false;
    }
    if(!gesture_||!touched)return true;
    if(canceled){CancelGesture();return true;}
    auto& g=*gesture_;const bool active=std::any_of(g.fingers.begin(),g.fingers.end(),[](const auto& e){return e.second.active;});
    const auto& finger = g.fingers.begin()->second;
    double scrollX = finger.x, scrollY = finger.y;
    bool scrollEnded = !active;
    if (g.fingers.size() == 2) {
        const auto& second = g.fingers.rbegin()->second;
        scrollX = (finger.x + second.x) / 2;
        scrollY = (finger.y + second.y) / 2;
        scrollEnded = !finger.active || !second.active;
        if (g.kind == GestureKind::TwoFingerMotion && !scrollEnded) {
            const double sharedDirection = (finger.x - finger.startX) * (second.x - second.startX)
                                         + (finger.y - finger.startY) * (second.y - second.startY);
            // Pointer updates can arrive separately. Wait for the pair to translate together.
            if (sharedDirection > 0 && std::hypot(scrollX - g.anchorX, scrollY - g.anchorY) > slop)
                g.kind = GestureKind::Scroll;
        }
    }
    if(g.kind==GestureKind::Drag){
        if(finger.x!=g.lastX||finger.y!=g.lastY){
            g.lastX=finger.x;g.lastY=finger.y;
            GestureMouse(time,MouseKind::Move,g.lastX,g.lastY,1);
            if(!gesture_)return true;
        }
        if(!active){GestureMouse(time,MouseKind::Buttons,finger.x,finger.y,0);gesture_.reset();}
    }else if(g.kind==GestureKind::Scroll){
        if(g.scrollAxis==ScrollAxis::Pending){
            // A finger rarely moves on one exact axis. Win32 emits horizontal
            // and vertical wheel messages separately; a tiny horizontal event
            // before the vertical event can latch Chromium onto the wrong axis.
            // Lock a clear 2:1 direction for this gesture, including reversals.
            // Deliberately diagonal gestures retain both axes; physical wheels
            // never pass through this product-owned gesture filter.
            const auto motionX=scrollX-g.anchorX,motionY=scrollY-g.anchorY;
            const auto x=std::abs(motionX),y=std::abs(motionY);
            g.scrollAxis=y>=2*x?ScrollAxis::Vertical:x>=2*y?ScrollAxis::Horizontal:ScrollAxis::Free;
            if(g.scrollAxis==ScrollAxis::Vertical)g.scrollAngleDegrees=90;
            else if(g.scrollAxis==ScrollAxis::Free)g.scrollAngleDegrees=std::atan2(motionY,motionX)*180/std::acos(-1.0);
        }
        // Keep the AXTP signs unchanged; the product defaults to reversed
        // gesture scrolling for the current senders. Physical wheels bypass this.
        const double direction=g.settings.reverseScroll?1:-1;
        // 40 DIP per detent at 1x. Gesture speed is a product setting;
        // physical wheel input and sender-side wheel units remain unchanged.
        const auto gain=3*g.settings.scrollSpeed/dpiScale_;
        ++scrollMotion_.samples;scrollLastSpeed_=g.settings.scrollSpeed;scrollLastDpi_=dpiScale_;
        const double deltaX = scrollX - g.lastX, deltaY = scrollY - g.lastY;
        const auto motionX=deltaX/dpiScale_,motionY=deltaY/dpiScale_;
        (motionX>=0?scrollMotion_.positiveX:scrollMotion_.negativeX)+=std::abs(motionX);
        (motionY>=0?scrollMotion_.positiveY:scrollMotion_.negativeY)+=std::abs(motionY);
        if(g.scrollAxis!=ScrollAxis::Vertical)g.remainderX+=direction*deltaX*gain;
        if(g.scrollAxis!=ScrollAxis::Horizontal)g.remainderY+=direction*deltaY*gain;
        const auto dx=static_cast<std::int32_t>(std::clamp(std::trunc(g.remainderX),double(INT32_MIN),double(INT32_MAX)));
        const auto dy=static_cast<std::int32_t>(std::clamp(std::trunc(g.remainderY),double(INT32_MIN),double(INT32_MAX)));
        g.remainderX-=dx;g.remainderY-=dy;g.lastX=scrollX;g.lastY=scrollY;
        if(dx||dy)GestureMouse(time,MouseKind::Wheel,g.anchorX,g.anchorY,0,dx,dy);
        if (scrollEnded) CancelGesture();
    }else if(!active){
        const auto kind=g.kind;const auto elapsed=time-g.started;
        if((kind==GestureKind::Candidate&&elapsed<=300'000)||(kind==GestureKind::TwoTap&&elapsed<=450'000)){
            if(samples_.size()>61){SetEnabled(false);return true;}
            double x=0,y=0;for(const auto& e:g.fingers){x+=e.second.x;y+=e.second.y;}x/=g.fingers.size();y/=g.fingers.size();
            GestureMouse(time,MouseKind::Buttons,x,y,kind==GestureKind::TwoTap?2:1);if(!gesture_)return true;
            GestureMouse(time,MouseKind::Buttons,x,y,0);
            if(kind==GestureKind::TwoTap)ShowGestureNotice({TouchMouseFeedbackStage::RightClick,x,y},time,rightClickFeedbackUs);
            else ShowGestureNotice({TouchMouseFeedbackStage::Tap,x,y},time,tapFeedbackUs);
        }
        gesture_.reset();
    }
    return true;
}
std::string PresentationTouchbackInput::ScrollDiagnosticsJson()const{
    const auto value=[](const ScrollDiagnostics& s){return nlohmann::json{{"samples",s.samples},{"positiveX",s.positiveX},{"negativeX",s.negativeX},{"positiveY",s.positiveY},{"negativeY",s.negativeY}};};
    return nlohmann::json{{"motionDip",value(scrollMotion_)},{"generatedDetent120",value(scrollGenerated_)},{"scrollSpeed",scrollLastSpeed_},{"dpiScale",scrollLastDpi_}}.dump();
}
std::optional<nearcast::presentation::PresentationControlAction> PresentationDoubleClickAction(const ControlsFrame& frame,const nearcast::presentation::SessionKey& target){
    using namespace nearcast::presentation;
    if(frame.primary!=target)return PresentationControlAction::SetPrimary;
    if(frame.meetingView==MeetingView::Focus)return frame.meeting.gridOnDoubleClick?PresentationControlAction::EndPrimary:PresentationControlAction::SetPrimary;
    if(frame.meeting.focusOnDoubleClick)return PresentationControlAction::SetFocusView;
    if(frame.meeting.gridOnDoubleClick)return PresentationControlAction::EndPrimary;
    return {};
}
bool PresentationSourceExpanded(const ControlsFrame& frame,const nearcast::presentation::SessionKey& target,bool windowFullscreen){
    if(frame.supportsMeeting&&frame.meeting.enabled)
        return frame.primary==target&&frame.meetingView==nearcast::presentation::MeetingView::Focus;
    return windowFullscreen;
}
std::vector<PairingCodeEntry> AirPlayPasswordEntries(const std::vector<PairingCodeEntry>& input){
    std::vector<PairingCodeEntry> result;
    for(const auto& entry:input){
        if(result.size()==52)break;
        if(entry.code.size()==4&&std::all_of(entry.code.begin(),entry.code.end(),[](char c){return c>='0'&&c<='9';}))
            result.push_back({"AirPlay",entry.code,{}});
    }
    return result;
}
std::vector<PairingCodeEntry> PairingDisplayEntries(const ControlsFrame& frame,bool airplayDisplayActive){
    // Retained protocol credentials can outlive the private display lease.
    // Both surfaces use that lease; operator interaction only reveals the bar.
    auto passwords=airplayDisplayActive?AirPlayPasswordEntries(frame.airplayPasswords):std::vector<PairingCodeEntry>{};
    return passwords.empty()?frame.pairing:passwords;
}
ControlRect PairingBannerRect(std::size_t count,double width,double height,unsigned dpi){
    if(!count||!std::isfinite(width)||!std::isfinite(height)||width<=0||height<=0)return {};
    const double d=std::max(1U,dpi)/96.0,w=width-232*d;
    if(w<=0||height<PairingStripHeightDip*d)return {};
    // Symmetric gutters keep the code centered in the whole client area,
    // independently of the two window buttons on the right.
    return {116*d,6*d,w,44*d};
}
ControlRect WindowToolbarRect(double width,double height,unsigned dpi){
    if(!std::isfinite(width)||!std::isfinite(height)||width<=0||height<=0)return {};
    return {0,0,width,std::min(height,PairingStripHeightDip*std::max(1U,dpi)/96.0)};
}
ControlRect AirPlayPasswordBannerRect(std::size_t count,double width,double height,unsigned dpi){
    auto banner=PairingBannerRect(count,width,height,dpi);
    if(banner.width<=0)return {};
    banner.width=std::min(banner.width,360*std::max(1U,dpi)/96.0);
    banner.x=(width-banner.width)/2;
    return banner;
}
ControlRect WebCastWaitingRect(bool hasMedia,std::size_t,double width,double height,unsigned dpi){
    if(!std::isfinite(width)||!std::isfinite(height)||width<=0||height<=0)return {};
    const double d=std::max(1U,dpi)/96.0,margin=16*d;
    const double top=68*d;
    const double available=height-top-margin;
    if(width<=2*margin||available<=24*d)return {};
    const double w=hasMedia?std::min(420*d,width-2*margin):width-2*margin;
    const double h=hasMedia?std::min(240*d,available):available;
    return {hasMedia?width-margin-w:margin,hasMedia?height-margin-h:top,w,h};
}
ControlRect PresentationViewToastRect(double width,double height,unsigned dpi,bool hasMessage,bool helpAction){
    if(!std::isfinite(width)||!std::isfinite(height)||width<=0||height<=0)return {};
    const double d=std::max(1U,dpi)/96.0,w=std::min((hasMessage?520:320)*d,width);
    const double messageHeight=hasMessage&&w<420*d?88:64;
    const double h=std::min((messageHeight+(helpAction?TouchbackHelpActionHeightDip:0))*d,height);
    return {(width-w)/2,std::max(0.0,height-28*d-h),w,h};
}
ControlRect PresentationTouchbackHelpRect(double width,double height,unsigned dpi)
{
    const double d=std::max(1U,dpi)/96.0;
    const double margin=12*d;
    if(!std::isfinite(width)||!std::isfinite(height)||width<=2*margin||height<=2*margin)return {};
    const double w=std::min(500*d,width-2*margin),h=std::min(440*d,height-2*margin);
    return {(width-w)/2,(height-h)/2,w,h};
}
ControlRect PresentationMenuRect(bool presentation,double width,double height,unsigned dpi,double requestedHeightDip){
    if(!std::isfinite(width)||!std::isfinite(height)||width<=0||height<=0)return {};
    const double d=std::max(1U,dpi)/96.0;
    if(width<=16*d||height<=68*d)return {};
    const double menuHeight=std::isfinite(requestedHeightDip)&&requestedHeightDip>0?requestedHeightDip:(presentation?484:216);
    return {8*d,60*d,std::min(328*d,width-16*d),std::min(menuHeight*d,height-68*d)};
}
ControlRect PresentationLayoutMenuRect(double width,double height,unsigned dpi,bool showAutoTouchback){
    if(!std::isfinite(width)||!std::isfinite(height)||width<=0||height<=0)return {};
    const double d=std::max(1U,dpi)/96.0;
    if(width<=16*d||height<=68*d)return {};
    return {8*d,60*d,std::min(260*d,width-16*d),std::min((showAutoTouchback?428:328)*d,height-68*d)};
}
void FocusAdmissionNotice::Update(const ControlsFrame& frame,std::uint64_t now){
    using namespace nearcast::presentation;
    const bool focus=frame.supportsMeeting&&frame.meeting.enabled&&frame.primary&&frame.meetingView==MeetingView::Focus;
    const auto lifecycle=frame.regions.empty()?lifecycle_:frame.regions.front().target.lifecycleGeneration;
    const bool baseline=!initialized_||lifecycle!=lifecycle_;
    if(baseline){admissionFloor_=0;admissions_.clear();until_=0;}
    if(!focus||!wasFocus_||now>=until_){admissions_.clear();until_=0;}
    auto floor=admissionFloor_;
    for(const auto& region:frame.regions)if(region.admissionSequence){
        floor=std::max(floor,*region.admissionSequence);
        const auto existing=std::find_if(admissions_.begin(),admissions_.end(),[&](const auto& admission){
            return admission.session==region.target.session;
        });
        // Some WebCast senders declare their app identity after their first frame.
        if(existing!=admissions_.end()&&region.protocol=="webcast"&&region.nativeWebCastApp)
            existing->name="NearHub Cast";
        if(!baseline&&wasFocus_&&focus&&*region.admissionSequence>admissionFloor_&&
           region.target.session!=*frame.primary&&!region.geometry.visible){
            const char* name=region.protocol=="hid"?"NearHub Cast Device":region.protocol=="airplay"?"AirPlay":
                region.protocol=="webcast"?(region.nativeWebCastApp?"NearHub Cast":"WebCast"):nullptr;
            if(!name)continue;
            if(existing==admissions_.end())admissions_.push_back({region.target.session,name});
            else existing->name=name;
            until_=now+5000;
        }
    }
    admissionFloor_=floor;lifecycle_=lifecycle;initialized_=true;wasFocus_=focus;
}
std::string FocusAdmissionNotice::Text(std::uint64_t now,UiLanguage language)const{
    if(now>=until_||admissions_.empty())return {};
    std::vector<std::string_view> names;
    std::string text;
    for(const auto& admission:admissions_){
        if(std::find(names.begin(),names.end(),admission.name)!=names.end())continue;
        names.push_back(admission.name);
        if(!text.empty())text+=" / ";
        text+=admission.name;
    }
    return ReceiverText(language,"noticeNewSourceJoined",text);
}
std::optional<PresentationWindowAction> ParsePresentationWindowAction(const std::string& text){
    if(text.size()>4096)return {};
    const auto j=nlohmann::json::parse(text,nullptr,false);
    if(!j.is_object()||j.value("type",nlohmann::json{})!="window")return {};
    const auto action=j.value("action",nlohmann::json{});
    if(action=="minimize")return PresentationWindowAction::Minimize;
    if(action=="toggle-maximize")return PresentationWindowAction::ToggleMaximize;
    if(action=="toggle-fullscreen")return PresentationWindowAction::ToggleFullscreen;
    if(action=="close")return PresentationWindowAction::Hide;
    if(action=="drag")return PresentationWindowAction::Drag;
    return {};
}
std::vector<SidebarShortcut> PresentationSidebarShortcuts(const ControlsFrame& frame,double width,double height,unsigned dpi){
    if(!frame.supportsMeeting||!frame.meeting.enabled||frame.meetingView==nearcast::presentation::MeetingView::Focus||!frame.primary||frame.regions.size()<2||
       !std::isfinite(width)||!std::isfinite(height))return {};
    if(std::none_of(frame.regions.begin(),frame.regions.end(),[&](const auto& r){return r.target.session==*frame.primary&&r.geometry.visible;}))return {};
    const double d=std::max(1U,dpi)/96.0,top=PairingStripHeightDip*d;
    if(width<120*d||height<top+80*d)return {};
    return {{nearcast::presentation::MeetingSidebar::Left,{0,top,52*d,height-top}},
            {nearcast::presentation::MeetingSidebar::Right,{width-52*d,top,52*d,height-top}}};
}
namespace {
bool inside(const ControlRect& r,double x,double y) { return x>=r.x&&y>=r.y&&x<r.x+r.width&&y<r.y+r.height; }
std::optional<std::uint64_t> number(const nlohmann::json& j,const char* key,bool allowZero=false) {
    if(!j.contains(key)||!j[key].is_string()) return {};
    const auto s=j[key].get<std::string>();std::uint64_t result=0;
    const auto parsed=std::from_chars(s.data(),s.data()+s.size(),result);
    if(s.empty()||s.size()>20||(s.size()>1&&s[0]=='0')||parsed.ec!=std::errc{}||parsed.ptr!=s.data()+s.size()||(!allowZero&&!result)) return {};
    return result;
}
}
std::optional<PresentationControlCommand> ParsePresentationControl(const std::string& text) {
    if(text.size()>4096) return {};
    const auto j=nlohmann::json::parse(text,nullptr,false);
    if(!j.is_object())return {};
    if(j.value("type",nlohmann::json{})=="meeting-setting"){
        if(!j.contains("requestId")||!j["requestId"].is_string()||!j.contains("field")||!j["field"].is_string()||!j.contains("value")||!number(j,"expectedSettingsRevision",true))return {};
        const auto field=j["field"].get<std::string>();const auto& value=j["value"];
        if(!((field=="presentationAutoEnter"||field=="presentationAutoTouchback"||field=="presentationAudioFollow"||field=="presentationFocusOnDoubleClick"||field=="presentationGridOnDoubleClick")&&value.is_boolean())&&
           !(field=="presentationMode"&&(value=="manual"||value=="automatic"))&&
           !(field=="presentationSidebar"&&(value=="left"||value=="right"))&&
           !(field=="layoutMode"&&(value=="grid"||value=="presentation"))&&
           !(field=="contentAdaptation"&&(value=="fixed"||value=="auto-fit")))return {};
        PresentationControlCommand c;c.requestId=j["requestId"].get<std::string>();
        if(c.requestId.empty()||c.requestId.size()>64)return {};
        c.settingField=field;c.settingValue=value.dump();c.expectedSettingsRevision=j["expectedSettingsRevision"].get<std::string>();return c;
    }
    if(j.value("type",nlohmann::json{})!="control"||!j.contains("target")||!j["target"].is_object()) return {};
    const auto& t=j["target"];
    if(!t.contains("sessionId")||!t["sessionId"].is_string()||!t.contains("slotId")||!t["slotId"].is_number_unsigned()) return {};
    const auto id=t["sessionId"].get<std::string>();
    const auto generation=number(t,"sessionGeneration"),binding=number(t,"bindingGeneration"),lifecycle=number(t,"lifecycleGeneration");
    if(id.empty()||id.size()>512||!generation||!binding||!lifecycle||t["slotId"].get<std::uint64_t>()>15) return {};
    if(!j.contains("requestId")||!j["requestId"].is_string()) return {};
    const auto request=j["requestId"].get<std::string>();
    if(request.empty()||request.size()>64) return {};
    PresentationControlCommand c;c.target={{id,*generation},t["slotId"].get<unsigned>(),*binding,*lifecycle};c.requestId=request;
    if(j.value("action",nlohmann::json{})=="audio"&&j.contains("enabled")&&j["enabled"].is_boolean()) {
        c.action=nearcast::presentation::PresentationControlAction::SetAudioEnabled;c.enabled=j["enabled"].get<bool>();
    } else if(j.value("action",nlohmann::json{})=="stop") c.action=nearcast::presentation::PresentationControlAction::StopCasting;
    else if(j.value("action",nlohmann::json{})=="primary"||j.value("action",nlohmann::json{})=="split"||j.value("action",nlohmann::json{})=="focus"){
        c.expectedMeetingRevision=number(j,"expectedMeetingRevision",true);if(!c.expectedMeetingRevision)return {};
        c.action=j["action"]=="primary"?nearcast::presentation::PresentationControlAction::SetPrimary:j["action"]=="focus"?nearcast::presentation::PresentationControlAction::SetFocusView:nearcast::presentation::PresentationControlAction::EndPrimary;
        if(j.contains("sidebarPage")){
            if(j["action"]!="primary"||!j["sidebarPage"].is_number_unsigned()||j["sidebarPage"].get<std::uint64_t>()>15)return {};
            c.sidebarPage=j["sidebarPage"].get<std::uint32_t>();
        }
    }
    else return {};
    return c;
}
void PresentationControls::Update(const ControlsFrame& frame,double width,double height,unsigned dpi,std::uint64_t now) {
    auto previous=std::move(rows_);rows_.clear();
    if(!std::isfinite(width)||!std::isfinite(height)||width<=0||height<=0||
       !std::isfinite(frame.canvasWidth)||!std::isfinite(frame.canvasHeight)||frame.canvasWidth<=0||frame.canvasHeight<=0) return;
    const double scale=std::min(width/frame.canvasWidth,height/frame.canvasHeight);
    const double x=(width-frame.canvasWidth*scale)/2,y=(height-frame.canvasHeight*scale)/2;
    for(const auto& r:frame.regions) {
        const auto& g=r.geometry;
        if(!g.visible)continue;
        if(!std::isfinite(g.x)||!std::isfinite(g.y)||!std::isfinite(g.width)||!std::isfinite(g.height)||
           g.width<=0||g.height<=0||g.x<0||g.y<0||g.x+g.width>frame.canvasWidth+0.1||g.y+g.height>frame.canvasHeight+0.1) continue;
        ControlsRow row;row.region=r;row.area={x+g.x*scale,y+g.y*scale,g.width*scale,g.height*scale};
        row.preview = frame.meetingView == nearcast::presentation::MeetingView::Sidebar &&
            frame.primary && r.target.session != *frame.primary;
        row.audioHidden = r.audioLocked && row.preview;
        const int buttonCount = 2 + (frame.touchbackMasterEnabled && !row.preview) + !row.audioHidden;
        const double toolbarHeightDip = buttonCount * SourceControlButtonDip + (buttonCount - 1) * SourceControlGapDip;
        const double dpiScale=std::max(1U,dpi)/96.0;
        const double controlsScale=std::min({dpiScale,row.area.width/(SourceControlsWidthDip+2*SourceControlInsetDip),row.area.height/(toolbarHeightDip+2*SourceControlInsetDip)});
        row.toolbar={row.area.x+row.area.width-(SourceControlsWidthDip+SourceControlInsetDip)*controlsScale,
            row.area.y+(row.area.height-toolbarHeightDip*controlsScale)/2,
            SourceControlsWidthDip*controlsScale,toolbarHeightDip*controlsScale};
        const auto old=std::find_if(previous.begin(),previous.end(),[&](const auto& p){return p.region.target==r.target;});
        if(old!=previous.end()){row.until=old->until;row.held=old->held;row.blockedUntil=old->blockedUntil;}
        row.visible=now<row.until;rows_.push_back(row);
    }
}
bool PresentationControls::RevealAt(double x,double y,std::uint64_t now,std::uint64_t nativeDoubleClickMs) {
    for(auto& r:rows_) if(inside(r.area,x,y)){
        // A body click must not reveal a destructive button underneath the
        // second click of that same gesture. Ordinary hover is unaffected.
        if(nativeDoubleClickMs&&now>=r.until&&inside(r.toolbar,x,y))r.blockedUntil=now+nativeDoubleClickMs;
        r.until=now+3000;return true;
    }
    return false;
}
bool PresentationControls::ControlAllowed(const nearcast::presentation::PresentationControlTarget& target,std::uint64_t now)const{
    for(const auto& r:rows_)if(r.region.target==target)return now<r.until&&now>=r.blockedUntil;
    return false;
}
bool PresentationControls::Hold(const nearcast::presentation::PresentationControlTarget& target,bool held,std::uint64_t now) {
    for(auto& r:rows_)if(r.region.target==target){r.held=held;if(held)r.until=now+3000;return true;}
    return false;
}
std::vector<ControlsRow> PresentationControls::Rows(std::uint64_t now) const {
    auto result=rows_;for(auto& r:result)r.visible=now<r.until;return result;
}
}
