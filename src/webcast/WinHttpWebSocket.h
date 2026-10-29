#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
namespace nearcast::webcast {
struct WebSocketEndpoint {
    std::wstring host;
    std::uint16_t port = 443;
    bool secure = true;
};
WebSocketEndpoint ParseWebCastEndpoint(const std::string&, bool allowInsecureLoopback = false);
std::string WebCastReceiverPath(const std::string& name, const std::string& privateToken);

// One-shot connection. Owner calls Start/Stop; callbacks run on its worker and
// must not destroy the owner. Stop joins before destruction; Send may be called
// by a callback. Diagnostics expose numeric errors only, never URLs/payloads.
class WinHttpWebSocket {
public:
    using Opened = std::function<void()>;
    using Message = std::function<void(const std::string&)>;
    using Closed = std::function<void(std::uint32_t)>;
    WinHttpWebSocket();
    ~WinHttpWebSocket();
    WinHttpWebSocket(const WinHttpWebSocket&) = delete;
    WinHttpWebSocket& operator=(const WinHttpWebSocket&) = delete;
    bool Start(const std::string& endpoint, const std::string& name, const std::string& privateToken,
        Opened, Message, Closed, bool allowInsecureLoopback = false);
    bool Send(const std::string&);
    void Stop();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
