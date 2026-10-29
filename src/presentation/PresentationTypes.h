#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace nearcast::presentation {

enum class MediaKind {
    Video,
    Audio,
};

enum class MapStatus {
    Mapped,
    Stale,
    NeedsNewSegment,
    Rejected,
};

struct SessionKey {
    std::string id;
    std::uint64_t generation = 0;
};

inline bool operator==(const SessionKey& lhs, const SessionKey& rhs)
{
    return lhs.id == rhs.id && lhs.generation == rhs.generation;
}

inline bool operator!=(const SessionKey& lhs, const SessionKey& rhs)
{
    return !(lhs == rhs);
}

struct TrackKey {
    SessionKey session;
    std::string id;
    std::uint64_t generation = 0;
};

inline bool operator==(const TrackKey& lhs, const TrackKey& rhs)
{
    return lhs.session == rhs.session && lhs.id == rhs.id &&
        lhs.generation == rhs.generation;
}

inline bool operator!=(const TrackKey& lhs, const TrackKey& rhs)
{
    return !(lhs == rhs);
}

struct PresentationClockSnapshot {
    std::uint64_t presentationClockEpoch = 0;
    std::uint64_t nowClockTimeNs = 0;
};

struct RecoveredMediaTime {
    SessionKey session;
    TrackKey track;
    std::string syncDomainId;
    std::uint64_t mediaSegmentId = 0;
    std::uint64_t mediaTimeNs = 0;
    std::uint64_t durationNs = 0;
    bool discontinuity = false;
};

struct PresentationClockTarget {
    std::uint64_t presentationClockEpoch = 0;
    std::uint64_t sessionGeneration = 0;
    std::uint64_t trackGeneration = 0;
    std::uint64_t mapperSegmentId = 0;
    std::uint64_t mappingRevision = 0;
    std::uint64_t targetClockTimeNs = 0;
    std::uint64_t durationNs = 0;
    bool discontinuity = false;
};

struct MapResult {
    MapStatus status = MapStatus::Rejected;
    std::optional<PresentationClockTarget> target;
};

struct PipelineTimeSnapshot {
    MediaKind mediaKind = MediaKind::Video;
    std::uint64_t pipelineEpoch = 0;
    std::uint64_t pipelineBaseTimeNs = 0;
    std::uint64_t activeSegmentRevision = 0;
};

struct PipelineTimestamp {
    std::uint64_t pipelineEpoch = 0;
    std::uint64_t ptsNs = 0;
    std::uint64_t dtsNs = 0;
    std::uint64_t durationNs = 0;
    std::uint64_t segmentRevision = 0;
    bool discontinuity = false;
};

struct PipelineMapResult {
    MapStatus status = MapStatus::Rejected;
    std::optional<PipelineTimestamp> timestamp;
};

using SlotId = std::uint32_t;

struct PresentationSlot {
    SlotId slotId = 0;
    std::uint64_t bindingGeneration = 0;
    std::optional<SessionKey> occupant;
    std::optional<std::uint64_t> admissionSequence;
};

inline bool operator==(const PresentationSlot& lhs, const PresentationSlot& rhs)
{
    return lhs.slotId == rhs.slotId &&
        lhs.bindingGeneration == rhs.bindingGeneration &&
        lhs.occupant == rhs.occupant &&
        lhs.admissionSequence == rhs.admissionSequence;
}

struct SlotReservationToken {
    std::uint64_t reservationId = 0;
    SessionKey candidate;
    SlotId slotId = 0;
    std::uint64_t expectedBindingGeneration = 0;
    std::optional<SessionKey> victim;
};

inline bool operator==(const SlotReservationToken& lhs,
                       const SlotReservationToken& rhs)
{
    return lhs.reservationId == rhs.reservationId &&
        lhs.candidate == rhs.candidate && lhs.slotId == rhs.slotId &&
        lhs.expectedBindingGeneration == rhs.expectedBindingGeneration &&
        lhs.victim == rhs.victim;
}

} // namespace nearcast::presentation
