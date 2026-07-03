#pragma once

#include "sources/AxentMediaBridge.h"
#include "sources/NearCastSource.h"

#include <windows.h>

#include <condition_variable>
#include <mutex>

#include "axent/host/axent_host.hpp"

class CastSourceCoordinator;

namespace nearcast::sources {

class EmbeddedAxentSource final : public INearCastSource {
public:
    using StatusChangedCallback = INearCastSource::StatusChangedCallback;

    EmbeddedAxentSource();
    ~EmbeddedAxentSource() override;

    HRESULT Initialize(const HidAppOptions& options) override;
    void SetSourceCoordinator(CastSourceCoordinator* coordinator) override;
    void SetStatusChangedCallback(StatusChangedCallback callback) override;
    HRESULT ForceStopForPrivacy(std::wstring_view reason) override;
    nlohmann::json StatusSnapshot(bool includeSensitive) const override;
    nlohmann::json PinCodeConfig(bool includeSensitive) const override;
    nlohmann::json FlowControlState() const override;
    nlohmann::json SetRenderFpsFromControl(nlohmann::json params) override;
    nlohmann::json SetFlowPolicyFromControl(nlohmann::json params) override;
    nlohmann::json RequestKeyFrameFromControl(nlohmann::json params) override;
    nlohmann::json StopSessionFromControl(nlohmann::json params) override;
    int Run() override;
    void Shutdown() override;

private:
    void NotifyStatusChanged(StatusChangedCallback callback) const;
    nlohmann::json FlowControlStateLocked() const;
    nlohmann::json UnsupportedControlResult(const char* reason) const;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool initialized_ = false;
    bool stopping_ = false;
    CastSourceCoordinator* coordinator_ = nullptr;
    StatusChangedCallback statusChanged_;
    axent::AxentHost host_;
    axent::SessionLease lease_;
    AxentMediaBridge bridge_;
};

} // namespace nearcast::sources
