#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "axent/host/axent_host.hpp"
#include "media/gstreamer/presentation/HidUnifiedPresentationSession.h"

namespace nearcast::sources {

struct AxentMediaPayload;

struct HidReceiverProjectionRequest {
    std::string inventoryKey;
    axent::SessionAcquireRequest acquire;
    std::uint64_t receiverGeneration = 1;
};

// Monotonic host times, not media/Gst clock times. No payload is retained.
struct HidReceiverFrameTiming {
    nearcast::media::EncodedMediaKind kind = nearcast::media::EncodedMediaKind::Video;
    std::string sessionId;
    std::uint64_t trackGeneration = 0;
    std::uint32_t sequence = 0;
    std::uint64_t sourceTimestampUs = 0;
    std::uint64_t arrivalNs = 0;
    std::uint64_t dispatchNs = 0;
    std::uint64_t queueAgeMs = 0;
    std::uint64_t submitDurationNs = 0;
    std::uint32_t descriptorSampleRate = 0;
    std::uint32_t adtsSampleRate = 0; // zero means unavailable/not ADTS
    nearcast::media::gstreamer::presentation::HidUnifiedSubmissionTiming submission;
    nearcast::media::gstreamer::presentation::HidUnifiedRouteStatus status =
        nearcast::media::gstreamer::presentation::HidUnifiedRouteStatus::Rejected;
};

struct HidReceiverProviderOptions {
    std::uint32_t defaultAudioSampleRate = 48'000;
    std::uint32_t defaultAudioChannels = 1;
    std::size_t maxPendingEvents = 64;
    std::size_t maxPendingFrames = 16;
    std::size_t maxPendingBytes = 8U * 1024U * 1024U;
    std::function<bool(const AxentMediaPayload&)> authorizePayload;
    // Optional read-only diagnostics, called outside provider/runtime locks.
    std::function<void(const HidReceiverFrameTiming&)> observeFrameTiming;
    // Mixed product owners keep bounded lifecycle observation after withdrawal.
    // Only a fresh video SourceRecovery cycle may re-admit the presentation.
    // Standalone providers retain release-on-retire semantics by default.
    bool observeSourceRestartAfterRetire = false;
};

struct Nt10SourceInfo {
    std::string firmwareVersion;
    std::string model;
    std::string usbHostOs;
};

struct HidReceiverProjectionSnapshot {
    std::string inventoryKey;
    std::string deviceId;
    std::string axentSessionId;
    nearcast::presentation::SessionKey presentationSession;
    nearcast::presentation::ReceiverFence receiverFence;
    std::uint64_t droppedLifecycleEvents = 0;
    bool awaitingSourceRestart = false;
    std::uint64_t parkedFramesDropped = 0;
    std::uint64_t sourceRestarts = 0;
    std::uint64_t lifecycleEventsProcessed = 0;
    std::uint64_t videoCastGeneration = 0;
    std::optional<Nt10SourceInfo> nt10SourceInfo;
    std::string na20FirmwareVersion;
};

struct HidReceiverProviderSnapshot {
    std::size_t activeProjectionCount = 0;
    std::uint64_t droppedLifecycleEvents = 0;
    std::vector<HidReceiverProjectionSnapshot> projections;
    std::vector<HidReceiverProjectionSnapshot> parkedProjections;
};

class HidReceiverProvider {
public:
    HidReceiverProvider(
        axent::AxentHost& host,
        std::shared_ptr<nearcast::media::gstreamer::presentation::
            HidConcurrentPresentationRuntime> runtime,
        HidReceiverProviderOptions options = {});
    ~HidReceiverProvider();

    HidReceiverProvider(const HidReceiverProvider&) = delete;
    HidReceiverProvider& operator=(const HidReceiverProvider&) = delete;

    bool Reconcile(
        const std::vector<HidReceiverProjectionRequest>& requests,
        std::optional<axent::SessionLease> adoptedLease = std::nullopt);
    bool QuiescePresentation();
    // Mixed owners drain the common queue once, then route individual intents.
    bool ApplyRetentionRequest(const nearcast::presentation::RetentionRequest& request);
    void DrainRetentionRequests();
    void Stop();
    HidReceiverProviderSnapshot Snapshot() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nearcast::sources
