#include "webcast/WebCastTouchbackRouter.h"
#include <stdexcept>

using namespace nearcast::webcast;
using nearcast::presentation::PresentationControlTarget;
using nearcast::presentation::SessionKey;
static void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

int main() {
    WebCastTouchbackRouter router;
    const PeerKey a{"a", 1};
    const PresentationControlTarget target{{"session-a", 3}, 0, 7, 2};
    check(router.Bind(a, target, 9), "binding accepted");
    TouchbackFrame first; first.kind = TouchbackFrameKind::Batch; first.epoch = 9; first.sequence = 0;
    first.records.push_back({1, TouchbackPhase::Down, 1, 10, 20, 0, 0, 0});
    check(router.Accept(a, first) == TouchbackResult::Accepted, "first sequence accepted");
    check(router.Accept(a, first) == TouchbackResult::Applied, "duplicate sequence is idempotent");
    TouchbackFrame gap = first; gap.sequence = 4;
    check(router.Accept(a, gap) == TouchbackResult::InvalidState, "gap requests reset state");
    check(router.Accept(a, first) == TouchbackResult::Busy, "normal data is gated while reset is pending");
    auto reset = router.BuildReset(a, 2); check(reset.has_value() && reset->kind == TouchbackFrameKind::Reset, "reset is emitted for current binding");
    TouchbackFrame ack; ack.kind = TouchbackFrameKind::ResetAck; ack.epoch = reset->epoch;
    check(router.Accept(a, ack) == TouchbackResult::Applied, "reset ack reopens stream");
    TouchbackFrame remoteReset; remoteReset.kind = TouchbackFrameKind::Reset; remoteReset.epoch = 11; remoteReset.sequence = 0;
    check(router.Accept(a, remoteReset) == TouchbackResult::Applied, "remote reset is accepted and re-arms sequence");
    TouchbackFrame capability; capability.kind = TouchbackFrameKind::Capability; capability.epoch = 11;
    check(router.Accept(a, capability) == TouchbackResult::Applied, "control frames do not look like data faults");
    TouchbackFrame stale = first; stale.epoch = 8;
    check(router.Accept(a, stale) == TouchbackResult::Stale, "old epoch is fenced");
    router.Fence(a); check(router.Accept(a, first) == TouchbackResult::Stale, "fenced peer cannot submit");
    const PeerKey b{"b", 1}; check(router.Bind(b, {{"session-b", 4}, 0, 1, 2}, 1), "second binding accepted");
    check(router.Accept(b, first) == TouchbackResult::Stale, "different epoch stays isolated");
    return 0;
}
