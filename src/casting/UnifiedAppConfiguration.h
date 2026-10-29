#pragma once
#include "casting/UnifiedCastHost.h"
struct AppOptions;
namespace nearcast::casting {
// Profile selection only reads settings. The selected host owns the one writer
// lease. No device/media/service lifecycle changes occur during selection.
std::filesystem::path AppPresentationSettingsPath(const AppOptions&);
bool SelectUnifiedProfile(const AppOptions&);
UnifiedCastHostOptions MakeUnifiedAppOptions(const AppOptions&,int showCommand=SW_SHOWNORMAL);
} // namespace nearcast::casting
