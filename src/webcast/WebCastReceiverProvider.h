#pragma once
#include "webcast/GstWebRtcReceiver.h"
#include "media/gstreamer/presentation/HidUnifiedPresentationSession.h"
#include <optional>
namespace nearcast::webcast {
struct WebCastProviderSnapshot {
    std::size_t sessions=0,queuedBytes=0;
    std::uint64_t submitted=0,dropped=0,rejected=0;
};
class WebCastReceiverProvider {
public:
    using Runtime=nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime;
    explicit WebCastReceiverProvider(std::shared_ptr<Runtime>,std::string sourceEndpoint="webcast-cloud");
    ~WebCastReceiverProvider();
    bool Open(const PeerKey&);
    bool Enqueue(const PeerKey&,WebCastMediaFrame);
    void SetSharing(const PeerKey&,bool);
    void CloseTrack(const PeerKey&,nearcast::media::EncodedMediaKind,std::uint64_t);
    void Close(const PeerKey&);
    std::optional<PeerKey> RetirePresentation(const nearcast::presentation::SessionKey&);
    std::optional<nearcast::presentation::SessionKey> SessionForPeer(const PeerKey&) const;
    bool OwnsPresentation(const nearcast::presentation::SessionKey&)const;
    bool WaitForIdle(unsigned timeoutMs=5000);
    void Stop();
    WebCastProviderSnapshot Snapshot()const;
    std::vector<PeerKey> PresentedPeers()const;
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
}
