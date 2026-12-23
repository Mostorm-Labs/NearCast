#include "ui/PresentationControlsHost.h"
#include "ui/PresentationControlsPage.h"
#include "ui/SelfCaptureGuard.h"
#include "ui/AirPlayPasswordToast.h"
#include "ui/TouchMouseHalo.h"
#include "ui/NativeChromeBackdrop.h"
#include "WindowIconTheme.h"
#include <windows.h>
#include <dwmapi.h>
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
#include <cstdio>

using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Callback;
namespace nearcast::ui {
namespace {
constexpr UINT updateMessage=WM_APP+101,stopMessage=WM_APP+102,ackMessage=WM_APP+103,shutdownMessage=WM_APP+104;
constexpr UINT raiseMessage=WM_APP+106;
constexpr UINT showWebCastCodeMessage=WM_APP+107;
constexpr UINT showTrustFingerprintMessage=WM_APP+108;
constexpr UINT touchbackSetMessage=WM_APP+109;
constexpr UINT topBarOptionsMessage=WM_APP+110;
constexpr UINT_PTR refreshTimerId=1;
enum TopBarOptionFlag : LPARAM {
    topBarLayout=1,topBarDebug=2,topBarMinimize=4,topBarMaximize=8,topBarCastCode=16,topBarBackground=32
};
constexpr std::uint64_t chromeIdleMs=4000,authIdleMs=8000;
bool ShowLayoutSelector(const PresentationTopBarOptions& options,const ControlsFrame& frame){
    return options.showLayout&&frame.supportsMeeting&&frame.presentationCapacity>=2;
}
bool ShowAutoTouchback(const ControlsFrame& frame){
    return frame.supportsMeeting&&frame.meeting.enabled&&frame.touchbackMasterEnabled;
}
std::uint64_t TouchClockFrequency(){
    static const auto value=[]()->std::uint64_t{LARGE_INTEGER frequency{};return QueryPerformanceFrequency(&frequency)&&frequency.QuadPart>0?std::uint64_t(frequency.QuadPart):0;}();return value;
}
std::uint64_t TouchClockNowUs(){
    LARGE_INTEGER now{};if(!QueryPerformanceCounter(&now)||now.QuadPart<=0)return 0;
    return PresentationTouchSampleTimeUs(now.QuadPart,now.QuadPart,TouchClockFrequency()).value_or(0);
}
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
    HWND overlay=nullptr,dragSurface=nullptr,chromeDragSurface=nullptr,sourceSurface=nullptr,toastSurface=nullptr;
    std::optional<nearcast::presentation::MeetingView> lastView;
    std::uint64_t viewToastUntil=0;
    FocusAdmissionNotice admissionNotice;
    HRGN sourceHitRegion=nullptr;
    bool meetingMenuOpen=false,layoutMenuOpen=false,startupFullscreen=false;
    bool touchbackHelpOpen=false;
    PresentationTopBarOptions topBar;
    std::atomic<std::optional<UiLanguage>> languageOverride{std::nullopt};
    unsigned captionLeftButtons=0,captionRightButtons=0;
    std::string settingsSection="input";
    std::optional<nearcast::presentation::PresentationControlTarget> lastTapTarget;
    std::optional<nearcast::presentation::MeetingSidebar> lastTapSide;
    std::string lastSideSettingsRevision;
    ControlRect lastTapArea{};
    std::uint64_t lastTapTime=0,lastTapRevision=0,gestureRequest=0;
    POINT lastTapPoint{},touchOrigin{};UINT32 sourcePointer=0;bool sourceMoved=false;
    PresentationTouchbackInput touchbackInput;
    TouchMouseHalo gestureHalo;
    std::optional<nearcast::presentation::PresentationControlTarget> pendingTouchbackTarget;
    bool pendingTouchbackTargetEnabled=false;
    std::size_t pendingTouchbackContacts=32;
    axent::input::Limits pendingTouchbackLimits;
    TouchbackInputMode pendingTouchbackMode=TouchbackInputMode::Native;
    TouchMouseSettings pendingGestureSettings;
    std::vector<PresentationTouchbackRequest> touchbackRequests;
    struct InputNoticeState {
        std::string signature;
        bool wanted=false,active=false;
        bool wasEffective=false;
        std::uint64_t activation=0;
        std::uint64_t announcedActivation=0;
    };
    std::map<std::string,InputNoticeState> inputNotices;
    std::map<std::string,std::pair<std::string,std::uint64_t>> inputFlashes;
    PresentationInputNotice inputNotice;
    std::uint64_t inputNoticeUntil=0;
    std::uint64_t inputNoticeActivation=0;
    bool inputDisconnectHeld=false;
    HRGN appliedHitRegion=nullptr;
    ComPtr<ICoreWebView2Environment> environment;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> webview;
    HMODULE loader=nullptr;
    PresentationControls model;
    ControlsFrame frame;
    std::deque<PresentationControlCommand> commands;
    struct Acknowledgement {
        std::string id;
        bool accepted;
        std::string noticeText;
    };
    std::vector<Acknowledgement> acknowledgements;
    std::string lastFrame;
    std::atomic<bool> fullscreen{false};
    bool fullscreenDragRestoredWindow=false;
    bool restoredMaximized=false,chromeHeld=false,authPending=false;
    std::atomic<bool> chromeShown{false};
    std::uint64_t chromeUntil=0,authDisplayUntil=0,inputResumedAt=0;
    bool captionActive=false;
    UINT32 captionPointer=0;
    POINT captionOrigin{};
    RECT captionBounds{};
    bool captionPrepared=false;
    std::set<std::string> activity;
    // Refresh can be re-entered by native show/activation calls. Keep the
    // admission edge latched across that nested refresh; it is cleared only
    // after the source leaves the frame, so ordinary refreshes cannot raise
    // the receiver repeatedly.
    std::set<std::string> raisedAdmissions;
    std::set<std::string> suppressedAdmissions;
    enum class OperatorVisibility { Hidden, Minimized, Raised };
    OperatorVisibility operatorVisibility=OperatorVisibility::Hidden;
    std::uint64_t operatorVisibilityRevision=0;
    std::set<std::string> authActivity;
    AirPlayPasswordToast passwordToast;
    AirPlayPasswordToast webcastCodeToast{true};
    AirPlayPasswordToast trustFingerprintToast{true,true};
    ChromeBackdropWindow menuBackdrop;
    void HideChromeMaterials(){menuBackdrop.Hide();}
    std::string trustFingerprint,pendingTrustFingerprint;
    std::string pendingCodeBackend,codeBackend,displayedBackendCode,displayedCodeLabel;
    std::uint64_t webcastCodeUntil=0;
    std::uint64_t trustFingerprintUntil=0;
    POINT lastPointer{LONG_MIN,LONG_MIN};
    bool initialNavigationPending=true;
    bool refreshing=false,refreshAgain=false;
    RECT restored{};
    DWORD restoredStyle=0;

