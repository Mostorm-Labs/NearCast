#include "ui/PresentationControlsHost.h"
#include "ui/PresentationControlsPage.h"
#include "media/gstreamer/presentation/VideoPresentationPipeline.h"
#include "media/gstreamer/GStreamerRuntime.h"
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <unknwn.h>
#include <WebView2.h>
#include <wrl.h>
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

using Microsoft::WRL::ComPtr;using Microsoft::WRL::Callback;
using namespace nearcast::ui;
namespace {
void check(bool b,const char* m){if(!b)throw std::runtime_error(m);}
template<class F>void wait(F f,const char* message){
    const auto end=GetTickCount64()+15000;
    while(!f()){
        MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}
        check(GetTickCount64()<end,message);std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}
std::string utf8(const std::wstring& s){const int n=WideCharToMultiByte(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0,nullptr,nullptr);std::string b(n,0);WideCharToMultiByte(CP_UTF8,0,s.data(),static_cast<int>(s.size()),b.data(),n,nullptr,nullptr);return b;}
std::wstring wide(const std::string& s){const int n=MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0);std::wstring b(n,0);MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),b.data(),n);return b;}
void pageBehavior(){
    check(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)),"test COM STA");
    HWND hwnd=CreateWindowExW(0,L"STATIC",L"NearCast controls test",WS_OVERLAPPEDWINDOW,0,0,1280,720,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    check(hwnd!=nullptr,"test page parent");
    ComPtr<ICoreWebView2Environment> env;ComPtr<ICoreWebView2Controller> controller;ComPtr<ICoreWebView2> view;
    const auto profile=std::filesystem::temp_directory_path()/(L"nearcast-ui-test-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    wchar_t executable[MAX_PATH]{};GetModuleFileNameW(nullptr,executable,MAX_PATH);
    const auto loaderPath=std::filesystem::path(executable).parent_path()/L"WebView2Loader.dll";
    HMODULE loader=LoadLibraryExW(loaderPath.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    check(loader!=nullptr,"packaged WebView loader");
    using Create=HRESULT(STDAPICALLTYPE*)(PCWSTR,PCWSTR,ICoreWebView2EnvironmentOptions*,ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
    auto create=reinterpret_cast<Create>(GetProcAddress(loader,"CreateCoreWebView2EnvironmentWithOptions"));
    bool initialized=false,ready=false;HRESULT status=E_FAIL;
    std::vector<PresentationControlCommand> commands;std::vector<nlohmann::json> holds;
    check(SUCCEEDED(create(nullptr,profile.c_str(),nullptr,Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
        [&](HRESULT hr,ICoreWebView2Environment* e)->HRESULT{
            status=hr;if(FAILED(hr)){initialized=true;return S_OK;}env=e;
            status=e->CreateCoreWebView2Controller(hwnd,Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                [&](HRESULT hr,ICoreWebView2Controller* c)->HRESULT{
                    status=hr;if(SUCCEEDED(hr)){controller=c;c->get_CoreWebView2(&view);RECT bounds{0,0,1280,720};c->put_Bounds(bounds);
                        EventRegistrationToken token{};
                        view->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                            [&](ICoreWebView2*,ICoreWebView2WebMessageReceivedEventArgs* args)->HRESULT{
                                LPWSTR text=nullptr;args->get_WebMessageAsJson(&text);const auto bytes=utf8(text?text:L"");CoTaskMemFree(text);
                                const auto j=nlohmann::json::parse(bytes,nullptr,false);
                                if(j.is_object()&&j.value("type","")=="ready")ready=true;
                                else if(auto command=ParsePresentationControl(bytes))commands.push_back(*command);
                                else if(j.is_object()&&j.value("type","")=="hold")holds.push_back(j);
                                return S_OK;
                            }).Get(),&token);
                        view->NavigateToString(PresentationControlsPage());
                    }initialized=true;return S_OK;
                }).Get());return S_OK;
        }).Get())),"start real WebView environment");
    wait([&]{return initialized;},"WebView controller initialization");check(SUCCEEDED(status)&&view,"real WebView available");
    wait([&]{return ready;},"production controls page sends ready");
    const auto script=[&](const wchar_t* code){
        bool done=false;HRESULT hr=E_FAIL;std::wstring result;
        check(SUCCEEDED(view->ExecuteScript(code,Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [&](HRESULT h,LPCWSTR text)->HRESULT{hr=h;result=text?text:L"";done=true;return S_OK;}).Get())),"execute page assertion");
        wait([&]{return done;},"page script completion");check(SUCCEEDED(hr),"page script succeeded");return nlohmann::json::parse(utf8(result));
    };
    nlohmann::json target={{"sessionId","A"},{"sessionGeneration","9007199254740993"},{"slotId",0},{"bindingGeneration","12"},{"lifecycleGeneration","7"}};
    nlohmann::json row={{"target",target},{"enabled",false},{"effective",false},{"visible",true},
        {"toolbar",{{"x",572},{"y",308},{"width",56},{"height",104}}}};
    nlohmann::json frame={{"type","frame"},{"rows",nlohmann::json::array({row})}};
    // Dummy secrets only. The banner must live independently of fading toolbars.
    frame["pairing"]={
        {"bounds",{{"x",280},{"y",12},{"width",720},{"height",72}}},
        {"entries",nlohmann::json::array({{{"label","WebCast"},{"code","AB12"},{"status",""}},{{"label","AirPlay #1"},{"code","1234"},{"status",""}}})}
    };
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('#pairing .code-value').length")==2;},"persistent pairing banner exists before any pointer reveal");
    check(script(L"document.querySelector('#pairing').style.left")=="280px","pairing banner is centered in supplied viewport bounds");
    check(script(L"document.querySelector('#pairing .code-value').textContent")=="AB12","actual host code is rendered as text");
    auto bannerOnly=frame;bannerOnly["rows"]=nlohmann::json::array();
    bannerOnly["pairing"]["entries"][0]["code"]="CD34";
    bannerOnly["pairing"]["entries"][1]={{"label","AirPlay"},{"code",""},{"status","waiting"}};
    view->PostWebMessageAsJson(wide(bannerOnly.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#pairing .code-value').textContent")=="CD34";},"new valid code replaces old code with no cast rows");
    check(script(L"document.querySelector('#pairing').textContent.includes('1234')")==false,"consumed AirPlay code is removed, not retained as current");
    bannerOnly["pairing"]["entries"][0]["code"]="<img src=x onerror=alert(1)>";
    view->PostWebMessageAsJson(wide(bannerOnly.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#pairing .code-value').textContent")=="<img src=x onerror=alert(1)>";},"untrusted text is never HTML");
    check(script(L"document.querySelectorAll('#pairing img').length")==0,"pairing display cannot inject an element");
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('button').length")==2;},"first two real DOM controls");
    check(script(L"(()=>{const n=document.querySelector('nav');return [n.style.left,n.style.top,getComputedStyle(n).flexDirection]})()")
        ==nlohmann::json::array({"572px","308px","column"}),"production page right-center vertical placement");
    script(L"(()=>{const b=document.querySelector('button');b.dispatchEvent(new PointerEvent('pointerdown',{pointerType:'touch',bubbles:true}));b.dispatchEvent(new PointerEvent('pointerup',{pointerType:'touch',bubbles:true}));})()");
    check(commands.empty(),"touch reveal/press alone never sends audio or stop");
    script(L"document.querySelector('button').click()");
    wait([&]{return commands.size()==1;},"click produces one fenced desired-state command");
    check(commands[0].enabled&&commands[0].target.session.generation==9007199254740993ULL,"exact 64-bit target and explicit enable survive browser bridge");
    check(script(L"document.querySelector('button').getAttribute('aria-pressed')")=="false","UI does not optimistically claim backend audio state");
    script(L"document.querySelector('button').click()");check(commands.size()==1,"pending action disables repeat click");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[0].requestId},{"accepted",true}}.dump()).c_str());
    row["enabled"]=true;row["effective"]=true;frame["rows"][0]=row;view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('button').getAttribute('aria-pressed')")=="true";},"backend state updates icon");
    script(L"document.querySelectorAll('button')[1].click()");wait([&]{return commands.size()==2;},"stop click bridge");
    check(commands[1].action==nearcast::presentation::PresentationControlAction::StopCasting,"stop is a per-session action, not global close");
    auto previewRow=row;previewRow["target"]["sessionId"]="B";previewRow["target"]["slotId"]=1;
    previewRow["toolbar"]["x"]=1212;previewRow["enabled"]=false;previewRow["effective"]=false;
    frame["rows"].push_back(previewRow);view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('button').length")==4;},"two toolbars coexist in one real WebView");
    // Capture actual production HTML styling; the native video is intentionally
    // absent in this DOM fixture. The PNG is visual evidence, not hardware proof.
    ShowWindow(hwnd,SW_SHOWNOACTIVATE);UpdateWindow(hwnd);
    BOOL webVisible=FALSE;controller->get_IsVisible(&webVisible);
    std::cout<<"preview parentVisible="<<IsWindowVisible(hwnd)<<" controllerVisible="<<webVisible<<std::endl;
    controller->put_IsVisible(TRUE);
    ComPtr<IStream> image;check(SUCCEEDED(CreateStreamOnHGlobal(nullptr,TRUE,&image)),"preview stream");
    bool captured=false;HRESULT captureResult=E_FAIL;
    const auto requestCapture=view->CapturePreview(COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_PNG,image.Get(),Callback<ICoreWebView2CapturePreviewCompletedHandler>(
        [&](HRESULT h)->HRESULT{captureResult=h;captured=true;return S_OK;}).Get());
    if(FAILED(requestCapture)){std::cerr<<"CapturePreview request HRESULT="<<std::hex<<requestCapture<<'\n';}
    check(SUCCEEDED(requestCapture),"CapturePreview request accepted");
    wait([&]{return captured;},"real WebView preview");check(SUCCEEDED(captureResult),"preview capture succeeds");
    HGLOBAL data=nullptr;GetHGlobalFromStream(image.Get(),&data);STATSTG stat{};image->Stat(&stat,STATFLAG_NONAME);
    auto* pixels=GlobalLock(data);std::ofstream preview("presentation-controls-preview.png",std::ios::binary);preview.write(static_cast<const char*>(pixels),static_cast<std::streamsize>(stat.cbSize.QuadPart));preview.close();GlobalUnlock(data);
    frame["rows"].erase(1);
    row["target"]["bindingGeneration"]="13";row["visible"]=false;frame["rows"][0]=row;
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('button:disabled').length")==0;},"new binding does not inherit pending command");
    check(script(L"document.querySelector('nav').classList.contains('visible')")==false,"replacement is hidden until its own reveal");
    frame["rows"]=nlohmann::json::array();view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('button').length")==0;},"withdrawal removes old controls");
    check(script(L"document.querySelector('#pairing .code-value').textContent")=="AB12","source withdrawal cannot hide the next-source code");
    auto offline=frame;offline["pairing"]["entries"]=nlohmann::json::array();view->PostWebMessageAsJson(wide(offline.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('#pairing .code-value').length")==0;},"offline frame immediately clears stale code text");
    // Keep a real detached node reference, as queued browser events can outlive
    // a binding. A late ack must not make it actionable or affect its peer.
    row["visible"]=true;frame["rows"]=nlohmann::json::array({row,previewRow});
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('button').length")==4;},"restore two live bindings");
    script(L"window.withdrawnControl=document.querySelector('nav');window.withdrawnButton=withdrawnControl.querySelector('.stop')");
    frame["rows"]=nlohmann::json::array({previewRow});
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('button').length")==2;},"withdraw A while B survives");
    const auto commandCount=commands.size(),holdCount=holds.size();
    script(L"withdrawnButton.click();withdrawnControl.dispatchEvent(new FocusEvent('focusin',{bubbles:true}))");
    script(L"true");
    check(commands.size()==commandCount&&holds.size()==holdCount,"detached withdrawn controls cannot send actions or holds");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[1].requestId},{"accepted",true}}.dump()).c_str());
    script(L"true");
    check(script(L"document.querySelectorAll('button').length")==2,"late acknowledgement cannot resurrect withdrawn controls");
    script(L"document.querySelector('button').click()");
    wait([&]{return commands.size()==commandCount+1;},"surviving view remains interactive after peer withdrawal");
    check(commands.back().target.session.id=="B","surviving action keeps its exact peer binding");
    controller->Close();view.Reset();controller.Reset();env.Reset();DestroyWindow(hwnd);FreeLibrary(loader);CoUninitialize();
    std::cout<<"Real production WebView DOM touch/click, acknowledgement and binding lifecycle passed\n";
}
void embeddedHost(bool windowClose){
    using namespace nearcast::media::gstreamer;using namespace nearcast::media::gstreamer::presentation;
    PresentationControlsHost host;const bool started=host.Start(false);check(started,host.Error().c_str());
    const auto window=host.VideoWindowHandle();check(IsWindow(reinterpret_cast<HWND>(window)),"product host exposes real borrowed video HWND");
    nearcast::presentation::PresentationControlTarget a{{"host-A",1},0,1,1},b{{"host-B",1},1,1,1};
    ControlsFrame input{1280,720,{{a,{0,0,0,640,720},true,true},{b,{1,640,0,640,720},false,false}}};
    input.pairing={{"WebCast","AB12",""}};
    ControlsFrame waiting;waiting.pairing=input.pairing;host.Update(waiting);
    const HWND parent=GetParent(reinterpret_cast<HWND>(window));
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
    const HWND overlay=FindWindowExW(parent,nullptr,L"NearCastUnifiedPresentationHost",L"NearCast presentation controls");
    check(overlay!=nullptr,"one shared native controls surface exists");
    const HWND chrome=GetWindow(overlay,GW_CHILD);
    check(chrome&&(GetWindowLongPtrW(chrome,GWL_STYLE)&WS_VISIBLE),"production host must explicitly make its WebView controller visible");
    const auto hasPoint=[&](int x,int y){HRGN r=CreateRectRgn(0,0,0,0);GetWindowRgn(overlay,r);const bool inside=PtInRegion(r,x,y);DeleteObject(r);return inside;};
    wait([&]{return hasPoint(bannerHit.x,bannerHit.y);},"persistent code banner is included in the real native WebView clip region");
    host.Update(input);
    SendMessageW(parent,WM_TIMER,1,0); // Apply the queued frame before the synthetic click.
    check(!hasPoint(bHit.x,bHit.y),"hidden controls are not native hit targets");
    SendMessageW(reinterpret_cast<HWND>(window),WM_LBUTTONDOWN,0,MAKELPARAM(bTouch.x,bTouch.y));
    wait([&]{return hasPoint(bHit.x,bHit.y);},"native video single click reveals B toolbar");
    check(!hasPoint(aHit.x,aHit.y)&&host.TakeCommands().empty(),"first native reveal never activates a control or another view");
    wait([&]{return !hasPoint(bHit.x,bHit.y);},"idle fade finishes and restores video hit testing");
    check(hasPoint(bannerHit.x,bannerHit.y),"idle toolbar fade cannot hide the top-center current code");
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
    check((GetWindowLongPtrW(parent,GWL_STYLE)&WS_CAPTION)!=0,"host restores framed window");
    SendMessageW(reinterpret_cast<HWND>(window),WM_LBUTTONDOWN,0,MAKELPARAM(bTouch.x,bTouch.y));
    wait([&]{return hasPoint(bHit.x,bHit.y);},"reveal live peer before shutdown");
    if(windowClose){
        SendMessageW(parent,WM_CLOSE,0,0);
        check(host.CloseRequested(),"native close requests coordinated media teardown");
    }else{
        host.BeginShutdown();
        check(!host.CloseRequested(),"planned shutdown does not invent an operator close");
    }
    check(!hasPoint(bHit.x,bHit.y),"shutdown must remove native controls before blocking media teardown");
    check(!hasPoint(bannerHit.x,bannerHit.y),"shutdown clears the code banner native region before teardown");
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
}
int main(int argc,char** argv){try{
    const std::string mode=argc>1?argv[1]:"";
    if(mode!="--host-only")pageBehavior();
    if(mode!="--page-only"){embeddedHost(true);embeddedHost(false);}
    return 0;
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
