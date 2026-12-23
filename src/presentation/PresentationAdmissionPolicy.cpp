#include "presentation/PresentationAdmissionPolicy.h"

#include <algorithm>
#include <limits>

namespace nearcast::presentation {

AdmissionDecision PresentationAdmissionPolicy::Evaluate(
    const SessionKey& candidate,
    std::uint32_t capacity,
    const std::vector<PresentationSlot>& slots,
    const std::vector<SessionKey>& protectedSessions) const
{
    AdmissionDecision decision;
    decision.candidate = candidate;

    if (candidate.id.empty() || candidate.generation == 0 || capacity == 0 ||
        slots.empty()) {
        return decision;
    }
    for (const auto& slot : slots) {
        if (slot.occupant && *slot.occupant == candidate) {
            decision.reason = AdmissionReason::AlreadyPresented;
            return decision;
        }
    }

    const auto considered = std::min<std::size_t>(capacity, slots.size());
    for (std::size_t index = 0; index < considered; ++index) {
        if (!slots[index].occupant) {
            decision.admitted = true;
            decision.reason = AdmissionReason::FreeCapacity;
            return decision;
        }
    }

    const PresentationSlot* victimSlot = nullptr;
    for (std::size_t index = 0; index < considered; ++index) {
        const auto& slot = slots[index];
        if (!slot.occupant || std::find(protectedSessions.begin(), protectedSessions.end(),
                                        *slot.occupant) != protectedSessions.end()) {
            continue;
        }
        const auto sequence = slot.admissionSequence.value_or(
            std::numeric_limits<std::uint64_t>::max());
        const auto victimSequence = victimSlot
            ? victimSlot->admissionSequence.value_or(
                  std::numeric_limits<std::uint64_t>::max())
            : std::numeric_limits<std::uint64_t>::max();
        if (!victimSlot || sequence < victimSequence ||
            (sequence == victimSequence && slot.slotId < victimSlot->slotId)) {
            victimSlot = &slot;
        }
    }

    if (victimSlot) {
        decision.admitted = true;
        decision.victim = victimSlot->occupant;
        decision.reason = AdmissionReason::ReplaceOldestCommitted;
    } else {
        decision.reason = AdmissionReason::AllSlotsProtected;
    }
    return decision;
}

} // namespace nearcast::presentation
