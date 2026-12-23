#include "media/gstreamer/presentation/HidUnifiedPresentationSession.h"

#include "media/gstreamer/presentation/AudioPresentationPipeline.h"
#include "media/gstreamer/presentation/PresentationClockDomainWinGst.h"
#include "media/gstreamer/presentation/PresentationWinGstCapabilities.h"
#include "media/gstreamer/presentation/VideoPresentationPipeline.h"
#include "presentation/AudioMixPolicy.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace nearcast::media::gstreamer::presentation {
namespace {

using nearcast::media::EncodedMediaChunk;
using nearcast::media::EncodedMediaDescriptor;
using nearcast::media::EncodedMediaKind;
using nearcast::presentation::PresentationClockSnapshot;
using nearcast::presentation::ReceiverBinding;
using nearcast::presentation::ReceiverFence;
using nearcast::presentation::SessionKey;

bool sameStreamKey(const nearcast::media::EncodedStreamKey& lhs,
                   const nearcast::media::EncodedStreamKey& rhs)
{
    return lhs.sessionId == rhs.sessionId && lhs.streamId == rhs.streamId &&
        lhs.generation == rhs.generation;
}

} // namespace

struct HidConcurrentPresentationRuntime::RuntimeImpl
{
    struct SessionState
    {
        SessionKey session;
        ReceiverFence receiverFence;
        HidUnifiedSessionModel model;
        std::optional<PresentationBranchHandle> videoHandle;
        std::optional<PresentationBranchHandle> audioHandle;
        std::optional<EncodedMediaDescriptor> videoDescriptor;
        std::optional<EncodedMediaDescriptor> audioDescriptor;
        double sourceAudioGain = 1.0;
        std::uint64_t lastVideoTargetNs = 0;
        std::uint64_t lastAudioTargetNs = 0;
    };

    mutable std::mutex mutex;
    std::mutex wakeMutex;
    std::condition_variable wake;
    std::thread presentationThread;
    bool stopPresentationThread = false;
    bool presentationWorkPending = false;
    bool pollUntilSettled = false;
    bool autoLayoutIdlePoll = false; // Protected by wakeMutex, like the wait predicate.
    std::uint32_t presentationPollMs = 2;
    bool started = false;
    bool clockRecoveryFrozen = false;
    mutable std::mutex recoveryMutex;
    std::condition_variable recoveryWake;
    std::condition_variable recoveryIdle;
    std::thread recoveryThread;
    std::deque<RuntimeFailureNotification> recoveryQueue;
    bool stopRecoveryThread = false;
    bool recoveryInProgress = false;
    std::uint64_t activeRecoveryLifecycle = 0;
    std::uint64_t lifecycleGeneration = 0;
    PresentationRecoverySupervisor recoverySupervisor;
    HidUnifiedPresentationOptions options;
    std::unique_ptr<PresentationClockDomainWinGst> clock;
    std::unique_ptr<VideoPresentationPipeline> video;
    std::unique_ptr<AudioPresentationPipeline> audio;
    nearcast::presentation::HidCapacityOneSessionCoordinator coordinator;
    std::map<std::pair<std::string, std::uint64_t>, std::unique_ptr<SessionState>> sessions;
    std::vector<nearcast::presentation::RetentionRequest> retention;
    std::vector<nearcast::presentation::SlotGeometry> slotGeometry;
    nearcast::presentation::PresentationLayoutEngine layoutEngine;
    nearcast::presentation::MeetingPresentationPolicy meeting;
    std::vector<nearcast::presentation::PresentationControlTarget> touchbackLayoutTargets;
    std::uint64_t lastLayoutApplyMs = 0;
    bool layoutGeometryPending = false;
    std::optional<SessionKey> audioFocus;
    nearcast::presentation::AudioPolicyEngine audioPolicy;
    std::size_t audioAdmissionCursor = 0;
    std::vector<SessionKey> audibleSessions;
    std::vector<double> audioGains;
    std::uint64_t submittedVideo = 0;
    std::uint64_t submittedAudio = 0;
    std::uint64_t rejected = 0;

    RuntimeImpl()
        : coordinator(1, 4, 8U * 1024U * 1024U)
    {
    }

    HidConcurrentPresentationSnapshot SnapshotLocked() const
    {
    HidConcurrentPresentationSnapshot result;
    result.started = started;
    result.sessionCount = sessions.size();
    result.presentationCapacity = options.presentationCapacity;
    result.presentedSession = coordinator.PresentedSession();
    result.presentedSessions = coordinator.PresentedSessions();
    result.slots = coordinator.Slots();
    result.slotGeometry = slotGeometry;
    result.configuredMeeting=meeting.Settings();
    result.meeting=result.configuredMeeting.Effective();result.primarySession=meeting.Primary();
    result.presentationSelected=meeting.PresentationSelected();result.autoEnterSuppressed=meeting.AutoEnterSuppressed();
    result.preferredPrimarySession=meeting.PreferredPrimary();
    result.autoTouchbackRevision=meeting.AutoTouchbackRevision();
    result.meetingRevision=meeting.Revision();result.meetingSuspended=meeting.Suspended();
    result.meetingView=meeting.View();result.sidebarPage=meeting.Page();result.sidebarPageCount=meeting.PageCount();result.audioGains=audioGains;
    result.layoutMode = options.layoutMode;
    result.presentationSurfaceWidth = options.presentationSurfaceWidth;
    result.presentationSurfaceHeight = options.presentationSurfaceHeight;
    result.canvasMode = options.canvasMode;
    result.canvasBaseWidth = options.canvasBaseWidth;
    result.canvasBaseHeight = options.canvasBaseHeight;
    result.canvasMaxWidth = options.canvasMaxWidth;
    result.canvasMaxHeight = options.canvasMaxHeight;
    result.layoutSettling = layoutEngine.Settling() || layoutGeometryPending;
    result.audioFocus = audioFocus;
    result.audioControlMode = audioPolicy.ControlMode();
    result.audioMixMode = audioPolicy.MixMode();
    result.enabledAudioSessions = audioPolicy.EnabledSessions();
    result.masterMuted = audioPolicy.MasterMuted();
    result.audibleSessions = audibleSessions;
    if (video) result.videoPipeline = video->Snapshot();
    if (audio) result.audioPipeline = audio->Snapshot();
    result.submittedVideo = submittedVideo;
    result.submittedAudio = submittedAudio;
    result.rejected = rejected;
    result.lifecycleGeneration = lifecycleGeneration;
    {
        std::lock_guard<std::mutex> recoveryLock(recoveryMutex);
        result.recoveryInProgress = recoveryInProgress ||
            !recoveryQueue.empty();
    }
    return result;
    }

    std::optional<HidConcurrentSessionRuntimeSnapshot> SessionSnapshotLocked(const SessionKey& session) const
    {
    const auto* state = Find(session);
    if (!state) {
        return std::nullopt;
    }
    HidConcurrentSessionRuntimeSnapshot result;
    result.session = state->session;
    result.receiverFence = state->receiverFence;
    result.model = state->model.Snapshot();
    const auto semantic = coordinator.Snapshot(session);
    if (!semantic) {
        return std::nullopt;
    }
    result.semantic = *semantic;
    result.videoBranchHandle = state->videoHandle;
    result.audioBranchHandle = state->audioHandle;
    if (state->videoHandle && video)
        result.videoBranch = video->Branch(*state->videoHandle);
    if (state->audioHandle && audio)
        result.audioBranch = audio->Branch(*state->audioHandle);
    return result;
    }

    SessionState* Find(const SessionKey& session)
    {
        const auto found = sessions.find(std::make_pair(session.id, session.generation));
        return found == sessions.end() ? nullptr : found->second.get();
    }

    const SessionState* Find(const SessionKey& session) const
    {
        const auto found = sessions.find(std::make_pair(session.id, session.generation));
        return found == sessions.end() ? nullptr : found->second.get();
    }

    const SessionState* FindCurrent(std::string_view receiverLocalSessionId) const
    {
        const SessionState* current = nullptr;
        for (const auto& entry : sessions) {
            const auto& candidate = *entry.second;
            if (candidate.session.id == receiverLocalSessionId &&
                (!current || candidate.session.generation > current->session.generation)) {
                current = &candidate;
            }
        }
        return current;
    }

    static bool Current(const SessionState& state, const ReceiverFence& fence)
    {
        return state.receiverFence == fence;
    }

    void RequestPresentationPoll()
    {
        {
            std::lock_guard<std::mutex> lock(wakeMutex);
            presentationWorkPending = true;
        }
        wake.notify_one();
    }

    bool AdaptVideoCanvasLocked(const EncodedMediaDescriptor& descriptor)
    {
        if (descriptor.kind != EncodedMediaKind::Video || !video ||
            descriptor.width == 0 || descriptor.height == 0) {
            return true;
        }
        auto width = options.canvasBaseWidth;
        auto height = options.canvasBaseHeight;
        if (options.canvasMode == PresentationCanvasMode::Adaptive) {
            // Resolution may grow, but source orientation must not reshape the
            // output canvas. Independent width/height maxima retain a portrait
            // height and then letterbox a desktop twice inside a wide window.
            if (descriptor.width <= options.presentationSurfaceWidth &&
                descriptor.height <= options.presentationSurfaceHeight) return true;
            if (width == 0 || height == 0) return false;
            const auto requiredScale = std::max(
                static_cast<double>(std::max(options.presentationSurfaceWidth, descriptor.width)) / width,
                static_cast<double>(std::max(options.presentationSurfaceHeight, descriptor.height)) / height);
            const auto maximumScale = std::min(
                static_cast<double>(options.canvasMaxWidth) / width,
                static_cast<double>(options.canvasMaxHeight) / height);
            const auto scale = std::min(requiredScale, maximumScale);
            // Round up to even output pixels; both configured axis limits still
            // apply. Already-contained sources above cannot accumulate rounding.
            width = std::min(options.canvasMaxWidth,
                static_cast<std::uint32_t>(std::ceil(width * scale / 2.0) * 2.0));
            height = std::min(options.canvasMaxHeight,
                static_cast<std::uint32_t>(std::ceil(height * scale / 2.0) * 2.0));
        }
        if (width == options.presentationSurfaceWidth &&
            height == options.presentationSurfaceHeight) {
            return true;
        }
        if (!nearcast::presentation::IsCanvasSizeSupported(width, height)) return false;
        const auto rebuilt = video->ReconfigureCanvas(width, height).get();
        if (!rebuilt.rebuilt || !ApplyReattachmentsLocked(EncodedMediaKind::Video, rebuilt)) {
            return false;
        }
        for (const auto& reattachment : rebuilt.reattachments) {
            if (auto* state = Find(reattachment.newHandle.session)) {
                state->model.BeginBranchRecovery(EncodedMediaKind::Video);
            }
        }
        RequestPresentationPoll();
        options.presentationSurfaceWidth = width;
        options.presentationSurfaceHeight = height;
        return true;
    }

