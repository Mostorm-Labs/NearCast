#include "presentation/HidCapacityOneSessionCoordinator.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace nearcast::presentation;

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

ReceiverFence receiver(std::uint64_t generation,
                       std::uint64_t serial = 1,
                       std::uint64_t handoff = 1)
{
    return ReceiverFence{generation, serial, handoff};
}

SessionKey openPriming(HidCapacityOneSessionCoordinator& coordinator,
                       const std::string& id,
                       std::uint64_t receiverGeneration = 1)
{
    const auto key = coordinator.OpenSession(
        ReceiverBinding{"hid", "axent", id, receiverGeneration, id});
    require(key.has_value(), "an independent HID receiver projection must open");
    require(coordinator.MarkReceiverOpen(*key, receiver(receiverGeneration)),
            "the current receiver fence must publish Open");
    require(coordinator.MarkPriming(*key, receiver(receiverGeneration), 1, 1),
            "the current track and pipeline fences must enter Priming");
    return *key;
}

void makeReady(HidCapacityOneSessionCoordinator& coordinator,
               const SessionKey& key,
               std::uint64_t receiverGeneration,
               std::uint64_t targetNs)
{
    require(coordinator.SubmitIngress(
                key, receiver(receiverGeneration), 1, 1, 64) ==
                SessionIngressStatus::Submitted,
            "a current session must accept its own bounded ingress");
    require(coordinator.QueueMediaReady(
                key, receiver(receiverGeneration), 1, 1, targetNs),
            "only a current primed session with media may become MediaReady");
}

std::vector<std::string> commitOrder(
    const std::vector<PresentationControlEvent>& events)
{
    std::vector<std::string> result;
    for (const auto& event : events) {
        if (event.kind == PresentationControlEventKind::SlotBindingCommit) {
            result.push_back(event.candidate.id);
        }
    }
    return result;
}

