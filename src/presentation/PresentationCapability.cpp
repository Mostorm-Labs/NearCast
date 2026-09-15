#include "presentation/PresentationCapability.h"

#include <algorithm>

namespace nearcast::presentation {

PresentationCapacityResult PresentationCapability::Compute(
    std::uint32_t configuredCapacity,
    std::optional<std::uint32_t> validatedCapacity)
{
    PresentationCapacityResult result;
    result.configuredCapacity = configuredCapacity;
    result.validatedCapacity = validatedCapacity;
    result.validationAvailable = validatedCapacity && *validatedCapacity > 0;
    if (!result.validationAvailable) {
        result.effectiveCapacity = 0;
        result.clamped = configuredCapacity > 0;
        result.clampedByValidation = configuredCapacity > 0;
        return result;
    }

    result.effectiveCapacity = std::min(
        {configuredCapacity, *validatedCapacity, kSoftwareHardLimit});
    result.clampedByValidation = configuredCapacity > *validatedCapacity;
    result.clampedByHardLimit = configuredCapacity > kSoftwareHardLimit;
    result.clamped = result.effectiveCapacity != configuredCapacity;
    return result;
}

} // namespace nearcast::presentation
