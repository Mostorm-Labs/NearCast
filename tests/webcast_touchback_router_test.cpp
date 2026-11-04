#include "webcast/WebCastTouchbackRouter.h"
#include <iostream>
#include <stdexcept>

using namespace nearcast::webcast;
using nearcast::presentation::PresentationControlTarget;
using nearcast::presentation::SessionKey;
static void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

int main() {try {
    WebCastTouchbackRouter router;
    const PeerKey a{"a", 1};
    const PresentationControlTarget target{{"session-a", 3}, 0, 7, 2};
    check(router.Bind(a, target, 9), "binding accepted");
    check(router.State(a) == TouchbackStreamState::Bound, "BIND only fences the target");
    TouchbackFrame first; first.kind = TouchbackFrameKind::Batch; first.streamId = 1; first.epoch = 9; first.sequence = 0;
    first.records.push_back({1, TouchbackPhase::Down, 1, 10, 20, 0, 0, 0});
    check(router.Accept(a, first) == TouchbackResult::Stale, "batch before input.openStream is rejected");
    check(router.BeginOpen(a, "open-1", "touch"), "receiver starts input.openStream");
    check(router.State(a) == TouchbackStreamState::Opening, "open request enters negotiating state");
    check(router.AcceptOpen(a, "open-1", 1, 9, 0, 0, "touch", "1"), "matching open result activates stream");
    check(router.State(a) == TouchbackStreamState::Active, "matching open result enters active state");
    check(router.Accept(a, first) == TouchbackResult::Accepted, "first sequence accepted");
    check(router.Accept(a, first) == TouchbackResult::Applied, "duplicate sequence is idempotent");
    TouchbackFrame gap = first; gap.sequence = 4;
    check(router.Accept(a, gap) == TouchbackResult::InvalidState, "gap requests reset state");
    check(router.Accept(a, first) == TouchbackResult::Applied, "duplicate packet remains idempotent while reset is pending");
    auto reset = router.BuildReset(a, 2); check(reset.has_value() && reset->kind == TouchbackFrameKind::Reset, "reset is emitted for current binding");
    check(router.Accept(a, first) == TouchbackResult::Stale, "old epoch remains fenced after reset");
    TouchbackFrame remoteReset; remoteReset.kind = TouchbackFrameKind::Reset; remoteReset.streamId = 1; remoteReset.epoch = 11; remoteReset.sequence = 0;
    check(router.Accept(a, remoteReset) == TouchbackResult::Applied, "remote reset is accepted and re-arms sequence");
    TouchbackFrame capability; capability.kind = TouchbackFrameKind::Capability; capability.streamId = 1; capability.epoch = 11;
    check(router.Accept(a, capability) == TouchbackResult::Applied, "control frames do not look like data faults");
    TouchbackFrame stale = first; stale.epoch = 8;
    check(router.Accept(a, stale) == TouchbackResult::Stale, "old epoch is fenced");
    router.Fence(a); check(router.Accept(a, first) == TouchbackResult::Stale, "fenced peer cannot submit");
    const PeerKey b{"b", 1}; check(router.Bind(b, {{"session-b", 4}, 0, 1, 2}, 1), "second binding accepted");
    check(router.Accept(b, first) == TouchbackResult::Stale, "different epoch stays isolated");
    const PresentationControlTarget outputTarget{{"session-output", 1}, 2, 1, 1};
    const PeerKey outputPeer{"output", 1};check(router.Bind(outputPeer,outputTarget,1),"outgoing binding accepted");
    check(router.BeginOpen(outputPeer, "output-open", "touch"), "outgoing stream open starts");
    check(router.AcceptOpen(outputPeer, "output-open", 3, 1, 0, 0, "touch", "1"), "outgoing stream becomes active");
    TouchbackFrame output;output.records={{42,TouchbackPhase::Down,0,100,200,0,0,0}};
    check(router.PrepareOutgoing(outputTarget,output)->sequence==0,"first outgoing contact starts sequence zero");
    output.records[0].phase=TouchbackPhase::Up;
    check(router.PrepareOutgoing(outputTarget,output)->sequence==1,"outgoing records advance the peer sequence");
    TouchbackFrame resetFromSender;resetFromSender.kind=TouchbackFrameKind::Reset;resetFromSender.streamId=3;resetFromSender.epoch=2;
    check(router.Accept(outputPeer,resetFromSender)==TouchbackResult::Applied,"sender recovery changes the current epoch");
    output.records[0].phase=TouchbackPhase::Down;
    const auto afterReset=router.PrepareOutgoing(outputTarget,output);
    check(afterReset&&afterReset->epoch==2&&afterReset->sequence==0,"sender-requested reset restarts outgoing sequence with the new epoch");
    check(router.BeginClose(outputPeer, "close-1"), "receiver closes the active input stream");
    check(router.State(outputPeer) == TouchbackStreamState::Closing, "close fences new batches");
    check(!router.PrepareOutgoing(outputTarget, output), "closing stream cannot emit input");
    check(router.AcceptClose(outputPeer, "close-1", 2), "matching close result completes close");
    check(router.State(outputPeer) == TouchbackStreamState::Bound, "closed stream returns to fenced binding");
    return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
