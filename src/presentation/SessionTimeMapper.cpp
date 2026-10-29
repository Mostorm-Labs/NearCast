#include "presentation/SessionTimeMapper.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace nearcast::presentation {
namespace {

bool valid(const SessionKey& key)
{
    return !key.id.empty() && key.generation != 0;
}

bool valid(const TrackKey& key)
{
    return valid(key.session) && !key.id.empty() && key.generation != 0;
}

} // namespace

SessionTimeMapper::SessionTimeMapper(SessionKey session)
    : session_(std::move(session))
{
    open_ = valid(session_);
}

bool SessionTimeMapper::OpenTrack(const TrackKey& track,
                                  std::string syncDomainId,
                                  std::uint64_t mediaSegmentId,
                                  std::uint64_t sourceAnchorTimeNs,
                                  std::uint64_t targetAnchorClockTimeNs,
                                  const PresentationClockSnapshot& clock)
{
    if (!open_ || !valid(track) || track.session != session_ ||
        syncDomainId.empty() || mediaSegmentId == 0 ||
        clock.presentationClockEpoch == 0) {
        return false;
    }

    if (auto* existing = FindTrack(track.id)) {
        if (track.generation <= existing->track.generation) {
            return false;
        }
        const auto nextSegment = existing->mapperSegmentId + 1;
        const auto nextRevision = existing->mappingRevision + 1;
        *existing = TrackMapping{
            track,
            std::move(syncDomainId),
            mediaSegmentId,
            sourceAnchorTimeNs,
            targetAnchorClockTimeNs,
            clock.presentationClockEpoch,
            nextSegment,
            nextRevision,
        };
        return true;
    }

    tracks_.push_back(TrackMapping{
        track,
        std::move(syncDomainId),
        mediaSegmentId,
        sourceAnchorTimeNs,
        targetAnchorClockTimeNs,
        clock.presentationClockEpoch,
        1,
        1,
    });
    return true;
}

MapResult SessionTimeMapper::Map(const RecoveredMediaTime& media,
                                 const PresentationClockSnapshot& clock) const
{
    if (!open_ || media.session != session_ || media.track.session != session_) {
        return {MapStatus::Stale, std::nullopt};
    }
    const auto* mapping = FindTrack(media.track.id);
    if (!mapping || mapping->track != media.track) {
        return {MapStatus::Stale, std::nullopt};
    }
    return MapWith(media, clock, *mapping);
}

MapResult SessionTimeMapper::Reanchor(const RecoveredMediaTime& anchor,
                                      const PresentationClockSnapshot& clock,
                                      std::uint64_t targetAnchorClockTimeNs)
{
    if (!open_ || anchor.session != session_ ||
        anchor.track.session != session_ || clock.presentationClockEpoch == 0) {
        return {MapStatus::Stale, std::nullopt};
    }
    auto* mapping = FindTrack(anchor.track.id);
    if (!mapping || mapping->track != anchor.track) {
        return {MapStatus::Stale, std::nullopt};
    }
    if (anchor.syncDomainId.empty() || anchor.mediaSegmentId == 0) {
        return {MapStatus::Rejected, std::nullopt};
    }
    if (mapping->mapperSegmentId == std::numeric_limits<std::uint64_t>::max() ||
        mapping->mappingRevision == std::numeric_limits<std::uint64_t>::max()) {
        return {MapStatus::Rejected, std::nullopt};
    }

    mapping->syncDomainId = anchor.syncDomainId;
    mapping->mediaSegmentId = anchor.mediaSegmentId;
    mapping->sourceAnchorTimeNs = anchor.mediaTimeNs;
    mapping->targetAnchorClockTimeNs = targetAnchorClockTimeNs;
    mapping->presentationClockEpoch = clock.presentationClockEpoch;
    ++mapping->mapperSegmentId;
    ++mapping->mappingRevision;

    auto consumedAnchor = anchor;
    consumedAnchor.discontinuity = false;
    auto result = MapWith(consumedAnchor, clock, *mapping);
    if (result.target) {
        result.target->discontinuity = true;
    }
    return result;
}

