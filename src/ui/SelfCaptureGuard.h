#pragma once
#include <windows.h>

namespace nearcast::ui {
// Explicit process-local opt-in for same-machine display-capture debugging.
// Ordinary receiver windows remain recordable when this is not requested.
inline bool SelfCaptureGuardEnabled(){
    static const bool enabled=[](){wchar_t value[2]{};return GetEnvironmentVariableW(L"NEARCAST_SELF_CAPTURE_GUARD",value,2)==1&&value[0]==L'1';}();
    return enabled;
}
// Call once on a newly created, still hidden HWND, before any layered paint.
inline bool InitializeSelfCaptureGuard(HWND window){
    if(!SelfCaptureGuardEnabled())return true;
    if(!window||(GetWindowLongPtrW(window,GWL_STYLE)&WS_CHILD)){SetLastError(ERROR_INVALID_PARAMETER);return false;}
    // Per-pixel layered HWNDs have no redirected surface for this API. Set
    // affinity before enabling layering, then let the normal first paint create
    // its surface. Toggling an already painted layered HWND loses its bitmap.
    const auto styles=GetWindowLongPtrW(window,GWL_EXSTYLE);
    const bool layered=(styles&WS_EX_LAYERED)!=0;
    const auto setStyles=[&](LONG_PTR value){SetLastError(ERROR_SUCCESS);return SetWindowLongPtrW(window,GWL_EXSTYLE,value)!=0||GetLastError()==ERROR_SUCCESS;};
    if(layered&&!setStyles(styles&~WS_EX_LAYERED))return false;
    // WDA_EXCLUDEFROMCAPTURE (Windows 10 2004+). Every independent popup
    // needs its own affinity: excluding its owner does not exclude its pixels.
    const bool applied=SetWindowDisplayAffinity(window,0x00000011)!=FALSE;
    const auto error=GetLastError();
    if(layered&&!setStyles(styles))return false;
    if(!applied)SetLastError(error);
    return applied;
}
}
