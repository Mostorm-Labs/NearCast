#include "media/AudioTimeline.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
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

    using Timeline = nearcast::media::AudioTimelineState;
    using Clock = Timeline::Clock;
    const auto tick = std::chrono::microseconds(packetUs);
    const auto start = Clock::time_point(std::chrono::seconds(10));
    constexpr std::uint64_t baseCursor = 4'000'000ULL;

    Timeline timeline;
    timeline.open(7, 48000);
    std::uint64_t resets = 0;
    for (std::uint32_t i = 0; i < 600; ++i) {
        const auto cursor =
            baseCursor + nearcast::media::samplesToUs(1024ULL * i, 48000);
        const auto result = timeline.notePacket(
            7, i, cursor, false, start + tick * i);
        if (!result.accepted || result.reset) {
            return fail("continuous AAC packets should not reset the audio timeline");
        }
        resets += result.reset ? 1ULL : 0ULL;
    }
    if (resets != 0 || !timeline.driftValid ||
        std::fabs(timeline.driftPpm) > 1.0) {
        return fail("continuous AAC clock should converge without false drift");
    }

    constexpr std::uint64_t injectedJumpUs = 8'157'667ULL;
    const auto expectedCursor600 =
        baseCursor + nearcast::media::samplesToUs(1024ULL * 600ULL, 48000);
    const auto jumpedCursor = expectedCursor600 + injectedJumpUs;
    const auto jump = timeline.notePacket(
        7, 600, jumpedCursor, false, start + tick * 600);
    if (!jump.accepted || !jump.reset ||
        jump.discontinuity !=
            nearcast::media::AudioTimelineDiscontinuity::CursorMismatch) {
        return fail("8.157667s cursor jump should reset exactly once");
    }
    const auto afterJump = timeline.notePacket(
        7,
        601,
        jumpedCursor + packetUs,
        false,
        start + tick * 601);
    if (!afterJump.accepted || afterJump.reset ||
        std::llabs(afterJump.cursorErrorUs) >
            static_cast<long long>(packetUs * 2ULL)) {
        return fail("packet after cursor reset should stay within two AAC packets");
    }
    if (timeline.driftValid || std::fabs(timeline.driftPpm) > 0.001) {
        return fail("cursor discontinuity should reset the drift estimator");
    }

    // A valid device sampling timestamp is the media timeline.  Sequence /
    // sample arithmetic remains a continuity check and must not overwrite a
    // timestamp that is intentionally offset from the receiver's prediction.
    Timeline timestampPrimary;
    timestampPrimary.open(12, 48000);
    const auto firstTimestamp = timestampPrimary.notePacket(
        12, 10, 90'000'000ULL, false, start, false, true);
    const auto secondTimestamp = timestampPrimary.notePacket(
        12, 11, 90'021'333ULL, false, start + tick, false, true);
    if (!firstTimestamp.accepted || !secondTimestamp.accepted ||
        firstTimestamp.mediaUs != 90'000'000ULL ||
        secondTimestamp.mediaUs != 90'021'333ULL) {
        return fail("valid device timestamps must remain the audio media timeline");
    }

    const auto paused = timeline.notePacket(
        7,
        602,
        jumpedCursor + packetUs * 2ULL,
        false,
        start + tick * 601 + std::chrono::seconds(32));
    if (!paused.reset ||
        paused.discontinuity !=
            nearcast::media::AudioTimelineDiscontinuity::ArrivalGap) {
        return fail("32 second arrival pause should reset the audio timeline");
    }

    const auto duplicate = timeline.notePacket(
        7,
        602,
        jumpedCursor + packetUs * 2ULL,
        false,
        start + tick * 601 + std::chrono::seconds(32) + tick);
    if (duplicate.accepted || duplicate.reset) {
        return fail("duplicate audio sequence should be dropped without another reset");
    }

    const auto gap = timeline.notePacket(
        7,
        604,
        jumpedCursor + packetUs * 4ULL,
        false,
        start + tick * 601 + std::chrono::seconds(32) + tick * 2);
    if (!gap.accepted || !gap.reset ||
        gap.discontinuity !=
            nearcast::media::AudioTimelineDiscontinuity::SequenceGap) {
        return fail("forward audio sequence gap should re-anchor once");
    }

    const auto coalescedGap = timeline.notePacket(
        7,
        606,
        jumpedCursor + packetUs * 6ULL,
        false,
        start + tick * 601 + std::chrono::seconds(32) + tick * 3,
        true);
    if (!coalescedGap.accepted || coalescedGap.reset ||
        coalescedGap.discontinuity !=
            nearcast::media::AudioTimelineDiscontinuity::None ||
        timeline.lastSeq != 606U) {
        return fail("a coalesced ingress gap should re-anchor without a second reset");
    }

    const auto backwards = timeline.notePacket(
        7,
        603,
        jumpedCursor + packetUs * 5ULL,
        false,
        start + tick * 601 + std::chrono::seconds(32) + tick * 3);
    if (backwards.accepted || backwards.reset) {
        return fail("backwards audio sequence should be dropped without resetting");
    }

    const auto explicitRestart = timeline.notePacket(
        7,
        1,
        40'000'000ULL,
        true,
        start + tick * 601 + std::chrono::seconds(32) + tick * 4);
    if (!explicitRestart.accepted || !explicitRestart.reset ||
        explicitRestart.discontinuity !=
            nearcast::media::AudioTimelineDiscontinuity::Explicit ||
        timeline.lastSeq != 1U || timeline.anchorCursorUs != 40'000'000ULL) {
        return fail("explicit discontinuity must re-anchor before backwards-sequence rejection");
    }
    const auto afterExplicitRestart = timeline.notePacket(
        7,
        2,
        40'000'000ULL + packetUs,
        false,
        start + tick * 601 + std::chrono::seconds(32) + tick * 5);
    if (!afterExplicitRestart.accepted || afterExplicitRestart.reset) {
        return fail("explicit restart should reset only once");
    }

    Timeline wrapping;
    wrapping.open(9, 48000);
    const auto wrap0 = wrapping.notePacket(
        9, 0xFFFFFFFEU, 1'000'000ULL, false, start);
    const auto wrap1 = wrapping.notePacket(
        9, 0xFFFFFFFFU, 1'000'000ULL + packetUs, false, start + tick);
    const auto wrap2 = wrapping.notePacket(
        9, 0U, 1'000'000ULL + packetUs * 2ULL, false, start + tick * 2);
    if (!wrap0.accepted || !wrap1.accepted || !wrap2.accepted ||
        wrap0.reset || wrap1.reset || wrap2.reset) {
        return fail("32-bit audio sequence wrap should remain continuous");
    }

    return 0;
}
