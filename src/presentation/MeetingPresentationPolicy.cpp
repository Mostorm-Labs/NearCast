#include "presentation/MeetingPresentationPolicy.h"
#include <algorithm>
#include <cmath>
namespace nearcast::presentation {
namespace {
bool has(const std::vector<SessionKey>& v,const SessionKey& k){return std::find(v.begin(),v.end(),k)!=v.end();}
constexpr std::size_t previewsPerPage=4;
}
void MeetingPresentationPolicy::Select(const SessionKey& k){
    const auto found=std::find(order_.begin(),order_.end(),k);
    if(found==order_.end())return;
    if(primary_!=k)autoTouchbackRevision_=0;
    if(primary_){const auto old=std::find(order_.begin(),order_.end(),*primary_);if(old!=order_.end())std::iter_swap(old,found);}
    else std::rotate(order_.begin(),found,found+1);
    primary_=k;lastPrimary_=k;page_=0;presentationSelected_=true;autoEnterSuppressed_=false;
}
void MeetingPresentationPolicy::Configure(const MeetingSettings& s){
    if(s==settings_)return;
    const auto old=settings_;settings_=s;
    if(!s.LocksPresentation())autoTouchbackRevision_=0;
    if(!old.LocksPresentation()&&s.LocksPresentation()){
        restorePresentation_=presentationSelected_;
        restoreSuppression_=autoEnterSuppressed_;
        presentationSelected_=true;autoEnterSuppressed_=false;suspended_=false;
    }else if(old.LocksPresentation()&&!s.LocksPresentation()){
        presentationSelected_=restorePresentation_;
        autoEnterSuppressed_=restoreSuppression_;
        if(!presentationSelected_){primary_.reset();page_=0;}
    }
    if(!s.enabled){primary_.reset();presentationSelected_=false;suspended_=false;page_=0;}
    else if(!old.enabled){primary_.reset();suspended_=false;}
    else if(old.mode!=s.mode)suspended_=false;
    if(!old.autoEnter&&s.autoEnter)autoEnterSuppressed_=false;
    if(!primary_||(old.focusOnDoubleClick&&!s.focusOnDoubleClick))focusView_=false;
    ++revision_;
}
void MeetingPresentationPolicy::Reconcile(const std::vector<SessionKey>& presented,const std::vector<SessionKey>& admissions,
                                        const std::vector<SessionKey>& controlledSources){
    const auto oldOrder=order_;const auto oldPrimary=primary_;const auto oldSuspended=suspended_;const auto oldPage=page_;
    const auto oldSelected=presentationSelected_,oldSuppressed=autoEnterSuppressed_;
    const auto removeGone=[&](auto& v){v.erase(std::remove_if(v.begin(),v.end(),[&](const auto& k){return !has(presented,k);}),v.end());};
    removeGone(order_);removeGone(admissionOrder_);
    if(lastPrimary_&&!has(presented,*lastPrimary_))lastPrimary_.reset();
    std::optional<SessionKey> newest;
    auto append=[&](const SessionKey& k){
        if(k.id.empty()||!k.generation||!has(presented,k)||has(admissionOrder_,k))return;
        admissionOrder_.push_back(k);order_.push_back(k);newest=k;
    };
    for(const auto& k:admissions){
        if(!has(presented,k)||k.id.empty()||!k.generation)continue;
        // The coordinator can re-admit the same session under a new slot binding.
        // A committed admission is new even when SessionKey has not changed.
        admissionOrder_.erase(std::remove(admissionOrder_.begin(),admissionOrder_.end(),k),admissionOrder_.end());
        if(has(order_,k)){admissionOrder_.push_back(k);newest=k;if(primary_==k)primary_.reset();}
        else append(k);
    }
    const auto latestAdmission=newest;
    for(const auto& k:presented)append(k); // Startup/reconciliation of an already committed set.
    if(order_.empty()){
        primary_.reset();suspended_=false;page_=0;
        // Startup may select Presentation before media exists. Only a real
        // last-source withdrawal ends a round and rearms automatic entry.
        if(!oldOrder.empty()){
            presentationSelected_=settings_.LocksPresentation();autoEnterSuppressed_=false;
            restoreSuppression_=false;
        }
    }
    else if(settings_.enabled){
        if(primary_&&!has(presented,*primary_))primary_.reset();
        // Returning to a single share rearms the next one-to-two transition.
        if(order_.size()<2){autoEnterSuppressed_=false;restoreSuppression_=false;}
        const auto effective=settings_.Effective();
        // Grid can keep several controlled sources in their main tiles.
        // Delay automatic entry until one primary can preserve control.
        if(!presentationSelected_&&effective.autoEnter&&!autoEnterSuppressed_&&order_.size()>=2&&controlledSources.size()<=1)
            presentationSelected_=true;
        if(presentationSelected_&&(!primary_||(effective.mode==MeetingMode::Automatic&&newest&&!has(controlledSources,*primary_)))){
            const auto controlled=std::find_if(admissionOrder_.rbegin(),admissionOrder_.rend(),
                [&](const auto& source){return has(controlledSources,source);});
            suspended_=false;
            const bool first=settings_.LocksPresentation()&&oldOrder.empty()&&latestAdmission;
            Select(controlled!=admissionOrder_.rend()?*controlled:
                first?admissionOrder_.front():newest.value_or(admissionOrder_.back()));
            // Only fresh first admissions and explicit sidebar promotions
            // qualify. Enabling the setting and disconnect fallback do not.
            if(first&&controlled==admissionOrder_.rend()){
                autoTouchbackRevision_=revision_+1;
            }
        }
    }
    if(!primary_){focusView_=false;autoTouchbackRevision_=0;}
    page_=std::min(page_,PageCount()-1);
    if(newest||oldOrder!=order_||oldPrimary!=primary_||oldSuspended!=suspended_||oldPage!=page_||oldSelected!=presentationSelected_||oldSuppressed!=autoEnterSuppressed_)++revision_;
}
bool MeetingPresentationPolicy::SetLayout(bool presentation){
    if(presentation&&!settings_.enabled)return false;
    if(presentation){
        if(const auto target=PreferredPrimary())return Focus(*target,true);
        if(!presentationSelected_){presentationSelected_=true;autoEnterSuppressed_=false;++revision_;}
        return true;
    }
    if(settings_.LocksPresentation())return false;
    const bool suppress=order_.size()>=2;
    if(presentationSelected_||primary_||autoEnterSuppressed_!=suppress){
        primary_.reset();presentationSelected_=false;focusView_=false;page_=0;
        autoTouchbackRevision_=0;
        autoEnterSuppressed_=suppress;suspended_=suppress&&settings_.mode==MeetingMode::Automatic;++revision_;
    }
    return true;
}
bool MeetingPresentationPolicy::Focus(const SessionKey& k,bool primary,std::optional<std::uint32_t> page,bool sidebarDoubleClick){
    if(!settings_.enabled||!has(order_,k))return false;
    // Validate against the resulting rail, not the base view's source count.
    // Invalid paging must never commit a focus change first.
    if(page&&(!primary||*page>=std::max<std::size_t>(1,(order_.size()-1+previewsPerPage-1)/previewsPerPage)))return false;
    if(primary){
        if(primary_==k&&!suspended_&&!focusView_)return page?SetPage(*page):true;
        const bool promote=sidebarDoubleClick&&View()==MeetingView::Sidebar&&primary_&&primary_!=k;
        Select(k);
        suspended_=false;if(page)page_=*page;
        if(promote&&settings_.LocksPresentation()){
            autoTouchbackRevision_=revision_+1;
        }
    }
    else {if(primary_!=k)return false;return SetLayout(false);}
    focusView_=false;++revision_;return true;
}
bool MeetingPresentationPolicy::SetFocusView(const SessionKey& k){
    if(!settings_.enabled||primary_!=k)return false;
    if(!focusView_){focusView_=true;++revision_;}return true;
}
bool MeetingPresentationPolicy::SetPage(std::uint32_t page){
    if(!primary_||page>=PageCount())return false;
    if(page_!=page){page_=page;++revision_;}return true;
}
std::vector<SessionKey> MeetingPresentationPolicy::Previews()const{
    auto result=order_;if(primary_)result.erase(std::remove(result.begin(),result.end(),*primary_),result.end());return result;
}
std::optional<SessionKey> MeetingPresentationPolicy::PreferredPrimary()const{
    if(primary_)return primary_;
    if(lastPrimary_&&has(order_,*lastPrimary_))return lastPrimary_;
    if(!admissionOrder_.empty())return admissionOrder_.back();
    return {};
}
std::uint32_t MeetingPresentationPolicy::PageCount()const{
    const auto count=order_.size()-(primary_?1:0);
    return static_cast<std::uint32_t>(std::max<std::size_t>(1,(count+previewsPerPage-1)/previewsPerPage));
}
std::optional<std::vector<SlotGeometry>> MeetingPresentationPolicy::Geometry(const std::vector<MeetingSlot>& slots,SurfaceExtent s)const{
    if(!settings_.enabled||!primary_||slots.empty())return std::nullopt;
    if(!std::isfinite(s.width)||!std::isfinite(s.height)||s.width<=0||s.height<=0)return std::nullopt;
    if(focusView_){
        std::vector<SlotGeometry> result;
        for(const auto& slot:slots)result.push_back({slot.slotId,0,0,s.width,s.height,slot.session==*primary_});
        return result;
    }
    if(slots.size()==1)return std::vector<SlotGeometry>{{slots[0].slotId,0,0,s.width,s.height}};
    const auto preview=Previews();const double rail=s.width*.16,main=s.width-rail;
    const bool left=settings_.sidebar==MeetingSidebar::Left;
    const std::size_t first=page_*previewsPerPage,last=std::min(preview.size(),first+previewsPerPage);
    // Pack the visible previews by their decoded content height, then center
    // the whole stack. Full-height equal cells leave large letterbox gaps
    // between landscape sources and place their controls in those empty cells.
    const auto count=last-first;
    const double gap=count>1?std::min(s.width/80.0,s.height/(2.0*count)):0.0;
    std::vector<double> heights(count),tops(count);
    double heightFraction=0.0;
    for(std::size_t i=first;i<last;++i){
        const auto slot=std::find_if(slots.begin(),slots.end(),[&](const auto& item){return item.session==preview[i];});
        if(slot==slots.end())return std::nullopt;
        const double ratio=std::isfinite(slot->displayAspectRatio)&&slot->displayAspectRatio>0.0
            ?slot->displayAspectRatio:16.0/9.0;
        heights[i-first]=std::clamp(rail/ratio,std::min(1.0,s.height),s.height);
        heightFraction+=heights[i-first]/s.height;
    }
    const double gapHeight=count?gap*(count-1):0.0;
    const double scale=heightFraction>0.0?std::min(1.0,(1.0-gapHeight/s.height)/heightFraction):1.0;
    double top=std::max(0.0,(s.height*(1.0-heightFraction*scale)-gapHeight)/2.0);
    for(std::size_t i=0;i<count;++i){
        heights[i]*=scale;tops[i]=top;top+=heights[i]+gap;
    }
    std::vector<SlotGeometry> result;
    for(const auto& slot:slots){
        if(slot.session==*primary_){result.push_back({slot.slotId,left?rail:0,0,main,s.height});continue;}
        const auto it=std::find(preview.begin(),preview.end(),slot.session);if(it==preview.end())return std::nullopt;
        const auto i=static_cast<std::size_t>(it-preview.begin());const bool visible=i>=first&&i<last;
        result.push_back({slot.slotId,left?0:main,visible?tops[i-first]:0,rail,
            visible?heights[i-first]:std::min(s.height,rail*9.0/16.0),visible});
    }
    return result;
}
}
