#pragma once

#include "presentation/PresentationTypes.h"

#include <optional>
#include <vector>

namespace nearcast::presentation {

struct SurfaceExtent {
    double width = 0.0;
    double height = 0.0;
};

struct SlotGeometry {
    SlotId slotId = 0;
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
    bool visible = true; // Hidden preview pages keep their admission/decoder alive.
};

inline bool operator==(const SlotGeometry& lhs, const SlotGeometry& rhs)
{
    return lhs.slotId == rhs.slotId && lhs.x == rhs.x && lhs.y == rhs.y &&
        lhs.width == rhs.width && lhs.height == rhs.height && lhs.visible == rhs.visible;
}

class GridLayoutEngine {
public:
    static std::optional<std::vector<SlotGeometry>> Layout(
        const std::vector<SlotId>& activeSlots,
        SurfaceExtent surface);
};

} // namespace nearcast::presentation
