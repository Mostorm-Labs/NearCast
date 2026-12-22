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
void AudioPolicyEngine::Select(Entry& entry) {
    if(mix_==AudioMixMode::Exclusive)for(auto& peer:entries_)peer.enabled=false;
    entry.enabled=true;
    entry.enabledOrder=++nextOrder_;
}
void AudioPolicyEngine::SelectLatestUnmuted() {
    const auto latest=std::find_if(entries_.rbegin(),entries_.rend(),[](const Entry& entry){
        return entry.userEnabled!=false;
    });
    if(latest!=entries_.rend())Select(*latest);
}
void AudioPolicyEngine::ReconcilePresented(const std::vector<SessionKey>& presented,
                                          const std::vector<SessionKey>& admissionsInOrder,
                                          const std::vector<SessionKey>& committedNewBindings) {
    bool enabledDeparted=false;
    entries_.erase(std::remove_if(entries_.begin(),entries_.end(),[&](const Entry& entry){
        const bool gone=std::find(presented.begin(),presented.end(),entry.session)==presented.end()||
            std::find(committedNewBindings.begin(),committedNewBindings.end(),entry.session)!=committedNewBindings.end();
        enabledDeparted=enabledDeparted||(gone&&entry.enabled);
        return gone;
    }),entries_.end());
    auto admissionOrder=admissionsInOrder;
    admissionOrder.insert(admissionOrder.end(),presented.begin(),presented.end());
    for(const auto& session:admissionOrder) {
        if(std::find(presented.begin(),presented.end(),session)==presented.end())continue;
        if(session.id.empty()||!session.generation||std::any_of(entries_.begin(),entries_.end(),[&](const Entry& entry){return entry.session==session;}))continue;
        entries_.push_back({session});
        if(control_==AudioControlMode::Automatic&&(!primary_||mix_==AudioMixMode::Mix||session==*primary_))
            Select(entries_.back());
    }
    if(enabledDeparted&&control_==AudioControlMode::Automatic&&mix_==AudioMixMode::Exclusive&&
       !Focus())SelectLatestUnmuted();
}
bool AudioPolicyEngine::SetControlMode(AudioControlMode mode) {
    if(mode!=AudioControlMode::Automatic&&mode!=AudioControlMode::Manual)return false;
    if(mode==control_)return true;
    control_=mode;
    for(auto& entry:entries_){
        entry.enabled=false;
        if(entry.userEnabled==true)entry.userEnabled.reset();
    }
    if(mode==AudioControlMode::Automatic) {
        if(primary_&&mix_==AudioMixMode::Exclusive)ApplyExclusiveFollow();
        else if(mix_==AudioMixMode::Exclusive)SelectLatestUnmuted();
        else for(auto& entry:entries_)if(entry.userEnabled!=false)Select(entry);
    }
    return true;
}
bool AudioPolicyEngine::SetMixMode(AudioMixMode mode) {
    if(mode!=AudioMixMode::Exclusive&&mode!=AudioMixMode::Mix)return false;
    if(mode==mix_)return true;
    const auto focus=Focus();mix_=mode;
    if(mode==AudioMixMode::Exclusive){
        if(primary_)ApplyExclusiveFollow();
        else for(auto& entry:entries_)entry.enabled=focus&&entry.session==*focus;
    }
    return true;
}
bool AudioPolicyEngine::SetSessionEnabled(const SessionKey& session,bool enabled) {
    const auto found=std::find_if(entries_.begin(),entries_.end(),[&](const Entry& entry){return entry.session==session;});
    if(found==entries_.end())return false;
    if(enabled&&primary_&&mix_==AudioMixMode::Exclusive&&session!=*primary_)return false;
    found->userEnabled=enabled;
    if(enabled)Select(*found);
    else found->enabled=false;
    return true;
}
void AudioPolicyEngine::FollowPrimary(const std::optional<SessionKey>& primary) {
    primary_=primary;
    // Mix only changes gain weights in Evaluate. Exclusive follow temporarily
    // routes the primary if its choice (or the admission default) permits it.
    if(primary_&&mix_==AudioMixMode::Exclusive)ApplyExclusiveFollow();
}
void AudioPolicyEngine::ApplyExclusiveFollow() {
    for(auto& entry:entries_){
        const bool selected=entry.session==*primary_&&entry.userEnabled.value_or(control_==AudioControlMode::Automatic);
        if(selected&&!entry.enabled)entry.enabledOrder=++nextOrder_;
        entry.enabled=selected;
    }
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
    if(masterMuted_)return {};
    const auto enabled=EnabledSessions();
    for(auto& state:states)state.selected=std::find(enabled.begin(),enabled.end(),state.session)!=enabled.end();
    if(primary_)std::stable_partition(states.begin(),states.end(),[&](const auto& s){return s.session==*primary_;});
    auto result=AudioMixPolicy::Evaluate(mix_==AudioMixMode::Exclusive?AudioPolicy::SingleFocus:AudioPolicy::MixPresented,states,primary_?primary_:Focus(),capability);
    const auto& audible=result.audibleSessions;
    const bool main=primary_&&std::find(audible.begin(),audible.end(),*primary_)!=audible.end();
    const auto peers=audible.size()-(main?1:0);
    for(const auto& k:audible){
        if(primary_&&mix_==AudioMixMode::Mix)result.gains.push_back(k==*primary_?(peers?.84:1.0):.16/static_cast<double>(peers));
        else result.gains.push_back(1.0/static_cast<double>(audible.size()));
    }
    return result;
}
} // namespace nearcast::presentation
