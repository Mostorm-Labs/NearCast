#include "ui/AirPlayPasswordToast.h"
#include "ui/ChromeMaterialSurface.h"
#include "ui/NearHubGlass.h"
#include "ui/NativeChromeBackdrop.h"
#include "ui/SelfCaptureGuard.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>

namespace nearcast::ui {
namespace {
std::wstring wide(const std::string& s){
    const int n=MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0);
    std::wstring result(n,0);MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),result.data(),n);return result;
}
bool same(const std::vector<PairingCodeEntry>& a,const std::vector<PairingCodeEntry>& b){
    if(a.size()!=b.size())return false;
    for(std::size_t i=0;i<a.size();++i)if(a[i].label!=b[i].label||a[i].code!=b[i].code)return false;
    return true;
}
void CompactStripPath(Gdiplus::GraphicsPath& path,int width,int height,unsigned dpi){
    // Retain the external bounds, with a subtle 4 DIP shoulder and 8 DIP foot.
    // Keep floating-point curves through rasterization; no integer HRGN paint.
    const float edge=.5f,right=width-edge,bottom=height-edge;
    const float shoulder=std::min({4.f*dpi/96.f,width/4.f,height/3.f});
    const float lower=std::min({8.f*dpi/96.f,(width-2*shoulder)/2.f,height-shoulder-1.f});
    const float sk=shoulder*.55228475f,bk=lower*.55228475f;
    path.StartFigure();path.AddLine(edge,edge,right,edge);
    path.AddBezier(right,edge,right-sk,edge,right-shoulder,edge+shoulder-sk,right-shoulder,edge+shoulder);
    path.AddLine(right-shoulder,edge+shoulder,right-shoulder,bottom-lower);
    path.AddBezier(right-shoulder,bottom-lower,right-shoulder,bottom-lower+bk,right-shoulder-lower+bk,bottom,right-shoulder-lower,bottom);
    path.AddLine(right-shoulder-lower,bottom,edge+shoulder+lower,bottom);
    path.AddBezier(edge+shoulder+lower,bottom,edge+shoulder+lower-bk,bottom,edge+shoulder,bottom-lower+bk,edge+shoulder,bottom-lower);
    path.AddLine(edge+shoulder,bottom-lower,edge+shoulder,edge+shoulder);
    path.AddBezier(edge+shoulder,edge+shoulder,edge+shoulder,edge+shoulder-sk,edge+sk,edge,edge,edge);path.CloseFigure();
}
}
AirPlayPasswordToast::~AirPlayPasswordToast(){Stop();}
void AirPlayPasswordToast::Hide(){
    if(window_)ShowWindow(window_,SW_HIDE);
    passwords_.clear();offset_=0;
}
void AirPlayPasswordToast::Stop(){
    Hide();if(window_)DestroyWindow(window_);window_=nullptr;
    if(graphicsToken_){Gdiplus::GdiplusShutdown(graphicsToken_);graphicsToken_=0;}
}
bool AirPlayPasswordToast::OverlapsStrip(HWND presentation,const ControlRect& banner)const{
    if(!window_||!IsWindowVisible(window_)||banner.width<=0||banner.height<=0)return false;
    RECT popup{},intersection{};POINT origin{};
    if(!GetWindowRect(window_,&popup)||!ClientToScreen(presentation,&origin))return false;
    const RECT strip{origin.x+static_cast<LONG>(std::floor(banner.x)),origin.y+static_cast<LONG>(std::floor(banner.y)),
        origin.x+static_cast<LONG>(std::ceil(banner.x+banner.width)),origin.y+static_cast<LONG>(std::ceil(banner.y+banner.height))};
    return IntersectRect(&intersection,&popup,&strip)!=FALSE;
}
void AirPlayPasswordToast::Update(HWND presentation,bool display,const std::vector<PairingCodeEntry>& input){
    std::vector<PairingCodeEntry> next;
    if(display){
        if(!webcast_)next=AirPlayPasswordEntries(input);
        else for(const auto& entry:input)if((fingerprint_?entry.label.rfind("NearCast device fingerprint",0)==0:entry.label.rfind("WebCast",0)==0)&&
            (fingerprint_?entry.code.size()==64:entry.code.size()==4)&&
            std::all_of(entry.code.begin(),entry.code.end(),[&](unsigned char c){return fingerprint_?((c>='0'&&c<='9')||(c>='A'&&c<='F')||(c>='a'&&c<='f')):((c>='0'&&c<='9')||(c>='A'&&c<='Z')||(c>='a'&&c<='z'));})){
                next.push_back({entry.label,entry.code,{}});break;
            }
    }
    if(next.empty()){Hide();return;}
    MONITORINFO monitor{sizeof(monitor)};
    if(!GetMonitorInfoW(MonitorFromWindow(presentation,MONITOR_DEFAULTTONEAREST),&monitor)){Hide();return;}
    const auto dpi=GetDpiForWindow(presentation);
    const bool changed=!same(passwords_,next)||dpi_!=dpi;
    passwords_=std::move(next);dpi_=dpi;
    const auto px=[&](int value){return MulDiv(value,dpi_,96);};
    const RECT area=monitor.rcWork;
    const int workWidth=static_cast<int>(area.right-area.left),workHeight=static_cast<int>(area.bottom-area.top);
    if(workWidth<=px(24)||workHeight<px(PairingStripHeightDip+24)){Hide();return;}
    const int width=std::min(px(fingerprint_?440:360),workWidth-px(24)),height=px(fingerprint_?136:PairingStripHeightDip);
    // One screen anchor in every presentation state. Do not move the island
    // between a window's client area and monitor space on maximize/restore.
    const int x=area.left+(area.right-area.left-width)/2,y=area.top;
    visibleEntries_=std::max(1,std::min(static_cast<int>(passwords_.size()),width/std::max(1,px(160))));
    offset_=std::clamp(offset_,0,std::max(0,static_cast<int>(passwords_.size())-visibleEntries_));
    const bool created=!window_;
    if(created){
        WNDCLASSW wc{};wc.lpfnWndProc=Procedure;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=fingerprint_?L"NearCastTrustFingerprintToast":webcast_?L"NearCastWebCastCodeToast":L"NearCastAirPlayPasswordToast";
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);RegisterClassW(&wc);
        // No owner: a minimized presentation must not suppress its auth prompt.
        window_=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST|WS_EX_LAYERED,wc.lpszClassName,
            fingerprint_?L"NearHub Cast device fingerprint":webcast_?L"NearHub Cast WebCast code":L"NearHub Cast AirPlay password",WS_POPUP,0,0,width,height,nullptr,nullptr,wc.hInstance,this);
        if(!window_)return;
        if(!InitializeSelfCaptureGuard(window_)){DestroyWindow(window_);window_=nullptr;return;}
        TryEnableNativeChromeBackdrop(window_);
        // Per-pixel title material: only the black plate is 55% opaque. Text remains
        // fully legible; the window does not dim all of its content uniformly.
    }
    RECT old{};GetWindowRect(window_,&old);
    const bool moved=old.left!=x||old.top!=y||old.right-old.left!=width||old.bottom-old.top!=height;
    if(moved||changed||!IsWindowVisible(window_)){
        SetWindowPos(window_,HWND_TOPMOST,x,y,width,height,SWP_NOACTIVATE);
        if(!Paint()){Hide();return;}
    }
    ShowWindow(window_,SW_SHOWNOACTIVATE);
}
void AirPlayPasswordToast::Scroll(int rows){
    const auto next=std::clamp(offset_+rows,0,std::max(0,static_cast<int>(passwords_.size())-visibleEntries_));
    if(next!=offset_){offset_=next;if(!Paint())Hide();}
}
bool AirPlayPasswordToast::Paint(){
    if(!graphicsToken_){Gdiplus::GdiplusStartupInput input;if(Gdiplus::GdiplusStartup(&graphicsToken_,&input,nullptr)!=Gdiplus::Ok){graphicsToken_=0;return false;}}
    RECT client{};if(!GetClientRect(window_,&client)||client.right<=0||client.bottom<=0)return false;
    const auto output=GetDC(window_);ChromeMaterialSurface surface(output,client.right,client.bottom);
    if(output)ReleaseDC(window_,output);if(!surface.Valid())return false;
    Gdiplus::GraphicsPath island;CompactStripPath(island,client.right,client.bottom,dpi_);
    surface.Path(island,RGB(0,0,0),ChromeTitleAlpha);
    surface.Path(island,RGB(255,255,255),ChromeStrokeAlpha,std::max(1.f,dpi_/96.f));
    const auto px=[&](int value){return MulDiv(value,dpi_,96);};
    const auto text=[&](const std::wstring& value,RECT r,int size,COLORREF color,const wchar_t* face,int weight){
        surface.Text(value,r,px(size),color,face,weight);
    };
    for(int column=0;column<visibleEntries_&&offset_+column<static_cast<int>(passwords_.size());++column){
        const auto& entry=passwords_[offset_+column];
        const int left=column*client.right/visibleEntries_+px(8),right=(column+1)*client.right/visibleEntries_-px(8);
        if(fingerprint_){
            text(wide(entry.label),{left,px(7),right,px(25)},12,RGB(148,163,184),L"Segoe UI",FW_NORMAL);
            for(unsigned row=0;row<4;++row){
                auto value=entry.code.substr(row*16,16);value.insert(12," ");value.insert(8," ");value.insert(4," ");
                text(wide(value),{left,px(29+row*23),right,px(52+row*23)},17,RGB(255,255,255),L"Consolas",FW_SEMIBOLD);
            }
            continue;
        }
        text(wide(entry.label),{left,px(7),right,px(23)},11,RGB(148,163,184),L"Segoe UI",FW_NORMAL);
        surface.Text(wide(entry.code),{left,px(23),right,px(49)},px(24),RGB(255,255,255),L"Consolas",FW_SEMIBOLD,px(3));
    }
    return surface.Present(window_);
}
LRESULT CALLBACK AirPlayPasswordToast::Procedure(HWND window,UINT message,WPARAM w,LPARAM l){
    auto* self=reinterpret_cast<AirPlayPasswordToast*>(GetWindowLongPtrW(window,GWLP_USERDATA));
    if(message==WM_NCCREATE){self=static_cast<AirPlayPasswordToast*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));}
    if(!self)return DefWindowProcW(window,message,w,l);
    if(message==WM_MOUSEACTIVATE)return MA_NOACTIVATE;
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_PAINT){PAINTSTRUCT paint{};BeginPaint(window,&paint);if(!self->Paint())self->Hide();EndPaint(window,&paint);return 0;}
    if(message==WM_MOUSEWHEEL){self->Scroll(GET_WHEEL_DELTA_WPARAM(w)>0?-1:1);return 0;}
    if(message==WM_CLOSE){self->Hide();return 0;}
    return DefWindowProcW(window,message,w,l);
}
}
