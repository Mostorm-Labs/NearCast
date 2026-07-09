#pragma once

#include "App.h"
#include "sources/NearCastSource.h"

#include <windows.h>

#include <functional>
#include <string_view>

#include <nlohmann/json.hpp>

class CastSourceCoordinator;

class HidAxtpRuntimeHost final : public nearcast::sources::INearCastSource {
public:
    using StatusChangedCallback = nearcast::sources::INearCastSource::StatusChangedCallback;

    HidAxtpRuntimeHost();
    ~HidAxtpRuntimeHost() override;

    HRESULT Initialize(const HidAppOptions& options) override;
    void SetSourceCoordinator(CastSourceCoordinator* coordinator) override;
    void SetStatusChangedCallback(StatusChangedCallback callback) override;
    HRESULT ForceStopForPrivacy(std::wstring_view reason) override;
    nlohmann::json StatusSnapshot(bool includeSensitive) const override;
    nlohmann::json PinCodeConfig(bool includeSensitive) const override;
    nlohmann::json FlowControlState() const override;
    nlohmann::json SetRenderFpsFromControl(nlohmann::json params) override;
    nlohmann::json SetFlowPolicyFromControl(nlohmann::json params) override;
    nlohmann::json SetAudioDelayFromControl(nlohmann::json params) override;
    nlohmann::json SetWindowStateFromControl(nlohmann::json params) override;
    nlohmann::json RequestKeyFrameFromControl(nlohmann::json params) override;
    nlohmann::json StopSessionFromControl(nlohmann::json params) override;
    int Run() override;
    void Shutdown() override;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};
