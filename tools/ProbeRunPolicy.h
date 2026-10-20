#pragma once
#include <cstdint>
namespace nearcast::tools {
inline bool ProbeRunLimitReached(std::uint64_t elapsedMs,unsigned seconds,bool untilClosed) {
    return !untilClosed&&elapsedMs>=static_cast<std::uint64_t>(seconds)*1000;
}
}
