#pragma once
#include "ui/PresentationControls.h"
#include <memory>
#include <string>

namespace nearcast::ui {
// Native lifetime command; WM_CLOSE only hides the presentation. Explicit exit
// keeps receiver teardown separate from window visibility.
inline constexpr unsigned PresentationExitCommand=0xC002;
struct PresentationWindowState {
    bool exists=false,visible=false,minimized=false,maximized=false,fullscreen=false;
};
enum class TopBarTrigger { None, TopClick, CanvasClick, Always };
struct PresentationTopBarOptions {
    TopBarTrigger trigger=TopBarTrigger::CanvasClick;
    bool showLayout=true;
    bool showDebug=false;
    bool showMinimize=false;
    bool showMaximize=false;
    bool showCastCode=false;
    bool showBackground=false;
};
// Product-owned shared UI surface, independent of protocol/graph lifecycles.
// Stop the media runtime before destroying this borrowed video HWND owner.
class PresentationControlsHost {
public:
    PresentationControlsHost();
    ~PresentationControlsHost();
    // Creates hidden windows. Media/pre-share activity may show the presentation;
    // auth alone uses a separate AirPlay-only prompt when allowDisplay is true.
    // Explicit control-plane raise remains available.
    bool Start(bool allowDisplay=true,PresentationTopBarOptions topBar={},bool startupFullscreen=false);
    bool SetTopBarOptions(PresentationTopBarOptions);
    UiLanguage Language() const;
    PresentationWindowState WindowState() const;
    // Visual strip state is separate from its transparent drag input region.
    bool ControlsVisible() const;
    bool RaiseWindow();
    // Display the current private WebCast code in a bounded, independent
    // screen-top prompt; does not show or restore the media window.
    bool ShowWebCastCode(const std::string& backend={});
    bool ShowWebCastTrustFingerprint(const std::string& fingerprint);
    // Actual capture is armed only after both product gates and a current open.
    // Local UI consent requests are delivered to the same product owner lane.
    bool SetTouchbackEnabled(const nearcast::presentation::PresentationControlTarget& target, bool enabled,std::size_t maxContacts=32,axent::input::Limits limits={},TouchbackInputMode mode=TouchbackInputMode::Native,TouchMouseSettings settings={});
    bool SetGestureSettings(const nearcast::presentation::PresentationControlTarget&,const TouchMouseSettings&);
    void SetTouchbackMasterEnabled(bool);
    bool TouchbackEnabled(const nearcast::presentation::PresentationControlTarget& target) const;
    bool TouchbackArmed(const nearcast::presentation::PresentationControlTarget& target) const;
    // One-way, synchronous interaction seal before blocking owner teardown.
    // Hides controls/output and discards queued actions, but keeps the borrowed
    // video HWND alive. Stop() may destroy it only after the media runtime stops.
    void BeginShutdown();
    void Stop();
    std::uintptr_t VideoWindowHandle() const;
    bool CloseRequested() const;
    std::string Error() const;
    void Update(ControlsFrame frame);
    std::vector<PresentationControlCommand> TakeCommands();
    std::vector<PresentationTouchSample> TakeTouchSamples();
    std::string ScrollDiagnosticsJson()const;
    std::vector<PresentationTouchbackRequest> TakeTouchbackRequests();
    void Acknowledge(const std::string& requestId,bool accepted,std::string noticeText={});
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
