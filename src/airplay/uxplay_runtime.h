#pragma once

#include <cstdint>
#include <string>
#include <winerror.h>

struct UxPlayRuntimeOptions {
    using LogCallback = void (*)(void* userdata, int level, const char* message);

    std::string name;
    std::string pin;
    std::string password;
    std::string videoSink;
    std::uint16_t websocketPort = 0;
    bool enableAudio = true;
    bool debug = false;
    LogCallback logCallback = nullptr;
    void* logUserdata = nullptr;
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
    int ExitCode() const;

private:
    class Impl;
    Impl* impl_;
};
