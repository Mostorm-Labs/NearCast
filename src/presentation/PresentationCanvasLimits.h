#pragma once

#include <cstdint>
#include <string_view>

namespace nearcast::presentation {

inline constexpr std::uint32_t kDefaultCanvasWidth = 1920;
inline constexpr std::uint32_t kDefaultCanvasHeight = 1080;
inline constexpr std::uint32_t kCanvasMaxWidth = 1920;
inline constexpr std::uint32_t kCanvasMaxHeight = 1080;

constexpr bool IsCanvasSizeSupported(std::uint32_t width, std::uint32_t height) noexcept
{
    return width > 0 && width <= kCanvasMaxWidth && height > 0 && height <= kCanvasMaxHeight;
}

constexpr std::uint32_t CanvasDimensionLimit(std::string_view field) noexcept
{
    if (field == "baseWidth" || field == "maxWidth") return kCanvasMaxWidth;
    if (field == "baseHeight" || field == "maxHeight") return kCanvasMaxHeight;
    return 0;
}

} // namespace nearcast::presentation
