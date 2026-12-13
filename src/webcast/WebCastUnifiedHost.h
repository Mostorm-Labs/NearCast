#pragma once
#include "webcast/WebCastReceiverProvider.h"
#include "webcast/TouchbackCodec.h"
#include "webcast/WebCastTouchbackRouter.h"
#include "webcast/WinHttpWebSocket.h"
#include "webcast/LocalWebCastBackend.h"
#include "webcast/WebCastBackendObservation.h"
#include <chrono>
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
    std::string endpoint="wss://cast.nearhub.us/",name="NearHub Cast",stunServer="stun://stun.l.nearhub.us:3478";
    unsigned capacity=2;
    bool localFallback=true;
    bool localDiscovery=true;
    unsigned localFallbackDelayMs=3000;
    std::string runtimeInstanceId;
    // Fixed receiver failure codes only; never pass signaling/media payloads.
    std::function<void(const std::string&)> diagnostic;
    // Local native error details only. Kept separate from fixed failure codes;
    // never project these library messages into public control-plane state.
    std::function<void(const std::string&)> nativeDiagnostic;
    // Owner-lane callback for authenticated AXTP control messages received
    // from a WebCast source. The callback must not touch transport state.
    std::function<void(const PeerKey&, const Json&)> controlMessage;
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
    void SetDisplayName(const std::string& name);
    void Poll(std::chrono::steady_clock::time_point shareSelectionTime = std::chrono::steady_clock::now());
    bool ApplyRetention(const nearcast::presentation::RetentionRequest&);
    bool SendTouchback(const nearcast::presentation::PresentationControlTarget&, const TouchbackFrame&);
    std::optional<TouchbackBinding> TouchbackBindingFor(const nearcast::presentation::PresentationControlTarget&) const;
    Json SourceInfoFor(const nearcast::presentation::PresentationControlTarget&) const;
    bool TouchbackTargetMatches(const PeerKey&, const nearcast::presentation::PresentationControlTarget&) const;
    void FenceTouchback(const nearcast::presentation::PresentationControlTarget&);
    bool RetryTouchback(const nearcast::presentation::PresentationControlTarget&);
    bool OpenTouchback(const nearcast::presentation::PresentationControlTarget&, const std::string& commandId,bool mouseOnly=false);
    bool RequestTouchbackConsent(const nearcast::presentation::PresentationControlTarget&,const std::string& requestId,bool cancel=false);
    bool CloseTouchback(const nearcast::presentation::PresentationControlTarget&, const std::string& commandId,
                        const std::string& reason = "requested");
    bool SendControlResponse(const PeerKey&, const std::string& id, const std::string& method,
                             const Json& result, const Json& error = Json::object());
    bool OwnsPresentation(const nearcast::presentation::SessionKey&)const;
    std::size_t StopCurrentPeers(); // Owner lane; keeps both signaling receivers alive.
    void Stop();
    WebCastHostSnapshot Snapshot()const;
    WebCastBackendObservation BackendObservation()const;
    // Peers shown in the waiting guide until their presentation is ready.
    std::vector<PeerKey> WaitingForSharePeers()const;
    std::string PrivatePairCode()const;
    std::string PrivateCloudPairCode()const;
    std::string PrivateLocalPairCode()const;
    std::vector<std::string> PrivateLocalSenderUrls()const;
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
}
