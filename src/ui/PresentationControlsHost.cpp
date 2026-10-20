#include "ui/PresentationControlsHost.h"
#include "ui/PresentationControlsPage.h"
#include <windows.h>
#include <windowsx.h>
#include <objbase.h>
#include <unknwn.h>
#include <WebView2.h>
#include <wrl.h>
#include <nlohmann/json.hpp>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <algorithm>
#include <cmath>
#include <climits>
#include <set>

using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Callback;
namespace nearcast::ui {
namespace {
constexpr UINT updateMessage=WM_APP+101,stopMessage=WM_APP+102,ackMessage=WM_APP+103,shutdownMessage=WM_APP+104;
constexpr UINT raiseMessage=WM_APP+106;
std::wstring wide(const std::string& s){
    const int n=MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0);
    std::wstring result(n,0);MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),result.data(),n);return result;
}
nlohmann::json targetJson(const nearcast::presentation::PresentationControlTarget& t){
    return {{"sessionId",t.session.id},{"sessionGeneration",std::to_string(t.session.generation)},
        {"slotId",t.slotId},{"bindingGeneration",std::to_string(t.bindingGeneration)},{"lifecycleGeneration",std::to_string(t.lifecycleGeneration)}};
}
}
struct PresentationControlsHost::Impl {
    std::thread thread;
    mutable std::mutex mutex;
    std::condition_variable ready;
    bool startupDone=false,startupOk=false,updatePending=false,show=true;
    std::string error;
    std::string startupStage="starting UI thread";
    std::atomic<bool> closeRequested{false};
    std::atomic<bool> interactionClosed{false};
    std::atomic<HWND> window{nullptr},video{nullptr};
    HWND overlay=nullptr;
    HRGN appliedHitRegion=nullptr;
    ComPtr<ICoreWebView2Environment> environment;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> webview;
    HMODULE loader=nullptr;
    PresentationControls model;
    ControlsFrame frame;
    std::deque<PresentationControlCommand> commands;
    std::vector<std::pair<std::string,bool>> acknowledgements;
    std::string lastFrame;
    std::atomic<bool> fullscreen{false};
    bool restoredMaximized=false,chromeHeld=false;
    std::uint64_t chromeUntil=0;
    std::set<std::string> activity;
    POINT lastPointer{LONG_MIN,LONG_MIN};
    bool initialNavigationPending=true;
    RECT restored{};
    DWORD restoredStyle=0;

    void Clip(HRGN region){
        if(appliedHitRegion && EqualRgn(appliedHitRegion,region)){DeleteObject(region);return;}
        const HRGN copy=CreateRectRgn(0,0,0,0);CombineRgn(copy,region,nullptr,RGN_COPY);
        if(SetWindowRgn(overlay,region,TRUE)){
            if(appliedHitRegion)DeleteObject(appliedHitRegion);appliedHitRegion=copy;
        }else{DeleteObject(region);DeleteObject(copy);}
    }

    void Hide(){
        chromeHeld=false;chromeUntil=0;
        if(const HWND hwnd=window.load())ShowWindow(hwnd,SW_HIDE);
    }
    void Raise(){
        if(interactionClosed)return;
        const HWND hwnd=window.load();if(!hwnd)return;
        Refresh();
        ShowWindow(hwnd,IsIconic(hwnd)?SW_RESTORE:SW_SHOW);
        SetWindowPos(hwnd,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_SHOWWINDOW);
        SetWindowPos(hwnd,HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE);
        SetForegroundWindow(hwnd);Refresh();
    }
    void Exit(){closeRequested=true;ShutdownUi();}
    void WindowAction(PresentationWindowAction action){
        if(interactionClosed)return;
        Refresh(); // Consume the latest admission before an operator hides it.
        switch(action){
        case PresentationWindowAction::Minimize:ShowWindow(window,SW_MINIMIZE);break;
        case PresentationWindowAction::ToggleMaximize:
            if(fullscreen){Fullscreen();break;}
            ShowWindow(window,IsZoomed(window)?SW_RESTORE:SW_MAXIMIZE);break;
        case PresentationWindowAction::Hide:Hide();break;
        case PresentationWindowAction::Drag:
            if(fullscreen)return;
            ReleaseCapture();PostMessageW(window,WM_NCLBUTTONDOWN,HTCAPTION,GetMessagePos());break;
        }
        Refresh();
    }

