#include "presentation/AudioPolicyEngine.h"
#include <algorithm>

namespace nearcast::presentation {
const char* AudioControlModeName(AudioControlMode value) {
    switch(value) {case AudioControlMode::Automatic:return "automatic";case AudioControlMode::Manual:return "manual";}
    return "invalid";
}
const char* AudioMixModeName(AudioMixMode value) {
    switch(value) {case AudioMixMode::Exclusive:return "exclusive";case AudioMixMode::Mix:return "mix";}
    return "invalid";
}
std::optional<AudioControlMode> ParseAudioControlMode(std::string_view value) {
    if(value=="automatic")return AudioControlMode::Automatic;
    if(value=="manual")return AudioControlMode::Manual;
    return std::nullopt;
}
std::optional<AudioMixMode> ParseAudioMixMode(std::string_view value) {
    if(value=="exclusive")return AudioMixMode::Exclusive;
    if(value=="mix")return AudioMixMode::Mix;
    return std::nullopt;
}
AudioPolicyEngine::AudioPolicyEngine(AudioControlMode control,AudioMixMode mix):control_(control),mix_(mix) {}
void AudioPolicyEngine::ReconcilePresented(const std::vector<SessionKey>& presented,
                                          const std::vector<SessionKey>& admissionsInOrder) {
    bool enabledDeparted=false;
    entries_.erase(std::remove_if(entries_.begin(),entries_.end(),[&](const Entry& entry){
        const bool gone=std::find(presented.begin(),presented.end(),entry.session)==presented.end();
        enabledDeparted=enabledDeparted||(gone&&entry.enabled);
        return gone;
    }),entries_.end());
    auto admissionOrder=admissionsInOrder;
    admissionOrder.insert(admissionOrder.end(),presented.begin(),presented.end());
    for(const auto& session:admissionOrder) {
        if(std::find(presented.begin(),presented.end(),session)==presented.end())continue;
        if(session.id.empty()||!session.generation||std::any_of(entries_.begin(),entries_.end(),[&](const Entry& entry){return entry.session==session;}))continue;
        entries_.push_back({session});
        if(control_==AudioControlMode::Automatic)SetSessionEnabled(session,true);
    }
    if(enabledDeparted&&control_==AudioControlMode::Automatic&&mix_==AudioMixMode::Exclusive&&
       !entries_.empty()&&!Focus())SetSessionEnabled(entries_.back().session,true);
}
bool AudioPolicyEngine::SetControlMode(AudioControlMode mode) {
    if(mode!=AudioControlMode::Automatic&&mode!=AudioControlMode::Manual)return false;
    if(mode==control_)return true;
    control_=mode;
    for(auto& entry:entries_)entry.enabled=false;
    if(mode==AudioControlMode::Automatic) {
        if(mix_==AudioMixMode::Mix)for(auto& entry:entries_){entry.enabled=true;entry.enabledOrder=++nextOrder_;}
        else if(!entries_.empty())SetSessionEnabled(entries_.back().session,true);
    }
    return true;
}
bool AudioPolicyEngine::SetMixMode(AudioMixMode mode) {
    if(mode!=AudioMixMode::Exclusive&&mode!=AudioMixMode::Mix)return false;
    if(mode==mix_)return true;
    const auto focus=Focus();mix_=mode;
    if(mode==AudioMixMode::Exclusive)for(auto& entry:entries_)entry.enabled=focus&&entry.session==*focus;
    return true;
}
bool AudioPolicyEngine::SetSessionEnabled(const SessionKey& session,bool enabled) {
    const auto found=std::find_if(entries_.begin(),entries_.end(),[&](const Entry& entry){return entry.session==session;});
    if(found==entries_.end())return false;
    if(enabled&&mix_==AudioMixMode::Exclusive)for(auto& entry:entries_)entry.enabled=false;
    found->enabled=enabled;
    if(enabled)found->enabledOrder=++nextOrder_;
    return true;
}
std::optional<SessionKey> AudioPolicyEngine::Focus() const {
    const Entry* newest=nullptr;
    for(const auto& entry:entries_)if(entry.enabled&&(!newest||entry.enabledOrder>newest->enabledOrder))newest=&entry;
    return newest?std::optional<SessionKey>{newest->session}:std::nullopt;
}
std::vector<SessionKey> AudioPolicyEngine::EnabledSessions() const {
    std::vector<SessionKey> result;
    for(const auto& entry:entries_)if(entry.enabled)result.push_back(entry.session);
    return result;
}
EffectiveAudioSet AudioPolicyEngine::Evaluate(std::vector<AudioSessionState> states,AudioPlatformCapability capability) const {
    const auto enabled=EnabledSessions();
    for(auto& state:states)state.selected=std::find(enabled.begin(),enabled.end(),state.session)!=enabled.end();
    return AudioMixPolicy::Evaluate(mix_==AudioMixMode::Exclusive?AudioPolicy::SingleFocus:AudioPolicy::MixPresented,states,Focus(),capability);
}
} // namespace nearcast::presentation
