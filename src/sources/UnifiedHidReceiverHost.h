#pragma once
#include "sources/AxentDeviceInventory.h"
#include "sources/HidReceiverProvider.h"

namespace nearcast::sources {
struct UnifiedHidReceiverOptions {
    axent::AxentHostOptions host;
    std::string eligibleAdapter = "axtp";
    HidReceiverProviderOptions media;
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
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
