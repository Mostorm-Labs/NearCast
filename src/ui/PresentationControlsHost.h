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
// Product-owned shared UI surface, independent of protocol/graph lifecycles.
// Stop the media runtime before destroying this borrowed video HWND owner.
class PresentationControlsHost {
public:
    PresentationControlsHost();
    ~PresentationControlsHost();
    // Creates hidden windows. Media/pre-share activity may show the presentation;
    // auth alone uses a separate AirPlay-only prompt when allowDisplay is true.
    // Explicit control-plane raise remains available.
    bool Start(bool allowDisplay=true);
    PresentationWindowState WindowState() const;
    // Visual strip state is separate from its transparent drag input region.
    bool ControlsVisible() const;
    bool RaiseWindow();
    // Display the current private WebCast code in a bounded, independent
    // screen-top prompt; does not show or restore the media window.
    bool ShowWebCastCode();
    bool ShowWebCastTrustFingerprint(const std::string& fingerprint);
    // Touchback is armed only by the product control plane. The presentation
    // WebView deliberately has no local enable/disable affordance.
    bool SetTouchbackEnabled(const nearcast::presentation::PresentationControlTarget& target, bool enabled);
    bool TouchbackEnabled(const nearcast::presentation::PresentationControlTarget& target) const;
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
    std::vector<PresentationTouchEvent> TakeTouchEvents();
    void Acknowledge(const std::string& requestId,bool accepted);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
