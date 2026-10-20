#include "presentation/PresentationLayoutEngine.h"
#include <algorithm>
#include <cmath>
#include <set>

namespace nearcast::presentation {
namespace {
constexpr std::uint64_t stabilityMs = 300, animationMs = 300;
constexpr double minimumShare = 0.20, pixelTolerance = 0.5;
bool equivalent(const std::vector<SlotGeometry>& a, const std::vector<SlotGeometry>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i=0;i<a.size();++i) {
        if (a[i].slotId!=b[i].slotId || std::abs(a[i].x-b[i].x)>pixelTolerance ||
            std::abs(a[i].y-b[i].y)>pixelTolerance ||
            std::abs(a[i].width-b[i].width)>pixelTolerance ||
            std::abs(a[i].height-b[i].height)>pixelTolerance) return false;
    }
    return true;
}
bool known(double ratio) { return std::isfinite(ratio) && ratio>0.0; }
std::optional<std::vector<SlotGeometry>> grid(
    const std::vector<LayoutContent>& content, SurfaceExtent surface) {
    std::vector<SlotId> slots;
    std::set<SlotId> unique;
    for (const auto& c:content) {
        if (!unique.insert(c.slotId).second) return {};
        slots.push_back(c.slotId);
    }
    return GridLayoutEngine::Layout(slots,surface);
}
class FixedRatioStrategy final : public PresentationLayoutStrategy {
    std::optional<std::vector<SlotGeometry>> Compute(
        const std::vector<LayoutContent>& c, SurfaceExtent s) const override { return grid(c,s); }
};
class AutoFitContentStrategy final : public PresentationLayoutStrategy {
    std::optional<std::vector<SlotGeometry>> Compute(
        const std::vector<LayoutContent>& c, SurfaceExtent s) const override {
        auto result=grid(c,s);
        if (!result || c.size()!=2 || !known(c[0].displayAspectRatio) ||
            !known(c[1].displayAspectRatio)) return result;
        const auto left=c[0].displayAspectRatio, right=c[1].displayAspectRatio;
        double share;
        if ((left<1.0)!=(right<1.0)) {
            // Fit the portrait near full canvas height; the landscape gets the
            // remainder. Do not sacrifice portrait height by normalizing both ARs.
            share=left<1.0 ? (s.height/s.width)*left : 1.0-(s.height/s.width)*right;
        } else {
            // Stable for extreme finite ratios without overflowing left+right.
            const auto scale=std::max(left,right);
            share=(left/scale)/((left/scale)+(right/scale));
        }
        share=std::clamp(share,minimumShare,1.0-minimumShare);
        const auto split=s.width*share;
        (*result)[0]={c[0].slotId,0,0,split,s.height};
        (*result)[1]={c[1].slotId,split,0,s.width-split,s.height};
        return result;
    }
};
}
const char* LayoutModeName(LayoutMode mode) {
    switch(mode) {case LayoutMode::FixedRatio:return "fixed-ratio";case LayoutMode::AutoFitContent:return "auto-fit-content";}
    return "unknown";
}
std::optional<LayoutMode> ParseLayoutMode(std::string_view name) {
    if(name=="fixed-ratio") return LayoutMode::FixedRatio;
    if(name=="auto-fit-content") return LayoutMode::AutoFitContent;
    return {};
}
std::unique_ptr<PresentationLayoutStrategy> CreateLayoutStrategy(LayoutMode mode) {
    switch(mode) {
    case LayoutMode::FixedRatio:return std::make_unique<FixedRatioStrategy>();
    case LayoutMode::AutoFitContent:return std::make_unique<AutoFitContentStrategy>();
    }
    return {};
}
PresentationLayoutEngine::PresentationLayoutEngine(LayoutMode mode)
    :mode_(mode),strategy_(CreateLayoutStrategy(mode)) {}
