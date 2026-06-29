#pragma once

#include <windows.h>

#include <string>

struct AirPlayAppOptions {
    std::wstring name = L"nearcast";
    std::wstring pin;
    std::wstring password;
    std::wstring videoSink = L"d3d11videosink";
    UINT32 websocketPort = 0;
    bool enableAudio = true;
    bool startMuted = true;
    bool debug = false;
    bool tracePackets = false;
};
