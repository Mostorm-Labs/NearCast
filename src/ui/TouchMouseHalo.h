#pragma once
#include "ui/PresentationControls.h"
#include <windows.h>

namespace nearcast::ui {
// UI-thread-only, owned and input-transparent. The feedback never takes focus or
// captures a pointer, and cannot outlive the presentation that owns it.
class TouchMouseHalo {
public:
    ~TouchMouseHalo();
    void Update(HWND presentation,const std::optional<TouchMouseFeedback>&);
    void Hide();
    void Stop();
    HWND Window() const {return window_;}
private:
    struct PaintState {
        SIZE size{};
        POINT touch{};
        RECT badge{};
        UINT dpi=96;
        TouchMouseFeedbackStage stage=TouchMouseFeedbackStage::Holding;
        int sweep=0;
        BYTE opacity=255;
        float scrollAngle=0;

        bool operator==(const PaintState&) const;
    };

    static LRESULT CALLBACK Procedure(HWND,UINT,WPARAM,LPARAM);
    bool Paint(const PaintState&,POINT location);

    HWND window_=nullptr;
    ULONG_PTR graphicsToken_=0;
    std::optional<PaintState> painted_;
    POINT location_{};
};
}
