#pragma once
#include "ui/PresentationControls.h"
#include <windows.h>

namespace nearcast::ui {
// UI-thread-only, owned and input-transparent. The halo never takes focus or
// captures a pointer, and cannot outlive the presentation that owns it.
class TouchMouseHalo {
public:
    ~TouchMouseHalo();
    void Update(HWND presentation,const std::optional<TouchMouseFeedback>&);
    void Hide();
    void Stop();
    HWND Window() const {return window_;}
private:
    static LRESULT CALLBACK Procedure(HWND,UINT,WPARAM,LPARAM);
    HWND window_=nullptr;
    ULONG_PTR graphicsToken_=0;
};
}