    static std::string RecoveryOwnerKey(
        FailureScope scope, const std::optional<PresentationBranchHandle>& branch)
    {
        if (branch) {
            return branch->session.id +
                (branch->mediaKind == nearcast::presentation::MediaKind::Video
                     ? "/video"
                     : "/audio");
        }
        switch (scope) {
        case FailureScope::SharedVideo: return "shared-video";
        case FailureScope::SharedAudio: return "shared-audio";
        case FailureScope::PresentationClock: return "presentation-clock";
        default: return "unowned";
        }
    }

    RecoveryFence FenceFor(const RuntimeFailureNotification& notification) const
    {
        RecoveryFence fence;
        fence.lifecycleGeneration = notification.lifecycleGeneration;
        fence.presentationClockEpoch = notification.presentationClockEpoch;
        fence.pipelineEpoch = notification.pipelineEpoch;
        if (notification.branch) {
            fence.branchGeneration = notification.branch->branchGeneration;
            fence.sessionGeneration = notification.branch->session.generation;
            fence.trackGeneration = notification.branch->trackGeneration;
            fence.slotBindingGeneration = notification.branch->slotBindingGeneration;
        }
        return fence;
    }

    bool ApplyReattachmentsLocked(
        EncodedMediaKind kind, const PipelineRebuildResult& rebuilt)
    {
        for (const auto& reattachment : rebuilt.reattachments) {
            auto* state = Find(reattachment.oldHandle.session);
            if (!state) return false;
            auto& handle = Handle(*state, kind);
            if (!handle || *handle != reattachment.oldHandle) return false;
            if (kind == EncodedMediaKind::Video || !options.enableVideo) {
                const auto admission = coordinator.Snapshot(state->session);
                if (!admission || admission->receiverFence != state->receiverFence ||
                    admission->trackGeneration != reattachment.oldHandle.trackGeneration ||
                    admission->pipelineEpoch != reattachment.oldHandle.pipelineEpoch ||
                    reattachment.newHandle.pipelineEpoch <=
                        reattachment.oldHandle.pipelineEpoch) {
                    return false;
                }
            }
        }
        for (const auto& reattachment : rebuilt.reattachments) {
            auto* state = Find(reattachment.oldHandle.session);
            if ((kind == EncodedMediaKind::Video || !options.enableVideo) &&
                !coordinator.RebindPipelineEpoch(
                    state->session, state->receiverFence,
                    reattachment.oldHandle.trackGeneration,
                    reattachment.oldHandle.pipelineEpoch,
                    reattachment.newHandle.pipelineEpoch)) {
                return false;
            }
            auto& handle = Handle(*state, kind);
            handle = reattachment.newHandle;
        }
        return true;
    }

