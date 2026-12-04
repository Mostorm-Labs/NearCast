#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nearcast::webcast {
class WebCastTransport;
struct CodeDisplayRequest;
struct LocalWebCastOptions {
    std::filesystem::path dataDirectory;
    std::string bindAddress="0.0.0.0";
    std::uint16_t port=78;
    std::string deviceId="nearcast-local";
    std::string displayName="NearCast";
    bool advertiseCodeDisplay=true;
    bool advertiseTouchback=true;
    std::function<bool()> showCode;
    std::function<bool(const std::string&)> showTrust;
    std::string runtimeInstanceId;
    std::function<bool(const CodeDisplayRequest&)> showBackendCode;
};
struct LocalWebCastSnapshot {
    bool running=false,discoveryRegistered=false;
    std::uint16_t port=0;
    std::uint32_t error=0;
    std::size_t clients=0;
    std::int32_t discoveryError=0;
};
// Owned HTTPS/WSS service, never an external executable or another receiver's
// server. Its separate TLS identity is created locally under a user-only ACL.
class LocalWebCastBackend {
public:
    LocalWebCastBackend();
    ~LocalWebCastBackend();
    bool Start(const LocalWebCastOptions&);
    void SetDisplayName(const std::string& name);
    void Poll();
    void UpdateAvailability(bool localReady,bool cloudReady);
    void Stop();
    LocalWebCastSnapshot Snapshot()const;
    std::vector<std::string> PrivateSenderUrls()const;
    std::string ReceiverEndpoint()const;
    std::string DeviceId()const;
    // SHA256 of DER SubjectPublicKeyInfo, uppercase hex. Public identity only.
    std::string PublicKeyFingerprint()const;
    std::unique_ptr<WebCastTransport> NewReceiverTransport()const;
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
}
