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
    void onAudio(const ProtocolSession&, const ProtocolAudioFormat&, const ProtocolMediaUnit&) noexcept override;
    void onVideo(const ProtocolSession&, const ProtocolVideoFormat&, const ProtocolMediaUnit&) noexcept override;
    void discontinuity(const ProtocolSession&, const char*, int) noexcept override;
    void passwordRequired(const ProtocolPasswordChallenge&) noexcept override;
    void passwordDismissed(uint64_t, uint64_t) noexcept override;
    void diagnostic(int, const char*) noexcept override;
    void controlDiagnostic(const ProtocolControlDiagnostic&) noexcept override;
    bool WaitForIdle(unsigned timeoutMs = 5000);
    void Stop();
    AirPlayProviderSnapshot Snapshot() const;
private:
    struct Impl; std::unique_ptr<Impl> impl_;
};
}
