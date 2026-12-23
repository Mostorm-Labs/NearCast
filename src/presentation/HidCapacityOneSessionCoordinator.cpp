#include "presentation/HidCapacityOneSessionCoordinator.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace nearcast::presentation {

HidCapacityOneSessionCoordinator::HidCapacityOneSessionCoordinator(
    std::uint32_t presentationCapacity,
    std::size_t ingressBufferCapacity,
    std::size_t ingressByteCapacity,
    CandidatePreparation candidatePreparation)
    : presentationCapacity_(presentationCapacity),
      ingressBufferCapacity_(std::max<std::size_t>(1, ingressBufferCapacity)),
      ingressByteCapacity_(std::max<std::size_t>(1, ingressByteCapacity)),
      candidatePreparation_(std::move(candidatePreparation)),
      slots_(presentationCapacity)
{
    if (!candidatePreparation_) {
        candidatePreparation_ = [](const SessionKey&) { return true; };
    }
}

std::optional<SessionKey> HidCapacityOneSessionCoordinator::OpenSession(
    const ReceiverBinding& binding)
{
    if (binding.protocol.empty() || binding.providerInstanceId.empty() ||
        binding.receiverLocalSessionId.empty() || binding.receiverGeneration == 0) {
        return std::nullopt;
    }
    auto& nextGeneration = nextGenerationById_[binding.receiverLocalSessionId];
    if (nextGeneration == std::numeric_limits<std::uint64_t>::max()) {
        return std::nullopt;
    }
    const SessionKey key{binding.receiverLocalSessionId, ++nextGeneration};
    SessionState state;
    state.session = key;
    state.binding = binding;
    state.receiverFence = ReceiverFence{binding.receiverGeneration, 1, 1};
    sessions_.emplace(std::make_pair(key.id, key.generation), std::move(state));
    return key;
}

bool HidCapacityOneSessionCoordinator::CloseSession(
    const SessionKey& session,
    const ReceiverFence& receiverFence)
{
    auto* state = Find(session);
    if (!state || state->receiverFence != receiverFence ||
        state->receiverState == ReceiverSessionState::Closed) {
        return false;
    }
    pendingReady_.erase(
        std::remove_if(pendingReady_.begin(), pendingReady_.end(),
            [&session](const PendingReady& ready) {
                return ready.session == session;
            }),
        pendingReady_.end());
    if (slots_.LookupBySession(session)) {
        slots_.ReleaseSlot(session);
    }
    state->receiverState = ReceiverSessionState::Closed;
    state->eligibility = PresentationEligibility::NotPresented;
    state->trackGeneration = 0;
    state->pipelineEpoch = 0;
    state->ingress.clear();
    state->queuedBytes = 0;
    return true;
}

bool HidCapacityOneSessionCoordinator::MarkReceiverOpen(
    const SessionKey& session,
    const ReceiverFence& receiverFence)
{
    auto* state = Find(session);
    if (!state || state->receiverState != ReceiverSessionState::Opening ||
        state->receiverFence != receiverFence) {
        return false;
    }
    state->receiverState = ReceiverSessionState::Open;
    return true;
}

bool HidCapacityOneSessionCoordinator::MarkPriming(
    const SessionKey& session,
    const ReceiverFence& receiverFence,
    std::uint64_t trackGeneration,
    std::uint64_t pipelineEpoch)
{
    auto* state = Find(session);
    if (!state || state->receiverFence != receiverFence || trackGeneration == 0 ||
        pipelineEpoch == 0 ||
        (state->receiverState != ReceiverSessionState::Open &&
         state->receiverState != ReceiverSessionState::MediaStarting &&
         state->receiverState != ReceiverSessionState::MediaActive)) {
        return false;
    }
    state->trackGeneration = trackGeneration;
    state->pipelineEpoch = pipelineEpoch;
    state->receiverState = ReceiverSessionState::MediaStarting;
    state->eligibility = PresentationEligibility::Priming;
    const CutoverToken preAdmission{};
    Record(PresentationControlEventKind::CandidateBranchesBuilding,
           session, std::nullopt, preAdmission, Slot().bindingGeneration);
    return true;
}

