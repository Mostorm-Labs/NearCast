#pragma once

#include "media/gstreamer/presentation/PresentationWinGstTypes.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace nearcast::media::gstreamer::presentation {

enum class FailureSource
{
    BranchAppSrc,
    BranchParser,
    BranchDecoder,
    VideoCompositor,
    VideoOutput,
    D3D11Device,
    AudioMixer,
    AudioOutput,
    DefaultAudioEndpoint,
    BranchEndOfStream,
    LatencyMessage,
    ClockLost,
};

enum class FailureAction
{
    Ignore,
    Recover,
    DetachBranch,
    RecalculateLatency,
};

struct FailureObservation
{
    FailureSource source = FailureSource::BranchAppSrc;
    nearcast::presentation::MediaKind mediaKind =
        nearcast::presentation::MediaKind::Video;
    bool commonClockInvalid = false;
    std::string reason;
    bool endpointInvalid = false;
};

struct FailureDisposition
{
    FailureScope scope = FailureScope::None;
    FailureAction action = FailureAction::Ignore;
    std::string reason;
};

FailureDisposition ClassifyPresentationFailure(const FailureObservation& observation);

enum class PresentationBusMessageKind
{
    Error,
    EndOfStream,
    Latency,
    ClockLost,
};

FailureDisposition ClassifyGStreamerBusMessage(
    std::string_view elementName,
    nearcast::presentation::MediaKind mediaKind,
    PresentationBusMessageKind messageKind,
    bool commonClockInvalid = false);

using PresentationFailureCallback = std::function<void(
    FailureObservation,
    std::optional<PresentationBranchHandle>,
    std::uint64_t,
    std::uint64_t)>;

struct RecoveryFence
{
    std::uint64_t lifecycleGeneration = 0;
    std::uint64_t presentationClockEpoch = 0;
    std::uint64_t pipelineEpoch = 0;
    std::uint64_t branchGeneration = 0;
    std::uint64_t sessionGeneration = 0;
    std::uint64_t trackGeneration = 0;
    std::uint64_t slotBindingGeneration = 0;
};

bool operator==(const RecoveryFence& lhs, const RecoveryFence& rhs) noexcept;
bool operator!=(const RecoveryFence& lhs, const RecoveryFence& rhs) noexcept;

enum class RecoveryPhase
{
    Authorized,
    Started,
    Completed,
    Failed,
    Exhausted,
    ReentrantRejected,
    StaleEventDropped,
    ShutdownFenced,
    Healthy,
};

struct RecoveryAuthorization
{
    bool authorized = false;
    std::uint64_t token = 0;
    std::uint32_t attempt = 0;
};

struct RecoveryEvent
{
    FailureScope scope = FailureScope::None;
    RecoveryPhase phase = RecoveryPhase::Failed;
    std::string ownerKey;
    std::string reason;
    std::uint32_t attempt = 0;
    std::uint64_t token = 0;
    RecoveryFence fence;
    std::uint64_t oldEpoch = 0;
    std::uint64_t newEpoch = 0;
    bool baseTimeRebound = false;
    std::size_t branchReattachCount = 0;
};

class PresentationRecoverySupervisor
{
  public:
    static constexpr std::uint32_t kMaximumAttempts = 3;

    RecoveryAuthorization Authorize(FailureScope scope, std::string ownerKey,
                                    const RecoveryFence& fence,
                                    std::string reason = {});
    void Started(std::uint64_t token);
    void Complete(std::uint64_t token, bool healthy,
                  const RecoveryFence& completionFence,
                  std::uint64_t oldEpoch = 0,
                  std::uint64_t newEpoch = 0,
                  bool baseTimeRebound = false,
                  std::size_t branchReattachCount = 0);
    void MarkHealthy(FailureScope scope, const std::string& ownerKey,
                     const RecoveryFence& fence);
    void InvalidateLifecycle(std::uint64_t lifecycleGeneration);
    std::vector<RecoveryEvent> Events() const;

  private:
    struct Episode
    {
        std::uint32_t attempts = 0;
        bool inFlight = false;
        std::uint64_t token = 0;
        RecoveryFence fence;
        bool healthEligible = false;
        std::uint64_t recoveredEpoch = 0;
    };

    struct Pending
    {
        FailureScope scope = FailureScope::None;
        std::string ownerKey;
        std::string reason;
        std::uint32_t attempt = 0;
        RecoveryFence fence;
    };

    static std::string EpisodeKey(FailureScope scope, const std::string& ownerKey);
    void RecordLocked(const Pending& pending, RecoveryPhase phase,
                      std::uint64_t token,
                      std::uint64_t oldEpoch = 0,
                      std::uint64_t newEpoch = 0,
                      bool baseTimeRebound = false,
                      std::size_t branchReattachCount = 0);

    mutable std::mutex mutex_;
    std::uint64_t lifecycleGeneration_ = 0;
    std::uint64_t nextToken_ = 0;
    std::unordered_map<std::string, Episode> episodes_;
    std::unordered_map<std::uint64_t, Pending> pending_;
    std::vector<RecoveryEvent> events_;
};

} // namespace nearcast::media::gstreamer::presentation