    void RunRecoveryControl()
    {
        for (;;) {
            RuntimeFailureNotification notification;
            {
                std::unique_lock<std::mutex> lock(recoveryMutex);
                recoveryWake.wait(lock, [this] {
                    return stopRecoveryThread || !recoveryQueue.empty();
                });
                if (stopRecoveryThread && recoveryQueue.empty()) return;
                notification = std::move(recoveryQueue.front());
                recoveryQueue.pop_front();
                recoveryInProgress = true;
            }

            const auto disposition = ClassifyPresentationFailure(notification.observation);
            const auto fence = FenceFor(notification);
            const auto ownerKey = RecoveryOwnerKey(disposition.scope, notification.branch);
            const auto authorization = recoverySupervisor.Authorize(
                disposition.scope, ownerKey, fence, disposition.reason);
            bool recovered = false;
            std::uint64_t oldEpoch = notification.pipelineEpoch;
            std::uint64_t newEpoch = oldEpoch;
            bool baseTimeRebound = false;
            std::size_t reattachCount = 0;
            if (authorization.authorized) {
                recoverySupervisor.Started(authorization.token);
                if (disposition.action == FailureAction::DetachBranch &&
                    notification.branch) {
                    const auto kind = notification.branch->mediaKind ==
                            nearcast::presentation::MediaKind::Audio
                        ? EncodedMediaKind::Audio
                        : EncodedMediaKind::Video;
                    std::future<bool> pending;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        auto* state = Find(notification.branch->session);
                        if (started && lifecycleGeneration == fence.lifecycleGeneration &&
                            state && Handle(*state, kind) &&
                            *Handle(*state, kind) == *notification.branch) {
                            pending = kind == EncodedMediaKind::Video
                                ? video->EndOfStreamAndDetach(*notification.branch)
                                : audio->EndOfStreamAndDetach(*notification.branch);
                        }
                    }
                    recovered = pending.valid() && pending.get();
                    if (recovered) {
                        std::lock_guard<std::mutex> lock(mutex);
                        auto* state = Find(notification.branch->session);
                        if (!started || lifecycleGeneration != fence.lifecycleGeneration ||
                            !state || !Handle(*state, kind) ||
                            *Handle(*state, kind) != *notification.branch) {
                            recovered = false;
                        } else {
                            auto& descriptor = Descriptor(*state, kind);
                            if (descriptor) state->model.CloseTrack(kind, descriptor->key);
                            Handle(*state, kind).reset();
                            descriptor.reset();
                        }
                    }
                } else if ((disposition.scope == FailureScope::SessionVideo ||
                            disposition.scope == FailureScope::SessionAudio) &&
                           notification.branch) {
                    const auto kind = disposition.scope == FailureScope::SessionAudio
                        ? EncodedMediaKind::Audio
                        : EncodedMediaKind::Video;
                    std::future<BranchCommandResult> pending;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        auto* state = Find(notification.branch->session);
                        if (started && lifecycleGeneration == fence.lifecycleGeneration &&
                            state && Handle(*state, kind) &&
                            *Handle(*state, kind) == *notification.branch) {
                            state->model.BeginBranchRecovery(kind);
                            pending = kind == EncodedMediaKind::Video
                                ? video->RebuildBranch(*notification.branch)
                                : audio->RebuildBranch(*notification.branch);
                        }
                    }
                    const auto rebuilt = pending.valid()
                        ? pending.get()
                        : BranchCommandResult{};
                    if (rebuilt.accepted && rebuilt.handle) {
                        std::lock_guard<std::mutex> lock(mutex);
                        auto* state = Find(notification.branch->session);
                        if (started && lifecycleGeneration == fence.lifecycleGeneration &&
                            state && Handle(*state, kind) &&
                            *Handle(*state, kind) == *notification.branch) {
                            Handle(*state, kind) = *rebuilt.handle;
                            recovered = true;
                            RequestPresentationPoll();
                        }
                    }
                } else if (disposition.scope == FailureScope::SharedVideo ||
                           disposition.scope == FailureScope::SharedAudio) {
                    const auto kind = disposition.scope == FailureScope::SharedAudio
                        ? EncodedMediaKind::Audio
                        : EncodedMediaKind::Video;
                    std::future<PipelineRebuildResult> pending;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        const auto current = kind == EncodedMediaKind::Video
                            ? (video ? video->Snapshot() : ProductPipelineSnapshot{})
                            : (audio ? audio->Snapshot() : ProductPipelineSnapshot{});
                        if (started && lifecycleGeneration == fence.lifecycleGeneration &&
                            current.pipelineEpoch == fence.pipelineEpoch) {
                            pending = kind == EncodedMediaKind::Video
                                ? video->Rebuild()
                                : audio->Rebuild();
                        }
                    }
                    const auto rebuilt = pending.valid()
                        ? pending.get()
                        : PipelineRebuildResult{};
                    if (rebuilt.rebuilt) {
                        std::lock_guard<std::mutex> lock(mutex);
                        if (started && lifecycleGeneration == fence.lifecycleGeneration &&
                            ApplyReattachmentsLocked(kind, rebuilt)) {
                            if (kind == EncodedMediaKind::Video) {
                                for (const auto& reattachment : rebuilt.reattachments) {
                                    if (auto* state = Find(reattachment.newHandle.session)) {
                                        state->model.BeginBranchRecovery(kind);
                                    }
                                }
                            }
                            recovered = true;
                            oldEpoch = rebuilt.oldPipelineEpoch;
                            newEpoch = rebuilt.newPipelineEpoch;
                            baseTimeRebound = rebuilt.newBaseTimeNs != rebuilt.oldBaseTimeNs;
                            reattachCount = rebuilt.reattachments.size();
                            RequestPresentationPoll();
                        }
                    }
                } else if (disposition.scope == FailureScope::PresentationClock) {
                    PresentationClockSnapshot oldClock;
                    PresentationClockDomainWinGst* oldClockOwner = nullptr;
                    VideoPresentationPipeline* videoOwner = nullptr;
                    AudioPresentationPipeline* audioOwner = nullptr;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        if (started && lifecycleGeneration == fence.lifecycleGeneration && clock) {
                            const auto snapshot = clock->Snapshot();
                            if (snapshot.presentationClockEpoch ==
                                fence.presentationClockEpoch) {
                                clockRecoveryFrozen = true;
                                oldClock = {snapshot.presentationClockEpoch,
                                            snapshot.nowClockTimeNs};
                                oldClockOwner = clock.get();
                                videoOwner = video.get();
                                audioOwner = audio.get();
                            }
                        }
                    }
                    auto replacement = std::make_unique<PresentationClockDomainWinGst>();
                    const bool replacementStarted = oldClockOwner && replacement->Start();
                    const auto replacementSnapshot = replacementStarted
                        ? replacement->Snapshot()
                        : ClockDomainSnapshot{};
                    auto videoRebuilt = videoOwner && replacementStarted
                        ? videoOwner->RebindClock(*replacement).get()
                        : PipelineRebuildResult{};
                    auto audioRebuilt = audioOwner && replacementStarted
                        ? audioOwner->RebindClock(*replacement).get()
                        : PipelineRebuildResult{};
                    if ((!videoOwner || videoRebuilt.rebuilt) &&
                        (!audioOwner || audioRebuilt.rebuilt) && replacementStarted) {
                        std::lock_guard<std::mutex> lock(mutex);
                        const PresentationClockSnapshot newClock{
                            replacementSnapshot.presentationClockEpoch,
                            replacementSnapshot.nowClockTimeNs};
                        bool mappingsRenewed = started &&
                            lifecycleGeneration == fence.lifecycleGeneration;
                        if (mappingsRenewed && videoOwner) {
                            mappingsRenewed = ApplyReattachmentsLocked(
                                EncodedMediaKind::Video, videoRebuilt);
                        }
                        if (mappingsRenewed && audioOwner) {
                            mappingsRenewed = ApplyReattachmentsLocked(
                                EncodedMediaKind::Audio, audioRebuilt);
                        }
                        for (auto& entry : sessions) {
                            mappingsRenewed = mappingsRenewed &&
                                entry.second->model.RenewPresentationClock(oldClock, newClock);
                        }
                        if (mappingsRenewed) {
                            clock = std::move(replacement);
                            clockRecoveryFrozen = false;
                            recovered = true;
                            oldEpoch = oldClock.presentationClockEpoch;
                            newEpoch = newClock.presentationClockEpoch;
                            baseTimeRebound = true;
                            reattachCount = videoRebuilt.reattachments.size() +
                                audioRebuilt.reattachments.size();
                            RequestPresentationPoll();
                        }
                    }
                }
                recoverySupervisor.Complete(
                    authorization.token, recovered, fence, oldEpoch, newEpoch,
                    baseTimeRebound, reattachCount);
            }
            {
                std::lock_guard<std::mutex> lock(recoveryMutex);
                recoveryInProgress = false;
                if (recoveryQueue.empty()) recoveryIdle.notify_all();
            }
        }
    }

    std::vector<SessionKey> ControlledSourcesLocked() const
    {
        std::vector<SessionKey> sources;
        if (touchbackLayoutTargets.empty()) return sources;
        for (const auto& slot : coordinator.Slots()) {
            if (!slot.occupant) continue;
            const nearcast::presentation::PresentationControlTarget current{
                *slot.occupant, slot.slotId, slot.bindingGeneration, lifecycleGeneration};
            if (std::find(touchbackLayoutTargets.begin(), touchbackLayoutTargets.end(), current) != touchbackLayoutTargets.end())
                sources.push_back(current.session);
        }
        return sources;
    }

    void ReconcilePoliciesLocked(const std::vector<SessionKey>& presented)
    {
        std::vector<SessionKey> admissions;
        const auto& events=coordinator.Events();
        for (;audioAdmissionCursor<events.size();++audioAdmissionCursor) {
            if(events[audioAdmissionCursor].kind==nearcast::presentation::PresentationControlEventKind::CandidateActivated)
                admissions.push_back(events[audioAdmissionCursor].candidate);
        }
        // Coordinator CandidateActivated follows SlotBindingCommit. Ordinary
        // recovery readiness does not emit it and cannot reset saved intent.
        audioPolicy.ReconcilePresented(presented,admissions,admissions);
        meeting.Reconcile(presented,admissions,ControlledSourcesLocked());
        audioPolicy.FollowPrimary(meeting.Settings().enabled&&meeting.Settings().audioFollow?meeting.Primary():std::nullopt);
        audioFocus = audioPolicy.Focus();
    }
    bool ApplyAudioPolicyLocked(
        const std::vector<SessionKey>& presented,
        const std::vector<nearcast::presentation::RetentionRequest>& = {})
    {
        ReconcilePoliciesLocked(presented);
        if (!audio) {
            return false;
        }
        std::vector<nearcast::presentation::AudioSessionState> audioStates;
        for (const auto& session : presented) {
            const auto* state = Find(session);
            if (!state || !state->audioHandle) {
                continue;
            }
            const auto branch = audio->Branch(*state->audioHandle);
            const bool ready = branch &&
                (branch->state == BranchLifecycleState::Ready ||
                 branch->state == BranchLifecycleState::Active);
            audioStates.push_back(
                nearcast::presentation::AudioSessionState{session, true, ready, true});
        }
        auto effective = audioPolicy.Evaluate(audioStates,
            nearcast::presentation::AudioPlatformCapability{options.presentationCapacity});
        std::vector<AudioBranchParticipation> participation;
        // A video EOS can withdraw presentation while its independent audio
        // track remains open. Include every ready audio branch so omitted /
        // withdrawn sessions are explicitly muted before a new focus sounds.
        for (const auto& entry : sessions) {
            const auto* runtimeState = entry.second.get();
            if (!runtimeState->audioHandle) continue;
            const auto branch = audio->Branch(*runtimeState->audioHandle);
            if (!branch || (branch->state != BranchLifecycleState::Ready &&
                            branch->state != BranchLifecycleState::Active)) continue;
            const auto selected=std::find(effective.audibleSessions.begin(),effective.audibleSessions.end(),runtimeState->session);
            const bool audible=selected!=effective.audibleSessions.end();
            double gain=0.0;
            if(audible) {
                auto& applied=effective.gains[static_cast<std::size_t>(selected-effective.audibleSessions.begin())];
                applied*=runtimeState->sourceAudioGain;
                gain=applied;
            }
            participation.push_back(AudioBranchParticipation{*runtimeState->audioHandle,audible,gain});
        }
        if (participation.empty()) {
            audibleSessions.clear();
            audioGains.clear();
            return true;
        } else if (audio->ApplyParticipation(participation).get()) {
            audibleSessions = effective.audibleSessions;
            audioGains = effective.gains;
            return true;
        }
        return false;
    }

    bool ProcessPresentationLocked()
    {
        if (!started || clockRecoveryFrozen) {
            return false;
        }
        for (auto& entry : sessions) {
            auto& state = *entry.second;
            const auto semantic = coordinator.Snapshot(state.session);
            if (!semantic || semantic->eligibility !=
                    nearcast::presentation::PresentationEligibility::Priming) {
                continue;
            }
            auto& handle = options.enableVideo
                ? state.videoHandle
                : state.audioHandle;
            if (!handle) {
                continue;
            }
            const auto branch = options.enableVideo
                ? video->Branch(*handle)
                : audio->Branch(*handle);
            const auto targetNs = options.enableVideo
                ? state.lastVideoTargetNs
                : state.lastAudioTargetNs;
            // Audio policy can activate a ready branch between admission polls.
            // A priming audio-only session can still claim its slot in that case.
            const bool ready = branch &&
                (branch->state == BranchLifecycleState::Ready ||
                 (!options.enableVideo && branch->state == BranchLifecycleState::Active));
            if (ready && targetNs != 0) {
                if (coordinator.QueueMediaReady(
                        state.session, state.receiverFence, handle->trackGeneration,
                        handle->pipelineEpoch, targetNs)) {
                    coordinator.DrainIngress(
                        state.session, std::numeric_limits<std::size_t>::max());
                }
            }
        }

        // At capacity the victim is chosen before primary reconciliation.
        // Protect the same exact bindings here, while keeping Grid's policy.
        const auto displaced = coordinator.DrainMediaReady(
            meeting.PresentationSelected() ? ControlledSourcesLocked() : std::vector<SessionKey>{});
        const auto presented = coordinator.PresentedSessions();
        const auto slots = coordinator.Slots();
        ReconcilePoliciesLocked(presented);
        if (presented.empty()) {
            slotGeometry.clear();
            layoutEngine.Reset();
            layoutGeometryPending = false;
            lastLayoutApplyMs = 0;
        }

        if (video && !presented.empty()) {
            std::vector<nearcast::presentation::LayoutContent> content;
            std::vector<nearcast::presentation::MeetingSlot> meetingSlots;
            for (const auto& slot : slots) {
                if (slot.occupant) {
                    const auto* state = Find(*slot.occupant);
                    const auto branch = state && state->videoHandle
                        ? video->Branch(*state->videoHandle) : std::optional<BranchSnapshot>{};
                    content.push_back({slot.slotId,
                        branch ? branch->decodedVideoDisplayAspectRatio : 0.0,
                        slot.bindingGeneration});
                    meetingSlots.push_back({slot.slotId,slot.bindingGeneration,*slot.occupant,
                        branch ? branch->decodedVideoDisplayAspectRatio : 0.0});
                }
            }
            const auto uiNowMs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
            const auto meetingLayout=meeting.Geometry(meetingSlots,{static_cast<double>(options.presentationSurfaceWidth),static_cast<double>(options.presentationSurfaceHeight)});
            // Reset only geometry interpolation at a view transition, never media or slot identity.
            if(meetingLayout)layoutEngine.Reset();
            const auto layout = meetingLayout?meetingLayout:layoutEngine.Update(
                content,
                nearcast::presentation::SurfaceExtent{
                    static_cast<double>(options.presentationSurfaceWidth),
                    static_cast<double>(options.presentationSurfaceHeight)}, uiNowMs);
            if (layout) {
                layoutGeometryPending = *layout != slotGeometry;
                bool activating = false;
                std::vector<VideoBranchLayout> bindings;
                for (const auto& geometry : *layout) {
                    const auto slot = std::find_if(
                        slots.begin(), slots.end(), [&geometry](const auto& candidate) {
                            return candidate.slotId == geometry.slotId;
                        });
                    if (slot == slots.end() || !slot->occupant) {
                        continue;
                    }
                    auto* state = Find(*slot->occupant);
                    if (!state || !state->videoHandle) {
                        continue;
                    }
                    const auto branch = video->Branch(*state->videoHandle);
                    if (!branch || (branch->state != BranchLifecycleState::Ready &&
                                    branch->state != BranchLifecycleState::Active)) {
                        continue;
                    }
                    activating = activating || branch->state == BranchLifecycleState::Ready ||
                        state->videoHandle->slotBindingGeneration != slot->bindingGeneration;
                    bindings.push_back(VideoBranchLayout{
                        *state->videoHandle, slot->bindingGeneration, geometry});
                }
                std::vector<PresentationBranchHandle> withdrawing;
                for (const auto& request : displaced) {
                    if (const auto* victim = Find(request.session);
                        victim && victim->videoHandle) {
                        withdrawing.push_back(*victim->videoHandle);
                    }
                }
                // A shared rebuild can leave one already-presented session
                // Priming while its source is quiet. Reactivate the ready
                // peers without waiting for that session's next keyframe.
                // A new cutover still commits its full layout atomically.
                const bool frameDue = options.layoutMode == nearcast::presentation::LayoutMode::FixedRatio ||
                    lastLayoutApplyMs == 0 || uiNowMs - lastLayoutApplyMs >= 16;
                if ((activating || !withdrawing.empty() || (layoutGeometryPending && frameDue)) && !bindings.empty() &&
                    (bindings.size() == presented.size() || displaced.empty())) {
                    const auto applied = video->ApplyLayout(bindings, withdrawing).get();
                    if (applied.applied && applied.handles.size() == bindings.size()) {
                        for (std::size_t index = 0; index < bindings.size(); ++index) {
                            if (auto* state = Find(bindings[index].handle.session)) {
                                state->videoHandle = applied.handles[index];
                            }
                        }
                        slotGeometry = *layout;
                        layoutGeometryPending = false;
                        lastLayoutApplyMs = uiNowMs;
                    }
                }
            }
        }

        ApplyAudioPolicyLocked(presented, displaced);
        for (const auto& request : displaced) {
            if (auto* victim = Find(request.session)) {
                Detach(*victim, EncodedMediaKind::Video, false);
                Detach(*victim, EncodedMediaKind::Audio, false);
            }
            retention.push_back(request);
        }

        for (const auto& entry : sessions) {
            const auto semantic = coordinator.Snapshot(entry.second->session);
            if (semantic && semantic->eligibility ==
                    nearcast::presentation::PresentationEligibility::Priming &&
                semantic->queuedBuffers != 0) {
                return true;
            }
            if (!semantic || semantic->eligibility !=
                    nearcast::presentation::PresentationEligibility::Presented) {
                continue;
            }
            const auto branchIsSettling = [](const auto& pipeline,
                                             const auto& handle,
                                             std::uint64_t targetNs) {
                if (!pipeline || !handle || targetNs == 0) {
                    return false;
                }
                const auto branch = pipeline->Branch(*handle);
                // A graph callback can publish Ready after the layout/audio-policy
                // pass above. Keep polling until that Ready branch is activated;
                // otherwise the control lane can sleep with a usable branch idle.
                return branch && (branch->state == BranchLifecycleState::Priming ||
                                  branch->state == BranchLifecycleState::Ready);
            };
            if (branchIsSettling(video, entry.second->videoHandle,
                                  entry.second->lastVideoTargetNs) ||
                branchIsSettling(audio, entry.second->audioHandle,
                                  entry.second->lastAudioTargetNs)) {
                return true;
            }
        }
        return layoutEngine.Settling() || layoutGeometryPending;
    }

    void RunPresentationControl()
    {
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(wakeMutex);
                if (pollUntilSettled) {
                    wake.wait_for(lock, std::chrono::milliseconds(presentationPollMs), [this] {
                        return stopPresentationThread || presentationWorkPending;
                    });
                } else if (autoLayoutIdlePoll) {
                    // CAPS can arrive after the last submitted static frame.
                    // Observe only Auto Fit Content at low rate when media is idle.
                    wake.wait_for(lock, std::chrono::milliseconds(100), [this] {
                        return stopPresentationThread || presentationWorkPending;
                    });
                } else {
                    wake.wait(lock, [this] {
                        return stopPresentationThread || presentationWorkPending;
                    });
                }
                if (stopPresentationThread) {
                    return;
                }
                presentationWorkPending = false;
            }

            bool stillSettling = false;
            bool layoutSettling = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                stillSettling = ProcessPresentationLocked();
                layoutSettling = layoutEngine.Settling() || layoutGeometryPending;
            }
            {
                std::lock_guard<std::mutex> lock(wakeMutex);
                pollUntilSettled = stillSettling;
                presentationPollMs = layoutSettling ? 16 : 2;
            }
        }
    }

    std::optional<PresentationBranchHandle>& Handle(SessionState& state,
                                                     EncodedMediaKind kind)
    {
        return kind == EncodedMediaKind::Audio
            ? state.audioHandle
            : state.videoHandle;
    }

    std::optional<EncodedMediaDescriptor>& Descriptor(SessionState& state,
                                                       EncodedMediaKind kind)
    {
        return kind == EncodedMediaKind::Audio
            ? state.audioDescriptor
            : state.videoDescriptor;
    }

    bool Detach(SessionState& state, EncodedMediaKind kind, bool wait = true,
                bool signalEndOfStream = false)
    {
        auto& handle = Handle(state, kind);
        auto& descriptor = Descriptor(state, kind);
        if (!handle) {
            return true;
        }
        auto pending = kind == EncodedMediaKind::Audio
            ? (audio ? (signalEndOfStream
                    ? audio->EndOfStreamAndDetach(*handle)
                    : audio->Detach(*handle))
                     : std::future<bool>{})
            : (video ? (signalEndOfStream
                    ? video->EndOfStreamAndDetach(*handle)
                    : video->Detach(*handle))
                     : std::future<bool>{});
        const bool detached = pending.valid() && (!wait || pending.get());
        if (!detached) {
            return false;
        }
        if (descriptor) {
            state.model.CloseTrack(kind, descriptor->key);
        }
        handle.reset();
        descriptor.reset();
        return true;
    }

    bool RebuildBranchLocked(SessionState& state, EncodedMediaKind kind)
    {
        auto& handle = Handle(state, kind);
        auto& descriptor = Descriptor(state, kind);
        if (!handle || !descriptor) {
            return false;
        }
        auto pending = kind == EncodedMediaKind::Audio
            ? (audio ? audio->RebuildBranch(*handle)
                     : std::future<BranchCommandResult>{})
            : (video ? video->RebuildBranch(*handle)
                     : std::future<BranchCommandResult>{});
        if (!pending.valid()) return false;
        const auto rebuilt = pending.get();
        if (!rebuilt.accepted || !rebuilt.handle) return false;
        handle = *rebuilt.handle;
        state.model.BeginBranchRecovery(kind);
        return true;
    }

    void StopLocked()
    {
        for (auto& entry : sessions) {
            auto& state = *entry.second;
            Detach(state, EncodedMediaKind::Video);
            Detach(state, EncodedMediaKind::Audio);
            state.model.End(state.session.generation);
        }
        sessions.clear();
        retention.clear();
        slotGeometry.clear();
        layoutEngine.Reset();
        layoutGeometryPending = false;
        lastLayoutApplyMs = 0;
        audioFocus.reset();
        audioPolicy = nearcast::presentation::AudioPolicyEngine{};
        meeting=nearcast::presentation::MeetingPresentationPolicy{};audioGains.clear();
        touchbackLayoutTargets.clear();
        audioAdmissionCursor = 0;
        audibleSessions.clear();
        if (audio) audio->Stop();
        if (video) video->Stop();
        if (clock) clock->Stop();
        audio.reset();
        video.reset();
        clock.reset();
        started = false;
        clockRecoveryFrozen = false;
    }
};