bool HidCapacityOneSessionCoordinator::RebindPipelineEpoch(
    const SessionKey& session,
    const ReceiverFence& receiverFence,
    std::uint64_t trackGeneration,
    std::uint64_t oldPipelineEpoch,
    std::uint64_t newPipelineEpoch)
{
    auto* state = Find(session);
    if (!state || trackGeneration == 0 || oldPipelineEpoch == 0 ||
        newPipelineEpoch <= oldPipelineEpoch ||
        !Current(*state, receiverFence, trackGeneration, oldPipelineEpoch) ||
        state->receiverState == ReceiverSessionState::Closed) {
        return false;
    }
    pendingReady_.erase(
        std::remove_if(pendingReady_.begin(), pendingReady_.end(),
            [&session](const PendingReady& ready) { return ready.session == session; }),
        pendingReady_.end());
    if (state->eligibility == PresentationEligibility::MediaReady) {
        state->eligibility = PresentationEligibility::Priming;
    }
    state->pipelineEpoch = newPipelineEpoch;
    state->ingress.clear();
    state->queuedBytes = 0;
    return true;
}

bool HidCapacityOneSessionCoordinator::AdvanceReceiverFence(
    const SessionKey& session,
    const ReceiverFence& expected,
    const ReceiverFence& next)
{
    auto* state = Find(session);
    if (!state || state->receiverFence != expected ||
        next.receiverGeneration < expected.receiverGeneration ||
        next.sessionSerial < expected.sessionSerial ||
        next.handoffEpoch < expected.handoffEpoch || next == expected) {
        return false;
    }
    state->receiverFence = next;
    return true;
}

bool HidCapacityOneSessionCoordinator::QuiescePresentation(
    const SessionKey& session,
    const ReceiverFence& receiverFence)
{
    auto* state = Find(session);
    if (!state || state->receiverFence != receiverFence ||
        state->receiverState == ReceiverSessionState::Closed) {
        return false;
    }
    pendingReady_.erase(
        std::remove_if(pendingReady_.begin(), pendingReady_.end(),
            [&session](const PendingReady& ready) {
                return ready.session == session;
            }),
        pendingReady_.end());
    if (slots_.LookupBySession(session)) {
        slots_.ReleaseSlot(session);
    }
    state->receiverState = ReceiverSessionState::Open;
    state->eligibility = PresentationEligibility::NotPresented;
    state->trackGeneration = 0;
    state->pipelineEpoch = 0;
    state->ingress.clear();
    state->queuedBytes = 0;
    return true;
}

SessionIngressStatus HidCapacityOneSessionCoordinator::SubmitIngress(
    const SessionKey& session,
    const ReceiverFence& receiverFence,
    std::uint64_t trackGeneration,
    std::uint64_t pipelineEpoch,
    std::size_t bytes)
{
    auto* state = Find(session);
    if (!state) {
        return SessionIngressStatus::Stopped;
    }
    if (!Current(*state, receiverFence, trackGeneration, pipelineEpoch)) {
        return SessionIngressStatus::Stale;
    }
    if (state->eligibility != PresentationEligibility::Priming &&
        state->eligibility != PresentationEligibility::MediaReady &&
        state->eligibility != PresentationEligibility::Presented) {
        return SessionIngressStatus::Rejected;
    }
    if (bytes == 0 || bytes > ingressByteCapacity_) {
        return SessionIngressStatus::Rejected;
    }
    if (state->ingress.size() >= ingressBufferCapacity_ ||
        bytes > ingressByteCapacity_ - state->queuedBytes) {
        return SessionIngressStatus::WouldBlock;
    }
    state->ingress.push_back(bytes);
    state->queuedBytes += bytes;
    state->receiverState = ReceiverSessionState::MediaActive;
    return SessionIngressStatus::Submitted;
}

std::size_t HidCapacityOneSessionCoordinator::DrainIngress(
    const SessionKey& session,
    std::size_t maximumBuffers)
{
    auto* state = Find(session);
    if (!state || maximumBuffers == 0) {
        return 0;
    }
    const auto count = std::min(maximumBuffers, state->ingress.size());
    for (std::size_t index = 0; index < count; ++index) {
        state->queuedBytes -= state->ingress.front();
        state->ingress.erase(state->ingress.begin());
    }
    return count;
}

