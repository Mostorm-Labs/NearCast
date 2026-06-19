#pragma once

#include <windows.h>

#include <memory>

#include "airplay/AirPlayOptions.h"

#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
class UxPlayRuntime;
#endif

class AirPlayReceiverHost {
public:
    AirPlayReceiverHost();
    ~AirPlayReceiverHost();

    HRESULT Initialize(const AirPlayAppOptions& options);
    int Run();
    void Shutdown();

private:
    AirPlayAppOptions options_;
#if defined(NEARCAST_ENABLE_AIRPLAY_UXPLAY)
    std::unique_ptr<UxPlayRuntime> runtime_;
#endif
    bool initialized_ = false;
};
