#pragma once
#include "presentation/PresentationTypes.h"

namespace nearcast::presentation {
// UI targets an admission, not just an address or screen index. All checks
// must be performed atomically with the mutation on the runtime owner.
struct PresentationControlTarget {
    SessionKey session;
    SlotId slotId = 0;
    std::uint64_t bindingGeneration = 0;
    std::uint64_t lifecycleGeneration = 0;
};
inline bool operator==(const PresentationControlTarget& a,const PresentationControlTarget& b) {
    return a.session==b.session&&a.slotId==b.slotId&&a.bindingGeneration==b.bindingGeneration&&a.lifecycleGeneration==b.lifecycleGeneration;
}
enum class PresentationControlAction { SetAudioEnabled, StopCasting, SetPrimary, EndPrimary, SetFocusView };
}