bool HidCapacityOneSessionCoordinator::QueueMediaReady(
    const SessionKey& session,
    const ReceiverFence& receiverFence,
    std::uint64_t trackGeneration,
    std::uint64_t pipelineEpoch,
    std::uint64_t absoluteReadyTargetNs)
{
    auto* state = Find(session);
    if (!state || !Current(*state, receiverFence, trackGeneration, pipelineEpoch) ||
        state->eligibility != PresentationEligibility::Priming ||
        state->ingress.empty() || absoluteReadyTargetNs == 0) {
        return false;
    }
    state->eligibility = PresentationEligibility::MediaReady;
    pendingReady_.push_back(PendingReady{session, absoluteReadyTargetNs});
    const CutoverToken preAdmission{};
    Record(PresentationControlEventKind::CandidateTimingReady,
           session, std::nullopt, preAdmission, Slot().bindingGeneration);
    Record(PresentationControlEventKind::CandidateMediaReady,
           session, std::nullopt, preAdmission, Slot().bindingGeneration);
    return true;
}

std::vector<RetentionRequest>
HidCapacityOneSessionCoordinator::DrainMediaReady(const std::vector<SessionKey>& protectedSessions)
{
    std::sort(pendingReady_.begin(), pendingReady_.end(),
        [](const PendingReady& lhs, const PendingReady& rhs) {
            if (lhs.absoluteReadyTargetNs != rhs.absoluteReadyTargetNs) {
                return lhs.absoluteReadyTargetNs < rhs.absoluteReadyTargetNs;
            }
            if (lhs.session.id != rhs.session.id) {
                return lhs.session.id < rhs.session.id;
            }
            return lhs.session.generation < rhs.session.generation;
        });

    std::vector<RetentionRequest> retention;
    auto pending = std::move(pendingReady_);
    pendingReady_.clear();
    for (const auto& ready : pending) {
        auto* candidate = Find(ready.session);
        if (!candidate ||
            candidate->eligibility != PresentationEligibility::MediaReady) {
            continue;
        }
        const auto decision = admission_.Evaluate(
            ready.session, presentationCapacity_, slots_.Slots(), protectedSessions);
        if (!decision.admitted &&
            decision.reason == AdmissionReason::AlreadyPresented) {
            candidate->eligibility = PresentationEligibility::Presented;
            continue;
        }
        if (!decision.admitted) {
            candidate->eligibility = PresentationEligibility::NotPresented;
            if (decision.reason == AdmissionReason::AllSlotsProtected) {
                // No commit or victim. Retire only the incoming session, so
                // releasing control later cannot replay a rejected arrival.
                retention.push_back({ready.session, RetentionAction::Disconnect, 0});
            }
            continue;
        }
        const auto reservation = decision.victim
            ? slots_.ReserveReplacement(ready.session, *decision.victim)
            : slots_.ReserveFree(ready.session);
        if (!reservation ||
            nextTransactionId_ == std::numeric_limits<std::uint64_t>::max()) {
            candidate->eligibility = PresentationEligibility::NotPresented;
            continue;
        }
        const auto token = CutoverToken::FromReservation(
            nextTransactionId_++, *reservation, ready.absoluteReadyTargetNs);
        PresentationCutoverCoordinator cutover(token);
        Record(PresentationControlEventKind::CandidateAccepted, ready.session,
               decision.victim, token, reservation->expectedBindingGeneration);
        if (!cutover.BeginPreparing()) {
            cutover.FailPreCommit(slots_);
            candidate->eligibility = PresentationEligibility::NotPresented;
            continue;
        }
        if (!candidatePreparation_(ready.session)) {
            cutover.FailPreCommit(slots_);
            candidate->eligibility = PresentationEligibility::NotPresented;
            Record(PresentationControlEventKind::CandidateFailedPreCommit,
                   ready.session, decision.victim, token,
                   reservation->expectedBindingGeneration);
            continue;
        }
        if (!cutover.MarkReady()) {
            cutover.FailPreCommit(slots_);
            candidate->eligibility = PresentationEligibility::NotPresented;
            continue;
        }
        if (!cutover.Arm()) {
            cutover.FailPreCommit(slots_);
            candidate->eligibility = PresentationEligibility::NotPresented;
            continue;
        }
        Record(PresentationControlEventKind::CutoverArmed, ready.session,
               decision.victim, token, reservation->expectedBindingGeneration);
        if (nextAdmissionSequence_ == std::numeric_limits<std::uint64_t>::max() ||
            !cutover.Commit(slots_, nextAdmissionSequence_++)) {
            cutover.FailPreCommit(slots_);
            candidate->eligibility = PresentationEligibility::NotPresented;
            Record(PresentationControlEventKind::CandidateFailedPreCommit,
                   ready.session, decision.victim, token,
                   reservation->expectedBindingGeneration);
            continue;
        }
        const auto committed = slots_.LookupBySession(ready.session);
        candidate->eligibility = PresentationEligibility::Presented;
        Record(PresentationControlEventKind::SlotBindingCommit, ready.session,
               decision.victim, token,
               committed ? committed->bindingGeneration : 0);
        Record(PresentationControlEventKind::CandidateActivated, ready.session,
               decision.victim, token,
               committed ? committed->bindingGeneration : 0);

        if (decision.victim) {
            if (auto* victim = Find(*decision.victim)) {
                victim->eligibility = PresentationEligibility::Withdrawing;
            }
            cutover.BeginVictimDetaching();
            Record(PresentationControlEventKind::VictimQuiescing, ready.session,
                   decision.victim, token,
                   committed ? committed->bindingGeneration : 0);
            if (auto* victim = Find(*decision.victim)) {
                victim->eligibility = PresentationEligibility::NotPresented;
            }
            Record(PresentationControlEventKind::VictimBranchesRemoved,
                   ready.session, decision.victim, token,
                   committed ? committed->bindingGeneration : 0);
            retention.push_back(RetentionRequest{
                *decision.victim, RetentionAction::Disconnect,
                committed ? committed->bindingGeneration : 0});
            Record(PresentationControlEventKind::VictimRetentionAction,
                   ready.session, decision.victim, token,
                   committed ? committed->bindingGeneration : 0);
            cutover.Complete();
        } else {
            cutover.BeginVictimDetaching();
            cutover.Complete();
        }
    }
    return retention;
}