HidConcurrentPresentationRuntime::HidConcurrentPresentationRuntime()
    : runtime_(std::make_unique<RuntimeImpl>())
{
}

HidConcurrentPresentationRuntime::~HidConcurrentPresentationRuntime()
{
    Stop();
}

bool HidConcurrentPresentationRuntime::Start(
    const HidUnifiedPresentationOptions& options)
{
    Stop();
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if ((!options.enableVideo && !options.enableAudio) ||
        options.presentationCapacity < 1 || options.presentationCapacity > 16 ||
        !nearcast::presentation::IsCanvasSizeSupported(options.presentationSurfaceWidth, options.presentationSurfaceHeight) ||
        !nearcast::presentation::IsCanvasSizeSupported(options.canvasMaxWidth, options.canvasMaxHeight) ||
        options.presentationSurfaceWidth > options.canvasMaxWidth || options.presentationSurfaceHeight > options.canvasMaxHeight ||
        options.canvasBaseWidth == 0 || options.canvasBaseHeight == 0 ||
        options.canvasMaxWidth < options.canvasBaseWidth || options.canvasMaxHeight < options.canvasBaseHeight ||
        !nearcast::presentation::CreateLayoutStrategy(options.layoutMode) ||
        !nearcast::presentation::ParseAudioControlMode(nearcast::presentation::AudioControlModeName(options.audioControlMode)) ||
        !nearcast::presentation::ParseAudioMixMode(nearcast::presentation::AudioMixModeName(options.audioMixMode))) {
        return false;
    }
    const auto capabilities = ProbeUnifiedPresentationCapabilities();
    if (!capabilities.unifiedPresentationAvailable) {
        return false;
    }
    runtime_->clock = std::make_unique<PresentationClockDomainWinGst>();
    if (!runtime_->clock->Start()) {
        runtime_->StopLocked();
        return false;
    }
    runtime_->options = options;
    runtime_->audioPolicy = nearcast::presentation::AudioPolicyEngine(options.audioControlMode,options.audioMixMode);
    runtime_->layoutEngine = nearcast::presentation::PresentationLayoutEngine(options.layoutMode);
    runtime_->meeting.SetLayout(options.startInPresentation);
    runtime_->meeting.Configure(options.meeting);
    if (options.enableVideo) {
        runtime_->video = std::make_unique<VideoPresentationPipeline>();
        VideoPipelineConfig config;
        config.outputMode = options.outputMode;
        config.presentationWidth = options.presentationSurfaceWidth;
        config.presentationHeight = options.presentationSurfaceHeight;
        config.windowHandle = options.videoWindowHandle;
        config.ingressBufferCapacity = options.videoBufferCapacity;
        config.ingressByteCapacity = options.videoByteCapacity;
        if (!runtime_->video->Start(*runtime_->clock, config)) {
            runtime_->StopLocked();
            return false;
        }
    }
    if (options.enableAudio) {
        runtime_->audio = std::make_unique<AudioPresentationPipeline>();
        AudioPipelineConfig config;
        config.diagnosticsEnabled = options.mediaDiagnostics;
        config.outputMode = options.outputMode;
        config.ingressBufferCapacity = options.audioBufferCapacity;
        config.ingressByteCapacity = options.audioByteCapacity;
        if (!runtime_->audio->Start(*runtime_->clock, config)) {
            runtime_->StopLocked();
            return false;
        }
    }
    runtime_->coordinator = nearcast::presentation::HidCapacityOneSessionCoordinator(
        options.presentationCapacity,
        options.videoBufferCapacity,
        options.videoByteCapacity);
    runtime_->submittedVideo = 0;
    runtime_->submittedAudio = 0;
    runtime_->rejected = 0;
    ++runtime_->lifecycleGeneration;
    runtime_->recoverySupervisor.InvalidateLifecycle(runtime_->lifecycleGeneration);
    const auto recoveryLifecycle = runtime_->lifecycleGeneration;
    const auto failureCallback = [this, recoveryLifecycle](
        FailureObservation observation,
        std::optional<PresentationBranchHandle> branch,
        std::uint64_t clockEpoch,
        std::uint64_t pipelineEpoch) {
        RuntimeFailureNotification notification;
        notification.observation = std::move(observation);
        notification.branch = std::move(branch);
        notification.lifecycleGeneration = recoveryLifecycle;
        notification.presentationClockEpoch = clockEpoch;
        notification.pipelineEpoch = pipelineEpoch;
        EnqueueFailure(std::move(notification));
    };
    if (runtime_->video) runtime_->video->SetFailureCallback(failureCallback);
    if (runtime_->audio) runtime_->audio->SetFailureCallback(failureCallback);
    runtime_->started = true;
    runtime_->clockRecoveryFrozen = false;
    {
        std::lock_guard<std::mutex> wakeLock(runtime_->wakeMutex);
        runtime_->stopPresentationThread = false;
        runtime_->presentationWorkPending = false;
        runtime_->pollUntilSettled = false;
        runtime_->autoLayoutIdlePoll = options.layoutMode == nearcast::presentation::LayoutMode::AutoFitContent;
        runtime_->presentationPollMs = 2;
    }
    runtime_->presentationThread = std::thread([impl = runtime_.get()] {
        impl->RunPresentationControl();
    });
    {
        std::lock_guard<std::mutex> recoveryLock(runtime_->recoveryMutex);
        runtime_->stopRecoveryThread = false;
        runtime_->recoveryQueue.clear();
        runtime_->recoveryInProgress = false;
        runtime_->activeRecoveryLifecycle = recoveryLifecycle;
    }
    runtime_->recoveryThread = std::thread([impl = runtime_.get()] {
        impl->RunRecoveryControl();
    });
    return true;
}

