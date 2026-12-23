#pragma once
#include "presentation/GridLayoutEngine.h"
#include <string_view>

namespace nearcast::presentation {
enum class MeetingView { Split, Sidebar, Focus };
inline const char* MeetingViewName(MeetingView view) { return view==MeetingView::Focus?"focus":view==MeetingView::Sidebar?"sidebar":"split"; }
enum class MeetingMode { Manual, Automatic };
enum class MeetingSidebar { Left, Right };
struct MeetingSettings {
    bool enabled=true;
    // Low-level compositions opt in; the product host supplies its default.
    bool autoEnter=false;
    MeetingMode mode=MeetingMode::Automatic;
    MeetingSidebar sidebar=MeetingSidebar::Right;
    bool audioFollow=true;
    bool focusOnDoubleClick=true;
    bool gridOnDoubleClick=false;
    bool autoTouchback=true;
    bool touchbackMasterEnabled=false; // Runtime permission, never a layout preference.
    bool LocksPresentation()const{return enabled&&touchbackMasterEnabled&&autoTouchback;}
    MeetingSettings Effective()const{
        auto settings=*this;
        if(LocksPresentation()){
            settings.autoEnter=true;
            settings.mode=MeetingMode::Manual;
            settings.gridOnDoubleClick=false;
        }
        return settings;
    }
};
inline bool operator==(const MeetingSettings& a,const MeetingSettings& b){
    return a.enabled==b.enabled&&a.autoEnter==b.autoEnter&&a.mode==b.mode&&a.sidebar==b.sidebar&&a.audioFollow==b.audioFollow&&a.focusOnDoubleClick==b.focusOnDoubleClick&&a.gridOnDoubleClick==b.gridOnDoubleClick&&a.autoTouchback==b.autoTouchback&&a.touchbackMasterEnabled==b.touchbackMasterEnabled;
}
struct MeetingSlot {
    SlotId slotId=0;
    std::uint64_t bindingGeneration=0;
    SessionKey session;
    // Decoded display ratio (including pixel aspect ratio); unknown uses 16:9.
    double displayAspectRatio=0.0;
};
// Pure product policy, serialized by the shared runtime owner. Reconcile consumes
// committed admissions, never frames, connections or provider-local counters.
class MeetingPresentationPolicy {
public:
    const MeetingSettings& Settings()const{return settings_;}
    void Configure(const MeetingSettings&);
    void Reconcile(const std::vector<SessionKey>& presented,const std::vector<SessionKey>& admissions,
        const std::vector<SessionKey>& controlledSources={});
    bool SetLayout(bool presentation);
    bool PresentationSelected()const{return presentationSelected_;}
    bool AutoEnterSuppressed()const{return autoEnterSuppressed_;}
    bool Focus(const SessionKey&,bool primary,std::optional<std::uint32_t> page=std::nullopt,bool sidebarDoubleClick=false);
    bool SetFocusView(const SessionKey&);
    MeetingView View() const { return presentationSelected_?(focusView_?MeetingView::Focus:MeetingView::Sidebar):MeetingView::Split; }
    bool SetPage(std::uint32_t page);
    std::optional<SessionKey> Primary()const{return primary_;}
    std::optional<SessionKey> PreferredPrimary()const;
    bool Suspended()const{return suspended_;}
    std::uint64_t Revision()const{return revision_;}
    // Revision of the qualifying selection, stable across unrelated layout
    // changes. Zero means there is no longer a request for the current primary.
    std::uint64_t AutoTouchbackRevision()const{return autoTouchbackRevision_;}
    std::uint32_t Page()const{return page_;}
    std::uint32_t PageCount()const;
    std::vector<SessionKey> Previews()const;
    std::optional<std::vector<SlotGeometry>> Geometry(const std::vector<MeetingSlot>&,SurfaceExtent)const;
private:
    void Select(const SessionKey&);
    MeetingSettings settings_;
    std::vector<SessionKey> order_,admissionOrder_;
    std::optional<SessionKey> primary_,lastPrimary_;
    bool suspended_=false,focusView_=false;
    bool presentationSelected_=false,autoEnterSuppressed_=false;
    std::uint64_t revision_=0;
    std::uint64_t autoTouchbackRevision_=0;
    bool restorePresentation_=false,restoreSuppression_=false;
    std::uint32_t page_=0;
};
}
