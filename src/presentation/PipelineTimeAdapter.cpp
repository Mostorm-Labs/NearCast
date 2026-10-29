#include "presentation/PipelineTimeAdapter.h"

namespace nearcast::presentation {

PipelineTimeAdapter::PipelineTimeAdapter(PipelineTimeSnapshot snapshot)
    : snapshot_(snapshot)
{
}

PipelineMapResult PipelineTimeAdapter::Map(
    const PresentationClockTarget& target,
    std::uint64_t expectedPipelineEpoch) const
{
    if (snapshot_.pipelineEpoch == 0 ||
        expectedPipelineEpoch != snapshot_.pipelineEpoch) {
        return {MapStatus::Stale, std::nullopt};
    }
    if (target.targetClockTimeNs < snapshot_.pipelineBaseTimeNs) {
        return {MapStatus::Rejected, std::nullopt};
    }

    const auto runningTime =
        target.targetClockTimeNs - snapshot_.pipelineBaseTimeNs;
    PipelineTimestamp timestamp;
    timestamp.pipelineEpoch = snapshot_.pipelineEpoch;
    timestamp.ptsNs = runningTime;
    timestamp.dtsNs = runningTime;
    timestamp.durationNs = target.durationNs;
    timestamp.segmentRevision = snapshot_.activeSegmentRevision;
    timestamp.discontinuity = target.discontinuity;
    return {MapStatus::Mapped, timestamp};
}

const PipelineTimeSnapshot& PipelineTimeAdapter::Snapshot() const noexcept
{
    return snapshot_;
}

} // namespace nearcast::presentation
