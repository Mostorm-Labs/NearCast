#include "presentation/PresentationCutoverCoordinator.h"

#include <utility>

namespace nearcast::presentation {

CutoverToken CutoverToken::FromReservation(
    std::uint64_t transactionId,
    SlotReservationToken reservation,
    std::uint64_t absoluteCutoverClockTargetNs)
{
    return CutoverToken{
        transactionId, std::move(reservation), absoluteCutoverClockTargetNs};
}

PresentationCutoverCoordinator::PresentationCutoverCoordinator(CutoverToken token)
    : token_(std::move(token))
{
}

CutoverState PresentationCutoverCoordinator::State() const noexcept
{
    return state_;
}

const CutoverToken& PresentationCutoverCoordinator::Token() const noexcept
{
    return token_;
}

bool PresentationCutoverCoordinator::VictimRemainsCurrent() const noexcept
{
    return token_.reservation.victim &&
        (IsPreCommit() || state_ == CutoverState::Cancelled ||
         state_ == CutoverState::FailedPreCommit);
}

bool PresentationCutoverCoordinator::BeginPreparing() noexcept
{
    if (state_ != CutoverState::Reserved) {
        return false;
    }
    state_ = CutoverState::Preparing;
    return true;
}

bool PresentationCutoverCoordinator::MarkReady() noexcept
{
    if (state_ != CutoverState::Preparing) {
        return false;
    }
    state_ = CutoverState::Ready;
    return true;
}

bool PresentationCutoverCoordinator::Arm() noexcept
{
    if (state_ != CutoverState::Ready) {
        return false;
    }
    state_ = CutoverState::Armed;
    return true;
}

bool PresentationCutoverCoordinator::Commit(
    PresentationSlotManager& slots,
    std::uint64_t admissionSequence)
{
    if (state_ != CutoverState::Armed ||
        !slots.Commit(token_.reservation, admissionSequence)) {
        return false;
    }
    state_ = CutoverState::Committed;
    return true;
}

bool PresentationCutoverCoordinator::BeginVictimDetaching() noexcept
{
    if (state_ != CutoverState::Committed) {
        return false;
    }
    state_ = CutoverState::VictimDetaching;
    return true;
}

bool PresentationCutoverCoordinator::Complete() noexcept
{
    if (state_ != CutoverState::VictimDetaching) {
        return false;
    }
    state_ = CutoverState::Complete;
    return true;
}

bool PresentationCutoverCoordinator::Cancel(PresentationSlotManager& slots)
{
    if (!IsPreCommit() || !slots.Cancel(token_.reservation)) {
        return false;
    }
    state_ = CutoverState::Cancelled;
    return true;
}

bool PresentationCutoverCoordinator::FailPreCommit(
    PresentationSlotManager& slots)
{
    if (!IsPreCommit() || !slots.Cancel(token_.reservation)) {
        return false;
    }
    state_ = CutoverState::FailedPreCommit;
    return true;
}

bool PresentationCutoverCoordinator::IsPreCommit() const noexcept
{
    return state_ == CutoverState::Reserved ||
        state_ == CutoverState::Preparing || state_ == CutoverState::Ready ||
        state_ == CutoverState::Armed;
}

} // namespace nearcast::presentation
