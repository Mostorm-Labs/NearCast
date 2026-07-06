#pragma once

#include "App.h"

#include <windows.h>

#include <functional>
#include <string_view>

#include <nlohmann/json.hpp>

class CastSourceCoordinator;

class HidAxtpRuntimeHost {
public:
    using StatusChangedCallback = std::function<void()>;

    HidAxtpRuntimeHost();
    ~HidAxtpRuntimeHost();

    HRESULT Initialize(const HidAppOptions& options);
    void SetSourceCoordinator(CastSourceCoordinator* coordinator);
    void SetStatusChangedCallback(StatusChangedCallback callback);
    HRESULT ForceStopForPrivacy(std::wstring_view reason);
    nlohmann::json StatusSnapshot(bool includeSensitive) const;
    nlohmann::json PinCodeConfig(bool includeSensitive) const;
    nlohmann::json FlowControlState() const;
    nlohmann::json SetRenderFpsFromControl(nlohmann::json params);
    nlohmann::json SetFlowPolicyFromControl(nlohmann::json params);
    nlohmann::json SetAudioDelayFromControl(nlohmann::json params);
    nlohmann::json SetWindowStateFromControl(nlohmann::json params);
    nlohmann::json RequestKeyFrameFromControl(nlohmann::json params);
    nlohmann::json StopSessionFromControl(nlohmann::json params);
    int Run();
    void Shutdown();

private:
    struct Impl;
    Impl* impl_ = nullptr;
};
