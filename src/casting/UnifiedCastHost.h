#pragma once
#include "control/ControlPlane.h"
#include "control/UnifiedRuntimeControl.h"
#include "airplay/AirPlayReceiverProvider.h"
#include "sources/UnifiedHidReceiverHost.h"
#include "webcast/WebCastUnifiedHost.h"
#include "ui/PresentationControlsHost.h"
#include <filesystem>

namespace nearcast::casting {
struct UnifiedCastHostOptions {
    std::filesystem::path settingsPath;
    control::ControlJson startupOverrides=control::ControlJson::object();
    control::ControlJson startupPreferences=control::ControlJson::object();
    std::optional<control::SettingsStoreObservation> initialSettings;
    std::string installationEndpoint;
    std::optional<std::uint16_t> controlPort;
    std::optional<std::string> controlBindAddress;
    // visible permits automatic display on admission/auth; Start is hidden.
    bool controls=true,visible=true,syntheticOutput=false,mediaDiagnostics=false;
    bool internalDebug=false; // Local diagnostic panel only; does not gate WS control.
    std::string gstreamerRoot;
    airplay::AirPlayProtocolService::Config airplay;
    airplay::ProtocolObserver* diagnostics=nullptr;
    webcast::WebCastHostOptions webcast;
    webcast::WebCastUnifiedHost::TransportFactory webcastTransport;
    std::shared_ptr<control::IPresentationSettingsStore> settingsStore;
    std::optional<sources::UnifiedHidReceiverOptions> hid;
    // Private, opt-in startup handoff; never part of AXTP state or telemetry.
    std::function<void(const std::string&)> initialWebCastCode;
};

// Single serialized composition/retention owner used by App and engineering
// entry points. Providers borrow one shared graph; UI and AXTP use one service.
class UnifiedCastHost final {
public:
    UnifiedCastHost();
    ~UnifiedCastHost();
    bool Start(UnifiedCastHostOptions,std::string& error);
    bool Poll();
    void Stop();
    std::shared_ptr<control::UnifiedRuntimeControl::Runtime> Runtime()const;
    control::UnifiedControlService* Control()const;
    std::uint16_t ControlPort()const;
    const std::string& ControlBindAddress()const;
    sources::UnifiedHidReceiverHost* Hid()const;
    airplay::AirPlayReceiverProvider* AirPlayProvider()const;
    airplay::AirPlayProtocolService* AirPlayService()const;
    webcast::WebCastUnifiedHost* WebCast()const;
    ui::PresentationControlsHost* Controls()const;
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
} // namespace nearcast::casting
