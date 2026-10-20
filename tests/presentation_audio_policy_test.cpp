#include "presentation/AudioMixPolicy.h"
#include "presentation/AudioPolicyEngine.h"
#include <cstdlib>
#include <iostream>

using namespace nearcast::presentation;
void require(bool value, const char* message) {
    if (!value) { std::cerr << message << '\n'; std::exit(1); }
}
int main() {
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
    require(ParseAudioControlMode("automatic")==AudioControlMode::Automatic && !ParseAudioControlMode("auto") &&
        ParseAudioMixMode("mix")==AudioMixMode::Mix && !ParseAudioMixMode("unknown"),"strict mode parsing");
    std::cout << "Presentation audio policy tests passed\n";
}
