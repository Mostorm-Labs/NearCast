#include "media/gstreamer/presentation/PresentationRecoverySupervisor.h"

#include <utility>
#include <algorithm>
#include <cctype>

namespace nearcast::media::gstreamer::presentation {

FailureDisposition ClassifyPresentationFailure(const FailureObservation& observation)
{
    switch (observation.source) {
    case FailureSource::BranchAppSrc:
    case FailureSource::BranchParser:
    case FailureSource::BranchDecoder:
        return {observation.mediaKind == nearcast::presentation::MediaKind::Video
                    ? FailureScope::SessionVideo
                    : FailureScope::SessionAudio,
                FailureAction::Recover, observation.reason};
    case FailureSource::VideoCompositor:
    case FailureSource::VideoOutput:
    case FailureSource::D3D11Device:
        return {FailureScope::SharedVideo, FailureAction::Recover, observation.reason};
    case FailureSource::AudioMixer:
    case FailureSource::AudioOutput:
        return {FailureScope::SharedAudio, FailureAction::Recover, observation.reason};
    case FailureSource::DefaultAudioEndpoint:
        return observation.endpointInvalid
            ? FailureDisposition{FailureScope::SharedAudio,
                                 FailureAction::Recover, observation.reason}
            : FailureDisposition{FailureScope::None,
                                 FailureAction::RecalculateLatency,
                                 observation.reason};
    case FailureSource::BranchEndOfStream:
        return {observation.mediaKind == nearcast::presentation::MediaKind::Video
                    ? FailureScope::SessionVideo
                    : FailureScope::SessionAudio,
                FailureAction::DetachBranch, observation.reason};
    case FailureSource::LatencyMessage:
        return {FailureScope::None, FailureAction::RecalculateLatency, observation.reason};
    case FailureSource::ClockLost:
        return observation.commonClockInvalid
            ? FailureDisposition{FailureScope::PresentationClock,
                                 FailureAction::Recover, observation.reason}
            : FailureDisposition{FailureScope::None,
                                 FailureAction::RecalculateLatency,
                                 observation.reason};
    }
    return {};
}

FailureDisposition ClassifyGStreamerBusMessage(
    std::string_view elementName,
    nearcast::presentation::MediaKind mediaKind,
    PresentationBusMessageKind messageKind,
    bool commonClockInvalid)
{
    if (messageKind == PresentationBusMessageKind::Latency) {
        return ClassifyPresentationFailure(
            {FailureSource::LatencyMessage, mediaKind, false, "gst-latency"});
    }
    if (messageKind == PresentationBusMessageKind::ClockLost) {
        return ClassifyPresentationFailure(
            {FailureSource::ClockLost, mediaKind, commonClockInvalid, "gst-clock-lost"});
    }

    std::string name(elementName);
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
    const bool branchOwned = name.find("session-") != std::string::npos ||
        name.find("appsrc") != std::string::npos ||
        name.find("parse") != std::string::npos ||
        name.find("dec") != std::string::npos;
    if (messageKind == PresentationBusMessageKind::EndOfStream) {
        return branchOwned
            ? ClassifyPresentationFailure(
                  {FailureSource::BranchEndOfStream, mediaKind, false, "gst-branch-eos"})
            : FailureDisposition{FailureScope::None, FailureAction::Ignore,
                                 "gst-nonbranch-eos"};
    }
    if (branchOwned) {
        return ClassifyPresentationFailure(
            {FailureSource::BranchDecoder, mediaKind, false, "gst-branch-error"});
    }
    if (name.find("audiomixer") != std::string::npos ||
        name.find("wasapi") != std::string::npos ||
        name.find("audio-output") != std::string::npos) {
        return ClassifyPresentationFailure(
            {FailureSource::AudioOutput, nearcast::presentation::MediaKind::Audio,
             false, "gst-shared-audio-error"});
    }
    if (name.find("d3d11") != std::string::npos ||
        name.find("compositor") != std::string::npos ||
        name.find("video-output") != std::string::npos) {
        return ClassifyPresentationFailure(
            {FailureSource::VideoOutput, nearcast::presentation::MediaKind::Video,
             false, "gst-shared-video-error"});
    }
    return {mediaKind == nearcast::presentation::MediaKind::Video
                ? FailureScope::SharedVideo
                : FailureScope::SharedAudio,
            FailureAction::Recover, "gst-unknown-shared-element-error"};
}

bool operator==(const RecoveryFence& lhs, const RecoveryFence& rhs) noexcept
{
    return lhs.lifecycleGeneration == rhs.lifecycleGeneration &&
        lhs.presentationClockEpoch == rhs.presentationClockEpoch &&
        lhs.pipelineEpoch == rhs.pipelineEpoch &&
        lhs.branchGeneration == rhs.branchGeneration &&
        lhs.sessionGeneration == rhs.sessionGeneration &&
        lhs.trackGeneration == rhs.trackGeneration &&
        lhs.slotBindingGeneration == rhs.slotBindingGeneration;
}

bool operator!=(const RecoveryFence& lhs, const RecoveryFence& rhs) noexcept
{
    return !(lhs == rhs);
}

std::string PresentationRecoverySupervisor::EpisodeKey(
    FailureScope scope, const std::string& ownerKey)
{
    return std::to_string(static_cast<int>(scope)) + ":" + ownerKey;
}

void PresentationRecoverySupervisor::RecordLocked(
    const Pending& pending, RecoveryPhase phase, std::uint64_t token,
    std::uint64_t oldEpoch, std::uint64_t newEpoch, bool baseTimeRebound,
    std::size_t branchReattachCount)
{
    events_.push_back(RecoveryEvent{pending.scope, phase, pending.ownerKey,
                                    pending.reason, pending.attempt, token,
                                    pending.fence, oldEpoch, newEpoch,
                                    baseTimeRebound, branchReattachCount});
}

RecoveryAuthorization PresentationRecoverySupervisor::Authorize(
    FailureScope scope, std::string ownerKey, const RecoveryFence& fence,
    std::string reason)
{
    std::lock_guard<std::mutex> lock(mutex_);
    Pending pending{scope, std::move(ownerKey), std::move(reason), 0, fence};
    if (scope == FailureScope::None ||
        (lifecycleGeneration_ != 0 && fence.lifecycleGeneration != lifecycleGeneration_)) {
        RecordLocked(pending, RecoveryPhase::ShutdownFenced, 0);
        return {};
    }
    auto& episode = episodes_[EpisodeKey(scope, pending.ownerKey)];
    pending.attempt = episode.attempts;
    if (episode.inFlight) {
        RecordLocked(pending, RecoveryPhase::ReentrantRejected, episode.token);
        return {};
    }
    if (episode.attempts >= kMaximumAttempts) {
        RecordLocked(pending, RecoveryPhase::Exhausted, 0);
        return {};
    }
    ++episode.attempts;
    episode.inFlight = true;
    episode.healthEligible = false;
    episode.token = ++nextToken_;
    episode.fence = fence;
    pending.attempt = episode.attempts;
    pending_[episode.token] = pending;
    RecordLocked(pending, RecoveryPhase::Authorized, episode.token);
    return {true, episode.token, episode.attempts};
}

void PresentationRecoverySupervisor::Started(std::uint64_t token)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = pending_.find(token);
    if (found != pending_.end()) {
        RecordLocked(found->second, RecoveryPhase::Started, token);
    }
}