    void Fail(const char* reason){
        std::lock_guard<std::mutex> lock(mutex);error=reason;startupDone=true;startupOk=false;ready.notify_all();
    }
    void Stage(const char* value){std::lock_guard<std::mutex> lock(mutex);startupStage=value;}
    void Post(const nlohmann::json& json){if(webview)webview->PostWebMessageAsJson(wide(json.dump()).c_str());}
    bool CurrentTarget(const nearcast::presentation::PresentationControlTarget& target)const{
        // Caller holds mutex: frame is the latest runtime binding projection,
        // not the possibly older DOM/model currently visible on the UI thread.
        return std::any_of(frame.regions.begin(),frame.regions.end(),[&](const auto& r){return r.target==target;});
    }
    void SealInteraction(){
        std::lock_guard<std::mutex> lock(mutex);interactionClosed=true;
        frame={};commands.clear();acknowledgements.clear();updatePending=false;
    }
    void ShutdownUi(){
        SealInteraction();
        const HWND main=window.load();if(main)KillTimer(main,1);
        model.Update({},0,0,96,GetTickCount64());lastFrame.clear();
        if(overlay)Clip(CreateRectRgn(0,0,0,0));
        Post({{"type","frame"},{"rows",nlohmann::json::array()}});
        if(controller)controller->put_IsVisible(FALSE);
        if(main)ShowWindow(main,SW_HIDE);
    }
    void Refresh(){
        if(interactionClosed||!overlay||!window.load())return;
        RECT client{};GetClientRect(window,&client);const unsigned dpi=GetDpiForWindow(window);
        ControlsFrame latest;
        {std::lock_guard<std::mutex> lock(mutex);latest=frame;updatePending=false;}
        std::set<std::string> next;
        for(const auto& entry:latest.regions)next.insert(nlohmann::json::array({entry.target.session.id,std::to_string(entry.target.session.generation)}).dump());
        for(const auto& request:latest.incomingRequests)next.insert("auth:"+request);
        for(const auto& peer:latest.waitingShares)next.insert("webcast-wait:"+peer);
        const bool incoming=std::any_of(next.begin(),next.end(),[&](const auto& key){return !activity.count(key);});
        const bool becameIdle=!activity.empty() && next.empty();activity=std::move(next);
        if(show && incoming){
            ShowWindow(window,IsIconic(window)?SW_RESTORE:SW_SHOW);
            SetForegroundWindow(window);
        }else if(show && becameIdle)Hide();
        POINT pointer{};
        if(IsWindowVisible(window) && !IsIconic(window) && GetCursorPos(&pointer)){
            const HWND under=WindowFromPoint(pointer);
            if((under==window || IsChild(window,under)) && (pointer.x!=lastPointer.x || pointer.y!=lastPointer.y)){
                lastPointer=pointer;ScreenToClient(window,&pointer);chromeUntil=GetTickCount64()+3000;
                model.RevealAt(pointer.x,pointer.y,GetTickCount64());
            }
        }
        model.Update(latest,client.right,client.bottom,dpi,GetTickCount64());
        const auto rows=model.Rows(GetTickCount64());
        nlohmann::json message={{"type","frame"},{"rows",nlohmann::json::array()}};
        HRGN region=CreateRectRgn(0,0,0,0);const double d=std::max(1U,dpi)/96.0;
        const auto top=WindowToolbarRect(client.right,client.bottom,dpi);
        const auto now=GetTickCount64();const bool chromeVisible=chromeHeld||now<chromeUntil;
        message["window"]={{"visible",chromeVisible},{"maximized",IsZoomed(window)!=FALSE},{"fullscreen",fullscreen.load()},
            {"bounds",{{"x",top.x/d},{"y",top.y/d},{"width",top.width/d},{"height",top.height/d}}}};
        if(chromeVisible || (chromeUntil && now<chromeUntil+180)){
            HRGN rect=CreateRectRgn(0,0,client.right,static_cast<int>(std::ceil(top.height)));
            CombineRgn(region,region,rect,RGN_OR);DeleteObject(rect);
        }
        for(const auto& row:rows){
            const auto& r=row.toolbar;
            message["rows"].push_back({{"target",targetJson(row.region.target)},
                {"enabled",row.region.enabled},{"effective",row.region.effective},{"visible",row.visible},
                {"toolbar",{{"x",r.x/d},{"y",r.y/d},{"width",r.width/d},{"height",r.height/d}}}});
            if(row.visible||(row.until&&GetTickCount64()<row.until+180)){
                HRGN rect=CreateRoundRectRgn(static_cast<int>(std::floor(r.x)),static_cast<int>(std::floor(r.y)),
                    static_cast<int>(std::ceil(r.x+r.width)),static_cast<int>(std::ceil(r.y+r.height)),static_cast<int>(r.width),static_cast<int>(r.width));
                CombineRgn(region,region,rect,RGN_OR);DeleteObject(rect);
            }
        }
        auto entries=nlohmann::json::array();
        for(const auto& entry:latest.pairing){
            if(entries.size()==53)break;
            entries.push_back({{"label",entry.label.substr(0,96)},{"code",entry.code.substr(0,64)},{"status",entry.status.substr(0,128)}});
        }
        const auto banner=PairingBannerRect(entries.size(),client.right,client.bottom,dpi);
        message["pairing"]={{"entries",std::move(entries)},{"bounds",{{"x",banner.x/d},{"y",banner.y/d},{"width",banner.width/d},{"height",banner.height/d}}}};
        const bool compact=!latest.regions.empty();
        const auto waiting=WebCastWaitingRect(compact,latest.pairing.size(),client.right,client.bottom,dpi);
        message["waitingShare"]={{"count",std::min<std::size_t>(17,latest.waitingShares.size())},{"compact",compact},
            {"bounds",{{"x",waiting.x/d},{"y",waiting.y/d},{"width",waiting.width/d},{"height",waiting.height/d}}}};
        if(!latest.waitingShares.empty()&&waiting.width>0&&waiting.height>0){
            HRGN rect=CreateRectRgn(static_cast<int>(std::floor(waiting.x)),static_cast<int>(std::floor(waiting.y)),
                static_cast<int>(std::ceil(waiting.x+waiting.width)),static_cast<int>(std::ceil(waiting.y+waiting.height)));
            CombineRgn(region,region,rect,RGN_OR);DeleteObject(rect);
        }
        if(banner.width>0&&banner.height>0){
            HRGN rect=CreateRoundRectRgn(static_cast<int>(std::floor(banner.x)),static_cast<int>(std::floor(banner.y)),
                static_cast<int>(std::ceil(banner.x+banner.width)),static_cast<int>(std::ceil(banner.y+banner.height)),static_cast<int>(24*d),static_cast<int>(24*d));
            CombineRgn(region,region,rect,RGN_OR);DeleteObject(rect);
        }
        // Clip the transparent HWND to fading controls plus the persistent
        // private code banner. The banner never depends on pointer activity.
        // Reapplying identical HWND regions generates native hit-test/pointer
        // churn. Update only on real geometry/visibility changes.
        Clip(region);
        const auto serialized=message.dump();if(serialized!=lastFrame&&webview){Post(message);lastFrame=serialized;}
    }
    void Resize(){
        RECT r{};GetClientRect(window,&r);
        MoveWindow(video,0,0,r.right,r.bottom,TRUE);MoveWindow(overlay,0,0,r.right,r.bottom,TRUE);
        if(controller){controller->put_Bounds(r);controller->NotifyParentWindowPositionChanged();}
        SetWindowPos(overlay,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);Refresh();
    }
    void Reveal(HWND source,int x,int y){
        if(interactionClosed)return;
        POINT p{x,y};MapWindowPoints(source,window,&p,1);
        chromeUntil=GetTickCount64()+3000;
        model.RevealAt(p.x,p.y,GetTickCount64());Refresh();
    }
    void Fullscreen(){
        if(interactionClosed)return;
        HWND hwnd=window;fullscreen=!fullscreen;
        if(fullscreen){
            restoredMaximized=IsZoomed(hwnd)!=FALSE;
            GetWindowRect(hwnd,&restored);restoredStyle=static_cast<DWORD>(GetWindowLongPtrW(hwnd,GWL_STYLE));
            MONITORINFO monitor{sizeof(monitor)};GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor);
            SetWindowLongPtrW(hwnd,GWL_STYLE,restoredStyle&~WS_OVERLAPPEDWINDOW);
            SetWindowPos(hwnd,HWND_TOP,monitor.rcMonitor.left,monitor.rcMonitor.top,
                monitor.rcMonitor.right-monitor.rcMonitor.left,monitor.rcMonitor.bottom-monitor.rcMonitor.top,SWP_FRAMECHANGED);
        }else{
            SetWindowLongPtrW(hwnd,GWL_STYLE,restoredStyle);
            SetWindowPos(hwnd,nullptr,restored.left,restored.top,restored.right-restored.left,restored.bottom-restored.top,SWP_FRAMECHANGED|SWP_NOZORDER);
            ShowWindow(hwnd,restoredMaximized?SW_MAXIMIZE:SW_RESTORE);
        }
        Refresh();
    }
    static LRESULT CALLBACK Procedure(HWND hwnd,UINT m,WPARAM w,LPARAM l){
        auto* self=reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if(m==WM_NCCREATE){self=static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));}
        if(!self)return DefWindowProcW(hwnd,m,w,l);
        if(m==shutdownMessage){self->ShutdownUi();return 0;}
        if(m==stopMessage){DestroyWindow(hwnd);return 0;}
        const bool main=hwnd==self->window.load();
        if(m==raiseMessage){self->Raise();return !self->interactionClosed;}
        if(m==WM_CLOSE&&main){self->Refresh();self->Hide();self->Refresh();return 0;}
        if(m==WM_SYSCOMMAND&&main&&(w&0xFFF0)==SC_MINIMIZE)self->Refresh();
        if(m==WM_COMMAND&&main){
            if(LOWORD(w)==PresentationExitCommand){self->Exit();return 0;}
        }
        if(m==WM_ENDSESSION&&main&&w){self->Exit();return 0;}
        if(m==WM_NCCALCSIZE&&main&&w)return 0;
        if(m==WM_GETMINMAXINFO&&main){
            auto* info=reinterpret_cast<MINMAXINFO*>(l);MONITORINFO monitor{sizeof(monitor)};
            if(GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor)){
                const RECT area=self->fullscreen?monitor.rcMonitor:monitor.rcWork;
                info->ptMaxPosition={area.left-monitor.rcMonitor.left,area.top-monitor.rcMonitor.top};
                info->ptMaxSize={area.right-area.left,area.bottom-area.top};
            }
            const unsigned dpi=GetDpiForWindow(hwnd);info->ptMinTrackSize={static_cast<LONG>(320*dpi/96),static_cast<LONG>(240*dpi/96)};return 0;
        }
        if(m==WM_NCHITTEST&&!self->fullscreen&&!IsZoomed(self->window)){
            POINT p{GET_X_LPARAM(l),GET_Y_LPARAM(l)};ScreenToClient(self->window,&p);RECT r{};GetClientRect(self->window,&r);
            const int edge=static_cast<int>(6*GetDpiForWindow(self->window)/96);const bool left=p.x<edge,right=p.x>=r.right-edge,top=p.y<edge,bottom=p.y>=r.bottom-edge;
            if(left||right||top||bottom){if(!main)return HTTRANSPARENT;return top?(left?HTTOPLEFT:right?HTTOPRIGHT:HTTOP):bottom?(left?HTBOTTOMLEFT:right?HTBOTTOMRIGHT:HTBOTTOM):left?HTLEFT:HTRIGHT;}
        }
        if(m==WM_ACTIVATE&&main&&LOWORD(w)==WA_INACTIVE){self->chromeHeld=false;self->chromeUntil=0;self->Refresh();}
        if(m==WM_PARENTNOTIFY&&main&&(LOWORD(w)==WM_LBUTTONDOWN||LOWORD(w)==WM_POINTERDOWN)){
            self->Reveal(hwnd,GET_X_LPARAM(l),GET_Y_LPARAM(l));return 0;
        }
        if(m==WM_DESTROY&&hwnd==self->window.load()){PostQuitMessage(0);return 0;}
        if(m==WM_SIZE&&hwnd==self->window.load()&&self->overlay){if(w!=SIZE_MINIMIZED)self->Resize();else self->Refresh();return 0;}
        if(m==WM_MOVE&&self->controller)self->controller->NotifyParentWindowPositionChanged();
        if(m==WM_DPICHANGED&&hwnd==self->window.load()){
            const auto* r=reinterpret_cast<RECT*>(l);SetWindowPos(hwnd,nullptr,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE);self->Resize();return 0;
        }
        if(m==WM_KEYDOWN&&((w==VK_F11)||(w==VK_ESCAPE&&self->fullscreen))){self->Fullscreen();return 0;}
        if(m==WM_LBUTTONDBLCLK&&hwnd==self->video.load()){self->Fullscreen();return 0;}
        if(m==WM_POINTERDOWN){
            POINTER_INPUT_TYPE type{};if(GetPointerType(GET_POINTERID_WPARAM(w),&type)&&(type==PT_TOUCH||type==PT_PEN)){
                POINT p{GET_X_LPARAM(l),GET_Y_LPARAM(l)};ScreenToClient(hwnd,&p);self->Reveal(hwnd,p.x,p.y);return 0;
            }
        }
        if(m==WM_LBUTTONDOWN||m==WM_MOUSEMOVE){self->Reveal(hwnd,GET_X_LPARAM(l),GET_Y_LPARAM(l));if(m==WM_LBUTTONDOWN)return 0;}
        if(m==WM_TIMER||m==updateMessage){self->Refresh();return 0;}
        if(m==ackMessage){
            if(self->interactionClosed)return 0;
            std::vector<std::pair<std::string,bool>> copy;
            {std::lock_guard<std::mutex> lock(self->mutex);copy.swap(self->acknowledgements);}
            for(const auto& a:copy)self->Post({{"type","ack"},{"requestId",a.first},{"accepted",a.second}});
            return 0;
        }
        return DefWindowProcW(hwnd,m,w,l);
    }
    HRESULT Message(ICoreWebView2WebMessageReceivedEventArgs* args){
        LPWSTR source=nullptr;args->get_Source(&source);const bool trusted=source&&wcscmp(source,L"about:blank")==0;CoTaskMemFree(source);
        if(!trusted){Stage("rejected page message origin");return S_OK;}
        if(interactionClosed)return S_OK;
        LPWSTR raw=nullptr;if(FAILED(args->get_WebMessageAsJson(&raw))||!raw)return S_OK;
        const std::wstring text(raw);CoTaskMemFree(raw);
        const int n=WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),nullptr,0,nullptr,nullptr);
        std::string bytes(n,0);WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),bytes.data(),n,nullptr,nullptr);
        if(bytes.size()>4096)return S_OK;
        auto j=nlohmann::json::parse(bytes,nullptr,false);if(!j.is_object())return S_OK;
        if(j.value("type",nlohmann::json{})=="ready"){
            lastFrame.clear();Refresh();
            std::lock_guard<std::mutex> lock(mutex);startupDone=startupOk=true;ready.notify_all();return S_OK;
        }
        if(j.value("type",nlohmann::json{})=="reveal"&&j.contains("x")&&j.contains("y")&&j["x"].is_number()&&j["y"].is_number()){
            const double dpi=GetDpiForWindow(window)/96.0;
            chromeUntil=GetTickCount64()+3000;model.RevealAt(j["x"].get<double>()*dpi,j["y"].get<double>()*dpi,GetTickCount64());Refresh();return S_OK;
        }
        if(j.value("type",nlohmann::json{})=="window-hold" && j.contains("held") && j["held"].is_boolean()){
            const bool held=j["held"].get<bool>();
            if(held || chromeHeld){chromeHeld=held;chromeUntil=GetTickCount64()+3000;Refresh();}return S_OK;
        }
        if(auto action=ParsePresentationWindowAction(bytes)){WindowAction(*action);return S_OK;}
        if(j.value("type",nlohmann::json{})=="hold"&&j.contains("held")&&j["held"].is_boolean()){
            const bool held=j["held"].get<bool>();j["type"]="control";j["action"]="stop";j["requestId"]="hold";
            if(auto c=ParsePresentationControl(j.dump())){
                bool current;{std::lock_guard<std::mutex> lock(mutex);current=!interactionClosed&&CurrentTarget(c->target);}
                if(current){model.Hold(c->target,held,GetTickCount64());Refresh();}
            }
        }else if(auto c=ParsePresentationControl(bytes)){
            bool accepted=false;
            {std::lock_guard<std::mutex> lock(mutex);if(!interactionClosed&&CurrentTarget(c->target)&&commands.size()<32){commands.push_back(*c);accepted=true;}}
            if(!accepted)Post({{"type","ack"},{"requestId",c->requestId},{"accepted",false}});
        }
        return S_OK;
    }
    void Run(){
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        GetCursorPos(&lastPointer);
        if(FAILED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED))){Fail("WebView UI COM initialization failed");return;}
        WNDCLASSW wc{};wc.lpfnWndProc=Procedure;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"NearCastUnifiedPresentationHost";
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.hbrBackground=reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));wc.style=CS_DBLCLKS;
        RegisterClassW(&wc);
        HWND main=CreateWindowExW(0,wc.lpszClassName,L"NearCast Unified Presentation",(WS_OVERLAPPEDWINDOW&~WS_CAPTION)|WS_CLIPCHILDREN,
            CW_USEDEFAULT,CW_USEDEFAULT,1296,759,nullptr,nullptr,wc.hInstance,this);window=main;
        video=CreateWindowExW(0,wc.lpszClassName,L"NearCast native video",WS_CHILD|WS_VISIBLE|WS_CLIPSIBLINGS,0,0,1280,720,main,nullptr,wc.hInstance,this);
        overlay=CreateWindowExW(0,wc.lpszClassName,L"NearCast presentation controls",WS_CHILD|WS_VISIBLE|WS_CLIPSIBLINGS,0,0,1280,720,main,nullptr,wc.hInstance,this);
        if(!main||!video.load()||!overlay){Fail("Presentation window creation failed");if(main)DestroyWindow(main);CoUninitialize();return;}
        // CreateWindow adds WS_CAPTION to a non-popup overlapped window even
        // when omitted from the requested style. Remove that actual style too.
        SetWindowLongPtrW(main,GWL_STYLE,GetWindowLongPtrW(main,GWL_STYLE)&~WS_CAPTION);
        SetWindowPos(main,nullptr,0,0,0,0,SWP_FRAMECHANGED|SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        SetWindowRgn(overlay,CreateRectRgn(0,0,0,0),TRUE);
        wchar_t exe[MAX_PATH]{};GetModuleFileNameW(nullptr,exe,MAX_PATH);std::wstring path(exe);path.resize(path.find_last_of(L"\\/")+1);path+=L"WebView2Loader.dll";
        loader=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        using Create=HRESULT(STDAPICALLTYPE*)(PCWSTR,PCWSTR,ICoreWebView2EnvironmentOptions*,ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
        auto create=loader?reinterpret_cast<Create>(GetProcAddress(loader,"CreateCoreWebView2EnvironmentWithOptions")):nullptr;
        wchar_t local[MAX_PATH]{};GetEnvironmentVariableW(L"LOCALAPPDATA",local,MAX_PATH);std::wstring profile=std::wstring(local)+L"\\NearCast\\WebView2";
        if(!create)Fail("Packaged WebView2Loader.dll unavailable");
        else{
            Stage("creating WebView environment");
            const auto hr=create(nullptr,profile.c_str(),nullptr,Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                [this](HRESULT result,ICoreWebView2Environment* env)->HRESULT{
                    if(FAILED(result)||!env){Fail("WebView2 runtime unavailable");return S_OK;}
                    environment=env;
                    Stage("creating WebView controller");
                    const auto h=env->CreateCoreWebView2Controller(overlay,Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [this](HRESULT result,ICoreWebView2Controller* c)->HRESULT{
                            if(FAILED(result)||!c){Fail("WebView2 controller creation failed");return S_OK;}
                            controller=c;c->get_CoreWebView2(&webview);
                            Stage("loading local controls page");
                            if(!webview){Fail("WebView2 core unavailable");return S_OK;}
                            ComPtr<ICoreWebView2Controller2> c2;if(SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&c2))))c2->put_DefaultBackgroundColor({0,0,0,0});
                            ComPtr<ICoreWebView2Settings> settings;webview->get_Settings(&settings);
                            if(settings){settings->put_AreDevToolsEnabled(FALSE);settings->put_AreDefaultContextMenusEnabled(FALSE);settings->put_IsZoomControlEnabled(FALSE);settings->put_IsStatusBarEnabled(FALSE);}
                            EventRegistrationToken token{};
                            controller->add_AcceleratorKeyPressed(Callback<ICoreWebView2AcceleratorKeyPressedEventHandler>([this](ICoreWebView2Controller*,ICoreWebView2AcceleratorKeyPressedEventArgs* a)->HRESULT{
                                UINT key=0;COREWEBVIEW2_KEY_EVENT_KIND kind{};a->get_VirtualKey(&key);a->get_KeyEventKind(&kind);
                                if(kind==COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN&&(key==VK_F11||(key==VK_ESCAPE&&fullscreen))){a->put_Handled(TRUE);PostMessageW(window,WM_KEYDOWN,key,0);}return S_OK;
                            }).Get(),&token);
                            webview->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>([this](ICoreWebView2*,ICoreWebView2WebMessageReceivedEventArgs* a){return Message(a);}).Get(),&token);
                            webview->add_ProcessFailed(Callback<ICoreWebView2ProcessFailedEventHandler>([this](ICoreWebView2*,ICoreWebView2ProcessFailedEventArgs*)->HRESULT{
                                Fail("WebView controls process failed");closeRequested=true;ShutdownUi();return S_OK;
                            }).Get(),&token);
                            webview->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>([this](ICoreWebView2*,ICoreWebView2NavigationStartingEventArgs* a)->HRESULT{
                                LPWSTR uri=nullptr;a->get_Uri(&uri);BOOL user=TRUE,redirect=TRUE;
                                a->get_IsUserInitiated(&user);a->get_IsRedirected(&redirect);
                                // This runtime represents NavigateToString's initial request
                                // as data:text/html, while its document origin is about:blank.
                                // Permit only this first host-initiated inline load; never a
                                // later data/about/http navigation initiated by page content.
                                const bool inlineUri=uri&&(wcscmp(uri,L"about:blank")==0||wcsncmp(uri,L"data:text/html",14)==0);
                                if(initialNavigationPending&&!user&&!redirect&&inlineUri){
                                    initialNavigationPending=false;Stage("local page navigation started");
                                }else{a->put_Cancel(TRUE);Stage("page navigation rejected");}
                                CoTaskMemFree(uri);return S_OK;
                            }).Get(),&token);
                            webview->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>([this](ICoreWebView2*,ICoreWebView2NavigationCompletedEventArgs* a)->HRESULT{
                                BOOL success=FALSE;a->get_IsSuccess(&success);if(!success){
                                    COREWEBVIEW2_WEB_ERROR_STATUS status{};a->get_WebErrorStatus(&status);
                                    std::string reason;{std::lock_guard<std::mutex> lock(mutex);reason="Local controls navigation failed (status "+std::to_string(static_cast<int>(status))+"): "+startupStage;}
                                    Fail(reason.c_str());
                                }else Stage("local page navigation completed, awaiting ready");return S_OK;
                            }).Get(),&token);
                            webview->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>([](ICoreWebView2*,ICoreWebView2NewWindowRequestedEventArgs* a)->HRESULT{a->put_Handled(TRUE);return S_OK;}).Get(),&token);
                            webview->add_PermissionRequested(Callback<ICoreWebView2PermissionRequestedEventHandler>([](ICoreWebView2*,ICoreWebView2PermissionRequestedEventArgs* a)->HRESULT{a->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);return S_OK;}).Get(),&token);
                            Resize();controller->put_IsVisible(interactionClosed?FALSE:TRUE);
                            Stage("navigating local page");if(FAILED(webview->NavigateToString(PresentationControlsPage())))Fail("Controls page navigation failed");return S_OK;
                        }).Get());
                    if(FAILED(h))Fail("WebView2 controller initialization failed");return S_OK;
                }).Get());
            if(FAILED(hr))Fail("WebView2 environment initialization failed");
        }
        Resize();
        if(!interactionClosed)SetTimer(main,1,50,nullptr);
        MSG m{};while(GetMessageW(&m,nullptr,0,0)>0){TranslateMessage(&m);DispatchMessageW(&m);}
        if(controller)controller->Close();webview.Reset();controller.Reset();environment.Reset();
        if(appliedHitRegion)DeleteObject(appliedHitRegion);appliedHitRegion=nullptr;
        if(loader)FreeLibrary(loader);loader=nullptr;window=nullptr;video=nullptr;overlay=nullptr;CoUninitialize();
    }
};
PresentationControlsHost::PresentationControlsHost():impl_(std::make_unique<Impl>()){}
PresentationControlsHost::~PresentationControlsHost(){Stop();}
bool PresentationControlsHost::Start(bool allowDisplay){
    if(impl_->thread.joinable())return false;impl_->show=allowDisplay;impl_->thread=std::thread([this]{impl_->Run();});
    std::unique_lock<std::mutex> lock(impl_->mutex);
    if(!impl_->ready.wait_for(lock,std::chrono::seconds(15),[this]{return impl_->startupDone;}))impl_->error="WebView2 initialization timed out: "+impl_->startupStage;
    const bool ok=impl_->startupOk;lock.unlock();if(!ok)Stop();return ok;
}
void PresentationControlsHost::BeginShutdown(){
    impl_->SealInteraction();
    // Never hold mutex while synchronously crossing to the STA. Completion
    // means native hit testing and WebView visibility have both been disabled.
    if(const HWND hwnd=impl_->window.load())SendMessageW(hwnd,shutdownMessage,0,0);
}
void PresentationControlsHost::Stop(){BeginShutdown();if(impl_->window)PostMessageW(impl_->window,stopMessage,0,0);if(impl_->thread.joinable())impl_->thread.join();}
std::uintptr_t PresentationControlsHost::VideoWindowHandle()const{return reinterpret_cast<std::uintptr_t>(impl_->video.load());}
bool PresentationControlsHost::CloseRequested()const{return impl_->closeRequested;}
PresentationWindowState PresentationControlsHost::WindowState()const{
    const HWND hwnd=impl_->window.load();const bool exists=hwnd && IsWindow(hwnd);
    return {exists,exists&&IsWindowVisible(hwnd)&&!IsIconic(hwnd),exists&&IsIconic(hwnd),exists&&IsZoomed(hwnd),exists&&impl_->fullscreen.load()};
}
bool PresentationControlsHost::RaiseWindow(){
    const HWND hwnd=impl_->window.load();if(!hwnd||impl_->interactionClosed)return false;
    DWORD_PTR result=0;return SendMessageTimeoutW(hwnd,raiseMessage,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,2000,&result)!=0 && result!=0;
}
std::string PresentationControlsHost::Error()const{std::lock_guard<std::mutex> lock(impl_->mutex);return impl_->error;}
void PresentationControlsHost::Update(ControlsFrame frame){
    std::lock_guard<std::mutex> lock(impl_->mutex);if(impl_->interactionClosed)return;impl_->frame=std::move(frame);
    impl_->commands.erase(std::remove_if(impl_->commands.begin(),impl_->commands.end(),[&](const auto& c){return !impl_->CurrentTarget(c.target);}),impl_->commands.end());
    if(!impl_->updatePending){impl_->updatePending=true;PostMessageW(impl_->window,updateMessage,0,0);}
}
std::vector<PresentationControlCommand> PresentationControlsHost::TakeCommands(){
    std::lock_guard<std::mutex> lock(impl_->mutex);std::vector<PresentationControlCommand> result(impl_->commands.begin(),impl_->commands.end());impl_->commands.clear();return result;
}
void PresentationControlsHost::Acknowledge(const std::string& id,bool accepted){
    std::lock_guard<std::mutex> lock(impl_->mutex);if(impl_->interactionClosed)return;impl_->acknowledgements.emplace_back(id,accepted);PostMessageW(impl_->window,ackMessage,0,0);
}
}
