#pragma once
#include "presentation/GridLayoutEngine.h"
#include <string_view>

namespace nearcast::presentation {
enum class MeetingMode { Manual, Automatic };
enum class MeetingSidebar { Left, Right };
struct MeetingSettings {
    bool enabled=true;
    MeetingMode mode=MeetingMode::Manual;
    MeetingSidebar sidebar=MeetingSidebar::Right;
    bool audioFollow=true;
};
inline bool operator==(const MeetingSettings& a,const MeetingSettings& b){
    return a.enabled==b.enabled&&a.mode==b.mode&&a.sidebar==b.sidebar&&a.audioFollow==b.audioFollow;
}
struct MeetingSlot { SlotId slotId=0;std::uint64_t bindingGeneration=0;SessionKey session; };
// Pure product policy, serialized by the shared runtime owner. Reconcile consumes
// committed admissions, never frames, connections or provider-local counters.
class MeetingPresentationPolicy {
public:
    const MeetingSettings& Settings()const{return settings_;}
    void Configure(const MeetingSettings&);
    void Reconcile(const std::vector<SessionKey>& presented,const std::vector<SessionKey>& admissions);
    bool Focus(const SessionKey&,bool primary,std::optional<std::uint32_t> page=std::nullopt);
    bool SetPage(std::uint32_t page);
    std::optional<SessionKey> Primary()const{return primary_;}
    bool Suspended()const{return suspended_;}
    std::uint64_t Revision()const{return revision_;}
    std::uint32_t Page()const{return page_;}
    std::uint32_t PageCount()const;
    std::vector<SessionKey> Previews()const;
    std::optional<std::vector<SlotGeometry>> Geometry(const std::vector<MeetingSlot>&,SurfaceExtent)const;
private:
    void Select(const SessionKey&);
    MeetingSettings settings_;
    std::vector<SessionKey> order_,admissionOrder_;
    std::optional<SessionKey> primary_;
    bool suspended_=false;
    std::uint64_t revision_=0;
    std::uint32_t page_=0;
};
}
