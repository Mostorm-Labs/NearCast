#pragma once

#include "airplay/AirPlayAuthMode.h"

#include <windows.h>

#include <string>

struct AirPlayAppOptions {
    std::wstring name;
    AirPlayAuthMode authMode = AirPlayAuthMode::None;
    std::wstring pin;
    std::wstring password;
    std::wstring videoSink = L"d3d11videosink";
    UINT32 websocketPort = 0;
    bool enableAudio = true;
    // Seeds the first UxPlay runtime. AirPlayReceiverHost remembers later
    // user changes across mirror sessions.
    bool startMuted = true;
    bool debug = false;
    bool tracePackets = false;
};
