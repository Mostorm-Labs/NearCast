#include "ui/PresentationControls.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>

namespace nearcast::ui {
ControlRect PairingBannerRect(std::size_t count,double width,double height,unsigned dpi){
    if(!count||!std::isfinite(width)||!std::isfinite(height)||width<=0||height<=0)return {};
    count=std::min<std::size_t>(count,53);
    const double d=std::max(1U,dpi)/96.0,w=std::min(720*d,width-24*d);
    if(w<=24*d||height<=80*d)return {};
    const auto columns=std::min(count,static_cast<std::size_t>(std::max(1.0,std::floor((w-24*d+8*d)/(210*d+8*d)))));
    const auto rows=(count+columns-1)/columns;
    return {(width-w)/2,68*d,w,std::min(16*d+rows*52*d+(rows-1)*8*d,height-80*d)};
}
ControlRect WindowToolbarRect(double width,double height,unsigned dpi){
    if(!std::isfinite(width)||!std::isfinite(height)||width<=0||height<=0)return {};
    return {0,0,width,std::min(height,56*std::max(1U,dpi)/96.0)};
}
ControlRect WebCastWaitingRect(bool hasMedia,std::size_t pairingCount,double width,double height,unsigned dpi){
    if(!std::isfinite(width)||!std::isfinite(height)||width<=0||height<=0)return {};
    const double d=std::max(1U,dpi)/96.0,margin=16*d;
    const auto banner=PairingBannerRect(pairingCount,width,height,dpi);
    const double top=std::max(68*d,banner.y+banner.height+12*d);
    const double available=height-top-margin;
    if(width<=2*margin||available<=24*d)return {};
    const double w=hasMedia?std::min(420*d,width-2*margin):width-2*margin;
    const double h=hasMedia?std::min(240*d,available):available;
    return {hasMedia?width-margin-w:margin,hasMedia?height-margin-h:top,w,h};
}
std::optional<PresentationWindowAction> ParsePresentationWindowAction(const std::string& text){
    if(text.size()>4096)return {};
    const auto j=nlohmann::json::parse(text,nullptr,false);
    if(!j.is_object()||j.value("type",nlohmann::json{})!="window")return {};
    const auto action=j.value("action",nlohmann::json{});
    if(action=="minimize")return PresentationWindowAction::Minimize;
    if(action=="toggle-maximize")return PresentationWindowAction::ToggleMaximize;
    if(action=="close")return PresentationWindowAction::Hide;
    if(action=="drag")return PresentationWindowAction::Drag;
    return {};
}
namespace {
bool inside(const ControlRect& r,double x,double y) { return x>=r.x&&y>=r.y&&x<r.x+r.width&&y<r.y+r.height; }
std::optional<std::uint64_t> number(const nlohmann::json& j,const char* key) {
    if(!j.contains(key)||!j[key].is_string()) return {};
    const auto s=j[key].get<std::string>();std::uint64_t result=0;
    const auto parsed=std::from_chars(s.data(),s.data()+s.size(),result);
    if(s.empty()||parsed.ec!=std::errc{}||parsed.ptr!=s.data()+s.size()||!result) return {};
    return result;
}
}
std::optional<PresentationControlCommand> ParsePresentationControl(const std::string& text) {
    if(text.size()>4096) return {};
    const auto j=nlohmann::json::parse(text,nullptr,false);
    if(!j.is_object()||j.value("type",nlohmann::json{})!="control"||!j.contains("target")||!j["target"].is_object()) return {};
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
        if(!std::isfinite(g.x)||!std::isfinite(g.y)||!std::isfinite(g.width)||!std::isfinite(g.height)||
           g.width<=0||g.height<=0||g.x<0||g.y<0||g.x+g.width>frame.canvasWidth+0.1||g.y+g.height>frame.canvasHeight+0.1) continue;
        ControlsRow row;row.region=r;row.area={x+g.x*scale,y+g.y*scale,g.width*scale,g.height*scale};
        const double d=std::min({std::max(1U,dpi)/96.0,row.area.width/80.0,row.area.height/112.0});
        row.toolbar={row.area.x+row.area.width-68*d,row.area.y+(row.area.height-104*d)/2,56*d,104*d};
        const auto old=std::find_if(previous.begin(),previous.end(),[&](const auto& p){return p.region.target==r.target;});
        if(old!=previous.end()){row.until=old->until;row.held=old->held;}
        row.visible=row.held||now<row.until;rows_.push_back(row);
    }
}
bool PresentationControls::RevealAt(double x,double y,std::uint64_t now) {
    for(auto& r:rows_) if(inside(r.area,x,y)){r.until=now+3000;return true;}
    return false;
}
bool PresentationControls::Hold(const nearcast::presentation::PresentationControlTarget& target,bool held,std::uint64_t now) {
    for(auto& r:rows_)if(r.region.target==target){r.held=held;r.until=now+3000;return true;}
    return false;
}
std::vector<ControlsRow> PresentationControls::Rows(std::uint64_t now) const {
    auto result=rows_;for(auto& r:result)r.visible=r.held||now<r.until;return result;
}
}
