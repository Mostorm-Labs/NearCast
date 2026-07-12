#include "media/AudioTimeline.h"

#include <cmath>
#include <cstdint>
#include <iostream>

namespace {

int fail(const char* message)
{
    std::cerr << message << '\n';
    return 1;
}

} // namespace

int main()
{
    const auto exactWrap = nearcast::media::extendSeq32(
        0U,
        0xFFFFFFFFU,
        0xFFFFFFFFULL);
    if (exactWrap != 0x100000000ULL) {
        return fail("exact 32-bit sequence wrap should extend to the next epoch");
    }

    const std::uint32_t seqBeforeWrap = 0xFFFFFFFEU;
    std::uint64_t extended = 100;
    extended = nearcast::media::extendSeq32(0xFFFFFFFFU, seqBeforeWrap, extended);
    if (extended != 101) {
        return fail("sequence extension should advance before wrap");
    }
    extended = nearcast::media::extendSeq32(0U, 0xFFFFFFFFU, extended);
    if (extended != 102) {
        return fail("sequence extension should advance across wrap");
    }
    extended = nearcast::media::extendSeq32(0xFFFFFFFFU, 0U, extended);
    if (extended != 101) {
        return fail("sequence extension should handle one packet before the wrap point");
    }

    if (nearcast::media::deltaU64AsI64(1001, 1000) != 1 ||
        nearcast::media::deltaU64AsI64(999, 1000) != -1) {
        return fail("unsigned timeline deltas should preserve their signed direction");
    }

    const auto packetUs = nearcast::media::samplesToUs(1024, 48000);
    if (packetUs != 21333) {
        return fail("one AAC packet should convert to the expected duration");
    }
    const auto tenPacketsUs = nearcast::media::samplesToUs(1024 * 10, 48000);
    if (tenPacketsUs != 213333) {
        return fail("sample conversion should preserve integer precision across packets");
    }
    if (nearcast::media::samplesToUs(1024, 0) != 0) {
        return fail("zero sample rate should return a neutral duration");
    }

    const auto ppm = nearcast::media::driftPpm(1001000, 1000000);
    if (std::fabs(ppm - 1000.0) >= 0.001) {
        return fail("drift conversion should report the expected ppm");
    }

    return 0;
}
