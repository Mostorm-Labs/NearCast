#include "ui/TouchMouseHalo.h"
#include "ui/SelfCaptureGuard.h"
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <cmath>

namespace nearcast::ui {
LRESULT CALLBACK TouchMouseHalo::Procedure(HWND window,UINT message,WPARAM w,LPARAM l){
    if(message==WM_NCHITTEST)return HTTRANSPARENT;
    if(message==WM_MOUSEACTIVATE)return MA_NOACTIVATE;
    if(message==WM_ERASEBKGND)return 1;
    return DefWindowProcW(window,message,w,l);
}
TouchMouseHalo::~TouchMouseHalo(){Stop();}
void TouchMouseHalo::Hide(){if(window_&&IsWindow(window_))ShowWindow(window_,SW_HIDE);}
void TouchMouseHalo::Stop(){
    if(window_&&IsWindow(window_))DestroyWindow(window_);window_=nullptr;
    if(graphicsToken_){Gdiplus::GdiplusShutdown(graphicsToken_);graphicsToken_=0;}
}
void TouchMouseHalo::Update(HWND presentation,const std::optional<TouchMouseFeedback>& feedback){
    if(!feedback||!presentation||!IsWindowVisible(presentation)||IsIconic(presentation)||GetForegroundWindow()!=presentation){Hide();return;}
    if(!graphicsToken_){Gdiplus::GdiplusStartupInput input;if(Gdiplus::GdiplusStartup(&graphicsToken_,&input,nullptr)!=Gdiplus::Ok){graphicsToken_=0;return;}}
    if(!window_){
        static const auto atom=[](){WNDCLASSW wc{};wc.lpfnWndProc=Procedure;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"NearCastTouchMouseHalo";return RegisterClassW(&wc);}();
        if(!atom&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)return;
        window_=CreateWindowExW(WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,L"NearCastTouchMouseHalo",L"",WS_POPUP,0,0,0,0,presentation,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!window_)return;
        if(!InitializeSelfCaptureGuard(window_)){DestroyWindow(window_);window_=nullptr;return;}
    }
    const double scale=GetDpiForWindow(presentation)/96.0;
    const int size=static_cast<int>(std::ceil(96*scale));
    POINT location{static_cast<LONG>(std::lround(feedback->x)),static_cast<LONG>(std::lround(feedback->y))};ClientToScreen(presentation,&location);location.x-=size/2;location.y-=size/2;
    RECT bounds{};GetClientRect(presentation,&bounds);MapWindowPoints(presentation,nullptr,reinterpret_cast<POINT*>(&bounds),2);
    const int left=std::max<LONG>(bounds.left-location.x,0),top=std::max<LONG>(bounds.top-location.y,0);
    const int right=std::min<LONG>(bounds.right-location.x,size),bottom=std::min<LONG>(bounds.bottom-location.y,size);
    if(left>=right||top>=bottom){Hide();return;}
    BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=size;info.bmiHeader.biHeight=-size;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    HDC screen=GetDC(nullptr),dc=CreateCompatibleDC(screen);void* pixels=nullptr;
    HBITMAP dib=CreateDIBSection(screen,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
    if(!dc||!dib||!pixels){if(dib)DeleteObject(dib);if(dc)DeleteDC(dc);ReleaseDC(nullptr,screen);Hide();return;}
    const auto old=SelectObject(dc,dib);
    {
        using namespace Gdiplus;
        Bitmap bitmap(size,size,size*4,PixelFormat32bppPARGB,static_cast<BYTE*>(pixels));Graphics draw(&bitmap);
        draw.Clear(Color(0,0,0,0));draw.SetSmoothingMode(SmoothingModeAntiAlias);draw.ScaleTransform(static_cast<REAL>(scale),static_cast<REAL>(scale));
        Color color(70,190,255);
        switch(feedback->stage){
        case TouchMouseFeedbackStage::Armed:color=Color(65,210,105);break;
        case TouchMouseFeedbackStage::Dragging:color=Color(105,255,145);break;
        case TouchMouseFeedbackStage::Scrolling:color=Color(255,186,65);break;
        case TouchMouseFeedbackStage::TwoFinger:color=Color(180,130,255);break;
        case TouchMouseFeedbackStage::RightClick:color=Color(255,105,175);break;
        default:break;
        }
        const auto rgb=[&](BYTE alpha){return Color(alpha,color.GetR(),color.GetG(),color.GetB());};
        Pen glow(rgb(32),14),outer(rgb(65),8),base(rgb(110),3),progress(rgb(235),3),spinner(rgb(255),4);
        progress.SetStartCap(LineCapRound);progress.SetEndCap(LineCapRound);spinner.SetStartCap(LineCapRound);spinner.SetEndCap(LineCapRound);
        draw.DrawEllipse(&glow,25.0f,25.0f,46.0f,46.0f);draw.DrawEllipse(&outer,25.0f,25.0f,46.0f,46.0f);draw.DrawEllipse(&base,25.0f,25.0f,46.0f,46.0f);
        const float sweep=static_cast<float>(std::clamp(feedback->progress,0.0,1.0)*360);
        if(sweep>0)draw.DrawArc(&progress,25.0f,25.0f,46.0f,46.0f,-90.0f,sweep);
        draw.DrawArc(&spinner,17.0f,17.0f,62.0f,62.0f,static_cast<float>(feedback->rotation)-90.0f,75.0f);
        SolidBrush center(rgb(150));draw.FillEllipse(&center,45.0f,45.0f,6.0f,6.0f);draw.Flush();
    }
    SIZE dimensions{size,size};POINT origin{};BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
    const bool updated=UpdateLayeredWindow(window_,screen,&location,&dimensions,dc,&origin,0,&blend,ULW_ALPHA)!=FALSE;
    SelectObject(dc,old);DeleteObject(dib);DeleteDC(dc);ReleaseDC(nullptr,screen);
    if(!updated){Hide();return;}
    SetWindowRgn(window_,CreateRectRgn(left,top,right,bottom),FALSE);
    ShowWindow(window_,SW_SHOWNOACTIVATE);
}
}
