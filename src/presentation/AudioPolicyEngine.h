#pragma once

#include "presentation/AudioMixPolicy.h"
#include <string_view>

namespace nearcast::presentation {
enum class AudioControlMode { Automatic, Manual };
enum class AudioMixMode { Exclusive, Mix };
const char* AudioControlModeName(AudioControlMode mode);
const char* AudioMixModeName(AudioMixMode mode);
std::optional<AudioControlMode> ParseAudioControlMode(std::string_view value);
std::optional<AudioMixMode> ParseAudioMixMode(std::string_view value);

// Intent only. The runtime serializes this state with presentation lifecycle;
// readiness/output observations must never be interpreted as new admissions.
class AudioPolicyEngine {
public:
    explicit AudioPolicyEngine(AudioControlMode control = AudioControlMode::Automatic,
                               AudioMixMode mix = AudioMixMode::Exclusive);
    void ReconcilePresented(const std::vector<SessionKey>& presented,
                            const std::vector<SessionKey>& admissionsInOrder = {},
                            const std::vector<SessionKey>& committedNewBindings = {});
    bool SetControlMode(AudioControlMode mode);
    bool SetMixMode(AudioMixMode mode);
    bool SetSessionEnabled(const SessionKey& session, bool enabled);
    void FollowPrimary(const std::optional<SessionKey>& primary);
    void SetMasterMuted(bool muted) { masterMuted_=muted; }
    bool MasterMuted() const { return masterMuted_; }
    AudioControlMode ControlMode() const { return control_; }
    AudioMixMode MixMode() const { return mix_; }
    std::optional<SessionKey> Focus() const;
    std::vector<SessionKey> EnabledSessions() const;
    EffectiveAudioSet Evaluate(std::vector<AudioSessionState> states,
                              AudioPlatformCapability capability) const;
private:
    struct Entry {
        SessionKey session;
        // A route can suppress this source without changing the user's choice.
        std::optional<bool> userEnabled;
        bool enabled=false;
        std::uint64_t enabledOrder=0;
    };
    void Select(Entry& entry);
    void SelectLatestUnmuted();
    void ApplyExclusiveFollow();
    std::vector<Entry> entries_; // Admission order, independent of physical slot.
    std::uint64_t nextOrder_=0;
    AudioControlMode control_;
    AudioMixMode mix_;
    std::optional<SessionKey> primary_;
    bool masterMuted_=false;
};
} // namespace nearcast::presentation