void HidConcurrentPresentationRuntime::Stop()
{
    {
        std::lock_guard<std::mutex> lock(runtime_->mutex);
        ++runtime_->lifecycleGeneration;
        runtime_->started = false;
        runtime_->recoverySupervisor.InvalidateLifecycle(runtime_->lifecycleGeneration);
        if (runtime_->video) runtime_->video->SetFailureCallback({});
        if (runtime_->audio) runtime_->audio->SetFailureCallback({});
    }
    {
        std::lock_guard<std::mutex> lock(runtime_->recoveryMutex);
        runtime_->activeRecoveryLifecycle = 0;
        runtime_->stopRecoveryThread = true;
        runtime_->recoveryQueue.clear();
    }
    {
        std::lock_guard<std::mutex> lock(runtime_->wakeMutex);
        runtime_->stopPresentationThread = true;
        runtime_->presentationWorkPending = true;
    }
    runtime_->wake.notify_one();
    if (runtime_->presentationThread.joinable()) {
        runtime_->presentationThread.join();
    }
    {
        std::lock_guard<std::mutex> lock(runtime_->recoveryMutex);
        runtime_->stopRecoveryThread = true;
        runtime_->recoveryQueue.clear();
    }
    runtime_->recoveryWake.notify_all();
    if (runtime_->recoveryThread.joinable()) {
        runtime_->recoveryThread.join();
    }
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    runtime_->StopLocked();
}

std::optional<SessionKey> HidConcurrentPresentationRuntime::OpenReceiverSession(
    const ReceiverBinding& binding,
    const ReceiverFence& receiverFence)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (!runtime_->started || runtime_->clockRecoveryFrozen) {
        return std::nullopt;
    }
    const auto session = runtime_->coordinator.OpenSession(binding);
    if (!session) {
        return std::nullopt;
    }
    const ReceiverFence initial{binding.receiverGeneration, 1, 1};
    if (receiverFence != initial &&
        !runtime_->coordinator.AdvanceReceiverFence(*session, initial, receiverFence)) {
        runtime_->coordinator.CloseSession(*session, initial);
        return std::nullopt;
    }
    if (!runtime_->coordinator.MarkReceiverOpen(*session, receiverFence)) {
        runtime_->coordinator.CloseSession(*session, receiverFence);
        return std::nullopt;
    }
    auto state = std::make_unique<RuntimeImpl::SessionState>();
    state->session = *session;
    state->receiverFence = receiverFence;
    if (!state->model.Begin(*session,
                            PresentationExecutionProfile::UnifiedPresentation,
                            runtime_->options.presentationLeadMs)) {
        runtime_->coordinator.CloseSession(*session, receiverFence);
        return std::nullopt;
    }
    runtime_->sessions.emplace(
        std::make_pair(session->id, session->generation), std::move(state));
    return session;
}

bool HidConcurrentPresentationRuntime::CloseReceiverSession(
    const SessionKey& session,
    const ReceiverFence& receiverFence)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    auto* state = runtime_->Find(session);
    if (!state || !RuntimeImpl::Current(*state, receiverFence)) {
        return false;
    }
    const bool videoDetached = runtime_->Detach(*state, EncodedMediaKind::Video);
    const bool audioDetached = runtime_->Detach(*state, EncodedMediaKind::Audio);
    state->model.End(session.generation);
    const bool closed = runtime_->coordinator.CloseSession(session, receiverFence);
    if (closed) {
        runtime_->sessions.erase(std::make_pair(session.id, session.generation));
        runtime_->ApplyAudioPolicyLocked(runtime_->coordinator.PresentedSessions());
        runtime_->RequestPresentationPoll();
    }
    return videoDetached && audioDetached && closed;
}

bool HidConcurrentPresentationRuntime::QuiesceReceiverSession(
    const SessionKey& session,
    const ReceiverFence& receiverFence)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    auto* state = runtime_->Find(session);
    if (!state || !RuntimeImpl::Current(*state, receiverFence)) {
        return false;
    }
    const bool videoDetached = runtime_->Detach(*state, EncodedMediaKind::Video);
    const bool audioDetached = runtime_->Detach(*state, EncodedMediaKind::Audio);
    if (!videoDetached || !audioDetached) {
        return false;
    }
    state->model.End(session.generation);
    if (!state->model.Begin(
            session,
            PresentationExecutionProfile::UnifiedPresentation,
            runtime_->options.presentationLeadMs)) {
        return false;
    }
    state->lastVideoTargetNs = 0;
    state->lastAudioTargetNs = 0;
    const bool quiesced = runtime_->coordinator.QuiescePresentation(session, receiverFence);
    if (quiesced) {
        runtime_->ApplyAudioPolicyLocked(runtime_->coordinator.PresentedSessions());
        runtime_->RequestPresentationPoll();
    }
    return quiesced;
}

