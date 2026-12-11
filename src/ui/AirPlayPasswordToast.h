#pragma once
#include "ui/PresentationControls.h"
#include <windows.h>

namespace nearcast::ui {
// UI-thread-only private display. No credentials in HWND titles, control
// messages, telemetry or persistent settings. Lifetime follows the UI host.
class AirPlayPasswordToast {
public:
    explicit AirPlayPasswordToast(bool webcast=false,bool fingerprint=false):webcast_(webcast),fingerprint_(fingerprint){}
    ~AirPlayPasswordToast();
    void Update(HWND presentation,bool display,const std::vector<PairingCodeEntry>& passwords,
        UiLanguage language=SystemUiLanguage());
    bool OverlapsStrip(HWND presentation,const ControlRect& banner) const;
    void Hide();
    void Stop();
    bool Visible() const { return window_&&IsWindowVisible(window_); }
private:
    static LRESULT CALLBACK Procedure(HWND,UINT,WPARAM,LPARAM);
    bool Paint();
    void Scroll(int rows);
    HWND window_=nullptr;
    ULONG_PTR graphicsToken_=0;
    unsigned dpi_=96;
    UiLanguage language_=UiLanguage::English;
    int offset_=0,visibleEntries_=1;
    std::vector<PairingCodeEntry> passwords_;
    bool webcast_=false;
    bool fingerprint_=false;
};
}
