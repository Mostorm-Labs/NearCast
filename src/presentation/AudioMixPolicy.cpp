#include "presentation/AudioMixPolicy.h"

#include <algorithm>

namespace nearcast::presentation {

EffectiveAudioSet AudioMixPolicy::Evaluate(
    AudioPolicy policy,
    const std::vector<AudioSessionState>& sessions,
    const std::optional<SessionKey>& focus,
    AudioPlatformCapability platformCapability)
{
    EffectiveAudioSet result;
    if (policy != AudioPolicy::SingleFocus || !focus ||
        platformCapability.maximumAudibleSessions == 0) {
        return result;
    }

    const auto found = std::find_if(sessions.begin(), sessions.end(),
        [&focus](const AudioSessionState& state) {
            return state.session == *focus && state.presented && state.ready &&
                state.selected;
        });
    if (found != sessions.end()) {
        result.audibleSessions.push_back(found->session);
    }
    return result;
}

} // namespace nearcast::presentation
