#pragma once

#include <windows.h>

#include <memory>
#include <string>
#include <string_view>

#include "airplay/AirPlayOptions.h"

class CastSourceCoordinator;

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
class UxPlayRuntime;
#endif

class AirPlayReceiverHost {
public:
    AirPlayReceiverHost();
    ~AirPlayReceiverHost();

    HRESULT Initialize(const AirPlayAppOptions& options);
    void SetSourceCoordinator(CastSourceCoordinator* coordinator);
    HRESULT ForceStopForPrivacy(std::wstring_view reason);
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    void HandleUxPlayEvent(const std::wstring& eventName);
#endif
    int Run();
    void Shutdown();

private:
    AirPlayAppOptions options_;
    CastSourceCoordinator* sourceCoordinator_ = nullptr;
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    std::unique_ptr<UxPlayRuntime> runtime_;
#endif
    bool initialized_ = false;
};
