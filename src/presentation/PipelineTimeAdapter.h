#pragma once

#include "presentation/PresentationTypes.h"

namespace nearcast::presentation {

class PipelineTimeAdapter {
public:
    explicit PipelineTimeAdapter(PipelineTimeSnapshot snapshot);

    PipelineMapResult Map(const PresentationClockTarget& target,
                          std::uint64_t expectedPipelineEpoch) const;

    const PipelineTimeSnapshot& Snapshot() const noexcept;

private:
    PipelineTimeSnapshot snapshot_;
};

} // namespace nearcast::presentation
