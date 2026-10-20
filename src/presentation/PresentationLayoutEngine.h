#pragma once

#include "presentation/GridLayoutEngine.h"
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace nearcast::presentation {

enum class LayoutMode { FixedRatio, AutoFitContent };
const char* LayoutModeName(LayoutMode mode);
std::optional<LayoutMode> ParseLayoutMode(std::string_view name);

struct LayoutContent {
    SlotId slotId = 0;
    // Decoded display ratio before canvas conversion/padding; zero means unavailable.
    double displayAspectRatio = 0.0;
    std::uint64_t bindingGeneration = 0;
};

// Strategies are pure geometry policy. Future categories implement this contract;
// debounce, transitions and media ownership are not duplicated in each strategy.
class PresentationLayoutStrategy {
public:
    virtual ~PresentationLayoutStrategy() = default;
    virtual std::optional<std::vector<SlotGeometry>> Compute(
        const std::vector<LayoutContent>& content, SurfaceExtent surface) const = 0;
};
std::unique_ptr<PresentationLayoutStrategy> CreateLayoutStrategy(LayoutMode mode);

class PresentationLayoutEngine {
public:
    explicit PresentationLayoutEngine(LayoutMode mode = LayoutMode::FixedRatio);
    static std::optional<std::vector<SlotGeometry>> Plan(
        LayoutMode mode, const std::vector<LayoutContent>& content, SurfaceExtent surface);
    bool SetMode(LayoutMode mode);
    LayoutMode Mode() const { return mode_; }
    void Reset();
    // Caller-owned monotonic UI time, never the media clock or source PTS.
    std::optional<std::vector<SlotGeometry>> Update(
        const std::vector<LayoutContent>& content, SurfaceExtent surface,
        std::uint64_t monotonicMs);
    bool Settling() const { return animating_ || pending_.has_value(); }

private:
    std::vector<SlotGeometry> Sample(std::uint64_t now) const;
    void AnimateTo(std::vector<SlotGeometry> target, std::uint64_t now);
    LayoutMode mode_;
    std::unique_ptr<PresentationLayoutStrategy> strategy_;
    SurfaceExtent surface_;
    std::vector<LayoutContent> content_;
    std::vector<SlotGeometry> current_, from_, target_;
    std::optional<std::vector<SlotGeometry>> pending_;
    std::uint64_t lastNow_ = 0, animationStart_ = 0, pendingSince_ = 0;
    bool animating_ = false, modeChanged_ = false;
};
} // namespace nearcast::presentation
