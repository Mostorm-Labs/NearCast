#pragma once

#include "resource.h"

#include <algorithm>
#include <windows.h>
#include <winreg.h>

namespace nearcast {
namespace ui {

inline bool IsSystemUsingLightTheme()
{
    DWORD value = 1;
    DWORD valueSize = sizeof(value);
    const LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"SystemUsesLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &valueSize);
    return status != ERROR_SUCCESS || value != 0;
}

inline int CurrentThemeIconResourceId()
{
    // The light glyph is white and is intended for a dark taskbar. The dark
    // glyph is black and is intended for a light taskbar.
    return IsSystemUsingLightTheme() ? IDI_NEARCAST_TASKBAR_DARK : IDI_NEARCAST_TASKBAR_LIGHT;
}

inline HICON LoadCurrentThemeIcon(HINSTANCE instance, int width, int height)
{
    return static_cast<HICON>(LoadImageW(
        instance,
        MAKEINTRESOURCEW(CurrentThemeIconResourceId()),
        IMAGE_ICON,
        std::max(1, width),
        std::max(1, height),
        LR_DEFAULTCOLOR | LR_SHARED));
}

inline bool ApplyCurrentThemeIcon(HWND hwnd)
{
    if (hwnd == nullptr) {
        return false;
    }

    HINSTANCE instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
    if (instance == nullptr) {
        instance = GetModuleHandleW(nullptr);
    }
    const HICON largeIcon = LoadCurrentThemeIcon(
        instance, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
    const HICON smallIcon = LoadCurrentThemeIcon(
        instance, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
    if (largeIcon == nullptr || smallIcon == nullptr) {
        return false;
    }

    SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(largeIcon));
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
    return true;
}

} // namespace ui
} // namespace nearcast