    void SyncChrome(){
        if(!overlay||!window.load())return;
        const bool ownerTopmost=(GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0;
        if(bool((GetWindowLongPtrW(overlay,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0)!=ownerTopmost)
            SetWindowPos(overlay,ownerTopmost?HWND_TOPMOST:HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOOWNERZORDER);
        RECT client{},bounds{};GetClientRect(window,&client);POINT origin{};ClientToScreen(window,&origin);GetWindowRect(overlay,&bounds);
        const bool resized=bounds.right-bounds.left!=client.right||bounds.bottom-bounds.top!=client.bottom;
        // Saved client pixels are invalid for this transparent WebView host:
        // copying them on resize produces an opaque old-viewport rectangle.
        if(resized||bounds.left!=origin.x||bounds.top!=origin.y)
            SetWindowPos(overlay,nullptr,origin.x,origin.y,client.right,client.bottom,SWP_NOZORDER|SWP_NOACTIVATE|(resized?SWP_NOCOPYBITS:0));
        RECT box{};const bool visible=!interactionClosed&&IsWindowVisible(window)&&!IsIconic(window)&&appliedHitRegion&&GetRgnBox(appliedHitRegion,&box)!=NULLREGION;
        if(bool(IsWindowVisible(overlay))!=visible){
            ShowWindow(overlay,visible?SW_SHOWNOACTIVATE:SW_HIDE);
            if(controller){if(visible)controller->put_IsVisible(TRUE);controller->NotifyParentWindowPositionChanged();}
        }
        if(!visible)HideChromeMaterials();
    }

    void Clip(HRGN region){
        if(appliedHitRegion && EqualRgn(appliedHitRegion,region)){DeleteObject(region);return;}
        const HRGN copy=CreateRectRgn(0,0,0,0);CombineRgn(copy,region,nullptr,RGN_COPY);
        if(SetWindowRgn(overlay,region,TRUE)){
            if(appliedHitRegion)DeleteObject(appliedHitRegion);appliedHitRegion=copy;
        }else{DeleteObject(region);DeleteObject(copy);}
    }

    static std::set<std::string> ActivityKeys(const ControlsFrame& value){
        std::set<std::string> result;
        for(const auto& entry:value.regions)result.insert(nlohmann::json::array({entry.target.session.id,std::to_string(entry.target.session.generation)}).dump());
        for(const auto& peer:value.waitingShares)result.insert("webcast-wait:"+peer);
        return result;
    }
    void RaiseAdmissionOnce(HWND hwnd){
        // A temporary topmost transition raises the window without making it
        // permanently topmost. Windows may still deny foreground activation.
        const bool wasTopmost=(GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0;
        const BOOL raised=SetWindowPos(hwnd,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        const BOOL restored=wasTopmost||SetWindowPos(hwnd,HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        const BOOL activated=SetForegroundWindow(hwnd);
        const bool foreground=GetAncestor(GetForegroundWindow(),GA_ROOT)==hwnd;
        std::fprintf(stderr,"[presentation] admission-raise raised=%d topmost-restored=%d activation-requested=%d foreground=%d\n",raised!=0,restored!=0,activated!=0,foreground);
    }
    void SuppressCurrentAdmissions(OperatorVisibility visibility){
        // WM_CLOSE/minimize may reenter Refresh before its snapshot/commit.
        // Keep the operator's fence separate from that older refresh's state.
        auto consumed=activity;
        {std::lock_guard<std::mutex> lock(mutex);const auto current=ActivityKeys(frame);consumed.insert(current.begin(),current.end());}
        suppressedAdmissions=std::move(consumed);
        operatorVisibility=visibility;++operatorVisibilityRevision;
    }
    void Hide(bool operatorAction=true){
        PauseTouchback();
        if(operatorAction)SuppressCurrentAdmissions(OperatorVisibility::Hidden);
        CancelCaptionDrag();
        chromeHeld=false;chromeUntil=0;
        if(const HWND hwnd=window.load())ShowWindow(hwnd,SW_HIDE);
    }
    void Raise(){
        if(interactionClosed)return;
        const HWND hwnd=window.load();if(!hwnd)return;
        operatorVisibility=OperatorVisibility::Raised;++operatorVisibilityRevision;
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
        case PresentationWindowAction::Minimize:SuppressCurrentAdmissions(OperatorVisibility::Minimized);ShowWindow(window,SW_MINIMIZE);break;
        case PresentationWindowAction::ToggleMaximize:
            if(fullscreen){Fullscreen();break;}
            ShowWindow(window,IsZoomed(window)?SW_RESTORE:SW_MAXIMIZE);break;
        case PresentationWindowAction::ToggleFullscreen:Fullscreen();break;
        case PresentationWindowAction::Hide:Hide();break;
        case PresentationWindowAction::Drag:
            {POINT point{};GetCursorPos(&point);CancelCaptionDrag();RestoreCaptionBounds(point);
            ReleaseCapture();PostMessageW(window,WM_NCLBUTTONDOWN,HTCAPTION,MAKELPARAM(point.x,point.y));}break;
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
        return std::any_of(frame.regions.begin(),frame.regions.end(),[&](const auto& r){return r.target==target&&r.geometry.visible;});
    }
    void SealInteraction(){
        std::lock_guard<std::mutex> lock(mutex);interactionClosed=true;
        touchbackInput.SetEnabled(false);
        frame={};commands.clear();touchbackRequests.clear();acknowledgements.clear();updatePending=false;
    }
    void ShutdownUi(){
        CancelCaptionDrag();chromeShown=false;
        SealInteraction();
        gestureHalo.Hide();passwordToast.Hide();webcastCodeToast.Hide();trustFingerprintToast.Hide();webcastCodeUntil=0;trustFingerprintUntil=0;trustFingerprint.clear();authActivity.clear();authPending=false;authDisplayUntil=0;
        const HWND main=window.load();if(main)KillTimer(main,1);
        model.Update({},0,0,96,GetTickCount64());lastFrame.clear();
        if(overlay)Clip(CreateRectRgn(0,0,0,0));
        if(dragSurface)ShowWindow(dragSurface,SW_HIDE);
        if(chromeDragSurface)ShowWindow(chromeDragSurface,SW_HIDE);
        if(overlay)ShowWindow(overlay,SW_HIDE);
        HideChromeMaterials();
        if(toastSurface)ShowWindow(toastSurface,SW_HIDE);
        if(sourceSurface){SetWindowRgn(sourceSurface,CreateRectRgn(0,0,0,0),TRUE);ShowWindow(sourceSurface,SW_HIDE);}
        lastTapTarget.reset();lastTapSide.reset();meetingMenuOpen=false;layoutMenuOpen=false;touchbackHelpOpen=false;admissionNotice={};
        Post({{"type","frame"},{"rows",nlohmann::json::array()}});
        if(controller)controller->put_IsVisible(FALSE);
        if(main)ShowWindow(main,SW_HIDE);
    }
    static UiLanguage ResolveLanguage(std::optional<UiLanguage> overrideLanguage)
    {
        return overrideLanguage ? *overrideLanguage : SystemUiLanguage();
    }

    void ShowInputNotice(PresentationInputNotice notice, std::uint64_t now, std::uint64_t activation = 0)
    {
        inputNotice = std::move(notice);
        inputNoticeActivation = activation;
        inputNoticeUntil = now + (activation ? 6000 : 4000);
    }

    void Refresh(bool advanceTouchGesture=false){
        if(interactionClosed||!overlay||!window.load())return;
        // ShowWindow/SetWindowRgn can dispatch native messages synchronously.
        // A nested refresh must not commit a newer auth frame and then have
        // its deadline/clip overwritten by the outer, older snapshot.
        if(refreshing){refreshAgain=true;return;}
        refreshing=true;
        struct RefreshScope {
            Impl& self;std::uint64_t visibilityRevision;
            ~RefreshScope(){
                // ShowWindow itself can deliver an operator action before the
                // outer native show commits. Reassert the newer request after
                // every older refresh has finished its native work.
                if(!self.interactionClosed&&self.operatorVisibilityRevision!=visibilityRevision){
                    if(self.operatorVisibility==OperatorVisibility::Hidden)self.Hide(false);
                    else if(self.operatorVisibility==OperatorVisibility::Minimized)ShowWindow(self.window,SW_MINIMIZE);
                    else {ShowWindow(self.window,IsIconic(self.window)?SW_RESTORE:SW_SHOW);SetForegroundWindow(self.window);}
                }
                self.refreshing=false;
                if(self.refreshAgain){self.refreshAgain=false;if(!self.interactionClosed)PostMessageW(self.window,updateMessage,0,0);}
            }
        } scope{*this,operatorVisibilityRevision};
        // The caption stays first in z-order, including while it is hidden.
        if(dragSurface&&GetWindow(window,GW_CHILD)!=dragSurface)
            SetWindowPos(dragSurface,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        if(chromeDragSurface&&GetWindow(overlay,GW_CHILD)!=chromeDragSurface&&GetWindow(overlay,GW_CHILD)!=toastSurface)
            SetWindowPos(chromeDragSurface,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        if(chromeDragSurface&&toastSurface&&GetWindow(overlay,GW_CHILD)==toastSurface&&GetWindow(toastSurface,GW_HWNDNEXT)!=chromeDragSurface)
            SetWindowPos(chromeDragSurface,toastSurface,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        RECT client{};GetClientRect(window,&client);const unsigned dpi=GetDpiForWindow(window);
        ControlsFrame latest;bool touchbackAvailable=false,touchbackEnabled=false;
        {std::lock_guard<std::mutex> lock(mutex);latest=frame;updatePending=false;
            touchbackInput.Update(latest,client.right,client.bottom,HeaderHeight(latest,dpi),dpi/96.0);
            UpdateTouchbackAvailability();
            if(advanceTouchGesture)touchbackInput.Advance(TouchClockNowUs());
            touchbackAvailable=true;touchbackEnabled=touchbackInput.Enabled();}
        UpdateGestureHalo();
        // A sink reset can raise its video parent. Restore gesture input just
        // behind the caption only when their sibling order changes.
        if(touchbackEnabled && sourceSurface && dragSurface && GetWindow(dragSurface,GW_HWNDNEXT)!=sourceSurface)
            SetWindowPos(sourceSurface,dragSurface,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        auto next=ActivityKeys(latest);
        std::set<std::string> auth(latest.incomingRequests.begin(),latest.incomingRequests.end());
        const bool newAuth=std::any_of(auth.begin(),auth.end(),[&](const auto& key){return !authActivity.count(key);});
        authActivity=std::move(auth);
        for(auto it=raisedAdmissions.begin();it!=raisedAdmissions.end();){
            if(!next.count(*it))it=raisedAdmissions.erase(it);else ++it;
        }
        const bool incoming=std::any_of(next.begin(),next.end(),[&](const auto& key){return !activity.count(key)&&!raisedAdmissions.count(key)&&!suppressedAdmissions.count(key);});
        raisedAdmissions.insert(next.begin(),next.end());
        const bool becameIdle=!activity.empty() && next.empty();activity=std::move(next);
        if(show && incoming){
            // Baseline the cursor before the HWND appears: a stationary
            // pointer must not turn admission-induced WM_MOUSEMOVE into input.
            GetCursorPos(&lastPointer);
            ShowWindow(window,IsIconic(window)?SW_RESTORE:SW_SHOW);
            if(operatorVisibilityRevision==scope.visibilityRevision){
                RaiseAdmissionOnce(window);
            }
        }else if(show && becameIdle){
            // Keep an already visible receiver long enough to explain why
            // control ended; never restore a window the operator hid/minimized.
            const bool wasControlling=std::any_of(inputNotices.begin(),inputNotices.end(),[](const auto& entry){return entry.second.active||entry.second.wanted;});
            if(wasControlling&&IsWindowVisible(window)&&!IsIconic(window))inputDisconnectHeld=true;
            else Hide(false);
        }
        // Authentication has one automatic display surface. Main-window
        // visibility, foreground, minimization and fullscreen never route or
        // suppress a challenge, and never renew its private display lease.
        const auto overrideLanguage=languageOverride.load();
        const auto language=ResolveLanguage(overrideLanguage);
        const auto passwords=AirPlayPasswordEntries(latest.airplayPasswords);
        const bool pending=show&&!passwords.empty();
        const auto authNow=GetTickCount64();
        if(!pending)authDisplayUntil=0;
        else if(newAuth||!authPending)authDisplayUntil=authNow+authIdleMs;
        // A sender can leave its control transport/challenge pending after
        // dismissing its password dialog. Bound only the private UI lease;
        // retaining an auth attempt for TCP reconnect must not pin a topmost
        // prompt for minutes. Unchanged frame/timer refreshes cannot renew it.
        authPending=pending;
        // Capture one display decision for the entire refresh. Retained
        // credentials must not stay on the top bar after the popup expires.
        const bool authDisplayActive=pending&&authNow<authDisplayUntil;
        passwordToast.Update(window,authDisplayActive,passwords);
        auto codeEntries=latest.pairing;
        if(!codeBackend.empty()){
            const auto& code=codeBackend=="local"?latest.localWebCastCode:latest.cloudWebCastCode;
            if(code!=displayedBackendCode)webcastCodeUntil=0;
            codeEntries={{codeBackend=="local"?"WebCast (Local)":"WebCast",code,{}}};
        }else{
            const auto current=std::find_if(codeEntries.begin(),codeEntries.end(),[](const auto& entry){return entry.label.rfind("WebCast",0)==0&&!entry.code.empty();});
            if(current==codeEntries.end()||current->label!=displayedCodeLabel||current->code!=displayedBackendCode)webcastCodeUntil=0;
        }
        const bool hasWebCastCode=std::any_of(codeEntries.begin(),codeEntries.end(),[](const auto& entry){return entry.label.rfind("WebCast",0)==0&&!entry.code.empty();});
        if(!hasWebCastCode)webcastCodeUntil=0;
        webcastCodeToast.Update(window,show&&!authDisplayActive&&authNow<webcastCodeUntil,codeEntries);
        std::vector<PairingCodeEntry> fingerprintEntries;if(!trustFingerprint.empty())fingerprintEntries.push_back({"NearHub Cast device fingerprint",trustFingerprint,{}});
        trustFingerprintToast.Update(window,show&&!authDisplayActive&&authNow<trustFingerprintUntil,fingerprintEntries,language);
        POINT pointer{};
        if(IsWindowVisible(window) && !IsIconic(window) && GetCursorPos(&pointer)){
            const HWND under=WindowFromPoint(pointer);
            if(GetAncestor(under,GA_ROOTOWNER)==window && (pointer.x!=lastPointer.x || pointer.y!=lastPointer.y)){
                lastPointer=pointer;ScreenToClient(window,&pointer);
                if(chromeShown)chromeUntil=GetTickCount64()+chromeIdleMs;
                if(!touchbackEnabled)model.RevealAt(pointer.x,pointer.y,GetTickCount64());
            }
        }
        model.Update(latest,client.right,client.bottom,dpi,GetTickCount64());
        auto rows=model.Rows(GetTickCount64());
        if(touchbackEnabled)for(auto& row:rows){row.visible=false;row.until=0;row.held=false;}
        nlohmann::json message={{"type","frame"},{"locale",UiLanguageTag(language)},
            {"languagePreference",overrideLanguage?UiLanguageTag(*overrideLanguage):"system"},
            {"nativeMaterial",true},{"internalDebug",topBar.showDebug},{"rows",nlohmann::json::array()}};
        HRGN region=CreateRectRgn(0,0,0,0);const double d=std::max(1U,dpi)/96.0;
        const auto top=WindowToolbarRect(client.right,client.bottom,dpi);
        const bool showLayout=ShowLayoutSelector(topBar,latest);
        const bool isFullscreen=fullscreen.load(),maximized=IsZoomed(window)!=FALSE;
        const bool showMaximize=topBar.showMaximize||(fullscreenDragRestoredWindow&&!isFullscreen&&!maximized);
        const unsigned leftButtons=unsigned(showLayout)+unsigned(topBar.showDebug);
        const unsigned rightButtons=unsigned(topBar.showMinimize)+unsigned(showMaximize);
        if(captionLeftButtons!=leftButtons||captionRightButtons!=rightButtons){
            captionLeftButtons=leftButtons;captionRightButtons=rightButtons;
            ResizeCaptionSurfaces(client.right,dpi);
        }
        const auto view=latest.primary?(latest.meetingView==nearcast::presentation::MeetingView::Focus?nearcast::presentation::MeetingView::Focus:nearcast::presentation::MeetingView::Sidebar):latest.meetingView;
        const auto inputCount=std::count_if(latest.regions.begin(),latest.regions.end(),[](const auto& row){return row.geometry.visible;});
        touchbackAvailable=true; // The receiver master switch is always available.
        if(settingsSection=="layout"&&!latest.supportsMeeting)settingsSection="input";
        const double menuHeight=44.0+(settingsSection=="input"?std::min(540.0,160.0+inputCount*340.0):(view==nearcast::presentation::MeetingView::Split?264.0:532.0));
        const auto menuRect=PresentationMenuRect(view!=nearcast::presentation::MeetingView::Split,client.right,client.bottom,dpi,menuHeight);
        const auto layoutMenuRect=PresentationLayoutMenuRect(client.right,client.bottom,dpi,ShowAutoTouchback(latest));
        if(lastView&&*lastView!=view&&!latest.regions.empty())viewToastUntil=GetTickCount64()+2000;
        lastView=view;
        const auto now=GetTickCount64(),until=chromeUntil;
        const bool controlling=Controlling(latest);
        const bool hasChrome=topBar.showBackground||leftButtons||rightButtons||
            (topBar.showCastCode&&(authDisplayActive||!codeEntries.empty()));
        const bool timed=topBar.trigger!=TopBarTrigger::Always&&topBar.trigger!=TopBarTrigger::None;
        const bool canShowChrome=hasChrome&&!controlling&&IsWindowVisible(window)&&!IsIconic(window);
        const bool chromeVisible=canShowChrome&&(topBar.trigger==TopBarTrigger::Always||(timed&&now<until));
        const bool chromePainting=chromeVisible||(canShowChrome&&timed&&until&&now<until+180);
        chromeShown=chromeVisible;
        if(dragSurface&&bool(IsWindowVisible(dragSurface))==controlling)ShowWindow(dragSurface,controlling?SW_HIDE:SW_SHOWNOACTIVATE);
        const bool showCaptionOverlay=topBar.showBackground&&chromeVisible;
        if(chromeDragSurface&&bool((GetWindowLongPtrW(chromeDragSurface,GWL_STYLE)&WS_VISIBLE)!=0)!=showCaptionOverlay)
            ShowWindow(chromeDragSurface,showCaptionOverlay?SW_SHOWNOACTIVATE:SW_HIDE);
        if(!chromeVisible){chromeHeld=false;meetingMenuOpen=false;layoutMenuOpen=false;}
        if(!topBar.showDebug)meetingMenuOpen=false;
        if(!showLayout)layoutMenuOpen=false;
        message["meeting"]={{"supported",latest.supportsMeeting},{"enabled",latest.meeting.enabled},
            {"autoEnter",latest.meeting.autoEnter},{"view",nearcast::presentation::MeetingViewName(view)},{"mode",latest.meeting.mode==nearcast::presentation::MeetingMode::Automatic?"automatic":"manual"},
            {"autoTouchback",latest.meeting.autoTouchback},
            {"sidebar",latest.meeting.sidebar==nearcast::presentation::MeetingSidebar::Left?"left":"right"},
            {"audioFollow",latest.meeting.audioFollow},{"focusOnDoubleClick",latest.meeting.focusOnDoubleClick},{"gridOnDoubleClick",latest.meeting.gridOnDoubleClick},{"revision",std::to_string(latest.meetingRevision)},
            {"settingsRevision",latest.settingsRevision},{"canPersist",latest.canPersist},{"menuOpen",meetingMenuOpen},{"section",settingsSection},{"menuHeight",menuRect.height/d},
            {"layoutMode",latest.presentationSelected?"presentation":"grid"},{"layoutMenuOpen",layoutMenuOpen},
            {"layoutMenuBounds",{{"x",layoutMenuRect.x/d},{"y",layoutMenuRect.y/d},{"width",layoutMenuRect.width/d},{"height",layoutMenuRect.height/d}}},
            {"contentAdaptation",latest.contentAdaptation==nearcast::presentation::LayoutMode::FixedRatio?"fixed":"auto-fit"},
            {"page",latest.sidebarPage},{"pageCount",latest.sidebarPageCount}};
        if(latest.primary)for(const auto& row:rows)if(row.region.target.session==*latest.primary)message["meeting"]["primaryTarget"]=targetJson(row.region.target);
        if(latest.preferredPrimary)for(const auto& row:latest.regions)if(row.target.session==*latest.preferredPrimary)message["meeting"]["presentationTarget"]=targetJson(row.target);
        const auto sideShortcuts=PresentationSidebarShortcuts(latest,client.right,client.bottom,dpi);
        message["window"]={{"visible",chromeVisible},{"maximized",maximized},{"fullscreen",isFullscreen},
            {"showBackground",topBar.showBackground},{"showLayout",showLayout},
            {"showMinimize",topBar.showMinimize},{"showMaximize",showMaximize},
            {"bounds",{{"x",top.x/d},{"y",top.y/d},{"width",top.width/d},{"height",top.height/d}}}};
        message["touchback"]={{"available",touchbackAvailable},{"enabled",touchbackEnabled},{"masterEnabled",latest.touchbackMasterEnabled},
            {"capability",{{"inputTypes",{"touch","mouse"}},{"formats",{"input-sample-v1"}},{"protocols",{"webcast","hid"}},{"inputModes",{"native","touch-to-mouse"}},
                {"selectionHoldMs",TouchMouseSelectionHoldMs}}},
            {"targets",nlohmann::json::array()}};
        for(const auto& row:latest.regions)if(row.geometry.visible){
            if(latest.primary&&row.target.session!=latest.primary)continue;
            nlohmann::json state={{"target",targetJson(row.target)},{"protocol",row.protocol},{"supported",SupportsTouchbackSource(row)},{"gestureControlSupported",row.gestureControlSupported},
                {"receiverOptIn",row.touchbackOptIn},{"controllerRequested",row.touchbackRequested},{"effectiveEnabled",row.touchbackEffective},
                {"lifecycleState",row.touchbackState},{"diagnosticReason",row.touchbackReason},{"revision",row.touchbackRevision},
                {"inputMode",TouchbackInputModeName(row.inputMode)},{"gestureSettings",nlohmann::json::parse(TouchMouseSettingsJson(row.gestureSettings))},{"acceptedInputTypes",row.touchbackInputTypes},{"resolutionPreference","inherit"},{"resolutionState","inherit"}};
            if(!row.sourceInfoJson.empty())state["source"]=nlohmann::json::parse(row.sourceInfoJson);
            if(!row.touchbackFirmwareNotice.empty())state["firmwareNotice"]=row.touchbackFirmwareNotice;
            if(!SupportsTouchbackSource(row))state["unavailableNotice"]=TouchbackUnavailableText(language,row.touchbackFirmwareNotice,row.touchbackFirmwareUnknown);
            if(const auto* key=InputControlKnownNoticeKey(row.touchbackReason))state["reasonNotice"]=ReceiverText(language,key);
            if(row.touchbackStreamId)state["streamId"]=*row.touchbackStreamId;
            if(!row.touchbackFormat.empty())state["format"]=row.touchbackFormat;
            message["touchback"]["targets"].push_back(std::move(state));
        }
        std::set<std::string> inputKeys;
        for(const auto& row:latest.regions){
            const auto key=targetJson(row.target).dump();inputKeys.insert(key);
            const bool wanted=row.touchbackOptIn&&row.touchbackRequested,active=row.touchbackState=="active"&&wanted;
            const std::string signature=row.touchbackState+":"+row.touchbackReason;
            auto [entry,inserted]=inputNotices.try_emplace(key);
            auto& previous=entry->second;
            if(previous.activation!=row.touchbackActivation){
                previous.activation=row.touchbackActivation;
                previous.wasEffective=false;
            }
            const bool cleanupBlocked=row.touchbackState=="cleanup_blocked";
            const bool releasePending=cleanupBlocked||row.touchbackState=="closing";
            if(!inserted&&(wanted||previous.wanted||previous.active||(cleanupBlocked&&previous.activation))&&
                previous.signature!=signature&&(row.touchbackState=="faulted"||cleanupBlocked||
                (previous.active&&!active&&!row.touchbackReason.empty()&&row.touchbackReason!="DISABLED"&&wanted))){
                const auto phase=releasePending?InputControlNoticePhase::ReleaseUnconfirmed:
                    previous.wasEffective?InputControlNoticePhase::Interrupted:InputControlNoticePhase::Starting;
                ShowInputNotice({{},InputControlNoticeKey(row.touchbackReason,phase)},now);
                inputFlashes[key]={releasePending?"warning":"danger",inputNoticeUntil};
            }
            previous.wasEffective=previous.wasEffective||row.touchbackEffective;
            previous.signature=signature;previous.wanted=wanted;previous.active=active;
        }
        for(auto it=inputNotices.begin();it!=inputNotices.end();)if(!inputKeys.count(it->first)){
            if(it->second.active||it->second.wanted)ShowInputNotice({{},"noticeSourceDisconnected"},now);
            inputFlashes.erase(it->first);it=inputNotices.erase(it);
        }else ++it;
        if (inputNoticeActivation && std::none_of(latest.regions.begin(), latest.regions.end(), [&](const auto& row) {
                return row.touchbackActivation == inputNoticeActivation && row.touchbackOptIn && row.touchbackRequested;
            })) {
            inputNoticeActivation = 0;
            inputNoticeUntil = now;
        }
        if (now >= inputNoticeUntil) {
            for (const auto& row : latest.regions) {
                if (!row.touchbackEffective || !row.touchbackActivation) continue;
                auto& previous = inputNotices.at(targetJson(row.target).dump());
                auto notice = TakeTouchbackCompatibilityNotice(row, previous.announcedActivation);
                if (notice.Empty()) continue;
                ShowInputNotice(std::move(notice), now, row.touchbackActivation);
                break;
            }
        }
        if(inputDisconnectHeld&&(now>=inputNoticeUntil||!activity.empty())){
            inputDisconnectHeld=false;if(activity.empty())Hide(false);
        }
        // Remove the WebView backing when its visual strip fades. A separate
        // almost-transparent native input surface retains caption gestures.
        const auto addChromeRect=[&](const ControlRect& r){
            HRGN rect=CreateRectRgn(static_cast<int>(std::floor(r.x)),static_cast<int>(std::floor(r.y)),
                static_cast<int>(std::ceil(r.x+r.width)),static_cast<int>(std::ceil(r.y+r.height)));
            CombineRgn(region,region,rect,RGN_OR);DeleteObject(rect);
        };
        if(chromePainting){
            if(topBar.showBackground)addChromeRect(top);
            else{
                if(showLayout)addChromeRect({8*d,8*d,40*d,40*d});
                if(topBar.showDebug)addChromeRect({(showLayout?60:8)*d,6*d,44*d,44*d});
                if(showMaximize)addChromeRect({client.right-54*d,5*d,48*d,46*d});
                if(topBar.showMinimize)addChromeRect({client.right-(showMaximize?106:54)*d,5*d,48*d,46*d});
            }
        }
        for(const auto& row:rows){
            const auto& r=row.toolbar;
            const auto control = latest.touchbackMasterEnabled&&!row.preview ? SourceControlButtonRect(row, 1) : ControlRect{};
            const auto inputKey=targetJson(row.region.target).dump();const auto flash=inputFlashes.find(inputKey);
            const bool controlVisible = latest.touchbackMasterEnabled && !row.preview &&
                (row.visible || row.region.touchbackRequested || row.region.touchbackOptIn ||
                    (flash != inputFlashes.end() && now < flash->second.second));
            const auto tone=flash!=inputFlashes.end()&&now<flash->second.second?flash->second.first:row.region.touchbackState=="active"&&row.region.touchbackOptIn&&row.region.touchbackRequested?"success":row.region.touchbackState=="opening"&&row.region.touchbackRequested?"warning":"neutral";
            message["rows"].push_back({{"target",targetJson(row.region.target)},
                {"expanded",PresentationSourceExpanded(latest,row.region.target.session,fullscreen.load())},
                {"enabled",row.region.enabled},{"effective",row.region.effective},{"visible",row.visible},{"audioLocked",row.region.audioLocked},
                {"audioHidden",row.audioHidden},{"interactive",model.ControlAllowed(row.region.target,now)},
                {"inputControl",{{"visible",controlVisible},{"enabled",row.region.touchbackRequested||row.region.touchbackOptIn},{"tone",tone},{"supported",SupportsTouchbackSource(row.region)},{"masterEnabled",latest.touchbackMasterEnabled},
                    {"bounds",{{"x",control.x/d},{"y",control.y/d},{"width",control.width/d},{"height",control.height/d}}}}},
                {"toolbar",{{"x",r.x/d},{"y",r.y/d},{"width",r.width/d},{"height",r.height/d}}}});
            if(controlVisible){HRGN button=CreateRectRgn(static_cast<int>(control.x),static_cast<int>(control.y),static_cast<int>(control.x+control.width),static_cast<int>(control.y+control.height));CombineRgn(region,region,button,RGN_OR);DeleteObject(button);}
            if(row.visible||(row.until&&GetTickCount64()<row.until+180)){
                const auto corner=0;
                HRGN rect=CreateRoundRectRgn(static_cast<int>(std::floor(r.x)),static_cast<int>(std::floor(r.y)),
                    static_cast<int>(std::ceil(r.x+r.width)),static_cast<int>(std::ceil(r.y+r.height)),corner,corner);
                CombineRgn(region,region,rect,RGN_OR);DeleteObject(rect);
            }
        }
        if(meetingMenuOpen&&(latest.supportsMeeting||touchbackAvailable)){
            HRGN menu=CreateRectRgn(static_cast<int>(menuRect.x),static_cast<int>(menuRect.y),static_cast<int>(menuRect.x+menuRect.width),static_cast<int>(menuRect.y+menuRect.height));
            CombineRgn(region,region,menu,RGN_OR);DeleteObject(menu);
        }
        if(layoutMenuOpen){
            HRGN menu=CreateRectRgn(static_cast<int>(std::floor(layoutMenuRect.x)),static_cast<int>(std::floor(layoutMenuRect.y)),static_cast<int>(std::ceil(layoutMenuRect.x+layoutMenuRect.width)),static_cast<int>(std::ceil(layoutMenuRect.y+layoutMenuRect.height)));
            CombineRgn(region,region,menu,RGN_OR);DeleteObject(menu);
        }
        HRGN toastInput=CreateRectRgn(0,0,0,0);
        const auto addRect=[](HRGN into,const ControlRect& r){
            if(r.width<=0||r.height<=0)return;
            HRGN part=CreateRectRgn(static_cast<int>(std::floor(r.x)),static_cast<int>(std::floor(r.y)),static_cast<int>(std::ceil(r.x+r.width)),static_cast<int>(std::ceil(r.y+r.height)));
            CombineRgn(into,into,part,RGN_OR);DeleteObject(part);
        };
        const auto subtractRect=[](HRGN from,const ControlRect& r){
            if(r.width<=0||r.height<=0)return;
            HRGN part=CreateRectRgn(static_cast<int>(std::floor(r.x)),static_cast<int>(std::floor(r.y)),
                static_cast<int>(std::ceil(r.x+r.width)),static_cast<int>(std::ceil(r.y+r.height)));
            CombineRgn(from,from,part,RGN_DIFF);DeleteObject(part);
        };
        admissionNotice.Update(latest,now);const auto notice=admissionNotice.Text(now,language);
        const auto controlNotice=now<inputNoticeUntil?inputNotice.Text(language):std::string{};
        const bool toastVisible=!controlNotice.empty()||!notice.empty()||now<viewToastUntil;
        const bool helpAction=!controlNotice.empty()&&inputNotice.offerHelp;
        ControlRect toastHelpButton{};
        const auto helpRect=touchbackHelpOpen?PresentationTouchbackHelpRect(client.right,client.bottom,dpi):ControlRect{};
        message["touchbackHelp"]={{"visible",helpRect.width>0&&helpRect.height>0},
            {"bounds",{{"x",helpRect.x/d},{"y",helpRect.y/d},{"width",helpRect.width/d},{"height",helpRect.height/d}}}};
        addRect(region,helpRect);
        message["viewToast"]={{"visible",toastVisible},{"text",!controlNotice.empty()?controlNotice:notice},
            {"helpAction",helpAction},
            {"layout",view==nearcast::presentation::MeetingView::Split?"Grid layout":"Presentation layout"},
            {"view",view==nearcast::presentation::MeetingView::Focus?"Focus view":view==nearcast::presentation::MeetingView::Sidebar?"Sidebar view":""}};
        if(toastVisible){
            const auto toast=PresentationViewToastRect(client.right,client.bottom,dpi,!notice.empty()||!controlNotice.empty(),helpAction);
            message["viewToast"]["bounds"]={{"x",toast.x/d},{"y",toast.y/d},{"width",toast.width/d},{"height",toast.height/d}};
            addRect(region,toast);addRect(toastInput,toast); // Transparent native input forwards body gestures under the toast.
            if(helpAction){
                const auto height=std::min(toast.height,TouchbackHelpActionHeightDip*d);
                toastHelpButton={toast.x,toast.y+toast.height-height,toast.width,height};
                message["viewToast"]["helpActionHeight"]=height/d;
            }
        }
        subtractRect(toastInput,toastHelpButton);
        subtractRect(toastInput,helpRect);
        // Source action buttons and the settings menu win over toast forwarding.
        for(const auto& row:rows)if(row.visible||(row.until&&now<row.until+180)){
            const auto& r=row.toolbar;HRGN buttons=CreateRectRgn(static_cast<int>(std::floor(r.x)),static_cast<int>(std::floor(r.y)),static_cast<int>(std::ceil(r.x+r.width)),static_cast<int>(std::ceil(r.y+r.height)));
            CombineRgn(toastInput,toastInput,buttons,RGN_DIFF);DeleteObject(buttons);
        }
        if(meetingMenuOpen&&(latest.supportsMeeting||touchbackAvailable)){
            HRGN menu=CreateRectRgn(static_cast<int>(menuRect.x),static_cast<int>(menuRect.y),static_cast<int>(menuRect.x+menuRect.width),static_cast<int>(menuRect.y+menuRect.height));
            CombineRgn(toastInput,toastInput,menu,RGN_DIFF);DeleteObject(menu);
        }
        if(layoutMenuOpen){
            HRGN menu=CreateRectRgn(static_cast<int>(std::floor(layoutMenuRect.x)),static_cast<int>(std::floor(layoutMenuRect.y)),static_cast<int>(std::ceil(layoutMenuRect.x+layoutMenuRect.width)),static_cast<int>(std::ceil(layoutMenuRect.y+layoutMenuRect.height)));
            CombineRgn(toastInput,toastInput,menu,RGN_DIFF);DeleteObject(menu);
        }
        for(const auto& row:rows){
            const auto flash=inputFlashes.find(targetJson(row.region.target).dump());
            if(!row.visible&&!row.region.touchbackRequested&&!row.region.touchbackOptIn&&(flash==inputFlashes.end()||now>=flash->second.second))continue;
            const auto x=row.area.x+std::max(0.0,row.area.width-52*d),y=row.area.y+std::min(64*d,std::max(0.0,row.area.height-48*d));
            HRGN button=CreateRectRgn(static_cast<int>(x),static_cast<int>(y),static_cast<int>(x+44*d),static_cast<int>(y+44*d));CombineRgn(toastInput,toastInput,button,RGN_DIFF);DeleteObject(button);
        }
        if(toastSurface){SetWindowRgn(toastSurface,toastInput,TRUE);if(GetWindow(overlay,GW_CHILD)!=toastSurface)SetWindowPos(toastSurface,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);}else DeleteObject(toastInput);
        if(sourceSurface){
            HRGN input=CreateRectRgn(0,0,0,0);
            if(touchbackEnabled||(latest.supportsMeeting&&latest.meeting.enabled))for(const auto& row:rows){
                const auto& a=row.area;
                HRGN rect=CreateRectRgn(static_cast<int>(std::ceil(a.x)),static_cast<int>(std::ceil(std::max(a.y,controlling?0.0:top.height))),
                    static_cast<int>(std::floor(a.x+a.width)),static_cast<int>(std::floor(a.y+a.height)));
                CombineRgn(input,input,rect,RGN_OR);DeleteObject(rect);
            }
            // Window-edge letterbox space belongs to navigation too, even
            // outside the projected logical canvas. Keep the header separate.
            for(const auto& shortcut:sideShortcuts){const auto& r=shortcut.edge;
                HRGN rect=CreateRectRgn(static_cast<int>(r.x),static_cast<int>(r.y),static_cast<int>(r.x+r.width),static_cast<int>(r.y+r.height));
                CombineRgn(input,input,rect,RGN_OR);DeleteObject(rect);
            }
            for(const auto& row:rows){
                const auto flash=inputFlashes.find(targetJson(row.region.target).dump());
                if(!row.visible&&!row.region.touchbackRequested&&!row.region.touchbackOptIn&&(flash==inputFlashes.end()||now>=flash->second.second))continue;
                const auto x=row.area.x+std::max(0.0,row.area.width-52*d),y=row.area.y+std::min(64*d,std::max(0.0,row.area.height-48*d));
                HRGN button=CreateRectRgn(static_cast<int>(x),static_cast<int>(y),static_cast<int>(x+44*d),static_cast<int>(y+44*d));
                CombineRgn(input,input,button,RGN_DIFF);DeleteObject(button);
            }
            // The real WebView menu must win over the native media gesture
            // surface, including blank areas of a card and the error message.
            const auto excludeMenu=[&](const ControlRect& r){
                HRGN menu=CreateRectRgn(static_cast<int>(std::floor(r.x)),static_cast<int>(std::floor(r.y)),static_cast<int>(std::ceil(r.x+r.width)),static_cast<int>(std::ceil(r.y+r.height)));
                CombineRgn(input,input,menu,RGN_DIFF);DeleteObject(menu);
            };
            if(layoutMenuOpen)excludeMenu(layoutMenuRect);
            if(meetingMenuOpen)excludeMenu(menuRect);
            subtractRect(input,toastHelpButton);
            subtractRect(input,helpRect);
            if(!sourceHitRegion||!EqualRgn(input,sourceHitRegion)){
                if(sourceHitRegion)DeleteObject(sourceHitRegion);sourceHitRegion=CreateRectRgn(0,0,0,0);CombineRgn(sourceHitRegion,input,nullptr,RGN_COPY);
                SetWindowRgn(sourceSurface,input,TRUE);
            }else DeleteObject(input);
        }
        auto entries=nlohmann::json::array();
        auto strip=latest;if(!codeBackend.empty()&&authNow<webcastCodeUntil)strip.pairing=codeEntries;
        if(topBar.showCastCode)for(const auto& entry:PairingDisplayEntries(strip,authDisplayActive)){
            if(entries.size()==53)break;
            const auto label=entry.label.rfind("WebCast",0)==0?"Cast Code":entry.label.substr(0,96);
            entries.push_back({{"label",label},{"code",entry.code.substr(0,64)},{"status",entry.status.substr(0,128)}});
        }
        auto banner=authDisplayActive?AirPlayPasswordBannerRect(entries.size(),client.right,client.bottom,dpi):PairingBannerRect(entries.size(),client.right,client.bottom,dpi);
        if(!topBar.showBackground&&banner.width>360*d){
            banner.width=360*d;banner.x=(client.right-banner.width)/2;
        }
        const bool covered=authDisplayActive&&passwordToast.OverlapsStrip(window,banner);
        if(chromePainting&&!topBar.showBackground&&banner.width>0&&!covered)addChromeRect(banner);
        message["pairing"]={{"entries",std::move(entries)},{"airplay",authDisplayActive},{"coveredByPasswordPopup",covered},
            {"columns",authDisplayActive?std::max(1,std::min(static_cast<int>(passwords.size()),static_cast<int>(banner.width/(160*d)))):1},
            {"bounds",{{"x",banner.x/d},{"y",banner.y/d},{"width",banner.width/d},{"height",banner.height/d}}}};
        const bool compact=!latest.regions.empty();
        const auto waiting=WebCastWaitingRect(compact,latest.pairing.size(),client.right,client.bottom,dpi);
        message["waitingShare"]={{"count",std::min<std::size_t>(17,latest.waitingShares.size())},{"compact",compact},
            {"bounds",{{"x",waiting.x/d},{"y",waiting.y/d},{"width",waiting.width/d},{"height",waiting.height/d}}}};
        if(!latest.waitingShares.empty()&&waiting.width>0&&waiting.height>0){
            HRGN rect=CreateRectRgn(static_cast<int>(std::floor(waiting.x)),static_cast<int>(std::floor(waiting.y)),
                static_cast<int>(std::ceil(waiting.x+waiting.width)),static_cast<int>(std::ceil(waiting.y+waiting.height)));
            CombineRgn(region,region,rect,RGN_OR);DeleteObject(rect);
        }
        // Codes belong to the same fading/held top strip as the window buttons.
        // Reapplying identical HWND regions generates native hit-test/pointer
        // churn. Update only on real geometry/visibility changes.
        Clip(region);
        SyncChrome();
        const auto materialRect=[](const ControlRect& r){return RECT{static_cast<LONG>(std::floor(r.x)),static_cast<LONG>(std::floor(r.y)),static_cast<LONG>(std::ceil(r.x+r.width)),static_cast<LONG>(std::ceil(r.y+r.height))};};
        const bool materialsVisible=IsWindowVisible(overlay)!=FALSE;
        // Source actions share the HTML contrast-safe material. A separate
        // rounded native blur on Stop produced bands and resize remnants.
        menuBackdrop.Update(window,overlay,materialRect(menuRect),materialsVisible&&meetingMenuOpen,MulDiv(16,dpi,96));
        const auto serialized=message.dump();if(serialized!=lastFrame&&webview){Post(message);lastFrame=serialized;}
    }
    void ResizeCaptionSurfaces(LONG width,unsigned dpi){
        const int edge=(!fullscreen&&!IsZoomed(window))?MulDiv(6,dpi,96):0;
        const int left=MulDiv(56*captionLeftButtons,dpi,96),right=MulDiv(56*captionRightButtons,dpi,96);
        for(const HWND surface:{dragSurface,chromeDragSurface})if(surface)
            SetWindowPos(surface,HWND_TOP,edge+left,edge,std::max(0L,width-right-edge-left),
                std::max(0,MulDiv(PairingStripHeightDip,dpi,96)-edge),SWP_NOACTIVATE);
    }
    void Resize(){
        RECT r{};GetClientRect(window,&r);
        MoveWindow(video,0,0,r.right,r.bottom,TRUE);SyncChrome();
        if(sourceSurface)SetWindowPos(sourceSurface,dragSurface,0,0,r.right,r.bottom,SWP_NOACTIVATE);
        if(toastSurface)SetWindowPos(toastSurface,HWND_TOP,0,0,r.right,r.bottom,SWP_NOACTIVATE);
        if(controller){controller->put_Bounds(r);controller->NotifyParentWindowPositionChanged();}
        ResizeCaptionSurfaces(r.right,GetDpiForWindow(window));
        Refresh();
    }
    void Reveal(HWND source,int x,int y,bool motion=false,bool nativeTap=false){
        if(interactionClosed)return;
        {std::lock_guard<std::mutex> lock(mutex);if(std::any_of(frame.regions.begin(),frame.regions.end(),[](const auto& row){return row.touchbackState=="active"&&row.touchbackOptIn&&row.touchbackRequested;}))return;}
        POINT p{x,y};MapWindowPoints(source,window,&p,1);
        if(motion){POINT screen=p;ClientToScreen(window,&screen);
            if(screen.x==lastPointer.x&&screen.y==lastPointer.y)return;lastPointer=screen;}
        const auto now=GetTickCount64();
        RECT client{};GetClientRect(window,&client);
        const auto toolbar=WindowToolbarRect(client.right,client.bottom,GetDpiForWindow(window));
        const bool clickReveals=!motion&&PtInRect(&client,p)&&
            (topBar.trigger==TopBarTrigger::CanvasClick||
             (topBar.trigger==TopBarTrigger::TopClick&&p.y<toolbar.height));
        if(chromeShown||clickReveals)chromeUntil=now+chromeIdleMs;
        if(!TouchbackEnabled())model.RevealAt(p.x,p.y,now,nativeTap?GetDoubleClickTime():0);Refresh();
    }
    void CancelCaptionDrag(){
        captionActive=false;captionPointer=0;captionPrepared=false;
        if(dragSurface&&GetCapture()==dragSurface)ReleaseCapture();
    }
    void BeginCaptionDrag(POINT point,UINT32 pointer=0){
        if(interactionClosed||!IsWindowVisible(window)||IsIconic(window))return;
        CancelCaptionDrag();captionOrigin=point;GetWindowRect(window,&captionBounds);
        captionActive=true;captionPointer=pointer;
        if(!pointer)SetCapture(dragSurface);
        POINT client=point;ScreenToClient(window,&client);
        Reveal(window,client.x,client.y);
    }
    void ContinueCaptionDrag(POINT point){
        if(!captionActive)return;
        if(interactionClosed||!IsWindowVisible(window)||IsIconic(window)){CancelCaptionDrag();return;}
        if(point.x==captionOrigin.x&&point.y==captionOrigin.y)return;
        // A stationary tap must not restore a fullscreen/maximized window.
        // Restore on the first movement, with no hold or distance threshold.
        if(!captionPrepared){RestoreCaptionBounds(captionOrigin);GetWindowRect(window,&captionBounds);captionPrepared=true;}
        MoveCaption(point);Refresh();
    }
    void MoveCaption(POINT point){
        RECT current{};GetWindowRect(window,&current);
        const int x=captionBounds.left+point.x-captionOrigin.x;
        const int y=captionBounds.top+point.y-captionOrigin.y;
        if(current.left!=x||current.top!=y){
            SetWindowPos(window,nullptr,x,y,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
            if(chromeShown)chromeUntil=GetTickCount64()+chromeIdleMs;
        }
    }
    void RestoreCaptionBounds(POINT point){
        if(interactionClosed)return;
        // The custom fullscreen style has no system caption to restore for us.
        // Restore explicitly, preserving the pointer's title-strip anchor.
        // Mouse and touch then share the same physical-pixel movement path.
        if(fullscreen||IsZoomed(window)){
            RECT before{};GetWindowRect(window,&before);
            const auto width=std::max(1L,before.right-before.left);
            const double anchor=std::clamp((point.x-before.left)/static_cast<double>(width),0.0,1.0);
            const LONG offset=std::clamp(point.y-before.top,0L,static_cast<LONG>(PairingStripHeightDip*GetDpiForWindow(window)/96));
            if(fullscreen){
                fullscreenDragRestoredWindow=true;
                Fullscreen(false);
            }
            if(IsZoomed(window))ShowWindow(window,SW_RESTORE);
            RECT normal{};GetWindowRect(window,&normal);
            SetWindowPos(window,nullptr,point.x-static_cast<int>((normal.right-normal.left)*anchor),point.y-offset,
                0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        }
    }
    void Fullscreen(bool cancelDrag=true){
        if(interactionClosed)return;
        if(cancelDrag)CancelCaptionDrag();
        HWND hwnd=window;const bool visible=IsWindowVisible(hwnd)!=FALSE;
        if(!fullscreen){
            MONITORINFO monitor{sizeof(monitor)};
            if(!GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor))return;
            restoredMaximized=IsZoomed(hwnd)!=FALSE;
            GetWindowRect(hwnd,&restored);restoredStyle=static_cast<DWORD>(GetWindowLongPtrW(hwnd,GWL_STYLE));
            fullscreen=true;
            SetWindowLongPtrW(hwnd,GWL_STYLE,restoredStyle&~WS_OVERLAPPEDWINDOW);
            if(!SetWindowPos(hwnd,HWND_TOP,monitor.rcMonitor.left,monitor.rcMonitor.top,
                monitor.rcMonitor.right-monitor.rcMonitor.left,monitor.rcMonitor.bottom-monitor.rcMonitor.top,
                SWP_FRAMECHANGED|(visible?0:SWP_NOACTIVATE))){
                fullscreen=false;
                SetWindowLongPtrW(hwnd,GWL_STYLE,restoredStyle);
            }else{
                fullscreenDragRestoredWindow=false;
            }
        }else{
            fullscreen=false;
            SetWindowLongPtrW(hwnd,GWL_STYLE,restoredStyle);
            SetWindowPos(hwnd,nullptr,restored.left,restored.top,restored.right-restored.left,restored.bottom-restored.top,SWP_FRAMECHANGED|SWP_NOZORDER);
            if(visible)ShowWindow(hwnd,restoredMaximized?SW_MAXIMIZE:SW_RESTORE);
        }
        Refresh();
    }
    bool PreviewAt(POINT p){
        const auto rows=model.Rows(GetTickCount64());
        return std::any_of(rows.begin(),rows.end(),[&](const auto& row){
            const auto& a=row.area;
            return row.preview&&p.x>=a.x&&p.x<a.x+a.width&&p.y>=a.y&&p.y<a.y+a.height;
        });
    }
    void SourceTap(POINT p){
        if(layoutMenuOpen||meetingMenuOpen){layoutMenuOpen=false;meetingMenuOpen=false;Refresh();return;}
        if(interactionClosed||(TouchbackEnabled()&&!PreviewAt(p)))return;
        const auto rows=model.Rows(GetTickCount64());
        RECT client{};GetClientRect(window,&client);const auto dpi=GetDpiForWindow(window);
        const auto now=GetTickCount64();const int tolerance=static_cast<int>(12*dpi/96);
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto shortcuts=PresentationSidebarShortcuts(frame,client.right,client.bottom,dpi);
            const auto edge=std::find_if(shortcuts.begin(),shortcuts.end(),[&](const auto& s){const auto& r=s.edge;return p.x>=r.x&&p.x<r.x+r.width&&p.y>=r.y&&p.y<r.y+r.height;});
            if(edge!=shortcuts.end()){
                lastTapTarget.reset();
                if(frame.meeting.sidebar==edge->side){lastTapSide.reset();return;}
                const auto& r=edge->edge;
                const bool sameArea=lastTapArea.x==r.x&&lastTapArea.y==r.y&&lastTapArea.width==r.width&&lastTapArea.height==r.height;
                const bool twice=lastTapSide==edge->side&&sameArea&&lastTapRevision==frame.meetingRevision&&
                    lastSideSettingsRevision==frame.settingsRevision&&now-lastTapTime<=GetDoubleClickTime()&&
                    std::abs(p.x-lastTapPoint.x)<=tolerance&&std::abs(p.y-lastTapPoint.y)<=tolerance;
                if(twice){
                    if(commands.size()<32){PresentationControlCommand c;c.requestId="edge-"+std::to_string(++gestureRequest);
                        c.settingField="presentationSidebar";c.settingValue=edge->side==nearcast::presentation::MeetingSidebar::Left?"\"left\"":"\"right\"";
                        c.expectedSettingsRevision=frame.settingsRevision;commands.push_back(std::move(c));}
                    lastTapSide.reset();
                }else{lastTapSide=edge->side;lastTapArea=r;lastTapTime=now;lastTapPoint=p;lastTapRevision=frame.meetingRevision;lastSideSettingsRevision=frame.settingsRevision;}
                return;
            }
            lastTapSide.reset();
        }
        auto hit=std::find_if(rows.begin(),rows.end(),[&](const auto& row){const auto& a=row.area;return p.x>=a.x&&p.x<a.x+a.width&&p.y>=a.y&&p.y<a.y+a.height;});
        if(hit==rows.end()){lastTapTarget.reset();return;}
        std::lock_guard<std::mutex> lock(mutex);
        const auto current=std::find_if(frame.regions.begin(),frame.regions.end(),[&](const auto& r){return r.target==hit->region.target&&r.geometry==hit->region.geometry;});
        if(!frame.supportsMeeting||!frame.meeting.enabled||current==frame.regions.end()||!CurrentTarget(hit->region.target)){lastTapTarget.reset();return;}
        const bool sameArea=lastTapArea.x==hit->area.x&&lastTapArea.y==hit->area.y&&
            lastTapArea.width==hit->area.width&&lastTapArea.height==hit->area.height;
        const bool twice=lastTapTarget==hit->region.target&&sameArea&&lastTapRevision==frame.meetingRevision&&lastSideSettingsRevision==frame.settingsRevision&&now-lastTapTime<=GetDoubleClickTime()&&
            std::abs(p.x-lastTapPoint.x)<=tolerance&&std::abs(p.y-lastTapPoint.y)<=tolerance;
        if(twice){
            const auto action=PresentationDoubleClickAction(frame,hit->region.target.session);
            if(action&&commands.size()<32){PresentationControlCommand c;c.target=hit->region.target;
                c.action=*action;
                if(ShowAutoTouchback(frame)&&frame.meeting.autoTouchback&&frame.meetingView==nearcast::presentation::MeetingView::Sidebar&&
                   frame.primary&&frame.primary!=c.target.session&&*action==nearcast::presentation::PresentationControlAction::SetPrimary)
                    c.sidebarDoubleClickMasterRevision=frame.touchbackMasterRevision;
                c.expectedMeetingRevision=frame.meetingRevision;c.requestId="gesture-"+std::to_string(++gestureRequest);commands.push_back(std::move(c));}
            lastTapTarget.reset();
        }else{lastTapTarget=hit->region.target;lastTapArea=hit->area;lastTapTime=now;lastTapPoint=p;lastTapRevision=frame.meetingRevision;lastSideSettingsRevision=frame.settingsRevision;}
    }
    bool TouchbackEnabled(){std::lock_guard<std::mutex> lock(mutex);return touchbackInput.Enabled();}
    bool TouchbackArmed(){std::lock_guard<std::mutex> lock(mutex);return touchbackInput.Armed();}
    static bool Controlling(const ControlsFrame& state){return state.touchbackMasterEnabled&&std::any_of(state.regions.begin(),state.regions.end(),[](const auto& row){return row.touchbackState=="active"&&row.touchbackOptIn&&row.touchbackRequested;});}
    static double HeaderHeight(const ControlsFrame& state,unsigned dpi){return Controlling(state)?0:PairingStripHeightDip*dpi/96.0;}
    bool InputWindowActive()const{
        const HWND hwnd=window.load();return hwnd&&IsWindowVisible(hwnd)&&!IsIconic(hwnd)&&GetAncestor(GetForegroundWindow(),GA_ROOTOWNER)==hwnd;
    }
    // Caller holds mutex. A resumed native window gets a fresh history fence;
    // timer refreshes while already active must not keep advancing that fence.
    void UpdateTouchbackAvailability(){
        const auto now=TouchClockNowUs(),margin=PresentationTouchClockToleranceUs+1;
        // Anchor recovery to the actual activation message, not a later Touch
        // callback. Queued post-activation DOWN must remain newer than the fence.
        const auto resumed=inputResumedAt?inputResumedAt:now;
        const auto fence=resumed&&resumed<UINT64_MAX-margin?resumed+margin:0;
        const bool wasActive=touchbackInput.Enabled();
        touchbackInput.SetInputActive(InputWindowActive()&&fence,fence);
        if(wasActive!=touchbackInput.Enabled()&&GetEnvironmentVariableW(L"NEARCAST_TRACE_NATIVE_INPUT",nullptr,0))std::fprintf(stderr,"[input-trace] availability before=%d after=%d resumed=%llu now=%llu foreground=%p owner=%p\n",wasActive,touchbackInput.Enabled(),inputResumedAt,now,GetForegroundWindow(),window.load());
        if(!wasActive&&touchbackInput.Enabled())touchbackInput.ArmMouse(MouseButtons());
    }
    void UpdateGestureHalo(){
        std::optional<TouchMouseFeedback> feedback;
        {std::lock_guard<std::mutex> lock(mutex);feedback=touchbackInput.GestureFeedback(TouchClockNowUs());}
        gestureHalo.Update(window,feedback);
    }
    void PauseTouchback(){
        {std::lock_guard<std::mutex> lock(mutex);touchbackInput.SetInputActive(false);}
        gestureHalo.Hide();
        sourcePointer=0;lastTapTarget.reset();lastTapSide.reset();
    }
    void ExitTouchback(){
        {std::lock_guard<std::mutex> lock(mutex);touchbackInput.SetEnabled(false);}
        gestureHalo.Hide();
        sourcePointer=0;lastTapTarget.reset();lastTapSide.reset();
    }
    static std::uint32_t MouseButtons(){
        return ((GetAsyncKeyState(VK_LBUTTON)&0x8000)?1:0)|((GetAsyncKeyState(VK_RBUTTON)&0x8000)?2:0)|((GetAsyncKeyState(VK_MBUTTON)&0x8000)?4:0)|((GetAsyncKeyState(VK_XBUTTON1)&0x8000)?8:0)|((GetAsyncKeyState(VK_XBUTTON2)&0x8000)?16:0);
    }
    bool MouseMessage(HWND hwnd,UINT m,WPARAM w,LPARAM l){
        using axent::input::MouseKind;
        const bool button=m==WM_LBUTTONDOWN||m==WM_LBUTTONUP||m==WM_LBUTTONDBLCLK||m==WM_RBUTTONDOWN||m==WM_RBUTTONUP||m==WM_RBUTTONDBLCLK||m==WM_MBUTTONDOWN||m==WM_MBUTTONUP||m==WM_MBUTTONDBLCLK||m==WM_XBUTTONDOWN||m==WM_XBUTTONUP||m==WM_XBUTTONDBLCLK;
        if(m!=WM_MOUSEMOVE&&m!=WM_MOUSEWHEEL&&m!=WM_MOUSEHWHEEL&&!button)return false;
        if((GetMessageExtraInfo()&0xFFFFFF00)==0xFF515700)return button; // Touch/pen promoted mouse copies.
        if(m==WM_MOUSEMOVE){
            // Window refreshes can synthesize a move at the stationary cursor.
            // Keep those notifications local to the receiver UI.
            INPUT_MESSAGE_SOURCE source{};
            if(GetCurrentInputMessageSource(&source)&&source.originId==IMO_SYSTEM&&source.deviceType==IMDT_UNAVAILABLE)return false;
        }
        POINT point{GET_X_LPARAM(l),GET_Y_LPARAM(l)};
        if(m!=WM_MOUSEWHEEL&&m!=WM_MOUSEHWHEEL)ClientToScreen(hwnd,&point);
        ScreenToClient(window,&point);
        auto buttons=((GET_KEYSTATE_WPARAM(w)&MK_LBUTTON)?1U:0U)|((GET_KEYSTATE_WPARAM(w)&MK_RBUTTON)?2U:0U)|((GET_KEYSTATE_WPARAM(w)&MK_MBUTTON)?4U:0U)|((GET_KEYSTATE_WPARAM(w)&MK_XBUTTON1)?8U:0U)|((GET_KEYSTATE_WPARAM(w)&MK_XBUTTON2)?16U:0U);
        const auto now=TouchClockNowUs();
        bool held=false,owned=false;
        {std::lock_guard<std::mutex> lock(mutex);
            UpdateTouchbackAvailability();
            if(!touchbackInput.Enabled())return false;
            // A sidebar double-click stays local even while the main pane
            // controls a sender. An existing drag retains its capture.
            if(!touchbackInput.MouseHeld()&&PreviewAt(point))return false;
            // SetCapture can synthesize WM_MOUSEMOVE using the current button
            // state before an already queued Up is dispatched. Only button
            // messages change our logical state; capture loss cancels it.
            if(!button&&touchbackInput.MouseOwned())buttons=touchbackInput.OwnedMouseButtons();
            // Drag capture follows the owning target outside its rectangle.
            touchbackInput.Mouse(now,button?MouseKind::Buttons:(m==WM_MOUSEWHEEL||m==WM_MOUSEHWHEEL)?MouseKind::Wheel:MouseKind::Move,point.x,point.y,buttons,0,m==WM_MOUSEHWHEEL?GET_WHEEL_DELTA_WPARAM(w):0,m==WM_MOUSEWHEEL?-GET_WHEEL_DELTA_WPARAM(w):0);
            held=touchbackInput.MouseHeld();owned=touchbackInput.MouseOwned();
        }
        if(button){if(held){if(GetCapture()!=sourceSurface)SetCapture(sourceSurface);}else if(GetCapture()==sourceSurface)ReleaseCapture();}
        return owned||TouchbackArmed();
    }
    void TouchFrame(UINT32 pointerId){
        if(interactionClosed)return;
        {std::lock_guard<std::mutex> lock(mutex);UpdateTouchbackAvailability();if(!touchbackInput.Enabled())return;}
        // Get the complete OS sampling history before retrieving another message.
        // https://learn.microsoft.com/windows/win32/api/winuser/nf-winuser-getpointerframetouchinfohistory
        UINT32 entries=0,pointers=0;
        GetPointerFrameTouchInfoHistory(pointerId,&entries,&pointers,nullptr);
        if(!entries||entries>64||!pointers||pointers>256){ExitTouchback();return;}
        const auto capacityEntries=entries,capacityPointers=pointers;
        std::vector<POINTER_TOUCH_INFO> history(std::size_t(entries)*pointers);
        if(!GetPointerFrameTouchInfoHistory(pointerId,&entries,&pointers,history.data())||entries>capacityEntries||pointers!=capacityPointers){ExitTouchback();return;}
        RECT client{};GetClientRect(window,&client);
        std::lock_guard<std::mutex> lock(mutex);
        touchbackInput.Update(frame,client.right,client.bottom,HeaderHeight(frame,GetDpiForWindow(window)),GetDpiForWindow(window)/96.0);
        LARGE_INTEGER now{};if(!QueryPerformanceCounter(&now)||now.QuadPart<=0){touchbackInput.SetEnabled(false);return;}
        const bool trace=GetEnvironmentVariableW(L"NEARCAST_TRACE_NATIVE_INPUT",nullptr,0)>0;
        for(UINT32 row=entries;row-->0;){
            const auto& first=history[std::size_t(row)*pointers].pointerInfo;
            if(trace)std::fprintf(stderr,"[input-trace] frame=%u id=%u flags=%08lx pointers=%u history=%u foreground=%d clock=%llu now=%llu\n",first.frameId,first.pointerId,first.pointerFlags,pointers,entries,InputWindowActive(),first.PerformanceCount,std::uint64_t(now.QuadPart));
            const auto time=PresentationTouchSampleTimeUs(first.PerformanceCount,now.QuadPart,TouchClockFrequency());
            if(!time){const auto current=std::uint64_t(now.QuadPart);std::fprintf(stderr,"[presentation] touch clock rejected: offset=%s%llu ticks frequency=%llu\n",first.PerformanceCount>=current?"+":"-",first.PerformanceCount>=current?first.PerformanceCount-current:current-first.PerformanceCount,TouchClockFrequency());touchbackInput.SetEnabled(false);return;}
            std::vector<PresentationTouchPoint> points;points.reserve(pointers);
            for(UINT32 column=0;column<pointers;++column){
                const auto& info=history[std::size_t(row)*pointers+column].pointerInfo;
                if(info.pointerType!=PT_TOUCH||info.frameId!=first.frameId){touchbackInput.SetEnabled(false);return;}
                POINT point=info.ptPixelLocation;ScreenToClient(window,&point);
                const auto phase=(info.pointerFlags&POINTER_FLAG_CANCELED)?PresentationTouchPhase::Cancel:
                    (info.pointerFlags&POINTER_FLAG_DOWN)?PresentationTouchPhase::Down:
                    (info.pointerFlags&POINTER_FLAG_UP)?PresentationTouchPhase::Up:PresentationTouchPhase::Move;
                if(trace)std::fprintf(stderr,"[input-trace] point=%u flags=%08lx phase=%d x=%ld y=%ld time=%llu enabled=%d client=%ldx%ld regions=%zu canvas=%gx%g\n",info.pointerId,info.pointerFlags,int(phase),point.x,point.y,*time,touchbackInput.Enabled(),client.right,client.bottom,frame.regions.size(),frame.canvasWidth,frame.canvasHeight);
                points.push_back({info.pointerId,phase,double(point.x),double(point.y)});
            }
            touchbackInput.Sample(first.frameId,*time,points);
        }
        SkipPointerFrameMessages(pointerId);
    }
    static LRESULT CALLBACK Procedure(HWND hwnd,UINT m,WPARAM w,LPARAM l){
        auto* self=reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if(m==WM_NCCREATE){self=static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));}
        if(!self)return DefWindowProcW(hwnd,m,w,l);
        if(m==shutdownMessage){self->ShutdownUi();return 0;}
        if(m==topBarOptionsMessage){
            if(self->interactionClosed)return 0;
            const auto trigger=static_cast<TopBarTrigger>(w);
            if(self->topBar.trigger!=trigger){self->chromeUntil=0;self->chromeHeld=false;}
            self->topBar={trigger,(l&topBarLayout)!=0,(l&topBarDebug)!=0,(l&topBarMinimize)!=0,
                (l&topBarMaximize)!=0,(l&topBarCastCode)!=0,(l&topBarBackground)!=0};
            self->Refresh();
            return 1;
        }
        if(m==touchbackSetMessage){
            RECT client{};GetClientRect(self->window,&client);
            bool accepted=false;
            {std::lock_guard<std::mutex> lock(self->mutex);
                self->touchbackInput.Update(self->frame,client.right,client.bottom,HeaderHeight(self->frame,GetDpiForWindow(self->window)),GetDpiForWindow(self->window)/96.0);
                self->UpdateTouchbackAvailability();
                if(l&&self->pendingTouchbackTarget){
                    const auto& target=*self->pendingTouchbackTarget;
                    const bool current=std::any_of(self->frame.regions.begin(),self->frame.regions.end(),[&](const auto& r){return r.target==target&&SupportsTouchback(r)&&r.geometry.visible;});
                    const auto armed=TouchClockNowUs();
                    // Fence the entire native conversion tolerance so queued
                    // pre-open Down cannot become a new press after activation.
                    constexpr auto margin=PresentationTouchClockToleranceUs+1;
                    if(!self->pendingTouchbackTargetEnabled||(current&&armed&&armed<UINT64_MAX-margin))accepted=self->touchbackInput.SetTargetEnabled(target,self->pendingTouchbackTargetEnabled,self->pendingTouchbackContacts,armed+margin,self->pendingTouchbackLimits,self->pendingTouchbackMode,self->pendingGestureSettings);
                    if(GetEnvironmentVariableW(L"NEARCAST_TRACE_NATIVE_INPUT",nullptr,0))std::fprintf(stderr,"[input-trace] set-target enabled=%d accepted=%d armed=%llu current=%d touch=%d mouse=%d contacts=%zu\n",self->pendingTouchbackTargetEnabled,accepted,armed+margin,current,self->pendingTouchbackLimits.allow_touch,self->pendingTouchbackLimits.allow_mouse,self->pendingTouchbackContacts);
                    if(accepted&&self->pendingTouchbackTargetEnabled)self->touchbackInput.ArmMouse(MouseButtons());
                    self->pendingTouchbackTarget.reset();
                }}
            self->sourcePointer=0;self->lastTapTarget.reset();self->lastTapSide.reset();self->meetingMenuOpen=false;self->layoutMenuOpen=false;
            self->Refresh();return accepted?1:0;
        }
        if(m==stopMessage){DestroyWindow(hwnd);return 0;}
        if((hwnd==self->sourceSurface||hwnd==self->toastSurface||hwnd==self->window.load())&&self->MouseMessage(hwnd,m,w,l))return 0;
        if(m==WM_CAPTURECHANGED&&hwnd==self->sourceSurface){std::lock_guard<std::mutex> lock(self->mutex);if(self->touchbackInput.MouseHeld())self->touchbackInput.CancelMouse();}
        if(hwnd==self->sourceSurface||hwnd==self->toastSurface){
            if(self->interactionClosed)return 0;
            if(m==WM_LBUTTONDOWN||m==WM_LBUTTONDBLCLK){
                if((GetMessageExtraInfo()&0xFFFFFF00)==0xFF515700)return 0; // Ignore touch-promoted mouse copies.
                self->Reveal(hwnd,GET_X_LPARAM(l),GET_Y_LPARAM(l),false,true);self->SourceTap({GET_X_LPARAM(l),GET_Y_LPARAM(l)});return 0;
            }
            if(m==WM_MOUSEMOVE){self->Reveal(hwnd,GET_X_LPARAM(l),GET_Y_LPARAM(l),true);return 0;}
            if(m==WM_POINTERDOWN||m==WM_POINTERUPDATE||m==WM_POINTERUP||m==WM_POINTERCAPTURECHANGED){
                const auto id=GET_POINTERID_WPARAM(w);POINTER_INFO info{};
                if(m==WM_POINTERCAPTURECHANGED){
                    {std::lock_guard<std::mutex> lock(self->mutex);self->touchbackInput.CancelPointer(id);}
                    self->UpdateGestureHalo();
                    if(self->sourcePointer==id){self->sourcePointer=0;self->lastTapSide.reset();self->lastTapTarget.reset();}
                    return 0;
                }
                if(!GetPointerInfo(id,&info)||(info.pointerType!=PT_TOUCH&&info.pointerType!=PT_PEN))return 0;
                POINT p=info.ptPixelLocation;ScreenToClient(self->window,&p);
                const bool previewTap=self->sourcePointer==id||
                    (m==WM_POINTERDOWN&&(info.pointerFlags&POINTER_FLAG_PRIMARY)&&self->PreviewAt(p));
                if(self->TouchbackArmed()&&!previewTap){
                    if(info.pointerType==PT_TOUCH&&self->TouchbackEnabled()){self->TouchFrame(id);self->UpdateGestureHalo();}return 0;
                }
                if(m==WM_POINTERDOWN){
                    if(info.pointerFlags&POINTER_FLAG_PRIMARY){self->sourcePointer=id;self->touchOrigin=p;self->sourceMoved=false;self->Reveal(hwnd,p.x,p.y,false,true);}
                }else if(self->sourcePointer==id){
                    const int tolerance=static_cast<int>(12*GetDpiForWindow(hwnd)/96);
                    if(self->sourcePointer==id)self->sourceMoved=self->sourceMoved||std::abs(p.x-self->touchOrigin.x)>tolerance||std::abs(p.y-self->touchOrigin.y)>tolerance;
                    if(m==WM_POINTERUP){const bool canceled=(info.pointerFlags&POINTER_FLAG_CANCELED)!=0;if(self->sourcePointer==id){if(!self->sourceMoved&&!canceled)self->SourceTap(p);else {self->lastTapTarget.reset();self->lastTapSide.reset();}self->sourcePointer=0;}}
                }
                return 0;
            }
        }
        const bool main=hwnd==self->window.load();
        if(main&&(m==WM_ACTIVATE||m==WM_CANCELMODE||m==WM_SHOWWINDOW||m==WM_SIZE)&&GetEnvironmentVariableW(L"NEARCAST_TRACE_NATIVE_INPUT",nullptr,0))std::fprintf(stderr,"[input-trace] window message=%u w=%llu now=%llu foreground=%p owner=%p\n",m,std::uint64_t(w),TouchClockNowUs(),GetForegroundWindow(),hwnd);
        if(m==raiseMessage){self->Raise();return !self->interactionClosed;}
        if(m==showWebCastCodeMessage){
            if(self->interactionClosed||!self->show)return FALSE;
            {std::lock_guard<std::mutex> lock(self->mutex);self->codeBackend=self->pendingCodeBackend;
                self->displayedBackendCode=self->codeBackend=="local"?self->frame.localWebCastCode:self->codeBackend=="cloud"?self->frame.cloudWebCastCode:std::string{};
                self->displayedCodeLabel.clear();
                if(self->codeBackend.empty())for(const auto& entry:self->frame.pairing)if(entry.label.rfind("WebCast",0)==0&&!entry.code.empty()){
                    self->displayedCodeLabel=entry.label;self->displayedBackendCode=entry.code;break;}}
            if(!self->codeBackend.empty()&&self->displayedBackendCode.empty()){self->webcastCodeUntil=0;self->Refresh();return FALSE;}
            self->trustFingerprintUntil=0;
            self->webcastCodeUntil=GetTickCount64()+15000;self->Refresh();return self->webcastCodeToast.Visible();
        }
        if(m==showTrustFingerprintMessage){
            if(self->interactionClosed||!self->show)return FALSE;
            {std::lock_guard<std::mutex> lock(self->mutex);self->trustFingerprint=std::move(self->pendingTrustFingerprint);}
            if(self->trustFingerprint.empty())return FALSE;
            self->webcastCodeUntil=0;
            self->trustFingerprintUntil=GetTickCount64()+60000;self->Refresh();return self->trustFingerprintToast.Visible();
        }
        if(m==WM_CLOSE&&(main||hwnd==self->overlay)){self->Refresh();self->Hide();self->Refresh();return 0;}
        if(m==WM_SYSCOMMAND&&main&&(w&0xFFF0)==SC_MINIMIZE){self->Refresh();self->SuppressCurrentAdmissions(OperatorVisibility::Minimized);}
        if(m==WM_COMMAND&&main){
            if(LOWORD(w)==PresentationExitCommand){self->Exit();return 0;}
        }
        if(m==WM_ENDSESSION&&main&&w){self->Exit();return 0;}
        if(m==WM_NCCALCSIZE&&main&&w)return 0;
        // WM_NCCALCSIZE alone does not turn off DWM/classic frame painting.
        // The entire window is product-owned client content, including its bar.
        if(m==WM_NCPAINT&&main)return 0;
        if(m==WM_NCACTIVATE&&main)return TRUE;
        if(m==WM_DWMCOMPOSITIONCHANGED&&main){
            const DWMNCRENDERINGPOLICY policy=DWMNCRP_DISABLED;
            DwmSetWindowAttribute(hwnd,DWMWA_NCRENDERING_POLICY,&policy,sizeof(policy));return 0;
        }
        if(m==WM_GETMINMAXINFO&&main){
            auto* info=reinterpret_cast<MINMAXINFO*>(l);MONITORINFO monitor{sizeof(monitor)};
            if(GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor)){
                const RECT area=self->fullscreen?monitor.rcMonitor:monitor.rcWork;
                info->ptMaxPosition={area.left-monitor.rcMonitor.left,area.top-monitor.rcMonitor.top};
                info->ptMaxSize={area.right-area.left,area.bottom-area.top};
            }
            const unsigned dpi=GetDpiForWindow(hwnd);info->ptMinTrackSize={static_cast<LONG>(320*dpi/96),static_cast<LONG>(240*dpi/96)};return 0;
        }
        if((hwnd==self->overlay||hwnd==self->chromeDragSurface)&&m==WM_MOUSEACTIVATE){SetForegroundWindow(self->window);return MA_NOACTIVATE;}
        if(hwnd==self->overlay&&m==WM_PAINT){PAINTSTRUCT paint{};const auto dc=BeginPaint(hwnd,&paint);FillRect(dc,&paint.rcPaint,static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));EndPaint(hwnd,&paint);return 0;}
        if(hwnd==self->dragSurface||hwnd==self->chromeDragSurface){
            // This UI-thread child owns input even while the WebView is clipped
            // away or a GStreamer child owns the video area. Alpha is 1/255:
            // zero alpha would also remove this window from native hit testing.
            if(m==WM_LBUTTONDOWN||m==WM_LBUTTONDBLCLK){POINT p{};GetCursorPos(&p);self->BeginCaptionDrag(p);return 0;}
            if(m==WM_MOUSEMOVE){
                POINT p{};GetCursorPos(&p);
                if(self->captionActive&&!self->captionPointer){
                    if(GetAsyncKeyState(VK_LBUTTON)&0x8000)self->ContinueCaptionDrag(p);else self->CancelCaptionDrag();
                }else self->Reveal(hwnd,GET_X_LPARAM(l),GET_Y_LPARAM(l),true);
                return 0;
            }
            if(m==WM_LBUTTONUP){if(!self->captionPointer)self->CancelCaptionDrag();return 0;}
            if(m==WM_CANCELMODE){self->CancelCaptionDrag();return 0;}
            if(m==WM_CAPTURECHANGED){if(!self->captionPointer)self->CancelCaptionDrag();return 0;}
            if(m==WM_POINTERDOWN||m==WM_POINTERUPDATE||m==WM_POINTERUP||m==WM_POINTERCAPTURECHANGED){
                const UINT32 id=GET_POINTERID_WPARAM(w);POINTER_INFO info{};
                if(m==WM_POINTERUP||m==WM_POINTERCAPTURECHANGED){if(self->captionActive&&self->captionPointer==id)self->CancelCaptionDrag();return 0;}
                if(!GetPointerInfo(id,&info)||(info.pointerType!=PT_TOUCH&&info.pointerType!=PT_PEN))return 0;
                if(m==WM_POINTERDOWN){
                    if(info.pointerFlags&POINTER_FLAG_PRIMARY)self->BeginCaptionDrag(info.ptPixelLocation,id);
                }else if(self->captionActive&&self->captionPointer==id){
                    if((info.pointerFlags&POINTER_FLAG_INCONTACT)&&!(info.pointerFlags&POINTER_FLAG_CANCELED))self->ContinueCaptionDrag(info.ptPixelLocation);
                    else self->CancelCaptionDrag();
                }
                return 0;
            }
        }
        if(m==WM_NCHITTEST&&!self->fullscreen&&!IsZoomed(self->window)){
            POINT p{GET_X_LPARAM(l),GET_Y_LPARAM(l)};ScreenToClient(self->window,&p);RECT r{};GetClientRect(self->window,&r);
            const int edge=static_cast<int>(6*GetDpiForWindow(self->window)/96);const bool left=p.x<edge,right=p.x>=r.right-edge,top=p.y<edge,bottom=p.y>=r.bottom-edge;
            if(left||right||top||bottom){if(!main)return HTTRANSPARENT;return top?(left?HTTOPLEFT:right?HTTOPRIGHT:HTTOP):bottom?(left?HTBOTTOMLEFT:right?HTBOTTOMRIGHT:HTBOTTOM):left?HTLEFT:HTRIGHT;}
        }
        if(m==WM_ACTIVATE&&main){
            // Cross-thread activation notifications can arrive after focus has
            // already returned to this root. Do not revoke a live contact or
            // advance its history fence for that stale inactive/active pair.
            if(LOWORD(w)==WA_INACTIVE&&!self->InputWindowActive()){self->inputResumedAt=0;self->PauseTouchback();self->CancelCaptionDrag();self->chromeHeld=false;self->chromeUntil=0;}
            else if(LOWORD(w)!=WA_INACTIVE&&!self->inputResumedAt)self->inputResumedAt=TouchClockNowUs();
            self->Refresh();}
        if(main&&(m==WM_CANCELMODE||(m==WM_SHOWWINDOW&&!w)||(m==WM_SIZE&&w==SIZE_MINIMIZED)))self->PauseTouchback();
        if(main&&self->chromeShown&&(m==WM_ENTERSIZEMOVE||m==WM_MOVING||m==WM_EXITSIZEMOVE))self->chromeUntil=GetTickCount64()+chromeIdleMs;
        if(m==WM_PARENTNOTIFY&&main&&(LOWORD(w)==WM_LBUTTONDOWN||LOWORD(w)==WM_POINTERDOWN)){
            POINT click{GET_X_LPARAM(l),GET_Y_LPARAM(l)};
            if(LOWORD(w)==WM_POINTERDOWN)ScreenToClient(hwnd,&click);
            self->Reveal(hwnd,click.x,click.y);return 0;
        }
        if(m==WM_DESTROY&&hwnd==self->window.load()){PostQuitMessage(0);return 0;}
        if(m==WM_SIZE&&hwnd==self->window.load()&&self->overlay){if(w!=SIZE_MINIMIZED)self->Resize();else self->Refresh();return 0;}
        if(main&&m==WM_MOVE){self->SyncChrome();if(self->controller)self->controller->NotifyParentWindowPositionChanged();}
        if(main&&m==WM_SHOWWINDOW&&!w&&self->overlay){ShowWindow(self->overlay,SW_HIDE);self->HideChromeMaterials();}
        if(m==WM_DPICHANGED&&hwnd==self->window.load()){
            const auto* r=reinterpret_cast<RECT*>(l);SetWindowPos(hwnd,nullptr,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE);ApplyCurrentThemeIcon(hwnd);self->Resize();return 0;
        }
        if(main&&(m==WM_THEMECHANGED||(m==WM_SETTINGCHANGE&&(!l||wcscmp(reinterpret_cast<const wchar_t*>(l),L"ImmersiveColorSet")==0)))){ApplyCurrentThemeIcon(hwnd);return 0;}
        if(m==WM_KEYDOWN&&w==VK_ESCAPE&&self->touchbackHelpOpen){self->touchbackHelpOpen=false;self->Refresh();return 0;}
        if(m==WM_KEYDOWN&&w==VK_ESCAPE&&(self->layoutMenuOpen||self->meetingMenuOpen)){self->layoutMenuOpen=false;self->meetingMenuOpen=false;self->Refresh();return 0;}
        if(m==WM_KEYDOWN&&w==VK_ESCAPE&&self->TouchbackArmed()){self->ExitTouchback();self->Refresh();return 0;}
        if(m==WM_KEYDOWN&&((w==VK_F11)||(w==VK_ESCAPE&&self->fullscreen))){self->Fullscreen();return 0;}
        if(m==WM_LBUTTONDBLCLK&&hwnd==self->video.load()){self->Fullscreen();return 0;}
        if(m==WM_POINTERDOWN){
            POINTER_INPUT_TYPE type{};if(GetPointerType(GET_POINTERID_WPARAM(w),&type)&&(type==PT_TOUCH||type==PT_PEN)){
                POINT p{GET_X_LPARAM(l),GET_Y_LPARAM(l)};ScreenToClient(hwnd,&p);
                self->Reveal(hwnd,p.x,p.y);return 0;
            }
        }
        if(m==WM_LBUTTONDOWN||m==WM_MOUSEMOVE){
            self->Reveal(hwnd,GET_X_LPARAM(l),GET_Y_LPARAM(l),m==WM_MOUSEMOVE);if(m==WM_LBUTTONDOWN)return 0;
        }
        if(m==WM_TIMER||m==updateMessage){
            // Run the hold timer after queued pointer input on this UI thread.
            self->Refresh(main&&m==WM_TIMER&&w==refreshTimerId);
            return 0;
        }
        if(m==ackMessage){
            if(self->interactionClosed)return 0;
            std::vector<Acknowledgement> copy;
            {std::lock_guard<std::mutex> lock(self->mutex);copy.swap(self->acknowledgements);}
            for(const auto& a:copy)self->Post({{"type","ack"},{"requestId",a.id},
                {"accepted",a.accepted},{"noticeText",a.noticeText}});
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
        if(j.value("type",std::string{})=="touchback-notice"&&j.contains("message")&&j["message"].is_string()){
            ShowInputNotice({j["message"].get<std::string>().substr(0,240)},GetTickCount64());
            if(j.contains("target")){auto request=j;request["type"]="control";request["action"]="stop";request["requestId"]="notice";if(const auto target=ParsePresentationControl(request.dump()))inputFlashes[targetJson(target->target).dump()]={"warning",inputNoticeUntil};}
            Refresh();return S_OK;
        }
        if(j.value("type",std::string{})=="touchback-help"&&j.contains("open")&&j["open"].is_boolean()){
            touchbackHelpOpen=j["open"].get<bool>();
            if(touchbackHelpOpen){meetingMenuOpen=false;layoutMenuOpen=false;}
            Refresh();return S_OK;
        }
        if(j.value("type",std::string{})=="touchback-master"&&j.contains("enabled")&&j["enabled"].is_boolean()&&j.contains("requestId")&&j["requestId"].is_string()){
            bool accepted=false;const auto id=j["requestId"].get<std::string>();
            {std::lock_guard<std::mutex> lock(mutex);if(touchbackRequests.size()<32&&!id.empty()&&id.size()<=128){PresentationTouchbackRequest request;request.master=true;request.enabled=j["enabled"].get<bool>();request.requestId=id;touchbackRequests.push_back(std::move(request));accepted=true;}}
            if(!accepted)Post({{"type","ack"},{"requestId",id},{"accepted",false}});return S_OK;
        }
        if(j.value("type",nlohmann::json{})=="ready"){
            lastFrame.clear();Refresh();
            std::lock_guard<std::mutex> lock(mutex);startupDone=startupOk=true;ready.notify_all();return S_OK;
        }
        const bool modeRequest=j.value("type",nlohmann::json{})=="touchback-input-mode"&&j.contains("inputMode")&&j["inputMode"].is_string()&&ParseTouchbackInputMode(j["inputMode"].get<std::string>()).has_value();
        const auto gestureRequest=j.value("type",nlohmann::json{})=="touchback-gesture-settings"&&j.contains("gestureSettings")?ParseTouchMouseSettings(j["gestureSettings"].dump()):std::nullopt;
        if(modeRequest||gestureRequest||(j.value("type",nlohmann::json{})=="touchback-opt-in"&&j.contains("enabled")&&j["enabled"].is_boolean())){
            auto request=j;request["type"]="control";request["action"]="stop";
            if(auto parsed=ParsePresentationControl(request.dump())){
                bool accepted=false;
                std::string noticeText;
                const bool toggling=!modeRequest&&!gestureRequest;
                const bool enabling=toggling&&j["enabled"].get<bool>();
                {std::lock_guard<std::mutex> lock(mutex);
                    const auto region=std::find_if(frame.regions.begin(),frame.regions.end(),[&](const auto& row){
                        return row.target==parsed->target&&row.geometry.visible;
                    });
                    if(CurrentTarget(parsed->target)&&region!=frame.regions.end()){
                        const bool supported=SupportsTouchbackSource(*region);
                        if(enabling&&!supported)noticeText=TouchbackUnavailableText(ResolveLanguage(languageOverride.load()),
                            region->touchbackFirmwareNotice,region->touchbackFirmwareUnknown);
                        accepted=touchbackRequests.size()<32&&(supported||(toggling&&!enabling));
                    }
                    if(accepted)touchbackRequests.push_back({parsed->target,enabling,parsed->requestId,modeRequest?ParseTouchbackInputMode(j["inputMode"].get<std::string>()):std::nullopt,gestureRequest});
                }
                if(!accepted)Post({{"type","ack"},{"requestId",parsed->requestId},{"accepted",false},
                    {"noticeText",noticeText}});
            }return S_OK;
        }
        if(j.value("type",nlohmann::json{})=="reveal"&&j.contains("x")&&j.contains("y")&&j["x"].is_number()&&j["y"].is_number()){
            const double dpi=GetDpiForWindow(window)/96.0;
            const double x=j["x"].get<double>()*dpi,y=j["y"].get<double>()*dpi;
            if(std::isfinite(x)&&std::isfinite(y)&&std::abs(x)<INT_MAX&&std::abs(y)<INT_MAX)
                Reveal(window,static_cast<int>(x),static_cast<int>(y),j.value("motion",nlohmann::json{})==true);
            return S_OK;
        }
        if(j.value("type",nlohmann::json{})=="window-hold" && j.contains("held") && j["held"].is_boolean()){
            const bool held=j["held"].get<bool>();
            chromeHeld=held&&chromeShown;if(chromeHeld)chromeUntil=GetTickCount64()+chromeIdleMs;Refresh();return S_OK;
        }
        if(j.value("type",nlohmann::json{})=="layout-menu"&&j.contains("open")&&j["open"].is_boolean()){
            bool showLayout=false;{std::lock_guard<std::mutex> lock(mutex);showLayout=ShowLayoutSelector(topBar,frame);}
            layoutMenuOpen=chromeShown&&showLayout&&j["open"].get<bool>();if(layoutMenuOpen)meetingMenuOpen=false;
            chromeUntil=GetTickCount64()+chromeIdleMs;Refresh();return S_OK;
        }
        if(j.value("type",nlohmann::json{})=="meeting-menu"&&chromeShown&&topBar.showDebug&&j.contains("open")&&j["open"].is_boolean()){
            if(j.value("section",nlohmann::json{})=="layout"||j.value("section",nlohmann::json{})=="input")settingsSection=j["section"].get<std::string>();
            meetingMenuOpen=j["open"].get<bool>();if(meetingMenuOpen)layoutMenuOpen=false;chromeUntil=GetTickCount64()+chromeIdleMs;Refresh();Resize();return S_OK;
        }
        if(j.value("type",nlohmann::json{})=="receiver-language"){
            if(!chromeShown||!topBar.showDebug||!meetingMenuOpen||!j.contains("language")||!j["language"].is_string())return S_OK;
            const auto& selection=j["language"].get_ref<const std::string&>();
            if(selection=="system")languageOverride.store(std::nullopt);
            else {
                const auto selected=UiLanguageForTag(selection);
                if(selection!=UiLanguageTag(selected))return S_OK;
                languageOverride.store(selected);
            }
            chromeUntil=GetTickCount64()+chromeIdleMs;
            Refresh();return S_OK;
        }
        if(j.value("type",nlohmann::json{})=="source-expand"){
            // Use the same authoritative role transition as a source double tap.
            // The page never decides whether a target is primary or in Focus.
            auto request=j;request["type"]="control";request["action"]="primary";
            const auto parsed=ParsePresentationControl(request.dump());bool accepted=false,windowExpand=false;
            if(parsed){
                std::lock_guard<std::mutex> lock(mutex);
                if(!interactionClosed&&CurrentTarget(parsed->target)&&model.ControlAllowed(parsed->target,GetTickCount64())&&
                    parsed->expectedMeetingRevision==frame.meetingRevision&&
                    j.value("expectedSettingsRevision",nlohmann::json{})==frame.settingsRevision){
                    if(frame.supportsMeeting&&frame.meeting.enabled){
                        const auto action=PresentationDoubleClickAction(frame,parsed->target.session);
                        if(action&&commands.size()<32){auto c=*parsed;c.action=*action;commands.push_back(std::move(c));accepted=true;}
                    }else{windowExpand=true;accepted=true;}
                }
            }
            if(windowExpand)Fullscreen();
            if(!accepted||windowExpand)Post({{"type","ack"},{"requestId",j.value("requestId",nlohmann::json{})},{"accepted",accepted}});
            lastTapTarget.reset();lastTapSide.reset();return S_OK;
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
            {std::lock_guard<std::mutex> lock(mutex);
            const bool publicLayoutSetting=layoutMenuOpen&&chromeShown&&ShowLayoutSelector(topBar,frame)&&
                (c->settingField=="layoutMode"||c->settingField=="presentationAutoEnter"||c->settingField=="presentationMode"||c->settingField=="presentationAutoTouchback");
            if(!interactionClosed&&commands.size()<32&&
                ((!c->settingField.empty()&&frame.supportsMeeting&&
                  (topBar.showDebug||publicLayoutSetting)&&
                  (c->settingField!="presentationAutoTouchback"||ShowAutoTouchback(frame))&&
                  c->expectedSettingsRevision==frame.settingsRevision)||
                 (c->settingField.empty()&&CurrentTarget(c->target)&&
                  (c->expectedMeetingRevision?*c->expectedMeetingRevision==frame.meetingRevision:model.ControlAllowed(c->target,GetTickCount64()))))){commands.push_back(*c);accepted=true;}}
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
        WNDCLASSW dragClass=wc;dragClass.lpszClassName=L"NearCastPresentationDragSurface";
        RegisterClassW(&dragClass);
        WNDCLASSW gestureClass=wc;gestureClass.lpszClassName=L"NearCastPresentationGestureSurface";
        RegisterClassW(&gestureClass);
        WNDCLASSW toastClass=wc;toastClass.lpszClassName=L"NearCastPresentationToastInput";
        RegisterClassW(&toastClass);
        HWND main=CreateWindowExW(0,wc.lpszClassName,L"NearHub Cast Reciever",(WS_OVERLAPPEDWINDOW&~WS_CAPTION)|WS_CLIPCHILDREN,
            CW_USEDEFAULT,CW_USEDEFAULT,1296,759,nullptr,nullptr,wc.hInstance,this);window=main;
        if(main)ApplyCurrentThemeIcon(main);
        video=CreateWindowExW(0,wc.lpszClassName,L"NearHub Cast native video",WS_CHILD|WS_VISIBLE|WS_CLIPSIBLINGS,0,0,1280,720,main,nullptr,wc.hInstance,this);
        // A child WebView backdrop cannot sample the separate native video.
        // An owned, non-activating chrome window lets DWM blur that live surface.
        // The owner still controls visibility, focus, lifetime and client geometry.
        overlay=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,wc.lpszClassName,L"NearHub Cast presentation controls",WS_POPUP|WS_CLIPCHILDREN,0,0,1280,720,main,nullptr,wc.hInstance,this);
        MARGINS glass{-1,-1,-1,-1};DwmExtendFrameIntoClientArea(overlay,&glass);
        sourceSurface=CreateWindowExW(WS_EX_LAYERED,gestureClass.lpszClassName,L"NearHub Cast presentation gestures",WS_CHILD|WS_VISIBLE|WS_CLIPSIBLINGS,0,0,1280,720,main,nullptr,wc.hInstance,this);
        if(sourceSurface){SetLayeredWindowAttributes(sourceSurface,0,1,LWA_ALPHA);SetWindowRgn(sourceSurface,CreateRectRgn(0,0,0,0),TRUE);}
        toastSurface=CreateWindowExW(WS_EX_LAYERED,toastClass.lpszClassName,L"NearHub Cast toast input",WS_CHILD|WS_VISIBLE|WS_CLIPSIBLINGS,0,0,1280,720,overlay,nullptr,wc.hInstance,this);
        if(toastSurface){SetLayeredWindowAttributes(toastSurface,0,1,LWA_ALPHA);SetWindowRgn(toastSurface,CreateRectRgn(0,0,0,0),TRUE);}
        dragSurface=CreateWindowExW(WS_EX_LAYERED,dragClass.lpszClassName,L"",WS_CHILD|WS_VISIBLE|WS_CLIPSIBLINGS,
            0,0,0,0,main,nullptr,wc.hInstance,this);
        chromeDragSurface=CreateWindowExW(WS_EX_LAYERED,dragClass.lpszClassName,L"NearHub Cast visible caption",WS_CHILD|WS_VISIBLE|WS_CLIPSIBLINGS,
            0,0,0,0,overlay,nullptr,wc.hInstance,this);
        if(chromeDragSurface)SetLayeredWindowAttributes(chromeDragSurface,0,1,LWA_ALPHA);
        const bool inputReady=dragSurface&&SetLayeredWindowAttributes(dragSurface,0,1,LWA_ALPHA);
        if(!main||!video.load()||!overlay||!inputReady||!chromeDragSurface||!toastSurface){const auto reason="Presentation window creation failed: "+std::to_string(GetLastError());Fail(reason.c_str());if(main)DestroyWindow(main);CoUninitialize();return;}
        // CreateWindow adds WS_CAPTION to a non-popup overlapped window even
        // when omitted from the requested style. Remove that actual style too.
        SetWindowLongPtrW(main,GWL_STYLE,GetWindowLongPtrW(main,GWL_STYLE)&~WS_CAPTION);
        SetWindowLongPtrW(main,GWL_EXSTYLE,GetWindowLongPtrW(main,GWL_EXSTYLE)&~WS_EX_WINDOWEDGE);
        const DWMNCRENDERINGPOLICY policy=DWMNCRP_DISABLED;
        DwmSetWindowAttribute(main,DWMWA_NCRENDERING_POLICY,&policy,sizeof(policy));
        SetWindowPos(main,nullptr,0,0,0,0,SWP_FRAMECHANGED|SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        if(!InitializeSelfCaptureGuard(main)||!InitializeSelfCaptureGuard(overlay)){
            Fail(("Self-capture guard unavailable: "+std::to_string(GetLastError())).c_str());DestroyWindow(main);CoUninitialize();return;
        }
        SetWindowRgn(overlay,CreateRectRgn(0,0,0,0),TRUE);
        if(startupFullscreen)Fullscreen();
        wchar_t exe[MAX_PATH]{};GetModuleFileNameW(nullptr,exe,MAX_PATH);std::wstring path(exe);path.resize(path.find_last_of(L"\\/")+1);
        const auto packagedLoader=path+L"runtime\\webview2\\WebView2Loader.dll";
        loader=LoadLibraryExW(packagedLoader.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if(!loader) {
            path+=L"WebView2Loader.dll"; // Independent engineering/test outputs.
            loader=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        }
        using Create=HRESULT(STDAPICALLTYPE*)(PCWSTR,PCWSTR,ICoreWebView2EnvironmentOptions*,ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
        auto create=loader?reinterpret_cast<Create>(GetProcAddress(loader,"CreateCoreWebView2EnvironmentWithOptions")):nullptr;
        wchar_t local[MAX_PATH]{};GetEnvironmentVariableW(L"LOCALAPPDATA",local,MAX_PATH);std::wstring profile=std::wstring(local)+L"\\NearCast\\WebView2";
        // Explicit process-local engineering override keeps isolated tests out
        // of an operator's live WebView profile; normal product default is unchanged.
        std::wstring isolated(32768,L'\0');const auto isolatedSize=GetEnvironmentVariableW(L"NEARCAST_WEBVIEW_PROFILE_ROOT",isolated.data(),static_cast<DWORD>(isolated.size()));
        if(isolatedSize&&isolatedSize<isolated.size()){isolated.resize(isolatedSize);profile=std::move(isolated);}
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
                                if(kind==COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN&&(key==VK_F11||(key==VK_ESCAPE&&(touchbackHelpOpen||layoutMenuOpen||meetingMenuOpen||fullscreen||TouchbackArmed())))){a->put_Handled(TRUE);PostMessageW(window,WM_KEYDOWN,key,0);}return S_OK;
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
        if(!interactionClosed)SetTimer(main,refreshTimerId,50,nullptr);
        MSG m{};while(GetMessageW(&m,nullptr,0,0)>0){TranslateMessage(&m);DispatchMessageW(&m);}
        gestureHalo.Stop();passwordToast.Stop();webcastCodeToast.Stop();trustFingerprintToast.Stop();
        menuBackdrop.Stop();
        if(controller)controller->Close();webview.Reset();controller.Reset();environment.Reset();
        if(appliedHitRegion)DeleteObject(appliedHitRegion);appliedHitRegion=nullptr;
        if(sourceHitRegion)DeleteObject(sourceHitRegion);sourceHitRegion=nullptr;sourceSurface=nullptr;toastSurface=nullptr;
        if(loader)FreeLibrary(loader);loader=nullptr;window=nullptr;video=nullptr;overlay=nullptr;dragSurface=nullptr;chromeDragSurface=nullptr;CoUninitialize();
    }
};
PresentationControlsHost::PresentationControlsHost():impl_(std::make_unique<Impl>()){}
PresentationControlsHost::~PresentationControlsHost(){Stop();}
bool PresentationControlsHost::Start(bool allowDisplay,PresentationTopBarOptions topBar,bool startupFullscreen){
    if(impl_->thread.joinable())return false;
    impl_->show=allowDisplay;impl_->topBar=topBar;impl_->startupFullscreen=startupFullscreen;
    impl_->thread=std::thread([this]{impl_->Run();});
    std::unique_lock<std::mutex> lock(impl_->mutex);
    if(!impl_->ready.wait_for(lock,std::chrono::seconds(15),[this]{return impl_->startupDone;}))impl_->error="WebView2 initialization timed out: "+impl_->startupStage;
    const bool ok=impl_->startupOk;lock.unlock();if(!ok)Stop();return ok;
}
bool PresentationControlsHost::SetTopBarOptions(PresentationTopBarOptions options){
    const HWND hwnd=impl_->window.load();
    if(!hwnd||impl_->interactionClosed)return false;
    return SendMessageW(hwnd,topBarOptionsMessage,static_cast<WPARAM>(options.trigger),
        (options.showLayout?topBarLayout:0)|(options.showDebug?topBarDebug:0)|
        (options.showMinimize?topBarMinimize:0)|(options.showMaximize?topBarMaximize:0)|
        (options.showCastCode?topBarCastCode:0)|(options.showBackground?topBarBackground:0))!=0;
}
UiLanguage PresentationControlsHost::Language() const{
    return Impl::ResolveLanguage(impl_->languageOverride.load());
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
bool PresentationControlsHost::ControlsVisible()const{return !impl_->interactionClosed&&impl_->chromeShown;}
PresentationWindowState PresentationControlsHost::WindowState()const{
    const HWND hwnd=impl_->window.load();const bool exists=hwnd && IsWindow(hwnd);
    return {exists,exists&&IsWindowVisible(hwnd)&&!IsIconic(hwnd),exists&&IsIconic(hwnd),exists&&IsZoomed(hwnd),exists&&impl_->fullscreen.load()};
}
bool PresentationControlsHost::RaiseWindow(){
    const HWND hwnd=impl_->window.load();if(!hwnd||impl_->interactionClosed)return false;
    DWORD_PTR result=0;return SendMessageTimeoutW(hwnd,raiseMessage,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,2000,&result)!=0 && result!=0;
}
bool PresentationControlsHost::ShowWebCastCode(const std::string& backend){
    if(!backend.empty()&&backend!="local"&&backend!="cloud")return false;
    const HWND hwnd=impl_->window.load();if(!hwnd||impl_->interactionClosed)return false;
    {std::lock_guard<std::mutex> lock(impl_->mutex);impl_->pendingCodeBackend=backend;}
    DWORD_PTR result=0;return SendMessageTimeoutW(hwnd,showWebCastCodeMessage,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,2000,&result)!=0&&result!=0;
}
bool PresentationControlsHost::ShowWebCastTrustFingerprint(const std::string& fingerprint){
    if(fingerprint.size()!=64||!std::all_of(fingerprint.begin(),fingerprint.end(),[](unsigned char c){return (c>='0'&&c<='9')||(c>='A'&&c<='F');}))return false;
    const HWND hwnd=impl_->window.load();if(!hwnd||impl_->interactionClosed)return false;
    {std::lock_guard<std::mutex> lock(impl_->mutex);impl_->pendingTrustFingerprint=fingerprint;}
    DWORD_PTR result=0;return SendMessageTimeoutW(hwnd,showTrustFingerprintMessage,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,2000,&result)!=0&&result!=0;
}
bool PresentationControlsHost::SetTouchbackEnabled(const nearcast::presentation::PresentationControlTarget& target,bool enabled,std::size_t maxContacts,axent::input::Limits limits,TouchbackInputMode mode,TouchMouseSettings settings){
    const HWND hwnd=impl_->window.load();if(!hwnd||impl_->interactionClosed)return false;
    {std::lock_guard<std::mutex> lock(impl_->mutex);impl_->pendingTouchbackTarget=target;impl_->pendingTouchbackTargetEnabled=enabled;impl_->pendingTouchbackContacts=maxContacts;impl_->pendingTouchbackLimits=limits;impl_->pendingTouchbackMode=mode;impl_->pendingGestureSettings=settings;}
    DWORD_PTR result=0;return SendMessageTimeoutW(hwnd,touchbackSetMessage,enabled?1:0,1,SMTO_ABORTIFHUNG|SMTO_BLOCK,2000,&result)!=0&&result!=0;
}
bool PresentationControlsHost::SetGestureSettings(const nearcast::presentation::PresentationControlTarget& target,const TouchMouseSettings& settings){
    const HWND hwnd=impl_->window.load();if(!hwnd||impl_->interactionClosed)return false;
    {std::lock_guard<std::mutex> lock(impl_->mutex);if(!impl_->CurrentTarget(target)||!impl_->touchbackInput.SetGestureSettings(target,settings))return false;}
    PostMessageW(hwnd,updateMessage,0,0);return true;
}
bool PresentationControlsHost::TouchbackEnabled(const nearcast::presentation::PresentationControlTarget& target) const{
    std::lock_guard<std::mutex> lock(impl_->mutex);return impl_->touchbackInput.Enabled() && impl_->touchbackInput.TargetEnabled(target);
}
bool PresentationControlsHost::TouchbackArmed(const nearcast::presentation::PresentationControlTarget& target) const{
    std::lock_guard<std::mutex> lock(impl_->mutex);return impl_->touchbackInput.TargetArmed(target);
}
std::string PresentationControlsHost::Error()const{std::lock_guard<std::mutex> lock(impl_->mutex);return impl_->error;}
void PresentationControlsHost::Update(ControlsFrame frame){
    std::lock_guard<std::mutex> lock(impl_->mutex);if(impl_->interactionClosed)return;impl_->frame=std::move(frame);
    impl_->commands.erase(std::remove_if(impl_->commands.begin(),impl_->commands.end(),[&](const auto& c){
        return c.settingField.empty()&&!impl_->CurrentTarget(c.target);
    }),impl_->commands.end());
    if(!impl_->updatePending){impl_->updatePending=true;PostMessageW(impl_->window,updateMessage,0,0);}
}
void PresentationControlsHost::SetTouchbackMasterEnabled(bool enabled){
    {std::lock_guard<std::mutex> lock(impl_->mutex);impl_->frame.touchbackMasterEnabled=enabled;
        if(!enabled){impl_->touchbackInput.SetEnabled(false);impl_->touchbackInput.TakeSamples();}}
    if(const auto window=impl_->window.load())PostMessageW(window,updateMessage,0,0);
}
std::vector<PresentationControlCommand> PresentationControlsHost::TakeCommands(){
    std::lock_guard<std::mutex> lock(impl_->mutex);std::vector<PresentationControlCommand> result(impl_->commands.begin(),impl_->commands.end());impl_->commands.clear();return result;
}
std::vector<PresentationTouchSample> PresentationControlsHost::TakeTouchSamples(){
    std::lock_guard<std::mutex> lock(impl_->mutex);auto samples=impl_->touchbackInput.TakeSamples();
    if(!samples.empty()&&GetEnvironmentVariableW(L"NEARCAST_TRACE_NATIVE_INPUT",nullptr,0))for(const auto& sample:samples){std::fprintf(stderr,"[input-trace] output type=%d contacts=%zu\n",int(sample.inputType),sample.contacts.size());for(const auto& c:sample.contacts)std::fprintf(stderr,"[input-trace] output contact=%u phase=%d\n",c.contactId,int(c.phase));}
    return samples;
}
std::string PresentationControlsHost::ScrollDiagnosticsJson()const{
    std::lock_guard<std::mutex> lock(impl_->mutex);return impl_->touchbackInput.ScrollDiagnosticsJson();
}
std::vector<PresentationTouchbackRequest> PresentationControlsHost::TakeTouchbackRequests(){
    std::lock_guard<std::mutex> lock(impl_->mutex);std::vector<PresentationTouchbackRequest> result;result.swap(impl_->touchbackRequests);return result;
}
void PresentationControlsHost::Acknowledge(const std::string& id,bool accepted,std::string noticeText){
    std::lock_guard<std::mutex> lock(impl_->mutex);if(impl_->interactionClosed)return;impl_->acknowledgements.push_back({id,accepted,std::move(noticeText)});PostMessageW(impl_->window,ackMessage,0,0);
}
}
