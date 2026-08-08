#include <cstdint>
#include <iostream>
#include <limits>

#include "av_sync_diagnostics.h"

namespace {

int failures = 0;

void Expect(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

} // namespace

int main()
{
    using namespace uxplay_av_sync;

    SessionClockState state;
    const std::uint64_t first = MapSessionTimestamp(state, 1000000000ULL, 5000000000ULL);
    Expect(first == 5010000000ULL,
           "session anchor must place the first timestamp ten milliseconds ahead");
    Expect(MapSessionTimestamp(state, 1250000000ULL, 9000000000ULL) == 5260000000ULL,
           "session anchor must preserve source timestamp deltas without reanchoring");
    Expect(MapSessionTimestamp(state, 900000000ULL, 9000000000ULL) == 4910000000ULL,
           "session anchor must preserve a backwards source delta without changing the anchor");

    Expect(SamplesComparable(1000000ULL, 1500000ULL),
           "samples exactly 500 ms apart must be comparable");
    Expect(!SamplesComparable(1000000ULL, 1500001ULL),
           "samples more than 500 ms apart must not be compared");
    Expect(!SamplesComparable(0, 1), "missing samples must not be compared");

    Expect(SignedDelta(200, 100) == 100, "positive timestamp deltas must be preserved");
    Expect(SignedDelta(100, 200) == -100, "negative timestamp deltas must be preserved");
    Expect(SaturatingAdd(std::numeric_limits<std::uint64_t>::max() - 1, 2) ==
               std::numeric_limits<std::uint64_t>::max(),
           "timestamp addition must saturate on overflow");
    Expect(SaturatingSubtract(std::numeric_limits<std::int64_t>::max(), -1) ==
               std::numeric_limits<std::int64_t>::max(),
           "signed diagnostic subtraction must saturate on overflow");

    if (failures != 0) {
        return 1;
    }
    std::cout << "UxPlay A/V sync diagnostics tests passed\n";
    return 0;
}
