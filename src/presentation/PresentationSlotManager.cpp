#include "presentation/PresentationSlotManager.h"

#include <algorithm>
#include <limits>

namespace nearcast::presentation {

PresentationSlotManager::PresentationSlotManager(std::uint32_t capacity)
{
    slots_.reserve(capacity);
    for (std::uint32_t index = 0; index < capacity; ++index) {
        slots_.push_back(PresentationSlot{index, 0, std::nullopt, std::nullopt});
    }
}

std::optional<SlotReservationToken> PresentationSlotManager::ReserveFree(
    const SessionKey& candidate)
{
    if (candidate.id.empty() || candidate.generation == 0 ||
        LookupBySession(candidate)) {
        return std::nullopt;
    }
    const auto found = std::find_if(slots_.begin(), slots_.end(),
        [this](const PresentationSlot& slot) {
            return !slot.occupant && !IsReserved(slot.slotId);
        });
    if (found == slots_.end() ||
        nextReservationId_ == std::numeric_limits<std::uint64_t>::max()) {
        return std::nullopt;
    }
    SlotReservationToken token{
        nextReservationId_++, candidate, found->slotId,
        found->bindingGeneration, std::nullopt};
    reservations_.push_back(token);
    return token;
}

std::optional<SlotReservationToken> PresentationSlotManager::ReserveReplacement(
    const SessionKey& candidate,
    const SessionKey& victim)
{
    if (candidate.id.empty() || candidate.generation == 0 ||
        candidate == victim || LookupBySession(candidate)) {
        return std::nullopt;
    }
    const auto found = std::find_if(slots_.begin(), slots_.end(),
        [&victim](const PresentationSlot& slot) {
            return slot.occupant && *slot.occupant == victim;
        });
    if (found == slots_.end() || IsReserved(found->slotId) ||
        nextReservationId_ == std::numeric_limits<std::uint64_t>::max()) {
        return std::nullopt;
    }
    SlotReservationToken token{
        nextReservationId_++, candidate, found->slotId,
        found->bindingGeneration, victim};
    reservations_.push_back(token);
    return token;
}

bool PresentationSlotManager::Commit(const SlotReservationToken& token,
                                     std::uint64_t admissionSequence)
{
    const auto reservation = std::find(
        reservations_.begin(), reservations_.end(), token);
    auto* slot = MutableSlot(token.slotId);
    if (reservation == reservations_.end() || !slot || admissionSequence == 0 ||
        slot->bindingGeneration != token.expectedBindingGeneration ||
        slot->bindingGeneration == std::numeric_limits<std::uint64_t>::max() ||
        slot->occupant != token.victim) {
        return false;
    }
    slot->occupant = token.candidate;
    slot->admissionSequence = admissionSequence;
    ++slot->bindingGeneration;
    reservations_.erase(reservation);
    return true;
}

bool PresentationSlotManager::Cancel(const SlotReservationToken& token)
{
    const auto found = std::find(reservations_.begin(), reservations_.end(), token);
    if (found == reservations_.end()) {
        return false;
    }
    reservations_.erase(found);
    return true;
}

bool PresentationSlotManager::ReleaseSlot(const SessionKey& occupant)
{
    const auto found = std::find_if(slots_.begin(), slots_.end(),
        [&occupant](const PresentationSlot& slot) {
            return slot.occupant && *slot.occupant == occupant;
        });
    if (found == slots_.end() ||
        found->bindingGeneration == std::numeric_limits<std::uint64_t>::max()) {
        return false;
    }
    found->occupant.reset();
    found->admissionSequence.reset();
    ++found->bindingGeneration;
    return true;
}

std::optional<PresentationSlot> PresentationSlotManager::LookupBySession(
    const SessionKey& session) const
{
    const auto found = std::find_if(slots_.begin(), slots_.end(),
        [&session](const PresentationSlot& slot) {
            return slot.occupant && *slot.occupant == session;
        });
    return found == slots_.end()
        ? std::nullopt
        : std::optional<PresentationSlot>(*found);
}

std::optional<PresentationSlot> PresentationSlotManager::LookupBySlot(
    SlotId slotId) const
{
    const auto found = std::find_if(slots_.begin(), slots_.end(),
        [slotId](const PresentationSlot& slot) {
            return slot.slotId == slotId;
        });
    return found == slots_.end()
        ? std::nullopt
        : std::optional<PresentationSlot>(*found);
}

const std::vector<PresentationSlot>& PresentationSlotManager::Slots() const noexcept
{
    return slots_;
}

bool PresentationSlotManager::IsReserved(SlotId slotId) const
{
    return std::any_of(reservations_.begin(), reservations_.end(),
        [slotId](const SlotReservationToken& reservation) {
            return reservation.slotId == slotId;
        });
}

PresentationSlot* PresentationSlotManager::MutableSlot(SlotId slotId)
{
    const auto found = std::find_if(slots_.begin(), slots_.end(),
        [slotId](const PresentationSlot& slot) {
            return slot.slotId == slotId;
        });
    return found == slots_.end() ? nullptr : &*found;
}

} // namespace nearcast::presentation
