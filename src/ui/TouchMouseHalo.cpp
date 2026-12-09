#include "ui/TouchMouseHalo.h"
#include "ui/SelfCaptureGuard.h"
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <cmath>

namespace nearcast::ui {
namespace {
using namespace Gdiplus;

constexpr int touchRadiusDip=15;
constexpr int badgeGapDip=18;
const Color black(255,20,20,20);
const Color white(255,255,255,255);

void RoundedRect(GraphicsPath& path,const RectF& rect,REAL radius){
    const auto diameter=radius*2;
    path.AddArc(rect.X,rect.Y,diameter,diameter,180.f,90.f);
    path.AddArc(rect.GetRight()-diameter,rect.Y,diameter,diameter,270.f,90.f);
    path.AddArc(rect.GetRight()-diameter,rect.GetBottom()-diameter,diameter,diameter,0.f,90.f);
    path.AddArc(rect.X,rect.GetBottom()-diameter,diameter,diameter,90.f,90.f);
    path.CloseFigure();
}

void DrawTouchPoint(Graphics& draw,REAL x,REAL radius,bool filled){
    SolidBrush background(black),foreground(white);
    Pen outline(white,1.5f);
    const auto outer=radius+1.5f;
    draw.FillEllipse(&background,x-outer,-outer,2*outer,2*outer);
    if(filled)draw.FillEllipse(&foreground,x-radius,-radius,2*radius,2*radius);
    else draw.DrawEllipse(&outline,x-radius,-radius,2*radius,2*radius);
}

void DrawProgress(Graphics& draw,int sweep){
    if(sweep==0)return;
    Pen outline(black,4.f),progress(white,2.f);
    for(auto* pen:{&outline,&progress}){
        pen->SetStartCap(LineCapRound);
        pen->SetEndCap(LineCapRound);
        if(sweep==360)draw.DrawEllipse(pen,-11.f,-11.f,22.f,22.f);
        else draw.DrawArc(pen,-11.f,-11.f,22.f,22.f,-90.f,static_cast<REAL>(sweep));
    }
}

void DrawScrollArrow(Graphics& draw,float angle){
    draw.RotateTransform(angle);
    const PointF start[]={{-3,-4},{-8,0},{-3,4}};
    const PointF end[]={{3,-4},{8,0},{3,4}};
    GraphicsPath arrow;
    arrow.AddLines(start,3);
    arrow.StartFigure();
    arrow.AddLine(-8.f,0.f,8.f,0.f);
    arrow.StartFigure();
    arrow.AddLines(end,3);
    Pen outline(black,4.5f),stroke(white,2.f);
    for(auto* pen:{&outline,&stroke}){
        pen->SetLineJoin(LineJoinRound);
        pen->SetStartCap(LineCapRound);
        pen->SetEndCap(LineCapRound);
        draw.DrawPath(pen,&arrow);
    }
}

void DrawMouseButton(Graphics& draw,bool rightPressed){
    GraphicsPath mouse;
    RoundedRect(mouse,RectF(-7.f,-9.f,14.f,18.f),4.f);
    SolidBrush body(white),button(black);
    Pen outline(white,3.5f),stroke(black,1.5f);
    draw.DrawPath(&outline,&mouse);
    draw.FillPath(&body,&mouse);
    const auto clipped=draw.Save();
    draw.SetClip(&mouse);
    draw.FillRectangle(&button,rightPressed?0.f:-7.f,-9.f,7.f,6.5f);
    draw.Restore(clipped);
    draw.DrawPath(&stroke,&mouse);
    draw.DrawLine(&stroke,-7.f,-2.5f,7.f,-2.5f);
    draw.DrawLine(&stroke,0.f,-9.f,0.f,-2.5f);
}
}

bool TouchMouseHalo::PaintState::operator==(const PaintState& other) const{
    return size.cx==other.size.cx&&size.cy==other.size.cy&&touch.x==other.touch.x&&touch.y==other.touch.y&&
        EqualRect(&badge,&other.badge)&&dpi==other.dpi&&stage==other.stage&&sweep==other.sweep&&
        opacity==other.opacity&&scrollAngle==other.scrollAngle;
}

LRESULT CALLBACK TouchMouseHalo::Procedure(HWND window,UINT message,WPARAM w,LPARAM l){
    if(message==WM_NCHITTEST)return HTTRANSPARENT;
    if(message==WM_MOUSEACTIVATE)return MA_NOACTIVATE;
    if(message==WM_ERASEBKGND)return 1;
    return DefWindowProcW(window,message,w,l);
}
TouchMouseHalo::~TouchMouseHalo(){Stop();}
void TouchMouseHalo::Hide(){if(window_&&IsWindowVisible(window_))ShowWindow(window_,SW_HIDE);}
void TouchMouseHalo::Stop(){
    if(window_&&IsWindow(window_))DestroyWindow(window_);window_=nullptr;
    painted_.reset();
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
    PaintState state;
    state.stage=feedback->stage;
    state.dpi=GetDpiForWindow(presentation);
    if(!state.dpi){Hide();return;}
    // Limit the progress animation to 15 arc updates.
    state.sweep=static_cast<int>(std::clamp(feedback->progress,0.0,1.0)*15)*24;
    state.opacity=static_cast<BYTE>(std::lround(feedback->opacity*255));
    state.scrollAngle=static_cast<float>(feedback->scrollAngleDegrees);
    const auto px=[&](int dip){return static_cast<LONG>(MulDiv(dip,state.dpi,96));};
    RECT bounds{};
    POINT origin{};
    if(!GetClientRect(presentation,&bounds)||IsRectEmpty(&bounds)||!ClientToScreen(presentation,&origin)){Hide();return;}
    OffsetRect(&bounds,origin.x,origin.y);
    POINT touch{origin.x+std::lround(feedback->x),origin.y+std::lround(feedback->y)};
    if(state.stage==TouchMouseFeedbackStage::Scrolling){
        // Captured touch can keep scrolling beyond the presentation window.
        touch.x=std::clamp(touch.x,bounds.left,bounds.right-1);
        touch.y=std::clamp(touch.y,bounds.top,bounds.bottom-1);
    }
    const auto radius=px(touchRadiusDip);
    const RECT touchBounds{touch.x-radius,touch.y-radius,touch.x+radius,touch.y+radius};
    RECT popup{};
    if(!IntersectRect(&popup,&touchBounds,&bounds)){Hide();return;}
    if(state.stage==TouchMouseFeedbackStage::Dragging||state.stage==TouchMouseFeedbackStage::Scrolling||state.stage==TouchMouseFeedbackStage::RightClick){
        const auto badgeWidth=std::min(px(26),bounds.right-bounds.left);
        const auto badgeHeight=std::min(px(24),bounds.bottom-bounds.top);
        const auto gap=px(badgeGapDip);
        const auto x=std::clamp(touch.x-badgeWidth/2,bounds.left,bounds.right-badgeWidth);
        auto y=touch.y-gap-badgeHeight;
        if(y<bounds.top)y=touch.y+gap;
        y=std::clamp(y,bounds.top,bounds.bottom-badgeHeight);
        state.badge={x,y,x+badgeWidth,y+badgeHeight};
        UnionRect(&popup,&popup,&state.badge);
    }
    const POINT location{popup.left,popup.top};
    state.size={popup.right-popup.left,popup.bottom-popup.top};
    state.touch={touch.x-popup.left,touch.y-popup.top};
    if(!IsRectEmpty(&state.badge))OffsetRect(&state.badge,-location.x,-location.y);

    if(!painted_||!(*painted_==state)){
        if(!Paint(state,location)){painted_.reset();Hide();return;}
        painted_=state;
    }else if((location.x!=location_.x||location.y!=location_.y)&&
        !SetWindowPos(window_,nullptr,location.x,location.y,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE)){
        Hide();return;
    }
    location_=location;
    if(!IsWindowVisible(window_))ShowWindow(window_,SW_SHOWNOACTIVATE);
}

bool TouchMouseHalo::Paint(const PaintState& state,POINT location){
    const int width=state.size.cx,height=state.size.cy;
    BITMAPINFO info{};
    info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=width;
    info.bmiHeader.biHeight=-height;
    info.bmiHeader.biPlanes=1;
    info.bmiHeader.biBitCount=32;
    info.bmiHeader.biCompression=BI_RGB;
    const auto screen=GetDC(nullptr);
    if(!screen)return false;
    const auto dc=CreateCompatibleDC(screen);
    void* pixels=nullptr;
    const auto dib=CreateDIBSection(screen,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
    const auto previous=dc&&dib?SelectObject(dc,dib):nullptr;
    bool updated=false;
    if(previous&&pixels){
        {
            Bitmap bitmap(width,height,width*4,PixelFormat32bppPARGB,static_cast<BYTE*>(pixels));
            Graphics draw(&bitmap);
            draw.Clear(Color(0,0,0,0));
            draw.SetSmoothingMode(SmoothingModeAntiAlias);
            const auto scale=state.dpi/96.f;
            draw.ScaleTransform(scale,scale);
            const auto atOrigin=draw.Save();
            draw.TranslateTransform(state.touch.x/scale,state.touch.y/scale);
            if(state.stage==TouchMouseFeedbackStage::TwoFinger){
                DrawTouchPoint(draw,-4.f,1.8f,false);
                DrawTouchPoint(draw,4.f,1.8f,false);
            }else{
                const bool dragging=state.stage==TouchMouseFeedbackStage::Dragging;
                const bool tapping=state.stage==TouchMouseFeedbackStage::Tap;
                const auto radius=dragging?5.5f:tapping?4.5f:3.f;
                DrawTouchPoint(draw,0.f,radius,dragging||tapping);
                DrawProgress(draw,state.sweep);
            }
            draw.Restore(atOrigin);
            const RectF badge(state.badge.left/scale,state.badge.top/scale,
                (state.badge.right-state.badge.left)/scale,(state.badge.bottom-state.badge.top)/scale);
            if(state.stage==TouchMouseFeedbackStage::Dragging||state.stage==TouchMouseFeedbackStage::Scrolling||state.stage==TouchMouseFeedbackStage::RightClick){
                draw.TranslateTransform(badge.X+badge.Width/2,badge.Y+badge.Height/2);
                if(state.stage==TouchMouseFeedbackStage::Scrolling)DrawScrollArrow(draw,state.scrollAngle);
                else DrawMouseButton(draw,state.stage==TouchMouseFeedbackStage::RightClick);
            }
            draw.Flush(FlushIntentionSync);
        }
        auto size=state.size;
        POINT bitmapOrigin{};
        BLENDFUNCTION blend{AC_SRC_OVER,0,state.opacity,AC_SRC_ALPHA};
        updated=UpdateLayeredWindow(window_,screen,&location,&size,dc,&bitmapOrigin,0,&blend,ULW_ALPHA)!=FALSE;
    }
    if(previous)SelectObject(dc,previous);
    if(dib)DeleteObject(dib);
    if(dc)DeleteDC(dc);
    ReleaseDC(nullptr,screen);
    return updated;
}
}
