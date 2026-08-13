#pragma once

#include "airplay/AirPlayAuthMode.h"

#include <cstdint>
#include <string>
#include <winerror.h>

struct UxPlayRuntimeOptions {
    using LogCallback = void (*)(void* userdata, int level, const char* message);
    using EventCallback = void (*)(void* userdata, const char* eventName, const char* payloadJson);

    std::string name;
    AirPlayAuthMode authMode = AirPlayAuthMode::None;
    std::string pin;
    std::string password;
    std::string videoSink;
    std::uint16_t websocketPort = 0;
    bool enableAudio = true;
    // Initial runtime preference. Session-to-session persistence is owned by
    // AirPlayReceiverHost and the embedded UxPlay state.
    bool startMuted = true;
    // UxPlay normally preserves the last video frame while it resets a client
    // connection.  Product mode must not leave a stale fullscreen frame after
    // the sender changes Wi-Fi or otherwise disappears without TEARDOWN.
    bool closeFrozenVideoOnNetworkReset = true;
    bool debug = false;
    bool tracePackets = false;
    LogCallback logCallback = nullptr;
    void* logUserdata = nullptr;
    EventCallback eventCallback = nullptr;
    void* eventUserdata = nullptr;
};

class UxPlayRuntime final {
public:
    UxPlayRuntime();
    ~UxPlayRuntime();

    UxPlayRuntime(const UxPlayRuntime&) = delete;
    UxPlayRuntime& operator=(const UxPlayRuntime&) = delete;

    HRESULT Start(const UxPlayRuntimeOptions& options);
    int Join();
    void Destroy();
    HRESULT StopCurrentSession(bool refreshDiscovery = false);
    HRESULT RaiseWindowOnce();
    bool Running() const;
    int ExitCode() const;

private:
    class Impl;
    Impl* impl_;
};