void PresentationRecoverySupervisor::Complete(
    std::uint64_t token, bool healthy, const RecoveryFence& completionFence,
    std::uint64_t oldEpoch, std::uint64_t newEpoch, bool baseTimeRebound,
    std::size_t branchReattachCount)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = pending_.find(token);
    if (found == pending_.end()) {
        return;
    }
    const auto pending = found->second;
    auto episode = episodes_.find(EpisodeKey(pending.scope, pending.ownerKey));
    if (episode != episodes_.end()) {
        episode->second.inFlight = false;
    }
    const bool stale = completionFence != pending.fence ||
        (lifecycleGeneration_ != 0 &&
         completionFence.lifecycleGeneration != lifecycleGeneration_);
    if (episode != episodes_.end()) {
        episode->second.healthEligible = healthy && !stale;
        episode->second.recoveredEpoch = newEpoch;
    }
    RecordLocked(pending,
                 stale ? RecoveryPhase::StaleEventDropped
                       : (healthy ? RecoveryPhase::Completed : RecoveryPhase::Failed),
                 token, oldEpoch, newEpoch, baseTimeRebound,
                 branchReattachCount);
    pending_.erase(found);
}

void PresentationRecoverySupervisor::MarkHealthy(
    FailureScope scope, const std::string& ownerKey, const RecoveryFence& fence)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (lifecycleGeneration_ != 0 && fence.lifecycleGeneration != lifecycleGeneration_) {
        Pending pending{scope, ownerKey, "healthy-output", 0, fence};
        RecordLocked(pending, RecoveryPhase::StaleEventDropped, 0);
        return;
    }
    const auto found = episodes_.find(EpisodeKey(scope, ownerKey));
    if (found == episodes_.end() || found->second.inFlight ||
        !found->second.healthEligible) {
        return;
    }
    const auto& old = found->second.fence;
    const bool recoveredIdentity = fence.lifecycleGeneration == old.lifecycleGeneration &&
        (scope == FailureScope::SessionVideo || scope == FailureScope::SessionAudio
            ? fence.sessionGeneration == old.sessionGeneration &&
                fence.branchGeneration > old.branchGeneration &&
                fence.pipelineEpoch == old.pipelineEpoch &&
                fence.presentationClockEpoch == old.presentationClockEpoch
            : scope == FailureScope::PresentationClock
                ? fence.presentationClockEpoch >= found->second.recoveredEpoch &&
                    fence.presentationClockEpoch > old.presentationClockEpoch
                : fence.pipelineEpoch >= found->second.recoveredEpoch &&
                    fence.pipelineEpoch > old.pipelineEpoch &&
                    fence.presentationClockEpoch == old.presentationClockEpoch);
    if (!recoveredIdentity) return;
    found->second.attempts = 0;
    found->second.healthEligible = false;
    Pending pending{scope, ownerKey, "healthy-output", 0, fence};
    RecordLocked(pending, RecoveryPhase::Healthy, 0);
}

void PresentationRecoverySupervisor::InvalidateLifecycle(
    std::uint64_t lifecycleGeneration)
{
    std::lock_guard<std::mutex> lock(mutex_);
    lifecycleGeneration_ = lifecycleGeneration;
    for (const auto& entry : pending_) {
        RecordLocked(entry.second, RecoveryPhase::ShutdownFenced, entry.first);
    }
    pending_.clear();
    episodes_.clear();
}

std::vector<RecoveryEvent> PresentationRecoverySupervisor::Events() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return events_;
}

} // namespace nearcast::media::gstreamer::presentation
