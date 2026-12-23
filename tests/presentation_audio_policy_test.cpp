#include "presentation/AudioMixPolicy.h"
#include "presentation/AudioPolicyEngine.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>

using namespace nearcast::presentation;
void require(bool value, const char* message) {
    if (!value) { std::cerr << message << '\n'; std::exit(1); }
}
void verifyPrimarySwitches(AudioControlMode control, AudioMixMode mix) {
    const SessionKey a{"A",1}, b{"B",1}, replacement{"A",2};
    const std::vector<AudioSessionState> ready{{a,true,true},{b,true,true},{replacement,true,true}};
    AudioPolicyEngine policy(control,mix);
    policy.ReconcilePresented({a});
    policy.FollowPrimary(a);
    const bool automatic=control==AudioControlMode::Automatic;
    const bool mixed=mix==AudioMixMode::Mix;
    const auto checkOutput=[&](const std::vector<SessionKey>& expected) {
        require(policy.EnabledSessions()==expected,"toolbar selection must follow the session choice and route");
        const auto output=policy.Evaluate(ready,{2});
        require(output.audibleSessions.size()==expected.size(),"ready branches match the selected count");
        for(const auto& key:expected)
            require(std::find(output.audibleSessions.begin(),output.audibleSessions.end(),key)!=output.audibleSessions.end(),
                "only selected sessions may sound");
    };
    checkOutput(automatic?std::vector<SessionKey>{a}:std::vector<SessionKey>{});
    require(policy.SetSessionEnabled(a,true),"enable first primary");
    policy.ReconcilePresented({a,b},{b},{b});
    if(!mixed){
        checkOutput({a});
        require(!policy.SetSessionEnabled(b,true),"locked preview cannot take exclusive audio");
    }
    policy.FollowPrimary(b);
    std::vector<SessionKey> initial;
    if(mixed)initial.push_back(a);
    if(automatic)initial.push_back(b);
    checkOutput(initial);
    require(policy.SetSessionEnabled(b,true),"enable second primary");
    for(int i=0;i<2;++i){
        policy.FollowPrimary(a);
        if(mixed)checkOutput({a,b});else checkOutput({a});
        require(policy.SetSessionEnabled(a,false),"mute first source");
        policy.FollowPrimary(b);
        checkOutput({b});
        policy.ReconcilePresented({b,a});
        policy.FollowPrimary(a);
        if(mixed)checkOutput({b});else checkOutput({});
        require(policy.SetSessionEnabled(a,true),"explicitly restore audio");
    }
    require(policy.SetSessionEnabled(a,false),"mute old generation");
    policy.ReconcilePresented({b,replacement},{replacement},{replacement});
    policy.FollowPrimary(replacement);
    require(!policy.SetSessionEnabled(a,true),"a stale action cannot enable the replacement");
    std::vector<SessionKey> fresh;
    if(mixed)fresh.push_back(b);
    if(automatic)fresh.push_back(replacement);
    checkOutput(fresh);
}
int main() {
    for(auto control:{AudioControlMode::Manual,AudioControlMode::Automatic})
        for(auto mix:{AudioMixMode::Exclusive,AudioMixMode::Mix})verifyPrimarySwitches(control,mix);
    const SessionKey a{"A",1}, b{"B",1};
    // Break caught: treating a multi-input mix request as SingleFocus/silence.
    const auto mixed=AudioMixPolicy::Evaluate(AudioPolicy::MixPresented,
        {{a,true,true,true},{b,true,true,true}}, b, {16});
    require(mixed.audibleSessions==std::vector<SessionKey>{a,b},
        "mix must retain both independently selected ready sessions");
    require(AudioMixPolicy::Evaluate(AudioPolicy::MixPresented,{{a,true,true,true},{a,true,true,true},{b,true,false,true}},a,{16}).audibleSessions==std::vector<SessionKey>{a},"mix deduplicates and excludes unready tracks");
    require(AudioMixPolicy::Evaluate(AudioPolicy::MixPresented,{{a,false,true,true},{b,true,true,false}},a,{16}).audibleSessions.empty(),"mix never enables unpresented or unselected input");
    require(AudioMixPolicy::Evaluate(AudioPolicy::MixPresented,{{a,true,true,true}},a,{0}).audibleSessions.empty(),"unavailable platform remains silent");
    const SessionKey c{"C",1};
    const std::vector<AudioSessionState> ready{{a,true,true,true},{b,true,true,true},{c,true,true,true}};
    AudioPolicyEngine engine;
    engine.ReconcilePresented({a});
    engine.ReconcilePresented({a,b});
    require(engine.Evaluate(ready,{16}).audibleSessions==std::vector<SessionKey>{b},"automatic exclusive newest admission wins");
    engine.ReconcilePresented({b,a}); // Slot order changes, not a new admission.
    require(engine.Focus()==b,"layout order must not steal focus");
    require(engine.SetSessionEnabled(b,false),"disable current selection");
    engine.ReconcilePresented({a,b});
    require(engine.Evaluate(ready,{16}).audibleSessions.empty(),"poll must not undo explicit mute");
    require(engine.SetSessionEnabled(b,true),"enable B");
    engine.ReconcilePresented({a});
    require(engine.Focus()==a,"automatic exclusive departure falls back to latest survivor");
    engine.ReconcilePresented({a,b});
    require(engine.Evaluate({{a,true,true,true},{b,true,false,true}},{16}).audibleSessions.empty(),"new video-only selection does not fall back to old sound");
    require(engine.SetControlMode(AudioControlMode::Manual),"enter manual");
    require(engine.EnabledSessions().empty(),"manual mode reset mutes all current inputs");
    engine.ReconcilePresented({a,b,c});
    require(engine.EnabledSessions().empty(),"manual new presentation remains muted");
    require(engine.SetSessionEnabled(a,true)&&engine.SetSessionEnabled(b,true),"manual exclusive enables");
    require(engine.EnabledSessions()==std::vector<SessionKey>{b},"manual exclusive enable replaces peer");
    engine.SetMixMode(AudioMixMode::Mix);
    require(engine.EnabledSessions()==std::vector<SessionKey>{b},"mix switch must not resurrect muted A");
    engine.SetSessionEnabled(a,true);
    require(engine.Evaluate(ready,{16}).audibleSessions==std::vector<SessionKey>({a,b}),"manual mix outputs selected set only");
    require(engine.Evaluate(ready,{1}).audibleSessions.size()==1,"platform bound still applies to mix");
    engine.SetControlMode(AudioControlMode::Manual);
    require(engine.EnabledSessions().size()==2,"same mode is idempotent");
    engine.SetMixMode(AudioMixMode::Exclusive);
    require(engine.EnabledSessions()==std::vector<SessionKey>{a},"exclusive keeps most recently enabled, not highest slot");
    engine.ReconcilePresented({b,c});
    require(engine.EnabledSessions().empty(),"manual departure never turns a peer on");
    engine.SetMixMode(AudioMixMode::Mix);
    engine.SetControlMode(AudioControlMode::Automatic);
    require(engine.EnabledSessions()==std::vector<SessionKey>({b,c}),"automatic mix mode reset enables presented inputs");
    engine.ReconcilePresented({a,b,c});
    require(engine.EnabledSessions()==std::vector<SessionKey>({b,c,a}),"automatic mix retains existing enabled inputs on new admission");
    require(!engine.SetSessionEnabled({"A",2},true),"stale generation rejected");
    engine.SetControlMode(AudioControlMode::Manual);
    engine.SetSessionEnabled(a,true);
    engine.ReconcilePresented({b,c});
    engine.ReconcilePresented({a,b,c});
    require(engine.EnabledSessions().empty(),"manual re-presentation does not inherit old enable");
    require(!engine.SetControlMode(static_cast<AudioControlMode>(99))&&!engine.SetMixMode(static_cast<AudioMixMode>(99)),"invalid settings rejected without state change");
    AudioPolicyEngine batch;
    batch.ReconcilePresented({a,b},{b,a});
    require(batch.Focus()==a,"batched admissions follow commit order, not physical slot order");
    batch.ReconcilePresented({a,b},{b});
    require(batch.Focus()==a,"a recovery activation of an already-presented peer does not steal audio");
    require(batch.SetSessionEnabled(b,false),"explicitly mute the survivor");
    batch.ReconcilePresented({b});
    require(!batch.Focus(),"automatic departure fallback cannot undo a user mute");
    batch.SetControlMode(AudioControlMode::Manual);
    batch.SetControlMode(AudioControlMode::Automatic);
    require(!batch.Focus(),"switching defaults cannot undo a user mute");
    batch.ReconcilePresented({b},{b},{b});
    require(batch.Focus()==b,"new automatic admission does not inherit the old binding mute");
    AudioPolicyEngine switching(AudioControlMode::Manual,AudioMixMode::Mix);
    switching.ReconcilePresented({a,b});
    switching.FollowPrimary(a);
    switching.SetSessionEnabled(b,true);
    switching.SetMixMode(AudioMixMode::Exclusive);
    require(switching.EnabledSessions().empty(),"exclusive follow cannot display a selected peer behind a silent primary");
    switching.SetControlMode(AudioControlMode::Automatic);
    require(switching.Focus()==a,"automatic defaults respect the current exclusive route");
    require(ParseAudioControlMode("automatic")==AudioControlMode::Automatic && !ParseAudioControlMode("auto") &&
        ParseAudioMixMode("mix")==AudioMixMode::Mix && !ParseAudioMixMode("unknown"),"strict mode parsing");
    std::cout << "Presentation audio policy tests passed\n";
}
