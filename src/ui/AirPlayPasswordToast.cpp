#include "ui/AirPlayPasswordToast.h"
#include <windowsx.h>
#include <algorithm>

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
}
AirPlayPasswordToast::~AirPlayPasswordToast(){Stop();}
void AirPlayPasswordToast::Hide(){
    if(window_)ShowWindow(window_,SW_HIDE);
    passwords_.clear();offset_=0;
}
void AirPlayPasswordToast::Stop(){Hide();if(window_)DestroyWindow(window_);window_=nullptr;}
void AirPlayPasswordToast::Update(HWND presentation,bool display,const std::vector<PairingCodeEntry>& input){
    auto next=display?AirPlayPasswordEntries(input):std::vector<PairingCodeEntry>{};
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
    const int width=std::min(px(360),workWidth-px(24)),height=px(PairingStripHeightDip);
    visibleEntries_=std::max(1,std::min(static_cast<int>(passwords_.size()),width/std::max(1,px(160))));
    offset_=std::clamp(offset_,0,std::max(0,static_cast<int>(passwords_.size())-visibleEntries_));
    if(!window_){
        WNDCLASSW wc{};wc.lpfnWndProc=Procedure;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"NearCastAirPlayPasswordToast";
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);RegisterClassW(&wc);
        // No owner: a minimized presentation must not suppress its auth prompt.
        window_=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST|WS_EX_LAYERED,wc.lpszClassName,
            L"NearCast AirPlay password",WS_POPUP,0,0,width,height,nullptr,nullptr,wc.hInstance,this);
        if(!window_)return;
        // One rounded translucent surface. No DWM/Acrylic or child WebView backing.
        SetLayeredWindowAttributes(window_,0,220,LWA_ALPHA);
    }
    RECT old{};GetWindowRect(window_,&old);
    const int x=area.left+(area.right-area.left-width)/2,y=area.top+px(12);
    const bool moved=old.left!=x||old.top!=y||old.right-old.left!=width||old.bottom-old.top!=height;
    if(moved){
        SetWindowRgn(window_,CreateRoundRectRgn(0,0,width+1,height+1,px(40),px(40)),TRUE);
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
        text(wide(entry.label),{left,px(6),right,px(22)},11,RGB(189,199,216),L"Segoe UI",FW_NORMAL);
        SetTextCharacterExtra(dc,px(3));
        text(wide(entry.code),{left,px(22),right,px(48)},24,RGB(255,255,255),L"Consolas",FW_SEMIBOLD);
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
