#pragma once

#include <cstdint>
#include <optional>

namespace nearcast::presentation {

struct PresentationCapacityResult {
    std::uint32_t configuredCapacity = 0;
    std::optional<std::uint32_t> validatedCapacity;
    std::uint32_t effectiveCapacity = 0;
    bool validationAvailable = false;
    bool clamped = false;
    bool clampedByValidation = false;
    bool clampedByHardLimit = false;
};

class PresentationCapability {
public:
    static constexpr std::uint32_t kSoftwareHardLimit = 16;

    static PresentationCapacityResult Compute(
        std::uint32_t configuredCapacity,
        std::optional<std::uint32_t> validatedCapacity);
};

} // namespace nearcast::presentation
