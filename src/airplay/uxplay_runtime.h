#pragma once

#include <cstdint>
#include <string>
#include <winerror.h>

struct UxPlayRuntimeOptions {
    using LogCallback = void (*)(void* userdata, int level, const char* message);
    using EventCallback = void (*)(void* userdata, const char* eventName, const char* payloadJson);

    std::string name;
    std::string pin;
    std::string password;
    std::string videoSink;
    std::uint16_t websocketPort = 0;
    bool enableAudio = true;
    bool startMuted = true;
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
