#include "media/gstreamer/presentation/HidUnifiedPresentationSession.h"

#include "media/gstreamer/presentation/AudioPresentationPipeline.h"
#include "media/gstreamer/presentation/PresentationClockDomainWinGst.h"
#include "media/gstreamer/presentation/PresentationWinGstCapabilities.h"
#include "media/gstreamer/presentation/VideoPresentationPipeline.h"
#include "presentation/AudioMixPolicy.h"
#include "presentation/GridLayoutEngine.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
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
    bool started = false;
    HidUnifiedPresentationOptions options;
    std::unique_ptr<PresentationClockDomainWinGst> clock;
    std::unique_ptr<VideoPresentationPipeline> video;
    std::unique_ptr<AudioPresentationPipeline> audio;
    nearcast::presentation::HidCapacityOneSessionCoordinator coordinator;
    std::map<std::pair<std::string, std::uint64_t>, std::unique_ptr<SessionState>> sessions;
    std::vector<nearcast::presentation::RetentionRequest> retention;
    std::vector<nearcast::presentation::SlotGeometry> slotGeometry;
    std::optional<SessionKey> audioFocus;
    std::vector<SessionKey> audibleSessions;
    std::uint64_t submittedVideo = 0;
    std::uint64_t submittedAudio = 0;
    std::uint64_t rejected = 0;

    RuntimeImpl()
        : coordinator(1, 4, 8U * 1024U * 1024U)
    {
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

    void ApplyAudioPolicyLocked(
        const std::vector<SessionKey>& presented,
        const std::vector<nearcast::presentation::RetentionRequest>& displaced = {})
    {
        if (!audio) {
            return;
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
        const auto focusUsable = audioFocus && std::any_of(
            audioStates.begin(), audioStates.end(), [this](const auto& state) {
                return state.session == *audioFocus && state.ready;
            });
        if (!focusUsable) {
            const auto firstReady = std::find_if(
                audioStates.begin(), audioStates.end(),
                [](const auto& state) { return state.ready; });
            audioFocus = firstReady == audioStates.end()
                ? std::optional<SessionKey>{}
                : std::optional<SessionKey>{firstReady->session};
        }
        const auto effective = nearcast::presentation::AudioMixPolicy::Evaluate(
            nearcast::presentation::AudioPolicy::SingleFocus, audioStates, audioFocus,
            nearcast::presentation::AudioPlatformCapability{1});
        std::vector<AudioBranchParticipation> participation;
        for (const auto& request : displaced) {
            const auto* victim = Find(request.session);
            if (!victim || !victim->audioHandle) {
                continue;
            }
            const auto branch = audio->Branch(*victim->audioHandle);
            if (branch && (branch->state == BranchLifecycleState::Ready ||
                           branch->state == BranchLifecycleState::Active)) {
                participation.push_back(
                    AudioBranchParticipation{*victim->audioHandle, false});
            }
        }
        for (const auto& state : audioStates) {
            if (!state.ready) {
                continue;
            }
            const auto* runtimeState = Find(state.session);
            const bool audible = std::find(
                effective.audibleSessions.begin(), effective.audibleSessions.end(),
                state.session) != effective.audibleSessions.end();
            participation.push_back(
                AudioBranchParticipation{*runtimeState->audioHandle, audible});
        }
        if (participation.empty()) {
            audibleSessions.clear();
        } else if (audio->ApplyParticipation(participation).get()) {
            audibleSessions = effective.audibleSessions;
        }
    }

    bool ProcessPresentationLocked()
    {
        if (!started) {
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
            if (branch && branch->state == BranchLifecycleState::Ready && targetNs != 0) {
                if (coordinator.QueueMediaReady(
                        state.session, state.receiverFence, handle->trackGeneration,
                        handle->pipelineEpoch, targetNs)) {
                    coordinator.DrainIngress(
                        state.session, std::numeric_limits<std::size_t>::max());
                }
            }
        }

        const auto displaced = coordinator.DrainMediaReady();
        const auto presented = coordinator.PresentedSessions();
        const auto slots = coordinator.Slots();
        if (presented.empty()) {
            slotGeometry.clear();
        }

        if (video && !presented.empty()) {
            std::vector<nearcast::presentation::SlotId> activeSlots;
            for (const auto& slot : slots) {
                if (slot.occupant) {
                    activeSlots.push_back(slot.slotId);
                }
            }
            const auto layout = nearcast::presentation::GridLayoutEngine::Layout(
                activeSlots,
                nearcast::presentation::SurfaceExtent{
                    static_cast<double>(options.presentationSurfaceWidth),
                    static_cast<double>(options.presentationSurfaceHeight)});
            if (layout) {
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
                if (bindings.size() == presented.size()) {
                    const auto applied = video->ApplyLayout(bindings, withdrawing).get();
                    if (applied.applied && applied.handles.size() == bindings.size()) {
                        for (std::size_t index = 0; index < bindings.size(); ++index) {
                            if (auto* state = Find(bindings[index].handle.session)) {
                                state->videoHandle = applied.handles[index];
                            }
                        }
                        slotGeometry = *layout;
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
                return branch && branch->state == BranchLifecycleState::Priming;
            };
            if (branchIsSettling(video, entry.second->videoHandle,
                                  entry.second->lastVideoTargetNs) ||
                branchIsSettling(audio, entry.second->audioHandle,
                                  entry.second->lastAudioTargetNs)) {
                return true;
            }
        }
        return false;
    }

    void RunPresentationControl()
    {
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(wakeMutex);
                if (pollUntilSettled) {
                    wake.wait_for(lock, std::chrono::milliseconds(2), [this] {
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
            {
                std::lock_guard<std::mutex> lock(mutex);
                stillSettling = ProcessPresentationLocked();
            }
            {
                std::lock_guard<std::mutex> lock(wakeMutex);
                pollUntilSettled = stillSettling;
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
        const auto descriptorCopy = *descriptor;
        const auto slotBindingGeneration = handle->slotBindingGeneration;
        auto detached = kind == EncodedMediaKind::Audio
            ? (audio ? audio->Detach(*handle) : std::future<bool>{})
            : (video ? video->Detach(*handle) : std::future<bool>{});
        if (!detached.valid() || !detached.get()) {
            return false;
        }
        handle.reset();

        BranchCommandResult prepared;
        if (kind == EncodedMediaKind::Audio) {
            if (!audio) {
                return false;
            }
            prepared = options.outputMode == PresentationOutputMode::SyntheticTest
                ? audio->PrepareSyntheticBranch(
                    state.session, descriptorCopy.key.generation,
                    slotBindingGeneration).get()
                : audio->PrepareEncodedBranch(
                    state.session, descriptorCopy, slotBindingGeneration).get();
        } else {
            if (!video) {
                return false;
            }
            prepared = options.outputMode == PresentationOutputMode::SyntheticTest
                ? video->PrepareSyntheticBranch(
                    state.session, descriptorCopy.key.generation,
                    slotBindingGeneration).get()
                : video->PrepareEncodedBranch(
                    state.session, descriptorCopy, slotBindingGeneration).get();
        }
        if (!prepared.accepted || !prepared.handle) {
            return false;
        }
        const bool primed = kind == EncodedMediaKind::Audio
            ? audio->Prime(*prepared.handle).get()
            : video->Prime(*prepared.handle).get();
        if (!primed) {
            if (kind == EncodedMediaKind::Audio) {
                audio->Detach(*prepared.handle).get();
            } else {
                video->Detach(*prepared.handle).get();
            }
            return false;
        }
        handle = *prepared.handle;
        descriptor = descriptorCopy;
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
        audioFocus.reset();
        audibleSessions.clear();
        if (audio) audio->Stop();
        if (video) video->Stop();
        if (clock) clock->Stop();
        audio.reset();
        video.reset();
        clock.reset();
        started = false;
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
        options.presentationCapacity < 1 || options.presentationCapacity > 2 ||
        options.presentationSurfaceWidth == 0 || options.presentationSurfaceHeight == 0) {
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
    if (options.enableVideo) {
        runtime_->video = std::make_unique<VideoPresentationPipeline>();
        VideoPipelineConfig config;
        config.outputMode = options.outputMode;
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
    runtime_->started = true;
    {
        std::lock_guard<std::mutex> wakeLock(runtime_->wakeMutex);
        runtime_->stopPresentationThread = false;
        runtime_->presentationWorkPending = false;
        runtime_->pollUntilSettled = false;
    }
    runtime_->presentationThread = std::thread([impl = runtime_.get()] {
        impl->RunPresentationControl();
    });
    return true;
}

void HidConcurrentPresentationRuntime::Stop()
{
    {
        std::lock_guard<std::mutex> lock(runtime_->wakeMutex);
        runtime_->stopPresentationThread = true;
        runtime_->presentationWorkPending = true;
    }
    runtime_->wake.notify_one();
    if (runtime_->presentationThread.joinable()) {
        runtime_->presentationThread.join();
    }
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    runtime_->StopLocked();
}

std::optional<SessionKey> HidConcurrentPresentationRuntime::OpenReceiverSession(
    const ReceiverBinding& binding,
    const ReceiverFence& receiverFence)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (!runtime_->started) {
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
    if (!state || !RuntimeImpl::Current(*state, receiverFence) ||
        descriptor.key.sessionId != session.id) {
        return false;
    }
    auto& oldHandle = runtime_->Handle(*state, descriptor.kind);
    auto& oldDescriptor = runtime_->Descriptor(*state, descriptor.kind);
    if (oldHandle && oldDescriptor &&
        sameStreamKey(oldDescriptor->key, descriptor.key)) {
        return true;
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
        prepared = runtime_->options.outputMode == PresentationOutputMode::SyntheticTest
            ? runtime_->video->PrepareSyntheticBranch(
                  session, descriptor.key.generation, nextBinding).get()
            : runtime_->video->PrepareEncodedBranch(
                  session, descriptor, nextBinding).get();
    } else {
        if (!runtime_->audio) return false;
        prepared = runtime_->options.outputMode == PresentationOutputMode::SyntheticTest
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
    return runtime_->Detach(*state, kind, true, true);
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
    std::uint64_t queueAgeMs)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    auto* state = runtime_->Find(session);
    if (!state || !RuntimeImpl::Current(*state, receiverFence) || !runtime_->clock) {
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
        ++runtime_->rejected;
        return submitted.status == IngressSubmitStatus::Stale
            ? HidUnifiedRouteStatus::StaleTrack
            : HidUnifiedRouteStatus::Rejected;
    }
    if (kind == EncodedMediaKind::Video || !runtime_->options.enableVideo) {
        const auto ingress = runtime_->coordinator.SubmitIngress(
            session, receiverFence, currentHandle->trackGeneration,
            currentHandle->pipelineEpoch, chunk.data.size());
        if (ingress != nearcast::presentation::SessionIngressStatus::Submitted) {
            ++runtime_->rejected;
            return ingress == nearcast::presentation::SessionIngressStatus::Stale
                ? HidUnifiedRouteStatus::StaleTrack
                : HidUnifiedRouteStatus::Rejected;
        }
    }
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

bool HidConcurrentPresentationRuntime::SetAudioFocus(const SessionKey& session)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    const auto presented = runtime_->coordinator.PresentedSessions();
    const auto* state = runtime_->Find(session);
    if (!runtime_->started || !state || !state->audioHandle ||
        std::find(presented.begin(), presented.end(), session) == presented.end()) {
        return false;
    }
    const auto branch = runtime_->audio ? runtime_->audio->Branch(*state->audioHandle)
                                       : std::optional<BranchSnapshot>{};
    if (!branch || (branch->state != BranchLifecycleState::Ready &&
                    branch->state != BranchLifecycleState::Active)) {
        return false;
    }
    runtime_->audioFocus = session;
    runtime_->ApplyAudioPolicyLocked(presented);
    return true;
}

std::vector<nearcast::presentation::RetentionRequest>
HidConcurrentPresentationRuntime::TakeRetentionRequests()
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    auto result = std::move(runtime_->retention);
    runtime_->retention.clear();
    return result;
}

HidConcurrentPresentationSnapshot HidConcurrentPresentationRuntime::Snapshot() const
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    HidConcurrentPresentationSnapshot result;
    result.started = runtime_->started;
    result.sessionCount = runtime_->sessions.size();
    result.presentationCapacity = runtime_->options.presentationCapacity;
    result.presentedSession = runtime_->coordinator.PresentedSession();
    result.presentedSessions = runtime_->coordinator.PresentedSessions();
    result.slots = runtime_->coordinator.Slots();
    result.slotGeometry = runtime_->slotGeometry;
    result.audioFocus = runtime_->audioFocus;
    result.audibleSessions = runtime_->audibleSessions;
    if (runtime_->video) result.videoPipeline = runtime_->video->Snapshot();
    if (runtime_->audio) result.audioPipeline = runtime_->audio->Snapshot();
    result.submittedVideo = runtime_->submittedVideo;
    result.submittedAudio = runtime_->submittedAudio;
    result.rejected = runtime_->rejected;
    return result;
}

std::optional<HidConcurrentSessionRuntimeSnapshot>
HidConcurrentPresentationRuntime::SessionSnapshot(const SessionKey& session) const
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    const auto* state = runtime_->Find(session);
    if (!state) {
        return std::nullopt;
    }
    HidConcurrentSessionRuntimeSnapshot result;
    result.session = state->session;
    result.receiverFence = state->receiverFence;
    result.model = state->model.Snapshot();
    const auto semantic = runtime_->coordinator.Snapshot(session);
    if (!semantic) {
        return std::nullopt;
    }
    result.semantic = *semantic;
    result.videoBranchHandle = state->videoHandle;
    result.audioBranchHandle = state->audioHandle;
    if (state->videoHandle && runtime_->video)
        result.videoBranch = runtime_->video->Branch(*state->videoHandle);
    if (state->audioHandle && runtime_->audio)
        result.audioBranch = runtime_->audio->Branch(*state->audioHandle);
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

} // namespace nearcast::media::gstreamer::presentation
