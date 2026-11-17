#pragma once
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>
#include "ui/SelfCaptureGuard.h"

namespace nearcast::ui {
// The Win32 layered desktop popup has no CSS backdrop. Use compositor blur
// when the host supports it, retaining the same ARGB plate if unavailable.
// The compositor owns its blur radius; standalone HTML uses Figma's 50px.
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
    explicit ChromeBackdropWindow(bool band=false):band_(band){}
    ~ChromeBackdropWindow(){Stop();}
    void Hide(){if(window_&&IsWindow(window_))ShowWindow(window_,SW_HIDE);for(auto& band:bands_)band->Hide();}
    void Stop(){bands_.clear();parts_.clear();if(window_&&IsWindow(window_))DestroyWindow(window_);window_=nullptr;rounded_=false;partWidth_=partHeight_=0;cornerRadius_=-1;}
    void Update(HWND owner,HWND chrome,RECT rect,bool visible,int cornerRadius=0){
        if(!visible||!owner||!chrome||IsRectEmpty(&rect)||!IsWindowVisible(owner)||IsIconic(owner)){Hide();return;}
        const int width=rect.right-rect.left,height=rect.bottom-rect.top;
        cornerRadius=std::clamp(cornerRadius,0,std::min(width,height)/2);
        if(window_&&rounded_!=(cornerRadius>0))Stop();
        if(!window_){
            static const auto registered=[](){WNDCLASSW wc{};wc.lpfnWndProc=DefWindowProcW;wc.hInstance=GetModuleHandleW(nullptr);
                wc.lpszClassName=L"NearCastChromeMaterialBackdrop";if(!RegisterClassW(&wc)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)return false;
                wc.lpszClassName=L"NearCastChromeMaterialBlurBand";return RegisterClassW(&wc)||GetLastError()==ERROR_CLASS_ALREADY_EXISTS;}();
            if(!registered)return;
            window_=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_LAYERED|WS_EX_TRANSPARENT,
                band_?L"NearCastChromeMaterialBlurBand":L"NearCastChromeMaterialBackdrop",L"NearCast chrome material",WS_POPUP,0,0,0,0,owner,nullptr,GetModuleHandleW(nullptr),nullptr);
            if(!window_)return;
            if(!InitializeSelfCaptureGuard(window_)){DestroyWindow(window_);window_=nullptr;return;}
            rounded_=cornerRadius>0;
            supported_=rounded_?SetLayeredWindowAttributes(window_,0,0,LWA_ALPHA)!=FALSE:TryEnableNativeChromeBackdrop(window_);
        }
        if(!supported_){Hide();return;}
        if(rounded_){
            // Accent blur ignores both HWND and DWM blur regions on Win10.
            // Partition the circle into non-overlapping horizontal bands whose
            // physical bounds stay inside it. Equal adjacent runs share a HWND.
            // The zero-alpha parent-sized marker carries geometry, never blur.
            if(width!=partWidth_||height!=partHeight_||cornerRadius!=cornerRadius_){
                parts_.clear();
                for(int y=0;y<height;++y){
                    const double edge=std::min(y+.5,height-y-.5);
                    const int inset=edge>=cornerRadius?0:static_cast<int>(std::ceil(cornerRadius-std::sqrt(cornerRadius*cornerRadius-(cornerRadius-edge)*(cornerRadius-edge))));
                    if(!parts_.empty()&&parts_.back().left==inset)parts_.back().bottom=y+1;
                    else parts_.push_back({inset,y,width-inset,y+1});
                }
                partWidth_=width;partHeight_=height;cornerRadius_=cornerRadius;
                while(bands_.size()<parts_.size())bands_.push_back(std::make_unique<ChromeBackdropWindow>(true));
                bands_.resize(parts_.size());
            }
            for(std::size_t i=0;i<parts_.size();++i){auto part=parts_[i];OffsetRect(&part,rect.left,rect.top);bands_[i]->Update(owner,chrome,part,true);}
        }
        POINT origin{};ClientToScreen(owner,&origin);OffsetRect(&rect,origin.x,origin.y);
        RECT old{};GetWindowRect(window_,&old);
        const bool resized=width!=old.right-old.left||height!=old.bottom-old.top;
        if(resized&&!rounded_){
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
    bool band_=false,rounded_=false;
    int cornerRadius_=-1;
    int partWidth_=0,partHeight_=0;
    std::vector<RECT> parts_;
    std::vector<std::unique_ptr<ChromeBackdropWindow>> bands_;
};
}
