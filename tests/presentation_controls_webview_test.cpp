#define NOMINMAX
#include "ui/PresentationControlsHost.h"
#include "ui/PresentationControlsPage.h"
#include "ui/TouchMouseHalo.h"
#include "ui/AirPlayPasswordToast.h"
#include "ui/NativeChromeBackdrop.h"
#include "media/gstreamer/presentation/VideoPresentationPipeline.h"
#include "media/gstreamer/GStreamerRuntime.h"
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <objbase.h>
#include <gdiplus.h>
#include <unknwn.h>
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>
#include <wrl.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>
#include "native_touch_injector.h"
#include "presentation_controls_native_fixture.h"

using Microsoft::WRL::ComPtr;using Microsoft::WRL::Callback;
using namespace nearcast::ui;
namespace {
void check(bool b,const char* m){if(!b)throw std::runtime_error(m);}
void saveOwnedPreview(HWND window,const wchar_t* path){
    RECT rect{};GetClientRect(window,&rect);POINT origin{};ClientToScreen(window,&origin);
    const auto screen=GetDC(nullptr),dc=CreateCompatibleDC(screen);const auto bitmap=CreateCompatibleBitmap(screen,rect.right,rect.bottom);const auto old=SelectObject(dc,bitmap);
    check(BitBlt(dc,0,0,rect.right,rect.bottom,screen,origin.x,origin.y,SRCCOPY|CAPTUREBLT),"capture owned material preview");
    ULONG_PTR token=0;Gdiplus::GdiplusStartupInput input;check(Gdiplus::GdiplusStartup(&token,&input,nullptr)==Gdiplus::Ok,"preview encoder startup");
    {
        UINT count=0,bytes=0;Gdiplus::GetImageEncodersSize(&count,&bytes);std::vector<BYTE> storage(bytes);auto* encoders=reinterpret_cast<Gdiplus::ImageCodecInfo*>(storage.data());Gdiplus::GetImageEncoders(count,bytes,encoders);
        CLSID png{};bool found=false;for(UINT i=0;i<count;++i)if(std::wstring(encoders[i].MimeType)==L"image/png"){png=encoders[i].Clsid;found=true;break;}
        check(found,"preview PNG encoder");Gdiplus::Bitmap image(bitmap,nullptr);check(image.Save(path,&png)==Gdiplus::Ok,"material preview saved");
    }
    Gdiplus::GdiplusShutdown(token);SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);ReleaseDC(nullptr,screen);
}
HWND controlsWindow(HWND owner){
    return nearcast::test::PresentationControlsWindow(owner);
}
bool isAbove(HWND first,HWND second){
    for(HWND window=first;window;window=GetWindow(window,GW_HWNDNEXT))if(window==second)return true;
    return false;
}
constexpr UINT admissionSettledMessage=WM_APP+813;
constexpr wchar_t admissionSettledProperty[]=L"NearCastTestAdmissionSettled";
struct AdmissionSettled {WNDPROC procedure=nullptr;std::atomic<bool> done{false};};
LRESULT CALLBACK admissionSettledProcedure(HWND hwnd,UINT message,WPARAM w,LPARAM l){
    auto& state=*static_cast<AdmissionSettled*>(GetPropW(hwnd,admissionSettledProperty));
    if(message==admissionSettledMessage){
        SetWindowLongPtrW(hwnd,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(state.procedure));
        RemovePropW(hwnd,admissionSettledProperty);
        state.done=true;return 0;
    }
    return CallWindowProcW(state.procedure,hwnd,message,w,l);
}
template<class F>void wait(F f,const char* message,std::uint64_t timeoutMs=15000){
    const auto end=GetTickCount64()+timeoutMs;
    while(!f()){
        MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}
        check(GetTickCount64()<end,message);std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}