bool HidConcurrentPresentationRuntime::OpenStream(
    const SessionKey& session,
    const ReceiverFence& receiverFence,
    const EncodedMediaDescriptor& descriptor)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    auto* state = runtime_->Find(session);
    if (runtime_->clockRecoveryFrozen || !state ||
        !RuntimeImpl::Current(*state, receiverFence) ||
        descriptor.key.sessionId != session.id) {
        return false;
    }
    auto& oldHandle = runtime_->Handle(*state, descriptor.kind);
    auto& oldDescriptor = runtime_->Descriptor(*state, descriptor.kind);
    if (oldHandle && oldDescriptor &&
        sameStreamKey(oldDescriptor->key, descriptor.key)) {
        return true;
    }
    // Keep the shared compositor at least as large as the negotiated source.
    // This runs before opening the replacement branch so an existing set of
    // sessions is reattached under the new canvas in one graph mutation.
    if (!runtime_->AdaptVideoCanvasLocked(descriptor)) {
        return false;
    }
    if (oldHandle && !runtime_->Detach(*state, descriptor.kind)) {
        return false;
    }
    if (!state->model.OpenTrack(descriptor)) {
        return false;
    }

    BranchCommandResult prepared;
    const auto nextBinding = runtime_->coordinator.Slot().bindingGeneration + 1;
    if (descriptor.kind == EncodedMediaKind::Video) {
        if (!runtime_->video) return false;
        prepared = runtime_->options.outputMode == PresentationOutputMode::SyntheticTest &&
            descriptor.timingBasis == nearcast::media::MediaTimingBasis::HidSourceCursor
            ? runtime_->video->PrepareSyntheticBranch(
                  session, descriptor.key.generation, nextBinding).get()
            : runtime_->video->PrepareEncodedBranch(
                  session, descriptor, nextBinding).get();
    } else {
        if (!runtime_->audio) return false;
        prepared = runtime_->options.outputMode == PresentationOutputMode::SyntheticTest &&
            descriptor.timingBasis == nearcast::media::MediaTimingBasis::HidSourceCursor
            ? runtime_->audio->PrepareSyntheticBranch(
                  session, descriptor.key.generation, nextBinding).get()
            : runtime_->audio->PrepareEncodedBranch(
                  session, descriptor, nextBinding).get();
    }
    if (!prepared.accepted || !prepared.handle) {
        state->model.CloseTrack(descriptor.kind, descriptor.key);
        return false;
    }
    const bool primed = descriptor.kind == EncodedMediaKind::Video
        ? runtime_->video->Prime(*prepared.handle).get()
        : runtime_->audio->Prime(*prepared.handle).get();
    if (!primed) {
        if (descriptor.kind == EncodedMediaKind::Video)
            runtime_->video->Detach(*prepared.handle).get();
        else
            runtime_->audio->Detach(*prepared.handle).get();
        state->model.CloseTrack(descriptor.kind, descriptor.key);
        return false;
    }
    oldHandle = *prepared.handle;
    oldDescriptor = descriptor;
    const bool admissionTrack = descriptor.kind == EncodedMediaKind::Video ||
        !runtime_->options.enableVideo;
    if (admissionTrack && !runtime_->coordinator.MarkPriming(
            session, receiverFence, descriptor.key.generation,
            prepared.handle->pipelineEpoch)) {
        runtime_->Detach(*state, descriptor.kind);
        return false;
    }
    runtime_->RequestPresentationPoll();
    return true;
}

bool HidConcurrentPresentationRuntime::OpenStream(
    const EncodedMediaDescriptor& descriptor)
{
    SessionKey session;
    ReceiverFence receiverFence;
    {
        std::lock_guard<std::mutex> lock(runtime_->mutex);
        const auto* state = runtime_->FindCurrent(descriptor.key.sessionId);
        if (!state) {
            return false;
        }
        session = state->session;
        receiverFence = state->receiverFence;
    }
    return OpenStream(session, receiverFence, descriptor);
}

bool HidConcurrentPresentationRuntime::CloseStream(
    const SessionKey& session,
    const ReceiverFence& receiverFence,
    EncodedMediaKind kind,
    const nearcast::media::EncodedStreamKey& key)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    auto* state = runtime_->Find(session);
    if (!state || !RuntimeImpl::Current(*state, receiverFence)) {
        return false;
    }
    auto& descriptor = runtime_->Descriptor(*state, kind);
    if (!descriptor || !sameStreamKey(descriptor->key, key)) {
        return false;
    }
    if (!runtime_->Detach(*state, kind, true, true)) return false;
    // Track replacement/recovery also uses Detach, but must keep its slot.
    // Only an explicit close of the presentation-driving track withdraws it.
    if (kind == EncodedMediaKind::Video || !runtime_->options.enableVideo) {
        if (!runtime_->coordinator.QuiescePresentation(session, receiverFence)) return false;
        // Publish withdrawal intent before a rapid re-presentation can be
        // coalesced into the next poll as an unchanged membership set.
        runtime_->ApplyAudioPolicyLocked(runtime_->coordinator.PresentedSessions());
        if (kind == EncodedMediaKind::Video) {
            state->lastVideoTargetNs = 0;
        }
        else state->lastAudioTargetNs = 0;
    }
    runtime_->RequestPresentationPoll();
    return true;
}

bool HidConcurrentPresentationRuntime::CloseStream(
    EncodedMediaKind kind,
    const nearcast::media::EncodedStreamKey& key)
{
    SessionKey session;
    ReceiverFence receiverFence;
    {
        std::lock_guard<std::mutex> lock(runtime_->mutex);
        const auto* state = runtime_->FindCurrent(key.sessionId);
        if (!state) {
            return false;
        }
        session = state->session;
        receiverFence = state->receiverFence;
    }
    return CloseStream(session, receiverFence, kind, key);
}

HidUnifiedRouteStatus HidConcurrentPresentationRuntime::Submit(
    const SessionKey& session,
    const ReceiverFence& receiverFence,
    EncodedMediaKind kind,
    const EncodedMediaChunk& chunk,
    std::uint64_t arrivalNs,
    std::uint64_t queueAgeMs,
    HidUnifiedSubmissionTiming* timing)
{
    const auto lockStart = timing ? std::chrono::steady_clock::now()
                                  : std::chrono::steady_clock::time_point{};
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (timing) {
        *timing = {};
        timing->runtimeLockWaitNs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - lockStart).count());
    }
    auto* state = runtime_->Find(session);
    if (runtime_->clockRecoveryFrozen || !state ||
        !RuntimeImpl::Current(*state, receiverFence) || !runtime_->clock) {
        return HidUnifiedRouteStatus::StaleSession;
    }
    auto& handle = runtime_->Handle(*state, kind);
    if (!handle) {
        return HidUnifiedRouteStatus::TrackNotOpen;
    }
    if (arrivalNs == 0) {
        arrivalNs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    const auto clockSnapshot = runtime_->clock->Snapshot();
    const PresentationClockSnapshot clock{
        clockSnapshot.presentationClockEpoch,
        clockSnapshot.nowClockTimeNs,
    };
    auto routed = state->model.Route(kind, chunk, clock, arrivalNs, queueAgeMs);
    if (timing) {
        timing->clockNowNs = clock.nowClockTimeNs;
        timing->pipeline = kind == EncodedMediaKind::Video
            ? runtime_->video->Snapshot() : runtime_->audio->Snapshot();
        timing->pipelineBaseTimeNs = timing->pipeline->baseTimeNs;
        timing->branch = kind == EncodedMediaKind::Video
            ? runtime_->video->Branch(*handle) : runtime_->audio->Branch(*handle);
        timing->target = routed.target;
        timing->recovery = routed.recovery;
    }
    if (routed.status != HidUnifiedRouteStatus::Routed || !routed.target) {
        if (routed.status != HidUnifiedRouteStatus::AwaitingSafeKeyFrame)
            ++runtime_->rejected;
        return routed.status;
    }
    if (routed.recovery == HidUnifiedRecoveryDirective::ResetBranch &&
        !runtime_->RebuildBranchLocked(*state, kind)) {
        ++runtime_->rejected;
        return HidUnifiedRouteStatus::Rejected;
    }
    auto& currentHandle = runtime_->Handle(*state, kind);
    if (!currentHandle) {
        ++runtime_->rejected;
        return HidUnifiedRouteStatus::TrackNotOpen;
    }
    IngressSample sample;
    sample.target = *routed.target;
    sample.payload = chunk.data;
    switch (routed.recovery) {
    case HidUnifiedRecoveryDirective::None:
        sample.recovery = BranchRecoveryAction::None;
        break;
    case HidUnifiedRecoveryDirective::NewSegment:
        sample.recovery = BranchRecoveryAction::NewSegment;
        break;
    case HidUnifiedRecoveryDirective::FlushSegment:
        sample.recovery = BranchRecoveryAction::FlushSegment;
        break;
    case HidUnifiedRecoveryDirective::ResetBranch:
        sample.recovery = BranchRecoveryAction::None;
        break;
    }
    const auto submitted = kind == EncodedMediaKind::Video
        ? runtime_->video->Submit(*currentHandle, std::move(sample))
        : runtime_->audio->Submit(*currentHandle, std::move(sample));
    if (submitted.status != IngressSubmitStatus::Submitted) {
        if (timing) timing->ingressDetail = submitted.detail;
        ++runtime_->rejected;
        return submitted.status == IngressSubmitStatus::Stale
            ? HidUnifiedRouteStatus::StaleTrack
            : HidUnifiedRouteStatus::Rejected;
    }
    RecoveryFence healthyFence;
    healthyFence.lifecycleGeneration = runtime_->lifecycleGeneration;
    healthyFence.presentationClockEpoch = clockSnapshot.presentationClockEpoch;
    healthyFence.pipelineEpoch = currentHandle->pipelineEpoch;
    healthyFence.branchGeneration = currentHandle->branchGeneration;
    healthyFence.sessionGeneration = currentHandle->session.generation;
    healthyFence.trackGeneration = currentHandle->trackGeneration;
    healthyFence.slotBindingGeneration = currentHandle->slotBindingGeneration;
    const auto mediaName = kind == EncodedMediaKind::Video ? "/video" : "/audio";
    if (kind == EncodedMediaKind::Video || !runtime_->options.enableVideo) {
        const auto ingress = runtime_->coordinator.SubmitIngress(
            session, receiverFence, currentHandle->trackGeneration,
            currentHandle->pipelineEpoch, chunk.data.size());
        if (ingress != nearcast::presentation::SessionIngressStatus::Submitted) {
            if (timing) timing->ingressDetail = "semantic-ingress-" +
                std::to_string(static_cast<int>(ingress));
            ++runtime_->rejected;
            return ingress == nearcast::presentation::SessionIngressStatus::Stale
                ? HidUnifiedRouteStatus::StaleTrack
                : HidUnifiedRouteStatus::Rejected;
        }
        // Priming tokens are retained until MediaReady admission. Once
        // presented, the bounded product pipeline owns accepted samples;
        // acknowledge their tokens so bookkeeping cannot fill permanently.
        const auto semantic = runtime_->coordinator.Snapshot(session);
        if (semantic && semantic->eligibility ==
                nearcast::presentation::PresentationEligibility::Presented) {
            runtime_->coordinator.DrainIngress(session, 1);
        }
    }
    runtime_->recoverySupervisor.MarkHealthy(
        kind == EncodedMediaKind::Video ? FailureScope::SessionVideo
                                       : FailureScope::SessionAudio,
        session.id + mediaName, healthyFence);
    runtime_->recoverySupervisor.MarkHealthy(
        kind == EncodedMediaKind::Video ? FailureScope::SharedVideo
                                       : FailureScope::SharedAudio,
        kind == EncodedMediaKind::Video ? "shared-video" : "shared-audio",
        healthyFence);
    runtime_->recoverySupervisor.MarkHealthy(
        FailureScope::PresentationClock, "presentation-clock", healthyFence);
    if (kind == EncodedMediaKind::Video) {
        state->lastVideoTargetNs = routed.target->targetClockTimeNs;
        ++runtime_->submittedVideo;
    } else {
        state->lastAudioTargetNs = routed.target->targetClockTimeNs;
        ++runtime_->submittedAudio;
    }
    runtime_->RequestPresentationPoll();
    return HidUnifiedRouteStatus::Routed;
}