std::optional<ConcurrentSessionSnapshot>
HidCapacityOneSessionCoordinator::Snapshot(const SessionKey& session) const
{
    const auto* state = Find(session);
    if (!state) {
        return std::nullopt;
    }
    return ConcurrentSessionSnapshot{
        state->session,
        state->binding,
        state->receiverFence,
        state->receiverState,
        state->eligibility,
        state->trackGeneration,
        state->pipelineEpoch,
        state->ingress.size(),
        state->queuedBytes,
    };
}

std::optional<SessionKey>
HidCapacityOneSessionCoordinator::PresentedSession() const
{
    if (slots_.Slots().empty()) {
        return std::nullopt;
    }
    return slots_.Slots().front().occupant;
}

std::vector<SessionKey>
HidCapacityOneSessionCoordinator::PresentedSessions() const
{
    std::vector<SessionKey> presented;
    for (const auto& slot : slots_.Slots()) {
        if (slot.occupant) {
            presented.push_back(*slot.occupant);
        }
    }
    return presented;
}

PresentationSlot HidCapacityOneSessionCoordinator::Slot() const
{
    return slots_.Slots().empty() ? PresentationSlot{} : slots_.Slots().front();
}

std::vector<PresentationSlot> HidCapacityOneSessionCoordinator::Slots() const
{
    return slots_.Slots();
}

const std::vector<PresentationControlEvent>&
HidCapacityOneSessionCoordinator::Events() const noexcept
{
    return events_;
}

HidCapacityOneSessionCoordinator::SessionState*
HidCapacityOneSessionCoordinator::Find(const SessionKey& session)
{
    const auto found = sessions_.find(std::make_pair(session.id, session.generation));
    return found == sessions_.end() ? nullptr : &found->second;
}

const HidCapacityOneSessionCoordinator::SessionState*
HidCapacityOneSessionCoordinator::Find(const SessionKey& session) const
{
    const auto found = sessions_.find(std::make_pair(session.id, session.generation));
    return found == sessions_.end() ? nullptr : &found->second;
}

bool HidCapacityOneSessionCoordinator::Current(
    const SessionState& state,
    const ReceiverFence& receiverFence,
    std::uint64_t trackGeneration,
    std::uint64_t pipelineEpoch) const
{
    return state.receiverFence == receiverFence &&
        state.trackGeneration == trackGeneration &&
        state.pipelineEpoch == pipelineEpoch;
}

void HidCapacityOneSessionCoordinator::Record(
    PresentationControlEventKind kind,
    const SessionKey& candidate,
    std::optional<SessionKey> victim,
    const CutoverToken& token,
    std::uint64_t bindingGeneration)
{
    events_.push_back(PresentationControlEvent{
        kind,
        candidate,
        std::move(victim),
        token.transactionId,
        token.reservation.slotId,
        bindingGeneration,
        nextEventOrder_++,
    });
}

} // namespace nearcast::presentation
