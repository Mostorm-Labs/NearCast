#include <type_traits>

#include "sources/NearCastSource.h"

#if defined(NEARCAST_ENABLE_AXENT_EMBEDDED)
#include "sources/EmbeddedAxentSource.h"
#endif

int main()
{
#if defined(NEARCAST_ENABLE_AXENT_EMBEDDED)
    static_assert(std::is_base_of_v<nearcast::sources::INearCastSource, nearcast::sources::EmbeddedAxentSource>);
    static_assert(!std::is_abstract_v<nearcast::sources::EmbeddedAxentSource>);
#else
    static_assert(std::has_virtual_destructor_v<nearcast::sources::INearCastSource>);
#endif
    return 0;
}