void waitForAdmissionCompletion(HWND window){
    // Visibility is observable inside ShowWindow, before the admission's
    // temporary topmost/foreground transition finishes. A sent message can
    // reenter that transition; queue the barrier on the owning UI thread.
    AdmissionSettled state;
    state.procedure=reinterpret_cast<WNDPROC>(GetWindowLongPtrW(window,GWLP_WNDPROC));
    check(SetPropW(window,admissionSettledProperty,&state),"install owned admission barrier");
    SetWindowLongPtrW(window,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(admissionSettledProcedure));
    check(PostMessageW(window,admissionSettledMessage,0,0),"queue owned admission barrier");
    wait([&]{return state.done.load();},"native admission completes before changing fixture z-order");
}
std::string utf8(const std::wstring& s){const int n=WideCharToMultiByte(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0,nullptr,nullptr);std::string b(n,0);WideCharToMultiByte(CP_UTF8,0,s.data(),static_cast<int>(s.size()),b.data(),n,nullptr,nullptr);return b;}
std::wstring wide(const std::string& s){const int n=MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0);std::wstring b(n,0);MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),b.data(),n);return b;}
enum class FixtureActivation { Caption, VideoBody };
void activateOwnedFixture(HWND window,bool clickEvenIfForeground=false,FixtureActivation target=FixtureActivation::Caption){
    if(!clickEvenIfForeground&&GetAncestor(GetForegroundWindow(),GA_ROOT)==window){SendMessageW(window,WM_TIMER,1,0);return;}
    // A background test runner cannot assume SetForegroundWindow succeeds.
    // Establish the foreground precondition with actual input, fenced to this
    // fixture's client area. Never send clicks to an unrelated window.
    struct RestoreCursor {POINT point{};RestoreCursor(){GetCursorPos(&point);}~RestoreCursor(){SetCursorPos(point.x,point.y);}} restore;
    const bool videoBody=target==FixtureActivation::VideoBody;
    const auto d=GetDpiForWindow(window)/96.0;POINT point{static_cast<LONG>(180*d),static_cast<LONG>((videoBody?120:24)*d)};ClientToScreen(window,&point);
    if(GetAncestor(WindowFromPoint(point),GA_ROOT)!=window){const auto hit=WindowFromPoint(point);wchar_t name[96]{};GetClassNameW(hit,name,96);
        std::cout<<"activation diagnostic: hit="<<utf8(name)<<" topmost="<<((GetWindowLongPtrW(GetAncestor(hit,GA_ROOT),GWL_EXSTYLE)&WS_EX_TOPMOST)!=0)<<std::endl;}
    check(GetAncestor(WindowFromPoint(point),GA_ROOT)==window,"foreground activation point belongs only to the owned fixture");
    check(SetCursorPos(point.x,point.y),"place cursor over owned fixture activation point");
    POINT actual{};
    check(GetCursorPos(&actual)&&actual.x==point.x&&actual.y==point.y&&GetAncestor(WindowFromPoint(actual),GA_ROOT)==window,
        "cursor reached the owned fixture activation point");
    INPUT events[2]{};events[0].type=events[1].type=INPUT_MOUSE;
    // Repeated left clicks on the video body can toggle fullscreen.
    events[0].mi.dwFlags=videoBody?MOUSEEVENTF_MIDDLEDOWN:MOUSEEVENTF_LEFTDOWN;
    events[1].mi.dwFlags=videoBody?MOUSEEVENTF_MIDDLEUP:MOUSEEVENTF_LEFTUP;
    check(SendInput(2,events,sizeof(INPUT))==2,"activate owned fixture with a real click");
    wait([&]{return GetAncestor(GetForegroundWindow(),GA_ROOT)==window;},"actual input activates the owned fixture");
    // Foreground ownership changes before the receiving UI thread completes
    // WM_ACTIVATE. A synchronous refresh fences that lane before injection.
    SendMessageW(window,WM_TIMER,1,0);
    Sleep(20);
}
constexpr UINT reentrantCloseMessage=WM_APP+812;
constexpr wchar_t reentrantCloseProperty[]=L"NearCastTestReentrantClose";
struct ReentrantClose {
    PresentationControlsHost& host;ControlsFrame frame;HWND parent,drag;
    WNDPROC parentProcedure=nullptr,dragProcedure=nullptr;
    bool minimize=false,atShow=false,armed=false;std::atomic<bool> observed{false};
};
LRESULT CALLBACK reentrantDrag(HWND hwnd,UINT message,WPARAM w,LPARAM l){
    auto& state=*static_cast<ReentrantClose*>(GetPropW(hwnd,reentrantCloseProperty));
    if(message==WM_WINDOWPOSCHANGING&&state.armed&&!state.atShow){
        state.armed=false;state.observed=true;
        SendMessageW(state.parent,state.minimize?WM_SYSCOMMAND:WM_CLOSE,state.minimize?SC_MINIMIZE:0,0);
    }
    return CallWindowProcW(state.dragProcedure,hwnd,message,w,l);
}
LRESULT CALLBACK reentrantParent(HWND hwnd,UINT message,WPARAM w,LPARAM l){
    auto& state=*static_cast<ReentrantClose*>(GetPropW(hwnd,reentrantCloseProperty));
    if(message==WM_WINDOWPOSCHANGING&&state.armed&&state.atShow&&
       (reinterpret_cast<WINDOWPOS*>(l)->flags&SWP_SHOWWINDOW)){
        state.armed=false;state.observed=true;
        SendMessageW(hwnd,state.minimize?WM_SYSCOMMAND:WM_CLOSE,state.minimize?SC_MINIMIZE:0,0);
    }
    if(message==reentrantCloseMessage){
        state.host.Update(state.frame);
        // Force Refresh's native z-order repair before it captures admissions.
        SetWindowPos(state.drag,HWND_BOTTOM,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        state.armed=true;
        CallWindowProcW(state.parentProcedure,hwnd,WM_TIMER,1,0);
        state.armed=false;
        CallWindowProcW(state.parentProcedure,hwnd,WM_TIMER,1,0);
        // Retire callbacks on the owning UI thread; no queued
        // callback can outlive the stack-owned test context.
        SetWindowLongPtrW(state.drag,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(state.dragProcedure));
        SetWindowLongPtrW(hwnd,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(state.parentProcedure));
        RemovePropW(state.drag,reentrantCloseProperty);RemovePropW(hwnd,reentrantCloseProperty);
        return 0;
    }
    return CallWindowProcW(state.parentProcedure,hwnd,message,w,l);
}
void closeDuringAdmissionRefresh(PresentationControlsHost& host,HWND parent,const ControlsFrame& frame,bool minimize=false,bool atShow=false){
    const HWND drag=FindWindowExW(parent,nullptr,L"NearCastPresentationDragSurface",nullptr);
    check(drag!=nullptr,"owned drag surface for deterministic native reentrancy");
    ReentrantClose state{host,frame,parent,drag};
    state.minimize=minimize;state.atShow=atShow;
    check(SetPropW(parent,reentrantCloseProperty,&state)&&SetPropW(drag,reentrantCloseProperty,&state),"owned reentrancy context");
    state.parentProcedure=reinterpret_cast<WNDPROC>(GetWindowLongPtrW(parent,GWLP_WNDPROC));
    state.dragProcedure=reinterpret_cast<WNDPROC>(GetWindowLongPtrW(drag,GWLP_WNDPROC));
    SetWindowLongPtrW(parent,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(reentrantParent));
    SetWindowLongPtrW(drag,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(reentrantDrag));
    SendMessageW(parent,reentrantCloseMessage,0,0);
    check(state.observed,"close really reentered Refresh through native z-order handling");
    SendMessageW(parent,WM_TIMER,1,0);
}
void pageBehavior(){
    check(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)),"test COM STA");
    HWND hwnd=CreateWindowExW(0,L"STATIC",L"NearCast controls test",WS_POPUP,0,0,1280,720,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    check(hwnd!=nullptr,"test page parent");
    const auto profile=std::filesystem::temp_directory_path()/(L"nearcast-ui-test-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    // WebView2 uses this variable in preference to the userDataFolder argument.
    // Keep the synthetic browser separate from the native hosts in the same test.
    constexpr wchar_t profileVariable[]=L"WEBVIEW2_USER_DATA_FOLDER";
    std::wstring previousProfile(32768,L'\0');
    const auto previousLength=GetEnvironmentVariableW(profileVariable,previousProfile.data(),static_cast<DWORD>(previousProfile.size()));
    check(previousLength<previousProfile.size(),"read the native fixture's WebView profile");
    previousProfile.resize(previousLength);
    struct RestoreProfile {
        const wchar_t* name;
        const std::wstring& previous;
        ~RestoreProfile(){SetEnvironmentVariableW(name,previous.empty()?nullptr:previous.c_str());}
    } restoreProfile{profileVariable,previousProfile};
    check(SetEnvironmentVariableW(profileVariable,profile.c_str()),"give the DOM fixture its own effective WebView profile");
    ComPtr<ICoreWebView2Environment> env;ComPtr<ICoreWebView2Controller> controller;ComPtr<ICoreWebView2> view;
    wchar_t executable[MAX_PATH]{};GetModuleFileNameW(nullptr,executable,MAX_PATH);
    const auto loaderPath=std::filesystem::path(executable).parent_path()/L"WebView2Loader.dll";
    HMODULE loader=LoadLibraryExW(loaderPath.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    check(loader!=nullptr,"packaged WebView loader");
    using Create=HRESULT(STDAPICALLTYPE*)(PCWSTR,PCWSTR,ICoreWebView2EnvironmentOptions*,ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
    auto create=reinterpret_cast<Create>(GetProcAddress(loader,"CreateCoreWebView2EnvironmentWithOptions"));
    // This fixture sends a synthetic mouse through CDP. Give that browser the
    // corresponding Blink media capabilities even on a console without a mouse.
    const auto mouseEnvironment=Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    check(mouseEnvironment&&SUCCEEDED(mouseEnvironment->put_AdditionalBrowserArguments(
        L"--blink-settings=primaryPointerType=4,availablePointerTypes=4,primaryHoverType=2,availableHoverTypes=2")),
        "configure the DOM fixture for a fine, hover-capable pointer");
    bool initialized=false,ready=false;HRESULT status=E_FAIL;
    std::vector<PresentationControlCommand> commands;std::vector<nlohmann::json> holds,touchbackCommands,modeCommands,gestureCommands,expandCommands,inputNotices,helpCommands;
    std::vector<PresentationWindowAction> windowCommands;
    check(SUCCEEDED(create(nullptr,profile.c_str(),mouseEnvironment.Get(),Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
        [&](HRESULT hr,ICoreWebView2Environment* e)->HRESULT{
            status=hr;if(FAILED(hr)){initialized=true;return S_OK;}env=e;
            status=e->CreateCoreWebView2Controller(hwnd,Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                [&](HRESULT hr,ICoreWebView2Controller* c)->HRESULT{
                    status=hr;if(SUCCEEDED(hr)){controller=c;c->get_CoreWebView2(&view);RECT bounds{0,0,1280,720};c->put_Bounds(bounds);
                        // This DOM fixture uses canonical CSS pixels. Native
                        // host tests below independently exercise actual DPI.
                        ComPtr<ICoreWebView2Controller3> raster;check(SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&raster))),"fixture raster controller");
                        raster->put_ShouldDetectMonitorScaleChanges(FALSE);raster->put_RasterizationScale(1.0);
                        EventRegistrationToken token{};
                        view->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                            [&](ICoreWebView2*,ICoreWebView2WebMessageReceivedEventArgs* args)->HRESULT{
                                LPWSTR text=nullptr;args->get_WebMessageAsJson(&text);const auto bytes=utf8(text?text:L"");CoTaskMemFree(text);
                                const auto j=nlohmann::json::parse(bytes,nullptr,false);
                                if(j.is_object()&&j.value("type","")=="ready")ready=true;
                                else if(auto command=ParsePresentationControl(bytes))commands.push_back(*command);
                                else if(auto action=ParsePresentationWindowAction(bytes))windowCommands.push_back(*action);
                                else if(j.is_object()&&j.value("type","")=="source-expand")expandCommands.push_back(j);
                                else if(j.is_object()&&j.value("type","")=="hold")holds.push_back(j);
                                else if(j.is_object()&&j.value("type","")=="touchback-input-mode")modeCommands.push_back(j);
                                else if(j.is_object()&&j.value("type","")=="touchback-gesture-settings")gestureCommands.push_back(j);
                                else if(j.is_object()&&j.value("type","")=="touchback-opt-in")touchbackCommands.push_back(j);
                                else if(j.is_object()&&j.value("type","")=="touchback-notice")inputNotices.push_back(j);
                                else if(j.is_object()&&j.value("type","")=="touchback-help")helpCommands.push_back(j);
                                return S_OK;
                            }).Get(),&token);
                        view->NavigateToString(PresentationControlsPage());
                    }initialized=true;return S_OK;
                }).Get());return S_OK;
        }).Get())),"start real WebView environment");
    // A fresh hosted Windows runner can take longer than normal to start its
    // browser process. Keep a bounded wait and still require a real controller.
    wait([&]{return initialized;},"WebView controller initialization",60000);check(SUCCEEDED(status)&&view,"real WebView available");
    wait([&]{return ready;},"production controls page sends ready");
    const auto script=[&](const wchar_t* code){
        bool done=false;HRESULT hr=E_FAIL;std::wstring result;
        check(SUCCEEDED(view->ExecuteScript(code,Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [&](HRESULT h,LPCWSTR text)->HRESULT{hr=h;result=text?text:L"";done=true;return S_OK;}).Get())),"execute page assertion");
        wait([&]{return done;},"page script completion");check(SUCCEEDED(hr),"page script succeeded");return nlohmann::json::parse(utf8(result));
    };
    check(script(L"document.querySelector('#input-master').getAttribute('aria-pressed')")=="false",
        "the input master is off before the first receiver frame");
    const auto fineHover=script(L"matchMedia('(hover: hover) and (pointer: fine)').matches");
    std::cout<<"DOM fixture: Windows mouse present="<<GetSystemMetrics(SM_MOUSEPRESENT)
        <<" fine hover media="<<fineHover<<std::endl;
    check(fineHover==true,"DOM fixture reports its fine, hover-capable pointer");
    nlohmann::json target={{"sessionId","A"},{"sessionGeneration","9007199254740993"},{"slotId",0},{"bindingGeneration","12"},{"lifecycleGeneration","7"}};
    nlohmann::json row={{"target",target},{"enabled",false},{"effective",false},{"visible",true},
        {"inputControl",{{"visible",true},{"enabled",false},{"tone","neutral"},{"supported",true},{"masterEnabled",true}}},
        {"toolbar",{{"x",584},{"y",260},{"width",40},{"height",200}}}};
    nlohmann::json frame={{"type","frame"},{"locale","en"},{"internalDebug",true},{"rows",nlohmann::json::array({row})}};
    frame["window"]={{"visible",true},{"maximized",false},{"fullscreen",false},
        {"bounds",{{"x",0},{"y",0},{"width",1280},{"height",56}}}};
    frame["touchback"]={{"capability",{{"inputTypes",{"touch"}},{"formats",{"input-sample-v1"}},{"protocols",{"webcast"}}}},{"available",true},{"enabled",false},{"masterEnabled",true},{"targets",nlohmann::json::array({{{"target",target},{"receiverOptIn",false},{"controllerRequested",false},{"effectiveEnabled",false},{"lifecycleState","inactive"}}})}};
    // Dummy secrets only. Codes share the reveal/fade lifecycle of the top bar.
    frame["pairing"]={
        {"bounds",{{"x",116},{"y",6},{"width",1048},{"height",44}}},
        {"entries",nlohmann::json::array({{{"label","WebCast"},{"code","AB12"},{"status",""}}})}
    };
    check(script(L"document.querySelector('#waiting-share').hidden")==true,"idle room starts without pre-share guidance");
    auto guideFrame=frame;guideFrame["rows"]=nlohmann::json::array();
    guideFrame["waitingShare"]={{"count",1},{"compact",false},{"bounds",{{"x",16},{"y",148},{"width",1248},{"height",556}}}};
    view->PostWebMessageAsJson(wide(guideFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#waiting-share').hidden")==false;},"connected data-only peer shows the real waiting page");
    check(script(L"document.querySelectorAll('#waiting-share svg').length")==2,"waiting page embeds both Launcher vector illustrations");
    check(script(L"getComputedStyle(document.querySelector('#waiting-share')).borderRadius")=="0px","waiting guide fills a rectangular native clip without black corner cutouts");
    check(script(L"document.querySelector('#waiting-share h1').textContent")=="Choose what to share on your device","Launcher selection instruction is preserved");
    check(script(L"document.querySelectorAll('.toolbar').length")==0,"guide alone exposes no fabricated route controls");
    guideFrame["waitingShare"]["count"]=2;guideFrame["waitingShare"]["compact"]=true;guideFrame["rows"]=frame["rows"];
    view->PostWebMessageAsJson(wide(guideFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#waiting-share').classList.contains('compact')")==true;},"pending second source uses compact guidance beside existing media");
    check(script(L"document.querySelector('#waiting-share .waiting-label').textContent")=="Waiting for sharing · 2 devices","multiple pending peers share one bounded guide");
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#waiting-share').hidden")==true;},"media/leave update clears waiting artwork");
    wait([&]{return script(L"document.querySelectorAll('#input-control-targets [data-touchback-toggle]').length")==1;},"one input switch is rendered per WebCast target");
    check(script(L"document.querySelector('#input-control-targets [data-touchback-phase]')?.textContent")=="Off","receiver uses truthful shared input state presentation");
    check(script(L"document.querySelector('#settings-input')?.getAttribute('aria-selected')")=="true","remote control has its own selected settings tab");
    check(script(L"document.querySelector('#input-control-targets [data-touchback-resolution]')?.closest('label')?.hidden")==true,"unsupported quality changes are not offered as stream modes");
    check(script(L"document.querySelector('[data-touchback-input-mode]').disabled")==false,"receiver exposes input mode selector");
    script(L"var mode=document.querySelector('[data-touchback-input-mode]');mode.value='touch-to-mouse';mode.dispatchEvent(new Event('change',{bubbles:true}))");
    wait([&]{return modeCommands.size()==1;},"mode selector reaches native host bridge");
    check(modeCommands[0]["target"]==target&&modeCommands[0]["inputMode"]=="touch-to-mouse","local mode selection fences the current target");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",modeCommands[0]["requestId"]},{"accepted",true}}.dump()).c_str());
    wait([&]{return script(L"document.querySelector('[data-touchback-input-mode]').disabled")==false;},"mode acknowledgement clears pending UI");
    frame["touchback"]["targets"][0]["inputMode"]="touch-to-mouse";
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('.touchback-gesture-legend').textContent.includes('Green at 500 ms')&&document.querySelector('[data-gesture-field=rightClick]').closest('label').hidden===false")==true;},
        "a receiver without the selection capability keeps its legacy halo guidance and settings");
    frame["touchback"]["capability"]["selectionHoldMs"]=1000;
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"!document.querySelector('.touchback-gestures').hidden&&['rightClick','rightHoldMs'].every(key=>document.querySelector('[data-gesture-field='+key+']').closest('label').hidden)&&document.querySelector('[data-gesture-field=scrollDirection]').value==='reverse'")==true;},
        "receiver hides retired right-click settings and retains scroll preferences");
    check(script(L"['Hold for 1 s to press and hold the left button','one- or two-finger scrolling','two-finger right click'].every(hint=>document.querySelector('.touchback-gesture-legend').textContent.includes(hint))")==true,
        "gesture settings explain the stationary left press, scrolling, and the two-finger right click");
    script(L"document.querySelector('.touchback-gestures summary').click();var speed=document.querySelector('[data-gesture-field=scrollSpeed]');speed.value='2';speed.dispatchEvent(new Event('input',{bubbles:true}));document.querySelector('[data-touchback-gestures]').click()");
    wait([&]{return gestureCommands.size()==1;},"gesture Apply reaches native bridge explicitly");
    check(gestureCommands[0]["target"]==target&&gestureCommands[0]["gestureSettings"]["rightClick"]=="two-finger-tap"&&gestureCommands[0]["gestureSettings"]["scrollSpeed"]==2,
        "scroll changes preserve the target and two-finger right click");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",gestureCommands[0]["requestId"]},{"accepted",true}}.dump()).c_str());
    frame["touchback"]["targets"][0]["gestureSettings"]=gestureCommands[0]["gestureSettings"];view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('[data-touchback-gestures]').disabled")==true&&script(L"document.querySelector('[data-touchback-input-mode]').disabled")==false;},"readback clears gesture draft and pending state");
    script(L"window.initialInputCard=document.querySelector('#input-control-targets article')");
    script(L"document.querySelector('#input-control-targets button').click()");
    wait([&]{return !touchbackCommands.empty();},"local input switch sends explicit consent intent");
    check(touchbackCommands[0]["target"]==target&&touchbackCommands[0]["enabled"]==true,"local intent preserves full target and opt-in");
    check(script(L"document.querySelector('#input-control-targets button').disabled")==true,"pending intent does not pretend native input is active");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",touchbackCommands[0]["requestId"]},{"accepted",true}}.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#input-control-targets button').disabled")==false;},"host acknowledgement releases pending intent");
    auto blockedFrame=frame;blockedFrame["touchback"]["targets"][0]["lifecycleState"]="cleanup_blocked";
    view->PostWebMessageAsJson(wide(blockedFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#input-control-targets button').disabled")==true;},"failed prepare without stream ID requires sender-local cleanup");
    script(L"document.dispatchEvent(new KeyboardEvent('keydown',{key:'Escape',bubbles:true}))");
    check(touchbackCommands.size()==1,"page cannot invent native activation or cleanup success");
    check(script(L"window.initialInputCard===document.querySelector('#input-control-targets article')")==true,"asynchronous receiver frames retain input card identity");
    auto openingFrame=frame;auto& opening=openingFrame["touchback"]["targets"][0];
    opening["receiverOptIn"]=true;opening["controllerRequested"]=true;opening["lifecycleState"]="opening";
    view->PostWebMessageAsJson(wide(openingFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('[data-touchback-phase]').textContent")=="Preparing";},"request acknowledgement cannot claim active injection");
    check(script(L"document.querySelector('[data-touchback-toggle]').textContent")=="Cancel request","opening input remains cancellable");
    auto activeFrame=openingFrame;auto& active=activeFrame["touchback"]["targets"][0];
    active["lifecycleState"]="active";active["effectiveEnabled"]=true;active["streamId"]=7;active["format"]="input-sample-v1";active["acceptedInputTypes"]={"touch"};
    view->PostWebMessageAsJson(wide(activeFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('[data-touchback-phase]').textContent")=="On";},"only confirmed typed stream becomes active");
    blockedFrame["touchback"]["targets"][0]["streamId"]=7;
    view->PostWebMessageAsJson(wide(blockedFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('[data-touchback-toggle]').textContent")=="Retry release";},"known stream provides explicit cleanup retry");
    check(script(L"document.querySelector('[data-touchback-toggle]').disabled")==false,"known cleanup retry is actionable");
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('[data-touchback-phase]').textContent")=="Off";},"receiver returns to observed disabled state");
    script(L"document.querySelector('[data-touchback-toggle]').click()");
    wait([&]{return touchbackCommands.size()==2;},"pending timeout fixture sends one local intent");
    wait([&]{return script(L"document.querySelector('.touchback-feedback').textContent")==ReceiverText(UiLanguage::English,"controlUnconfirmed");},"unconfirmed local intent has a bounded wait");
    script(L"document.querySelector('[data-touchback-toggle]').click()");
    wait([&]{return touchbackCommands.size()==3;},"user may explicitly retry after observing the timeout");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",touchbackCommands[1]["requestId"]},{"accepted",true}}.dump()).c_str());
    script(L"document.querySelector('#window-toolbar').getBoundingClientRect()");
    check(script(L"document.querySelector('[data-touchback-toggle]').disabled")==true,"late acknowledgement cannot release a newer pending request");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",touchbackCommands[2]["requestId"]},{"accepted",false}}.dump()).c_str());
    wait([&]{return script(L"document.querySelector('[data-touchback-toggle]').disabled")==false;},"matching acknowledgement releases the new pending intent");
    wait([&]{return inputNotices.size()==2;},"the timeout and the rejected retry each send one toast");
    check(inputNotices.back().at("message")==ReceiverText(UiLanguage::English,"noticeControlNotStarted"),"a rejected start uses the start-specific notice");
    auto outdatedFrame=frame;
    const auto tailUpgrade=ReceiverText(UiLanguage::English,"noticeTouchbackFirmwareOutdated","Tail");
    outdatedFrame["touchback"]["targets"][0]["firmwareNotice"]=tailUpgrade;
    view->PostWebMessageAsJson(wide(outdatedFrame.dump()).c_str());
    script(L"document.querySelector('.source-input-toggle').click()");
    wait([&]{return touchbackCommands.size()==4;},"the old firmware fixture attempts to enable the current source");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",touchbackCommands.back()["requestId"]},{"accepted",false}}.dump()).c_str());
    wait([&]{return inputNotices.size()==3;},"the failed start produces one notice for old firmware");
    check(inputNotices.back().at("message")==tailUpgrade,"known firmware age identifies the device and takes precedence over the generic failure");
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    script(L"document.querySelector('.source-input-toggle').click()");
    wait([&]{return touchbackCommands.size()==5;},"an unresolved sender can request touchback before its platform is known");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",touchbackCommands.back()["requestId"]},
        {"accepted",false},{"noticeText",ReceiverText(UiLanguage::English,"noticeSourceUnsupported")}}.dump()).c_str());
    wait([&]{return inputNotices.size()==4;},"a sender rejected by the platform check gets one notice");
    check(inputNotices.back().at("message")==ReceiverText(UiLanguage::English,"noticeSourceUnsupported"),
          "a platform rejection says the sender is unsupported");
    const auto unknownFirmware=ReceiverText(UiLanguage::English,"noticeTouchbackFirmwareUnknown");
    script(L"document.querySelector('.source-input-toggle').click()");
    wait([&]{return touchbackCommands.size()==6;},"an unknown Tail sender requests a platform check");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",touchbackCommands.back()["requestId"]},
        {"accepted",false},{"noticeText",unknownFirmware}}.dump()).c_str());
    wait([&]{return inputNotices.size()==5;},"an unknown sender gets one notice");
    check(inputNotices.back().at("message")==unknownFirmware,"unknown firmware receives conditional upgrade guidance");
    check(script(L"document.querySelector('[data-touchback-phase]').textContent")=="Off",
          "a rejected request leaves remote control off");
    auto unavailableFrame=frame;
    unavailableFrame["rows"][0]["inputControl"]["supported"]=false;
    unavailableFrame["touchback"]["targets"][0]["supported"]=false;
    unavailableFrame["touchback"]["targets"][0]["unavailableNotice"]=unknownFirmware;
    view->PostWebMessageAsJson(wide(unavailableFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('.source-input-toggle').getAttribute('aria-disabled')")=="true";},
         "an unavailable sender is identified on the source toolbar");
    check(script(L"(()=>{const b=document.querySelector('.source-input-toggle');return !b.hidden&&!b.disabled&&Number(getComputedStyle(b).opacity)<1})()")==true,
          "the unavailable toolbar button is visibly muted and still clickable");
    script(L"document.querySelector('.source-input-toggle').click()");
    wait([&]{return inputNotices.size()==6;},"clicking the muted source control shows one notice");
    check(inputNotices.back().at("message")==unknownFirmware&&
          touchbackCommands.size()==6,"the source control explains the unknown sender without requesting input");
    check(script(L"(()=>{const b=document.querySelector('[data-touchback-toggle]');return b.getAttribute('aria-disabled')==='true'&&!b.disabled&&Number(getComputedStyle(b).opacity)<1})()")==true,
          "the unavailable settings button also keeps its notice action");
    script(L"document.querySelector('[data-touchback-toggle]').click()");
    wait([&]{return inputNotices.size()==7;},"clicking the muted settings control shows one notice");
    check(inputNotices.back().at("message")==unknownFirmware&&
          touchbackCommands.size()==6,"the settings control explains the unknown sender without requesting input");
    const auto checkRejectedInput=[&](const nlohmann::json& command,const char* noticeKey){
        const auto count=inputNotices.size();
        view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",command.at("requestId")},{"accepted",false}}.dump()).c_str());
        wait([&]{return inputNotices.size()==count+1;},"the rejected operation emits one toast");
        check(inputNotices.back().at("message")==ReceiverText(UiLanguage::English,noticeKey),"toast identifies the rejected operation");
    };
    view->PostWebMessageAsJson(wide(activeFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('[data-touchback-toggle]').textContent")=="Stop control";},"active input can be stopped");
    script(L"document.querySelector('[data-touchback-toggle]').click()");
    wait([&]{return touchbackCommands.size()==7;},"stop reaches the native bridge");
    check(touchbackCommands.back().at("enabled")==false,"stop sends a disable request");
    checkRejectedInput(touchbackCommands.back(),"noticeControlStopIncomplete");
    auto timeoutFrame=frame;
    auto& timeout=timeoutFrame["touchback"]["targets"][0];
    timeout["lifecycleState"]="faulted";
    timeout["diagnosticReason"]="INPUT_PERMISSION_TIMEOUT";
    const auto timeoutMessage=ReceiverText(UiLanguage::English,"noticePermissionTimeout");
    timeout["reasonNotice"]=timeoutMessage;
    view->PostWebMessageAsJson(wide(timeoutFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('.touchback-guidance').textContent")==timeoutMessage;},"settings and toast use the same localized authorization timeout");
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('[data-touchback-phase]').textContent")=="Off";},"settled receiver state is restored");
    script(L"var failedMode=document.querySelector('[data-touchback-input-mode]');failedMode.value='native';failedMode.dispatchEvent(new Event('change',{bubbles:true}))");
    wait([&]{return modeCommands.size()==2;},"changing mode reaches the native bridge");
    checkRejectedInput(modeCommands.back(),"noticeInputModeChangeFailed");
    script(L"var failedSpeed=document.querySelector('[data-gesture-field=scrollSpeed]');failedSpeed.value='3';failedSpeed.dispatchEvent(new Event('input',{bubbles:true}));document.querySelector('[data-touchback-gestures]').click()");
    wait([&]{return gestureCommands.size()==2;},"saving gestures reaches the native bridge");
    checkRejectedInput(gestureCommands.back(),"noticeGestureSettingsSaveFailed");
    wait([&]{return script(L"document.querySelector('#window-toolbar').classList.contains('visible')")==true;},"real transparent title controls are revealed by host state");
    check(script(L"getComputedStyle(document.querySelector('#window-toolbar')).backgroundColor")=="rgba(28, 30, 34, 0.86)","title material shares the source-control slate matte");
    check(script(L"document.querySelector('#window-close')===null")==true,"window close is absent; route stop remains independent");
    check(script(L"(()=>{const s=getComputedStyle(document.querySelector('#window-toolbar'));return [s.borderBottomWidth,s.borderBottomColor,s.borderRadius,s.backdropFilter]})()")
        ==nlohmann::json::array({"1px","rgba(255, 255, 255, 0.1)","0px","none"}),"matte chrome preserves title geometry without a blur pass");
    check(script(L"getComputedStyle(document.querySelector('#pairing')).backgroundColor")=="rgba(0, 0, 0, 0)","codes have no separate background tile");
    check(script(L"getComputedStyle(document.querySelector('#window-minimize')).backgroundColor")=="rgba(255, 255, 255, 0.05)","title buttons match Figma white 5 percent tint");
    check(script(L"(()=>{const s=getComputedStyle(document.querySelector('#window-minimize'));return [s.borderColor,s.boxShadow]})()")
        ==nlohmann::json::array({"rgba(255, 255, 255, 0.1)","rgba(0, 0, 0, 0.2) 0px 0px 0px 0.5px inset"}),"title controls use an inner contour without an external shadow");
    script(L"(()=>{const b=document.querySelector('#window-minimize');b.dispatchEvent(new PointerEvent('pointerdown',{pointerType:'touch',bubbles:true}));b.dispatchEvent(new PointerEvent('pointerup',{pointerType:'touch',bubbles:true}));})()");
    check(windowCommands.empty()&&commands.empty(),"touch press/release cannot duplicate window or route actions");
    script(L"document.querySelector('#window-minimize').click();document.querySelector('#window-maximize').click()");
    wait([&]{return windowCommands.size()==2;},"two window buttons use the real WebView bridge");
    check(windowCommands[0]==PresentationWindowAction::Minimize&&windowCommands[1]==PresentationWindowAction::ToggleFullscreen&&commands.empty(),"window actions cannot become media stop commands");
    auto faded=frame;faded["window"]["visible"]=false;faded["window"]["fullscreen"]=true;
    view->PostWebMessageAsJson(wide(faded.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#window-toolbar').inert")==true;},"hidden title controls leave keyboard and pointer interaction");
    wait([&]{return script(L"getComputedStyle(document.querySelector('#pairing')).visibility")=="hidden";},"codes fade with the title bar rather than covering media");
    script(L"document.querySelector('#window-minimize').click()");check(windowCommands.size()==2,"late hidden title click is inert");
    check(script(L"document.querySelector('#window-maximize').getAttribute('aria-label')")=="Restore","fullscreen label follows confirmed native state");
    auto meetingFrame=frame;meetingFrame["meeting"]={{"supported",true},{"enabled",true},{"autoEnter",true},{"autoTouchback",false},{"mode","manual"},{"sidebar","right"},
        {"audioFollow",true},{"revision","9007199254740993"},{"settingsRevision","9007199254740994"},
        {"canPersist",true},{"menuOpen",true},{"view","sidebar"},{"contentAdaptation","auto-fit"},{"primaryTarget",target},{"presentationTarget",target},{"page",0},{"pageCount",2}};
    view->PostWebMessageAsJson(wide(meetingFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#meeting-menu').hidden")==false;},"production menu shows independent follow setting");
    check(script(L"document.querySelector('#meeting-toggle').hidden")==false,"presentation settings remain reachable for the per-target input switch");
    script(L"document.querySelector('#settings-layout').click()");
    check(script(L"document.querySelector('#layout-control-options').hidden===false&&document.querySelector('#input-control-options').hidden===true")==true,"layout and input settings are separate visible panels");
    script(L"document.querySelector('#settings-layout').dispatchEvent(new KeyboardEvent('keydown',{key:'Home',bubbles:true}))");
    check(script(L"document.querySelector('#settings-layout').getAttribute('aria-selected')")=="true","Home selects the first available settings tab");
    script(L"document.querySelector('#settings-layout').dispatchEvent(new KeyboardEvent('keydown',{key:'End',bubbles:true}))");
    check(script(L"document.querySelector('#settings-input').getAttribute('aria-selected')")=="true","End selects the last available settings tab");
    script(L"document.querySelector('#settings-layout').click()");
    auto idleMeeting=meetingFrame;idleMeeting["meeting"].erase("primaryTarget");idleMeeting["meeting"].erase("presentationTarget");
    view->PostWebMessageAsJson(wide(idleMeeting.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#meeting-grid').disabled")==false;},"pending startup Presentation can be cancelled without inventing a primary");
    script(L"document.querySelector('#meeting-grid').click()");wait([&]{return commands.size()==1;},"empty startup Grid uses the settings lane");
    check(commands[0].settingField=="layoutMode"&&commands[0].settingValue=="\"grid\"","empty Layout choice is an explicit Grid setting");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[0].requestId},{"accepted",true}}.dump()).c_str());commands.clear();
    view->PostWebMessageAsJson(wide(meetingFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#meeting-auto-enter').disabled")==false;},"restored real source menu is ready");
    check(script(L"document.querySelector('#meeting-auto-enter').getAttribute('aria-pressed')")=="true","automatic layout entry is independently on");
    script(L"document.querySelector('#meeting-auto-enter').click()");wait([&]{return commands.size()==1;},"automatic entry queues one live preference");
    check(commands[0].settingField=="presentationAutoEnter"&&commands[0].settingValue=="false","entry toggle cannot change primary selection or current Layout");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[0].requestId},{"accepted",true}}.dump()).c_str());commands.clear();
    wait([&]{return script(L"document.querySelector('#meeting-follow').disabled")==false;},"entry preference acknowledgement releases menu");
    script(L"document.querySelector('#meeting-follow').click();document.querySelector('#meeting-follow').click()");
    wait([&]{return commands.size()==1;},"one pending follow setting action");
    check(commands[0].settingField=="presentationAudioFollow"&&commands[0].settingValue=="false"&&commands[0].expectedSettingsRevision=="9007199254740994","follow preference carries explicit false and exact uint64 settings revision");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[0].requestId},{"accepted",true}}.dump()).c_str());commands.clear();
    wait([&]{return script(L"document.querySelector('#meeting-follow').disabled")==false;},"follow operation ack releases UI");
    check(script(L"document.querySelector('#meeting-focus').getAttribute('aria-pressed')")=="true","Focus preference defaults on in the actual menu");
    script(L"document.querySelector('#meeting-focus').click();document.querySelector('#meeting-focus').click()");
    wait([&]{return commands.size()==1;},"one pending Focus preference operation");
    check(commands[0].settingField=="presentationFocusOnDoubleClick"&&commands[0].settingValue=="false"&&commands[0].expectedSettingsRevision=="9007199254740994","Focus preference uses exact existing settings transaction");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[0].requestId},{"accepted",true}}.dump()).c_str());commands.clear();
    wait([&]{return script(L"document.querySelector('#meeting-focus').disabled")==false;},"Focus preference operation ack releases UI");
    check(script(L"document.querySelector('#meeting-cycle-grid').getAttribute('aria-pressed')")=="false","Split inclusion is independently off by default in the actual menu");
    script(L"document.querySelector('#meeting-cycle-grid').click()");wait([&]{return commands.size()==1;},"Split preference queues one independent setting");
    check(commands[0].settingField=="presentationGridOnDoubleClick"&&commands[0].settingValue=="true","Split toggle does not implicitly change Focus preference");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[0].requestId},{"accepted",true}}.dump()).c_str());commands.clear();
    wait([&]{return script(L"document.querySelector('#meeting-cycle-grid').disabled")==false;},"Split preference acknowledgement releases menu");
    check(script(L"document.querySelector('#sidebar-left')===null&&document.querySelector('#sidebar-right')===null&&document.querySelector('#meeting-enabled')===null&&document.querySelector('#meeting-split')===null")==true,"one Layout selector replaces the old switch/back button and edge arrows remain absent");
    script(L"document.querySelector('#meeting-grid').click()");wait([&]{return commands.size()==1;},"menu split queues exact role request");
    check(commands[0].action==nearcast::presentation::PresentationControlAction::EndPrimary&&commands[0].expectedMeetingRevision==9007199254740993ULL,"menu uses explicit split and never JavaScript-number revision rounding");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[0].requestId},{"accepted",true}}.dump()).c_str());commands.clear();
    wait([&]{return script(L"document.querySelector('#meeting-side').disabled")==false;},"layout command acknowledgement releases menu");
    check(script(L"document.querySelector('#meeting-presentation').getAttribute('aria-pressed')")=="true","Presentation is the selected Layout independently of adaptation");
    check(script(L"document.querySelector('#meeting-mode').textContent")=="Primary selection: Manual","mode describes primary selection, not entry");
    script(L"document.querySelector('#meeting-side').click()");wait([&]{return commands.size()==1;},"side preference remains directly configurable");
    check(commands[0].settingField=="presentationSidebar"&&commands[0].settingValue=="\"left\"","side button preserves the existing setting contract");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[0].requestId},{"accepted",true}}.dump()).c_str());commands.clear();
    wait([&]{return script(L"document.querySelector('#meeting-fixed').disabled")==false;},"side operation finishes before content change");
    script(L"document.querySelector('#meeting-fixed').click()");wait([&]{return commands.size()==1;},"content adaptation queues its independent setting");
    check(commands[0].settingField=="contentAdaptation"&&commands[0].settingValue=="\"fixed\""&&commands[0].expectedSettingsRevision=="9007199254740994","adaptation uses the adopted independent wire field and exact settings fence");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[0].requestId},{"accepted",true}}.dump()).c_str());commands.clear();
    auto gridFrame=meetingFrame;gridFrame["meeting"].erase("primaryTarget");gridFrame["meeting"]["view"]="split";gridFrame["meeting"]["mode"]="automatic";
    view->PostWebMessageAsJson(wide(gridFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#presentation-options').hidden")==true;},"Grid hides Presentation-only preferences without clearing them");
    check(script(L"document.querySelector('#meeting-grid').getAttribute('aria-pressed')")=="true","Grid is a distinct selected Layout");
    script(L"document.querySelector('#meeting-presentation').click();document.querySelector('#meeting-presentation').click()");wait([&]{return commands.size()==1;},"Layout entry queues only one exact-target operation");
    check(commands[0].action==nearcast::presentation::PresentationControlAction::SetPrimary&&commands[0].target.session.generation==9007199254740993ULL&&commands[0].expectedMeetingRevision==9007199254740993ULL,"Layout selection uses the current preferred target and uint64 meeting fence");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[0].requestId},{"accepted",false}}.dump()).c_str());commands.clear();
    wait([&]{return script(L"document.querySelector('#meeting-result').textContent.startsWith('Not applied')")==true;},"stale layout is reported, never replayed");
    check(script(L"(()=>{const a=Number(getComputedStyle(document.querySelector('#window-toolbar')).backgroundColor.split(',').pop().replace(')',''));return a>0&&a<1})()")==true,"only the title surface is translucent");
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#window-toolbar').inert")==false;},"code strip is revealed again before interaction tests");
    wait([&]{return script(L"document.querySelectorAll('#pairing .code-value').length")==1;},"default top bar contains only WebCast");
    check(script(L"document.querySelector('#pairing').textContent.includes('AirPlay')")==false,"no idle AirPlay placeholder");
    check(script(L"document.querySelector('#pairing').parentElement.id")=="window-toolbar","code strip is inside window controls, not a second overlay");
    check(script(L"(()=>{const p=document.querySelector('#pairing').getBoundingClientRect(),b=document.querySelector('#window-minimize').getBoundingClientRect();return p.top>=0&&p.bottom<=56&&p.right<=b.left})()")==true,"codes fit the title row and cannot overlap minimize");
    script(L"document.querySelector('#pairing').dispatchEvent(new PointerEvent('pointerdown',{pointerType:'touch',bubbles:true}));document.querySelector('#pairing').dispatchEvent(new MouseEvent('dblclick',{bubbles:true}))");
    check(windowCommands.size()==2,"touch scrolling and double click on codes never drag or maximize the window");
    check(script(L"document.querySelector('#pairing .code-value').textContent")=="AB12","actual host code is rendered as text");
    check(script(L"(()=>{const p=document.querySelector('#pairing').getBoundingClientRect();return Math.abs((p.left+p.right)/2-innerWidth/2)<1})()")==true,"WebCast information is centered on the complete client width");
    check(script(L"Array.from(document.querySelectorAll('button')).every(b=>!/\\p{Script=Han}/u.test(b.title+b.getAttribute('aria-label')))")==true,"English receiver frame localizes all control labels to English");
    auto focusVisuals=frame;
    focusVisuals["divider"]={{"visible",true},{"focus",true},{"bounds",{{"x",1256},{"y",320},{"width",24},{"height",72}}}};
    focusVisuals["viewToast"]={{"visible",true},{"layout","Presentation layout"},{"view","Focus view"}};
    focusVisuals["viewPreview"]={{"x",640},{"y",56},{"height",664},{"label","Release for Split view"}};
    view->PostWebMessageAsJson(wide(focusVisuals.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#toast-layout').textContent+'|'+document.querySelector('#toast-view').textContent")=="Presentation Mode|Focus view";},"actual English view toast appears");
    check(script(L"(()=>{const t=document.querySelector('#view-toast'),s=getComputedStyle(t);return [s.borderRadius,s.width,s.height,s.fontSize]})()")==nlohmann::json::array({"16px","320px","64px","18px"}),"toast uses the scaled Figma floating-panel radius while retaining its existing size");
    check(script(L"(()=>{const s=getComputedStyle(document.querySelector('#view-toast'));return [s.backgroundColor,s.borderColor,s.backdropFilter]})()")
        ==nlohmann::json::array({"rgba(28, 30, 34, 0.86)","rgba(255, 255, 255, 0.1)","none"}),"toast shares the matte surface and has no blur pass in either renderer");
    check(script(L"(()=>{const t=document.querySelector('#view-toast');return !t.hidden&&getComputedStyle(t).pointerEvents==='none'&&!document.querySelector('#view-divider')&&!document.querySelector('#view-preview')})()")==true,"drag artwork is absent and toast cannot capture browser input");
    auto nativeVisuals=focusVisuals;nativeVisuals["nativeMaterial"]=true;view->PostWebMessageAsJson(wide(nativeVisuals.dump()).c_str());
    wait([&]{return script(L"['window-toolbar','meeting-menu','view-toast'].every(id=>getComputedStyle(document.getElementById(id)).backdropFilter==='none')")==true;},"native compositor path disables duplicate CSS backdrop passes");
    view->PostWebMessageAsJson(wide(focusVisuals.dump()).c_str());
    wait([&]{return script(L"getComputedStyle(document.getElementById('view-toast')).backdropFilter")=="none";},"standalone HTML keeps the same blur-free matte toast");
    check(script(L"(()=>{const a=getComputedStyle(document.querySelector('#toast-layout')),b=getComputedStyle(document.querySelector('#toast-view'));return parseInt(a.fontWeight)>parseInt(b.fontWeight)&&parseFloat(a.fontSize)>parseFloat(b.fontSize)&&getComputedStyle(document.querySelector('#view-toast')).flexDirection==='column'})()")==true,"Layout is the heavier first line; View is a lighter separate line");
    auto gridToast=focusVisuals;gridToast["viewToast"]={{"visible",true},{"layout","Grid layout"},{"view",""}};view->PostWebMessageAsJson(wide(gridToast.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#toast-layout').textContent==='Grid Mode'&&document.querySelector('#toast-view').hidden")==true;},"Grid toast follows the public mode name");
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#view-toast').hidden")==true;},"host expiry removes toast and canceled guide");
    auto noticeVisuals=frame;noticeVisuals["viewToast"]={{"visible",true},{"text","NearHub Cast joined. Double-click to show all."},{"bounds",{{"x",380},{"y",628},{"width",520},{"height",64}}}};
    view->PostWebMessageAsJson(wide(noticeVisuals.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#toast-layout').textContent")=="NearHub Cast joined. Double-click to show all.";},"approved arrival text appears in the actual production DOM");
    check(script(L"(()=>{const t=document.querySelector('#view-toast'),s=getComputedStyle(t);return !t.hidden&&s.width==='520px'&&s.height==='64px'&&s.borderRadius==='16px'&&s.pointerEvents==='none'})()")==true,"arrival and control notices share the rounded material without capturing input");
    check(script(L"document.querySelector('#toast-touchback-help').hidden")==true,"ordinary notices have no help action");
    auto macHelpFrame=frame;
    macHelpFrame["viewToast"]={{"visible",true},{"text",ReceiverText(UiLanguage::English,"noticeAppleTailTouchback")},
        {"helpAction",true},{"helpActionHeight",40},{"bounds",{{"x",380},{"y",588},{"width",520},{"height",104}}}};
    view->PostWebMessageAsJson(wide(macHelpFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#toast-touchback-help').hidden")==false;},"Apple Tail toast reveals the help action");
    check(script(L"getComputedStyle(document.querySelector('#toast-touchback-help')).pointerEvents")=="auto","the help action receives clicks inside a passive toast");
    script(L"document.querySelector('#toast-touchback-help').click()");
    wait([&]{return helpCommands.size()==1;},"toast action asks the host to open help");
    check(helpCommands.back().at("open")==true,"toast opens the help page");
    macHelpFrame["touchbackHelp"]={{"visible",true},{"bounds",{{"x",390},{"y",140},{"width",500},{"height",440}}}};
    view->PostWebMessageAsJson(wide(macHelpFrame.dump()).c_str());
    wait([&]{return script(L"document.activeElement.id")=="touchback-help-close";},"help opens and receives keyboard focus");
    check(script(L"document.querySelector('#touchback-help-ios-unavailable').textContent")==ReceiverText(UiLanguage::English,"touchbackHelpIosUnavailable"),"help displays the iOS and iPadOS support limitation");
    check(script(L"[...document.querySelectorAll('#touchback-help li')].map(item=>[...item.querySelectorAll('strong')].map(term=>term.textContent))")==
        nlohmann::json::array({nlohmann::json::array({"System Settings","Displays","built-in display"}),
            nlohmann::json::array({"Use as","Mirror for Tail"}),nlohmann::json::array({"built-in display","Tail","Optimize for"})}),
        "Mac help emphasizes the system controls in display setup order");
    check(script(L"document.querySelector('#touchback-help-app-steps').textContent.includes('NearHub Cast App')")==true,
        "help includes the App alternative");
    check(script(L"document.querySelector('#touchback-help a')===null")==true &&
        script(L"document.querySelector('#touchback-help-download-url').textContent")==utf8(TouchbackHelpDownloadUrl),
        "receiver help shows the download address as plain text");
    check(script(L"document.querySelector('#touchback-help-download').textContent")==
        ReceiverText(UiLanguage::English,"touchbackHelpDownload"),"help tells the sender to open the address on their Mac");
    script(L"document.querySelector('#touchback-help-close').click()");
    wait([&]{return helpCommands.size()==2;},"close reaches the native bridge");
    check(helpCommands.back().at("open")==false,"help can be closed without acting on the share");
    macHelpFrame.erase("touchbackHelp");view->PostWebMessageAsJson(wide(macHelpFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#touchback-help').hidden&&document.activeElement.id==='toast-touchback-help'")==true;},"closing help restores the visible opener's focus");
    script(L"document.querySelector('#input-help').click()");
    wait([&]{return helpCommands.size()==3;},"the remote control settings also open help");
    check(helpCommands.back().at("open")==true,"settings opens the same help page");
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#view-toast').hidden")==true;},"expired arrival notice is removed");
    check(script(L"getComputedStyle(document.querySelector('#pairing .code-value')).color")=="rgb(255, 255, 255)","requested white code rather than brand-blue text");
    auto bannerOnly=frame;bannerOnly["rows"]=nlohmann::json::array();
    ControlsFrame privateChallenge;privateChallenge.pairing={{"WebCast","AB12",""}};
    privateChallenge.airplayPasswords={{"private owner","1234",""}};
    bannerOnly["pairing"]["entries"]=nlohmann::json::array();
    for(const auto& entry:PairingDisplayEntries(privateChallenge,true))
        bannerOnly["pairing"]["entries"].push_back({{"label",entry.label},{"code",entry.code},{"status",entry.status}});
    bannerOnly["pairing"]["airplay"]=true;bannerOnly["pairing"]["columns"]=1;
    bannerOnly["pairing"]["bounds"]={{"x",460},{"y",6},{"width",360},{"height",44}};
    view->PostWebMessageAsJson(wide(bannerOnly.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#pairing .code-label').textContent")=="AirPlay";},"manually revealed top bar uses the current AirPlay request");
    check(script(L"document.querySelector('#pairing').textContent.includes('AB12')")==false,"WebCast text cannot show through an AirPlay popup");
    check(script(L"(()=>{const p=document.querySelector('#pairing .code-entry'),r=p.getBoundingClientRect();return r.width===360&&r.y===7&&getComputedStyle(p).opacity==='1'})()")==true,"AirPlay text uses the popup column width and vertical alignment");
    bannerOnly["pairing"]["coveredByPasswordPopup"]=true;
    view->PostWebMessageAsJson(wide(bannerOnly.dump()).c_str());
    wait([&]{return script(L"getComputedStyle(document.querySelector('#pairing .code-entry')).opacity")=="0";},"aligned popup suppresses the second text paint to prevent blurry overlap");
    check(script(L"document.querySelector('#pairing .code-value').textContent")=="1234","top bar retains the same current AirPlay content while the popup paints it");
    bannerOnly["pairing"]["coveredByPasswordPopup"]=false;
    bannerOnly["pairing"]["airplay"]=false;
    bannerOnly["pairing"]["bounds"]=frame["pairing"]["bounds"];
    bannerOnly["pairing"]["entries"]=nlohmann::json::array();
    for(const auto& entry:PairingDisplayEntries(privateChallenge,false))
        bannerOnly["pairing"]["entries"].push_back({{"label",entry.label},{"code",entry.code},{"status",entry.status}});
    view->PostWebMessageAsJson(wide(bannerOnly.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#pairing .code-label').textContent")=="WebCast";},"top bar must restore WebCast when the popup lease ends despite a retained pending challenge");
    check(script(L"document.querySelector('#pairing').textContent.includes('1234')")==false,"expired private code is removed from the DOM instead of becoming visible after the popup disappears");
    check(script(L"getComputedStyle(document.querySelector('#pairing .code-entry')).opacity")=="1","expired popup cannot leave fallback code hidden by the overlap mask");
    bannerOnly["pairing"]["entries"]=frame["pairing"]["entries"];
    bannerOnly["pairing"]["airplay"]=false;
    bannerOnly["pairing"]["entries"][0]["code"]="CD34";
    view->PostWebMessageAsJson(wide(bannerOnly.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#pairing .code-value').textContent")=="CD34";},"new valid code replaces old code with no cast rows");
    check(script(L"document.querySelector('#pairing').textContent.includes('1234')")==false,"consumed AirPlay code is removed, not retained as current");
    bannerOnly["pairing"]["entries"][0]["code"]="<img src=x onerror=alert(1)>";
    view->PostWebMessageAsJson(wide(bannerOnly.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#pairing .code-value').textContent")=="<img src=x onerror=alert(1)>";},"untrusted text is never HTML");
    check(script(L"document.querySelectorAll('#pairing img').length")==0,"pairing display cannot inject an element");
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('.toolbar .source-action').length")==2;},"first two real DOM controls");
    check(script(L"(()=>{const n=document.querySelector('nav');return [n.style.left,n.style.top,getComputedStyle(n).flexDirection]})()")
        ==nlohmann::json::array({"584px","260px","column"}),"production page uses the source right-center vertical rail");
    check(script(L"document.querySelectorAll('.toolbar button').length")==4,"expand, control, audio and disconnect belong to one per-source rail");
    check(script(L"[...document.querySelectorAll('.source-button:not(.source-stop)')].every(b=>{const s=getComputedStyle(b);return Math.abs(parseFloat(s.paddingTop)-4)<.01&&Math.abs(parseFloat(s.paddingLeft)-32/3)<.01&&parseFloat(s.borderTopWidth)===1&&parseFloat(s.borderRadius)===12})")==true,"source controls match the original Figma padding, stroke and radius at one-third scale");
    check(script(L"(()=>{const r=document.documentElement,n=r.classList.contains('native-material');r.classList.remove('native-material');const ok=[...document.querySelectorAll('.toolbar button')].every(b=>getComputedStyle(b).backdropFilter==='none');r.classList.toggle('native-material',n);return ok})()")==true,"matte source actions never sample a live backdrop in either renderer");
    wait([&]{return script(L"document.querySelectorAll('.toolbar img').length===3&&[...document.querySelectorAll('.toolbar img')].every(i=>i.complete&&i.naturalWidth===48&&Math.abs(i.getBoundingClientRect().width-16)<.01)")==true;},"original 48px Figma icons are loaded locally and rendered at the shared 16 DIP scale");
    check(script(L"[...document.querySelector('.toolbar').children].map(b=>b.classList.contains('source-expand')?'expand':b.classList.contains('source-input-toggle')?'input':b.classList.contains('source-audio')?'audio':'stop')")==nlohmann::json::array({"expand","input","audio","stop"}),"Figma rail order is expand, input, audio, disconnect");
    script(L"document.querySelector('.source-expand').click()");wait([&]{return expandCommands.size()==1;},"expand click crosses the real page bridge once");
    check(expandCommands[0]["target"]==target&&expandCommands[0]["expectedMeetingRevision"].is_string()&&expandCommands[0]["expectedSettingsRevision"].is_string(),"source expansion carries exact target and lossless role/settings revisions");
    script(L"document.querySelector('.source-expand').click()");check(expandCommands.size()==1,"pending source expansion cannot repeat");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",expandCommands[0]["requestId"]},{"accepted",true}}.dump()).c_str());
    wait([&]{return script(L"!document.querySelector('.source-expand').disabled")==true;},"expand acknowledgement releases all source actions");
    const auto expandIcon=script(L"document.querySelector('.source-expand img').src");
    check(script(L"document.querySelector('.source-expand').getAttribute('aria-pressed')")=="false","acknowledgement alone does not invent a full-screen state");
    auto expandedFrame=frame;expandedFrame["rows"][0]["expanded"]=true;view->PostWebMessageAsJson(wide(expandedFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('.source-expand').getAttribute('aria-pressed')")=="true";},"confirmed full-screen or Focus frame selects the restore state");
    check(script(L"document.querySelector('.source-expand img').src")!=expandIcon,"expanded source uses the exact inward-corner Figma asset");
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('.source-expand img').src")==expandIcon;},"returning to Sidebar or windowed mode restores the expand asset");
    check(script(L"getComputedStyle(document.querySelector('#window-toolbar')).backdropFilter")=="none"&&script(L"getComputedStyle(document.querySelector('#window-toolbar')).backgroundImage.includes('linear-gradient')")==true,"title strip shares the matte gradient without a compositor blur");
    // Color transitions need a presented WebView, not its hidden setup phase.
    ShowWindow(hwnd,SW_SHOWNOACTIVATE);controller->put_IsVisible(TRUE);UpdateWindow(hwnd);
    wait([&]{return script(L"document.querySelector('.source-input-toggle').dataset.tone")=="neutral";},"baseline source control is inactive");
    const auto neutralControl=script(L"getComputedStyle(document.querySelector('.source-input-toggle')).backgroundImage");
    auto activeRowFrame=frame;activeRowFrame["rows"][0]["inputControl"]["enabled"]=true;activeRowFrame["rows"][0]["inputControl"]["tone"]="success";
    view->PostWebMessageAsJson(wide(activeRowFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('.source-input-toggle').getAttribute('aria-pressed')")=="true";},"control-on state follows the authoritative row");
    wait([&]{return script(L"getComputedStyle(document.querySelector('.source-input-toggle')).backgroundImage")!=neutralControl;},"control-on material becomes visible");
    const auto activeControl=script(L"getComputedStyle(document.querySelector('.source-input-toggle')).backgroundImage");
    check(activeControl!=neutralControl,"confirmed control-on has a distinct material");
    activeRowFrame["rows"][0]["inputControl"]["tone"]="warning";view->PostWebMessageAsJson(wide(activeRowFrame.dump()).c_str());
    wait([&]{return script(L"getComputedStyle(document.querySelector('.source-input-toggle')).backgroundImage")!=activeControl;},"pending control is visually distinct from confirmed control-on");
    auto masterOffFrame = activeRowFrame;
    auto& masterOffRow = masterOffFrame["rows"][0];
    masterOffFrame["touchback"]["masterEnabled"] = false;
    masterOffRow["inputControl"]["masterEnabled"] = false;
    masterOffRow["toolbar"]["y"] = 260 + 80.0 / 3;
    masterOffRow["toolbar"]["height"] = 440.0 / 3;
    view->PostWebMessageAsJson(wide(masterOffFrame.dump()).c_str());
    wait([&]{return script(LR"js((() => {
        const rail = document.querySelector('.toolbar');
        const buttons = [...rail.children].filter(button => getComputedStyle(button).display !== 'none');
        if (buttons.length !== 3 || !buttons[0].matches('.source-expand') ||
            !buttons[1].matches('.source-audio') || !buttons[2].matches('.source-stop')) return false;
        const [expand, audio, stop] = buttons.map(button => button.getBoundingClientRect());
        const step = 160 / 3;
        return Math.abs(audio.y - expand.y - step) < .05 &&
            Math.abs(stop.y - audio.y - step) < .05 &&
            Math.abs(stop.bottom - rail.getBoundingClientRect().bottom) < .05;
    })())js")==true;},"master off removes the source input action and closes the gap",2000);
    const auto inputCountBeforeHiddenClick = touchbackCommands.size();
    script(L"document.querySelector('.source-input-toggle').click()");
    check(touchbackCommands.size() == inputCountBeforeHiddenClick,
        "a hidden source action cannot send a stale touchback request");
    auto waitingFrame = frame;
    auto& waitingRow = waitingFrame["rows"][0];
    waitingRow["audioLocked"] = true;
    waitingRow["audioHidden"] = true;
    waitingRow["toolbar"] = masterOffRow["toolbar"];
    view->PostWebMessageAsJson(wide(waitingFrame.dump()).c_str());
    wait([&]{return script(LR"js((() => {
        const rail = document.querySelector('.toolbar');
        const audio = rail.querySelector('.source-audio');
        const input = rail.querySelector('.source-input-toggle').getBoundingClientRect();
        const stop = rail.querySelector('.source-stop').getBoundingClientRect();
        return audio.disabled && !audio.getClientRects().length &&
            Math.abs(stop.y - input.y - 160 / 3) < .05 &&
            Math.abs(stop.bottom - rail.getBoundingClientRect().bottom) < .05;
    })())js")==true;},"locked sidebar audio has no box between input and stop",2000);
    check(script(L"(()=>{const b=document.querySelector('.source-audio');b.focus();b.click();b.dispatchEvent(new MouseEvent('click'));return b!==document.activeElement})()")==true &&
        commands.empty(), "hidden audio cannot take focus or submit a command");
    auto twoButtons = waitingFrame;
    twoButtons["rows"][0]["inputControl"]["masterEnabled"] = false;
    twoButtons["rows"][0]["toolbar"]["height"] = 280.0 / 3;
    view->PostWebMessageAsJson(wide(twoButtons.dump()).c_str());
    wait([&]{return script(LR"js((() => {
        const rail = document.querySelector('.toolbar');
        const stop = rail.querySelector('.source-stop').getBoundingClientRect();
        return !rail.querySelector('.source-audio').getClientRects().length &&
            Math.abs(stop.y - rail.getBoundingClientRect().y - 160 / 3) < .05 &&
            Math.abs(stop.bottom - rail.getBoundingClientRect().bottom) < .05;
    })())js")==true;},"input off leaves only expand and stop on the preview",2000);
    auto lockedFrame = frame;
    lockedFrame["rows"][0]["audioLocked"] = true;
    view->PostWebMessageAsJson(wide(lockedFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('.source-audio:disabled')?.getClientRects().length")==1;},
        "a lock outside the waiting area disables audio without hiding it");
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('.source-audio:enabled')?.getClientRects().length")==1;},
        "promotion restores the audio action on the same source");
    check(script(L"document.querySelector('.source-input-toggle').getAttribute('aria-pressed')")=="false","backend disable removes the control-on indication");
    check(script(L"getComputedStyle(document.querySelector('.source-input-toggle')).display") == "grid",
        "the source input action returns when the master is reenabled");
    script(L"(()=>{const b=document.querySelector('.toolbar .source-action');b.dispatchEvent(new PointerEvent('pointerdown',{pointerType:'touch',bubbles:true}));b.dispatchEvent(new PointerEvent('pointerup',{pointerType:'touch',bubbles:true}));})()");
    check(commands.empty(),"touch reveal/press alone never sends audio or stop");
    script(L"document.querySelector('.toolbar .source-action').click()");
    wait([&]{return commands.size()==1;},"click produces one fenced desired-state command");
    check(commands[0].enabled&&commands[0].target.session.generation==9007199254740993ULL,"exact 64-bit target and explicit enable survive browser bridge");
    check(script(L"document.querySelector('.toolbar .source-action').getAttribute('aria-pressed')")=="false","UI does not optimistically claim backend audio state");
    script(L"document.querySelector('.toolbar .source-action').click()");check(commands.size()==1,"pending action disables repeat click");
    view->PostWebMessageAsJson(wide(waitingFrame.dump()).c_str());
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[0].requestId},{"accepted",true}}.dump()).c_str());
    wait([&]{return script(L"document.querySelector('.source-stop:enabled')!==null && document.querySelector('.source-audio').disabled && !document.querySelector('.source-audio').getClientRects().length")==true;},
        "a late acknowledgement cannot restore audio after demotion");
    row["enabled"]=true;row["effective"]=true;frame["rows"][0]=row;view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('.toolbar .source-action').getAttribute('aria-pressed')")=="true";},"backend state updates icon");
    const auto onIcon=script(L"document.querySelector('.source-audio img').src");
    auto priming=frame;
    priming["rows"][0]["effective"]=false;
    view->PostWebMessageAsJson(wide(priming.dump()).c_str());
    wait([&]{return script(L"!!document.querySelector('.source-audio.waiting[aria-pressed=true]')")==true;},
        "unready audio keeps its enabled choice with a waiting indication");
    view->PostWebMessageAsJson(wide(waitingFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('.source-audio').hidden")==true;},"locked preview hides the audio control");
    auto muted=frame;
    muted["rows"][0]["enabled"]=muted["rows"][0]["effective"]=false;
    view->PostWebMessageAsJson(wide(muted.dump()).c_str());
    wait([&]{return script(L"!!document.querySelector('.source-audio:enabled:not([hidden]):not(.waiting)[aria-pressed=false]')")==true;},
        "returning muted primary shows an operable off button without a waiting indication");
    check(script(L"document.querySelector('.source-audio img').src")!=onIcon&&commands.size()==1,
        "a new primary frame switches the icon without sending an enable command");
    script(L"document.querySelectorAll('.toolbar .source-action')[1].click()");wait([&]{return commands.size()==2;},"stop click bridge");
    check(commands[1].action==nearcast::presentation::PresentationControlAction::StopCasting,"stop is a per-session action, not global close");
    auto previewRow=row;previewRow["target"]["sessionId"]="B";previewRow["target"]["slotId"]=1;
    previewRow["toolbar"]["x"]=1114;previewRow["enabled"]=false;previewRow["effective"]=false;
    frame["rows"].push_back(previewRow);view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('.toolbar .source-action').length")==4;},"two toolbars coexist in one real WebView");
    auto previewFrame=frame;
    previewFrame["waitingShare"]={{"count",1},{"compact",true},{"bounds",{{"x",844},{"y",464},{"width",420},{"height",240}}}};
    for(auto& entry:previewFrame["pairing"]["entries"]){entry["code"]="";entry["status"]="UI preview";}
    view->PostWebMessageAsJson(wide(previewFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('#pairing .code-value').length")==0;},"preview contains no pairing codes");
    script(L"document.body.style.background='linear-gradient(90deg,#1d2c3d 49.8%,#14212f 50%)';(()=>{for(const [text,x] of [['Synthetic A',25],['Synthetic B',75]]){const n=document.createElement('div');n.className='synthetic-source';n.textContent=text;Object.assign(n.style,{position:'absolute',left:x+'%',top:'50%',transform:'translate(-50%,-50%)',color:'#b9c9da',fontSize:'28px',pointerEvents:'none'});document.body.append(n)}const n=document.createElement('div');n.textContent='Synthetic UI preview - no live media or pairing codes';Object.assign(n.style,{position:'absolute',bottom:'16px',left:'50%',transform:'translateX(-50%)',color:'#9aacbf',fontSize:'14px'});document.body.append(n)})()");
    // Capture actual production HTML styling; the native video is intentionally
    // absent in this DOM fixture. The PNG is visual evidence, not hardware proof.
    ShowWindow(hwnd,SW_SHOWNOACTIVATE);UpdateWindow(hwnd);
    BOOL webVisible=FALSE;controller->get_IsVisible(&webVisible);
    std::cout<<"preview parentVisible="<<IsWindowVisible(hwnd)<<" controllerVisible="<<webVisible<<std::endl;
    controller->put_IsVisible(TRUE);
    auto capture=[&](const char* path){
    ComPtr<IStream> image;check(SUCCEEDED(CreateStreamOnHGlobal(nullptr,TRUE,&image)),"preview stream");
    bool captured=false;HRESULT captureResult=E_FAIL;
    const auto requestCapture=view->CapturePreview(COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_PNG,image.Get(),Callback<ICoreWebView2CapturePreviewCompletedHandler>(
        [&](HRESULT h)->HRESULT{captureResult=h;captured=true;return S_OK;}).Get());
    if(FAILED(requestCapture)){std::cerr<<"CapturePreview request HRESULT="<<std::hex<<requestCapture<<'\n';}
    check(SUCCEEDED(requestCapture),"CapturePreview request accepted");
    wait([&]{return captured;},"real WebView preview");check(SUCCEEDED(captureResult),"preview capture succeeds");
    HGLOBAL data=nullptr;GetHGlobalFromStream(image.Get(),&data);STATSTG stat{};image->Stat(&stat,STATFLAG_NONAME);
    auto* pixels=GlobalLock(data);std::ofstream preview(path,std::ios::binary);preview.write(static_cast<const char*>(pixels),static_cast<std::streamsize>(stat.cbSize.QuadPart));preview.close();GlobalUnlock(data);
    };
    capture("presentation-controls-preview.png");
    auto materialPreview=previewFrame;materialPreview.erase("waitingShare");materialPreview["meeting"]=meetingFrame["meeting"];
    materialPreview["meeting"]["section"]="layout";materialPreview["meeting"]["view"]="split";
    materialPreview["viewToast"]={{"visible",true},{"layout","Grid layout"},{"view",""}};
    view->PostWebMessageAsJson(wide(materialPreview.dump()).c_str());
    wait([&]{return script(L"!document.querySelector('#meeting-menu').hidden&&!document.querySelector('#view-toast').hidden")==true;},"chrome material preview includes title, flyout and toast");
    capture("figma-chrome-material-preview.png");
    auto inputPreview=previewFrame;inputPreview.erase("waitingShare");inputPreview["meeting"]={{"supported",true},{"menuOpen",true},{"section","input"},{"view","split"}};
    view->PostWebMessageAsJson(wide(inputPreview.dump()).c_str());
    wait([&]{return script(L"!document.querySelector('#meeting-menu').hidden&&!document.querySelector('#input-control-options').hidden")==true;},"input panel preview uses the production settings surface");
    check(script(L"(()=>{const card=document.querySelector('.touchback-target'),button=card.querySelector('button');return button.getBoundingClientRect().width>=card.clientWidth-40})()")==true,"native input action has a full-width touch target rather than wrapping into a caption-sized button");
    capture("touchback-controls-preview.png");
    view->PostWebMessageAsJson(wide(previewFrame.dump()).c_str());
    auto waitingPreview=previewFrame;waitingPreview["rows"]=nlohmann::json::array();
    waitingPreview["waitingShare"]={{"count",1},{"compact",false},{"bounds",{{"x",16},{"y",148},{"width",1248},{"height",556}}}};
    view->PostWebMessageAsJson(wide(waitingPreview.dump()).c_str());
    wait([&]{return script(L"!document.querySelector('#waiting-share').hidden&&!document.querySelector('#waiting-share').classList.contains('compact')")==true;},"full waiting preview ready without live codes");
    script(L"document.querySelectorAll('.synthetic-source').forEach(n=>n.hidden=true)");
    capture("webcast-waiting-preview.png");
    frame["rows"].erase(1);
    row["target"]["bindingGeneration"]="13";row["visible"]=false;row["inputControl"]["visible"]=false;frame["rows"][0]=row;
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('.toolbar .source-action:disabled').length")==0;},"new binding does not inherit pending command");
    check(script(L"document.querySelector('nav').classList.contains('visible')")==false,"replacement is hidden until its own reveal");
    frame["rows"]=nlohmann::json::array();view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('.toolbar .source-action').length")==0;},"withdrawal removes old controls");
    check(script(L"document.querySelector('#pairing .code-value').textContent")=="AB12","source withdrawal cannot hide the next-source code");
    auto offline=frame;offline["pairing"]["entries"]=nlohmann::json::array();view->PostWebMessageAsJson(wide(offline.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('#pairing .code-value').length")==0;},"offline frame immediately clears stale code text");
    // Keep a real detached node reference, as queued browser events can outlive
    // a binding. A late ack must not make it actionable or affect its peer.
    row["visible"]=true;row["inputControl"]["visible"]=true;frame["rows"]=nlohmann::json::array({row,previewRow});
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('.toolbar .source-action').length")==4;},"restore two live bindings");
    script(L"window.withdrawnControl=document.querySelector('nav');window.withdrawnButton=withdrawnControl.querySelector('.stop')");
    frame["rows"]=nlohmann::json::array({previewRow});
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('.toolbar .source-action').length")==2;},"withdraw A while B survives");
    const auto commandCount=commands.size(),holdCount=holds.size();
    script(L"withdrawnButton.click();withdrawnControl.dispatchEvent(new FocusEvent('focusin',{bubbles:true}))");
    script(L"true");
    check(commands.size()==commandCount&&holds.size()==holdCount,"detached withdrawn controls cannot send actions or holds");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[1].requestId},{"accepted",true}}.dump()).c_str());
    script(L"true");
    check(script(L"document.querySelectorAll('.toolbar .source-action').length")==2,"late acknowledgement cannot resurrect withdrawn controls");
    script(L"document.querySelector('.toolbar .source-action').click()");
    wait([&]{return commands.size()==commandCount+1;},"surviving view remains interactive after peer withdrawal");
    check(commands.back().target.session.id=="B","surviving action keeps its exact peer binding");
    // Real browser bounds expose small-card SVG overflow that rectangle-only
    // policy tests cannot see. Use fresh bindings, never prior pending actions.
    auto compact=frame;compact["window"]["visible"]=false;compact["pairing"]["entries"]=nlohmann::json::array();
    auto compactA=row;compactA["target"]["sessionId"]="compact-A";compactA["target"]["bindingGeneration"]="80";
    auto compactB=compactA;compactB["target"]["sessionId"]="compact-B";compactB["target"]["slotId"]=1;
    for(const double scale:{0.5,1.0,1.5}){
        const double w=40*scale,h=200*scale;
        compactA["toolbar"]={{"x",1000},{"y",220},{"width",w},{"height",h}};
        compactB["toolbar"]={{"x",1100},{"y",220},{"width",w},{"height",h}};
        compact["rows"]=nlohmann::json::array({compactA,compactB});view->PostWebMessageAsJson(wide(compact.dump()).c_str());
        wait([&]{return script(L"document.querySelectorAll('.toolbar').length")==2&&std::abs(script(L"document.querySelector('.toolbar').getBoundingClientRect().width").get<double>()-w)<.1;},"compact toolbar bounds are applied within browser subpixel rounding");
        check(script(LR"js((()=>{const inside=(a,b)=>a.left>=b.left-.1&&a.top>=b.top-.1&&a.right<=b.right+.1&&a.bottom<=b.bottom+.1;return [...document.querySelectorAll('.toolbar')].every(n=>{const r=n.getBoundingClientRect();return [...n.querySelectorAll('button')].every(b=>{const q=b.getBoundingClientRect(),s=b.querySelector('.source-icon').getBoundingClientRect();return inside(q,r)&&inside(s,q)&&Math.abs((s.left+s.right-q.left-q.right)/2)<.1&&Math.abs((s.top+s.bottom-q.top-q.bottom)/2)<.1&&document.elementFromPoint((q.left+q.right)/2,(q.top+q.bottom)/2)?.closest('button')===b})})})())js")==true,
              "small and large real WebView buttons/icons fit their toolbar, stay centered and own their click points");
        check(script(L"getComputedStyle(document.querySelector('.toolbar')).flexDirection")== "column","short cards preserve vertical source controls");
    }
    const auto beforeCompact=commands.size();
    script(L"(()=>{const b=document.querySelector('.toolbar .source-action'),r=b.getBoundingClientRect();document.elementFromPoint((r.left+r.right)/2,(r.top+r.bottom)/2).closest('button').click()})()");
    wait([&]{return commands.size()==beforeCompact+1;},"compact audio click is delivered once");
    check(commands.back().target.session.id=="compact-A"&&commands.back().action==nearcast::presentation::PresentationControlAction::SetAudioEnabled,"compact audio cannot become a stop or target the adjacent source");
    script(L"(()=>{const b=document.querySelectorAll('.toolbar')[1].querySelector('.stop'),r=b.getBoundingClientRect();document.elementFromPoint((r.left+r.right)/2,(r.top+r.bottom)/2).closest('button').click()})()");
    wait([&]{return commands.size()==beforeCompact+2;},"adjacent compact stop click is delivered once");
    check(commands.back().target.session.id=="compact-B"&&commands.back().action==nearcast::presentation::PresentationControlAction::StopCasting,"compact stop retains the exact adjacent source fence");
    auto visualFrame=frame;visualFrame.erase("waitingShare");visualFrame.erase("meeting");visualFrame["window"]["visible"]=false;visualFrame["pairing"]["entries"]=nlohmann::json::array();
    auto visualA=row,visualB=row;visualA["target"]["sessionId"]="visual-A";visualB["target"]["sessionId"]="visual-B";
    visualA["toolbar"]={{"x",584},{"y",260},{"width",40},{"height",200}};visualB["toolbar"]={{"x",1224},{"y",260},{"width",40},{"height",200}};
    visualA["enabled"]=true;visualA["effective"]=true;visualA["inputControl"]={{"visible",true},{"enabled",true},{"tone","success"},{"supported",true},{"masterEnabled",true}};
    visualB["enabled"]=false;visualB["effective"]=false;visualB["inputControl"]={{"visible",true},{"enabled",false},{"tone","neutral"},{"supported",true},{"masterEnabled",true}};
    visualFrame["rows"]=nlohmann::json::array({visualA,visualB});view->PostWebMessageAsJson(wide(visualFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('.source-input-toggle').dataset.tone")=="success";},"visual fixture contains the new confirmed Figma control state");
    script(L"document.querySelectorAll('.synthetic-source').forEach(n=>n.hidden=false);for(const n of [...document.body.children])if(n.textContent==='Synthetic UI preview - no live media or pairing codes')n.remove()");
    wait([&]{return script(L"[...document.querySelectorAll('.toolbar img')].every(i=>i.complete&&i.naturalWidth===48)")==true;},"both control and audio icon states are decoded before capture");
    check(script(L"getComputedStyle(document.querySelector('.source-input-toggle')).backgroundImage.includes('radial-gradient')")==true,"confirmed control uses the latest Figma radial-gradient state");
    check(script(L"document.querySelectorAll('.source-input-toggle img')[0].src!==document.querySelectorAll('.source-input-toggle img')[1].src&&document.querySelectorAll('.source-audio img')[0].src!==document.querySelectorAll('.source-audio img')[1].src")==true,"confirmed and inactive states use the four exact Figma icon assets");
    auto moveBrowserMouse=[&](double x,double y){
        bool done=false;HRESULT mouseStatus=E_FAIL;const auto parameters=wide(nlohmann::json{{"type","mouseMoved"},{"x",x},{"y",y}}.dump());
        check(SUCCEEDED(view->CallDevToolsProtocolMethod(L"Input.dispatchMouseEvent",parameters.c_str(),Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>([&](HRESULT hr,LPCWSTR)->HRESULT{mouseStatus=hr;done=true;return S_OK;}).Get())),"fixture browser accepts mouse movement");
        wait([&]{return done;},"fixture mouse movement completes");check(SUCCEEDED(mouseStatus),"fixture mouse movement succeeds");
    };
    moveBrowserMouse(2,2);capture("source-controls-states-preview.png");
    const auto hoverCommands=commands.size(),hoverInput=touchbackCommands.size();
    for(const auto* selector:{L".source-expand",L".source-input-toggle",L".source-audio",L".source-stop"}){
        const auto expression=std::wstring(L"(()=>{const b=document.querySelector('")+selector+L"'),r=b.getBoundingClientRect();return [r.x+r.width/2,r.y+r.height/2]})()";
        const auto point=script(expression.c_str());moveBrowserMouse(point[0].get<double>(),point[1].get<double>());
        wait([&]{return script(L"[...document.querySelectorAll('.source-button:hover')].some(b=>parseFloat(getComputedStyle(b,'::after').opacity)>.05)")==true;},"each source action has visible mouse-hover feedback");
        if(std::wstring(selector)==L".source-input-toggle"){
            check(script(L"getComputedStyle(document.querySelector('.source-input-toggle')).backgroundImage.includes('radial-gradient')&&document.querySelector('.source-input-toggle').getAttribute('aria-pressed')==='true'")==true,"hover retains the confirmed control state");
            capture("source-controls-active-hover-preview.png");
        }
        if(std::wstring(selector)==L".source-stop"){
            check(script(L"getComputedStyle(document.querySelector('.source-stop'),'::after').backgroundColor")=="rgb(244, 67, 54)","disconnect hover uses a restrained destructive-action tint");
            capture("source-controls-disconnect-hover-preview.png");
        }
        moveBrowserMouse(2,2);
        wait([&]{return script(L"[...document.querySelectorAll('.source-button')].every(b=>parseFloat(getComputedStyle(b,'::after').opacity)===0)")==true;},"hover feedback clears when the mouse leaves");
    }
    check(commands.size()==hoverCommands&&touchbackCommands.size()==hoverInput,"hover cannot toggle input, audio, or disconnect a source");
    auto restoreVisual=visualFrame;restoreVisual["rows"][0]["expanded"]=true;view->PostWebMessageAsJson(wide(restoreVisual.dump()).c_str());
    wait([&]{return script(L"(()=>{const b=document.querySelector('.source-expand'),i=b.querySelector('img');return b.getAttribute('aria-pressed')==='true'&&i.complete&&i.naturalWidth===48&&Math.abs(i.getBoundingClientRect().width-16)<.01})()")==true;},"the visible restore asset retains its original root and effective icon geometry");
    capture("source-controls-expanded-icon-preview.png");
    controller->Close();view.Reset();controller.Reset();env.Reset();DestroyWindow(hwnd);FreeLibrary(loader);CoUninitialize();
    std::cout<<"Real production WebView DOM touch/click, acknowledgement and binding lifecycle passed\n";
}
// Unlike the DOM bridge test, this exercises a real held mouse button through
// the production WebView and observes the native top-level window position.
// Only this fixture's known HWND receives input; no receiver/sender is touched.
constexpr wchar_t dragTraceProperty[]=L"NearCastTestDragTrace";
constexpr UINT dragTraceBarrier=WM_APP+816;
struct NativeDragTrace;
std::atomic<NativeDragTrace*> nativeDragTrace{nullptr};
struct NativeDragTrace {
    HWND input=nullptr,visibleInput=nullptr,parent=nullptr;WNDPROC inputProcedure=nullptr,visibleInputProcedure=nullptr,parentProcedure=nullptr;HHOOK hook=nullptr;
    std::mutex mutex;std::vector<std::string> messages;
    std::atomic<bool> barrierReached{false},barrierReleased{false};
    std::atomic<unsigned> downs{0},updates{0},ups{0};
    void Dump(){std::lock_guard<std::mutex> lock(mutex);std::cerr<<"native receipts down="<<downs<<" update="<<updates<<" up="<<ups<<'\n';for(const auto& line:messages)std::cerr<<line<<'\n';}
    ~NativeDragTrace(){if(hook)UnhookWindowsHookEx(hook);auto* expected=this;nativeDragTrace.compare_exchange_strong(expected,nullptr);}
};
LRESULT CALLBACK traceNativeDragQueue(int code,WPARAM w,LPARAM l){
    auto* trace=nativeDragTrace.load();
    if(code==HC_ACTION&&w==PM_REMOVE&&trace){
        const auto& message=*reinterpret_cast<const MSG*>(l);
        if(GetAncestor(message.hwnd,GA_ROOTOWNER)==trace->parent&&
            (message.message==WM_POINTERDOWN||message.message==WM_POINTERUPDATE||message.message==WM_POINTERUP||message.message==WM_POINTERCAPTURECHANGED)){
            POINTER_INFO info{};const bool known=GetPointerInfo(GET_POINTERID_WPARAM(message.wParam),&info);const auto error=known?0:GetLastError();
            wchar_t name[128]{};GetClassNameW(message.hwnd,name,128);
            std::lock_guard<std::mutex> lock(trace->mutex);
            trace->messages.push_back("queue class="+utf8(name)+" message="+std::to_string(message.message)+" known="+std::to_string(known)+" error="+std::to_string(error)+" flags="+std::to_string(info.pointerFlags));
        }
    }
    return CallNextHookEx(nullptr,code,w,l);
}
LRESULT CALLBACK traceNativeDrag(HWND hwnd,UINT message,WPARAM w,LPARAM l){
    auto& trace=*static_cast<NativeDragTrace*>(GetPropW(hwnd,dragTraceProperty));
    const bool pointer=message==WM_POINTERDOWN||message==WM_POINTERUPDATE||message==WM_POINTERUP||message==WM_POINTERCAPTURECHANGED;
    if(pointer||message==WM_ACTIVATE||message==WM_CANCELMODE||message==WM_CAPTURECHANGED||message==WM_LBUTTONDOWN||message==WM_LBUTTONUP){
        POINTER_INFO info{};const bool known=pointer&&GetPointerInfo(GET_POINTERID_WPARAM(w),&info);
        const auto error=pointer&&!known?GetLastError():0;
        const auto line=std::string(hwnd==trace.input?"caption":"parent")+" message="+std::to_string(message)+
            " pointer="+std::to_string(GET_POINTERID_WPARAM(w))+" known="+std::to_string(known)+
            " error="+std::to_string(error)+" flags="+std::to_string(info.pointerFlags)+
            " x="+std::to_string(info.ptPixelLocation.x)+" y="+std::to_string(info.ptPixelLocation.y);
        std::lock_guard<std::mutex> lock(trace.mutex);trace.messages.push_back(line);
    }
    if(message==dragTraceBarrier){
        trace.barrierReached=true;const auto limit=GetTickCount64()+5000;
        while(!trace.barrierReleased&&GetTickCount64()<limit)Sleep(1);
        return 0;
    }
    const auto result=CallWindowProcW(hwnd==trace.input?trace.inputProcedure:hwnd==trace.visibleInput?trace.visibleInputProcedure:trace.parentProcedure,hwnd,message,w,l);
    if(hwnd==trace.input||hwnd==trace.visibleInput){if(message==WM_POINTERDOWN)++trace.downs;else if(message==WM_POINTERUPDATE)++trace.updates;else if(message==WM_POINTERUP)++trace.ups;}
    return result;
}
void captionDragHost(){
    const auto previousDpi=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    NativeDragTrace trace;
    PresentationControlsHost host;const bool started=host.Start(false);check(started,host.Error().c_str());
    const HWND video=reinterpret_cast<HWND>(host.VideoWindowHandle()),parent=GetParent(video);
    const HWND input=FindWindowExW(parent,nullptr,L"NearCastPresentationDragSurface",nullptr);
    BYTE alpha=0;DWORD alphaFlags=0;
    check(input&&GetLayeredWindowAttributes(input,nullptr,&alpha,&alphaFlags)&&alpha==1&&(alphaFlags&LWA_ALPHA),
        "native caption input has no opaque WebView backing and retains hit testing");
    trace.input=input;trace.parent=parent;trace.inputProcedure=reinterpret_cast<WNDPROC>(GetWindowLongPtrW(input,GWLP_WNDPROC));trace.parentProcedure=reinterpret_cast<WNDPROC>(GetWindowLongPtrW(parent,GWLP_WNDPROC));
    SetPropW(input,dragTraceProperty,&trace);SetPropW(parent,dragTraceProperty,&trace);
    SetWindowLongPtrW(input,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(traceNativeDrag));SetWindowLongPtrW(parent,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(traceNativeDrag));
    trace.visibleInput=FindWindowExW(controlsWindow(parent),nullptr,L"NearCastPresentationDragSurface",nullptr);
    check(trace.visibleInput!=nullptr,"visible title has a native caption input above its compositor material");
    trace.visibleInputProcedure=reinterpret_cast<WNDPROC>(GetWindowLongPtrW(trace.visibleInput,GWLP_WNDPROC));
    SetPropW(trace.visibleInput,dragTraceProperty,&trace);SetWindowLongPtrW(trace.visibleInput,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(traceNativeDrag));
    nativeDragTrace=&trace;trace.hook=SetWindowsHookExW(WH_GETMESSAGE,traceNativeDragQueue,nullptr,GetWindowThreadProcessId(parent,nullptr));check(trace.hook!=nullptr,"owned caption thread input observer installed");
    using namespace nearcast::media::gstreamer;using namespace nearcast::media::gstreamer::presentation;
    RuntimeConfig bootstrap;std::filesystem::path root(NEARCAST_UNIFIED_GST_ROOT);
    bootstrap.runtimeBinDirectory=(root/"bin").u8string();bootstrap.pluginPath=(root/"lib/gstreamer-1.0").u8string();bootstrap.pluginSystemPath=bootstrap.pluginPath;
    bootstrap.pluginScanner=(root/"libexec/gstreamer-1.0/gst-plugin-scanner.exe").u8string();
    bootstrap.registryPath=(std::filesystem::temp_directory_path()/("nearcast-drag-gst-"+std::to_string(GetCurrentProcessId())+".bin")).u8string();
    check(ConfigureGStreamerRuntime(bootstrap),"caption fixture GStreamer bootstrap");
    PresentationClockDomainWinGst clock;check(clock.Start(),"caption fixture clock");
    VideoPresentationPipeline pipeline;VideoPipelineConfig config;config.windowHandle=host.VideoWindowHandle();
    check(pipeline.Start(clock,config),"real D3D11 sink under the caption drag fixture");
    wait([&]{return GetWindow(video,GW_CHILD)!=nullptr;},"D3D11 internal child is present while dragging");
    struct RestoreInput {
        POINT cursor{};HWND foreground=GetForegroundWindow();
        RestoreInput(){GetCursorPos(&cursor);}
        ~RestoreInput(){INPUT up{};up.type=INPUT_MOUSE;up.mi.dwFlags=MOUSEEVENTF_LEFTUP;SendInput(1,&up,sizeof(up));SetCursorPos(cursor.x,cursor.y);if(IsWindow(foreground))SetForegroundWindow(foreground);}
    } restore;
    const auto bounds=nearcast::test::PresentationFixtureBounds(parent,1000,700);
    // Leave room for the drag to move the top-right control on small desktops.
    constexpr LONG dragClearance=100;
    check(SetWindowPos(parent,nullptr,bounds.left,bounds.top,
        bounds.right-bounds.left-dragClearance,bounds.bottom-bounds.top-dragClearance,
        SWP_NOZORDER|SWP_NOACTIVATE),"size the owned window with room for caption drag");
    ControlsFrame frame;frame.pairing={{"WebCast","TEST",""}};host.Update(frame);
    check(host.RaiseWindow(),"isolated drag fixture raised");
    SetWindowPos(video,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    const HWND overlay=controlsWindow(parent);
    // Both z-order updates belong to the UI thread; do not assert the midpoint
    // observed by this test thread between its two native calls.
    const HWND toastInput=FindWindowExW(overlay,nullptr,L"NearCastPresentationToastInput",nullptr);
    check(toastInput!=nullptr,"caption fixture includes the existing transparent notice input layer");
    wait([&]{return GetWindow(parent,GW_CHILD)==input&&GetWindow(overlay,GW_OWNER)==parent;},
        "media child reorder restores caption and WebView above native video");
    const auto inputOwner=[&](POINT point){
        const auto hit=WindowFromPoint(point);wchar_t name[128]{};GetClassNameW(hit,name,128);
        const bool caption=hit==input||hit==FindWindowExW(overlay,nullptr,L"NearCastPresentationDragSurface",nullptr);
        if(!caption){
            RECT bounds{};GetWindowRect(input,&bounds);
            std::cout<<"caption input diagnostic: foregroundFixture="<<(GetForegroundWindow()==parent)
                <<" hitInput="<<(hit==input)<<" hitClass="<<utf8(name)<<" bounds="<<bounds.left<<','<<bounds.top<<','<<bounds.right<<','<<bounds.bottom<<std::endl;
        }
        return caption;
    };
    const auto drag=[&](const char* label,bool faded=false){
        const auto scale=GetDpiForWindow(parent)/96.0;
        POINT point{static_cast<LONG>(180*scale),static_cast<LONG>(24*scale)};ClientToScreen(parent,&point);
        SetForegroundWindow(parent);SetCursorPos(point.x,point.y);
        SendMessageW(video,WM_MOUSEMOVE,0,MAKELPARAM(static_cast<int>(180*scale),static_cast<int>(24*scale)));
        std::this_thread::sleep_for(std::chrono::milliseconds(faded?4400:250));
        if(faded)check(!host.ControlsVisible(),"mouse starts with a fully faded title strip");
        check(inputOwner(point),"mouse input belongs to caption surface above D3D11 and WebView");
        std::cout<<"fixture press at "<<point.x<<','<<point.y<<std::endl;
        RECT before{};GetWindowRect(parent,&before);
        INPUT input{};input.type=INPUT_MOUSE;input.mi.dwFlags=MOUSEEVENTF_LEFTDOWN;
        check(SendInput(1,&input,sizeof(input))==1,"fixture mouse down injected");
        std::this_thread::sleep_for(std::chrono::milliseconds(70));
        check(GetAncestor(GetForegroundWindow(),GA_ROOT)==parent,"actual caption press activates the owned window before dragging");
        for(int step=1;step<=5;++step){
            input.mi.dwFlags=MOUSEEVENTF_MOVE|MOUSEEVENTF_ABSOLUTE|MOUSEEVENTF_VIRTUALDESK;
            input.mi.dx=MulDiv(point.x+18*step-GetSystemMetrics(SM_XVIRTUALSCREEN),65535,GetSystemMetrics(SM_CXVIRTUALSCREEN)-1);
            input.mi.dy=MulDiv(point.y+14*step-GetSystemMetrics(SM_YVIRTUALSCREEN),65535,GetSystemMetrics(SM_CYVIRTUALSCREEN)-1);
            check(SendInput(1,&input,sizeof(input))==1,"fixture held mouse moved");
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
        input.mi.dwFlags=MOUSEEVENTF_LEFTUP;input.mi.dx=input.mi.dy=0;SendInput(1,&input,sizeof(input));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        RECT after{};GetWindowRect(parent,&after);
        POINT cursor{};GetCursorPos(&cursor);std::cout<<"fixture release at "<<cursor.x<<','<<cursor.y<<std::endl;
        std::cout<<label<<": before="<<before.left<<','<<before.top<<" after="<<after.left<<','<<after.top<<" fullscreen="<<host.WindowState().fullscreen<<std::endl;
        check(!host.WindowState().fullscreen&&!host.WindowState().maximized&&
            (before.left!=after.left||before.top!=after.top),label);
    };
    const auto fullscreenButtonPoint=[&]{
        RECT client{};
        GetClientRect(parent,&client);
        const int inset=MulDiv(28,GetDpiForWindow(parent),96);
        return POINT{client.right-inset,inset};
    };
    const auto fullscreenButtonVisible=[&]{
        const auto point=fullscreenButtonPoint();
        const auto region=CreateRectRgn(0,0,0,0);
        const bool visible=host.ControlsVisible()&&GetWindowRgn(overlay,region)!=ERROR&&PtInRegion(region,point.x,point.y);
        DeleteObject(region);
        return visible;
    };
    const auto returnToFullscreen=[&]{
        check(fullscreenButtonVisible(),"drag from fullscreen exposes the configured-off fullscreen button");
        auto point=fullscreenButtonPoint();
        check(ClientToScreen(parent,&point),"map the fullscreen button to the desktop");
        check(MonitorFromPoint(point,MONITOR_DEFAULTTONULL)!=nullptr,"the fullscreen button is on a display after the drag");
        const auto overControls=[&]{return GetAncestor(WindowFromPoint(point),GA_ROOT)==overlay;};
        wait(overControls,"the owned controls receive input at the fullscreen button",2500);
        POINT cursor{};
        check(SetCursorPos(point.x,point.y)&&GetCursorPos(&cursor)&&
            cursor.x==point.x&&cursor.y==point.y&&overControls(),"place the cursor on the owned fullscreen button");
        INPUT click[2]{};
        click[0].type=click[1].type=INPUT_MOUSE;
        click[0].mi.dwFlags=MOUSEEVENTF_LEFTDOWN;
        click[1].mi.dwFlags=MOUSEEVENTF_LEFTUP;
        check(SendInput(2,click,sizeof(INPUT))==2,"click the temporary fullscreen button once");
        wait([&]{return host.WindowState().fullscreen;},"clicking the button returns to fullscreen");
        wait([&]{return !fullscreenButtonVisible();},"fullscreen honors the hidden button setting again");
        // Dispatch Escape after the WebView's fullscreen callback can finish resizing the window.
        check(PostMessageW(video,WM_KEYDOWN,VK_ESCAPE,0),"queue Escape on the presentation thread");
        wait([&]{return !host.WindowState().fullscreen&&!fullscreenButtonVisible();},
            "a non-drag restore respects the hidden fullscreen button setting");
    };
    const auto maximize=[&]{
        check(ShowWindowAsync(parent,SW_MAXIMIZE)!=FALSE,"queue native maximize on the presentation thread");
        wait([&]{const auto state=host.WindowState();return state.maximized&&!state.fullscreen;},
            "maximized drag starting state");
    };
    drag("normal WebView immediate press-and-drag moves the actual native window");
    check(host.SetTopBarOptions({TopBarTrigger::CanvasClick,false})&&!fullscreenButtonVisible(),
        "ordinary window starts with the fullscreen button hidden");
    SendMessageW(video,WM_KEYDOWN,VK_F11,0);check(host.WindowState().fullscreen,"fullscreen drag starting state");
    check(!fullscreenButtonVisible(),"fullscreen respects the hidden button setting before dragging");
    drag("fullscreen immediate press-and-drag restores and moves the actual native window");
    returnToFullscreen();
    maximize();
    drag("maximized immediate press-and-drag restores and moves the actual native window");
    check(!fullscreenButtonVisible(),"a drag from native maximized bounds respects the hidden fullscreen button setting");
    check(InitializeTouchInjection(10,TOUCH_FEEDBACK_NONE)!=FALSE,"isolated native touch injection available");
    const auto touchDrag=[&](const char* label,bool faded=false,bool delayed=false){
        POINT point{MulDiv(180,GetDpiForWindow(parent),96),MulDiv(24,GetDpiForWindow(parent),96)};ClientToScreen(parent,&point);
        SetForegroundWindow(parent);SetCursorPos(point.x,point.y);
        SendMessageW(video,WM_MOUSEMOVE,0,MAKELPARAM(MulDiv(180,GetDpiForWindow(parent),96),MulDiv(24,GetDpiForWindow(parent),96)));
        std::this_thread::sleep_for(std::chrono::milliseconds(faded?4400:250));
        if(faded)check(!host.ControlsVisible(),"touch starts with a fully faded title strip");
        check(inputOwner(point),"touch input belongs to caption surface above D3D11 and WebView");
        RECT before{};GetWindowRect(parent,&before);
        const auto upBefore=trace.ups.load();
        struct ReleaseQueue{NativeDragTrace& trace;std::thread thread;~ReleaseQueue(){trace.barrierReleased=true;if(thread.joinable())thread.join();}} releaseQueue{trace};
        if(delayed){trace.barrierReached=false;trace.barrierReleased=false;PostMessageW(input,dragTraceBarrier,0,0);wait([&]{return trace.barrierReached.load();},"owned caption diagnostic barrier reached");}
        POINTER_TOUCH_INFO contact{};contact.pointerInfo.pointerType=PT_TOUCH;contact.pointerInfo.pointerId=0;
        const auto inject=[&](DWORD flags,POINT p){
            contact.pointerInfo.pointerFlags=flags;contact.pointerInfo.ptPixelLocation=p;
            contact.touchMask=TOUCH_MASK_CONTACTAREA;contact.rcContact={p.x-2,p.y-2,p.x+2,p.y+2};
            if(!InjectTouchInput(1,&contact))throw std::runtime_error("fixture touch injection failed: error="+std::to_string(GetLastError())+" flags="+std::to_string(flags)+" at="+std::to_string(p.x)+","+std::to_string(p.y));
        };
        inject(POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT,point);
        for(int i=0;i<4;++i){std::this_thread::sleep_for(std::chrono::milliseconds(20));inject(POINTER_FLAG_UPDATE|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT,point);}
        POINT end{};for(int step=1;step<=5;++step){end={point.x+18*step,point.y+14*step};inject(POINTER_FLAG_UPDATE|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT,end);std::this_thread::sleep_for(std::chrono::milliseconds(30));}
        inject(POINTER_FLAG_UP,end);
        if(delayed)releaseQueue.thread=std::thread([&]{Sleep(400);trace.barrierReleased=true;});
        else trace.barrierReleased=true;
        // Injection enqueues asynchronous native input. Inspect the window only
        // after its own UI procedure has completed the final UP, not after a
        // scheduler-dependent sleep. No hold threshold is added to the gesture.
        try{wait([&]{return trace.ups.load()>upBefore;},"native touch-up completes before inspecting window position");}
        catch(...){trace.Dump();throw;}
        RECT after{};GetWindowRect(parent,&after);
        const bool upProcessedAtRead=trace.ups.load()>upBefore;
        if(releaseQueue.thread.joinable())releaseQueue.thread.join();
        std::cout<<label<<": before="<<before.left<<','<<before.top<<" after="<<after.left<<','<<after.top<<" fullscreen="<<host.WindowState().fullscreen<<std::endl;
        std::cout<<"native touch-up processed at position assertion="<<upProcessedAtRead<<std::endl;
        if(before.left==after.left&&before.top==after.top)trace.Dump();
        check(!host.WindowState().fullscreen&&!host.WindowState().maximized&&(before.left!=after.left||before.top!=after.top),label);
    };
    touchDrag("normal touch immediate press-and-drag moves the actual native window");
    SendMessageW(video,WM_KEYDOWN,VK_F11,0);
    touchDrag("fullscreen touch immediate press-and-drag restores and moves the actual native window");
    returnToFullscreen();
    maximize();
    touchDrag("maximized touch immediate press-and-drag restores and moves the actual native window");
    touchDrag("queued touch input is inspected only after native completion",false,true);
    drag("faded title first mouse press moves without a reveal tap",true);
    touchDrag("faded title first touch moves without a reveal tap",true);
    maximize();
    POINT tap{MulDiv(180,GetDpiForWindow(parent),96),MulDiv(24,GetDpiForWindow(parent),96)};ClientToScreen(parent,&tap);
    SetCursorPos(tap.x,tap.y);std::this_thread::sleep_for(std::chrono::milliseconds(50));
    INPUT click{};click.type=INPUT_MOUSE;click.mi.dwFlags=MOUSEEVENTF_LEFTDOWN;SendInput(1,&click,sizeof(click));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));click.mi.dwFlags=MOUSEEVENTF_LEFTUP;SendInput(1,&click,sizeof(click));
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    check(host.WindowState().maximized,"stationary tap never restores maximized bounds");
    check(host.TakeCommands().empty(),"caption dragging never creates media operations");
    pipeline.Stop();clock.Stop();host.Stop();
    if(trace.hook){UnhookWindowsHookEx(trace.hook);trace.hook=nullptr;}nativeDragTrace=nullptr;
    check(!IsWindow(input),"caption input destroyed with its host");
    SetThreadDpiAwarenessContext(previousDpi);
}
void backgroundHost(){
    PresentationControlsHost host;check(host.Start(),host.Error().c_str());
    const HWND video=reinterpret_cast<HWND>(host.VideoWindowHandle()),parent=GetParent(video);
    std::cout<<"startup visible="<<host.WindowState().visible<<" style=0x"<<std::hex<<GetWindowLongPtrW(parent,GWL_STYLE)<<std::dec<<std::endl;
    check(!host.WindowState().visible&&!(GetWindowLongPtrW(parent,GWL_STYLE)&WS_CAPTION),"startup is hidden and borderless");
    BOOL nc=TRUE;check(SUCCEEDED(DwmGetWindowAttribute(parent,DWMWA_NCRENDERING_ENABLED,&nc,sizeof(nc)))&&!nc,"DWM native title/icon/buttons are actually disabled, not just missing WS_CAPTION");
    ControlsFrame frame;frame.pairing={{"WebCast","DEMO",""}};host.Update(frame);
    SendMessageW(parent,WM_TIMER,1,0);check(!host.WindowState().visible,"an idle persistent code does not open the startup window");
    frame.waitingShares={"webcast-peer-generation-1"};host.Update(frame);
    wait([&]{return host.WindowState().visible;},"connected WebCast awaiting selection opens the background receiver before media");
    SendMessageW(parent,WM_CLOSE,0,0);host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    check(!host.WindowState().visible,"same waiting peer cannot undo manual hide");
    frame.waitingShares.push_back("webcast-peer-generation-2");host.Update(frame);
    wait([&]{return host.WindowState().visible;},"a second pending peer is new activity");
    frame.waitingShares.clear();host.Update(frame);
    wait([&]{return !host.WindowState().visible;},"last pre-share disconnect returns to background without media");
    frame.incomingRequests={"pending-auth-1"};host.Update(frame);
    SendMessageW(parent,WM_TIMER,1,0);check(!host.WindowState().visible,"authentication alone cannot open the media window");
    nearcast::presentation::PresentationControlTarget a{{"A",1},0,1,1},b{{"B",1},1,1,1};
    frame.incomingRequests.clear();frame.regions={{a,{0,0,0,1280,720},false,false}};host.Update(frame);
    wait([&]{return host.WindowState().visible;},"first media admission has been processed");
    waitForAdmissionCompletion(parent);
    frame.regions.clear();frame.waitingShares={"stopped-share-fixture"};host.Update(frame);
    wait([&]{return host.WindowState().visible;},"stop share keeps waiting presentation visible");
    const auto waitingVideo=reinterpret_cast<HWND>(host.VideoWindowHandle());
    check(waitingVideo!=nullptr,"waiting transition retains video host");
    // The next frame is a media resume on the same connection, then UI tests
    // below continue through focus, hide and minimize admission boundaries.
    frame.waitingShares.clear();frame.regions={{a,{0,0,0,1280,720},false,false}};host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    waitForAdmissionCompletion(parent);
    HWND other=CreateWindowExW(0,L"STATIC",L"NearCast admission z-order fixture",WS_OVERLAPPEDWINDOW|WS_VISIBLE,
        0,0,200,120,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    check(other!=nullptr,"create independent z-order fixture");
    SetWindowPos(other,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    SetWindowPos(other,HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    wait([&]{return isAbove(other,parent);},"independent fixture starts above receiver");
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    check(isAbove(other,parent),"ordinary refresh does not raise an existing source");
    frame.waitingShares={"webcast-peer-new"};host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    // Z-order becomes observable between the two SetWindowPos calls in the
    // temporary topmost raise. Wait for the completed transition before the
    // test thread starts another native z-order operation.
    const auto settledAbove=[&]{return isAbove(parent,other)&&!(GetWindowLongPtrW(parent,GWL_EXSTYLE)&WS_EX_TOPMOST);};
    wait(settledAbove,"new WebCast waiting page completes its temporary raise");
    SetWindowPos(other,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    SetWindowPos(other,HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    wait([&]{return isAbove(other,parent);},"fixture returns above receiver before media admission");
    frame.waitingShares.clear();
    frame.regions.push_back({b,{1,640,0,640,720},false,false});host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    wait(settledAbove,"new media admission completes its raise above an ordinary window");
    check(!(GetWindowLongPtrW(parent,GWL_EXSTYLE)&WS_EX_TOPMOST),"admission raise does not leave a persistent topmost window");
    DestroyWindow(other);frame.regions.pop_back();host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(parent,WM_CLOSE,0,0);
    check(!host.WindowState().visible&&!host.CloseRequested()&&IsWindow(video),"close hides without sealing media or receiving");
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);check(!host.WindowState().visible,"same cast cannot reopen a manually hidden window");
    frame.regions.push_back({b,{1,640,0,640,720},false,false});
    closeDuringAdmissionRefresh(host,parent,frame);
    check(!host.WindowState().visible,"close consumes a concurrently queued admission instead of reopening on its delayed update");
    frame.regions.back().target.session.generation++;
    closeDuringAdmissionRefresh(host,parent,frame,false,true);
    check(!host.WindowState().visible,"close during native ShowWindow cannot be undone by the outer show");
    frame.regions.back().target.session.generation++;host.Update(frame);
    wait([&]{return host.WindowState().visible;},"a newly joined cast can reopen the hidden window");
    frame.regions.back().target.session.generation++;
    closeDuringAdmissionRefresh(host,parent,frame,true);
    check(host.WindowState().minimized,"native minimize consumes concurrent admission even when Refresh is reentered");
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);check(host.WindowState().minimized,"ordinary updates preserve operator minimization");
    check(host.RaiseWindow()&&host.WindowState().visible&&!host.WindowState().minimized,"explicit raise restores a minimized window");
    SendMessageW(parent,WM_SYSCOMMAND,SC_MAXIMIZE,0);check(host.WindowState().maximized,"borderless window can maximize");
    check(host.RaiseWindow()&&host.WindowState().maximized,"raise preserves an already maximized window");
    SendMessageW(video,WM_KEYDOWN,VK_F11,0);check(host.WindowState().fullscreen,"fullscreen is explicit, not inferred from missing caption");
    SendMessageW(video,WM_KEYDOWN,VK_ESCAPE,0);check(!host.WindowState().fullscreen&&host.WindowState().maximized,"fullscreen restores prior maximized state");
    frame.regions.pop_back();host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);check(host.WindowState().visible,"one withdrawal preserves the other view");
    frame.regions.clear();host.Update(frame);wait([&]{return !host.WindowState().visible;},"last withdrawal automatically returns to background");
    check(host.RaiseWindow()&&host.WindowState().visible,"control can show an idle window to read the cast code");
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);check(host.WindowState().visible,"idle updates do not cancel an explicit raise");
    SendMessageW(parent,WM_COMMAND,PresentationExitCommand,0);check(host.CloseRequested()&&IsWindow(video),"explicit exit seals UI before borrowed HWND teardown");
    host.Stop();check(!IsWindow(video),"background host reclaims its own native windows");
    std::cout<<"Background startup, admission wake, close/minimize, idle hide, raise and fullscreen lifecycle passed\n";
}
void authPromptHost(){
    const auto previousDpi=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    PresentationControlsHost host;check(host.Start(true,{TopBarTrigger::CanvasClick,true,false,true,true,true,true}),host.Error().c_str());
    const HWND video=reinterpret_cast<HWND>(host.VideoWindowHandle()),parent=GetParent(video);
    const DWORD uiThread=GetWindowThreadProcessId(parent,nullptr);
    const auto prompt=[&]{
        HWND result=nullptr,candidate=nullptr;
        while((candidate=FindWindowExW(nullptr,candidate,L"NearCastAirPlayPasswordToast",nullptr)))
            if(GetWindowThreadProcessId(candidate,nullptr)==uiThread){result=candidate;break;}
        return result;
    };
    const auto promptVisible=[&]{return prompt()&&IsWindowVisible(prompt());};
    const auto promptAboveMain=[&]{
        for(HWND above=GetWindow(parent,GW_HWNDPREV);above;above=GetWindow(above,GW_HWNDPREV))
            if(above==prompt())return true;
        return false;
    };
    ControlsFrame frame;frame.pairing={{"WebCast","TEST",""}};host.Update(frame);
    SendMessageW(parent,WM_TIMER,1,0);
    check(!promptVisible()&&!host.WindowState().visible,"idle WebCast code never creates a popup");
    frame.airplayPasswords={{"AirPlay #1","1234",""}};
    const auto popupStarted=GetTickCount64();
    frame.incomingRequests={"candidate1:challenge1"};host.Update(frame);
    wait(promptVisible,"hidden media window presents an independent AirPlay password prompt");
    const HWND toast=prompt();
    COLORREF key=0;BYTE alpha=0;DWORD alphaFlags=0;
    check((GetWindowLongPtrW(toast,GWL_EXSTYLE)&WS_EX_LAYERED)&&!GetLayeredWindowAttributes(toast,&key,&alpha,&alphaFlags),"native popup uses per-pixel glass opacity without fading credential text");
    check(GetWindow(toast,GW_CHILD)==nullptr,"no child WebView backing rectangle behind the native popup");

    RECT promptBounds{};GetWindowRect(toast,&promptBounds);
    check(promptBounds.bottom-promptBounds.top==MulDiv(PairingStripHeightDip,GetDpiForWindow(parent),96),"background auth popup has exactly the main strip height, including DPI");
    check(promptBounds.right-promptBounds.left<=MulDiv(360,GetDpiForWindow(parent),96),"background auth popup is a narrow strip");
    const auto checkIsland=[&]{
        MONITORINFO monitor{sizeof(monitor)};RECT popup{};
        check(GetMonitorInfoW(MonitorFromWindow(parent,MONITOR_DEFAULTTONEAREST),&monitor)&&GetWindowRect(prompt(),&popup),"read owned island/monitor geometry");
        const int width=popup.right-popup.left,height=popup.bottom-popup.top;
        check(popup.top==monitor.rcWork.top&&popup.left==monitor.rcWork.left+(monitor.rcWork.right-monitor.rcWork.left-width)/2,
            "AirPlay island is anchored to the screen work-area top center in every window state");
        check(height==MulDiv(PairingStripHeightDip,GetDpiForWindow(parent),96),"screen island retains the top-bar height at actual DPI");
        const auto shape=CreateRectRgn(0,0,0,0);const auto regionType=GetWindowRgn(prompt(),shape);
        const bool notch=regionType!=ERROR&&PtInRegion(shape,0,0)&&PtInRegion(shape,width-1,0)&&
            PtInRegion(shape,width/2,0)&&PtInRegion(shape,1,height/2)&&
            PtInRegion(shape,MulDiv(8,GetDpiForWindow(parent),96),height/2)&&
            !PtInRegion(shape,1,height-2)&&PtInRegion(shape,width/2,height-2);
        DeleteObject(shape);check(notch,"screen strip is flush at its entire top edge with straight sides and smooth lower corners");
    };
    checkIsland();
    check(!host.WindowState().visible&&GetForegroundWindow()!=toast,"auth prompt neither opens the media window nor takes keyboard focus");
    check((GetWindowLongPtrW(toast,GWL_EXSTYLE)&(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW))==(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW),"auth prompt is non-activating and absent from taskbar");
    wchar_t title[128]{};GetWindowTextW(toast,title,128);
    check(std::wstring(title)==L"NearHub Cast AirPlay password","native title exposes no password or WebCast code");
    std::this_thread::sleep_for(std::chrono::milliseconds(4200));
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    check(promptVisible(),"background password prompt remains readable beyond the ordinary chrome timeout");
    // Some senders retain or reconnect control transports while a password
    // dialog is open or canceled. An unchanged pending challenge must not keep
    // a topmost surface visible until the authentication-attempt timeout.
    wait([&]{host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);return !promptVisible();},
        "background password prompt expires even while the same challenge keeps refreshing");
    const auto popupElapsed=GetTickCount64()-popupStarted;
    std::cout<<"AirPlay popup request-to-expiry interval="<<popupElapsed<<"ms"<<std::endl;
    check(popupElapsed>=7900&&popupElapsed<10000,"background password prompt expires at about eight seconds");
    for(unsigned i=0;i<4;++i){host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);}
    check(!promptVisible(),"expired pending challenge cannot reopen the background prompt on another refresh");
    frame.incomingRequests={"candidate1:challenge2"};host.Update(frame);
    wait(promptVisible,"fresh challenge identity reopens the prompt even when its four digits match");
    frame.airplayPasswords.clear();frame.incomingRequests.clear();frame.pairing.resize(1);host.Update(frame);
    wait([&]{return !promptVisible();},"challenge expiry/cancel immediately withdraws the password prompt");
    nearcast::presentation::PresentationControlTarget a{{"auth-test",1},0,1,1};
    frame.regions={{a,{0,0,0,1280,720},false,false}};host.Update(frame);
    wait([&]{return host.WindowState().visible;},"actual media admission opens the main window");
    const HWND overlay=controlsWindow(parent);
    const HRGN authRegion=CreateRectRgn(0,0,0,0);GetWindowRgn(overlay,authRegion);
    RECT authClient{};GetClientRect(parent,&authClient);
    check(!host.ControlsVisible(),"consumed authentication cannot reveal WebCast on admission");DeleteObject(authRegion);

    // Start at submission, not after waiting for another thread's region:
    // readiness/COM scheduling is allowed to consume part of the eight seconds.
    check(host.RaiseWindow(),"foreground auth fixture raises only its owned presentation");
    activateOwnedFixture(parent);
    wait([&]{return GetAncestor(GetForegroundWindow(),GA_ROOT)==parent;},"owned presentation is actually foreground before testing in-window auth");
    // Activation changes foreground before its queued caption click is handled.
    // Observe that activity first, then wait for its lease to expire.
    SendMessageW(video,WM_LBUTTONDOWN,0,MAKELPARAM(180,24));
    wait([&]{return host.ControlsVisible();},"an explicit click reveals the top bar before its idle timeout");
    RECT idleBounds{};GetWindowRect(parent,&idleBounds);
    // This phase tests an idle foreground window. Keep ambient operator mouse
    // input outside it, while the independent desktop prompt stays onscreen.
    SetWindowPos(parent,nullptr,-32000,-32000,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    wait([&]{return !host.ControlsVisible();},"ordinary raise lease expires before the foreground password request");
    const auto authStarted=GetTickCount64();
    frame.airplayPasswords={{"AirPlay #2","5678",""}};frame.incomingRequests={"candidate2:challenge2"};host.Update(frame);
    SendMessageW(parent,WM_TIMER,1,0);wait(promptVisible,"foreground password request always shows the independent popup");
    checkIsland();
    check(!host.ControlsVisible(),"AirPlay request changes content without revealing the top bar");
    std::this_thread::sleep_for(std::chrono::milliseconds(4200));
    check(promptVisible()&&!host.ControlsVisible(),"foreground popup remains readable without revealing the top bar");
    wait([&]{return !promptVisible();},"foreground password popup eventually hides while the challenge remains pending");
    const auto authElapsed=GetTickCount64()-authStarted;
    std::cout<<"AirPlay foreground popup request-to-expiry interval="<<authElapsed<<"ms"<<std::endl;
    check(authElapsed>=7900&&authElapsed<10000,"foreground password popup expires at about eight seconds without indefinite holds");
    SetWindowPos(parent,nullptr,idleBounds.left,idleBounds.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    struct ForegroundFixture {
        HWND window=CreateWindowExW(0,L"STATIC",L"NearCast synthetic foreground fixture",WS_OVERLAPPEDWINDOW,
            80,80,420,240,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        ~ForegroundFixture(){if(window)DestroyWindow(window);}
    } other;
    check(other.window!=nullptr,"create owned background-routing fixture");
    ShowWindow(other.window,SW_SHOW);SetForegroundWindow(other.window);
    // The receiver is deliberately topmost in this pixel fixture. Put our
    // other owned window in the same band before fencing its activation click.
    SetWindowPos(other.window,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    activateOwnedFixture(other.window); // Establish focus even when Windows denies SetForegroundWindow.
    wait([&]{return GetForegroundWindow()==other.window;},"owned unrelated window becomes foreground");
    SendMessageW(parent,WM_TIMER,1,0);
    check(!promptVisible(),"changing foreground cannot renew an expired challenge lease");
    frame.incomingRequests={"candidate2:challenge3"};host.Update(frame);
    wait(promptVisible,"new challenge shows a popup over a covered normal window");
    check(host.WindowState().visible&&!host.WindowState().minimized&&GetForegroundWindow()==other.window,
        "background auth never restores or activates the media window");
    const auto raiseWhilePumping=[&](const char* failure){
        // The previous foreground window belongs to this test thread,
        // including when minimizing the receiver activates it again.
        auto raise=std::async(std::launch::async,[&]{return host.RaiseWindow();});
        wait([&]{return raise.wait_for(std::chrono::milliseconds(0))==std::future_status::ready;},
            "receiver completes the operator raise while the old foreground queue pumps");
        check(raise.get(),failure);
    };
    raiseWhilePumping("operator returns to foreground media");
    SendMessageW(parent,WM_TIMER,1,0);check(promptVisible(),"bringing the main window forward keeps the popup visible");
    SendMessageW(parent,WM_SYSCOMMAND,SC_MAXIMIZE,0);
    check(host.WindowState().maximized&&promptVisible()&&promptAboveMain(),"maximized presentation still shows the separate AirPlay popup above the receiver");
    checkIsland();
    SendMessageW(video,WM_KEYDOWN,VK_F11,0);
    check(host.WindowState().fullscreen&&promptVisible()&&promptAboveMain(),"fullscreen presentation still shows the separate AirPlay popup above the receiver");
    checkIsland();
    SendMessageW(video,WM_KEYDOWN,VK_ESCAPE,0);
    SendMessageW(parent,WM_SYSCOMMAND,SC_RESTORE,0);
    RECT onscreen{};GetWindowRect(parent,&onscreen);
    SetWindowPos(parent,nullptr,-32000,-32000,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    wait(promptVisible,"offscreen foreground presentation still uses an onscreen auth popup");
    SetWindowPos(parent,nullptr,onscreen.left,onscreen.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    SendMessageW(parent,WM_TIMER,1,0);check(promptVisible(),"returning onscreen does not suppress the popup");
    checkIsland();
    frame.airplayPasswords.clear();frame.incomingRequests.clear();host.Update(frame);
    SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(parent,WM_SYSCOMMAND,SC_MINIMIZE,0);
    frame.airplayPasswords={{"AirPlay","5678",""}};frame.incomingRequests={"candidate-min:challenge-min"};host.Update(frame);
    wait(promptVisible,"minimized media window shows the separate password prompt");
    checkIsland();
    check(host.WindowState().minimized,"password request cannot undo operator minimization");
    raiseWhilePumping("explicit operator raise restores presentation");
    check(host.WindowState().visible&&!host.WindowState().minimized,"operator restore makes the media window visible");
    SendMessageW(parent,WM_TIMER,1,0);check(promptVisible(),"raising a minimized window does not withdraw its password popup");
    SendMessageW(parent,WM_CLOSE,0,0);
    wait(promptVisible,"hidden presentation keeps its pending auth visible in the small prompt");
    frame.airplayPasswords={{"AirPlay invalid","BAD",""}};host.Update(frame);
    wait([&]{return !promptVisible();},"malformed/withdrawn credentials cannot remain on the prompt");
    frame.airplayPasswords={{"AirPlay #3","9012",""}};host.Update(frame);wait(promptVisible,"a fresh challenge replaces invalid state");
    host.BeginShutdown();check(!promptVisible(),"shutdown synchronously removes the independent private prompt");
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);check(!promptVisible(),"late callbacks cannot reopen a shutdown prompt");
    host.Stop();check(!IsWindow(toast),"UI teardown destroys its auth window");
    PresentationControlsHost silent;check(silent.Start(false),silent.Error().c_str());
    silent.Update(frame);
    const HWND silentParent=GetParent(reinterpret_cast<HWND>(silent.VideoWindowHandle()));
    SendMessageW(silentParent,WM_TIMER,1,0);
    const DWORD silentThread=GetWindowThreadProcessId(silentParent,nullptr);
    HWND candidate=nullptr;
    while((candidate=FindWindowExW(nullptr,candidate,L"NearCastAirPlayPasswordToast",nullptr)))
        check(GetWindowThreadProcessId(candidate,nullptr)!=silentThread,"explicit no-display host cannot create its own password popup");
    silent.Stop();
    SetThreadDpiAwarenessContext(previousDpi);
    std::cout<<"AirPlay-only popup, independent foreground/maximize/fullscreen visibility, bounded lease, cancel and shutdown passed\n";
}
void embeddedHost(bool windowClose){
    using namespace nearcast::media::gstreamer;using namespace nearcast::media::gstreamer::presentation;
    struct RestoreCursor {
        POINT saved{};
        RestoreCursor(){check(GetCursorPos(&saved),"save the desktop cursor");}
        ~RestoreCursor(){SetCursorPos(saved.x,saved.y);}
    } cursor;
    PresentationControlsHost host;const bool started=host.Start(false,{TopBarTrigger::CanvasClick,true,false,true,true,true,true});check(started,host.Error().c_str());
    const auto window=host.VideoWindowHandle();check(IsWindow(reinterpret_cast<HWND>(window)),"product host exposes real borrowed video HWND");
    nearcast::presentation::PresentationControlTarget a{{"host-A",1},0,1,1},b{{"host-B",1},1,1,1};
    ControlsFrame input{1280,720,{{a,{0,0,0,640,720},true,true},{b,{1,640,0,640,720},false,false}}};
    input.pairing={{"WebCast","AB12",""}};
    ControlsFrame waiting;waiting.pairing=input.pairing;host.Update(waiting);
    const HWND parent=GetParent(reinterpret_cast<HWND>(window));
    check(host.RaiseWindow()&&host.WindowState().visible,"show the fixture before testing visible window controls");
    const auto bounds=nearcast::test::PresentationFixtureBounds(parent,1280,720);
    check(SetWindowPos(parent,nullptr,bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top,
        SWP_NOZORDER|SWP_NOACTIVATE),"fit the fixture to the physical display");
    // Native hit regions use physical client coordinates. Match the product's
    // DPI context and derive probes from the canonical projection, rather than
    // assuming a 1280x720 client and 96-DPI toolbar margins.
    RECT client{};check(GetClientRect(parent,&client),"real controls client extent");
    const auto dpi=GetDpiForWindow(parent);
    PresentationControls projection;projection.Update(input,client.right,client.bottom,dpi,0);
    const auto rows=projection.Rows(0);check(rows.size()==2,"two projected native controls");
    const auto center=[](const ControlRect& r){return POINT{static_cast<LONG>(r.x+r.width/2),static_cast<LONG>(r.y+r.height/2)};};
    const auto aHit=center(rows[0].toolbar),bHit=center(rows[1].toolbar);
    const auto aTouch=center(rows[0].area),bTouch=center(rows[1].area);
    const auto bannerHit=center(PairingBannerRect(input.pairing.size(),client.right,client.bottom,dpi));
    const HWND overlay=controlsWindow(parent);
    check(overlay!=nullptr,"one shared native controls surface exists");
    HWND chrome=GetWindow(overlay,GW_CHILD);
    while(chrome){wchar_t name[96]{};GetClassNameW(chrome,name,96);const std::wstring type(name);
        if(type!=L"NearCastPresentationDragSurface"&&type!=L"NearCastPresentationToastInput")break;chrome=GetWindow(chrome,GW_HWNDNEXT);}
    check(chrome&&(GetWindowLongPtrW(chrome,GWL_STYLE)&WS_VISIBLE),"production host must explicitly make its WebView controller visible");
    const auto hasPoint=[&](int x,int y){HRGN r=CreateRectRgn(0,0,0,0);GetWindowRgn(overlay,r);const bool inside=PtInRegion(r,x,y);DeleteObject(r);return inside;};
    waiting.waitingShares={"native-peer-1"};host.Update(waiting);
    const auto guideHit=center(WebCastWaitingRect(false,waiting.pairing.size(),client.right,client.bottom,dpi));
    wait([&]{return hasPoint(guideHit.x,guideHit.y);},"waiting artwork participates in the actual native WebView clip region");
    waiting.waitingShares.clear();host.Update(waiting);
    wait([&]{return !hasPoint(guideHit.x,guideHit.y);},"disconnect removes artwork from native clipping");
    wait([&]{return !host.ControlsVisible();},"pre-share information fades while retaining the shared transparent drag input");
    // Refresh polls the physical cursor as well as handling native messages.
    // Give both paths the same position before exercising a stationary cursor.
    POINT fixedCursor=bTouch;
    check(ClientToScreen(reinterpret_cast<HWND>(window),&fixedCursor),"map the stationary cursor to the test desktop");
    check(GetAncestor(WindowFromPoint(fixedCursor),GA_ROOTOWNER)==parent,"cursor stays on the owned fixture");
    check(SetCursorPos(fixedCursor.x,fixedCursor.y),"place the cursor at the repeated native message position");
    SendMessageW(parent,WM_TIMER,1,0);
    host.Update(input);
    SendMessageW(parent,WM_TIMER,1,0); // Apply the queued frame before the synthetic click.
    check(!host.ControlsVisible(),"source admission cannot implicitly reveal WebCast information");
    wait([&]{return !hasPoint(bannerHit.x,bannerHit.y);},"faded title removes the WebView backing completely");
    const HWND dragSurface=FindWindowExW(parent,nullptr,L"NearCastPresentationDragSurface",nullptr);
    check(dragSurface&&(GetWindowLongPtrW(dragSurface,GWL_STYLE)&WS_VISIBLE),"separate native input owns faded title gestures");
    check(!hasPoint(bHit.x,bHit.y),"hidden controls are not native hit targets");
    const POINT topHit{client.right-static_cast<LONG>(28*dpi/96),static_cast<LONG>(28*dpi/96)};
    check(!hasPoint(topHit.x,topHit.y),"faded window toolbar is not a native hit target");
    SendMessageW(reinterpret_cast<HWND>(window),WM_LBUTTONDOWN,0,MAKELPARAM(bTouch.x,bTouch.y));
    wait([&]{return hasPoint(bHit.x,bHit.y);},"native video single click reveals B toolbar");
    check(hasPoint(topHit.x,topHit.y),"same native reveal enables transparent window controls");
    check(hasPoint(bannerHit.x,bannerHit.y),"same native reveal enables the code strip in the title row");
    check(!hasPoint(aHit.x,aHit.y)&&host.TakeCommands().empty(),"first native reveal never activates a control or another view");
    wait([&]{SendMessageW(reinterpret_cast<HWND>(window),WM_MOUSEMOVE,0,MAKELPARAM(bTouch.x,bTouch.y));return !hasPoint(bHit.x,bHit.y);},"repeated same-position mouse notifications cannot prevent idle fade");
    wait([&]{return !host.ControlsVisible();},"window toolbar independently hides after its own fade");
    wait([&]{return !hasPoint(bannerHit.x,bannerHit.y);},"idle title has no lingering WebView backing");
    check(GetWindowLongPtrW(dragSurface,GWL_STYLE)&WS_VISIBLE,"idle title retains only its native caption input surface");
    SendMessageW(reinterpret_cast<HWND>(window),WM_LBUTTONDOWN,0,MAKELPARAM(aTouch.x,aTouch.y));
    wait([&]{return hasPoint(aHit.x,aHit.y);},"reveal A before individual withdrawal");
    ControlsFrame remaining{1280,720,{{b,{0,0,0,1280,720},false,false}}};remaining.pairing=input.pairing;host.Update(remaining);
    wait([&]{return !hasPoint(aHit.x,aHit.y);},"withdrawn view loses native hit region while peer survives");
    RuntimeConfig bootstrap;std::filesystem::path root(NEARCAST_UNIFIED_GST_ROOT);
    bootstrap.runtimeBinDirectory=(root/"bin").u8string();bootstrap.pluginPath=(root/"lib/gstreamer-1.0").u8string();bootstrap.pluginSystemPath=bootstrap.pluginPath;
    bootstrap.pluginScanner=(root/"libexec/gstreamer-1.0/gst-plugin-scanner.exe").u8string();
    bootstrap.registryPath=(std::filesystem::temp_directory_path()/("nearcast-ui-gst-"+std::to_string(GetCurrentProcessId())+".bin")).u8string();
    check(ConfigureGStreamerRuntime(bootstrap),"real GStreamer bootstrap");
    PresentationClockDomainWinGst clock;check(clock.Start(),"host clock");
    VideoPresentationPipeline video;VideoPipelineConfig config;config.windowHandle=window;
    check(video.Start(clock,config),"native product sink starts on UI-owned child");
    check(video.Snapshot().videoWindowHandle==window,"product pipeline records actual borrowed HWND");
    wait([&]{return FindWindowExW(reinterpret_cast<HWND>(window),nullptr,nullptr,nullptr)!=nullptr;},"real D3D11 internal window is parented to product host");
    const auto rebuilt=video.Rebuild().get();check(rebuilt.rebuilt&&video.Snapshot().videoWindowHandle==window,"shared rebuild preserves host binding");
    SendMessageW(reinterpret_cast<HWND>(window),WM_KEYDOWN,VK_F11,0);
    check((GetWindowLongPtrW(parent,GWL_STYLE)&WS_CAPTION)==0,"host supports fullscreen without recreating media window");
    SendMessageW(reinterpret_cast<HWND>(window),WM_KEYDOWN,VK_ESCAPE,0);
    check((GetWindowLongPtrW(parent,GWL_STYLE)&WS_CAPTION)==0&&!host.WindowState().fullscreen,"host restores borderless normal mode");
    SendMessageW(reinterpret_cast<HWND>(window),WM_LBUTTONDOWN,0,MAKELPARAM(bTouch.x,bTouch.y));
    wait([&]{return hasPoint(bHit.x,bHit.y);},"reveal live peer before shutdown");
    if(windowClose){
        SendMessageW(parent,WM_CLOSE,0,0);
        check(!host.CloseRequested(),"window close leaves receiving and media ownership alive");
        SendMessageW(parent,WM_COMMAND,PresentationExitCommand,0);
        check(host.CloseRequested(),"explicit native exit requests coordinated media teardown");
    }else{
        host.BeginShutdown();
        check(!host.CloseRequested(),"planned shutdown does not invent an operator close");
    }
    check(!hasPoint(bHit.x,bHit.y),"shutdown must remove native controls before blocking media teardown");
    check(!hasPoint(bannerHit.x,bannerHit.y),"shutdown clears the code banner native region before teardown");
    check(!IsWindowVisible(dragSurface),"shutdown removes native caption input before media teardown");
    host.BeginShutdown();host.BeginShutdown();host.Acknowledge("late-stale-request",true);
    host.Update(input);
    SendMessageW(reinterpret_cast<HWND>(window),WM_LBUTTONDOWN,0,MAKELPARAM(bTouch.x,bTouch.y));
    check(!hasPoint(bHit.x,bHit.y)&&host.TakeCommands().empty(),"late update and reveal cannot resurrect shutdown controls");
    check(!hasPoint(bannerHit.x,bannerHit.y),"late private-code update cannot resurrect sealed banner");
    check(!(GetWindowLongPtrW(chrome,GWL_STYLE)&WS_VISIBLE),"shutdown hides the real WebView controller before owner teardown");
    check(IsWindow(reinterpret_cast<HWND>(window)),"shutdown seal preserves borrowed HWND until native graph stops");
    video.Stop();clock.Stop();check(IsWindow(reinterpret_cast<HWND>(window)),"host outlives stopped native graph");host.Stop();
    check(!IsWindow(reinterpret_cast<HWND>(window)),"UI shutdown reclaims borrowed window after graph stops");
}
void compactControlsHost(){
    PresentationControlsHost host;check(host.Start(false),"compact native controls fixture starts");
    const auto video=reinterpret_cast<HWND>(host.VideoWindowHandle()),parent=GetParent(video);
    check(SendMessageW(parent,WM_GETICON,ICON_BIG,0)&&SendMessageW(parent,WM_GETICON,ICON_SMALL,0),"actual presentation host assigns both application icon sizes");
    const HWND overlay=controlsWindow(parent);
    check(overlay!=nullptr,"compact fixture has the real native WebView surface");
    RECT client{};GetClientRect(parent,&client);const auto dpi=GetDpiForWindow(parent);
    nearcast::presentation::PresentationControlTarget a{{"compact-main",1},0,1,1},b{{"compact-upper",1},1,2,1},c{{"compact-lower",1},2,3,1};
    for(const bool left:{false,true}){
        ControlsFrame frame;const double rail=204.8,main=1075.2;
        frame.regions={{a,{0,left?rail:0,0,main,720},false,false},
                       {b,{1,left?0:main,180,rail,115.2},false,false},
                       {c,{2,left?0:main,311.2,rail,115.2},false,false}};
        host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
        PresentationControls model;model.Update(frame,client.right,client.bottom,dpi,0);auto rows=model.Rows(0);
        for(std::size_t i=1;i<rows.size();++i){const auto& area=rows[i].area;
            SendMessageW(video,WM_MOUSEMOVE,0,MAKELPARAM(static_cast<int>(area.x+area.width/2),static_cast<int>(area.y+area.height/2)));
        }
        const auto matches=[&]{
            HRGN actual=CreateRectRgn(0,0,0,0);GetWindowRgn(overlay,actual);bool equal=true;
            for(std::size_t i=1;i<rows.size();++i){const auto& r=rows[i].toolbar;
                const int x=static_cast<int>(std::floor(r.x)),y=static_cast<int>(std::floor(r.y)),right=static_cast<int>(std::ceil(r.x+r.width)),bottom=static_cast<int>(std::ceil(r.y+r.height));
                // The transparent row includes independent buttons and their gaps.
                const auto diameter=0;
                const auto& area = rows[i].area;
                HRGN expected=CreateRoundRectRgn(x,y,right,bottom,diameter,diameter),part=CreateRectRgn(0,0,0,0);
                HRGN box = CreateRectRgn(static_cast<int>(std::floor(area.x)), static_cast<int>(std::floor(area.y)),
                    static_cast<int>(std::ceil(area.x + area.width)), static_cast<int>(std::ceil(area.y + area.height)));
                CombineRgn(part,actual,box,RGN_AND);equal=equal&&EqualRgn(expected,part);
                DeleteObject(part);DeleteObject(box);DeleteObject(expected);
            }
            const int gapX=static_cast<int>(rows[1].area.x+rows[1].area.width/2);
            const int gapY=static_cast<int>((rows[1].area.y+rows[1].area.height+rows[2].area.y)/2);
            equal=equal&&!PtInRegion(actual,gapX,gapY);DeleteObject(actual);return equal;
        };
        wait(matches,"compact left/right native clips match scaled WebView panels and leave the card gap inert");
        host.SetTouchbackMasterEnabled(false);
        frame.touchbackMasterEnabled = false;
        model.Update(frame, client.right, client.bottom, dpi, 0);
        rows = model.Rows(0);
        wait(matches, "master off immediately shrinks the native clips to the three remaining actions");
        frame.supportsMeeting = true;
        frame.primary = a.session;
        frame.meetingView = nearcast::presentation::MeetingView::Sidebar;
        frame.regions[1].audioLocked = frame.regions[2].audioLocked = true;
        host.Update(frame);
        model.Update(frame, client.right, client.bottom, dpi, 0);
        rows = model.Rows(0);
        wait(matches, "locked previews with input off retain only expand and stop");
        host.SetTouchbackMasterEnabled(true);
        frame.touchbackMasterEnabled = true;
        model.Update(frame, client.right, client.bottom, dpi, 0);
        rows = model.Rows(0);
        wait(matches, "restoring input keeps the audio slot out of the native preview clips");
        check(host.TakeCommands().empty(),"revealing compact controls and crossing their gap cannot issue a media action");
    }
    host.Stop();
}
void sourceExpandHost(){
    const auto previousDpi=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    PresentationControlsHost host;check(host.Start(false),"source expansion fixture starts");
    const auto video=reinterpret_cast<HWND>(host.VideoWindowHandle()),parent=GetParent(video);
    const auto surface=FindWindowExW(parent,nullptr,L"NearCastPresentationGestureSurface",nullptr);
    nearcast::presentation::PresentationControlTarget a{{"expand-a",1},0,8,3},b{{"expand-b",1},1,9,3};
    ControlsFrame frame{1280,720,{{a,{0,0,0,640,720},false,false},{b,{1,640,0,640,720},false,false}}};
    frame.supportsMeeting=true;frame.primary=a.session;frame.meetingRevision=7;frame.settingsRevision="9007199254740994";
    host.Update(frame);check(host.RaiseWindow(),"raise owned expansion fixture");
    const auto bounds=nearcast::test::PresentationFixtureBounds(parent,1000,700);
    SetWindowPos(parent,HWND_TOPMOST,bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top,SWP_NOACTIVATE);SendMessageW(parent,WM_TIMER,1,0);
    activateOwnedFixture(parent);
    RECT client{};GetClientRect(parent,&client);const auto body=MAKELPARAM(client.right/4,client.bottom/2);
    SendMessageW(surface,WM_LBUTTONDOWN,0,body);SendMessageW(surface,WM_LBUTTONDBLCLK,0,body);
    const auto gesture=host.TakeCommands();check(gesture.size()==1,"reference double tap emits one transition");
    struct RestoreCursor{POINT p{};RestoreCursor(){GetCursorPos(&p);}~RestoreCursor(){SetCursorPos(p.x,p.y);}} cursor;
    unsigned pulse=0;
    const auto expand=[&](unsigned source){
        GetClientRect(parent,&client);PresentationControls projection;projection.Update(frame,client.right,client.bottom,GetDpiForWindow(parent),0);
        const auto row=projection.Rows(0).at(source);const auto button=SourceControlButtonRect(row,0);
        SendMessageW(parent,WM_MOUSEMOVE,0,MAKELPARAM(static_cast<int>(row.area.x+row.area.width/2)+(++pulse%3),static_cast<int>(row.area.y+row.area.height/2)));
        POINT hit{static_cast<LONG>(button.x+button.width/2),static_cast<LONG>(button.y+button.height/2)};ClientToScreen(parent,&hit);
        wait([&]{const auto region=CreateRectRgn(0,0,0,0);GetWindowRgn(controlsWindow(parent),region);const bool included=PtInRegion(region,static_cast<int>(button.x+button.width/2),static_cast<int>(button.y+button.height/2));DeleteObject(region);return included;},"source expansion button owns a visible native input region");
        check(GetAncestor(WindowFromPoint(hit),GA_ROOTOWNER)==parent,"only the owned expansion fixture receives input");
        check(SetCursorPos(hit.x,hit.y),"place the cursor on the owned expansion button");
        wchar_t hitClass[96]{};GetClassNameW(WindowFromPoint(hit),hitClass,96);
        std::wcout<<L"expand click source="<<source<<L" revision="<<frame.meetingRevision<<L" pixel="<<hit.x<<L","<<hit.y<<L" class="<<hitClass<<std::endl;
        wait([&]{return nearcast::test::InvokePresentationButton(parent,hit);},
            "invoke the owned WebView expansion button when its accessibility provider is ready",2500);
    };
    const auto command=[&](unsigned source,nearcast::presentation::PresentationControlAction expected){
        expand(source);std::vector<PresentationControlCommand> result;
        try{wait([&]{auto next=host.TakeCommands();result.insert(result.end(),next.begin(),next.end());return !result.empty();},"expand reaches the product command owner");}
        catch(...){saveOwnedPreview(parent,L"source-expand-command-failure.png");throw;}
        check(result.size()==1&&!result[0].sidebarDoubleClickMasterRevision&&result[0].target==(source?b:a)&&result[0].action==expected&&result[0].expectedMeetingRevision==frame.meetingRevision,
            "expand retains exact source/revision and the same role transition as double tap");
        host.Acknowledge(result[0].requestId,true);Sleep(120);
    };
    command(0,gesture[0].action);
    frame.primary.reset();frame.meetingView=nearcast::presentation::MeetingView::Split;++frame.meetingRevision;host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    command(1,nearcast::presentation::PresentationControlAction::SetPrimary);
    frame.primary=a.session;frame.meetingView=nearcast::presentation::MeetingView::Focus;++frame.meetingRevision;host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    command(0,nearcast::presentation::PresentationControlAction::SetPrimary);
    frame.meeting.enabled=false;++frame.meetingRevision;host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    expand(0);wait([&]{return host.WindowState().fullscreen;},"ordinary source expansion enters window fullscreen");
    check(host.TakeCommands().empty(),"window fullscreen creates no presentation role mutation");Sleep(120);
    expand(0);wait([&]{return !host.WindowState().fullscreen;},"second ordinary source expansion restores the window");
    host.Stop();SetThreadDpiAwarenessContext(previousDpi);std::cout<<"Source expand: exact target, shared presentation transitions and window fullscreen passed\n";
}
void meetingHost(){
    PresentationControlsHost host;check(host.Start(false),"isolated meeting UI starts");
    const HWND video=reinterpret_cast<HWND>(host.VideoWindowHandle()),parent=GetParent(video);
    const HWND surface=FindWindowExW(parent,nullptr,L"NearCastPresentationGestureSurface",nullptr);
    check(surface!=nullptr,"independent native source input surface exists");
    nearcast::presentation::PresentationControlTarget a{{"meeting-a",1},0,8,3},b{{"meeting-b",1},1,9,3};
    ControlsFrame frame{1280,720,{{a,{0,0,0,640,720},false,false},{b,{1,640,0,640,720},false,false}}};
    frame.supportsMeeting=true;frame.meetingRevision=7;host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    RECT client{};GetClientRect(parent,&client);const auto point=MAKELPARAM(client.right/4,client.bottom/2);
    SendMessageW(surface,WM_LBUTTONDOWN,0,point);check(host.TakeCommands().empty(),"first native click only reveals controls");
    SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);auto commands=host.TakeCommands();
    check(commands.size()==1&&commands[0].target==a&&commands[0].action==nearcast::presentation::PresentationControlAction::SetPrimary&&commands[0].expectedMeetingRevision==7,"native double click queues one exact focus with meeting revision");
    check(!commands[0].sidebarDoubleClickMasterRevision,"Grid double-click does not request control");
    frame.primary=a.session;frame.meetingRevision=8;host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(surface,WM_LBUTTONDOWN,0,point);SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);commands=host.TakeCommands();
    check(commands.size()==1&&commands[0].action==nearcast::presentation::PresentationControlAction::SetFocusView,"default double main queues Focus instead of window fullscreen");
    frame.settingsRevision="9007199254740994";host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    const auto leftEdge=MAKELPARAM(12*GetDpiForWindow(parent)/96,client.bottom/3);
    SendMessageW(surface,WM_LBUTTONDOWN,0,leftEdge);SendMessageW(surface,WM_LBUTTONDBLCLK,0,leftEdge);commands=host.TakeCommands();
    check(commands.size()==1&&commands[0].settingField=="presentationSidebar"&&commands[0].settingValue=="\"left\""&&commands[0].expectedSettingsRevision=="9007199254740994","double left edge sets left rail through the settings service instead of exiting primary");
    frame.meeting.sidebar=nearcast::presentation::MeetingSidebar::Left;frame.settingsRevision="9007199254740995";host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(surface,WM_LBUTTONDOWN,0,leftEdge);SendMessageW(surface,WM_LBUTTONDBLCLK,0,leftEdge);
    check(host.TakeCommands().empty(),"repeated current-side edge gesture is idempotent and cannot end primary");
    const auto rightEdge=MAKELPARAM(client.right-12*GetDpiForWindow(parent)/96,client.bottom/3);
    SendMessageW(surface,WM_LBUTTONDOWN,0,rightEdge);
    frame.settingsRevision="9007199254740996";host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(surface,WM_LBUTTONDBLCLK,0,rightEdge);
    check(host.TakeCommands().empty(),"settings change between edge taps cancels the stale gesture");
    SendMessageW(surface,WM_LBUTTONDOWN,0,point);check(host.TakeCommands().empty(),"source body tap breaks the previous edge candidate");
    SendMessageW(surface,WM_LBUTTONDOWN,0,rightEdge);SendMessageW(surface,WM_LBUTTONDBLCLK,0,rightEdge);commands=host.TakeCommands();
    check(commands.size()==1&&commands[0].settingField=="presentationSidebar"&&commands[0].settingValue=="\"right\"","double right edge sets right rail without changing focus");
    auto letterboxed=frame;letterboxed.canvasWidth=640;letterboxed.meeting.sidebar=nearcast::presentation::MeetingSidebar::Right;
    letterboxed.regions[0].geometry.width=320;letterboxed.regions[1].geometry.x=320;letterboxed.regions[1].geometry.width=320;
    host.Update(letterboxed);SendMessageW(parent,WM_TIMER,1,0);
    HRGN sourceRegion=CreateRectRgn(0,0,0,0);GetWindowRgn(surface,sourceRegion);
    check(PtInRegion(sourceRegion,GET_X_LPARAM(leftEdge),GET_Y_LPARAM(leftEdge))&&!PtInRegion(sourceRegion,1,1),"real native input region includes outer letterbox edge and excludes caption");DeleteObject(sourceRegion);
    SendMessageW(surface,WM_LBUTTONDOWN,0,leftEdge);SendMessageW(surface,WM_LBUTTONDBLCLK,0,leftEdge);commands=host.TakeCommands();
    check(commands.size()==1&&commands[0].settingValue=="\"left\"","outer letterbox double tap sets side even beyond the projected source canvas");
    frame.primary.reset();frame.meetingRevision=9;host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(surface,WM_LBUTTONDOWN,0,point);
    frame.regions[0].geometry.width=480;frame.regions[1].geometry.x=480;frame.regions[1].geometry.width=800;
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);check(host.TakeCommands().empty(),"changed projected rectangle cancels the old first click even when target and role revision match");
    frame.meeting.enabled=false;host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(surface,WM_LBUTTONDOWN,0,point);SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);check(host.TakeCommands().empty(),"disabled meeting cannot intercept a role action");
    frame.meeting.enabled=true;frame.meeting.sidebar=nearcast::presentation::MeetingSidebar::Right;frame.primary=a.session;
    frame.meetingView=nearcast::presentation::MeetingView::Sidebar;frame.meetingRevision=10;
    frame.presentationSelected=true;frame.touchbackMasterRevision=15;
    frame.regions[0].geometry={0,0,0,1075.2,720};frame.regions[1].geometry={1,1075.2,302.4,204.8,115.2};
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    check(!FindWindowExW(parent,nullptr,L"NearCastPresentationDividerSurface",nullptr),"no divider drag capture surface remains");
    const auto preview=MAKELPARAM(static_cast<int>(client.right*.92),client.bottom/2);
    SendMessageW(surface,WM_LBUTTONDOWN,0,preview);SendMessageW(surface,WM_LBUTTONDBLCLK,0,preview);commands=host.TakeCommands();
    check(commands.size()==1&&commands[0].target==b&&commands[0].sidebarDoubleClickMasterRevision==15,"only the native Sidebar preview gesture carries the master revision");
    frame.touchbackMasterEnabled=false;host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(surface,WM_LBUTTONDOWN,0,preview);SendMessageW(surface,WM_LBUTTONDBLCLK,0,preview);commands=host.TakeCommands();
    check(commands.size()==1&&commands[0].target==b&&!commands[0].sidebarDoubleClickMasterRevision,"master Off preserves manual selection without granting control");
    frame.touchbackMasterEnabled=true;host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    const auto boundary=MAKELPARAM(static_cast<int>(client.right*.84),client.bottom/2);
    SendMessageW(surface,WM_LBUTTONDOWN,MK_LBUTTON,boundary);
    SendMessageW(surface,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(client.right-2,client.bottom/2));
    SendMessageW(surface,WM_LBUTTONUP,0,MAKELPARAM(client.right-2,client.bottom/2));
    check(host.TakeCommands().empty(),"dragging former divider cannot change view");
    frame.meeting.focusOnDoubleClick=false;frame.meeting.gridOnDoubleClick=true;frame.settingsRevision="9007199254740995";
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(surface,WM_LBUTTONDOWN,0,point);SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);commands=host.TakeCommands();
    check(commands.size()==1&&commands[0].action==nearcast::presentation::PresentationControlAction::EndPrimary,"off: native primary double-click requests Split");
    SendMessageW(surface,WM_LBUTTONDOWN,0,point);
    frame.meeting.focusOnDoubleClick=true;frame.meeting.gridOnDoubleClick=false;frame.settingsRevision="9007199254740996";host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);check(host.TakeCommands().empty(),"settings update between taps cancels stale gesture");
    SendMessageW(surface,WM_LBUTTONDOWN,0,point);SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);commands=host.TakeCommands();
    check(commands.size()==1&&commands[0].action==nearcast::presentation::PresentationControlAction::SetFocusView,"on: native primary double-click requests Focus");
    frame.meetingView=nearcast::presentation::MeetingView::Focus;frame.meetingRevision=11;
    frame.regions[0].geometry={0,0,0,1280,720};frame.regions[1].geometry.visible=false;
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(surface,WM_LBUTTONDOWN,0,point);SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);commands=host.TakeCommands();
    check(commands.size()==1&&commands[0].action==nearcast::presentation::PresentationControlAction::SetPrimary,"double primary in Focus restores sidebar before split");
    frame.meeting.gridOnDoubleClick=true;frame.settingsRevision="9007199254740997";host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(surface,WM_LBUTTONDOWN,0,point);SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);commands=host.TakeCommands();
    check(commands.size()==1&&commands[0].action==nearcast::presentation::PresentationControlAction::EndPrimary,"both enabled: Focus primary requests Split");
    frame.meetingView=nearcast::presentation::MeetingView::Sidebar;frame.meeting.focusOnDoubleClick=false;frame.meeting.gridOnDoubleClick=false;frame.settingsRevision="9007199254740998";
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    SendMessageW(surface,WM_LBUTTONDOWN,0,point);SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);
    check(host.TakeCommands().empty(),"both disabled: native double-click reveals controls without a view mutation");
    frame.meetingView=nearcast::presentation::MeetingView::Focus;frame.regions[0].geometry={0,0,0,1280,720};frame.regions[1].geometry.visible=false;
    frame.regions[0].admissionSequence=1;frame.regions[1].admissionSequence=2;
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    frame.regions.push_back({{{"notice-hid",1},2,10,3},{2,0,0,1280,720,false},false,false,false,"hid",3});
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    const HWND overlay=controlsWindow(parent);
    const auto noticeBounds=PresentationViewToastRect(client.right,client.bottom,GetDpiForWindow(parent),true);
    wait([&]{HRGN region=CreateRectRgn(0,0,0,0);GetWindowRgn(overlay,region);const bool hit=PtInRegion(region,static_cast<int>(noticeBounds.x+4),static_cast<int>(noticeBounds.y+4));DeleteObject(region);return hit;},"hidden native admission expands the real WebView clip to the notice bounds");
    check(host.TakeCommands().empty(),"admission notification never changes primary, audio, admission or settings");
    host.BeginShutdown();SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);check(host.TakeCommands().empty()&&!IsWindowVisible(surface),"late native gesture cannot resurrect sealed UI");host.Stop();
}
}
static void webcastCodeDisplayHost(){
    PresentationControlsHost host;check(host.Start(),"code-display UI starts");
    check(!host.ShowWebCastCode(),"display unavailable before current WebCast code exists");
    ControlsFrame frame;frame.pairing.push_back({"WebCast","1234",""});host.Update(frame);
    check(host.ShowWebCastCode(),"explicit discovery request shows current WebCast code");
    const HWND parent=GetParent(reinterpret_cast<HWND>(host.VideoWindowHandle()));
    check(!host.WindowState().visible,"discovery display leaves media window hidden");
    HWND popup=nullptr;
    wait([&]{HWND candidate=nullptr;while((candidate=FindWindowExW(nullptr,candidate,L"NearCastWebCastCodeToast",nullptr))){DWORD pid=0;GetWindowThreadProcessId(candidate,&pid);if(pid==GetCurrentProcessId()&&IsWindowVisible(candidate)){popup=candidate;return true;}}return false;},"independent WebCast screen-top prompt is visible");
    wchar_t title[128]{};GetWindowTextW(popup,title,128);check(std::wstring(title)==L"NearHub Cast WebCast code","popup title has no code");
    check(!host.ShowWebCastTrustFingerprint("bad")&&host.ShowWebCastTrustFingerprint(std::string(64,'A')),"trust display accepts a full SHA256 fingerprint only");
    const auto trustPopup=FindWindowW(L"NearCastTrustFingerprintToast",nullptr);RECT trustBounds{};
    check(trustPopup&&IsWindowVisible(trustPopup)&&GetWindowRect(trustPopup,&trustBounds)&&trustBounds.bottom-trustBounds.top>100&&!IsWindowVisible(popup)&&!host.WindowState().visible,"full fingerprint has a separate four-line prompt and replaces the code without opening media");
    check(host.ShowWebCastCode()&&!IsWindowVisible(trustPopup),"code request replaces fingerprint after confirmation");
    check(!host.ShowWebCastCode("local"),"local request never falls back to the available cloud code");
    frame.localWebCastCode="LAN1";frame.cloudWebCastCode="1234";host.Update(frame);
    check(host.ShowWebCastCode("local")&&!host.WindowState().visible,"explicit local room code is displayed without restoring media window");
    frame.localWebCastCode="LAN2";host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    wait([&]{return !IsWindowVisible(popup);},"local code rotation withdraws its old private prompt");
    check(host.ShowWebCastCode("cloud"),"cloud can be explicitly selected after a local request");
    frame.cloudWebCastCode.clear();host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    wait([&]{return !IsWindowVisible(popup);},"retired cloud code cannot leave the old prompt visible");
    check(!host.ShowWebCastCode("automatic"),"display rejects implicit backend selection");
    check(host.ShowWebCastCode(),"legacy display still uses its current default code");
    frame.pairing={{"WebCast (Local)","1234",""}};host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    wait([&]{return !IsWindowVisible(popup);},"legacy prompt cannot change backends even when the code text matches");
    check(host.ShowWebCastCode(),"fresh legacy request can display the current local code");
    frame.pairing.front().code="LAN3";host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    wait([&]{return !IsWindowVisible(popup);},"legacy code rotation withdraws the old prompt");
    check(host.ShowWebCastCode(),"fresh request displays the rotated code");
    frame.pairing.clear();host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    wait([&]{return !IsWindowVisible(popup);},"retiring code immediately clears the prompt");
    host.BeginShutdown();check(!host.ShowWebCastCode(),"shutdown prevents a late display request");host.Stop();
}
struct MultiTouchDevice {
    HSYNTHETICPOINTERDEVICE handle=nullptr;
    decltype(&InjectSyntheticPointerInput) inject=nullptr;
    decltype(&DestroySyntheticPointerDevice) destroy=nullptr;
    const LONG screenX=GetSystemMetrics(SM_XVIRTUALSCREEN),screenY=GetSystemMetrics(SM_YVIRTUALSCREEN);
    MultiTouchDevice(){
        const auto library=GetModuleHandleW(L"user32.dll");
        const auto create=reinterpret_cast<decltype(&CreateSyntheticPointerDevice)>(GetProcAddress(library,"CreateSyntheticPointerDevice"));
        inject=reinterpret_cast<decltype(inject)>(GetProcAddress(library,"InjectSyntheticPointerInput"));
        destroy=reinterpret_cast<decltype(destroy)>(GetProcAddress(library,"DestroySyntheticPointerDevice"));
        if(create&&inject&&destroy){
            handle=create(PT_TOUCH,2,POINTER_FEEDBACK_NONE);
            check(handle!=nullptr,"create the dedicated Windows fixture touch device");
        }
    }
    ~MultiTouchDevice(){if(handle)destroy(handle);}
    BOOL Submit(UINT32 count, const POINTER_TOUCH_INFO* contacts, bool systemClock, bool markPrimary) const {
        std::array<POINTER_TOUCH_INFO, 2> adjusted{};
        check(count <= adjusted.size(), "two-contact device receives a bounded frame");
        std::copy_n(contacts, count, adjusted.begin());
        for (UINT32 i = 0; i < count; ++i) {
            auto& point = adjusted[i].pointerInfo;
            if (systemClock) point.PerformanceCount = 0;
            if (markPrimary && point.pointerId == 1) point.pointerFlags |= POINTER_FLAG_PRIMARY;
        }
        if (!handle) return InjectTouchInput(count, adjusted.data());
        std::array<POINTER_TYPE_INFO, 2> frame{};
        for (UINT32 i = 0; i < count; ++i) {
            frame[i].type = PT_TOUCH;
            auto& point = frame[i].touchInfo;
            point = adjusted[i];
            --point.pointerInfo.pointerId;
            point.pointerInfo.ptPixelLocation.x-=screenX;point.pointerInfo.ptPixelLocation.y-=screenY;
            OffsetRect(&point.rcContact,-screenX,-screenY);
        }
        return inject(handle,frame.data(),count);
    }
};

struct NativeTouchProbeState {
    unsigned messages = 0;
    bool sawDown = false;
    bool twoDown = false;
    bool joinedContact = false;
    std::set<UINT32> upPointers;

    static LRESULT CALLBACK Process(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* state = reinterpret_cast<NativeTouchProbeState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (state && (message == WM_POINTERDOWN || message == WM_POINTERUPDATE || message == WM_POINTERUP)) {
            const auto pointer = GET_POINTERID_WPARAM(wParam);
            std::array<POINTER_TOUCH_INFO, 2> contacts{};
            UINT32 count = static_cast<UINT32>(contacts.size());
            const bool captured = GetPointerFrameTouchInfo(pointer, &count, contacts.data()) != FALSE;
            const auto error = captured ? ERROR_SUCCESS : GetLastError();
            if (++state->messages <= 16 || message == WM_POINTERUP) {
                std::cout << "native probe message=" << message << " pointer=" << pointer
                          << " contacts=" << count << " frame=" << contacts[0].pointerInfo.frameId
                          << " flags=" << contacts[0].pointerInfo.pointerFlags << ',' << contacts[1].pointerInfo.pointerFlags
                          << " error=" << error << '\n';
            }
            if (captured && message == WM_POINTERDOWN) state->sawDown = true;
            if (captured && count == contacts.size()) {
                const auto allHave = [&](POINTER_FLAGS flag) {
                    return contacts[0].pointerInfo.pointerId != contacts[1].pointerInfo.pointerId
                        && (contacts[0].pointerInfo.pointerFlags & flag) && (contacts[1].pointerInfo.pointerFlags & flag);
                };
                state->twoDown |= allHave(POINTER_FLAG_DOWN);
                state->joinedContact |= allHave(POINTER_FLAG_INCONTACT) &&
                    ((contacts[0].pointerInfo.pointerFlags | contacts[1].pointerInfo.pointerFlags) & POINTER_FLAG_DOWN);
            }
            if (captured && message == WM_POINTERUP) {
                state->upPointers.insert(pointer);
            }
            return 0;
        }
        return DefWindowProcW(window, message, wParam, lParam);
    }
};

void nativeTouchProbe(std::string_view variant) {
    const bool staggered = variant == "staggered";
    const bool systemClock = variant == "system-clock" || variant == "system-primary" || staggered;
    const bool explicitPrimary = variant == "primary" || variant == "system-primary" || staggered;
    check(variant == "baseline" || systemClock || explicitPrimary, "unknown native touch probe mode");
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    NativeTouchProbeState state;
    WNDCLASSW fixture{};
    fixture.lpfnWndProc = NativeTouchProbeState::Process;
    fixture.hInstance = GetModuleHandleW(nullptr);
    fixture.hCursor = LoadCursor(nullptr, IDC_ARROW);
    fixture.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    fixture.lpszClassName = L"NearCastNativeTouchProbe";
    check(RegisterClassW(&fixture) != 0, "register standalone native touch fixture");
    struct ProbeWindow {
        HWND handle;
        ~ProbeWindow() { if (handle) DestroyWindow(handle); }
    } window{CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, fixture.lpszClassName, L"NearCast native touch test",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 480, 320, nullptr, nullptr, fixture.hInstance, &state)};
    check(window.handle != nullptr, "create standalone native touch fixture");
    ShowWindow(window.handle, SW_SHOWNORMAL);
    activateOwnedFixture(window.handle, true);

    RECT bounds{};
    check(GetClientRect(window.handle, &bounds) != FALSE, "read standalone fixture bounds");
    std::vector<POINTER_TOUCH_INFO> contacts(2);
    for (UINT32 i = 0; i < contacts.size(); ++i) {
        POINT position{bounds.right / 3 * static_cast<LONG>(i + 1), bounds.bottom / 2};
        check(ClientToScreen(window.handle, &position) && WindowFromPoint(position) == window.handle,
            "both standalone probe contacts hit the same owned window");
        auto& contact = contacts[i];
        contact.pointerInfo.pointerType = PT_TOUCH;
        contact.pointerInfo.pointerId = i + 1;
        contact.pointerInfo.pointerFlags = POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
        contact.pointerInfo.ptPixelLocation = position;
        contact.touchMask = TOUCH_MASK_CONTACTAREA;
        contact.rcContact = {position.x - 2, position.y - 2, position.x + 2, position.y + 2};
        std::cout << "native probe point " << i << " screen=" << position.x << ',' << position.y << '\n';
    }

    check(InitializeTouchInjection(2, TOUCH_FEEDBACK_NONE) != FALSE, "initialize standalone probe touch injection");
    MultiTouchDevice device;
    std::cout << "native probe variant=" << variant << " dedicatedDevice=" << (device.handle != nullptr)
              << " remoteSession=" << GetSystemMetrics(SM_REMOTESESSION)
              << " virtualOrigin=" << device.screenX << ',' << device.screenY << std::endl;
    NativeTouchInjector injector([&](UINT32 count, const POINTER_TOUCH_INFO* frame) {
        return device.Submit(count, frame, systemClock, explicitPrimary);
    });
    try {
        if (staggered) {
            injector.Send({contacts.front()});
            wait([&] { return state.sawDown; }, "standalone Win32 window receives the first contact", 1500);
            contacts.front().pointerInfo.pointerFlags = POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
        }
        injector.Send(contacts);
        wait([&] { return staggered ? state.joinedContact : state.twoDown; },
            "standalone Win32 window receives the expected two-contact frame", 3000);
        for (auto& contact : contacts) contact.pointerInfo.pointerFlags = POINTER_FLAG_UP;
        injector.Send(contacts);
        wait([&] { return state.upPointers.size() == contacts.size(); }, "standalone Win32 window receives both Up contacts", 3000);
    } catch (...) {
        std::cerr << "standalone Win32 probe received " << state.messages << " pointer messages\n";
        throw;
    }
    std::cout << "Standalone Win32 multi-touch frame delivered\n";
}

void touchbackWindowOrderHost(){
    PresentationControlsHost host;
    check(host.Start(false), "touchback window-order fixture starts");
    const auto video = reinterpret_cast<HWND>(host.VideoWindowHandle());
    const auto parent = GetParent(video);
    const auto source = FindWindowExW(parent, nullptr, L"NearCastPresentationGestureSurface", nullptr);
    const auto caption = FindWindowExW(parent, nullptr, L"NearCastPresentationDragSurface", nullptr);
    check(video && parent && source && caption, "fixture has native video, gesture and caption windows");

    const nearcast::presentation::PresentationControlTarget target{{"touchback-order", 1}, 0, 1, 1};
    ControlsFrame frame;
    auto& row = frame.regions.emplace_back();
    row.target = target;
    row.geometry = {0, 0, 0, 1280, 720};
    row.protocol = "webcast";
    row.desktopSource = row.touchbackSupported = true;
    host.Update(frame);
    check(host.RaiseWindow(), "touchback window-order fixture becomes visible");
    SendMessageW(parent, WM_KEYDOWN, VK_F11, 0);
    check(host.WindowState().fullscreen, "fixture enters fullscreen");
    activateOwnedFixture(parent, false, FixtureActivation::VideoBody);
    check(host.SetTouchbackEnabled(target, true), "fullscreen fixture arms input");
    row.touchbackState = "active";
    row.touchbackOptIn = row.touchbackRequested = row.touchbackEffective = true;
    host.Update(frame);
    SendMessageW(parent, WM_TIMER, 1, 0);
    check(host.TouchbackEnabled(target) && !IsWindowVisible(caption), "fullscreen touchback is active with caption input hidden");

    struct PositionTrace {
        HWND parent, source, caption;
        HHOOK hook = nullptr;
        std::atomic<unsigned> changes{0};
        static LRESULT CALLBACK Observe(int code, WPARAM w, LPARAM l){
            if(code == HC_ACTION){
                const auto& message = *reinterpret_cast<const CWPSTRUCT*>(l);
                if(message.message == WM_WINDOWPOSCHANGING){
                    const auto& position = *reinterpret_cast<const WINDOWPOS*>(message.lParam);
                    auto* trace = static_cast<PositionTrace*>(GetPropW(GetParent(message.hwnd), L"NearCastTestTouchbackWindowOrder"));
                    if(trace && (message.hwnd == trace->source || message.hwnd == trace->caption) && !(position.flags & SWP_NOZORDER))
                        ++trace->changes;
                }
            }
            return CallNextHookEx(nullptr, code, w, l);
        }
        ~PositionTrace(){
            if(hook) UnhookWindowsHookEx(hook);
            RemovePropW(parent, L"NearCastTestTouchbackWindowOrder");
            SendMessageW(parent, WM_NULL, 0, 0);
        }
    } trace{parent, source, caption};
    check(SetPropW(parent, L"NearCastTestTouchbackWindowOrder", &trace), "attach fixture window-order observer");
    trace.hook = SetWindowsHookExW(WH_CALLWNDPROC, PositionTrace::Observe, nullptr, GetWindowThreadProcessId(parent, nullptr));
    check(trace.hook != nullptr, "observe native z-order updates on the fixture UI thread");

    const auto verifySteadyOrder = [&]{
        const auto before = trace.changes.load();
        for(int refresh = 0; refresh < 8; ++refresh) SendMessageW(parent, WM_TIMER, 1, 0);
        const auto changes = trace.changes.load() - before;
        std::cout << "Fullscreen touchback z-order updates during steady refreshes: " << changes << '\n';
        check(changes == 0, "steady fullscreen touchback refreshes keep native input windows in place");
    };
    verifySteadyOrder();
    check(SetWindowPos(video, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE),
        "simulate a sink changing the video window order");
    SendMessageW(parent, WM_TIMER, 1, 0);
    RECT client{};
    GetClientRect(parent, &client);
    POINT body{client.right / 2, client.bottom / 2};
    ClientToScreen(parent, &body);
    check(WindowFromPoint(body) == source, "after a video reorder the gesture window still receives picture input");
    verifySteadyOrder();

    // A floating desktop toolbar can cover only the bottom of the fixture.
    // Exercise the actual toast hit-test above it without moving that toolbar.
    check(SetWindowPos(parent,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE),
        "raise the owned toast fixture for its input check");
    row.protocol = "hid";
    row.touchbackSourcePlatform = "macos";
    row.touchbackActivation = 1;
    host.Update(frame);
    SendMessageW(parent, WM_TIMER, 1, 0);
    const auto dpi = GetDpiForWindow(parent);
    const auto toast = PresentationViewToastRect(client.right, client.bottom, dpi, true, true);
    const auto overlay = controlsWindow(parent);
    const auto toastInput = FindWindowExW(overlay, nullptr, L"NearCastPresentationToastInput", nullptr);
    POINT toastBody{client.right / 2, static_cast<LONG>(toast.y + MulDiv(20, dpi, 96))};
    POINT helpAction{client.right / 2, static_cast<LONG>(toast.y + toast.height - MulDiv(20, dpi, 96))};
    ClientToScreen(parent, &toastBody);
    ClientToScreen(parent, &helpAction);
    wait([&] { return WindowFromPoint(toastBody) == toastInput; }, "Mac advice body keeps existing pass-through input");
    const auto hit = WindowFromPoint(helpAction);
    check(hit != toastInput && (hit == overlay || IsChild(overlay, hit)), "the Help action reaches the WebView above active input");
    struct RestoreCursor {
        POINT point{};
        RestoreCursor() { GetCursorPos(&point); }
        ~RestoreCursor() { SetCursorPos(point.x, point.y); }
    } restore;
    check(SetCursorPos(helpAction.x, helpAction.y), "place the cursor over the owned Help button");
    INPUT click[2]{};
    click[0].type = click[1].type = INPUT_MOUSE;
    click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    POINT cursor{};
    check(GetCursorPos(&cursor)&&cursor.x==helpAction.x&&cursor.y==helpAction.y&&
        WindowFromPoint(cursor)==hit&&SendInput(2, click, sizeof(INPUT)) == 2, "click the actual Help button");
    wait([&] { const auto window = WindowFromPoint(body); return window == overlay || IsChild(overlay, window); },
        "the help page receives input in its area");
    SendMessageW(parent, WM_KEYDOWN, VK_ESCAPE, 0);
    check(WindowFromPoint(body) == source && host.TouchbackEnabled(target), "Escape closes help and returns picture input to the still-active session");
}

void touchbackModeHost(){
    const auto previousDpi=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    PresentationControlsHost host;check(host.Start(false),"touchback native fixture starts");
    const auto parent=GetParent(reinterpret_cast<HWND>(host.VideoWindowHandle()));
    const auto source=FindWindowExW(parent,nullptr,L"NearCastPresentationGestureSurface",nullptr);
    const auto overlay=controlsWindow(parent);
    // Production child class is shared with the caption; locate by position if needed.
    check(parent&&overlay&&source,"owned native fixture surfaces exist");
    SetWindowPos(parent,nullptr,100,100,1000,700,SWP_NOZORDER|SWP_NOACTIVATE);
    nearcast::presentation::PresentationControlTarget target{{"touch-fixture",1},0,1,1};
    ControlsFrame frame;frame.regions={{target,{0,0,0,1280,720},false,false}};frame.regions[0].protocol="webcast";
    // Meeting navigation owns picture touches even while remote input is Off.
    frame.supportsMeeting=true;
    frame.meeting.enabled=true;
    frame.regions[0].desktopSource=true;frame.regions[0].touchbackSupported=true;
    host.Update(frame);check(host.RaiseWindow(),"owned touchback fixture raised");
    struct RestoreInput {POINT cursor{};RestoreInput(){GetCursorPos(&cursor);}~RestoreInput(){INPUT up{};up.type=INPUT_MOUSE;up.mi.dwFlags=MOUSEEVENTF_LEFTUP;SendInput(1,&up,sizeof(up));SetCursorPos(cursor.x,cursor.y);}} restore;
    check(InitializeTouchInjection(10,TOUCH_FEEDBACK_NONE)!=FALSE,"native touch fixture available");
    NativeTouchInjector touchDevice;
    POINT picture{400,300};ClientToScreen(parent,&picture);
    const auto injectFrame=[&](NativeTouchInjector& injector,std::initializer_list<std::pair<UINT32,DWORD>> points){
        picture={400,300};ClientToScreen(parent,&picture);
        std::vector<POINTER_TOUCH_INFO> contacts;
        for(const auto& point:points){POINTER_TOUCH_INFO contact{};contact.pointerInfo.pointerType=PT_TOUCH;contact.pointerInfo.pointerId=point.first;
            contact.pointerInfo.ptPixelLocation={picture.x+LONG((point.first-1)*60),picture.y};contact.pointerInfo.pointerFlags=point.second;
            const auto position=contact.pointerInfo.ptPixelLocation;
            contact.touchMask=TOUCH_MASK_CONTACTAREA;contact.rcContact={position.x-2,position.y-2,position.x+2,position.y+2};
            LARGE_INTEGER injectedAt{};check(QueryPerformanceCounter(&injectedAt)!=FALSE,"fixture uses current performance-clock timestamp");contact.pointerInfo.PerformanceCount=injectedAt.QuadPart;
            check(GetAncestor(WindowFromPoint(contact.pointerInfo.ptPixelLocation),GA_ROOT)==parent,"every injection point belongs only to fixture");contacts.push_back(contact);}
        injector.Send(std::move(contacts));
    };
    const auto inject=[&](DWORD flags){injectFrame(touchDevice,{{1,flags}});};
    struct TouchReceipt {
        enum : UINT { checkOffClientScrollHalo=WM_APP+905 };
        HWND window;
        WNDPROC original;
        std::atomic<UINT32> down{0},up{0};
        std::atomic<unsigned> completedUps{0};
        std::atomic<HWND> feedbackWindow{nullptr};
        std::atomic<bool> feedbackVisibleOnUp{false};
        std::atomic<bool> deferUp{false},upDeferred{false};
        std::atomic<LPARAM> systemMove{0};
        static LRESULT CALLBACK Dispatch(HWND window,UINT message,WPARAM w,LPARAM l){
            auto& self=*static_cast<TouchReceipt*>(GetPropW(window,L"NearCastTouchReceipt"));
            if(message==checkOffClientScrollHalo){
                const auto owner=GetParent(window);
                RECT client{},popup{},clipped{};POINT origin{};
                if(!GetClientRect(owner,&client)||!ClientToScreen(owner,&origin))return FALSE;
                TouchMouseHalo scrollHalo;
                scrollHalo.Update(owner,TouchMouseFeedback{TouchMouseFeedbackStage::Scrolling,-1000.0,double(client.bottom)/2});
                OffsetRect(&client,origin.x,origin.y);
                return scrollHalo.Window()&&IsWindowVisible(scrollHalo.Window())&&GetWindowRect(scrollHalo.Window(),&popup)&&
                    popup.left==client.left&&IntersectRect(&clipped,&popup,&client)&&EqualRect(&clipped,&popup);
            }
            const auto id=GET_POINTERID_WPARAM(w);
            POINTER_INPUT_TYPE type{};
            const bool touchDown=message==WM_POINTERDOWN&&GetPointerType(id,&type)&&type==PT_TOUCH;
            const bool touchUp=message==WM_POINTERUP&&id==self.down;
            INPUT_MESSAGE_SOURCE input{};
            const bool systemMotion=message==WM_MOUSEMOVE&&GetCurrentInputMessageSource(&input)&&
                input.originId==IMO_SYSTEM&&input.deviceType==IMDT_UNAVAILABLE;
            if(touchUp&&self.deferUp){
                self.upDeferred=true;
                const auto deadline=GetTickCount64()+4000;
                while(self.deferUp&&GetTickCount64()<deadline)Sleep(2);
            }
            const auto result=CallWindowProcW(self.original,window,message,w,l);
            if(touchDown)self.down=id;
            if(touchUp){
                self.up=id;
                self.feedbackVisibleOnUp=IsWindowVisible(self.feedbackWindow.load())!=FALSE;
                ++self.completedUps;
            }
            if(systemMotion)self.systemMove=l;
            return result;
        }
        explicit TouchReceipt(HWND value):window(value),original(reinterpret_cast<WNDPROC>(GetWindowLongPtrW(value,GWLP_WNDPROC))){
            check(original&&SetPropW(window,L"NearCastTouchReceipt",this),"observe fixture gesture surface");
            if(!SetWindowLongPtrW(window,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(Dispatch))){
                RemovePropW(window,L"NearCastTouchReceipt");
                check(false,"install fixture touch observer");
            }
        }
        ~TouchReceipt(){
            deferUp=false;
            if(!IsWindow(window))return;
            SetWindowLongPtrW(window,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(original));
            SendMessageW(window,WM_NULL,0,0);
            RemovePropW(window,L"NearCastTouchReceipt");
        }
    } receipt(source);
    {
        // Observe both ends of a physical contact going through the same
        // receiver gesture surface that will handle the armed contact.
        check(SetWindowPos(parent,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE),
            "keep the touch fixture above other windows during native input");
        wait([&]{return WindowFromPoint(picture)==source;},"unarmed picture is owned by the receiver gesture surface");
        // Keep the physical cursor over the fixture after the activation
        // click. A transient programmatic foreground alone is insufficient.
        check(SetCursorPos(picture.x,picture.y),"park the cursor over the unarmed picture");
        activateOwnedFixture(parent,true);
        NativeDragTrace queueTrace;
        queueTrace.parent=parent;
        nativeDragTrace=&queueTrace;
        queueTrace.hook=SetWindowsHookExW(WH_GETMESSAGE,traceNativeDragQueue,nullptr,GetWindowThreadProcessId(parent,nullptr));
        check(queueTrace.hook!=nullptr,"observe pointer messages on the receiver fixture thread");
        try{
            check(GetAncestor(GetForegroundWindow(),GA_ROOTOWNER)==parent,
                "unarmed touch requires the owned fixture to stay foreground");
            inject(POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
            wait([&]{return receipt.down.load()!=0;},"warm-up Touch DOWN reaches the unarmed gesture surface");
            Sleep(20);
            inject(POINTER_FLAG_UP);
            wait([&]{return receipt.up.load()==receipt.down.load();},"warm-up Touch UP completes before arming input");
        }catch(...){
            std::lock_guard<std::mutex> lock(queueTrace.mutex);
            std::cerr<<"warm-up Touch queued="<<queueTrace.messages.size()
                <<" foreground="<<(GetAncestor(GetForegroundWindow(),GA_ROOTOWNER)==parent)
                <<" gestureHit="<<(WindowFromPoint(picture)==source)<<'\n';
            for(std::size_t i=0;i<std::min<std::size_t>(16,queueTrace.messages.size());++i)
                std::cerr<<queueTrace.messages[i]<<'\n';
            throw;
        }
        check(host.TakeTouchSamples().empty(),"native touch is not forwarded before opt-in");
    }
    axent::input::Limits touchOnly;touchOnly.allow_mouse=false;
    check(host.SetTouchbackEnabled(target,true,10,touchOnly),"control plane arms the exact target");
    ShowWindow(parent,SW_MINIMIZE);wait([&]{return host.WindowState().minimized;},"window pause fixture actually minimizes");
    check(host.RaiseWindow(),"window pause fixture restores");activateOwnedFixture(parent);
    wait([&]{return host.TouchbackEnabled(target);},"restoring a minimized input window resumes without another enable command");
    INPUT clicks[2]{};clicks[0].type=clicks[1].type=INPUT_MOUSE;clicks[0].mi.dwFlags=MOUSEEVENTF_LEFTDOWN;clicks[1].mi.dwFlags=MOUSEEVENTF_LEFTUP;
    POINT body{400,300};ClientToScreen(parent,&body);
    wait([&]{return WindowFromPoint(body)==source;},"enabled mode owns the native picture above video");
    const auto video=reinterpret_cast<HWND>(host.VideoWindowHandle());
    SetWindowPos(video,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    SendMessageW(parent,WM_TIMER,1,0);
    wait([&]{return WindowFromPoint(body)==source;},"video reset cannot steal touchback picture input");
    // Keep this owned desktop fixture above unrelated windows during native
    // injection; all injected coordinates are still checked before sending.
    SetWindowPos(parent,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    // A mouse click is local navigation, not synthetic remote touch.
    SetCursorPos(body.x,body.y);SendInput(2,clicks,sizeof(INPUT));Sleep(20);check(host.TakeTouchSamples().empty(),"mouse navigation never fabricates remote touch");
    activateOwnedFixture(parent);
    wait([&]{return host.TouchbackEnabled(target)&&GetAncestor(GetForegroundWindow(),GA_ROOT)==parent;},"Touch fixture remains foreground before injection");
    Sleep(100);SendMessageW(parent,WM_TIMER,1,0);
    inject(POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
    std::vector<PresentationTouchSample> samples;
    const auto collect=[&]{auto more=host.TakeTouchSamples();samples.insert(samples.end(),more.begin(),more.end());};
    wait([&]{collect();return !samples.empty();},"native touch reaches receiver output after explicit opt-in");
    check(samples[0].contacts[0].phase==PresentationTouchPhase::Down&&samples[0].target==target,"native Down has exact WebCast target");
    SendMessageW(parent,WM_ACTIVATE,WA_INACTIVE,0);
    SendMessageW(parent,WM_ACTIVATE,WA_ACTIVE,0);
    collect();
    check(host.TouchbackEnabled(target)&&std::none_of(samples.begin(),samples.end(),[](const auto& sample){return std::any_of(sample.contacts.begin(),sample.contacts.end(),[](const auto& contact){return contact.phase==PresentationTouchPhase::Cancel;});}),"stale activation pair while still foreground preserves held contact");
    check(host.SetTouchbackEnabled(target,false),"control plane disables the exact target");
    // Native UPDATE may already be queued after DOWN; only the terminal
    // Cancel proves disabling completed, regardless of intermediate samples.
    wait([&]{collect();return std::any_of(samples.begin(),samples.end(),[&](const auto& sample){return sample.target==target&&std::any_of(sample.contacts.begin(),sample.contacts.end(),[](const auto& contact){return contact.phase==PresentationTouchPhase::Cancel;});});},"control plane disable releases active contact");
    check(samples.back().contacts[0].phase==PresentationTouchPhase::Cancel&&samples.back().target==target,"native exit cancels old target");
    const auto releasedId=receipt.down.load();
    const auto completedUps=receipt.completedUps.load();
    check(releasedId!=0,"the canceled native contact has an observed Windows pointer ID");
    inject(POINTER_FLAG_UP);
    wait([&]{return receipt.completedUps.load()>completedUps&&receipt.up.load()==releasedId;},
        "late physical Up finishes dispatch before opening the next context");
    check(host.TakeTouchSamples().empty(),"late physical Up after exit is discarded");
    activateOwnedFixture(parent,true);
    check(host.SetTouchbackEnabled(target,true,10,touchOnly),"new native context arms after cleanup");
    wait([&]{return host.TouchbackEnabled(target)&&GetAncestor(GetForegroundWindow(),GA_ROOTOWNER)==parent;},
        "the new touch context is active in the foreground fixture");
    Sleep(20);samples.clear();
    {
        // Establish the primary contact before adding the second on the same
        // device. The standalone probe showed that the signer drops a first
        // frame containing two new contacts. PresentationTouchSamplingTest
        // covers two Down transitions in one frame independently.
        MultiTouchDevice multiDevice;
        constexpr bool systemClock = true;
        constexpr bool markPrimary = true;
        NativeTouchInjector multiContact([&](UINT32 count, const POINTER_TOUCH_INFO* contacts) {
            return multiDevice.Submit(count, contacts, systemClock, markPrimary);
        });
        NativeDragTrace multiTrace;
        multiTrace.parent=parent;
        nativeDragTrace=&multiTrace;
        multiTrace.hook=SetWindowsHookExW(WH_GETMESSAGE,traceNativeDragQueue,nullptr,GetWindowThreadProcessId(parent,nullptr));
        check(multiTrace.hook!=nullptr,"observe where Windows routes the multi-contact test frame");
        const auto down=POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT;
        const auto move=POINTER_FLAG_UPDATE|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT;
        if(GetEnvironmentVariableW(L"NEARCAST_TRACE_NATIVE_INPUT",nullptr,0)>0){
            for(LONG offset:{0L,60L}){
                POINT point{400+offset,300};ClientToScreen(parent,&point);
                const auto hit=WindowFromPoint(point);
                wchar_t name[96]{};GetClassNameW(hit,name,96);
                std::cout<<"RX native contact screen="<<point.x<<','<<point.y<<" ownedGesture="<<(hit==source)
                         <<" sameThread="<<(GetWindowThreadProcessId(hit,nullptr)==GetWindowThreadProcessId(parent,nullptr))
                         <<" class="<<(GetAncestor(hit,GA_ROOTOWNER)==parent?utf8(name):"foreign")<<'\n';
            }
        }
        const auto firstDown = [&](const auto& sample) {
            return sample.target == target && sample.contacts.size() == 1
                && sample.contacts.front().phase == PresentationTouchPhase::Down;
        };
        const auto hasUp = [](const auto& sample) {
            return std::any_of(sample.contacts.begin(), sample.contacts.end(),
                [](const auto& contact) { return contact.phase == PresentationTouchPhase::Up; });
        };
        try {
            injectFrame(multiContact, {{1, down}});
            wait([&] { collect(); return std::any_of(samples.begin(), samples.end(), firstDown); },
                "the dedicated Windows device begins with one captured contact");
            const auto firstId = std::find_if(samples.begin(), samples.end(), firstDown)->contacts.front().contactId;
            samples.clear();
            injectFrame(multiContact, {{1, move}, {2, down}});
            const auto joined = [&](const auto& sample) {
                if (!(sample.target == target) || sample.contacts.size() != 2) return false;
                const auto& first = sample.contacts[0];
                const auto& second = sample.contacts[1];
                const auto match = [&](const auto& held, const auto& added) {
                    return held.contactId == firstId && held.phase == PresentationTouchPhase::Move
                        && added.contactId != firstId && added.phase == PresentationTouchPhase::Down;
                };
                return match(first, second) || match(second, first);
            };
            wait([&] { collect(); return std::any_of(samples.begin(), samples.end(), joined); },
                "one Windows frame produces a complete sample with the held and arriving fingers");
        }catch(...){
            std::cerr<<"two-finger Touch foreground="<<(GetAncestor(GetForegroundWindow(),GA_ROOTOWNER)==parent)
                <<" enabled="<<host.TouchbackEnabled(target)<<" samples="<<samples.size()
                <<" lastNativeDown="<<receipt.down.load()<<" lastNativeUp="<<receipt.up.load()
                <<" dedicatedDevice="<<(multiDevice.handle!=nullptr)
                <<" remoteSession="<<GetSystemMetrics(SM_REMOTESESSION)<<'\n';
            {
                std::lock_guard<std::mutex> lock(multiTrace.mutex);
                std::cerr<<"two-finger Touch queued="<<multiTrace.messages.size()<<'\n';
                for(std::size_t i=0;i<std::min<std::size_t>(16,multiTrace.messages.size());++i)
                    std::cerr<<multiTrace.messages[i]<<'\n';
            }
            for(std::size_t i=0;i<std::min<std::size_t>(8,samples.size());++i){
                std::cerr<<"touch sample "<<i;
                for(const auto& c:samples[i].contacts)
                    std::cerr<<" id="<<c.contactId<<" phase="<<static_cast<int>(c.phase);
                std::cerr<<'\n';
            }
            throw;
        }
        samples.clear();Sleep(20);injectFrame(multiContact,{{1,POINTER_FLAG_UP},{2,move}});
        wait([&]{collect();return std::any_of(samples.begin(),samples.end(),hasUp);},"mixed terminal native sample is collected");
        const auto mixed=std::find_if(samples.begin(),samples.end(),hasUp);
        check(mixed->contacts.size()==2&&std::count_if(mixed->contacts.begin(),mixed->contacts.end(),[](const auto& c){return c.phase==PresentationTouchPhase::Up;})==1,"Up and stationary finger remain in one native sample");
        samples.clear();Sleep(20);injectFrame(multiContact,{{2,POINTER_FLAG_UP}});
        wait([&]{collect();return std::any_of(samples.begin(),samples.end(),hasUp);},"last native finger releases");
        const auto final=std::find_if(samples.begin(),samples.end(),hasUp);
        check(final->contacts.size()==1,"terminal finger disappears from following Windows sample");
    }
    check(host.TakeCommands().empty(),"touchback picture gestures never issue layout/audio/stop commands");
    check(host.SetTouchbackEnabled(target,false),"retire Touch-only capture");host.TakeTouchSamples();
    axent::input::Limits mouseOnly;mouseOnly.allow_touch=false;mouseOnly.modifier_mask=0;mouseOnly.allow_continuous_wheel=false;
    check(host.SetTouchbackEnabled(target,true,0,mouseOnly),"native Mouse-only target arms");Sleep(20);
    SendMessageW(source,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(400,300));
    SendMessageW(source,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(500,320));
    SendMessageW(source,WM_LBUTTONUP,0,MAKELPARAM(500,320));
    samples=host.TakeTouchSamples();
    const auto firstButton=std::find_if(samples.begin(),samples.end(),[](const auto& s){return s.inputType==axent::input::Type::Mouse&&s.mouse.kind==axent::input::MouseKind::Buttons;});
    check(firstButton!=samples.end()&&std::distance(firstButton,samples.end())==3&&firstButton[0].mouse.buttons==1&&firstButton[1].mouse.kind==axent::input::MouseKind::Move&&firstButton[2].mouse.buttons==0,"native message path preserves Mouse down/move/up without fabricating Touch");
    POINT wheel{500,320};ClientToScreen(source,&wheel);
    SendMessageW(source,WM_MOUSEWHEEL,MAKEWPARAM(0,WHEEL_DELTA),MAKELPARAM(wheel.x,wheel.y));
    samples=host.TakeTouchSamples();
    const auto wheelSample=std::find_if(samples.begin(),samples.end(),[](const auto& sample){return sample.inputType==axent::input::Type::Mouse&&sample.mouse.kind==axent::input::MouseKind::Wheel;});
    check(wheelSample!=samples.end()&&wheelSample->mouse.wheel_y==-WHEEL_DELTA&&std::count_if(samples.begin(),samples.end(),[](const auto& sample){return sample.inputType==axent::input::Type::Mouse&&sample.mouse.kind==axent::input::MouseKind::Wheel;})==1,"Windows upward wheel maps to exactly one negative protocol Y wheel event");
    SendMessageW(source,WM_RBUTTONDOWN,MK_RBUTTON,MAKELPARAM(500,320));host.TakeTouchSamples();
    ShowWindow(parent,SW_MINIMIZE);samples=host.TakeTouchSamples();
    check(std::any_of(samples.begin(),samples.end(),[](const auto& s){return s.inputType==axent::input::Type::Mouse&&s.mouse.kind==axent::input::MouseKind::Cancel;}),"minimizing releases held Mouse without closing intent");
    check(host.RaiseWindow(),"restore Mouse target");activateOwnedFixture(parent);
    wait([&]{return host.TouchbackEnabled(target);},"Mouse resumes without Enable");
    host.TakeTouchSamples();

    body={400,300};ClientToScreen(parent,&body);
    SetCursorPos(body.x,body.y);Sleep(30);host.TakeTouchSamples();
    clicks[0].mi.dwExtraInfo=clicks[1].mi.dwExtraInfo=0xFF515780;
    check(SendInput(2,clicks,sizeof(INPUT))==2,"fixture injects promoted-copy mouse messages");Sleep(30);
    samples=host.TakeTouchSamples();
    check(std::none_of(samples.begin(),samples.end(),[](const auto& s){return s.inputType==axent::input::Type::Mouse&&s.mouse.kind==axent::input::MouseKind::Buttons;}),"promoted touch mouse copies are excluded");
    clicks[0].mi.dwExtraInfo=clicks[1].mi.dwExtraInfo=0;
    check(SendInput(2,clicks,sizeof(INPUT))==2,"fixture injects real mouse path");
    samples.clear();wait([&]{const auto next=host.TakeTouchSamples();samples.insert(samples.end(),next.begin(),next.end());return std::count_if(samples.begin(),samples.end(),[](const auto& s){return s.inputType==axent::input::Type::Mouse&&s.mouse.kind==axent::input::MouseKind::Buttons;})>=2;},"real mouse messages reach the fixture input queue");
    check(std::count_if(samples.begin(),samples.end(),[](const auto& s){return s.inputType==axent::input::Type::Mouse&&s.mouse.kind==axent::input::MouseKind::Buttons;})==2,"actual mouse path captures click exactly once");

    check(host.SetTouchbackEnabled(target,false),"retire real Mouse before conversion halo fixture");host.TakeTouchSamples();
    check(host.SetTouchbackEnabled(target,true,0,mouseOnly,TouchbackInputMode::TouchToMouse),"arm conversion for native halo check");Sleep(20);
    inject(POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
    HWND halo=nullptr;wait([&]{halo=FindWindowW(L"NearCastTouchMouseHalo",nullptr);return halo&&IsWindowVisible(halo);},"holding touch shows actual layered halo");
    const auto haloStyle=GetWindowLongPtrW(halo,GWL_EXSTYLE);
    check((haloStyle&(WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_LAYERED))==(WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_LAYERED),"halo is transparent and cannot activate");
    check(GetWindow(halo,GW_OWNER)==parent&&GetForegroundWindow()==parent,"halo follows receiver owner without stealing focus");
    check(WindowFromPoint(picture)==source,"halo never steals the underlying touch target");
    RECT haloRect{};GetWindowRect(halo,&haloRect);
    check(std::abs((haloRect.left+haloRect.right)/2-picture.x)<=1&&std::abs((haloRect.top+haloRect.bottom)/2-picture.y)<=1,"halo is centered on physical touch coordinates");
    if(SelfCaptureGuardEnabled()){DWORD affinity=0;check(GetWindowDisplayAffinity(halo,&affinity)&&affinity==0x11,"same-machine guard also excludes the independent input feedback halo");}
    const auto leftEdge=[&](std::uint32_t buttons){return std::any_of(samples.begin(),samples.end(),[&](const auto& sample){
        return sample.target==target&&sample.inputType==axent::input::Type::Mouse&&sample.mouse.kind==axent::input::MouseKind::Buttons&&sample.mouse.buttons==buttons;
    });};
    samples.clear();
    wait([&]{collect();return leftEdge(1);},"stationary native hold presses left",4000);
    RECT pressed{};
    wait([&]{return GetWindowRect(halo,&pressed)&&pressed.top<haloRect.top&&pressed.bottom==haloRect.bottom&&
        pressed.right-pressed.left==haloRect.right-haloRect.left;},"holding shows a compact pressed-button icon above the touch",4000);
    if(!SelfCaptureGuardEnabled()){
        // Capture only this fixture's owned halo rectangle for visual QA.
        const int width=pressed.right-pressed.left,height=pressed.bottom-pressed.top;
        DwmFlush();
        HDC screen=GetDC(nullptr),dc=CreateCompatibleDC(screen);BITMAPINFO bitmap{};bitmap.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);bitmap.bmiHeader.biWidth=width;bitmap.bmiHeader.biHeight=-height;bitmap.bmiHeader.biPlanes=1;bitmap.bmiHeader.biBitCount=32;bitmap.bmiHeader.biCompression=BI_RGB;
        void* pixels=nullptr;HBITMAP image=CreateDIBSection(screen,&bitmap,DIB_RGB_COLORS,&pixels,nullptr,0);check(dc&&image&&pixels,"halo preview resources");const auto old=SelectObject(dc,image);
        check(BitBlt(dc,0,0,width,height,screen,pressed.left,pressed.top,SRCCOPY|CAPTUREBLT),"capture actual layered halo pixels");
        const auto px=[&](int dip){return MulDiv(dip,GetDpiForWindow(halo),96);};
        const auto left=GetPixel(dc,width/2-px(3),px(6)),right=GetPixel(dc,width/2+px(3),px(6)),body=GetPixel(dc,width/2,px(16));
        BITMAPFILEHEADER file{};file.bfType=0x4d42;file.bfOffBits=sizeof(file)+sizeof(BITMAPINFOHEADER);file.bfSize=file.bfOffBits+width*height*4;
        std::ofstream preview("touch-mouse-halo-preview.bmp",std::ios::binary);preview.write(reinterpret_cast<const char*>(&file),sizeof(file));preview.write(reinterpret_cast<const char*>(&bitmap.bmiHeader),sizeof(BITMAPINFOHEADER));preview.write(static_cast<const char*>(pixels),width*height*4);
        SelectObject(dc,old);DeleteObject(image);DeleteDC(dc);ReleaseDC(nullptr,screen);
        const auto isWhite=[](COLORREF color){return color!=CLR_INVALID&&GetRValue(color)>235&&GetGValue(color)>235&&GetBValue(color)>235;};
        check(left!=CLR_INVALID&&GetRValue(left)<60&&GetGValue(left)<60&&GetBValue(left)<60&&isWhite(right)&&isWhite(body),
            "the pressed left button is black and the inactive right button and mouse body are white");
    }
    const auto gestureUps=receipt.completedUps.load();
    samples.clear();
    inject(POINTER_FLAG_UP);
    wait([&]{collect();return receipt.completedUps.load()>gestureUps&&!IsWindowVisible(halo)&&leftEdge(0);},
        "lifting the stationary finger releases left and hides the halo");

    receipt.feedbackWindow=halo;
    const auto tapUps=receipt.completedUps.load();
    inject(POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
    wait([&]{return IsWindowVisible(halo);},"a new tap shows the touch point");
    inject(POINTER_FLAG_UP);
    wait([&]{return receipt.completedUps.load()>tapUps;},"tap release reaches the gesture surface");
    check(receipt.feedbackVisibleOnUp,"a recognized tap stays visible immediately after release");
    wait([&]{return !IsWindowVisible(halo);},"tap feedback fades away");
    host.TakeTouchSamples();

    // Hold the short tap's captured Up at the UI dispatch boundary while the
    // owner polls for samples after the long-press deadline.
    const auto delayedTapUps=receipt.completedUps.load();
    inject(POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
    wait([&]{return IsWindowVisible(halo);},"the delayed tap first reaches the gesture surface");
    receipt.deferUp=true;
    inject(POINTER_FLAG_UP);
    wait([&]{return receipt.upDeferred.load();},"tap release reaches the UI before waiting out the hold threshold",4000);
    std::this_thread::sleep_for(std::chrono::milliseconds(TouchMouseSelectionHoldMs+50));
    samples=host.TakeTouchSamples();
    receipt.deferUp=false;
    check(!leftEdge(1),"owner polling must not press left ahead of a captured tap release");
    samples.clear();
    wait([&]{collect();return receipt.completedUps.load()>delayedTapUps&&leftEdge(1)&&leftEdge(0);},"delayed dispatch still delivers the original tap");
    const auto mouseMove=[&](const auto& sample){
        return sample.target==target&&sample.inputType==axent::input::Type::Mouse&&
            sample.mouse.kind==axent::input::MouseKind::Move&&sample.mouse.buttons==0;
    };
    POINT parked{460,340};
    check(ClientToScreen(source,&parked)&&WindowFromPoint(parked)==source,"system mouse fixture point belongs to the input surface");
    // SetCursorPos generates a system notification without a mouse device.
    check(SetCursorPos(parked.x,parked.y),"generate a system mouse notification after lifting the finger");
    wait([&]{return receipt.systemMove.load()==MAKELPARAM(460,340);}, "the gesture surface dispatches the system mouse notification");
    samples=host.TakeTouchSamples();
    check(std::none_of(samples.begin(),samples.end(),mouseMove),"system mouse notifications cannot reposition the remote mouse after a gesture");

    POINT moved{parked.x+60,parked.y+40};
    check(WindowFromPoint(moved)==source,"mouse device motion stays on the input surface");
    INPUT movement{};
    movement.type=INPUT_MOUSE;
    movement.mi.dwFlags=MOUSEEVENTF_MOVE|MOUSEEVENTF_ABSOLUTE|MOUSEEVENTF_VIRTUALDESK;
    movement.mi.dx=MulDiv(moved.x-GetSystemMetrics(SM_XVIRTUALSCREEN),65535,GetSystemMetrics(SM_CXVIRTUALSCREEN)-1);
    movement.mi.dy=MulDiv(moved.y-GetSystemMetrics(SM_YVIRTUALSCREEN),65535,GetSystemMetrics(SM_CYVIRTUALSCREEN)-1);
    check(SendInput(1,&movement,sizeof(INPUT))==1,"fixture submits a mouse move with a device type");
    wait([&]{const auto batch=host.TakeTouchSamples();return std::any_of(batch.begin(),batch.end(),mouseMove);},
        "mouse device movement still reaches the remote target in gesture mode");
    TouchMouseSettings noHalo;noHalo.feedback=false;check(host.SetGestureSettings(target,noHalo),"native host applies halo setting");Sleep(20);
    inject(POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);Sleep(70);check(!IsWindowVisible(halo),"disabled feedback stays hidden during touch");inject(POINTER_FLAG_UP);host.TakeTouchSamples();
    noHalo.feedback=true;check(host.SetGestureSettings(target,noHalo),"restore halo setting");Sleep(20);inject(POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
    wait([&]{return IsWindowVisible(halo);},"new gesture restores halo");ShowWindow(parent,SW_MINIMIZE);
    wait([&]{return !IsWindowVisible(halo);},"minimizing hides active halo");
    check(host.RaiseWindow(),"restore halo fixture before releasing local injected contact");activateOwnedFixture(parent);inject(POINTER_FLAG_UP);
    wait([&]{return !IsWindowVisible(halo);},"restoring does not replay cancelled held finger");
    check(SendMessageW(source,TouchReceipt::checkOffClientScrollHalo,0,0),
        "scroll feedback stays visible inside the window edge when the captured finger moves outside");
    host.Stop();check(!IsWindow(halo),"receiver shutdown destroys halo on its UI thread");SetThreadDpiAwarenessContext(previousDpi);
    std::cout<<"Native receiver touchback opt-in and cancellation passed\n";
}
void nativeChromeMaterial(){
    const auto previousDpi=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    MONITORINFO monitor{sizeof(monitor)};check(GetMonitorInfoW(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY),&monitor),"material fixture monitor");
    WNDCLASSW wc{};wc.lpfnWndProc=DefWindowProcW;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"NearCastOwnedMaterialBackdrop";
    const auto brush=CreateSolidBrush(RGB(100,150,200));wc.hbrBackground=brush;RegisterClassW(&wc);
    const auto& area=monitor.rcWork;
    HWND backing=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST,wc.lpszClassName,L"Synthetic material fixture",WS_POPUP,
        area.left,area.top,area.right-area.left,220,nullptr,nullptr,wc.hInstance,nullptr);
    check(backing!=nullptr,"owned backdrop created");ShowWindow(backing,SW_SHOWNOACTIVATE);UpdateWindow(backing);
    AirPlayPasswordToast popup;popup.Update(backing,true,{{"Synthetic AirPlay","1234",""}});
    HWND toast=nullptr;EnumThreadWindows(GetCurrentThreadId(),+[](HWND window,LPARAM target)->BOOL{
        wchar_t name[96]{};GetClassNameW(window,name,96);if(std::wstring(name)==L"NearCastAirPlayPasswordToast"){*reinterpret_cast<HWND*>(target)=window;return FALSE;}return TRUE;
    },reinterpret_cast<LPARAM>(&toast));
    check(toast&&IsWindowVisible(toast),"native material popup rendered");
    RECT bounds{};GetWindowRect(toast,&bounds);const int width=bounds.right-bounds.left,height=bounds.bottom-bounds.top;
    POINT body{bounds.left+width*3/4,bounds.top+height*2/3};
    check(GetAncestor(WindowFromPoint(body),GA_ROOT)==toast,"capture body belongs to the owned popup");
    check(GetAncestor(WindowFromPoint({bounds.left+1,bounds.top+height/2}),GA_ROOT)==toast,"straight sides do not leave shoulder gaps");
    const auto screen=GetDC(nullptr);DwmFlush();
    HDC edgeCapture=CreateCompatibleDC(screen);HBITMAP edgeBitmap=CreateCompatibleBitmap(screen,width,height);
    const auto edgeSelected=SelectObject(edgeCapture,edgeBitmap);
    check(BitBlt(edgeCapture,0,0,width,height,screen,bounds.left,bounds.top,SRCCOPY|CAPTUREBLT),"capture owned popup edges once");
    std::set<COLORREF> edgeColors;
    for(int y=1;y<height;++y)for(int x=0;x<std::min(44,width/8);++x)
        edgeColors.insert(GetPixel(edgeCapture,x,y));
    SelectObject(edgeCapture,edgeSelected);DeleteObject(edgeBitmap);DeleteDC(edgeCapture);
    check(edgeColors.size()>=6,"curved popup edges have fractional coverage rather than binary GDI steps");
    check(GetAncestor(WindowFromPoint({bounds.left+MulDiv(8,GetDpiForWindow(toast),96),bounds.top+height/2}),GA_ROOT)==toast,
        "matte strip retains its existing outer width");
    auto bodyColor=GetPixel(screen,body.x,body.y);
    check(std::abs(int(GetRValue(bodyColor))-48)<=5&&std::abs(int(GetGValue(bodyColor))-56)<=5&&std::abs(int(GetBValue(bodyColor))-66)<=5,
        "screen-top strip composites the shared 86 percent slate matte with its subtle white gradient");
    check(bounds.top==area.top,"popup is anchored with no empty strip above its material");
    for(int x=2;x<width-2;++x)check(GetRValue(GetPixel(screen,bounds.left+x,bounds.top))<90,"every top-edge pixel is covered by matte, without a bright gap");
    const auto background=GetDC(backing);
    for(int x=0;x<area.right-area.left;x+=4){
        const auto stripe=CreateSolidBrush(x%8==0?RGB(240,240,240):RGB(20,80,200));
        RECT strip{x,0,x+4,220};FillRect(background,&strip,stripe);DeleteObject(stripe);
    }
    ReleaseDC(backing,background);DwmFlush();
    wait([&]{int low=255,high=0;for(int x=bounds.left+width*2/3;x<bounds.left+width*5/6;++x){const int red=GetRValue(GetPixel(screen,x,body.y));low=std::min(low,red);high=std::max(high,red);}return high-low>=20&&high-low<=40;},
        "matte retains bounded live translucency without native blur");
    const auto fringe=GetPixel(screen,bounds.left-1,body.y);
    check(GetRValue(fringe)==240||GetRValue(fringe)==20,"outside the popup there is no extra native shadow");
    HDC capture=CreateCompatibleDC(screen);HBITMAP bitmap=CreateCompatibleBitmap(screen,width,height);const auto selected=SelectObject(capture,bitmap);
    check(BitBlt(capture,0,0,width,height,screen,bounds.left,bounds.top,SRCCOPY|CAPTUREBLT),"capture only the owned material fixture");
    bool opaqueText=false;
    for(int y=height/3;y<height-4&&!opaqueText;++y)for(int x=width/3;x<width*2/3;++x){const auto pixel=GetPixel(capture,x,y);if(GetRValue(pixel)>245&&GetGValue(pixel)>245&&GetBValue(pixel)>245){opaqueText=true;break;}}
    check(opaqueText,"native credential text remains opaque white over the translucent plate");
    ULONG_PTR token=0;Gdiplus::GdiplusStartupInput startup;check(Gdiplus::GdiplusStartup(&token,&startup,nullptr)==Gdiplus::Ok,"preview image encoder");
    {
        UINT count=0,bytes=0;Gdiplus::GetImageEncodersSize(&count,&bytes);std::vector<BYTE> storage(bytes);
        auto* encoders=reinterpret_cast<Gdiplus::ImageCodecInfo*>(storage.data());Gdiplus::GetImageEncoders(count,bytes,encoders);CLSID png{};bool found=false;
        for(UINT i=0;i<count;++i)if(std::wstring(encoders[i].MimeType)==L"image/png"){png=encoders[i].Clsid;found=true;break;}
        check(found,"PNG encoder available");Gdiplus::Bitmap image(bitmap,nullptr);
        check(image.Save(L"figma-native-material-preview.png",&png)==Gdiplus::Ok,"native material visual evidence saved");
    }
    Gdiplus::GdiplusShutdown(token);SelectObject(capture,selected);DeleteObject(bitmap);DeleteDC(capture);ReleaseDC(nullptr,screen);
    popup.Stop();DestroyWindow(backing);UnregisterClassW(wc.lpszClassName,wc.hInstance);DeleteObject(brush);SetThreadDpiAwarenessContext(previousDpi);
    std::cout<<"Native material: flush top, matte slate, opaque text and no external shadow passed\n";
}
void nativeSourceControlsMaterial(bool d3d=false,bool encoded=false,bool verifyContrast=false,bool verifyPattern=false){
    const auto previousDpi=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    struct RestoreCursor {
        POINT saved{};
        RestoreCursor(){check(GetCursorPos(&saved),"save the material fixture cursor");}
        ~RestoreCursor(){SetCursorPos(saved.x,saved.y);}
    } cursor;
    PresentationControlsHost host;check(host.Start(false),host.Error().c_str());
    using namespace nearcast::media::gstreamer;using namespace nearcast::media::gstreamer::presentation;
    PresentationClockDomainWinGst clock;VideoPresentationPipeline pipeline;std::optional<PresentationBranchHandle> branch;
    std::map<COLORREF,std::array<std::vector<std::uint8_t>,2>> encodedFrames;
    constexpr std::uint64_t frameDurationNs=33'333'333;
    std::uint64_t nextEncodedFrameNs=0;
    std::size_t nextAccessUnit=0;
    const auto video=reinterpret_cast<HWND>(host.VideoWindowHandle()),parent=GetParent(video);
    const auto bounds=nearcast::test::PresentationFixtureBounds(parent,1000,700);
    SetWindowPos(parent,HWND_TOPMOST,bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top,SWP_NOACTIVATE);
    ControlsFrame frame;
    frame.regions={{{{"source-material",1},0,1,1},{0,0,0,frame.canvasWidth,frame.canvasHeight},false,false}};
    // The matte faces below are sampled with all four buttons available.
    frame.regions.front().protocol="hid";
    frame.regions.front().touchbackSupported=true;
    host.Update(frame);check(host.RaiseWindow(),"native source-material fixture raised");
    SetWindowPos(parent,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    RECT client{};GetClientRect(video,&client);const auto dpi=GetDpiForWindow(parent);
    PresentationControls projection;projection.Update(frame,client.right,client.bottom,dpi,0);auto row=projection.Rows(0).at(0);
    const auto parkCursor = [&] {
        POINT neutral{client.right / 2, client.bottom / 2};
        check(ClientToScreen(parent, &neutral) != FALSE, "locate the center of the owned material fixture");
        wait([&] { return GetAncestor(WindowFromPoint(neutral), GA_ROOTOWNER) == parent; },
            "the cursor parking point belongs to the material fixture", 2000);
        check(SetCursorPos(neutral.x, neutral.y) != FALSE, "move the cursor away from all source controls");
    };
    parkCursor();
    const auto pixel=[&](int x,int y){
        POINT point{x,y};ClientToScreen(parent,&point);
        check(GetAncestor(WindowFromPoint(point),GA_ROOTOWNER)==parent,"material pixel belongs to the owned source fixture");
        const auto screen=GetDC(nullptr);const auto value=GetPixel(screen,point.x,point.y);ReleaseDC(nullptr,screen);return value;
    };
    const auto luminance=[](COLORREF color){
        const auto linear=[](BYTE value){const auto c=value/255.;return c<=.04045?c/12.92:std::pow((c+.055)/1.055,2.4);};
        return .2126*linear(GetRValue(color))+.7152*linear(GetGValue(color))+.0722*linear(GetBValue(color));
    };
    const auto sampleToolbarContrast = [&] {
        const int left = static_cast<int>(std::floor(row.toolbar.x));
        const int top = static_cast<int>(std::floor(row.toolbar.y));
        const int width = static_cast<int>(std::ceil(row.toolbar.x + row.toolbar.width)) - left;
        const int height = static_cast<int>(std::ceil(row.toolbar.y + row.toolbar.height)) - top;
        POINT origin{left, top};
        check(ClientToScreen(parent, &origin) != FALSE, "locate the source toolbar for the contrast probe");
        for (const LONG x : {origin.x, origin.x + width - 1})
            for (const LONG y : {origin.y, origin.y + height - 1})
                check(GetAncestor(WindowFromPoint({x, y}), GA_ROOTOWNER) == parent,
                    "contrast probe stays inside its synthetic fixture");

        // Read each glyph and its face together so a compositor update
        // during the probe cannot mix different hover or reveal states.
        const auto screen = GetDC(nullptr);
        const auto dc = CreateCompatibleDC(screen);
        const auto bitmap = CreateCompatibleBitmap(screen, width, height);
        const auto old = SelectObject(dc, bitmap);
        const bool captured = screen && dc && bitmap && old &&
            BitBlt(dc, 0, 0, width, height, screen, origin.x, origin.y, SRCCOPY | CAPTUREBLT);
        std::array<double, 4> ratios{};
        if (captured) for (unsigned i = 0; i < ratios.size(); ++i) {
            const auto button = SourceControlButtonRect(row, i);
            const auto face = GetPixel(dc, static_cast<int>(button.x + button.width * .16) - left,
                static_cast<int>(button.y + button.height * .5) - top);
            if (face == CLR_INVALID) continue;
            const int x0 = static_cast<int>(button.x + button.width * .3) - left;
            const int y0 = static_cast<int>(button.y + button.height * .3) - top;
            const int size = static_cast<int>(std::ceil(button.width * .4));
            double peak = 0;
            for (int y = y0; y < y0 + size; ++y) {
                for (int x = x0; x < x0 + size; ++x) {
                    const auto color = GetPixel(dc, x, y);
                    if (color != CLR_INVALID) peak = std::max(peak, luminance(color));
                }
            }
            ratios[i] = (peak + .05) / (luminance(face) + .05);
        }
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
        ReleaseDC(nullptr, screen);
        check(captured, "capture the owned source toolbar for contrast comparison");
        return ratios;
    };
    bool patternedSource=false,softwareDecoded=false;unsigned materialRevealPulse=0;
    const auto submitFrame=[&](COLORREF color){
        const auto now=clock.Snapshot();
        if(encoded&&now.nowClockTimeNs<nextEncodedFrameNs)return;
        IngressSample sample;
        sample.target.presentationClockEpoch=now.presentationClockEpoch;sample.target.sessionGeneration=sample.target.trackGeneration=sample.target.mapperSegmentId=sample.target.mappingRevision=1;
        sample.target.targetClockTimeNs=now.nowClockTimeNs+100'000'000;sample.target.durationNs=frameDurationNs;
        if(encoded)sample.payload=encodedFrames.at(color)[nextAccessUnit];
        else{sample.payload.resize(64*36*4);for(std::size_t i=0;i<sample.payload.size();i+=4){const auto value=patternedSource?((i/(64*4))%2?RGB(255,255,255):RGB(32,32,32)):color;sample.payload[i]=GetBValue(value);sample.payload[i+1]=GetGValue(value);sample.payload[i+2]=GetRValue(value);sample.payload[i+3]=255;}}
        const auto submitted=pipeline.Submit(*branch,std::move(sample));
        check(submitted.status==IngressSubmitStatus::Submitted||submitted.status==IngressSubmitStatus::WouldBlock,"source fixture frame submission remains current");
        if(encoded&&submitted.status==IngressSubmitStatus::Submitted){
            // Adjacent IDRs must have distinct picture IDs, including
            // when the fixture switches between its two color sources.
            nextAccessUnit=(nextAccessUnit+1)%2;
            nextEncodedFrameNs=now.nowClockTimeNs+frameDurationNs;
        }
    };
    std::atomic<COLORREF> encodedColor{RGB(32,48,64)};
    struct EncodedProducer {
        std::atomic<bool> stopping{false};
        std::future<void> task;
        void Stop(){stopping=true;if(task.valid())task.get();}
        ~EncodedProducer(){stopping=true;if(task.valid())task.wait();}
    } producer;
    const auto paint=[&](COLORREF color){
        // GStreamer can subclass its borrowed video HWND. Reveal through the
        // product root so sink navigation cannot consume fixture activity.
        SendMessageW(parent,WM_MOUSEMOVE,0,MAKELPARAM(client.right/2+(++materialRevealPulse%11),client.bottom/2));
        if(producer.task.valid()){
            encodedColor=color;
            if(producer.task.wait_for(std::chrono::milliseconds(0))==std::future_status::ready)
                producer.task.get();
        }else if(d3d){
            submitFrame(color);
        }else{const auto dc=GetDC(video);const auto brush=CreateSolidBrush(color);FillRect(dc,&client,brush);DeleteObject(brush);ReleaseDC(video,dc);}
        DwmFlush();
    };
    if(d3d){
        RuntimeConfig bootstrap;const std::filesystem::path root(NEARCAST_UNIFIED_GST_ROOT);
        bootstrap.runtimeBinDirectory=(root/"bin").u8string();bootstrap.pluginPath=(root/"lib/gstreamer-1.0").u8string();bootstrap.pluginSystemPath=bootstrap.pluginPath;
        bootstrap.pluginScanner=(root/"libexec/gstreamer-1.0/gst-plugin-scanner.exe").u8string();bootstrap.registryPath=(std::filesystem::temp_directory_path()/("nearcast-material-gst-"+std::to_string(GetCurrentProcessId())+".bin")).u8string();
        check(ConfigureGStreamerRuntime(bootstrap)&&clock.Start(),"source material D3D11 runtime and clock");
        if(encoded){
            auto* hardware=gst_element_factory_find("d3d11h264dec");softwareDecoded=hardware==nullptr||std::getenv("NEARCAST_TEST_SOFTWARE_H264_MATERIAL")!=nullptr;
            if(hardware)gst_object_unref(hardware);
            std::cout<<"H264 material decoder="<<(softwareDecoded?"avdec_h264 fixture -> product raw D3D11 ingress":"product d3d11h264dec encoded ingress")<<std::endl;
        }
        if(encoded)for(const auto color:{RGB(32,48,64),RGB(224,224,224)}){
            const auto argb=std::uint32_t(0xff000000)|(std::uint32_t(GetRValue(color))<<16)|(std::uint32_t(GetGValue(color))<<8)|GetBValue(color);
            const auto specification="videotestsrc pattern=solid-color foreground-color="+std::to_string(argb)+" num-buffers=2 ! video/x-raw,format=I420,width=640,height=360,framerate=30/1 ! x264enc tune=zerolatency key-int-max=1 ! video/x-h264,profile=baseline,stream-format=byte-stream,alignment=au ! "+
                std::string(softwareDecoded?"h264parse ! avdec_h264 ! videoconvert ! videoscale ! video/x-raw,format=BGRA,width=64,height=36 ! ":"")+"appsink name=out sync=false";
            GError* error=nullptr;auto* generator=gst_parse_launch(specification.c_str(),&error);check(generator&&!error,"independent solid H264 source generator");
            auto* sink=gst_bin_get_by_name(GST_BIN(generator),"out");gst_element_set_state(generator,GST_STATE_PLAYING);
            for(auto& frameBytes:encodedFrames[color]){
                auto* image=gst_app_sink_try_pull_sample(GST_APP_SINK(sink),3*GST_SECOND);check(image!=nullptr,"independent H264 source produces two consecutive frames");
                GstMapInfo map{};check(gst_buffer_map(gst_sample_get_buffer(image),&map,GST_MAP_READ),"map independent H264 fixture frame");
                frameBytes.assign(map.data,map.data+map.size);
                gst_buffer_unmap(gst_sample_get_buffer(image),&map);gst_sample_unref(image);
            }
            gst_element_set_state(generator,GST_STATE_NULL);gst_object_unref(sink);gst_object_unref(generator);
        }
        VideoPipelineConfig config;
        config.windowHandle=host.VideoWindowHandle();config.syntheticHeight=36;
        config.presentationWidth=static_cast<std::uint32_t>(frame.canvasWidth);
        config.presentationHeight=static_cast<std::uint32_t>(frame.canvasHeight);
        check(pipeline.Start(clock,config),"source material uses the product D3D11 sink");
        nearcast::media::EncodedMediaDescriptor descriptor;descriptor.key={"source-material",1,1};descriptor.codec="h264";descriptor.transportFormat="byte-stream";descriptor.alignment="au";descriptor.width=640;descriptor.height=360;descriptor.frameRate=30;
        const auto prepared=encoded&&!softwareDecoded?pipeline.PrepareEncodedBranch(frame.regions[0].target.session,descriptor,1).get():pipeline.PrepareSyntheticBranch(frame.regions[0].target.session,1,1).get();
        if(!prepared.accepted)std::cerr<<"material ingress failure="<<prepared.detail<<'\n';
        check(prepared.accepted&&prepared.handle,"source material prepares video ingress");branch=prepared.handle;
        check(pipeline.Prime(*branch).get(),"source material primes video ingress");
        wait([&]{paint(RGB(32,48,64));const auto state=pipeline.Branch(*branch);return state&&state->state==BranchLifecycleState::Ready;},"source material reaches its decoded frame boundary");
        check(pipeline.Activate(*branch).get(),"source material activates its video branch");
        const auto layout=pipeline.ApplyLayout({{*branch,1,frame.regions.front().geometry}}).get();check(layout.applied&&!layout.handles.empty(),"source material commits its full canvas");branch=layout.handles.front();
        if(encoded){
            // Render probes can stall in the compositor. Keep the encoded
            // source cadence independent of UI messages and screen reads.
            producer.task=std::async(std::launch::async,[&]{
                while(!producer.stopping){
                    submitFrame(encodedColor.load());
                    std::this_thread::sleep_for(std::chrono::nanoseconds(frameDurationNs));
                }
            });
        }
    }
    try {wait([&]{paint(RGB(32,48,64));return (!d3d||pipeline.Branch(*branch)->firstFrameRendered)&&
        std::abs(int(GetRValue(pixel(100,200)))-32)<=2;},"native solid source is presented before chrome sampling",3000);}
    catch(...){const auto raw=pixel(100,200);std::cout<<"raw fixture d3d="<<d3d<<" rgb="<<int(GetRValue(raw))<<','<<int(GetGValue(raw))<<','<<int(GetBValue(raw))<<std::endl;saveOwnedPreview(parent,L"source-material-d3d-baseline-failure.png");throw;}
    const auto overlay=controlsWindow(parent);
    for(int lifecycle=0;lifecycle<(d3d&&!verifyContrast&&!verifyPattern?7:1);++lifecycle){
    if(lifecycle==1){SendMessageW(parent,WM_CLOSE,0,0);check(host.RaiseWindow(),"restore hidden source material fixture");}
    if(lifecycle==2){const auto resized=nearcast::test::PresentationFixtureBounds(parent,690,748);SetWindowPos(parent,nullptr,resized.left,resized.top,resized.right-resized.left,resized.bottom-resized.top,SWP_NOZORDER|SWP_NOACTIVATE);}
    if(lifecycle==3)SendMessageW(parent,WM_SYSCOMMAND,SC_MAXIMIZE,0);
    if(lifecycle==4){SendMessageW(parent,WM_SYSCOMMAND,SC_RESTORE,0);SetWindowPos(parent,nullptr,bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top,SWP_NOZORDER|SWP_NOACTIVATE);}
    if(lifecycle>=5){frame.regions[0].target.bindingGeneration++;host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);}
    GetClientRect(video,&client);projection.Update(frame,client.right,client.bottom,dpi,0);row=projection.Rows(0).at(0);
    // Maximizing can put a button under the physical cursor despite the
    // synthetic move used to reveal the controls.
    parkCursor();
    if(lifecycle==6){const auto button=SourceControlButtonRect(row,1);const auto hit=MAKELPARAM(static_cast<int>(button.x+button.width/2),static_cast<int>(button.y+button.height/2));SendMessageW(video,WM_LBUTTONDOWN,MK_LBUTTON,hit);SendMessageW(video,WM_LBUTTONUP,0,hit);}
    else SendMessageW(video,WM_MOUSEMOVE,0,MAKELPARAM(client.right/2+lifecycle,client.bottom/2));
    wait([&]{
        // The video sink can consume native mouse messages after a branch
        // replacement. Keep the fixture's reveal on the product root lane.
        SendMessageW(parent,WM_MOUSEMOVE,0,MAKELPARAM(client.right/2+(++materialRevealPulse%11),client.bottom/2));
        const auto region=CreateRectRgn(0,0,0,0);GetWindowRgn(overlay,region);
        const bool visible=PtInRegion(region,static_cast<int>(row.toolbar.x+10),static_cast<int>(row.toolbar.y+10));
        DeleteObject(region);return visible;
    },"actual source buttons are revealed over the native picture");
    const auto backgrounds=verifyContrast?std::vector<COLORREF>{RGB(32,48,64),RGB(224,224,224),RGB(255,255,255)}:std::vector<COLORREF>{RGB(32,48,64),RGB(224,224,224)};
    for(const auto background:backgrounds){
        COLORREF currentColor=CLR_INVALID;
        try{wait([&]{paint(background);currentColor=pixel(static_cast<int>(row.area.x+row.area.width/2),static_cast<int>(row.area.y+row.area.height/2));return std::abs(int(GetRValue(currentColor))-int(GetRValue(background)))<=(encoded?4:2);},"source color is current before sampling the corresponding plate",3000);}
        catch(...){
            std::cerr<<"source color expected="<<int(GetRValue(background))<<" actual="<<int(GetRValue(currentColor))<<','<<int(GetGValue(currentColor))<<','<<int(GetBValue(currentColor))<<" lifecycle="<<lifecycle<<'\n';
            if(encoded){
                const auto input=pipeline.Branch(*branch);
                const auto output=pipeline.Snapshot();
                if(input)std::cerr<<"H264 submitted="<<input->serviceCount<<" queued="<<input->queuedBuffers
                    <<" lastIngressPts="<<input->lastPipelinePtsNs<<" visible="<<input->visible
                    <<" sinkBuffers="<<output.outputProgress<<" failure="<<static_cast<int>(output.lastFailureScope)<<'\n';
            }
            throw;
        }
        if (d3d && !verifyPattern) {
            std::array<double, 4> ratios{};
            try {
                wait([&] {
                    paint(background);
                    ratios = sampleToolbarContrast();
                    return std::all_of(ratios.begin(), ratios.end(), [](double ratio) {
                        return ratio >= 3.;
                    });
                }, "all four source glyphs have at least 3:1 contrast against their faces over native video", 2000);
            } catch (...) {
                std::cout << "source contrast encoded=" << encoded << " lifecycle=" << lifecycle
                    << " background=" << int(GetRValue(background)) << " ratios=";
                for (const auto ratio : ratios) std::cout << ratio << ',';
                std::cout << std::endl;
                saveOwnedPreview(parent, L"source-controls-contrast-failure.png");
                throw;
            }
            if (verifyContrast) for (unsigned i = 0; i < ratios.size(); ++i) {
                const auto button = SourceControlButtonRect(row, i);
                const auto corner = pixel(static_cast<int>(button.x + 1), static_cast<int>(button.y + 1));
                check(std::abs(int(GetRValue(corner)) - int(GetRValue(background))) <= 3,
                    "rounded source corners expose the picture without a clipped shadow rectangle");
            }
        } else if (!d3d) {
            std::array<int, 4> reds{};
            try {
                wait([&] {
                    for (unsigned i = 0; i < reds.size(); ++i) {
                        const auto button = SourceControlButtonRect(row, i);
                        reds[i] = GetRValue(pixel(static_cast<int>(button.x + button.width * .16),
                            static_cast<int>(button.y + button.height * .5)));
                    }
                    // The static GDI fixture owns the exact matte palette check.
                    const int expected = GetRValue(background) == 32 ? 42 : 67;
                    return std::all_of(reds.begin(), reds.end(), [expected](int red) {
                        return std::abs(red - expected) <= 4;
                    });
                }, "all four source buttons match the matte palette over the static test picture", 2000);
            } catch (...) {
                std::cout << "source matte palette background=" << int(GetRValue(background)) << " reds=";
                for (const auto red : reds) std::cout << red << ',';
                std::cout << std::endl;
                saveOwnedPreview(parent, L"source-controls-native-material-failure.png");
                throw;
            }
        }
    if(lifecycle==6)Sleep(GetDoubleClickTime()+100);
    }
    }
    if(verifyPattern){
        parkCursor();
        struct FaceProbe {int y,background,expected,actual;};
        patternedSource=true;std::vector<FaceProbe> probes;
        const int backgroundX=static_cast<int>(row.area.x+row.area.width/2);
        const auto firstButton=SourceControlButtonRect(row,0);
        const int faceX=static_cast<int>(firstButton.x+firstButton.width*.16);
        const int top=static_cast<int>(std::floor(firstButton.y));
        const int height=static_cast<int>(std::ceil(row.toolbar.y+row.toolbar.height))-top;
        const int width=faceX-backgroundX+1;
        check(width>0&&height>0,"pattern comparison has an owned screen region");
        POINT corner{backgroundX,top};ClientToScreen(parent,&corner);
        ULONGLONG captureMs=0;
        try{wait([&]{
            paint(RGB(32,32,32));
            for(const auto x:{corner.x,corner.x+width-1})
                for(const auto y:{corner.y,corner.y+height-1})
                    check(GetAncestor(WindowFromPoint({x,y}),GA_ROOTOWNER)==parent,"pattern sample stays inside the owned fixture");
            // Compare the picture and all four faces from the same desktop
            // frame, even when reading the screen takes multiple refreshes.
            const auto screen=GetDC(nullptr),dc=CreateCompatibleDC(screen);
            const auto bitmap=CreateCompatibleBitmap(screen,width,height);const auto old=SelectObject(dc,bitmap);
            const auto started=GetTickCount64();
            const bool captured=BitBlt(dc,0,0,width,height,screen,corner.x,corner.y,SRCCOPY|CAPTUREBLT);
            captureMs=GetTickCount64()-started;
            probes.clear();int low=255,high=0;bool matched=true;
            if(captured)for(unsigned i=0;i<4;++i){const auto button=SourceControlButtonRect(row,i);
                for(const double fraction:{.2,.5,.8}){
                    const int y=static_cast<int>(button.y+button.height*fraction);
                    const int background=GetRValue(GetPixel(dc,0,y-top));
                    low=std::min(low,background);high=std::max(high,background);
                    const double tint=.1-.08*fraction;
                    const int expected=static_cast<int>(std::round((28*.86+background*.14)*(1-tint)+255*tint));
                    const int actual=GetRValue(GetPixel(dc,width-1,y-top));
                    probes.push_back({y,background,expected,actual});
                    matched=matched&&std::abs(actual-expected)<=5;
                }
            }
            SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);ReleaseDC(nullptr,screen);
            check(captured,"copy one owned desktop frame for pattern comparison");
            return matched&&high-low>=100;
        },"each vertical control composites the live source at its own row without blur bands",2500);}
        catch(...){
            const auto region=CreateRectRgn(0,0,0,0);
            const auto clip=GetWindowRgn(overlay,region);
            std::cout<<"source pattern captureMs="<<captureMs<<'\n';
            for(std::size_t i=0;i<probes.size();++i){
                const auto& probe=probes[i];
                POINT point{faceX,probe.y};ClientToScreen(parent,&point);
                const auto hit=WindowFromPoint(point);
                std::cout<<"source pattern button="<<i/3<<" row="<<i%3<<" background="<<probe.background
                    <<" expected="<<probe.expected<<" actual="<<probe.actual
                    <<" client="<<faceX<<','<<probe.y<<" clipped="<<(clip!=ERROR&&!PtInRegion(region,faceX,probe.y))
                    <<" overlayHit="<<(hit==overlay||IsChild(overlay,hit))<<'\n';
            }
            DeleteObject(region);
            saveOwnedPreview(parent,L"source-controls-pattern-failure.png");throw;
        }
    }
    saveOwnedPreview(parent,verifyPattern?L"source-controls-pattern-preview.png":verifyContrast?L"source-controls-contrast-preview.png":L"source-controls-native-material-preview.png");
    producer.Stop();pipeline.Stop();clock.Stop();host.Stop();SetThreadDpiAwarenessContext(previousDpi);
}
void nativeVideoChromeMaterial(){
    std::cout<<"native backdrop: starting owned host"<<std::endl;
    const auto previousDpi=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    PresentationControlsHost host;check(host.Start(true,{TopBarTrigger::TopClick,true,true,true,true,true,true}),host.Error().c_str());
    const auto video=reinterpret_cast<HWND>(host.VideoWindowHandle());const auto parent=GetParent(video);
    std::cout<<"native backdrop: positioning owned host"<<std::endl;
    const auto bounds=nearcast::test::PresentationFixtureBounds(parent,1000,700);
    SetWindowPos(parent,HWND_TOPMOST,bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top,SWP_NOACTIVATE);
    ControlsFrame frame;
    frame.supportsMeeting=true;
    frame.presentationCapacity=2;
    frame.pairing={{"Synthetic WebCast","TEST",""}};
    host.Update(frame);
    frame.regions={{{{"native-pattern",1},0,1,1},{0,0,0,1280,720},false,false}};host.Update(frame);
    const auto activateMatteFixture=[&]{
        check(host.RaiseWindow(),"owned native-video material fixture raised");
        check(SetWindowPos(parent,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE)!=FALSE,
            "keep the owned material fixture above the desktop");
        // A scheduled runner may be denied SetForegroundWindow. Click the
        // owned video body, below the title and away from the source controls.
        activateOwnedFixture(parent,false,FixtureActivation::VideoBody);
    };
    activateMatteFixture();
    RECT client{};GetClientRect(video,&client);
    // Paint the UI-owned native video HWND itself. A test-thread child here
    // would make cross-thread DestroyWindow wait on the unwinding test thread.
    const auto pattern=video;UpdateWindow(pattern);
    std::cout<<"native backdrop: painting pattern"<<std::endl;
    const int headerY=MulDiv(28,GetDpiForWindow(parent),96);
    unsigned titlePulse=0;
    const auto paint=[&](bool warm,int pitch=4){
        SendMessageW(parent,WM_LBUTTONDOWN,0,MAKELPARAM(MulDiv(180,GetDpiForWindow(parent),96)+(++titlePulse%3),headerY));
        const auto dc=GetDC(pattern);
        for(int x=0;x<client.right;x+=pitch){const bool alternate=x%(pitch*2)==0;const auto brush=CreateSolidBrush(warm?(alternate?RGB(240,180,20):RGB(240,100,20)):(alternate?RGB(240,240,240):RGB(20,80,200)));
            RECT stripe{x,0,x+pitch,client.bottom};FillRect(dc,&stripe,brush);DeleteObject(brush);}
        ReleaseDC(pattern,dc);DwmFlush();
    };
    struct Sample {int low=255,high=0;double red=0,blue=0;};
    const auto sampleRows=[&](int y,int left,int width,int height){
        POINT location{0,0};ClientToScreen(parent,&location);
        for(const int edge:{y,y+height-1})
            check(GetAncestor(WindowFromPoint({location.x+left+width/2,location.y+edge}),GA_ROOTOWNER)==parent,"sample belongs to this owned video/chrome fixture");
        const auto screen=GetDC(nullptr),dc=CreateCompatibleDC(screen);
        const auto bitmap=CreateCompatibleBitmap(screen,width,height);const auto old=SelectObject(dc,bitmap);
        const bool captured=BitBlt(dc,0,0,width,height,screen,location.x+left,location.y+y,SRCCOPY|CAPTUREBLT);
        std::vector<Sample> rows(height);
        if(captured)for(int row=0;row<height;++row){
            auto& result=rows[row];
            for(int x=0;x<width;++x){
                const auto pixel=GetPixel(dc,x,row);const int red=GetRValue(pixel);
                result.low=std::min(result.low,red);result.high=std::max(result.high,red);
                result.red+=red/double(width);result.blue+=GetBValue(pixel)/double(width);
            }
        }
        SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);ReleaseDC(nullptr,screen);
        check(captured,"capture owned native material rows");
        return rows;
    };
    const auto sample=[&](int y,int left=-1,int width=80){
        if(left<0)left=MulDiv(112,GetDpiForWindow(parent),96);
        return sampleRows(y,left,width,1).front();
    };
    Sample raw;
    wait([&]{paint(false);raw=sample(120);return raw.high-raw.low>150;},
        "initial native video fixture has completed its first visible paint",2000);
    std::cout<<"native backdrop raw: "<<raw.low<<','<<raw.high<<" mean="<<raw.red<<','<<raw.blue<<std::endl;
    const auto chrome=controlsWindow(parent);const auto chromeRegion=CreateRectRgn(0,0,0,0);GetWindowRgn(chrome,chromeRegion);RECT chromeBox{};GetRgnBox(chromeRegion,&chromeBox);DeleteObject(chromeRegion);
    std::cout<<"native backdrop region="<<chromeBox.left<<','<<chromeBox.top<<','<<chromeBox.right<<','<<chromeBox.bottom<<std::endl;
    check(raw.high-raw.low>150,"raw native video retains its sharp high contrast pattern");
    std::cout<<"native title: measuring matte"<<std::endl;
    Sample cool;
    try{wait([&]{paint(false);cool=sample(headerY);return cool.high-cool.low>=20&&cool.high-cool.low<=40&&cool.red>48&&cool.red<64;},
        "title matte composites sharp native video with bounded translucency",3000);}
    catch(...){
        POINT probe{MulDiv(152,GetDpiForWindow(parent),96),headerY};
        ClientToScreen(parent,&probe);
        const HWND hit=WindowFromPoint(probe);
        wchar_t hitClass[96]{};
        GetClassNameW(hit,hitClass,96);
        std::cout<<"initial matte width="<<client.right<<" sample="<<cool.low<<','<<cool.high
            <<" mean="<<cool.red<<','<<cool.blue<<" chromeShown="<<host.ControlsVisible()
            <<" webviewVisible="<<IsWindowVisible(chrome)<<" foregroundFixture="
            <<(GetAncestor(GetForegroundWindow(),GA_ROOTOWNER)==parent)<<" hitClass="<<utf8(hitClass)<<std::endl;
        throw;
    }
    std::cout<<"title first tint="<<cool.red<<','<<cool.blue<<std::endl;
    // A broad range accepts the 180ms reveal transition before full opacity.
    // Use independent hand-derived settled colors before comparing source changes.
    wait([&]{paint(false);cool=sample(headerY);return std::abs(cool.red-55.8)<2&&std::abs(cool.blue-71.7)<2;},
        "title reaches its steady matte blend before the source changes",2000);
    for(const int y:{0,1}){const auto edge=sample(y);check(edge.high-edge.low<=40&&edge.low>35&&edge.high<110,"title covers its first two pixel rows without an empty gap");}
    paint(true);Sample warm;
    try{wait([&]{paint(true);const auto source=sample(120);warm=sample(headerY);
        return std::abs(source.red-240)<2&&std::abs(source.blue-20)<2&&std::abs(warm.red-69.5)<2&&std::abs(warm.blue-45.4)<2;},
        "title matte follows the presented warm source at its steady blend",2000);}
    catch(...){std::cout<<"title cool="<<cool.red<<','<<cool.blue<<" warm="<<warm.red<<','<<warm.blue<<" chrome="<<host.ControlsVisible()<<std::endl;throw;}
    check(warm.red>cool.red+9&&warm.blue<cool.blue-20,"both color channels track the live source with the independent matte opacity");
    check(host.ControlsVisible(),"material sampling does not change the existing title lease");
    // Resize the real host and probe material on both sides of the new width.
    for(const auto command:{SC_MAXIMIZE,SC_RESTORE,VK_F11,VK_F11,SC_MAXIMIZE}){
        std::cout<<"resize command="<<command<<std::endl;
        if(command==VK_F11)SendMessageW(video,WM_KEYDOWN,VK_F11,0);else SendMessageW(parent,WM_SYSCOMMAND,command,0);
        activateMatteFixture();
        GetClientRect(video,&client);
        // The HWND bounds can update before DWM releases the old DC clip.
        // Establish a sharp full-width video fixture before measuring blur.
        wait([&]{paint(false);const auto rawRight=sample(120,client.right-288);return rawRight.high-rawRight.low>150;},
            "resized native video fixture is painted across its new width",2000);
        Sample left,right;
        // This fixture draws through GetDC rather than a continuous video
        // producer. A late resize erase can overwrite that one-shot pattern;
        // keep supplying the source while measuring the compositor result.
        try {wait([&]{paint(false);left=sample(headerY);right=sample(headerY,client.right-MulDiv(112,GetDpiForWindow(parent),96)-80);
            return left.high-left.low>=20&&left.high-left.low<=40&&right.high-right.low>=20&&right.high-right.low<=40&&left.red>48&&left.red<64&&std::abs(left.red-right.red)<5;
        },"maximized/restored title material remains uniform across its full width",2000);}
        catch(...){std::cout<<"resized title width="<<client.right<<" left="<<left.red<<','<<left.blue<<" right="<<right.red<<','<<right.blue
                <<" shown="<<host.ControlsVisible()<<" chromeVisible="<<IsWindowVisible(chrome)<<" foregroundOwner="<<(GetAncestor(GetForegroundWindow(),GA_ROOTOWNER)==parent)<<std::endl;
            saveOwnedPreview(parent,L"figma-maximized-material-failure.png");
            KillTimer(parent,1);ShowWindow(chrome,SW_HIDE);DwmFlush();Sleep(60);
            left=sample(headerY);right=sample(headerY,client.right-288);
            std::cout<<"without HTML: left="<<left.red<<','<<left.blue<<" right="<<right.red<<','<<right.blue<<std::endl;
            EnumThreadWindows(GetWindowThreadProcessId(parent,nullptr),+[](HWND candidate,LPARAM)->BOOL{wchar_t name[96]{};GetClassNameW(candidate,name,96);if(std::wstring(name)==L"NearCastChromeMaterialBackdrop")ShowWindow(candidate,SW_HIDE);return TRUE;},0);
            DwmFlush();Sleep(60);left=sample(headerY);right=sample(headerY,client.right-288);
            std::cout<<"without material: left="<<left.red<<','<<left.blue<<" right="<<right.red<<','<<right.blue<<std::endl;throw;}
    }
    saveOwnedPreview(parent,L"figma-v3-maximized-preview.png");
    SendMessageW(parent,WM_SYSCOMMAND,SC_RESTORE,0);
    activateMatteFixture();GetClientRect(video,&client);paint(false);
    const auto materials=[&]{
        struct Search {HWND owner;std::vector<RECT> rects;} search{parent};
        EnumThreadWindows(GetWindowThreadProcessId(parent,nullptr),+[](HWND candidate,LPARAM value)->BOOL{
            auto& search=*reinterpret_cast<Search*>(value);wchar_t name[96]{};GetClassNameW(candidate,name,96);
            if(GetWindow(candidate,GW_OWNER)==search.owner&&IsWindowVisible(candidate)&&std::wstring(name)==L"NearCastChromeMaterialBackdrop"){
                RECT rect{};GetWindowRect(candidate,&rect);POINT origin{};ClientToScreen(search.owner,&origin);OffsetRect(&rect,-origin.x,-origin.y);if(rect.right-rect.left>100)search.rects.push_back(rect);}
            return TRUE;
        },reinterpret_cast<LPARAM>(&search));return search.rects;
    };
    struct RestoreCursor {POINT point{};RestoreCursor(){GetCursorPos(&point);}~RestoreCursor(){SetCursorPos(point.x,point.y);}} cursor;
    POINT settings{MulDiv(80,GetDpiForWindow(parent),96),headerY};ClientToScreen(parent,&settings);
    check(GetAncestor(WindowFromPoint(settings),GA_ROOTOWNER)==parent,"settings click belongs only to this fixture");SetCursorPos(settings.x,settings.y);
    // The WebView accessibility tree can lag the restored native chrome bounds.
    const auto invokeSettings=[&]{return nearcast::test::InvokePresentationButton(parent,settings);};
    wait(invokeSettings,"open the owned WebView settings button through accessibility",2500);
    RECT menu{};wait([&]{for(const auto& rect:materials())if(rect.top>headerY&&rect.top<client.bottom/2){menu=rect;return true;}return false;},"settings creates its own bounded native backdrop");
    paint(false);Sample panel;
    // The right gutter contains Chromium's opaque scrollbar. Sample the left
    // padding instead, away from both controls and the rounded edge.
    const int panelInset=MulDiv(8,GetDpiForWindow(parent),96);
    try {wait([&]{paint(false);panel=sample((menu.top+menu.bottom)/2,menu.left+panelInset,4);return panel.high-panel.low<=8&&panel.red<38;},"settings material suppresses native pattern contrast with compositor blur or its dark fallback",3000);}
    catch(...){std::cout<<"settings material: "<<panel.low<<','<<panel.high<<" mean="<<panel.red<<','<<panel.blue<<std::endl;saveOwnedPreview(parent,L"figma-native-video-chrome-failure.png");throw;}
    wait(invokeSettings,"close settings before testing the independent layout toast",2500);
    wait([&]{return materials().empty();},"closing settings withdraws the native backdrop");
    frame.meetingView=nearcast::presentation::MeetingView::Sidebar;host.Update(frame);
    const auto toastBounds=PresentationViewToastRect(client.right,client.bottom,GetDpiForWindow(parent));
    const RECT notice{static_cast<LONG>(toastBounds.x),static_cast<LONG>(toastBounds.y),static_cast<LONG>(toastBounds.x+toastBounds.width),static_cast<LONG>(toastBounds.y+toastBounds.height)};
    wait([&]{paint(false);panel=sample((notice.top+notice.bottom)/2,notice.left+12,8);return panel.high-panel.low>=20&&panel.high-panel.low<=40&&panel.red>48&&panel.red<64;},"toast uses the same bounded matte composite as the title over native video");
    const auto toastMaterials=materials();
    check(std::none_of(toastMaterials.begin(),toastMaterials.end(),[&](const auto& rect){return rect.top>=notice.top;}),"toast has no separate native blur backing");
    const auto corner=sample(notice.top+1,notice.left+1,7);
    check(corner.high-corner.low>150,"rounded toast corners expose sharp video rather than a rectangular blur backing");
    const auto cap=sample(notice.top+2,(notice.left+notice.right)/2,16);
    check(cap.high-cap.low<=40,"rounded toast cap retains the same matte surface inside its curved silhouette");
    wait([&]{
        const auto dc=GetDC(video);const auto brush=CreateSolidBrush(RGB(224,224,224));FillRect(dc,&client,brush);DeleteObject(brush);ReleaseDC(video,dc);DwmFlush();
        double previous=-1;
        const int inset=MulDiv(8,GetDpiForWindow(parent),96);
        // Capture the strip in one compositor read while the toast is visible.
        const auto rows=sampleRows(notice.top+inset,notice.left+inset,4,notice.bottom-notice.top-2*inset);
        for(std::size_t row=0;row<rows.size();++row){
            const auto& line=rows[row];const double tint=.1-.08*(row+inset)/(notice.bottom-notice.top);
            const double expected=(28*.86+224*.14)*(1-tint)+255*tint;
            if(line.high-line.low>2||std::abs(line.red-expected)>4||(previous>=0&&std::abs(previous-line.red)>2))return false;
            previous=line.red;
        }return true;
    },"every toast scanline has a continuous matte gradient without horizontal native blur seams");
    paint(false,64);DwmFlush();Sleep(100);saveOwnedPreview(parent,L"figma-native-video-chrome-preview.png");
    ShowWindow(parent,SW_MINIMIZE);SendMessageW(parent,WM_TIMER,1,0);
    check(materials().empty(),"minimizing hides all material backdrops");
    struct VisibleBands {HWND owner;int count=0;} visibleBands{parent};
    EnumThreadWindows(GetWindowThreadProcessId(parent,nullptr),+[](HWND candidate,LPARAM value)->BOOL{auto& result=*reinterpret_cast<VisibleBands*>(value);wchar_t name[96]{};GetClassNameW(candidate,name,96);
        if(GetWindow(candidate,GW_OWNER)==result.owner&&IsWindowVisible(candidate)&&std::wstring(name)==L"NearCastChromeMaterialBlurBand")++result.count;return TRUE;},reinterpret_cast<LPARAM>(&visibleBands));
    check(visibleBands.count==0,"minimizing leaves no visible rounded-blur fragments");
    host.Stop();SetThreadDpiAwarenessContext(previousDpi);
    std::cout<<"Native video: sharp picture, live matte title and minimized/closed chrome cleanup passed\n";
}
void windowPreferencesHost(){
    PresentationControlsHost host;
    const bool started=host.Start(false,{},true);
    check(started,host.Error().c_str());
    const auto video=reinterpret_cast<HWND>(host.VideoWindowHandle()), window=GetParent(video);
    check(host.WindowState().fullscreen&&!host.WindowState().visible,"fullscreen is prepared before showing the receiver");
    RECT bounds{};GetWindowRect(window,&bounds);
    MONITORINFO monitor{sizeof(monitor)};
    check(GetMonitorInfoW(MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST),&monitor)&&
        EqualRect(&bounds,&monitor.rcMonitor),"initial fullscreen uses the monitor bounds");
    ControlsFrame frame;frame.supportsMeeting=true;frame.presentationCapacity=2;host.Update(frame);
    ShowWindow(window,SW_SHOWNOACTIVATE);
    SendMessageW(window,WM_TIMER,1,0);
    const auto click=[&](int y){SendMessageW(video,WM_LBUTTONDOWN,0,MAKELPARAM(120,y));return host.ControlsVisible();};
    SendMessageW(video,WM_MOUSEMOVE,0,MAKELPARAM(120,180));
    check(!host.ControlsVisible(),"default layout selector starts hidden and ignores pointer motion");
    const auto revealTime=GetTickCount64();
    check(click(180),"a click in the picture reveals the default layout selector");
    wait([&]{return !host.ControlsVisible();},"the default selector hides after four seconds without input",6000);
    check(GetTickCount64()-revealTime>=3900,"the default selector remains visible for the idle interval");
    check(host.SetTopBarOptions({TopBarTrigger::Always})&&host.ControlsVisible(),"always-visible mode shows enabled elements without a click");
    const auto chrome=controlsWindow(window);
    const auto containsChrome=[&](int x,int y){
        const auto region=CreateRectRgn(0,0,0,0);GetWindowRgn(chrome,region);
        const bool contains=PtInRegion(region,x,y)!=FALSE;DeleteObject(region);return contains;
    };
    RECT client{};GetClientRect(window,&client);const auto dpi=GetDpiForWindow(window);
    const int point=MulDiv(28,dpi,96),right=client.right-point;
    check(chrome&&containsChrome(point,point)&&!containsChrome(client.right/2,point)&&!containsChrome(right,point),
        "the clip region includes the layout button and leaves the picture and right edge exposed");
    const int secondLeft=point+MulDiv(52,dpi,96);
    PresentationTopBarOptions leftButtons;leftButtons.trigger=TopBarTrigger::Always;leftButtons.showDebug=true;
    check(host.SetTopBarOptions(leftButtons)&&containsChrome(point,point)&&containsChrome(secondLeft,point),
        "two-slot capacity exposes both top-left buttons even without a cast");
    frame.presentationCapacity=1;host.Update(frame);SendMessageW(window,WM_TIMER,1,0);
    check(containsChrome(point,point)&&!containsChrome(secondLeft,point),
        "single-slot capacity removes the layout selector and places the debug button at the left");
    check(host.SetTopBarOptions({TopBarTrigger::Always})&&!host.ControlsVisible(),
        "single-slot capacity with only the layout preference enabled has no chrome");
    frame.presentationCapacity=4;host.Update(frame);SendMessageW(window,WM_TIMER,1,0);
    leftButtons.showLayout=false;
    check(host.SetTopBarOptions(leftButtons)&&containsChrome(point,point)&&!containsChrome(secondLeft,point),
        "layout preference can also hide the selector at a multi-slot capacity");
    PresentationTopBarOptions minimize;minimize.showMinimize=true;
    minimize.trigger=TopBarTrigger::Always;
    check(host.SetTopBarOptions(minimize)&&containsChrome(right,point)&&!containsChrome(right-MulDiv(52,dpi,96),point),
        "minimize gets the far-right native hit region when it is the only right button");
    check(host.SetTopBarOptions({TopBarTrigger::None})&&!click(20),"never suppresses enabled top elements");
    check(host.SetTopBarOptions({TopBarTrigger::TopClick}),"native window accepts top-click");
    SendMessageW(video,WM_MOUSEMOVE,0,MAKELPARAM(120,20));
    check(!host.ControlsVisible()&&!click(180)&&click(20),"top-click accepts only a click in the top strip");
    check(host.SetTopBarOptions({TopBarTrigger::CanvasClick,false,true}),"native window accepts canvas-click");
    check(click(180),"canvas-click reveals the bar from the picture body");
    check(host.SetTopBarOptions({TopBarTrigger::None})&&!host.ControlsVisible(),"a live change to never closes the visible bar");
    SendMessageW(window,WM_KEYDOWN,VK_ESCAPE,0);
    check(!host.WindowState().fullscreen,"Escape can leave fullscreen with chrome disabled");
}
int main(int argc,char** argv){try{
    const std::string mode=argc>1?argv[1]:"";
    if(mode=="--dump-page"&&argc==3){std::ofstream output(argv[2],std::ios::binary);output<<utf8(PresentationControlsPage());check(output.good(),"export product page for headless DOM regression");return 0;}
    std::wstring profile(32768,L'\0');
    const auto profileLength=GetEnvironmentVariableW(L"NEARCAST_WEBVIEW_PROFILE_ROOT",profile.data(),static_cast<DWORD>(profile.size()));
    if(profileLength&&profileLength<profile.size())profile.resize(profileLength);
    else profile=(std::filesystem::temp_directory_path()/("nearcast-controls-webview-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()))).wstring();
    check(SetEnvironmentVariableW(L"NEARCAST_WEBVIEW_PROFILE_ROOT",profile.c_str())&&
        SetEnvironmentVariableW(L"WEBVIEW2_USER_DATA_FOLDER",profile.c_str()),"use a fixture-owned WebView2 data directory");
    if(mode=="--material-only"){nativeChromeMaterial();return 0;}
    if(mode=="--native-backdrop-only"){nativeVideoChromeMaterial();return 0;}
    if(mode=="--source-material-only"){nativeSourceControlsMaterial();return 0;}
    if(mode=="--source-d3d-material-only"){nativeSourceControlsMaterial(true);return 0;}
    if(mode=="--source-h264-material-only"){nativeSourceControlsMaterial(true,true);return 0;}
    if(mode=="--source-contrast-only"){nativeSourceControlsMaterial(true,false,true);return 0;}
    if(mode=="--source-pattern-only"){nativeSourceControlsMaterial(true,false,false,true);return 0;}
    if(mode=="--native-touch-probe"){nativeTouchProbe(argc>2?argv[2]:"baseline");return 0;}
    if(mode=="--touchback-window-order-only"){touchbackWindowOrderHost();return 0;}
    if(mode=="--touchback-only"){touchbackModeHost();return 0;}
    if(mode=="--webcast-code-only"){webcastCodeDisplayHost();return 0;}
    if(mode=="--window-preferences-only"){windowPreferencesHost();return 0;}
    if(mode=="--auth-only"){authPromptHost();return 0;}
    if(mode=="--frame-only"){backgroundHost();return 0;}
    if(mode=="--drag-only"){captionDragHost();return 0;}
    if(mode=="--source-expand-only"){sourceExpandHost();return 0;}
    if(mode=="--meeting-only"){meetingHost();return 0;}
    if(mode=="--compact-only"){compactControlsHost();return 0;}
    if(mode!="--host-only")pageBehavior();
    if(mode!="--page-only"){backgroundHost();authPromptHost();embeddedHost(true);embeddedHost(false);meetingHost();compactControlsHost();}
    return 0;
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
