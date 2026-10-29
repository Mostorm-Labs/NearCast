#pragma once
#include "control/UnifiedControlService.h"
#include <optional>

namespace nearcast::control {
// Reusable control-client state synchronizer. It never replays writes. An
// incomplete group, changed epoch or bounded-buffer overflow requires a fresh
// combined snapshot; partial groups are never exposed as a display model.
class UnifiedControlMirror final {
public:
    explicit UnifiedControlMirror(std::size_t maxEvents=1024,std::size_t maxBytes=4194304);
    void BeginSync();
    bool InstallSnapshot(ControlJson snapshot);
    bool Receive(UnifiedControlEvent event);
    bool NeedsSnapshot()const{return syncing_;}
    bool PoliciesAligned()const;
    const ControlJson& Model()const{return model_;}
private:
    bool Apply(const UnifiedControlEvent&);
    bool Fail();
    std::size_t maxEvents_,maxBytes_,bytes_=0;
    bool syncing_=true;
    ControlJson model_,parts_=ControlJson::array();
    std::vector<UnifiedControlEvent> buffer_;
    std::uint64_t sequence_=0,settingsSequence_=0,revision_=0,batch_=0;
    std::uint64_t partCount_=0,partRevision_=0;
};
} // namespace nearcast::control
