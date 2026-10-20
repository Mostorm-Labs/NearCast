#pragma once

#include "presentation/PresentationTypes.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace nearcast::presentation {

enum class AudioPolicy {
    SingleFocus,
    MixPresented,
};

struct AudioSessionState {
    SessionKey session;
    bool presented = false;
    bool ready = false;
    bool selected = false;
};

struct AudioPlatformCapability {
    std::uint32_t maximumAudibleSessions = 0;
};

struct EffectiveAudioSet {
    std::vector<SessionKey> audibleSessions;
};

class AudioMixPolicy {
public:
    static EffectiveAudioSet Evaluate(
        AudioPolicy policy,
        const std::vector<AudioSessionState>& sessions,
        const std::optional<SessionKey>& focus,
        AudioPlatformCapability platformCapability);
};

} // namespace nearcast::presentation
