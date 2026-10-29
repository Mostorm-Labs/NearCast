#include "presentation/GridLayoutEngine.h"

#include "presentation/PresentationCapability.h"

#include <algorithm>
#include <cmath>

namespace nearcast::presentation {

std::optional<std::vector<SlotGeometry>> GridLayoutEngine::Layout(
    const std::vector<SlotId>& activeSlots,
    SurfaceExtent surface)
{
    if (activeSlots.size() > PresentationCapability::kSoftwareHardLimit ||
        !std::isfinite(surface.width) || !std::isfinite(surface.height) ||
        surface.width <= 0.0 || surface.height <= 0.0) {
        return std::nullopt;
    }
    if (activeSlots.empty()) {
        return std::vector<SlotGeometry>{};
    }

    const auto count = static_cast<std::uint32_t>(activeSlots.size());
    const auto columns = static_cast<std::uint32_t>(
        std::ceil(std::sqrt(static_cast<double>(count))));
    const auto rows = (count + columns - 1) / columns;
    const auto cellWidth = surface.width / columns;
    const auto cellHeight = surface.height / rows;

    std::vector<SlotGeometry> geometry;
    geometry.reserve(activeSlots.size());
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto row = index / columns;
        const auto column = index % columns;
        const auto rowStart = row * columns;
        const auto rowCount = std::min(columns, count - rowStart);
        const auto rowOffset = (surface.width - rowCount * cellWidth) / 2.0;
        geometry.push_back(SlotGeometry{
            activeSlots[index],
            rowOffset + column * cellWidth,
            row * cellHeight,
            cellWidth,
            cellHeight,
        });
    }
    return geometry;
}

} // namespace nearcast::presentation
