#pragma once

#include "presentation/PresentationTypes.h"

#include <string>
#include <vector>

namespace nearcast::presentation {

class SessionTimeMapper {
public:
    explicit SessionTimeMapper(SessionKey session);

    bool OpenTrack(const TrackKey& track,
                   std::string syncDomainId,
                   std::uint64_t mediaSegmentId,
                   std::uint64_t sourceAnchorTimeNs,
                   std::uint64_t targetAnchorClockTimeNs,
                   const PresentationClockSnapshot& clock);

    MapResult Map(const RecoveredMediaTime& media,
                  const PresentationClockSnapshot& clock) const;

    MapResult Reanchor(const RecoveredMediaTime& anchor,
                       const PresentationClockSnapshot& clock,
                       std::uint64_t targetAnchorClockTimeNs);

    bool RenewPresentationClock(const PresentationClockSnapshot& oldClock,
                                const PresentationClockSnapshot& newClock);

    void Close(std::uint64_t expectedSessionGeneration);

private:
    struct TrackMapping {
        TrackKey track;
        std::string syncDomainId;
        std::uint64_t mediaSegmentId = 0;
        std::uint64_t sourceAnchorTimeNs = 0;
        std::uint64_t targetAnchorClockTimeNs = 0;
        std::uint64_t presentationClockEpoch = 0;
        std::uint64_t mapperSegmentId = 1;
        std::uint64_t mappingRevision = 1;
    };

    TrackMapping* FindTrack(const std::string& trackId);
    const TrackMapping* FindTrack(const std::string& trackId) const;
    MapResult MapWith(const RecoveredMediaTime& media,
                      const PresentationClockSnapshot& clock,
                      const TrackMapping& mapping) const;

    SessionKey session_;
    bool open_ = true;
    std::vector<TrackMapping> tracks_;
};

} // namespace nearcast::presentation
