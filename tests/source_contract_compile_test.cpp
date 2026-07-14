#include <type_traits>

#include "axent/control/control_contract.hpp"
#include "sources/NearCastSource.h"

#if defined(NEARCAST_ENABLE_AXENT_EMBEDDED)
#include "sources/EmbeddedAxentSource.h"
#endif

int main()
{
    using axent::control::ControlStatus;

    static_assert(ControlStatus::success().code == 0x0000);
    static_assert(ControlStatus::not_supported().code == 0x0003);
    static_assert(ControlStatus::invalid_argument().code == 0x000A);
    static_assert(ControlStatus::unavailable().code == 0x000F);
    static_assert(ControlStatus::stream_not_open().code == 0x0506);

#if defined(NEARCAST_ENABLE_AXENT_EMBEDDED)
    static_assert(std::is_base_of_v<nearcast::sources::INearCastSource, nearcast::sources::EmbeddedAxentSource>);
    static_assert(!std::is_abstract_v<nearcast::sources::EmbeddedAxentSource>);
#else
    static_assert(std::has_virtual_destructor_v<nearcast::sources::INearCastSource>);
#endif
    return 0;
}