std::optional<std::vector<SlotGeometry>> PresentationLayoutEngine::Plan(
    LayoutMode mode,const std::vector<LayoutContent>& content,SurfaceExtent surface) {
    const auto strategy=CreateLayoutStrategy(mode);
    return strategy ? strategy->Compute(content,surface) : std::nullopt;
}
bool PresentationLayoutEngine::SetMode(LayoutMode mode) {
    if(mode==mode_) return bool(strategy_);
    auto strategy=CreateLayoutStrategy(mode);
    if(!strategy) return false;
    mode_=mode;strategy_=std::move(strategy);pending_.reset();modeChanged_=true;
    return true;
}
void PresentationLayoutEngine::Reset() {
    surface_={};content_.clear();current_.clear();from_.clear();target_.clear();pending_.reset();
    lastNow_=animationStart_=pendingSince_=0;animating_=modeChanged_=false;
}
std::vector<SlotGeometry> PresentationLayoutEngine::Sample(std::uint64_t now) const {
    if(!animating_) return current_;
    const auto elapsed=now>=animationStart_ ? now-animationStart_ : 0;
    const auto t=std::min(1.0,static_cast<double>(elapsed)/animationMs);
    const auto eased=t*t*(3.0-2.0*t);
    auto result=target_;
    for(std::size_t i=0;i<result.size();++i) {
        const auto blend=[eased](double a,double b){return a+(b-a)*eased;};
        result[i].x=blend(from_[i].x,target_[i].x);
        result[i].y=blend(from_[i].y,target_[i].y);
        result[i].width=blend(from_[i].width,target_[i].width);
        result[i].height=blend(from_[i].height,target_[i].height);
    }
    return result;
}
void PresentationLayoutEngine::AnimateTo(std::vector<SlotGeometry> target,std::uint64_t now) {
    from_.clear();
    for(const auto& destination:target) {
        const auto old=std::find_if(current_.begin(),current_.end(),[&](const auto& g){return g.slotId==destination.slotId;});
        from_.push_back(old!=current_.end()?*old:destination);
    }
    if(target.size()==2 && current_.size()==1) {
        // An entering peer occupies the survivor's currently unused side. One
        // pixel seeds a valid compositor rectangle instead of width=0/cropping.
        const bool survivorLeft=target[0].slotId==current_[0].slotId;
        auto boundary=survivorLeft?current_[0].width:current_[0].x;
        const auto epsilon=std::min(1.0,surface_.width/2.0);
        boundary=std::clamp(boundary,epsilon,surface_.width-epsilon);
        from_[0]={target[0].slotId,0,0,boundary,surface_.height};
        from_[1]={target[1].slotId,boundary,0,surface_.width-boundary,surface_.height};
    }
    target_=std::move(target);current_=from_;animationStart_=now;
    animating_=!equivalent(from_,target_);
    if(!animating_) current_=target_;
}
std::optional<std::vector<SlotGeometry>> PresentationLayoutEngine::Update(
    const std::vector<LayoutContent>& content,SurfaceExtent surface,std::uint64_t now) {
    auto desired=strategy_?strategy_->Compute(content,surface):std::nullopt;
    if(!desired) return {};
    now=std::max(now,lastNow_);lastNow_=now;
    current_=Sample(now);
    if(animating_ && now-animationStart_>=animationMs){current_=target_;animating_=false;}
    if(content.empty()){Reset();return std::vector<SlotGeometry>{};}
    const bool resized=surface.width!=surface_.width || surface.height!=surface_.height;
    if(resized && surface_.width>0 && surface_.height>0) {
        for(auto& g:current_){g.x*=surface.width/surface_.width;g.width*=surface.width/surface_.width;g.y*=surface.height/surface_.height;g.height*=surface.height/surface_.height;}
    }
    bool topology=content.size()!=content_.size(), replaced=false;
    if(!topology) for(std::size_t i=0;i<content.size();++i){
        topology=topology || content[i].slotId!=content_[i].slotId;
        replaced=replaced || content[i].bindingGeneration!=content_[i].bindingGeneration;
    }
    const auto oldCount=content_.size();content_=content;surface_=surface;
    if(mode_==LayoutMode::FixedRatio || current_.empty() || content.size()>2 || (oldCount>2 && content.size()>1)) {
        current_=target_=*desired;from_.clear();pending_.reset();animating_=modeChanged_=false;return current_;
    }
    if(topology || resized || modeChanged_) {
        pending_.reset();AnimateTo(*desired,now);modeChanged_=false;return current_;
    }
    if(equivalent(*desired,target_)){pending_.reset();return current_;}
    if(replaced || !pending_ || !equivalent(*desired,*pending_)){pending_=*desired;pendingSince_=now;}
    if(now-pendingSince_>=stabilityMs){AnimateTo(*pending_,now);pending_.reset();}
    return current_;
}
} // namespace nearcast::presentation
