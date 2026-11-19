#define NOMINMAX
#include "ui/PresentationControlsHost.h"
#include "ui/AirPlayPasswordToast.h"
#include "native_monitor_pixel_probe.h"
#include "presentation_controls_native_fixture.h"
#include <dwmapi.h>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace nearcast::ui;
void check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
template<class F> void wait(F predicate,const char* message,unsigned timeout=6000){
 const auto deadline=GetTickCount64()+timeout;
 do {if(predicate())return;MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}Sleep(16);}while(GetTickCount64()<deadline);
 throw std::runtime_error(message);
}
void selfCaptureGuard(bool guarded){
    SetEnvironmentVariableW(L"NEARCAST_SELF_CAPTURE_GUARD",guarded?L"1":L"0");
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    const auto previousDpi=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto backingBrush=CreateSolidBrush(RGB(12,48,80));WNDCLASSW backingClass{};backingClass.lpfnWndProc=DefWindowProcW;backingClass.hInstance=GetModuleHandleW(nullptr);backingClass.lpszClassName=L"NearCastCaptureProbeBacking";backingClass.hbrBackground=backingBrush;RegisterClassW(&backingClass);
    const auto backing=CreateWindowExW(WS_EX_TOPMOST,backingClass.lpszClassName,L"Synthetic capture backing",WS_POPUP|WS_VISIBLE,80,80,1040,740,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    check(backing!=nullptr,"self-capture fixture backing");
    UpdateWindow(backing);
    PresentationControlsHost host;const auto started=host.Start(false);if(!started)throw std::runtime_error("capture fixture host: "+host.Error());
    const auto video=reinterpret_cast<HWND>(host.VideoWindowHandle()),parent=GetParent(video);
    const auto bounds=nearcast::test::PresentationFixtureBounds(parent,1000,700);
    SetWindowPos(backing,HWND_TOPMOST,bounds.left-8,bounds.top-8,bounds.right-bounds.left+16,bounds.bottom-bounds.top+16,SWP_NOACTIVATE);
    SetWindowPos(parent,HWND_TOPMOST,bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top,SWP_NOACTIVATE);
    ControlsFrame frame;frame.regions={{{{"capture-guard",1},0,1,1},{0,0,0,1280,720},false,false}};host.Update(frame);check(host.RaiseWindow(),"capture guard fixture raised");
    SetWindowPos(parent,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    RECT client{};GetClientRect(parent,&client);PresentationControls projection;projection.Update(frame,client.right,client.bottom,GetDpiForWindow(parent),0);
    const auto button=SourceControlButtonRect(projection.Rows(0).at(0),0);
    SendMessageW(video,WM_MOUSEMOVE,0,MAKELPARAM(client.right/2,client.bottom/2));
    const auto fill=[](HWND window,COLORREF color){RECT rect{};GetClientRect(window,&rect);const auto dc=GetDC(window);const auto brush=CreateSolidBrush(color);FillRect(dc,&rect,brush);DeleteObject(brush);ReleaseDC(window,dc);};
    COLORREF sourceColor=RGB(64,96,128);
    const auto refresh=[&]{fill(backing,RGB(12,48,80));fill(video,sourceColor);DwmFlush();};
    refresh();POINT sample{static_cast<LONG>(button.x+button.width*.16),static_cast<LONG>(button.y+button.height*.5)};ClientToScreen(parent,&sample);
    {
        nearcast::test::NativeMonitorPixelProbe capture(parent);COLORREF captured=CLR_INVALID;
        // GPU/capture initialization can outlive the source-controls lease on
        // a cold profile. Keep this fixture's chrome revealed while sampling.
        unsigned revealPulse=0;
        try {wait([&]{SendMessageW(video,WM_MOUSEMOVE,0,MAKELPARAM(client.right/2+(++revealPulse%11),client.bottom/2));refresh();const auto value=capture.Sample(parent,sample);if(!value)return false;captured=*value;const auto red=GetRValue(captured);return guarded?std::abs(int(red)-12)<=2:std::abs(int(red)-46)<=4;},
            guarded?"same-monitor capture excludes receiver chrome and reveals the fixture behind it":"ordinary mode keeps receiver chrome available to monitor capture",4000);}
        catch(...){std::cout<<"guard="<<guarded<<" captured="<<int(GetRValue(captured))<<','<<int(GetGValue(captured))<<','<<int(GetBValue(captured))<<std::endl;throw;}
        const auto initial=captured;
        // Feed only this owned fixture pixel back as the next uniform source.
        // This recreates same-screen recapture without copying other pixels.
        if(!guarded){
            for(unsigned turn=0;turn<80;++turn){
                sourceColor=captured;SendMessageW(video,WM_MOUSEMOVE,0,MAKELPARAM(client.right/2+turn+1,client.bottom/2));
                bool got=false;wait([&]{refresh();const auto next=capture.Sample(parent,sample);if(!next)return false;captured=*next;got=true;return true;},"same-screen feedback produces its next frame",2000);
                check(got,"same-screen feedback sample is available");Sleep(25);
            }
            std::cout<<"ordinary feedback initial="<<int(GetRValue(initial))<<" final="<<int(GetRValue(captured))<<std::endl;
            check(std::abs(int(GetRValue(captured))-44)<=4,"matte source controls remain bounded during same-screen feedback");
        }else{
            sourceColor=captured;wait([&]{refresh();const auto next=capture.Sample(parent,sample);if(!next)return false;captured=*next;return std::abs(int(GetRValue(captured))-12)<=2;},"guarded feedback remains the source behind the receiver",2000);
        }
        std::cout<<"same-monitor feedback guard="<<guarded<<" initial="<<int(GetRValue(initial))<<" final="<<int(GetRValue(captured))<<std::endl;
    }
    AirPlayPasswordToast desktopToast,webcastToast(true),fingerprintToast(true,true);
    desktopToast.Update(parent,true,{{"AirPlay fixture","1234",""}});
    webcastToast.Update(parent,true,{{"WebCast fixture","TEST",""}});
    fingerprintToast.Update(parent,true,{{"NearHub Cast device fingerprint fixture",std::string(64,'a'),""}});
    check(desktopToast.Visible()&&webcastToast.Visible()&&fingerprintToast.Visible(),"capture guard preserves independent desktop prompts on the physical display");
    struct AffinityState {bool guarded;unsigned tested=0,hostSurfaces=0;bool valid=true;std::set<std::wstring> popups;} affinity{guarded};
    EnumWindows(+[](HWND window,LPARAM data)->BOOL{
        auto& result=*reinterpret_cast<AffinityState*>(data);DWORD process=0;GetWindowThreadProcessId(window,&process);if(process!=GetCurrentProcessId())return TRUE;
        wchar_t name[96]{};GetClassNameW(window,name,96);const std::wstring type(name);
        if(type!=L"NearCastUnifiedPresentationHost"&&type!=L"NearCastChromeMaterialBackdrop"&&type!=L"NearCastChromeMaterialBlurBand"&&type!=L"NearCastAirPlayPasswordToast"&&type!=L"NearCastWebCastCodeToast"&&type!=L"NearCastTrustFingerprintToast")return TRUE;
        if(type==L"NearCastUnifiedPresentationHost")++result.hostSurfaces;
        if(type==L"NearCastAirPlayPasswordToast"||type==L"NearCastWebCastCodeToast"||type==L"NearCastTrustFingerprintToast")result.popups.insert(type);
        DWORD value=0;const bool known=GetWindowDisplayAffinity(window,&value)!=FALSE;
        if(known){++result.tested;result.valid=result.valid&&(value==(result.guarded?0x11U:0U));}
        else if(GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_LAYERED)result.valid=false;
        return TRUE;},reinterpret_cast<LPARAM>(&affinity));
    std::cout<<"capture affinity guard="<<guarded<<" windows="<<affinity.tested<<" valid="<<affinity.valid<<std::endl;
    check(affinity.valid&&affinity.hostSurfaces==2&&affinity.popups.size()==3,"capture policy covers both host surfaces and all three independent popup types");
    fingerprintToast.Stop();webcastToast.Stop();desktopToast.Stop();
    host.Stop();DestroyWindow(backing);UnregisterClassW(backingClass.lpszClassName,backingClass.hInstance);DeleteObject(backingBrush);SetThreadDpiAwarenessContext(previousDpi);winrt::uninit_apartment();
}
int main(int argc,char** argv){try{
 const auto profile=std::filesystem::temp_directory_path()/(L"nearcast-capture-probe-"+std::to_wstring(GetCurrentProcessId()));
 SetEnvironmentVariableW(L"NEARCAST_WEBVIEW_PROFILE_ROOT",profile.c_str());
 selfCaptureGuard(argc>1&&std::string(argv[1])=="--guard");return 0;
}catch(const winrt::hresult_error& e){std::cerr<<"FAIL: capture HRESULT="<<std::hex<<static_cast<std::uint32_t>(e.code().value)<<'\n';return 1;}
catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
