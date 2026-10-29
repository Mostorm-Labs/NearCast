#pragma once

#include "presentation/PresentationTypes.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace nearcast::presentation {

class PresentationSlotManager {
public:
    explicit PresentationSlotManager(std::uint32_t capacity);

    std::optional<SlotReservationToken> ReserveFree(
        const SessionKey& candidate);
    std::optional<SlotReservationToken> ReserveReplacement(
        const SessionKey& candidate,
        const SessionKey& victim);
    bool Commit(const SlotReservationToken& token,
                std::uint64_t admissionSequence);
    bool Cancel(const SlotReservationToken& token);
    bool ReleaseSlot(const SessionKey& occupant);

    std::optional<PresentationSlot> LookupBySession(
        const SessionKey& session) const;
    std::optional<PresentationSlot> LookupBySlot(SlotId slotId) const;
    const std::vector<PresentationSlot>& Slots() const noexcept;

private:
    bool IsReserved(SlotId slotId) const;
    PresentationSlot* MutableSlot(SlotId slotId);

    std::vector<PresentationSlot> slots_;
    std::vector<SlotReservationToken> reservations_;
    std::uint64_t nextReservationId_ = 1;
};

} // namespace nearcast::presentation