bool SessionTimeMapper::RenewPresentationClock(
    const PresentationClockSnapshot& oldClock,
    const PresentationClockSnapshot& newClock)
{
    if (!open_ || oldClock.presentationClockEpoch == 0 ||
        newClock.presentationClockEpoch == 0 ||
        oldClock.presentationClockEpoch == newClock.presentationClockEpoch) {
        return false;
    }
    for (const auto& mapping : tracks_) {
        if (mapping.presentationClockEpoch != oldClock.presentationClockEpoch ||
            mapping.mapperSegmentId == std::numeric_limits<std::uint64_t>::max() ||
            mapping.mappingRevision == std::numeric_limits<std::uint64_t>::max()) {
            return false;
        }
        if (newClock.nowClockTimeNs >= oldClock.nowClockTimeNs) {
            const auto delta = newClock.nowClockTimeNs - oldClock.nowClockTimeNs;
            if (mapping.targetAnchorClockTimeNs >
                std::numeric_limits<std::uint64_t>::max() - delta) return false;
        } else if (mapping.targetAnchorClockTimeNs <
                   oldClock.nowClockTimeNs - newClock.nowClockTimeNs) {
            return false;
        }
    }
    for (auto& mapping : tracks_) {
        if (newClock.nowClockTimeNs >= oldClock.nowClockTimeNs) {
            const auto delta = newClock.nowClockTimeNs - oldClock.nowClockTimeNs;
            mapping.targetAnchorClockTimeNs += delta;
        } else {
            const auto delta = oldClock.nowClockTimeNs - newClock.nowClockTimeNs;
            mapping.targetAnchorClockTimeNs -= delta;
        }
        mapping.presentationClockEpoch = newClock.presentationClockEpoch;
        ++mapping.mapperSegmentId;
        ++mapping.mappingRevision;
    }
    return true;
}

void SessionTimeMapper::Close(std::uint64_t expectedSessionGeneration)
{
    if (open_ && expectedSessionGeneration == session_.generation) {
        open_ = false;
        tracks_.clear();
    }
}

SessionTimeMapper::TrackMapping* SessionTimeMapper::FindTrack(
    const std::string& trackId)
{
    const auto found = std::find_if(tracks_.begin(), tracks_.end(),
        [&trackId](const TrackMapping& mapping) {
            return mapping.track.id == trackId;
        });
    return found == tracks_.end() ? nullptr : &*found;
}

const SessionTimeMapper::TrackMapping* SessionTimeMapper::FindTrack(
    const std::string& trackId) const
{
    const auto found = std::find_if(tracks_.begin(), tracks_.end(),
        [&trackId](const TrackMapping& mapping) {
            return mapping.track.id == trackId;
        });
    return found == tracks_.end() ? nullptr : &*found;
}

MapResult SessionTimeMapper::MapWith(const RecoveredMediaTime& media,
                                     const PresentationClockSnapshot& clock,
                                     const TrackMapping& mapping) const
{
    if (clock.presentationClockEpoch != mapping.presentationClockEpoch) {
        return {MapStatus::Stale, std::nullopt};
    }
    if (media.discontinuity || media.syncDomainId != mapping.syncDomainId ||
        media.mediaSegmentId != mapping.mediaSegmentId) {
        return {MapStatus::NeedsNewSegment, std::nullopt};
    }

    std::uint64_t target = mapping.targetAnchorClockTimeNs;
    if (media.mediaTimeNs >= mapping.sourceAnchorTimeNs) {
        const auto delta = media.mediaTimeNs - mapping.sourceAnchorTimeNs;
        if (delta > std::numeric_limits<std::uint64_t>::max() - target) {
            return {MapStatus::Rejected, std::nullopt};
        }
        target += delta;
    } else {
        const auto delta = mapping.sourceAnchorTimeNs - media.mediaTimeNs;
        if (delta > target) {
            return {MapStatus::Rejected, std::nullopt};
        }
        target -= delta;
    }

    PresentationClockTarget result;
    result.presentationClockEpoch = mapping.presentationClockEpoch;
    result.sessionGeneration = session_.generation;
    result.trackGeneration = mapping.track.generation;
    result.mapperSegmentId = mapping.mapperSegmentId;
    result.mappingRevision = mapping.mappingRevision;
    result.targetClockTimeNs = target;
    result.durationNs = media.durationNs;
    result.discontinuity = media.discontinuity;
    return {MapStatus::Mapped, result};
}

} // namespace nearcast::presentation
