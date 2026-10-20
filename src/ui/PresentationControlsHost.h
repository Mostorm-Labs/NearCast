#pragma once
#include "ui/PresentationControls.h"
#include <memory>
#include <string>

namespace nearcast::ui {
// Product-owned shared UI surface, independent of protocol/graph lifecycles.
// Stop the media runtime before destroying this borrowed video HWND owner.
class PresentationControlsHost {
public:
    PresentationControlsHost();
    ~PresentationControlsHost();
    bool Start(bool visible=true);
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
    void Acknowledge(const std::string& requestId,bool accepted);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
