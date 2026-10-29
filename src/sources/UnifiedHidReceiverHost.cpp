#include "sources/UnifiedHidReceiverHost.h"
#include <algorithm>

namespace nearcast::sources {
UnifiedHidReceiverOptions DefaultUnifiedHidReceiverOptions(bool synthetic) {
    UnifiedHidReceiverOptions o;
    o.host.enable_mock_adapter = false;
    o.host.enable_axtp_adapter = !synthetic;
    o.host.axtp = axent::AxtpAdapter::na20_defaults();
    o.host.axtp.audio_sample_rate = 48000;
    o.host.axtp.audio_channels = 1;
    o.host.axtp.video_codec_preferences = {axent::MediaCodec::H265};
    o.host.axtp.video_open_codec_override = axent::MediaCodec::H264;
    o.host.axtp.video_decode_codec_override = axent::MediaCodec::H265;
    o.host.axtp.session_probe_mode = axent::SessionProbeMode::Auto;
    o.host.axtp.requested_heartbeat_interval_ms = 5000;
    o.host.axtp.session_health_probe_interval_ms = 5000;
    o.host.axtp.session_health_probe_timeout_ms = 500;
    o.host.axtp.session_health_failure_threshold = 3;
    return o;
}
struct UnifiedHidReceiverHost::Impl {
    std::shared_ptr<Runtime> runtime;
    UnifiedHidReceiverOptions options;
    axent::AxentHost host;
    AxentDeviceInventory inventory{std::filesystem::path{}};
    std::unique_ptr<HidReceiverProvider> provider;
    Impl(std::shared_ptr<Runtime> r, UnifiedHidReceiverOptions o)
        : runtime(std::move(r)), options(std::move(o)) {}
};
UnifiedHidReceiverHost::UnifiedHidReceiverHost(std::shared_ptr<Runtime> r, UnifiedHidReceiverOptions o)
    : impl_(std::make_unique<Impl>(std::move(r), std::move(o))) {}
UnifiedHidReceiverHost::~UnifiedHidReceiverHost() { Stop(); }
bool UnifiedHidReceiverHost::Start() {
    if (impl_->provider || !impl_->runtime || !impl_->runtime->Snapshot().started) return false;
    if (!impl_->host.start(impl_->options.host)) return false;
    try {
        impl_->inventory.SetEligibleAdapter(impl_->options.eligibleAdapter);
        impl_->options.media.observeSourceRestartAfterRetire = true;
        impl_->provider = std::make_unique<HidReceiverProvider>(impl_->host, impl_->runtime, impl_->options.media);
        Poll();
        return true;
    } catch (...) { Stop(); throw; }
}
void UnifiedHidReceiverHost::Poll() {
    if (!impl_->provider) return;
    // Refresh updates AXTP discovery; its return is empty when no AXTP adapter
    // is enabled. The host registry remains the common inventory for all adapters.
    impl_->host.refresh_devices();
    impl_->inventory.Reconcile(impl_->host.discover_devices());
    std::vector<HidReceiverProjectionRequest> requests;
    for (const auto& entry : impl_->inventory.contexts()) {
        const auto& c = entry.second;
        if (!c.online || !c.eligible || c.ambiguous) continue;
        HidReceiverProjectionRequest request;
        request.inventoryKey = c.key;
        request.acquire = {"nearcast-unified-mixed", c.snapshot.id, true};
        request.receiverGeneration = std::max<std::uint64_t>(1, c.online_generation);
        requests.push_back(std::move(request));
    }
    impl_->provider->Reconcile(requests);
}
bool UnifiedHidReceiverHost::ApplyRetention(const nearcast::presentation::RetentionRequest& request) {
    if (!impl_->provider || request.action != nearcast::presentation::RetentionAction::Disconnect) return false;
    return impl_->provider->ApplyRetentionRequest(request);
}
bool UnifiedHidReceiverHost::QuiesceCurrent(){return !impl_->provider||impl_->provider->QuiescePresentation();}
void UnifiedHidReceiverHost::Stop() {
    if (impl_->provider) { impl_->provider->Stop(); impl_->provider.reset(); }
    if (impl_->host.running()) impl_->host.stop();
}
UnifiedHidReceiverSnapshot UnifiedHidReceiverHost::Snapshot() const {
    UnifiedHidReceiverSnapshot s;
    s.axentRunning = impl_->host.running();
    if (impl_->provider) s.provider = impl_->provider->Snapshot();
    for (const auto& entry : impl_->inventory.contexts()) s.inventory.push_back(entry.second);
    return s;
}
axent::AxentHost* UnifiedHidReceiverHost::ControlHost() noexcept { return &impl_->host; }
}
