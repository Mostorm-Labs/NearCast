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
    HWND hwnd=CreateWindowExW(0,L"STATIC",L"NearCast controls test",WS_POPUP,0,0,1280,720,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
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
    std::vector<PresentationWindowAction> windowCommands;
    check(SUCCEEDED(create(nullptr,profile.c_str(),nullptr,Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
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
    frame["window"]={{"visible",true},{"maximized",false},{"fullscreen",false},
        {"bounds",{{"x",0},{"y",0},{"width",1280},{"height",56}}}};
    // Dummy secrets only. The banner must live independently of fading toolbars.
    frame["pairing"]={
        {"bounds",{{"x",280},{"y",68},{"width",720},{"height",68}}},
        {"entries",nlohmann::json::array({{{"label","WebCast"},{"code","AB12"},{"status",""}},{{"label","AirPlay #1"},{"code","1234"},{"status",""}}})}
    };
    check(script(L"document.querySelector('#waiting-share').hidden")==true,"idle room starts without pre-share guidance");
    auto guideFrame=frame;guideFrame["rows"]=nlohmann::json::array();
    guideFrame["waitingShare"]={{"count",1},{"compact",false},{"bounds",{{"x",16},{"y",148},{"width",1248},{"height",556}}}};
    view->PostWebMessageAsJson(wide(guideFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#waiting-share').hidden")==false;},"connected data-only peer shows the real waiting page");
    check(script(L"document.querySelectorAll('#waiting-share svg').length")==2,"waiting page embeds both Launcher vector illustrations");
    check(script(L"document.querySelector('#waiting-share h1').textContent")==u8"请在你的设备上选择要分享的内容","Launcher selection instruction is preserved");
    check(script(L"document.querySelectorAll('.toolbar').length")==0,"guide alone exposes no fabricated route controls");
    guideFrame["waitingShare"]["count"]=2;guideFrame["waitingShare"]["compact"]=true;guideFrame["rows"]=frame["rows"];
    view->PostWebMessageAsJson(wide(guideFrame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#waiting-share').classList.contains('compact')")==true;},"pending second source uses compact guidance beside existing media");
    check(script(L"document.querySelector('#waiting-share .waiting-label').textContent")==u8"等待投屏 · 2 台设备","multiple pending peers share one bounded guide");
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#waiting-share').hidden")==true;},"media/leave update clears waiting artwork");
    wait([&]{return script(L"document.querySelector('#window-toolbar').classList.contains('visible')")==true;},"real transparent title controls are revealed by host state");
    check(script(L"getComputedStyle(document.querySelector('#window-toolbar')).backgroundColor")=="rgba(0, 0, 0, 0)","top bar has no opaque background");
    script(L"(()=>{const b=document.querySelector('#window-minimize');b.dispatchEvent(new PointerEvent('pointerdown',{pointerType:'touch',bubbles:true}));b.dispatchEvent(new PointerEvent('pointerup',{pointerType:'touch',bubbles:true}));})()");
    check(windowCommands.empty()&&commands.empty(),"touch press/release cannot duplicate window or route actions");
    script(L"document.querySelector('#window-minimize').click();document.querySelector('#window-maximize').click();document.querySelector('#window-close').click()");
    wait([&]{return windowCommands.size()==3;},"three window buttons use the real WebView bridge");
    check(windowCommands[0]==PresentationWindowAction::Minimize&&windowCommands[1]==PresentationWindowAction::ToggleMaximize&&windowCommands[2]==PresentationWindowAction::Hide&&commands.empty(),"window actions cannot become media stop commands");
    auto faded=frame;faded["window"]["visible"]=false;faded["window"]["maximized"]=true;
    view->PostWebMessageAsJson(wide(faded.dump()).c_str());
    wait([&]{return script(L"document.querySelector('#window-toolbar').inert")==true;},"hidden title controls leave keyboard and pointer interaction");
    script(L"document.querySelector('#window-close').click()");check(windowCommands.size()==3,"late hidden title click is inert");
    check(script(L"document.querySelector('#window-maximize').getAttribute('aria-label')")=="还原","maximize label follows confirmed native state");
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
    wait([&]{return script(L"document.querySelectorAll('.toolbar button').length")==2;},"first two real DOM controls");
    check(script(L"(()=>{const n=document.querySelector('nav');return [n.style.left,n.style.top,getComputedStyle(n).flexDirection]})()")
        ==nlohmann::json::array({"572px","308px","column"}),"production page right-center vertical placement");
    script(L"(()=>{const b=document.querySelector('.toolbar button');b.dispatchEvent(new PointerEvent('pointerdown',{pointerType:'touch',bubbles:true}));b.dispatchEvent(new PointerEvent('pointerup',{pointerType:'touch',bubbles:true}));})()");
    check(commands.empty(),"touch reveal/press alone never sends audio or stop");
    script(L"document.querySelector('.toolbar button').click()");
    wait([&]{return commands.size()==1;},"click produces one fenced desired-state command");
    check(commands[0].enabled&&commands[0].target.session.generation==9007199254740993ULL,"exact 64-bit target and explicit enable survive browser bridge");
    check(script(L"document.querySelector('.toolbar button').getAttribute('aria-pressed')")=="false","UI does not optimistically claim backend audio state");
    script(L"document.querySelector('.toolbar button').click()");check(commands.size()==1,"pending action disables repeat click");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[0].requestId},{"accepted",true}}.dump()).c_str());
    row["enabled"]=true;row["effective"]=true;frame["rows"][0]=row;view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelector('.toolbar button').getAttribute('aria-pressed')")=="true";},"backend state updates icon");
    script(L"document.querySelectorAll('.toolbar button')[1].click()");wait([&]{return commands.size()==2;},"stop click bridge");
    check(commands[1].action==nearcast::presentation::PresentationControlAction::StopCasting,"stop is a per-session action, not global close");
    auto previewRow=row;previewRow["target"]["sessionId"]="B";previewRow["target"]["slotId"]=1;
    previewRow["toolbar"]["x"]=1212;previewRow["enabled"]=false;previewRow["effective"]=false;
    frame["rows"].push_back(previewRow);view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('.toolbar button').length")==4;},"two toolbars coexist in one real WebView");
    auto previewFrame=frame;
    previewFrame["waitingShare"]={{"count",1},{"compact",true},{"bounds",{{"x",844},{"y",464},{"width",420},{"height",240}}}};
    for(auto& entry:previewFrame["pairing"]["entries"]){entry["code"]="";entry["status"]=u8"界面预览";}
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
    auto waitingPreview=previewFrame;waitingPreview["rows"]=nlohmann::json::array();
    waitingPreview["waitingShare"]={{"count",1},{"compact",false},{"bounds",{{"x",16},{"y",148},{"width",1248},{"height",556}}}};
    view->PostWebMessageAsJson(wide(waitingPreview.dump()).c_str());
    wait([&]{return script(L"!document.querySelector('#waiting-share').hidden&&!document.querySelector('#waiting-share').classList.contains('compact')")==true;},"full waiting preview ready without live codes");
    script(L"document.querySelectorAll('.synthetic-source').forEach(n=>n.hidden=true)");
    capture("webcast-waiting-preview.png");
    frame["rows"].erase(1);
    row["target"]["bindingGeneration"]="13";row["visible"]=false;frame["rows"][0]=row;
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('.toolbar button:disabled').length")==0;},"new binding does not inherit pending command");
    check(script(L"document.querySelector('nav').classList.contains('visible')")==false,"replacement is hidden until its own reveal");
    frame["rows"]=nlohmann::json::array();view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('.toolbar button').length")==0;},"withdrawal removes old controls");
    check(script(L"document.querySelector('#pairing .code-value').textContent")=="AB12","source withdrawal cannot hide the next-source code");
    auto offline=frame;offline["pairing"]["entries"]=nlohmann::json::array();view->PostWebMessageAsJson(wide(offline.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('#pairing .code-value').length")==0;},"offline frame immediately clears stale code text");
    // Keep a real detached node reference, as queued browser events can outlive
    // a binding. A late ack must not make it actionable or affect its peer.
    row["visible"]=true;frame["rows"]=nlohmann::json::array({row,previewRow});
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('.toolbar button').length")==4;},"restore two live bindings");
    script(L"window.withdrawnControl=document.querySelector('nav');window.withdrawnButton=withdrawnControl.querySelector('.stop')");
    frame["rows"]=nlohmann::json::array({previewRow});
    view->PostWebMessageAsJson(wide(frame.dump()).c_str());
    wait([&]{return script(L"document.querySelectorAll('.toolbar button').length")==2;},"withdraw A while B survives");
    const auto commandCount=commands.size(),holdCount=holds.size();
    script(L"withdrawnButton.click();withdrawnControl.dispatchEvent(new FocusEvent('focusin',{bubbles:true}))");
    script(L"true");
    check(commands.size()==commandCount&&holds.size()==holdCount,"detached withdrawn controls cannot send actions or holds");
    view->PostWebMessageAsJson(wide(nlohmann::json{{"type","ack"},{"requestId",commands[1].requestId},{"accepted",true}}.dump()).c_str());
    script(L"true");
    check(script(L"document.querySelectorAll('.toolbar button').length")==2,"late acknowledgement cannot resurrect withdrawn controls");
    script(L"document.querySelector('.toolbar button').click()");
    wait([&]{return commands.size()==commandCount+1;},"surviving view remains interactive after peer withdrawal");
    check(commands.back().target.session.id=="B","surviving action keeps its exact peer binding");
    controller->Close();view.Reset();controller.Reset();env.Reset();DestroyWindow(hwnd);FreeLibrary(loader);CoUninitialize();
    std::cout<<"Real production WebView DOM touch/click, acknowledgement and binding lifecycle passed\n";
}
void backgroundHost(){
    PresentationControlsHost host;check(host.Start(),host.Error().c_str());
    const HWND video=reinterpret_cast<HWND>(host.VideoWindowHandle()),parent=GetParent(video);
    std::cout<<"startup visible="<<host.WindowState().visible<<" style=0x"<<std::hex<<GetWindowLongPtrW(parent,GWL_STYLE)<<std::dec<<std::endl;
    check(!host.WindowState().visible&&!(GetWindowLongPtrW(parent,GWL_STYLE)&WS_CAPTION),"startup is hidden and borderless");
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
    wait([&]{return host.WindowState().visible;},"an incoming password request is visible before media admission");
    nearcast::presentation::PresentationControlTarget a{{"A",1},0,1,1},b{{"B",1},1,1,1};
    frame.incomingRequests.clear();frame.regions={{a,{0,0,0,1280,720},false,false}};host.Update(frame);
    SendMessageW(parent,WM_TIMER,1,0);SendMessageW(parent,WM_CLOSE,0,0);
    check(!host.WindowState().visible&&!host.CloseRequested()&&IsWindow(video),"close hides without sealing media or receiving");
    host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);check(!host.WindowState().visible,"same cast cannot reopen a manually hidden window");
    frame.regions.push_back({b,{1,640,0,640,720},false,false});host.Update(frame);
    SendMessageW(parent,WM_CLOSE,0,0);host.Update(frame);SendMessageW(parent,WM_TIMER,1,0);
    check(!host.WindowState().visible,"close consumes a concurrently queued admission instead of reopening on its delayed update");
    frame.regions.back().target.session.generation++;host.Update(frame);
    wait([&]{return host.WindowState().visible;},"a newly joined cast can reopen the hidden window");
    SendMessageW(parent,WM_SYSCOMMAND,SC_MINIMIZE,0);check(host.WindowState().minimized,"native minimize preserves the receiving window");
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
    waiting.waitingShares={"native-peer-1"};host.Update(waiting);
    const auto guideHit=center(WebCastWaitingRect(false,waiting.pairing.size(),client.right,client.bottom,dpi));
    wait([&]{return hasPoint(guideHit.x,guideHit.y);},"waiting artwork participates in the actual native WebView clip region");
    waiting.waitingShares.clear();host.Update(waiting);
    wait([&]{return !hasPoint(guideHit.x,guideHit.y);},"disconnect removes artwork from native clipping");
    wait([&]{return hasPoint(bannerHit.x,bannerHit.y);},"persistent code banner is included in the real native WebView clip region");
    host.Update(input);
    SendMessageW(parent,WM_TIMER,1,0); // Apply the queued frame before the synthetic click.
    check(!hasPoint(bHit.x,bHit.y),"hidden controls are not native hit targets");
    const POINT topHit{client.right-static_cast<LONG>(28*dpi/96),static_cast<LONG>(28*dpi/96)};
    check(!hasPoint(topHit.x,topHit.y),"faded window toolbar is not a native hit target");
    SendMessageW(reinterpret_cast<HWND>(window),WM_LBUTTONDOWN,0,MAKELPARAM(bTouch.x,bTouch.y));
    wait([&]{return hasPoint(bHit.x,bHit.y);},"native video single click reveals B toolbar");
    check(hasPoint(topHit.x,topHit.y),"same native reveal enables transparent window controls");
    check(!hasPoint(aHit.x,aHit.y)&&host.TakeCommands().empty(),"first native reveal never activates a control or another view");
    wait([&]{return !hasPoint(bHit.x,bHit.y);},"idle fade finishes and restores video hit testing");
    wait([&]{return !hasPoint(topHit.x,topHit.y);},"window toolbar independently releases native hit testing after its own fade");
    if(!hasPoint(bannerHit.x,bannerHit.y)){
        RECT current{};GetClientRect(parent,&current);const auto currentDpi=GetDpiForWindow(parent);
        const auto currentBanner=PairingBannerRect(input.pairing.size(),current.right,current.bottom,currentDpi);
        const auto point=center(currentBanner);HRGN r=CreateRectRgn(0,0,0,0);RECT box{};GetWindowRgn(overlay,r);GetRgnBox(r,&box);DeleteObject(r);
        std::cout<<"banner diagnostic captured="<<client.right<<'x'<<client.bottom<<" dpi="<<dpi<<" point="<<bannerHit.x<<','<<bannerHit.y
            <<" current="<<current.right<<'x'<<current.bottom<<" dpi="<<currentDpi<<" newPoint="<<point.x<<','<<point.y<<" newHit="<<hasPoint(point.x,point.y)
            <<" region="<<box.left<<','<<box.top<<','<<box.right<<','<<box.bottom<<std::endl;
    }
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
    if(mode!="--page-only"){backgroundHost();embeddedHost(true);embeddedHost(false);}
    return 0;
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
