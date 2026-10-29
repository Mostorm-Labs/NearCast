#pragma once

#include "presentation/PresentationSlotManager.h"

#include <cstdint>

namespace nearcast::presentation {

enum class CutoverState {
    Reserved,
    Preparing,
    Ready,
    Armed,
    Committed,
    VictimDetaching,
    Complete,
    Cancelled,
    FailedPreCommit,
};

struct CutoverToken {
    std::uint64_t transactionId = 0;
    SlotReservationToken reservation;
    std::uint64_t absoluteCutoverClockTargetNs = 0;

    static CutoverToken FromReservation(
        std::uint64_t transactionId,
        SlotReservationToken reservation,
        std::uint64_t absoluteCutoverClockTargetNs);
};

class PresentationCutoverCoordinator {
public:
    explicit PresentationCutoverCoordinator(CutoverToken token);

    CutoverState State() const noexcept;
    const CutoverToken& Token() const noexcept;
    bool VictimRemainsCurrent() const noexcept;

    bool BeginPreparing() noexcept;
    bool MarkReady() noexcept;
    bool Arm() noexcept;
    bool Commit(PresentationSlotManager& slots,
                std::uint64_t admissionSequence);
    bool BeginVictimDetaching() noexcept;
    bool Complete() noexcept;
    bool Cancel(PresentationSlotManager& slots);
    bool FailPreCommit(PresentationSlotManager& slots);

private:
    bool IsPreCommit() const noexcept;

    CutoverToken token_;
    CutoverState state_ = CutoverState::Reserved;
};

} // namespace nearcast::presentation
