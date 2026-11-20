#pragma once
#include "casting/UnifiedCastHost.h"
struct AppOptions;
namespace nearcast::casting {
bool SelectUnifiedProfile(const AppOptions&);
UnifiedCastHostOptions MakeUnifiedAppOptions(const AppOptions&,int showCommand=SW_SHOWNORMAL,
    std::optional<std::filesystem::path> settingsPath=std::nullopt);
} // namespace nearcast::casting
