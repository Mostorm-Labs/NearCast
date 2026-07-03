#include <type_traits>

#include "hid/HidAxtpRuntimeHost.h"
#include "sources/NearCastSource.h"

int main()
{
    static_assert(std::is_base_of_v<nearcast::sources::INearCastSource, HidAxtpRuntimeHost>);
    static_assert(!std::is_abstract_v<HidAxtpRuntimeHost>);
    return 0;
}
