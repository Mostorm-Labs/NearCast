#pragma once
#include "ui/ReceiverLocalization.h"
#include "presentation/PresentationControl.h"
#include "presentation/GridLayoutEngine.h"
#include "presentation/MeetingPresentationPolicy.h"
#include "presentation/PresentationLayoutEngine.h"
#include <axent/input/input_stream.hpp>
#include <optional>
#include <cstdint>
#include <string>
#include <vector>
#include <map>
#include <deque>
#include <set>

namespace nearcast::ui {
enum class TouchbackInputMode { Native, TouchToMouse };
inline constexpr auto DefaultTouchbackInputMode=TouchbackInputMode::TouchToMouse;
// Product preference only; source eligibility and input authorization remain
// independent. NA20 retains the gesture default.
inline TouchbackInputMode DefaultTouchbackInputModeForPlatform(const std::string& platform){return platform=="android"?TouchbackInputMode::Native:DefaultTouchbackInputMode;}
inline const char* TouchbackInputModeName(TouchbackInputMode mode){return mode==TouchbackInputMode::TouchToMouse?"touch-to-mouse":"native";}
inline std::optional<TouchbackInputMode> ParseTouchbackInputMode(const std::string& mode){if(mode=="native")return TouchbackInputMode::Native;if(mode=="touch-to-mouse")return TouchbackInputMode::TouchToMouse;return {};}
// Product gesture preferences.
inline constexpr std::uint32_t TouchMouseSelectionHoldMs=1000;
struct TouchMouseSettings {
    double scrollSpeed=1;
    bool reverseScroll=true,feedback=true;
    bool operator==(const TouchMouseSettings& other) const {return scrollSpeed==other.scrollSpeed&&reverseScroll==other.reverseScroll&&feedback==other.feedback;}
};
std::string TouchMouseSettingsJson(const TouchMouseSettings&);
std::optional<TouchMouseSettings> ParseTouchMouseSettings(const std::string&);
enum class TouchMouseFeedbackStage { Holding, Dragging, Scrolling, TwoFinger, Tap, RightClick };
struct TouchMouseFeedback {
    TouchMouseFeedbackStage stage=TouchMouseFeedbackStage::Holding;
    double x=0,y=0,progress=0,opacity=1,scrollAngleDegrees=0;
};
struct ControlRect { double x=0,y=0,width=0,height=0; };
struct ControlsRegion {
    nearcast::presentation::PresentationControlTarget target;
    nearcast::presentation::SlotGeometry geometry;
    bool enabled=false, effective=false;
    bool audioLocked=false;
    std::string protocol;
    std::optional<std::uint64_t> admissionSequence;
    bool touchbackOptIn=false,touchbackRequested=false,touchbackEffective=false;
    std::string touchbackState="inactive",touchbackReason;
    std::string touchbackRevision="0",touchbackFormat;
    std::optional<std::uint32_t> touchbackStreamId;
    std::vector<std::string> touchbackInputTypes;
    // The compositor keeps each source's aspect ratio inside its slot. A
    // zero value means that the decoded source ratio is not available yet.
    double sourceAspectRatio=0.0;
    // Populated by the product owner only after the authenticated input
    // capability/source binding is valid. Source classification alone cannot
    // authorize input, and missing WebCast metadata stays unknown.
    bool touchbackSupported=false;
    TouchbackInputMode inputMode=DefaultTouchbackInputMode;
    TouchMouseSettings gestureSettings;
    bool desktopSource=false; // Full-screen native client, including Android.
    std::string sourceInfoJson;
    bool touchbackSourceSupported=false;
    bool gestureControlSupported=true;
    std::string touchbackSourcePlatform;
    std::uint64_t touchbackActivation=0;
    std::string touchbackFirmwareNotice;
    bool touchbackFirmwareUnknown=false;
    bool nativeWebCastApp=false;
};
struct PresentationInputNotice {
    std::string text;
    const char* localizationKey=nullptr;
    bool offerHelp=false;
    bool Empty() const { return !localizationKey && text.empty(); }
    std::string Text(UiLanguage language) const { return localizationKey ? ReceiverText(language, localizationKey) : text; }
};
PresentationInputNotice TakeTouchbackCompatibilityNotice(const ControlsRegion&, std::uint64_t& announcedActivation);
inline bool SupportsTouchbackSource(const ControlsRegion& region){
    return (region.protocol=="webcast"&&region.desktopSource)||(region.protocol=="hid"&&(region.touchbackSourceSupported||region.touchbackSupported));
}
inline bool SupportsTouchback(const ControlsRegion& region) {
    return (region.protocol=="webcast"&&region.desktopSource&&region.touchbackSupported) || (region.protocol=="hid" && region.touchbackSupported);
}
// Private display payload. Never include these fields in ordinary diagnostics.
struct PairingCodeEntry { std::string label,code,status; };
inline constexpr int PairingStripHeightDip=56;
std::vector<PairingCodeEntry> AirPlayPasswordEntries(const std::vector<PairingCodeEntry>&);
struct ControlsFrame {
    double canvasWidth=1280,canvasHeight=720;
    std::vector<ControlsRegion> regions;
    std::vector<PairingCodeEntry> pairing;
    std::string localWebCastCode,cloudWebCastCode;
    // Stable display-request identities only, never passwords. A retained
    // authentication challenge can have another occurrence on a new verified
    // transport; ordinary frame refreshes retain the same occurrence.
    std::vector<std::string> incomingRequests;
    // Exact WebCast peer/generation identities, never credentials. These are
    // waiting UI activity, not media slots or admitted/presented sessions.
    std::vector<std::string> waitingShares;
    // Private AirPlay challenges only. The shared display lease gates both the
    // non-activating popup and top-bar content without revealing that bar.
    std::vector<PairingCodeEntry> airplayPasswords;
    nearcast::presentation::MeetingSettings meeting;
    std::optional<nearcast::presentation::SessionKey> primary;
    std::optional<nearcast::presentation::SessionKey> preferredPrimary;
    nearcast::presentation::LayoutMode contentAdaptation=nearcast::presentation::LayoutMode::AutoFitContent;
    nearcast::presentation::MeetingView meetingView=nearcast::presentation::MeetingView::Split;
    std::uint64_t meetingRevision=0;
    std::string settingsRevision="0";
    std::uint32_t sidebarPage=0,sidebarPageCount=1;
    std::uint32_t presentationCapacity=1;
    bool supportsMeeting=false,canPersist=false;
    bool presentationSelected=false;
    bool touchbackMasterEnabled=true;
    std::uint64_t touchbackMasterRevision=0;
};
enum class PresentationTouchPhase { Down, Move, Up, Cancel };
struct PresentationTouchEvent {
    nearcast::presentation::PresentationControlTarget target;
    PresentationTouchPhase phase = PresentationTouchPhase::Move;
    std::uint16_t contactId = 0;
    double x = 0.0; // normalized content coordinates in [0, 1]
    double y = 0.0;
};
struct PresentationTouchPoint {
    std::uint32_t pointerId=0;
    PresentationTouchPhase phase=PresentationTouchPhase::Move;
    double x=0,y=0;
};
struct PresentationTouchSample {
    nearcast::presentation::PresentationControlTarget target;
    std::uint64_t timeUs=0;
    std::vector<PresentationTouchEvent> contacts;
    axent::input::Type inputType=axent::input::Type::Touch;
    axent::input::Mouse mouse;
};
struct PresentationTouchbackRequest {
    nearcast::presentation::PresentationControlTarget target;
    bool enabled=false;
    std::string requestId;
    std::optional<TouchbackInputMode> inputMode;
    std::optional<TouchMouseSettings> gestureSettings;
    bool master=false;
};
// Project a native performance-counter timestamp onto the capture clock.
inline constexpr std::uint64_t PresentationTouchClockToleranceUs=1'000;
// Allow bounded Windows timestamp conversion skew; reject larger future offsets,
// missing, stale (>60s) and overflowing values.
std::optional<std::uint64_t> PresentationTouchSampleTimeUs(std::uint64_t eventCounter,std::uint64_t nowCounter,std::uint64_t frequency);
// Receiver-local opt-in and contact ownership. No transport or sender authority
// is inferred here. Coordinates are physical client pixels, below local chrome.
class PresentationTouchbackInput {
public:
    void Update(const ControlsFrame&,double width,double height,double headerHeight=PairingStripHeightDip,double dpiScale=1.0);
    bool Available() const { return available_; }
    bool Enabled() const { return enabled_&&inputActive_&&available_; }
    bool Armed() const { return enabled_; }
    void SetInputActive(bool active,std::uint64_t resumedAtUs=0);
    bool SetEnabled(bool);
    bool SetTargetEnabled(const nearcast::presentation::PresentationControlTarget&, bool,std::size_t maxContacts=32,std::uint64_t armedAtUs=0,axent::input::Limits limits={},TouchbackInputMode mode=TouchbackInputMode::Native,TouchMouseSettings settings={});
    bool TargetEnabled(const nearcast::presentation::PresentationControlTarget&) const;
    bool TargetArmed(const nearcast::presentation::PresentationControlTarget&) const;
    void CancelAll();
    void CancelPointer(std::uint32_t pointerId);
    void Sample(std::uint64_t frameId,std::uint64_t timeUs,const std::vector<PresentationTouchPoint>&);
    void Mouse(std::uint64_t timeUs,axent::input::MouseKind,double x,double y,std::uint32_t physicalButtons,std::uint16_t modifiers=0,std::int32_t wheelX=0,std::int32_t wheelY=0);
    void ArmMouse(std::uint32_t physicalButtons);
    void Advance(std::uint64_t timeUs);
    bool SetGestureSettings(const nearcast::presentation::PresentationControlTarget&,const TouchMouseSettings&);
    std::optional<TouchMouseFeedback> GestureFeedback(std::uint64_t timeUs) const;
    void CancelMouse();
    bool MouseOwned() const { return mouse_.has_value(); }
    std::uint32_t OwnedMouseButtons() const { return mouse_?mouse_->state.buttons:0; }
    bool MouseHeld() const { return mouse_&&mouse_->state.buttons; }
    std::vector<PresentationTouchSample> TakeSamples();
    std::string ScrollDiagnosticsJson()const;
private:
    struct ScrollDiagnostics{std::uint64_t samples=0;double positiveX=0,negativeX=0,positiveY=0,negativeY=0;};
    ScrollDiagnostics scrollMotion_,scrollGenerated_;
    double scrollLastSpeed_=0,scrollLastDpi_=0;
    void Pointer(PresentationTouchPhase,std::uint32_t contactId,double x,double y);
    std::vector<PresentationTouchEvent> DrainChanges();
    struct Contact { PresentationTouchEvent event; ControlRect area; };
    ControlsFrame frame_;
    double width_=0,height_=0,headerHeight_=PairingStripHeightDip,dpiScale_=1;
    bool available_=false,eligible_=false,enabled_=false,targetScoped_=false,inputActive_=true;
    std::map<std::uint32_t,Contact> contacts_;
    std::vector<nearcast::presentation::PresentationControlTarget> enabledTargets_;
    std::vector<PresentationTouchEvent> events_;
    std::vector<PresentationTouchSample> samples_;
    std::map<std::uint32_t,std::uint16_t> nativeContacts_;
    std::uint64_t lastSampleTime_=0,lastTouchTime_=0,touchCaptureTime_=0;
    std::deque<std::uint64_t> recentSamples_;
    struct TargetLimit{nearcast::presentation::PresentationControlTarget target;std::size_t contacts;std::uint64_t armedAt;axent::input::Limits input;TouchbackInputMode mode=TouchbackInputMode::Native;TouchMouseSettings settings;};
    std::vector<TargetLimit> targetLimits_;
    struct MouseOwner{nearcast::presentation::PresentationControlTarget target;ControlRect area;axent::input::Limits limits;axent::input::Mouse state;};
    std::optional<MouseOwner> mouse_;
    std::uint32_t ignoredMouseButtons_=0;
    struct GestureFinger {double startX,startY,x,y;bool active=true;};
    enum class GestureKind { Candidate, Scroll, Drag, TwoTap, TwoFingerMotion };
    enum class ScrollAxis { Pending, Horizontal, Vertical, Free };
    struct Gesture {
        nearcast::presentation::PresentationControlTarget target;ControlRect area;axent::input::Limits limits;
        std::map<std::uint32_t,GestureFinger> fingers;std::uint64_t started=0;TouchMouseSettings settings;
        GestureKind kind=GestureKind::Candidate;ScrollAxis scrollAxis=ScrollAxis::Pending;
        double scrollAngleDegrees=0;
        double anchorX=0,anchorY=0,lastX=0,lastY=0,remainderX=0,remainderY=0;
    };
    std::optional<Gesture> gesture_;
    struct GestureNotice {
        nearcast::presentation::PresentationControlTarget target;
        TouchMouseFeedback feedback;
        std::uint64_t started,duration;
    };
    std::optional<GestureNotice> gestureNotice_;
    std::set<std::uint32_t> ignoredTouches_;
    bool ConvertSample(std::uint64_t,const std::vector<PresentationTouchPoint>&,std::vector<PresentationTouchPoint>&);
    void CancelGesture();
    void ShowGestureNotice(TouchMouseFeedback,std::uint64_t time,std::uint64_t duration);
    void GestureMouse(std::uint64_t,axent::input::MouseKind,double,double,std::uint32_t=0,std::int32_t=0,std::int32_t=0);
    void EmitMouse(std::uint64_t,axent::input::Mouse);
    void EmitSample(std::uint64_t,const std::vector<PresentationTouchEvent>&);
    ControlRect Area(const ControlsRegion&) const;
};
std::optional<nearcast::presentation::PresentationControlAction> PresentationDoubleClickAction(const ControlsFrame&,const nearcast::presentation::SessionKey&);
bool PresentationSourceExpanded(const ControlsFrame&,const nearcast::presentation::SessionKey&,bool windowFullscreen);
std::vector<PairingCodeEntry> PairingDisplayEntries(const ControlsFrame&,bool airplayDisplayActive);
ControlRect PairingBannerRect(std::size_t count,double width,double height,unsigned dpi);
ControlRect WindowToolbarRect(double width,double height,unsigned dpi);
ControlRect AirPlayPasswordBannerRect(std::size_t count,double width,double height,unsigned dpi);
inline constexpr double TouchbackHelpActionHeightDip=40;
ControlRect PresentationViewToastRect(double width,double height,unsigned dpi,bool hasMessage=false,bool helpAction=false);
ControlRect PresentationTouchbackHelpRect(double width,double height,unsigned dpi);
ControlRect PresentationMenuRect(bool presentation,double width,double height,unsigned dpi,double requestedHeightDip=0);
ControlRect PresentationLayoutMenuRect(double width,double height,unsigned dpi,bool showAutoTouchback=false);
// Observes committed admissions, independent of resize/layout/lifecycle recovery.
class FocusAdmissionNotice {
public:
    void Update(const ControlsFrame&,std::uint64_t now);
    std::string Text(std::uint64_t now,UiLanguage language=UiLanguage::English) const;
private:
    struct Admission {
        nearcast::presentation::SessionKey session;
        std::string name;
    };
    bool initialized_=false,wasFocus_=false;
    std::uint64_t lifecycle_=0,admissionFloor_=0,until_=0;
    std::vector<Admission> admissions_;
};
ControlRect WebCastWaitingRect(bool hasMedia,std::size_t pairingCount,double width,double height,unsigned dpi);
struct SidebarShortcut {
    nearcast::presentation::MeetingSidebar side;
    ControlRect edge;
};
std::vector<SidebarShortcut> PresentationSidebarShortcuts(const ControlsFrame&,double width,double height,unsigned dpi);
enum class PresentationWindowAction { Minimize, ToggleMaximize, ToggleFullscreen, Hide, Drag };
std::optional<PresentationWindowAction> ParsePresentationWindowAction(const std::string& message);
struct ControlsRow {
    ControlsRegion region;
    ControlRect area,toolbar;
    bool visible=false;
    std::uint64_t until=0;
    bool held=false;
    std::uint64_t blockedUntil=0;
};
// Figma 6849:1770 at 1/3 scale: right-centered expand/input/audio/stop rail.
inline constexpr double SourceControlButtonDip=40,SourceControlGapDip=40.0/3,SourceControlInsetDip=16;
inline constexpr double SourceControlsWidthDip=SourceControlButtonDip;
inline constexpr double SourceControlsHeightDip=4*SourceControlButtonDip+3*SourceControlGapDip;
inline ControlRect SourceControlButtonRect(const ControlsRow& row,unsigned index){
    const auto scale=row.toolbar.width/SourceControlsWidthDip;
    return {row.toolbar.x,row.toolbar.y+index*(SourceControlButtonDip+SourceControlGapDip)*scale,SourceControlButtonDip*scale,SourceControlButtonDip*scale};
}
struct PresentationControlCommand {
    nearcast::presentation::PresentationControlTarget target;
    nearcast::presentation::PresentationControlAction action{};
    bool enabled=false;
    std::string requestId;
    std::optional<std::uint64_t> expectedMeetingRevision;
    std::optional<std::uint32_t> sidebarPage;
    std::string settingField,settingValue,expectedSettingsRevision;
    // A native preview gesture can request control only within the same
    // continuous master-on period, even if focus waits in the command queue.
    std::optional<std::uint64_t> sidebarDoubleClickMasterRevision;
};
std::optional<PresentationControlCommand> ParsePresentationControl(const std::string& message);
class PresentationControls {
public:
    void Update(const ControlsFrame&,double width,double height,unsigned dpi,std::uint64_t now);
    bool RevealAt(double x,double y,std::uint64_t now,std::uint64_t nativeDoubleClickMs=0);
    bool ControlAllowed(const nearcast::presentation::PresentationControlTarget&,std::uint64_t now) const;
    bool Hold(const nearcast::presentation::PresentationControlTarget&,bool held,std::uint64_t now);
    std::vector<ControlsRow> Rows(std::uint64_t now) const;
private:
    std::vector<ControlsRow> rows_;
};
}
