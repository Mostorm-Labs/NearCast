#pragma once
#include <windows.h>

namespace nearcast::ui {
// The Win32 layered desktop popup has no CSS backdrop. Use compositor blur
// when the host supports it, retaining the same ARGB plate if unavailable.
// The compositor owns its blur radius; the WebView material uses Figma's 50px.
inline bool TryEnableNativeChromeBackdrop(HWND window){
    if(GetWindowLongPtrW(window,GWL_STYLE)&WS_CHILD)return false;
    struct AccentPolicy {int state=3;int flags=2;DWORD gradientColor=0x01000000;int animation=0;};
    struct CompositionData {int attribute=19;void* data;SIZE_T size;};
    using Apply=BOOL(WINAPI*)(HWND,CompositionData*);
    const auto apply=reinterpret_cast<Apply>(GetProcAddress(GetModuleHandleW(L"user32.dll"),"SetWindowCompositionAttribute"));
    if(!apply)return false;
    AccentPolicy accent;CompositionData data{19,&accent,sizeof(accent)};
    return apply(window,&data)!=FALSE;
}
}
