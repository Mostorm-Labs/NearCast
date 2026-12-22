#pragma once
#include "control/UnifiedControlService.h"
#include "media/gstreamer/presentation/HidUnifiedPresentationSession.h"

namespace nearcast::control {
class UnifiedRuntimeControl {
public:
    using Runtime=media::gstreamer::presentation::HidConcurrentPresentationRuntime;
    explicit UnifiedRuntimeControl(std::shared_ptr<Runtime> runtime);
    std::function<ControlJson()> receiverFacts;
    std::function<ControlJson()> windowFacts;
    std::function<bool(const presentation::SessionKey&)> canRetire;
    std::function<std::string(const presentation::SessionKey&)> cleanupCommitted;
    ControlJson Capture() const;
    UnifiedOwnerResult Mutate(const ControlJson& target,bool stop,bool enabled);
    UnifiedOwnerResult MutateFocus(const ControlJson& command,bool sidebarDoubleClick=false);
    UnifiedOwnerResult ApplySetting(const std::string& field,const ControlJson& value);
private:
    std::shared_ptr<Runtime> runtime_;
};
} // namespace nearcast::control
