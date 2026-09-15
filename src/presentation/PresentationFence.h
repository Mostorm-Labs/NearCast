#pragma once

#include "presentation/PresentationTypes.h"

#include <optional>

namespace nearcast::presentation {

struct PipelineFence {
    MediaKind mediaKind = MediaKind::Video;
    std::uint64_t epoch = 0;
};

inline bool operator==(const PipelineFence& lhs, const PipelineFence& rhs)
{
    return lhs.mediaKind == rhs.mediaKind && lhs.epoch == rhs.epoch;
}

struct SlotBindingFence {
    SlotId slotId = 0;
    std::uint64_t bindingGeneration = 0;
};

inline bool operator==(const SlotBindingFence& lhs, const SlotBindingFence& rhs)
{
    return lhs.slotId == rhs.slotId &&
        lhs.bindingGeneration == rhs.bindingGeneration;
}

struct ScopedFenceSet {
    std::optional<SessionKey> session;
    std::optional<TrackKey> track;
    std::optional<PipelineFence> pipeline;
    std::optional<SlotBindingFence> slot;
};

using FenceEvidence = ScopedFenceSet;
using FenceSnapshot = ScopedFenceSet;

class PresentationFence {
public:
    static bool Accept(const FenceEvidence& evidence,
                       const FenceSnapshot& current) noexcept
    {
        return AcceptApplicable(evidence.session, current.session) &&
            AcceptApplicable(evidence.track, current.track) &&
            AcceptApplicable(evidence.pipeline, current.pipeline) &&
            AcceptApplicable(evidence.slot, current.slot);
    }

private:
    template <typename T>
    static bool AcceptApplicable(const std::optional<T>& evidence,
                                 const std::optional<T>& current) noexcept
    {
        return !evidence || (current && *evidence == *current);
    }
};

} // namespace nearcast::presentation
