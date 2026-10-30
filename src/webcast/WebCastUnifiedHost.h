#pragma once
#include "webcast/WebCastReceiverProvider.h"
#include "webcast/TouchbackCodec.h"
#include "webcast/WebCastTouchbackRouter.h"
#include "webcast/WinHttpWebSocket.h"
#include "webcast/LocalWebCastBackend.h"
#include "webcast/WebCastBackendObservation.h"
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
    bool localFallback=true;
    bool localDiscovery=true;
    unsigned localFallbackDelayMs=3000;
    std::string runtimeInstanceId;
    LocalWebCastOptions local;
};
struct WebCastHostSnapshot {
    SignalingSnapshot signaling{};
    WebCastProviderSnapshot provider;
    std::size_t nativePeers=0,reaping=0;
    std::uint64_t faults=0,reconnects=0,videoBuffers=0,audioBuffers=0,nativeDropped=0,nativeRejected=0;
    std::uint32_t lastNetworkError=0;
    bool cloudReady=false,localReady=false,localRunning=false;
    std::uint16_t localPort=0;
    std::uint32_t localError=0;
    std::uint64_t localStartAttempts=0;
};
// Serial Poll owner. Transport/GStreamer callbacks never call the product
// runtime. Slow helper teardown is owned by a joined retirement worker.
class WebCastUnifiedHost {
public:
    using TransportFactory=std::function<std::unique_ptr<WebCastTransport>()>;
    explicit WebCastUnifiedHost(std::shared_ptr<WebCastReceiverProvider::Runtime>,TransportFactory={},std::string sourceEndpoint="webcast-cloud");
    ~WebCastUnifiedHost();
    bool Start(const WebCastHostOptions&);
    void Poll();
    bool ApplyRetention(const nearcast::presentation::RetentionRequest&);
    bool SendTouchback(const PeerKey&, const TouchbackFrame&);
    bool SendTouchback(const nearcast::presentation::PresentationControlTarget&, const TouchbackFrame&);
    bool OwnsPresentation(const nearcast::presentation::SessionKey&)const;
    std::size_t StopCurrentPeers(); // Owner lane; keeps both signaling receivers alive.
    void Stop();
    WebCastHostSnapshot Snapshot()const;
    WebCastBackendObservation BackendObservation()const;
    // Connected data-first peers that have not delivered their first video.
    // UI guidance only: this does not admit a media session or rotate a code.
    std::vector<PeerKey> WaitingForSharePeers()const;
    std::string PrivatePairCode()const;
    std::string PrivateLocalPairCode()const;
    std::vector<std::string> PrivateLocalSenderUrls()const;
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
}