HidUnifiedRouteStatus HidConcurrentPresentationRuntime::Submit(
    EncodedMediaKind kind,
    const EncodedMediaChunk& chunk,
    std::uint64_t arrivalNs,
    std::uint64_t queueAgeMs)
{
    SessionKey session;
    ReceiverFence receiverFence;
    {
        std::lock_guard<std::mutex> lock(runtime_->mutex);
        const auto* state = runtime_->FindCurrent(chunk.key.sessionId);
        if (!state) {
            return HidUnifiedRouteStatus::StaleSession;
        }
        session = state->session;
        receiverFence = state->receiverFence;
    }
    return Submit(session, receiverFence, kind, chunk, arrivalNs, queueAgeMs);
}

void HidConcurrentPresentationRuntime::PollPresentation()
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    runtime_->ProcessPresentationLocked();
}

bool HidConcurrentPresentationRuntime::SetLayoutMode(nearcast::presentation::LayoutMode mode)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (!runtime_->started || !runtime_->video || !runtime_->layoutEngine.SetMode(mode)) return false;
    runtime_->options.layoutMode = mode;
    {
        std::lock_guard<std::mutex> wakeLock(runtime_->wakeMutex);
        runtime_->autoLayoutIdlePoll = mode == nearcast::presentation::LayoutMode::AutoFitContent;
    }
    runtime_->RequestPresentationPoll();
    return true;
}

bool HidConcurrentPresentationRuntime::SetPresentationLayout(bool presentation)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if(!runtime_->started || runtime_->clockRecoveryFrozen)return false;
    if(!runtime_->meeting.SetLayout(presentation))return false;
    runtime_->ProcessPresentationLocked();runtime_->RequestPresentationPoll();return true;
}

bool HidConcurrentPresentationRuntime::SetTouchbackLayoutProtection(
    std::vector<nearcast::presentation::PresentationControlTarget> targets,
    std::uint64_t expectedAutoTouchbackRevision)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if(!runtime_->started)return false;
    // Admission and reservation share this lock. A stale frame cannot pin a
    // superseded primary, even momentarily, while another cast is admitted.
    if(expectedAutoTouchbackRevision&&
       (runtime_->meeting.AutoTouchbackRevision()!=expectedAutoTouchbackRevision||targets.size()!=1||
        runtime_->meeting.Primary()!=targets.front().session||
        targets.front().lifecycleGeneration!=runtime_->lifecycleGeneration))return false;
    if(runtime_->touchbackLayoutTargets==targets)return true;
    runtime_->touchbackLayoutTargets=std::move(targets);
    runtime_->RequestPresentationPoll();
    return true;
}

bool HidConcurrentPresentationRuntime::SetVideoFrameRateLimit(std::uint32_t maxFps)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    return runtime_->started && runtime_->video && runtime_->video->SetFrameRateLimit(maxFps).get();
}

bool HidConcurrentPresentationRuntime::SetMasterMuted(bool muted)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if(!runtime_->started || runtime_->clockRecoveryFrozen || !runtime_->audio)return false;
    runtime_->audioPolicy.SetMasterMuted(muted);
    return runtime_->ApplyAudioPolicyLocked(runtime_->coordinator.PresentedSessions());
}

bool HidConcurrentPresentationRuntime::SetAudioFocus(const SessionKey& session)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    const auto presented = runtime_->coordinator.PresentedSessions();
    const auto* state = runtime_->Find(session);
    if (!runtime_->started || runtime_->clockRecoveryFrozen ||
        !state || !state->audioHandle ||
        std::find(presented.begin(), presented.end(), session) == presented.end()) {
        return false;
    }
    const auto branch = runtime_->audio ? runtime_->audio->Branch(*state->audioHandle)
                                       : std::optional<BranchSnapshot>{};
    if (!branch || (branch->state != BranchLifecycleState::Ready &&
                    branch->state != BranchLifecycleState::Active)) {
        return false;
    }
    if(!runtime_->audioPolicy.SetSessionEnabled(session,true))return false;
    runtime_->ApplyAudioPolicyLocked(presented);
    return true;
}

void HidConcurrentPresentationRuntime::SetTouchbackMasterEnabled(bool enabled)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if(!runtime_->started)return;
    // A permission change must survive a media clock recovery. Do not
    // replace the owner's preferences with a previously observed snapshot.
    runtime_->options.meeting.touchbackMasterEnabled=enabled;
    runtime_->meeting.Configure(runtime_->options.meeting);
    if(!runtime_->clockRecoveryFrozen)runtime_->ProcessPresentationLocked();
    runtime_->RequestPresentationPoll();
}

bool HidConcurrentPresentationRuntime::SetMeetingSettings(const nearcast::presentation::MeetingSettings& settings)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if(!runtime_->started||runtime_->clockRecoveryFrozen||
        (settings.mode!=nearcast::presentation::MeetingMode::Manual&&settings.mode!=nearcast::presentation::MeetingMode::Automatic)||
        (settings.sidebar!=nearcast::presentation::MeetingSidebar::Left&&settings.sidebar!=nearcast::presentation::MeetingSidebar::Right))return false;
    runtime_->meeting.Configure(settings);runtime_->options.meeting=settings;
    runtime_->ProcessPresentationLocked();runtime_->RequestPresentationPoll();return true;
}

bool HidConcurrentPresentationRuntime::SetAudioControlMode(nearcast::presentation::AudioControlMode mode)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (!runtime_->started || runtime_->clockRecoveryFrozen || !runtime_->audio ||
        !runtime_->audioPolicy.SetControlMode(mode)) return false;
    runtime_->options.audioControlMode = mode;
    runtime_->ApplyAudioPolicyLocked(runtime_->coordinator.PresentedSessions());
    return true;
}

bool HidConcurrentPresentationRuntime::SetAudioMixMode(nearcast::presentation::AudioMixMode mode)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (!runtime_->started || runtime_->clockRecoveryFrozen || !runtime_->audio ||
        !runtime_->audioPolicy.SetMixMode(mode)) return false;
    runtime_->options.audioMixMode = mode;
    runtime_->ApplyAudioPolicyLocked(runtime_->coordinator.PresentedSessions());
    return true;
}

bool HidConcurrentPresentationRuntime::SetCanvasMode(PresentationCanvasMode mode)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (!runtime_->started || runtime_->clockRecoveryFrozen) return false;
    runtime_->options.canvasMode = mode;
    const auto width = mode == PresentationCanvasMode::Fixed ? runtime_->options.canvasBaseWidth : runtime_->options.presentationSurfaceWidth;
    const auto height = mode == PresentationCanvasMode::Fixed ? runtime_->options.canvasBaseHeight : runtime_->options.presentationSurfaceHeight;
    if (width == 0 || height == 0 || width > runtime_->options.canvasMaxWidth || height > runtime_->options.canvasMaxHeight) return false;
    runtime_->options.presentationSurfaceWidth = width;
    runtime_->options.presentationSurfaceHeight = height;
    runtime_->RequestPresentationPoll();
    return true;
}

bool HidConcurrentPresentationRuntime::SetCanvasDimension(const std::string& field, std::uint32_t value)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (!runtime_->started || runtime_->clockRecoveryFrozen || value == 0 ||
        value > nearcast::presentation::CanvasDimensionLimit(field)) return false;
    auto options = runtime_->options;
    if (field == "baseWidth") options.canvasBaseWidth = value;
    else if (field == "baseHeight") options.canvasBaseHeight = value;
    else if (field == "maxWidth") options.canvasMaxWidth = value;
    else if (field == "maxHeight") options.canvasMaxHeight = value;
    else return false;
    if (options.canvasMaxWidth < options.canvasBaseWidth || options.canvasMaxHeight < options.canvasBaseHeight) return false;
    runtime_->options = options;
    if (options.canvasMode == PresentationCanvasMode::Fixed) {
        runtime_->options.presentationSurfaceWidth = options.canvasBaseWidth;
        runtime_->options.presentationSurfaceHeight = options.canvasBaseHeight;
    }
    runtime_->RequestPresentationPoll();
    return true;
}

