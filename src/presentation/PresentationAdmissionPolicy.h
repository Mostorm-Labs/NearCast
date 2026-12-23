#pragma once

#include "presentation/PresentationTypes.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace nearcast::presentation {

enum class AdmissionReason {
    FreeCapacity,
    ReplaceOldestCommitted,
    CapacityUnavailable,
    AlreadyPresented,
    AllSlotsProtected,
};

struct AdmissionDecision {
    bool admitted = false;
    SessionKey candidate;
    std::optional<SessionKey> victim;
    AdmissionReason reason = AdmissionReason::CapacityUnavailable;
};

class PresentationAdmissionPolicy {
public:
    AdmissionDecision Evaluate(const SessionKey& candidate,
                               std::uint32_t capacity,
                               const std::vector<PresentationSlot>& slots,
                               const std::vector<SessionKey>& protectedSessions = {}) const;
};

} // namespace nearcast::presentation
