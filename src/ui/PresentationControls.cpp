#include "ui/PresentationControls.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>

namespace nearcast::ui {
std::optional<nearcast::presentation::PresentationControlAction> PresentationDoubleClickAction(const ControlsFrame& frame,const nearcast::presentation::SessionKey& target){
    using namespace nearcast::presentation;
    if(frame.primary!=target)return PresentationControlAction::SetPrimary;
    if(frame.meetingView==MeetingView::Focus)return frame.meeting.gridOnDoubleClick?PresentationControlAction::EndPrimary:PresentationControlAction::SetPrimary;
    if(frame.meeting.focusOnDoubleClick)return PresentationControlAction::SetFocusView;
    if(frame.meeting.gridOnDoubleClick)return PresentationControlAction::EndPrimary;
    return {};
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
ControlRect PresentationViewToastRect(double width,double height,unsigned dpi,bool admissionNotice){
    if(!std::isfinite(width)||!std::isfinite(height)||width<=0||height<=0)return {};
    const double d=std::max(1U,dpi)/96.0,w=std::min((admissionNotice?520:320)*d,width),h=std::min(64*d,height);
    return {(width-w)/2,std::max(0.0,height-28*d-h),w,h};
}
ControlRect PresentationMenuRect(bool presentation,double width,double height,unsigned dpi){
    if(!std::isfinite(width)||!std::isfinite(height)||width<=0||height<=0)return {};
    const double d=std::max(1U,dpi)/96.0;
    if(width<=16*d||height<=68*d)return {};
    return {8*d,60*d,std::min(328*d,width-16*d),std::min((presentation?484:216)*d,height-68*d)};
}
void FocusAdmissionNotice::Update(const ControlsFrame& frame,std::uint64_t now){
    using namespace nearcast::presentation;
    const bool focus=frame.supportsMeeting&&frame.meeting.enabled&&frame.primary&&frame.meetingView==MeetingView::Focus;
    const auto lifecycle=frame.regions.empty()?lifecycle_:frame.regions.front().target.lifecycleGeneration;
    const bool baseline=!initialized_||lifecycle!=lifecycle_;
    if(baseline){admissionFloor_=0;protocols_.clear();until_=0;}
    if(!focus||!wasFocus_||now>=until_){protocols_.clear();until_=0;}
    auto floor=admissionFloor_;
    for(const auto& region:frame.regions)if(region.admissionSequence){
        floor=std::max(floor,*region.admissionSequence);
        if(!baseline&&wasFocus_&&focus&&*region.admissionSequence>admissionFloor_&&
           region.target.session!=*frame.primary&&!region.geometry.visible){
            const std::string protocol=region.protocol=="hid"?"NearHub Cast":region.protocol=="airplay"?"AirPlay":region.protocol=="webcast"?"WebCast":"";
            if(!protocol.empty()){
                if(std::find(protocols_.begin(),protocols_.end(),protocol)==protocols_.end())protocols_.push_back(protocol);
                until_=now+5000;
            }
        }
    }
    admissionFloor_=floor;lifecycle_=lifecycle;initialized_=true;wasFocus_=focus;
}
std::string FocusAdmissionNotice::Text(std::uint64_t now)const{
    if(now>=until_||protocols_.empty())return {};
    std::string text;for(const auto& protocol:protocols_){if(!text.empty())text+=" / ";text+=protocol;}
    return text+" joined. Double-click to show all.";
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
        if(!((field=="presentationAutoEnter"||field=="presentationAudioFollow"||field=="presentationFocusOnDoubleClick"||field=="presentationGridOnDoubleClick")&&value.is_boolean())&&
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
        const double dpiScale=std::max(1U,dpi)/96.0;
        const double vertical=std::min({dpiScale,row.area.width/80.0,row.area.height/112.0});
        const double horizontal=std::min({dpiScale,row.area.width/112.0,row.area.height/64.0});
        if(row.area.height<112*dpiScale&&horizontal>vertical)
            row.toolbar={row.area.x+row.area.width-108*horizontal,row.area.y+(row.area.height-56*horizontal)/2,104*horizontal,56*horizontal};
        else
            row.toolbar={row.area.x+row.area.width-68*vertical,row.area.y+(row.area.height-104*vertical)/2,56*vertical,104*vertical};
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