bool HidConcurrentPresentationRuntime::SetAudioEnabled(const SessionKey& session, bool enabled)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    const auto presented=runtime_->coordinator.PresentedSessions();
    if (!runtime_->started || runtime_->clockRecoveryFrozen || !runtime_->audio ||
        !runtime_->Find(session) || std::find(presented.begin(),presented.end(),session)==presented.end() ||
        !runtime_->audioPolicy.SetSessionEnabled(session,enabled)) return false;
    runtime_->ApplyAudioPolicyLocked(presented);
    return true;
}

bool HidConcurrentPresentationRuntime::SetSourceAudioGain(
    const SessionKey& session, const ReceiverFence& receiverFence, double gain)
{
    if (!std::isfinite(gain) || gain < 0.0 || gain > 1.0) return false;
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    auto* state = runtime_->Find(session);
    if (!runtime_->started || !state || !RuntimeImpl::Current(*state, receiverFence)) return false;
    if (state->sourceAudioGain != gain) {
        state->sourceAudioGain = gain;
        runtime_->RequestPresentationPoll();
    }
    return true;
}

bool HidConcurrentPresentationRuntime::HasPendingRetentionRequest(const SessionKey& session) const
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    return std::any_of(runtime_->retention.begin(), runtime_->retention.end(),
        [&session](const auto& request) { return request.session == session; });
}

std::vector<nearcast::presentation::RetentionRequest>
HidConcurrentPresentationRuntime::TakeRetentionRequests()
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    auto result = std::move(runtime_->retention);
    runtime_->retention.clear();
    return result;
}

bool HidConcurrentPresentationRuntime::ApplyPresentationControl(
    const nearcast::presentation::PresentationControlTarget& target,
    nearcast::presentation::PresentationControlAction action, bool enabled)
{
    return ApplyPresentationControlDetailed(target, action, enabled).status == PresentationMutationStatus::Applied;
}

PresentationMutationResult HidConcurrentPresentationRuntime::ApplyPresentationControlDetailed(
    const nearcast::presentation::PresentationControlTarget& target,
    nearcast::presentation::PresentationControlAction action, bool enabled,
    std::optional<std::uint64_t> expectedMeetingRevision,std::optional<std::uint32_t> sidebarPage,bool sidebarDoubleClick)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (!runtime_->started || runtime_->clockRecoveryFrozen)
        return {PresentationMutationStatus::Unavailable, false};
    if (target.lifecycleGeneration != runtime_->lifecycleGeneration)
        return {PresentationMutationStatus::StaleTarget, false};
    const auto slots=runtime_->coordinator.Slots();
    const auto slot=std::find_if(slots.begin(),slots.end(),[&](const auto& s){
        return s.slotId==target.slotId&&s.bindingGeneration==target.bindingGeneration&&s.occupant==target.session;
    });
    auto* state=runtime_->Find(target.session);
    if (!state) return {PresentationMutationStatus::StaleTarget, false};
    if (slot==slots.end()) {
        const auto current=std::find_if(slots.begin(),slots.end(),[&](const auto& value){return value.slotId==target.slotId;});
        return {current!=slots.end() && current->occupant?PresentationMutationStatus::StaleTarget:PresentationMutationStatus::NotPresented, false};
    }
    if(action==nearcast::presentation::PresentationControlAction::SetPrimary||action==nearcast::presentation::PresentationControlAction::EndPrimary||action==nearcast::presentation::PresentationControlAction::SetFocusView){
        runtime_->ReconcilePoliciesLocked(runtime_->coordinator.PresentedSessions());
        if(!expectedMeetingRevision||*expectedMeetingRevision!=runtime_->meeting.Revision())return {PresentationMutationStatus::StaleTarget,false};
        const auto before=runtime_->meeting.Revision();
        if(!(action==nearcast::presentation::PresentationControlAction::SetFocusView
            ?(!sidebarPage&&runtime_->meeting.SetFocusView(target.session))
            :runtime_->meeting.Focus(target.session,action==nearcast::presentation::PresentationControlAction::SetPrimary,sidebarPage,sidebarDoubleClick)))return {PresentationMutationStatus::Failed,false};
        runtime_->ProcessPresentationLocked();runtime_->RequestPresentationPoll();
        return {PresentationMutationStatus::Applied,before!=runtime_->meeting.Revision()};
    }
    if(action==nearcast::presentation::PresentationControlAction::SetAudioEnabled) {
        if(!runtime_->audio||!runtime_->audioPolicy.SetSessionEnabled(target.session,enabled)) return {PresentationMutationStatus::Failed, false};
        runtime_->ApplyAudioPolicyLocked(runtime_->coordinator.PresentedSessions());
        return {PresentationMutationStatus::Applied, true};
    }
    if(action!=nearcast::presentation::PresentationControlAction::StopCasting) return {PresentationMutationStatus::Failed, false};
    // Retire ingress under the same lock as binding validation. A queued UI
    // disconnect can no longer race a same-session re-presentation in this slot.
    const bool hadVideo = state->videoHandle.has_value();
    const bool hadAudio = state->audioHandle.has_value();
    const bool videoDetached=runtime_->Detach(*state,EncodedMediaKind::Video);
    const bool audioDetached=runtime_->Detach(*state,EncodedMediaKind::Audio);
    if(!videoDetached||!audioDetached) return {PresentationMutationStatus::Failed,
        (hadVideo && !state->videoHandle) || (hadAudio && !state->audioHandle)};
    state->model.End(target.session.generation);
    if(!runtime_->coordinator.CloseSession(target.session,state->receiverFence)) return {PresentationMutationStatus::Failed, true};
    runtime_->sessions.erase(std::make_pair(target.session.id,target.session.generation));
    runtime_->retention.push_back({target.session,nearcast::presentation::RetentionAction::Disconnect,target.bindingGeneration});
    runtime_->ApplyAudioPolicyLocked(runtime_->coordinator.PresentedSessions());
    runtime_->RequestPresentationPoll();
    return {PresentationMutationStatus::Applied, true};
}

HidConcurrentPresentationSnapshot HidConcurrentPresentationRuntime::Snapshot() const
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    return runtime_->SnapshotLocked();
}

std::optional<HidConcurrentSessionRuntimeSnapshot>
HidConcurrentPresentationRuntime::SessionSnapshot(const SessionKey& session) const
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    return runtime_->SessionSnapshotLocked(session);
}

bool HidConcurrentControlSnapshot::HasRenderedVideo(const nearcast::presentation::PresentationControlTarget& target) const
{
    if (presentation.lifecycleGeneration != target.lifecycleGeneration) return false;
    const auto session = std::find_if(sessions.begin(), sessions.end(), [&](const auto& entry) {
        return entry.session == target.session;
    });
    if (session == sessions.end() || !session->videoBranchHandle || !session->videoBranch) return false;
    const auto& handle = *session->videoBranchHandle;
    const auto& branch = *session->videoBranch;
    return handle.session == target.session && handle.slotBindingGeneration == target.bindingGeneration &&
        handle.pipelineEpoch == presentation.videoPipeline.pipelineEpoch &&
        branch.state == BranchLifecycleState::Active && branch.visible && branch.geometry &&
        branch.geometry->slotId == target.slotId && branch.firstFrameRendered;
}

HidConcurrentControlSnapshot HidConcurrentPresentationRuntime::CaptureControlSnapshot() const
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    HidConcurrentControlSnapshot result;
    result.presentation = runtime_->SnapshotLocked();
    for (const auto& entry : runtime_->sessions) {
        auto session = runtime_->SessionSnapshotLocked(entry.second->session);
        if (session) result.sessions.push_back(std::move(*session));
    }
    return result;
}

std::vector<nearcast::presentation::PresentationControlEvent>
HidConcurrentPresentationRuntime::ControlEvents() const
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    return runtime_->coordinator.Events();
}

std::vector<ExecutionEvent> HidConcurrentPresentationRuntime::PipelineEvents(
    nearcast::presentation::MediaKind kind) const
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (kind == nearcast::presentation::MediaKind::Video) {
        return runtime_->video ? runtime_->video->Events()
                               : std::vector<ExecutionEvent>{};
    }
    return runtime_->audio ? runtime_->audio->Events()
                           : std::vector<ExecutionEvent>{};
}

bool HidConcurrentPresentationRuntime::EnqueueFailure(
    RuntimeFailureNotification notification)
{
    const auto disposition = ClassifyPresentationFailure(notification.observation);
    if (disposition.action == FailureAction::Ignore ||
        disposition.action == FailureAction::RecalculateLatency) {
        return true;
    }
    {
        std::lock_guard<std::mutex> lock(runtime_->recoveryMutex);
        if (runtime_->stopRecoveryThread ||
            notification.lifecycleGeneration == 0 ||
            notification.lifecycleGeneration != runtime_->activeRecoveryLifecycle ||
            notification.presentationClockEpoch == 0 ||
            (disposition.scope != FailureScope::PresentationClock &&
             notification.pipelineEpoch == 0)) return false;
        runtime_->recoveryQueue.push_back(std::move(notification));
    }
    runtime_->recoveryWake.notify_one();
    return true;
}

bool HidConcurrentPresentationRuntime::WaitForRecoveryIdle(std::uint32_t timeoutMs)
{
    std::unique_lock<std::mutex> lock(runtime_->recoveryMutex);
    return runtime_->recoveryIdle.wait_for(
        lock, std::chrono::milliseconds(timeoutMs), [this] {
            return runtime_->recoveryQueue.empty() &&
                !runtime_->recoveryInProgress;
        });
}

std::vector<RecoveryEvent> HidConcurrentPresentationRuntime::RecoveryEvents() const
{
    return runtime_->recoverySupervisor.Events();
}

} // namespace nearcast::media::gstreamer::presentation
