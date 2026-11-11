#include "ui/AirPlayPasswordToast.h"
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
HRGN WaterdropIsland(int width,int height,unsigned dpi){
    // Concave shoulders flow from the screen edge into the narrower body;
    // convex lower corners round it back out. The window's region, rather
    // than a painted backing rectangle, owns the complete silhouette.
    const int shoulder=std::max(1,std::min({MulDiv(16,dpi,96),width/4,height/3}));
    const int lower=std::max(1,std::min({MulDiv(20,dpi,96),(width-2*shoulder)/2,height-shoulder}));
    const int sk=static_cast<int>(std::lround(shoulder*.55228475)),bk=static_cast<int>(std::lround(lower*.55228475));
    const auto dc=CreateCompatibleDC(nullptr);if(!dc)return nullptr;
    const auto curve=[&](LONG x1,LONG y1,LONG x2,LONG y2,LONG x,LONG y){
        const POINT points[]={{x1,y1},{x2,y2},{x,y}};return PolyBezierTo(dc,points,3)!=FALSE;
    };
    const bool path=BeginPath(dc)&&MoveToEx(dc,0,0,nullptr)&&LineTo(dc,width,0)&&
        curve(width-sk,0,width-shoulder,shoulder-sk,width-shoulder,shoulder)&&
        LineTo(dc,width-shoulder,height-lower)&&
        curve(width-shoulder,height-lower+bk,width-shoulder-lower+bk,height,width-shoulder-lower,height)&&
        LineTo(dc,shoulder+lower,height)&&
        curve(shoulder+lower-bk,height,shoulder,height-lower+bk,shoulder,height-lower)&&
        LineTo(dc,shoulder,shoulder)&&curve(shoulder,shoulder-sk,sk,0,0,0)&&CloseFigure(dc)&&EndPath(dc);
    const auto region=path?PathToRegion(dc):nullptr;
    if(!path)AbortPath(dc);DeleteDC(dc);return region;
}
}
AirPlayPasswordToast::~AirPlayPasswordToast(){Stop();}
void AirPlayPasswordToast::Hide(){
    if(window_)ShowWindow(window_,SW_HIDE);
    passwords_.clear();offset_=0;
}
void AirPlayPasswordToast::Stop(){Hide();if(window_)DestroyWindow(window_);window_=nullptr;}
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
        // One translucent island. No DWM/Acrylic or child WebView backing.
        SetLayeredWindowAttributes(window_,0,220,LWA_ALPHA);
    }
    RECT old{};GetWindowRect(window_,&old);
    const bool moved=old.left!=x||old.top!=y||old.right-old.left!=width||old.bottom-old.top!=height;
    if(moved||created){
        const auto island=WaterdropIsland(width,height,dpi_);
        if(!island){Hide();return;}
        if(!SetWindowRgn(window_,island,TRUE)){DeleteObject(island);Hide();return;}
    }
    if(moved||changed||!IsWindowVisible(window_))SetWindowPos(window_,HWND_TOPMOST,x,y,width,height,SWP_NOACTIVATE|SWP_SHOWWINDOW);
    if(changed||moved)InvalidateRect(window_,nullptr,FALSE);
    ShowWindow(window_,SW_SHOWNOACTIVATE);
}
void AirPlayPasswordToast::Scroll(int rows){
    const auto next=std::clamp(offset_+rows,0,std::max(0,static_cast<int>(passwords_.size())-visibleEntries_));
    if(next!=offset_){offset_=next;InvalidateRect(window_,nullptr,FALSE);}
}
void AirPlayPasswordToast::Paint(){
    PAINTSTRUCT paint{};const HDC output=BeginPaint(window_,&paint);RECT client{};GetClientRect(window_,&client);
    const HDC dc=CreateCompatibleDC(output);const HBITMAP bitmap=CreateCompatibleBitmap(output,client.right,client.bottom);
    const auto oldBitmap=SelectObject(dc,bitmap);const auto brush=CreateSolidBrush(RGB(18,21,27));FillRect(dc,&client,brush);DeleteObject(brush);
    SetBkMode(dc,TRANSPARENT);
    const auto px=[&](int value){return MulDiv(value,dpi_,96);};
    const auto text=[&](const std::wstring& value,RECT r,int size,COLORREF color,const wchar_t* face,int weight){
        const auto font=CreateFontW(-px(size),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,face);
        const auto previous=SelectObject(dc,font);SetTextColor(dc,color);DrawTextW(dc,value.c_str(),static_cast<int>(value.size()),&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);SelectObject(dc,previous);DeleteObject(font);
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
        SetTextCharacterExtra(dc,px(3));
        text(wide(entry.code),{left,px(23),right,px(49)},24,RGB(255,255,255),L"Consolas",FW_SEMIBOLD);
        SetTextCharacterExtra(dc,0);
    }
    BitBlt(output,0,0,client.right,client.bottom,dc,0,0,SRCCOPY);SelectObject(dc,oldBitmap);DeleteObject(bitmap);DeleteDC(dc);EndPaint(window_,&paint);
}
LRESULT CALLBACK AirPlayPasswordToast::Procedure(HWND window,UINT message,WPARAM w,LPARAM l){
    auto* self=reinterpret_cast<AirPlayPasswordToast*>(GetWindowLongPtrW(window,GWLP_USERDATA));
    if(message==WM_NCCREATE){self=static_cast<AirPlayPasswordToast*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));}
    if(!self)return DefWindowProcW(window,message,w,l);
    if(message==WM_MOUSEACTIVATE)return MA_NOACTIVATE;
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_PAINT){self->Paint();return 0;}
    if(message==WM_MOUSEWHEEL){self->Scroll(GET_WHEEL_DELTA_WPARAM(w)>0?-1:1);return 0;}
    if(message==WM_CLOSE){self->Hide();return 0;}
    return DefWindowProcW(window,message,w,l);
}
}
