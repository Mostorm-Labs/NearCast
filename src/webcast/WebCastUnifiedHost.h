#pragma once
#include "webcast/WebCastReceiverProvider.h"
#include "webcast/WinHttpWebSocket.h"
#include <functional>
namespace nearcast::webcast {
// Replaceable transport boundary for offline conformance tests, not a browser
// playback bridge. Production uses the verified WinHTTP TLS transport.
class WebCastTransport {
public:
    virtual ~WebCastTransport()=default;
    virtual bool Start(const std::string&,const std::string&,const std::string&,
        WinHttpWebSocket::Opened,WinHttpWebSocket::Message,WinHttpWebSocket::Closed)=0;
    virtual bool Send(const std::string&)=0;
    virtual void Stop()=0;
};
struct WebCastHostOptions {
    std::string endpoint="wss://cast.nearhub.us/",name="NearCast",stunServer="stun://stun.l.nearhub.us:3478";
    unsigned capacity=2;
};
struct WebCastHostSnapshot {
    SignalingSnapshot signaling{};
    WebCastProviderSnapshot provider;
    std::size_t nativePeers=0,reaping=0;
    std::uint64_t faults=0,reconnects=0,videoBuffers=0,audioBuffers=0,nativeDropped=0,nativeRejected=0;
    std::uint32_t lastNetworkError=0;
};
// Serial Poll owner. Transport/GStreamer callbacks never call the product
// runtime. Slow helper teardown is owned by a joined retirement worker.
class WebCastUnifiedHost {
public:
    using TransportFactory=std::function<std::unique_ptr<WebCastTransport>()>;
    explicit WebCastUnifiedHost(std::shared_ptr<WebCastReceiverProvider::Runtime>,TransportFactory={});
    ~WebCastUnifiedHost();
    bool Start(const WebCastHostOptions&);
    void Poll();
    bool ApplyRetention(const nearcast::presentation::RetentionRequest&);
    bool OwnsPresentation(const nearcast::presentation::SessionKey&)const;
    void Stop();
    WebCastHostSnapshot Snapshot()const;
    // Connected data-first peers that have not delivered their first video.
    // UI guidance only: this does not admit a media session or rotate a code.
    std::vector<PeerKey> WaitingForSharePeers()const;
    std::string PrivatePairCode()const;
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
}
