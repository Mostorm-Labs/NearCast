#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>

namespace nearcast::media {

inline std::int64_t deltaU64AsI64(std::uint64_t value, std::uint64_t base)
{
    constexpr auto kMax = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (value >= base) {
        return static_cast<std::int64_t>(std::min(value - base, kMax));
    }
    return -static_cast<std::int64_t>(std::min(base - value, kMax));
}

inline std::uint64_t extendSeq32(std::uint32_t seq,
                                 std::uint32_t lastSeq,
                                 std::uint64_t lastExtended)
{
    const std::int64_t delta = static_cast<std::int32_t>(seq - lastSeq);
    if (delta >= 0) {
        return lastExtended + static_cast<std::uint64_t>(delta);
    }

    const auto backwards = static_cast<std::uint64_t>(-delta);
    return backwards > lastExtended ? 0 : lastExtended - backwards;
}

inline std::uint64_t samplesToUs(std::uint64_t samples, std::uint32_t sampleRate)
{
    if (sampleRate == 0) {
        return 0;
    }
    return (samples * 1000000ULL) / sampleRate;
}

inline double driftPpm(std::int64_t cursorDeltaUs, std::uint64_t mediaDeltaUs)
{
    if (mediaDeltaUs == 0) {
        return 0.0;
    }
    return ((static_cast<double>(cursorDeltaUs) / static_cast<double>(mediaDeltaUs)) - 1.0) *
        1000000.0;
}

} // namespace nearcast::media
