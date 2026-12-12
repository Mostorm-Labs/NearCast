#pragma once
#include "airplay/AirPlayProtocolService.h"
#include "media/gstreamer/presentation/HidUnifiedPresentationSession.h"
#include <optional>
namespace nearcast::airplay {
// Explicit protocol-format adapter; never infers a codec from payload bytes.
std::optional<nearcast::media::EncodedMediaDescriptor> AirPlayAudioDescriptor(const ProtocolAudioFormat&);
struct AirPlayProviderSnapshot {
    std::size_t sessions{}, queuedBuffers{}, queuedBytes{};
    uint64_t accepted{}, submitted{}, dropped{}, rejected{};
};
// Injected product graph; native callback threads only reserve/copy. The
// caller stops/joins the protocol service BEFORE stopping this provider.
class AirPlayReceiverProvider final : public ProtocolObserver {
public:
    using Runtime = nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime;
    explicit AirPlayReceiverProvider(std::shared_ptr<Runtime>, ProtocolObserver* diagnostics = nullptr,
        std::size_t maxBuffersPerSession = 16, std::size_t maxBytes = 16U*1024U*1024U);
    ~AirPlayReceiverProvider();
    bool admit(const ProtocolSession&) noexcept override;
    void closed(const ProtocolSession&) noexcept override;
    void audioVolumeChanged(const ProtocolSession&, float decibels) noexcept override;
    void onAudio(const ProtocolSession&, const ProtocolAudioFormat&, const ProtocolMediaUnit&) noexcept override;
    void onVideo(const ProtocolSession&, const ProtocolVideoFormat&, const ProtocolMediaUnit&) noexcept override;
    void discontinuity(const ProtocolSession&, const char*, int) noexcept override;
    void passwordRequired(const ProtocolPasswordChallenge&) noexcept override;
    void passwordDismissed(uint64_t, uint64_t) noexcept override;
    void authenticationChanged(const ProtocolAuthenticationEvent&) noexcept override;
    void diagnostic(int, const char*) noexcept override;
    void controlDiagnostic(const ProtocolControlDiagnostic&) noexcept override;
    bool WaitForIdle(unsigned timeoutMs = 5000);
    // Owner-side receiver withdrawal: fence/drop ingress immediately and queue
    // graph cleanup. Returns the exact protocol handle for scoped disconnect.
    std::optional<ProtocolSession> RetirePresentation(const nearcast::presentation::SessionKey&);
    bool OwnsPresentation(const nearcast::presentation::SessionKey&) const;
    std::vector<ProtocolSession> PresentedSessions() const;
    void Stop();
    AirPlayProviderSnapshot Snapshot() const;
private:
    struct Impl; std::unique_ptr<Impl> impl_;
};
// The shared host owns draining/routing retention across protocols. This helper
// handles only an individual AirPlay Disconnect intent, never pause/standby.
bool ApplyAirPlayPresentationRetention(const nearcast::presentation::RetentionRequest&,
    AirPlayReceiverProvider&, AirPlayProtocolService&);
}
