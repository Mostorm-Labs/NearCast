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
    // Both legacy theme resource IDs now contain the same self-contained
    // Figma navy plate and white symbol. Theme changes must not invert it.
    return IsSystemUsingLightTheme() ? IDI_NEARCAST_TASKBAR_DARK : IDI_NEARCAST_TASKBAR_LIGHT;
}

inline HICON LoadCurrentThemeIcon(HINSTANCE instance, int width, int height)
{
    HICON icon = static_cast<HICON>(LoadImageW(
        instance,
        MAKEINTRESOURCEW(CurrentThemeIconResourceId()),
        IMAGE_ICON,
        std::max(1, width),
        std::max(1, height),
        LR_DEFAULTCOLOR | LR_SHARED));
    if (icon == nullptr) {
        icon = LoadIconW(
            instance,
            MAKEINTRESOURCEW(CurrentThemeIconResourceId()));
    }
    return icon;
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
    const auto dpi=GetDpiForWindow(hwnd);
    const HICON largeIcon = LoadCurrentThemeIcon(
        instance, GetSystemMetricsForDpi(SM_CXICON,dpi), GetSystemMetricsForDpi(SM_CYICON,dpi));
    const HICON smallIcon = LoadCurrentThemeIcon(
        instance, GetSystemMetricsForDpi(SM_CXSMICON,dpi), GetSystemMetricsForDpi(SM_CYSMICON,dpi));
    if (largeIcon == nullptr || smallIcon == nullptr) {
        return false;
    }

    // Keep both the per-window icon and its class icon in sync. Windows 11
    // may use the class icon when creating or regrouping the taskbar button;
    // updating only WM_SETICON can otherwise leave the executable's stale
    // application icon visible until the next process restart.
    SetClassLongPtrW(hwnd, GCLP_HICON, reinterpret_cast<LONG_PTR>(largeIcon));
    SetClassLongPtrW(hwnd, GCLP_HICONSM, reinterpret_cast<LONG_PTR>(smallIcon));
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(largeIcon));
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
    return true;
}

} // namespace ui
} // namespace nearcast
