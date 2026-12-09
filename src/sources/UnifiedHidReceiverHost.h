#pragma once
#include "sources/AxentDeviceInventory.h"
#include "sources/HidReceiverProvider.h"
#include "sources/UnifiedInputStreamOwner.h"

namespace nearcast::sources {
struct UnifiedHidReceiverOptions {
    axent::AxentHostOptions host;
    std::string eligibleAdapter = "axtp";
    HidReceiverProviderOptions media;
    std::string runtimeInstanceId;
    // Product bring-up policy while NA20 has no input capability/source report.
    // It offers Mouse for RX gesture conversion; the real R2 open response
    // still determines readiness. An authenticated device report wins.
    bool assumeNa20Touchback = false;
};
// Same NA20/H265 compatibility and media/probe settings as the existing product HID source.
UnifiedHidReceiverOptions DefaultUnifiedHidReceiverOptions(bool synthetic = false);
struct UnifiedHidReceiverSnapshot {
    bool axentRunning = false;
    HidReceiverProviderSnapshot provider;
    std::vector<DeviceContext> inventory;
};
// Serialized owner-side lifecycle. Media workers use the injected thread-safe
// graph, whose start/stop belongs solely to the common presentation host.
class UnifiedHidReceiverHost {
public:
    using Runtime = nearcast::media::gstreamer::presentation::HidConcurrentPresentationRuntime;
    UnifiedHidReceiverHost(std::shared_ptr<Runtime>, UnifiedHidReceiverOptions);
    ~UnifiedHidReceiverHost();
    bool Start();
    void Poll();
    bool ApplyRetention(const nearcast::presentation::RetentionRequest&);
    bool QuiesceCurrent();
    void Stop();
    UnifiedHidReceiverSnapshot Snapshot() const;
    axent::AxentHost* ControlHost() noexcept;
    bool SetTouchbackEnabled(const presentation::PresentationControlTarget&, bool enabled,nearcast::ui::TouchbackInputMode mode=nearcast::ui::TouchbackInputMode::Native);
    std::optional<UnifiedInputSnapshot> InputSnapshot(const presentation::PresentationControlTarget&) const;
    std::optional<Nt10SourceInfo> Nt10SourceFor(const presentation::SessionKey&) const;
    bool SupportsDesktopTouchback(const presentation::PresentationControlTarget&) const;
    bool SupportsInputMode(const presentation::PresentationControlTarget&,nearcast::ui::TouchbackInputMode) const;
    bool SendTouch(const nearcast::ui::PresentationTouchSample&);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