void testMediaReadyOnlyCutoverAndRetentionOrdering()
{
    HidCapacityOneSessionCoordinator coordinator(1, 2, 128);
    const auto sessionA = openPriming(coordinator, "session-a");
    const auto sessionB = openPriming(coordinator, "session-b");

    require(!coordinator.PresentedSession().has_value(),
            "receiver presence/open/priming must not admit a presentation");
    makeReady(coordinator, sessionA, 1, 1'000);
    require(coordinator.DrainMediaReady().empty() &&
                coordinator.PresentedSession() == sessionA,
            "the first MediaReady session must commit the one free slot");

    const auto aSlot = coordinator.Slot();
    require(aSlot.occupant == sessionA,
            "session A must remain the committed occupant while B is only priming");
    makeReady(coordinator, sessionB, 1, 2'000);
    const auto retention = coordinator.DrainMediaReady();
    require(retention.size() == 1 && retention.front().session == sessionA &&
                retention.front().action == RetentionAction::Disconnect &&
                coordinator.PresentedSession() == sessionB,
            "a MediaReady B must replace A and request default Disconnect retention");
    require(retention.front().afterBindingGeneration ==
                coordinator.Slot().bindingGeneration,
            "retention must be bound to the post-commit slot generation");

    const auto events = coordinator.Events();
    std::size_t commit = events.size();
    std::size_t detach = events.size();
    std::size_t retained = events.size();
    for (std::size_t index = 0; index < events.size(); ++index) {
        if (events[index].candidate == sessionB &&
            events[index].kind == PresentationControlEventKind::SlotBindingCommit) {
            commit = index;
        }
        if (events[index].victim == sessionA &&
            events[index].kind == PresentationControlEventKind::VictimBranchesRemoved) {
            detach = index;
        }
        if (events[index].victim == sessionA &&
            events[index].kind == PresentationControlEventKind::VictimRetentionAction) {
            retained = index;
        }
    }
    require(commit < detach && detach < retained,
            "structured evidence must prove commit before detach before retention");
}

void testPreCommitFailurePreservesVictim()
{
    HidCapacityOneSessionCoordinator coordinator(
        1, 2, 128,
        [](const SessionKey& candidate) { return candidate.id != "session-b"; });
    const auto sessionA = openPriming(coordinator, "session-a");
    makeReady(coordinator, sessionA, 1, 1'000);
    coordinator.DrainMediaReady();
    const auto before = coordinator.Slot();

    const auto sessionB = openPriming(coordinator, "session-b");
    makeReady(coordinator, sessionB, 1, 2'000);
    const auto retention = coordinator.DrainMediaReady();
    require(retention.empty() && coordinator.Slot() == before &&
                coordinator.PresentedSession() == sessionA,
            "a pre-commit candidate failure must preserve victim and binding generation");
    require(coordinator.Snapshot(sessionB)->eligibility ==
                PresentationEligibility::NotPresented,
            "the failed candidate must leave MediaReady without becoming presented");
}

std::vector<std::string> simultaneousReadyOrder(bool reverseCallbacks)
{
    HidCapacityOneSessionCoordinator coordinator(1, 2, 128);
    const auto sessionA = openPriming(coordinator, "session-a");
    makeReady(coordinator, sessionA, 1, 1'000);
    coordinator.DrainMediaReady();
    const auto sessionB = openPriming(coordinator, "session-b");
    const auto sessionC = openPriming(coordinator, "session-c");
    if (reverseCallbacks) {
        makeReady(coordinator, sessionC, 1, 2'000);
        makeReady(coordinator, sessionB, 1, 2'000);
    } else {
        makeReady(coordinator, sessionB, 1, 2'000);
        makeReady(coordinator, sessionC, 1, 2'000);
    }
    coordinator.DrainMediaReady();
    const auto order = commitOrder(coordinator.Events());
    require(coordinator.PresentedSession() == sessionC,
            "stable presentation-control ordering must choose the same final occupant");
    return order;
}

void testSimultaneousReadyIsIndependentOfCallbackOrder()
{
    const auto forward = simultaneousReadyOrder(false);
    const auto reverse = simultaneousReadyOrder(true);
    require(forward == reverse && forward.size() == 3 &&
                forward[0] == "session-a" && forward[1] == "session-b" &&
                forward[2] == "session-c",
            "equal-target candidates must commit by stable SessionKey order, not callback race");
}

void testScopedFencesAndPerSessionBackpressure()
{
    HidCapacityOneSessionCoordinator coordinator(1, 1, 64);
    const auto sessionA = openPriming(coordinator, "session-a", 4);
    const auto sessionB = openPriming(coordinator, "session-b", 9);

    require(coordinator.SubmitIngress(sessionA, receiver(4), 1, 1, 64) ==
                SessionIngressStatus::Submitted &&
                coordinator.SubmitIngress(sessionA, receiver(4), 1, 1, 1) ==
                SessionIngressStatus::WouldBlock,
            "one session ingress must be independently bounded");
    require(coordinator.SubmitIngress(sessionB, receiver(9), 1, 1, 64) ==
                SessionIngressStatus::Submitted,
            "a full A queue must not block B ingress");
    require(coordinator.SubmitIngress(sessionA, receiver(5), 1, 1, 1) ==
                SessionIngressStatus::Stale &&
                coordinator.SubmitIngress(sessionB, receiver(9), 2, 1, 1) ==
                SessionIngressStatus::Stale,
            "receiver-local and track fences must reject only their stale callbacks");
    require(coordinator.DrainIngress(sessionA, 1) == 1 &&
                coordinator.Snapshot(sessionB)->queuedBuffers == 1,
            "draining A must not mutate B queue or generation state");

    require(coordinator.AdvanceReceiverFence(
                sessionA, receiver(4), receiver(5, 2, 1)),
            "the current A receiver may advance only its local fence");
    require(coordinator.SubmitIngress(sessionB, receiver(9), 1, 1, 1) ==
                SessionIngressStatus::WouldBlock,
            "advancing A's receiver fence must leave B current and independently full");
}

void testReceiverLocalCloseDoesNotInvalidatePeer()
{
    HidCapacityOneSessionCoordinator coordinator(1, 2, 128);
    const auto sessionA = openPriming(coordinator, "session-a", 4);
    const auto sessionB = openPriming(coordinator, "session-b", 9);
    makeReady(coordinator, sessionB, 9, 1'000);
    coordinator.DrainMediaReady();

    require(coordinator.CloseSession(sessionA, receiver(4)) &&
                coordinator.Snapshot(sessionA)->receiverState ==
                    ReceiverSessionState::Closed &&
                coordinator.PresentedSession() == sessionB,
            "closing A must preserve the independently presented B session");
    require(!coordinator.CloseSession(sessionB, receiver(10)) &&
                coordinator.SubmitIngress(sessionB, receiver(9), 1, 1, 32) ==
                    SessionIngressStatus::Submitted,
            "a stale A-or-B close fence must not invalidate the current peer");
}

void testPresentedSessionCanReprimeTrackWithoutRebindingSlot()
{
    HidCapacityOneSessionCoordinator coordinator(1, 2, 128);
    const auto sessionA = openPriming(coordinator, "session-a");
    makeReady(coordinator, sessionA, 1, 1'000);
    coordinator.DrainMediaReady();
    const auto bindingBefore = coordinator.Slot().bindingGeneration;

    require(coordinator.MarkPriming(sessionA, receiver(1), 2, 1) &&
                coordinator.SubmitIngress(sessionA, receiver(1), 2, 1, 64) ==
                    SessionIngressStatus::Submitted &&
                coordinator.QueueMediaReady(sessionA, receiver(1), 2, 1, 2'000) &&
                coordinator.DrainMediaReady().empty() &&
                coordinator.PresentedSession() == sessionA &&
                coordinator.Slot().bindingGeneration == bindingBefore &&
                coordinator.Snapshot(sessionA)->eligibility ==
                    PresentationEligibility::Presented,
            "a presented session track replacement must re-prime without replacing its own slot");
}

void testSharedPipelineEpochRebindPreservesSlotsAndFencesOldIngress()
{
    HidCapacityOneSessionCoordinator coordinator(2, 2, 128);
    const auto sessionA = openPriming(coordinator, "session-a");
    const auto sessionB = openPriming(coordinator, "session-b");
    makeReady(coordinator, sessionA, 1, 1'000);
    coordinator.DrainMediaReady();
    makeReady(coordinator, sessionB, 1, 2'000);
    coordinator.DrainMediaReady();
    const auto slotsBefore = coordinator.Slots();

    require(!coordinator.RebindPipelineEpoch(sessionA, receiver(2), 1, 1, 2) &&
                !coordinator.RebindPipelineEpoch(sessionA, receiver(1), 2, 1, 2),
            "a stale receiver or track must not rebind the pipeline epoch");
    require(coordinator.RebindPipelineEpoch(sessionA, receiver(1), 1, 1, 2) &&
                coordinator.RebindPipelineEpoch(sessionB, receiver(1), 1, 1, 2) &&
                coordinator.Slots() == slotsBefore &&
                coordinator.PresentedSessions().size() == 2,
            "shared pipeline recovery must preserve both committed slots");
    require(coordinator.SubmitIngress(sessionA, receiver(1), 1, 1, 16) ==
                SessionIngressStatus::Stale &&
                coordinator.SubmitIngress(sessionA, receiver(1), 1, 2, 16) ==
                    SessionIngressStatus::Submitted &&
                coordinator.SubmitIngress(sessionB, receiver(1), 1, 2, 16) ==
                    SessionIngressStatus::Submitted,
            "old pipeline ingress must be fenced while both reattached sessions resume");
}

void testCapacityTwoPreservesStableSlotsAndReusesFifoVictimSlot()
{
    HidCapacityOneSessionCoordinator coordinator(2, 2, 128);
    const auto sessionA = openPriming(coordinator, "session-a");
    const auto sessionB = openPriming(coordinator, "session-b");
    const auto sessionC = openPriming(coordinator, "session-c");

    makeReady(coordinator, sessionA, 1, 1'000);
    require(coordinator.DrainMediaReady().empty(),
            "the first capacity-two admission must not retain a victim");
    makeReady(coordinator, sessionB, 1, 2'000);
    require(coordinator.DrainMediaReady().empty(),
            "the second capacity-two admission must fill the free slot");

    const auto occupantsBefore = coordinator.PresentedSessions();
    const auto slotsBefore = coordinator.Slots();
    require(occupantsBefore.size() == 2 && occupantsBefore[0] == sessionA &&
                occupantsBefore[1] == sessionB && slotsBefore.size() == 2 &&
                slotsBefore[0].occupant == sessionA &&
                slotsBefore[1].occupant == sessionB,
            "capacity two must publish both committed occupants in stable slot order");
    const auto aSlotId = slotsBefore[0].slotId;
    const auto bSlotBefore = slotsBefore[1];

    makeReady(coordinator, sessionC, 1, 3'000);
    const auto retention = coordinator.DrainMediaReady();
    const auto occupantsAfter = coordinator.PresentedSessions();
    const auto slotsAfter = coordinator.Slots();
    require(retention.size() == 1 && retention.front().session == sessionA &&
                occupantsAfter.size() == 2 && occupantsAfter[0] == sessionC &&
                occupantsAfter[1] == sessionB,
            "the third ready session must evict the FIFO presentation victim only");
    require(slotsAfter[0].slotId == aSlotId &&
                slotsAfter[0].occupant == sessionC &&
                slotsAfter[1] == bSlotBefore,
            "replacement must reuse the exact victim slot without rebinding its peer");
}

void testProtectedAdmission()
{
    HidCapacityOneSessionCoordinator one(1, 2, 128);
    const auto a = openPriming(one, "a");
    const auto b = openPriming(one, "b");
    makeReady(one, a, 1, 1000);
    one.DrainMediaReady();
    const auto original = one.Slot();
    makeReady(one, b, 1, 2000);
    const auto rejected = one.DrainMediaReady({a});
    require(rejected.size() == 1 && rejected.front().session == b &&
                rejected.front().afterBindingGeneration == 0 && one.Slot() == original &&
                one.Snapshot(b)->eligibility == PresentationEligibility::NotPresented,
            "a full protected receiver retires only the uncommitted candidate");
    require(one.DrainMediaReady().empty() && one.Slot() == original &&
                commitOrder(one.Events()) == std::vector<std::string>{"a"},
            "releasing input does not admit an old rejected candidate");
    const auto c = openPriming(one, "c");
    makeReady(one, c, 1, 3000);
    require(one.DrainMediaReady({SessionKey{a.id,a.generation+1}}).size() == 1 && one.PresentedSession() == c,
            "a stale generation cannot block normal replacement");

    HidCapacityOneSessionCoordinator two(2, 2, 128);
    const auto main = openPriming(two, "controlled");
    const auto side = openPriming(two, "preview");
    const auto incoming = openPriming(two, "incoming");
    makeReady(two, main, 1, 1000);makeReady(two, side, 1, 2000);
    two.DrainMediaReady();
    const auto first = two.Slots().front();
    makeReady(two, incoming, 1, 3000);
    const auto replaced = two.DrainMediaReady({main});
    require(replaced.size() == 1 && replaced.front().session == side &&
                two.Slots().front() == first && two.Slots().back().occupant == incoming,
            "FIFO skips exact protected occupants and uses the oldest available preview");
}

} // namespace

int main()
{
    testMediaReadyOnlyCutoverAndRetentionOrdering();
    testPreCommitFailurePreservesVictim();
    testSimultaneousReadyIsIndependentOfCallbackOrder();
    testScopedFencesAndPerSessionBackpressure();
    testReceiverLocalCloseDoesNotInvalidatePeer();
    testPresentedSessionCanReprimeTrackWithoutRebindingSlot();
    testSharedPipelineEpochRebindPreservesSlotsAndFencesOldIngress();
    testCapacityTwoPreservesStableSlotsAndReusesFifoVictimSlot();
    testProtectedAdmission();
    std::cout << "Concurrent HID capacity-one tests passed\n";
    return 0;
}
