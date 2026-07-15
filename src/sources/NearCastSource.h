#pragma once

#include <windows.h>

#ifdef ERROR
#undef ERROR
#endif

#include <functional>
#include <string_view>

#include <nlohmann/json.hpp>

#include "App.h"

class CastSourceCoordinator;

namespace nearcast::sources {

class INearCastSource {
public:
    using StatusChangedCallback = std::function<void()>;

    virtual ~INearCastSource() = default;

    virtual HRESULT Initialize(const HidAppOptions& options) = 0;
    virtual void SetSourceCoordinator(CastSourceCoordinator* coordinator) = 0;
    virtual void SetStatusChangedCallback(StatusChangedCallback callback) = 0;
    virtual HRESULT ForceStopForPrivacy(std::wstring_view reason) = 0;
    virtual nlohmann::json StatusSnapshot(bool includeSensitive) const = 0;
    virtual nlohmann::json PinCodeConfig(bool includeSensitive) const = 0;
    virtual nlohmann::json FlowControlState() const = 0;
    virtual nlohmann::json SetRenderFpsFromControl(nlohmann::json params) = 0;
    virtual nlohmann::json SetVideoStreamParamsFromControl(nlohmann::json params) = 0;
    virtual nlohmann::json SetFlowPolicyFromControl(nlohmann::json params) = 0;
    virtual nlohmann::json SetAudioDelayFromControl(nlohmann::json params) = 0;
    virtual nlohmann::json SetWindowStateFromControl(nlohmann::json params) = 0;
    virtual nlohmann::json RequestKeyFrameFromControl(nlohmann::json params) = 0;
    virtual nlohmann::json StopSessionFromControl(nlohmann::json params) = 0;
    virtual int Run() = 0;
    virtual void Shutdown() = 0;
};

} // namespace nearcast::sources
