#pragma once
#include <windows.h>
#include <algorithm>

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

// Win10 accent blur can ignore a full-canvas HWND's clipping region. Keep each
// backdrop physically bounded to one material panel, underneath the HTML text.
// No video/desktop readback, duplicated video path, or per-frame CPU image copy.
class ChromeBackdropWindow {
public:
    ~ChromeBackdropWindow(){Stop();}
    void Hide(){if(window_&&IsWindow(window_))ShowWindow(window_,SW_HIDE);}
    void Stop(){if(window_&&IsWindow(window_))DestroyWindow(window_);window_=nullptr;}
    void Update(HWND owner,HWND chrome,RECT rect,bool visible){
        if(!visible||!owner||!chrome||IsRectEmpty(&rect)||!IsWindowVisible(owner)||IsIconic(owner)){Hide();return;}
        if(!window_){
            static const auto atom=[](){WNDCLASSW wc{};wc.lpfnWndProc=DefWindowProcW;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"NearCastChromeMaterialBackdrop";return RegisterClassW(&wc);}();
            if(!atom&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)return;
            window_=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_LAYERED|WS_EX_TRANSPARENT,
                L"NearCastChromeMaterialBackdrop",L"NearCast chrome material",WS_POPUP,0,0,0,0,owner,nullptr,GetModuleHandleW(nullptr),nullptr);
            if(!window_)return;
            supported_=TryEnableNativeChromeBackdrop(window_);
        }
        if(!supported_){Hide();return;}
        POINT origin{};ClientToScreen(owner,&origin);OffsetRect(&rect,origin.x,origin.y);
        const int width=rect.right-rect.left,height=rect.bottom-rect.top;
        RECT old{};GetWindowRect(window_,&old);
        if(width!=old.right-old.left||height!=old.bottom-old.top){
            const auto screen=GetDC(nullptr),dc=CreateCompatibleDC(screen);
            BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=width;info.bmiHeader.biHeight=-height;
            info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;void* pixels=nullptr;
            const auto bitmap=CreateDIBSection(screen,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
            bool rendered=false;
            if(dc&&bitmap&&pixels){
                // Keep a real compositor node: a completely zero-alpha layered
                // window can be culled before its backdrop effect is evaluated.
                const auto selected=SelectObject(dc,bitmap);std::fill_n(static_cast<DWORD*>(pixels),std::size_t(width)*height,DWORD(0x01000000));
                POINT source{},destination{rect.left,rect.top};SIZE dimensions{width,height};BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
                rendered=UpdateLayeredWindow(window_,screen,&destination,&dimensions,dc,&source,0,&blend,ULW_ALPHA)!=FALSE;
                SelectObject(dc,selected);
            }
            if(bitmap)DeleteObject(bitmap);if(dc)DeleteDC(dc);if(screen)ReleaseDC(nullptr,screen);
            if(!rendered){Hide();return;}
        }
        const bool ownerTopmost=(GetWindowLongPtrW(owner,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0;
        const bool bandChanged=bool((GetWindowLongPtrW(window_,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0)!=ownerTopmost;
        if(bandChanged)SetWindowPos(window_,ownerTopmost?HWND_TOPMOST:HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOOWNERZORDER);
        if(bandChanged||!EqualRect(&rect,&old)||!IsWindowVisible(window_))
            SetWindowPos(window_,chrome,rect.left,rect.top,width,height,SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_SHOWWINDOW);
    }
private:
    HWND window_=nullptr;
    bool supported_=false;
};
}
