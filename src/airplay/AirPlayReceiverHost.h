#pragma once

#include <windows.h>

#include "airplay/AirPlayOptions.h"

class AirPlayReceiverHost {
public:
    AirPlayReceiverHost();
    ~AirPlayReceiverHost();

    HRESULT Initialize(const AirPlayAppOptions& options);
    int Run();
    void Shutdown();

private:
    AirPlayAppOptions options_;
    bool initialized_ = false;
};
