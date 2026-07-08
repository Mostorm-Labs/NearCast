#include "media/AudioTimeline.h"

#include <cassert>
#include <cmath>
#include <cstdint>

int main()
{
    const std::uint32_t seqBeforeWrap = 0xFFFFFFFEU;
    std::uint64_t extended = 100;
    extended = nearcast::media::extendSeq32(0xFFFFFFFFU, seqBeforeWrap, extended);
    assert(extended == 101);
    extended = nearcast::media::extendSeq32(0U, 0xFFFFFFFFU, extended);
    assert(extended == 102);

    const auto packetUs = nearcast::media::samplesToUs(1024, 48000);
    assert(packetUs == 21333);
    const auto tenPacketsUs = nearcast::media::samplesToUs(1024 * 10, 48000);
    assert(tenPacketsUs == 213333);

    const auto ppm = nearcast::media::driftPpm(1001000, 1000000);
    assert(std::fabs(ppm - 1000.0) < 0.001);

    return 0;
}
