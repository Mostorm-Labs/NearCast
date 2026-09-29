#include "media/gstreamer/GStreamerRuntime.h"
#include "media/gstreamer/presentation/AudioPresentationPipeline.h"
#include "media/gstreamer/presentation/HidUnifiedPresentationSession.h"
#include "media/gstreamer/presentation/PresentationClockDomainWinGst.h"
#include "media/gstreamer/presentation/PresentationWinGstCapabilities.h"
#include "media/gstreamer/presentation/VideoPresentationPipeline.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace nearcast::media::gstreamer;
using namespace nearcast::media::gstreamer::presentation;
using nearcast::presentation::MediaKind;
using nearcast::presentation::PresentationClockTarget;
using nearcast::presentation::SessionKey;

constexpr auto kWaitLimit = std::chrono::seconds(5);

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

std::string utf8(const std::wstring& value)
{
    if (value.empty()) {
        return {};
    }
    const int required =
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                            static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(required), '\0');
    require(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                                static_cast<int>(value.size()), result.data(), required, nullptr,
                                nullptr) == required,
            "runtime path must convert to UTF-8");
    return result;
}

template <typename Predicate> bool waitUntil(Predicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + kWaitLimit;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
}

PresentationClockTarget targetAt(const ClockDomainSnapshot& clock, std::uint64_t offsetNs,
                                 std::uint64_t durationNs)
{
    PresentationClockTarget target;
    target.presentationClockEpoch = clock.presentationClockEpoch;
    target.sessionGeneration = 1;
    target.trackGeneration = 1;
    target.mapperSegmentId = 1;
    target.mappingRevision = 1;
    target.targetClockTimeNs = clock.nowClockTimeNs + offsetNs;
    target.durationNs = durationNs;
    return target;
}

IngressSample videoSample(const PresentationClockTarget& target)
{
    IngressSample sample;
    sample.target = target;
    sample.payload.resize(64U * 64U * 4U, 0x40);
    return sample;
}

IngressSample audioSample(const PresentationClockTarget& target)
{
    IngressSample sample;
    sample.target = target;
    sample.payload.resize(480U * 2U * sizeof(float), 0);
    return sample;
}

bool hasLifecycleEvent(const std::vector<ExecutionEvent>& events, MediaKind kind,
                       BranchLifecycleState state)
{
    return std::any_of(events.begin(), events.end(), [kind, state](const ExecutionEvent& event) {
        return event.mediaKind == kind && event.branchState == state;
    });
}

void verifySerializedMutationEvents(const std::vector<ExecutionEvent>& events,
                                    std::uint64_t graphThreadToken)
{
    std::uint64_t previous = 0;
    bool observed = false;
    for (const auto& event : events) {
        if (!event.structuralMutation) {
            continue;
        }
        require(event.graphThreadToken == graphThreadToken,
                "every structural event must originate on its owning graph-control "
                "thread");
        require(event.mutationSequence > previous,
                "structural mutation events must be totally ordered by one sequence");
        previous = event.mutationSequence;
        observed = true;
    }
    require(observed, "the integration run must observe structural mutation events");
}

void verifyUnavailableBuild()
{
    const auto capabilities = ProbeUnifiedPresentationCapabilities();
    require(capabilities.availability == FoundationAvailability::BuildDisabled,
            "a no-GStreamer build must report BuildDisabled explicitly");
    require(!capabilities.unifiedPresentationAvailable && !capabilities.unifiedProfileDefault &&
                capabilities.defaultExecutionProfile == "LegacySplitSingleSession",
            "a disabled optional feature must not silently promote or emulate "
            "UnifiedPresentation");

    PresentationClockDomainWinGst clock;
    require(!clock.Start() &&
                clock.Snapshot().availability == FoundationAvailability::BuildDisabled,
            "clock creation must fail closed when the platform feature is "
            "compiled out");
}

void verifyCapabilities(const UnifiedPresentationCapabilities& capabilities)
{
    require(capabilities.availability == FoundationAvailability::Available &&
                capabilities.unifiedPresentationAvailable,
            "the packaged Windows runtime must expose the Unified foundation "
            "profile");
    require(capabilities.gstreamerVersionAtLeast124 && capabilities.appsrcAvailable &&
                capabilities.queueAvailable,
            "Unified capability requires GStreamer 1.24+, appsrc, and queue");
    require(
        capabilities.d3d11CompositorAvailable && capabilities.d3d11CompositorIgnoreInactivePads &&
            capabilities.d3d11CompositorAdapterSelectable &&
            capabilities.d3d11MemoryCompositionAvailable && capabilities.d3d11VideoSinkAvailable &&
            capabilities.d3d11VideoSinkAdapterSelectable,
        "video capability must expose composed D3D11Memory topology and "
        "inactive-pad isolation");
    require(capabilities.audioMixerAvailable && capabilities.audioMixerIgnoreInactivePads &&
                !capabilities.audioSinkFactory.empty(),
            "audio capability must expose audiomixer, inactive-pad isolation, "
            "and a WASAPI sink");
    require(capabilities.audioFormat == "F32LE" && capabilities.audioRate == 48'000 &&
                capabilities.audioChannels == 2 && capabilities.audioLayout == "interleaved" &&
                capabilities.audioSinkSync && !capabilities.audioSinkProvidesClock &&
                capabilities.audioSinkResampleSlave,
            "audio capability must retain the frozen normalized and clock-following "
            "output contract");
    require(capabilities.d3d11Domain.available && !capabilities.d3d11Domain.adapterName.empty() &&
                capabilities.d3d11Domain.adapterLuid != 0,
            "selected D3D11 adapter identity must be observable");
    require(!capabilities.unifiedProfileDefault &&
                capabilities.defaultExecutionProfile == "LegacySplitSingleSession" &&
                capabilities.effectiveExecutionProfile == "UnifiedPresentationFoundation" &&
                capabilities.validatedVideoPresentationCapacity == 1 &&
                capabilities.validatedAudioMixCapacity == 1,
            "the foundation must remain capacity-one and non-default without a "
            "promotion claim");
    require(ParseUnifiedPresentationCapacity("") == 1 &&
                ParseUnifiedPresentationCapacity("1") == 1 &&
                ParseUnifiedPresentationCapacity("2") == 2 &&
                ParseUnifiedPresentationCapacity("4") == 4 &&
                !ParseUnifiedPresentationCapacity("3").has_value() &&
                !ParseUnifiedPresentationCapacity("5").has_value() &&
                !ParseUnifiedPresentationCapacity("16").has_value(),
            "only explicit 1, 2 and W4 engineering capacities may be configured");

    const VideoInputDomain matching{true, capabilities.d3d11Domain.adapterLuid};
    require(EvaluateVideoInputDomain(capabilities, matching) ==
                VideoInputDomainDecision::AcceptedSelectedD3D11Domain,
            "matching selected-adapter D3D11 input must be accepted");
    const VideoInputDomain mismatch{true, capabilities.d3d11Domain.adapterLuid ^ 0x1ULL};
    require(EvaluateVideoInputDomain(capabilities, mismatch) ==
                VideoInputDomainDecision::RejectedCrossAdapter,
            "cross-adapter D3D11 input must fail explicitly");
    require(EvaluateVideoInputDomain(capabilities, VideoInputDomain{false, 0}) ==
                VideoInputDomainDecision::ExplicitSystemMemoryFallbackRequired,
            "system-memory input must be labeled as an explicit fallback, never "
            "silently accepted as the normal path");
}

void verifyExecutionFoundation()
{
    const auto capabilities = ProbeUnifiedPresentationCapabilities();
    verifyCapabilities(capabilities);

    PresentationClockDomainWinGst clock;
    require(clock.Start(), "the shared presentation GstSystemClock must start");
    const auto clockSnapshot = clock.Snapshot();
    require(clockSnapshot.availability == FoundationAvailability::Available &&
                clockSnapshot.presentationClockEpoch != 0 && !clockSnapshot.clockIdentity.empty() &&
                clockSnapshot.nowClockTimeNs != 0,
            "clock identity, epoch, and current absolute time must be observable");

    VideoPresentationPipeline video;
    VideoPipelineConfig videoConfig;
    videoConfig.outputMode = PresentationOutputMode::SyntheticTest;
    videoConfig.syntheticWidth = 64;
    videoConfig.syntheticHeight = 64;
    videoConfig.ingressBufferCapacity = 4;
    videoConfig.ingressByteCapacity = 8U * 1024U * 1024U;
    require(video.Start(clock, videoConfig), "the synthetic video product pipeline must start");

    std::this_thread::sleep_for(std::chrono::milliseconds(10));

    AudioPresentationPipeline audio;
    AudioPipelineConfig audioConfig;
    audioConfig.outputMode = PresentationOutputMode::SyntheticTest;
    audioConfig.ingressBufferCapacity = 16;
    audioConfig.ingressByteCapacity = 2U * 1024U * 1024U;
    require(audio.Start(clock, audioConfig), "the synthetic audio product pipeline must start");

    const SessionKey sessionA{"session-a", 1};
    const SessionKey sessionB{"session-b", 1};
    auto videoA = video.PrepareSyntheticBranch(sessionA, 1, 5).get();
    auto audioA = audio.PrepareSyntheticBranch(sessionA, 1, 5).get();
    require(videoA.accepted && videoA.handle && audioA.accepted && audioA.handle,
            "one video and audio branch must build inside their shared product "
            "pipelines");
    require(video.Branch(*videoA.handle)->state == BranchLifecycleState::AttachedBlocked &&
                audio.Branch(*audioA.handle)->state == BranchLifecycleState::AttachedBlocked,
            "new branches must attach blocked before priming");

    require(video.Prime(*videoA.handle).get() && audio.Prime(*audioA.handle).get(),
            "both branches must enter Priming on their owning graph-control threads");
    const auto commonTarget = targetAt(clock.Snapshot(), 250'000'000ULL, 33'333'333ULL);
    auto videoFirst = videoSample(commonTarget);
    auto audioFirst = audioSample(commonTarget);
    require(video.Submit(*videoA.handle, std::move(videoFirst)).status ==
                    IngressSubmitStatus::Submitted &&
                audio.Submit(*audioA.handle, std::move(audioFirst)).status ==
                    IngressSubmitStatus::Submitted,
            "receiver-style ingress must enqueue current fenced media without "
            "structural mutation");
    require(waitUntil([&]() {
                const auto state = video.Branch(*videoA.handle);
                return state && state->state == BranchLifecycleState::Ready;
            }) &&
                waitUntil([&]() {
                    const auto state = audio.Branch(*audioA.handle);
                    return state && state->state == BranchLifecycleState::Ready;
                }),
            "a real buffer reaching each blocked branch boundary must publish Ready");

    const auto videoReady = *video.Branch(*videoA.handle);
    const auto audioReady = *audio.Branch(*audioA.handle);
    const auto videoPipeline = video.Snapshot();
    const auto audioPipeline = audio.Snapshot();
    require(videoPipeline.clockIdentity == clockSnapshot.clockIdentity &&
                audioPipeline.clockIdentity == clockSnapshot.clockIdentity &&
                videoPipeline.presentationClockEpoch == clockSnapshot.presentationClockEpoch &&
                audioPipeline.presentationClockEpoch == clockSnapshot.presentationClockEpoch,
            "video and audio product pipelines must bind the same presentation "
            "clock identity");
    require(videoPipeline.pipelineId != audioPipeline.pipelineId && videoPipeline.baseTimeNs != 0 &&
                audioPipeline.baseTimeNs != 0 &&
                videoPipeline.baseTimeNs != audioPipeline.baseTimeNs,
            "video and audio must remain separate GstPipelines with independent "
            "base-times");
    require(videoReady.lastPipelinePtsNs + videoPipeline.baseTimeNs ==
                    commonTarget.targetClockTimeNs &&
                audioReady.lastPipelinePtsNs + audioPipeline.baseTimeNs ==
                    commonTarget.targetClockTimeNs,
            "each pipeline-local PTS plus its own base-time must reconstruct the "
            "common absolute target");

    require(video.Activate(*videoA.handle).get() && audio.Activate(*audioA.handle).get(),
            "Ready branches must activate through serialized graph control");
    require(waitUntil([&]() {
                return video.Branch(*videoA.handle)->state == BranchLifecycleState::Active &&
                       audio.Branch(*audioA.handle)->state == BranchLifecycleState::Active;
            }),
            "activated branch state must be observable");

    auto nextVideoTarget = targetAt(clock.Snapshot(), 260'000'000ULL, 33'333'333ULL);
    auto nextAudioTarget = targetAt(clock.Snapshot(), 260'000'000ULL, 10'000'000ULL);
    require(video.Submit(*videoA.handle, videoSample(nextVideoTarget)).status ==
                    IngressSubmitStatus::Submitted &&
                audio.Submit(*audioA.handle, audioSample(nextAudioTarget)).status ==
                    IngressSubmitStatus::Submitted,
            "active branches must continue accepting bounded ingress");
    require(waitUntil([&]() {
                return video.Snapshot().outputProgress > 0 && audio.Snapshot().outputProgress > 0;
            }),
            "both synthetic shared outputs must make real GStreamer progress");

    const auto videoProgressBeforeInactive = video.Snapshot().outputProgress;
    const auto audioProgressBeforeInactive = audio.Snapshot().outputProgress;
    auto videoB = video.PrepareSyntheticBranch(sessionB, 1, 6).get();
    auto audioB = audio.PrepareSyntheticBranch(sessionB, 1, 6).get();
    require(videoB.accepted && videoB.handle && audioB.accepted && audioB.handle,
            "a second branch may be prepared to prove inactive-pad isolation "
            "without product-capacity promotion");
    for (std::uint64_t index = 0; index < 4; ++index) {
        const auto offset = 300'000'000ULL + index * 35'000'000ULL;
        require(video.Submit(*videoA.handle,
                             videoSample(targetAt(clock.Snapshot(), offset, 33'333'333ULL)))
                        .status == IngressSubmitStatus::Submitted,
                "active video ingress must remain available beside an unready "
                "requested pad");
        require(audio.Submit(*audioA.handle,
                             audioSample(targetAt(clock.Snapshot(), offset, 10'000'000ULL)))
                        .status == IngressSubmitStatus::Submitted,
                "active audio ingress must remain available beside an unready "
                "requested pad");
    }
    require(waitUntil([&]() {
                return video.Snapshot().outputProgress > videoProgressBeforeInactive &&
                       audio.Snapshot().outputProgress > audioProgressBeforeInactive;
            }),
            "inactive compositor/mixer inputs must not stall already-active "
            "branches");

    require(video.Prime(*videoB.handle).get() && audio.Prime(*audioB.handle).get(),
            "backpressure fixtures must enter Priming while remaining "
            "output-blocked");
    bool videoWouldBlock = false;
    bool audioWouldBlock = false;
    const auto boundedStart = std::chrono::steady_clock::now();
    for (std::uint64_t index = 0; index < 256; ++index) {
        const auto offset = 500'000'000ULL + index * 35'000'000ULL;
        videoWouldBlock =
            videoWouldBlock ||
            video.Submit(*videoB.handle,
                         videoSample(targetAt(clock.Snapshot(), offset, 33'333'333ULL)))
                    .status == IngressSubmitStatus::WouldBlock;
        audioWouldBlock =
            audioWouldBlock ||
            audio.Submit(*audioB.handle,
                         audioSample(targetAt(clock.Snapshot(), offset, 10'000'000ULL)))
                    .status == IngressSubmitStatus::WouldBlock;
        if (videoWouldBlock && audioWouldBlock) {
            break;
        }
    }
    const auto boundedElapsed = std::chrono::steady_clock::now() - boundedStart;
    require(videoWouldBlock && audioWouldBlock && boundedElapsed < std::chrono::seconds(1),
            "full branch ingress must return WouldBlock promptly for both media "
            "domains");

    const auto concurrentVideoProgress = video.Snapshot().outputProgress;
    const auto concurrentAudioProgress = audio.Snapshot().outputProgress;
    auto videoFuture = std::async(std::launch::async, [&]() {
        return video.Submit(*videoA.handle,
                            videoSample(targetAt(clock.Snapshot(), 900'000'000ULL, 33'333'333ULL)));
    });
    auto audioFuture = std::async(std::launch::async, [&]() {
        return audio.Submit(*audioA.handle,
                            audioSample(targetAt(clock.Snapshot(), 900'000'000ULL, 10'000'000ULL)));
    });
    require(videoFuture.get().status == IngressSubmitStatus::Submitted &&
                audioFuture.get().status == IngressSubmitStatus::Submitted && waitUntil([&]() {
                    return video.Snapshot().outputProgress > concurrentVideoProgress &&
                           audio.Snapshot().outputProgress > concurrentAudioProgress;
                }),
            "a full Session B branch must not block concurrent Session A video or "
            "audio progress");

    const auto blockedVideoB = video.Branch(*videoB.handle);
    const auto blockedAudioB = audio.Branch(*audioB.handle);
    require(blockedVideoB && blockedAudioB &&
                blockedVideoB->wouldBlockCount > 0 &&
                blockedAudioB->wouldBlockCount > 0,
            "per-branch snapshots must expose bounded backpressure observations");
    const std::vector<VideoBranchLayout> twoBranchLayout{
        {*videoA.handle, 7, nearcast::presentation::SlotGeometry{0, 0, 0, 640, 720}},
        {*videoB.handle, 8, nearcast::presentation::SlotGeometry{1, 640, 0, 640, 720}},
    };
    const auto graphControlStart = std::chrono::steady_clock::now();
    const auto appliedLayout = video.ApplyLayout(twoBranchLayout).get();
    require(appliedLayout.applied && appliedLayout.handles.size() == 2 &&
                audio.ApplyParticipation({
                    AudioBranchParticipation{*audioA.handle, true},
                    AudioBranchParticipation{*audioB.handle, false}}).get() &&
                std::chrono::steady_clock::now() - graphControlStart <
                    std::chrono::seconds(1),
            "deep media ingress must not starve serialized layout/audio graph control");
    videoA.handle = appliedLayout.handles[0];
    videoB.handle = appliedLayout.handles[1];
    require(waitUntil([&]() {
                return video.Submit(
                    *videoB.handle,
                    videoSample(targetAt(clock.Snapshot(), 950'000'000ULL, 33'333'333ULL)))
                    .status == IngressSubmitStatus::Submitted;
            }),
            "a newly active branch must receive bounded service after its full queue is skipped");
    require(waitUntil([&]() {
                const auto branchA = video.Branch(*videoA.handle);
                const auto branchB = video.Branch(*videoB.handle);
                return branchA && branchB && branchA->visible && branchB->visible &&
                    branchB->serviceCount > blockedVideoB->serviceCount;
            }) && audio.Branch(*audioA.handle)->audible &&
                !audio.Branch(*audioB.handle)->audible,
            "round-robin service must advance the newly active B branch while SingleFocus keeps B muted");

    const auto videoEpochBeforeBranchRecovery = video.Snapshot().pipelineEpoch;
    const auto audioHandleBeforeBranchRecovery = *audioB.handle;
    const auto oldVideoB = *videoB.handle;
    const auto rebuiltVideoB = video.RebuildBranch(oldVideoB).get();
    require(rebuiltVideoB.accepted && rebuiltVideoB.handle &&
                rebuiltVideoB.handle->branchGeneration == oldVideoB.branchGeneration + 1 &&
                rebuiltVideoB.handle->pipelineEpoch == videoEpochBeforeBranchRecovery &&
                !video.Branch(oldVideoB).has_value() &&
                audio.Branch(audioHandleBeforeBranchRecovery).has_value(),
            "branch recovery must advance only the affected branch generation");
    videoB.handle = rebuiltVideoB.handle;
    require(video.Submit(*videoB.handle,
                         videoSample(targetAt(clock.Snapshot(), 975'000'000ULL,
                                              33'333'333ULL))).status ==
                    IngressSubmitStatus::Submitted &&
                waitUntil([&]() {
                    const auto branch = video.Branch(*videoB.handle);
                    return branch && branch->state == BranchLifecycleState::Ready;
                }),
            "a rebuilt video branch must reacquire a safe media boundary before readiness");
    const auto relayout = video.ApplyLayout({
        {*videoA.handle, 7, nearcast::presentation::SlotGeometry{0, 0, 0, 640, 720}},
        {*videoB.handle, 8, nearcast::presentation::SlotGeometry{1, 640, 0, 640, 720}},
    }).get();
    require(relayout.applied && relayout.handles.size() == 2,
            "recovered branch must reactivate in its committed slot");
    videoA.handle = relayout.handles[0];
    videoB.handle = relayout.handles[1];

    const auto audioBeforeVideoRecovery = audio.Snapshot();
    const auto sharedVideoRecovery = video.Rebuild().get();
    require(sharedVideoRecovery.rebuilt &&
                sharedVideoRecovery.newPipelineEpoch ==
                    sharedVideoRecovery.oldPipelineEpoch + 1 &&
                sharedVideoRecovery.newBaseTimeNs != 0 &&
                sharedVideoRecovery.reattachments.size() == 2 &&
                audio.Snapshot().pipelineEpoch == audioBeforeVideoRecovery.pipelineEpoch,
            "shared-video recovery must rebind only the video graph and both current branches");
    for (const auto& reattachment : sharedVideoRecovery.reattachments) {
        if (reattachment.oldHandle == *videoA.handle) videoA.handle = reattachment.newHandle;
        if (reattachment.oldHandle == *videoB.handle) videoB.handle = reattachment.newHandle;
    }
    require(video.Branch(*videoA.handle)->geometry ==
                std::optional<nearcast::presentation::SlotGeometry>{
                    nearcast::presentation::SlotGeometry{0, 0, 0, 640, 720}} &&
                video.Branch(*videoB.handle)->geometry ==
                    std::optional<nearcast::presentation::SlotGeometry>{
                        nearcast::presentation::SlotGeometry{1, 640, 0, 640, 720}},
            "shared-video recovery must preserve committed slot geometry");

    const auto videoBeforeAudioRecovery = video.Snapshot();
    const auto oldAudioA = *audioA.handle;
    const auto oldAudioB = *audioB.handle;
    const auto sharedAudioRecovery = audio.Rebuild().get();
    require(sharedAudioRecovery.rebuilt &&
                sharedAudioRecovery.newPipelineEpoch ==
                    sharedAudioRecovery.oldPipelineEpoch + 1 &&
                sharedAudioRecovery.reattachments.size() == 2 &&
                video.Snapshot().pipelineEpoch == videoBeforeAudioRecovery.pipelineEpoch,
            "shared-audio recovery must rebind only the audio graph");
    for (const auto& reattachment : sharedAudioRecovery.reattachments) {
        if (reattachment.oldHandle == oldAudioA) audioA.handle = reattachment.newHandle;
        if (reattachment.oldHandle == oldAudioB) audioB.handle = reattachment.newHandle;
    }
    require(audio.Branch(*audioA.handle)->audible &&
                !audio.Branch(*audioB.handle)->audible,
            "shared-audio recovery must restore SingleFocus participation");

    auto staleVideoHandle = *videoA.handle;
    --staleVideoHandle.pipelineEpoch;
    require(video.Submit(staleVideoHandle, videoSample(commonTarget)).status ==
                IngressSubmitStatus::Stale,
            "stale pipeline generation must fail closed before submission");
    auto staleAudioHandle = *audioA.handle;
    --staleAudioHandle.branchGeneration;
    require(audio.Submit(staleAudioHandle, audioSample(commonTarget)).status ==
                IngressSubmitStatus::Stale,
            "stale branch generation must fail closed before submission");
    auto staleClockTarget = commonTarget;
    --staleClockTarget.presentationClockEpoch;
    require(video.Submit(*videoA.handle, videoSample(staleClockTarget)).status ==
                IngressSubmitStatus::Stale,
            "stale presentation-clock generation must fail closed before timestamp mapping");

    const auto videoEpochBeforeDetach = video.Snapshot().pipelineEpoch;
    const auto audioEpochBeforeDetach = audio.Snapshot().pipelineEpoch;
    require(video.Detach(*videoB.handle).get() && audio.Detach(*audioB.handle).get() &&
                video.Detach(*videoA.handle).get() && audio.Detach(*audioA.handle).get(),
            "video and audio branches must detach on their graph-control owners");
    require(!video.Branch(*videoA.handle) && !audio.Branch(*audioA.handle) &&
                video.Snapshot().pipelineEpoch == videoEpochBeforeDetach &&
                audio.Snapshot().pipelineEpoch == audioEpochBeforeDetach &&
                !video.Snapshot().wholePipelineEosEmitted &&
                !audio.Snapshot().wholePipelineEosEmitted,
            "branch detach must invalidate handles without EOS or whole-pipeline "
            "restart");

    const auto audioEpochBeforeVideoRebuild = audio.Snapshot().pipelineEpoch;
    const auto videoRebuild = video.Rebuild().get();
    require(videoRebuild.rebuilt &&
                videoRebuild.newPipelineEpoch == videoRebuild.oldPipelineEpoch + 1 &&
                audio.Snapshot().pipelineEpoch == audioEpochBeforeVideoRebuild &&
                video.Snapshot().clockIdentity == clockSnapshot.clockIdentity,
            "video rebuild must advance only video epoch and rebind the shared "
            "clock");
    const auto videoEpochBeforeAudioRebuild = video.Snapshot().pipelineEpoch;
    const auto audioRebuild = audio.Rebuild().get();
    require(audioRebuild.rebuilt &&
                audioRebuild.newPipelineEpoch == audioRebuild.oldPipelineEpoch + 1 &&
                video.Snapshot().pipelineEpoch == videoEpochBeforeAudioRebuild &&
                audio.Snapshot().clockIdentity == clockSnapshot.clockIdentity,
            "audio rebuild must advance only audio epoch and rebind the shared "
            "clock");

    const auto videoEvents = video.Events();
    const auto audioEvents = audio.Events();
    require(hasLifecycleEvent(videoEvents, MediaKind::Video, BranchLifecycleState::Ready) &&
                hasLifecycleEvent(videoEvents, MediaKind::Video, BranchLifecycleState::Active) &&
                hasLifecycleEvent(videoEvents, MediaKind::Video, BranchLifecycleState::Detached) &&
                hasLifecycleEvent(audioEvents, MediaKind::Audio, BranchLifecycleState::Ready) &&
                hasLifecycleEvent(audioEvents, MediaKind::Audio, BranchLifecycleState::Active) &&
                hasLifecycleEvent(audioEvents, MediaKind::Audio, BranchLifecycleState::Detached),
            "structured lifecycle events must cover Ready, Active, and Detached "
            "for both branches");
    require(video.Snapshot().lastFailureScope == FailureScope::None &&
                audio.Snapshot().lastFailureScope == FailureScope::None,
            "healthy foundation snapshots must report explicit no-failure scope");
    verifySerializedMutationEvents(videoEvents, video.Snapshot().graphThreadToken);
    verifySerializedMutationEvents(audioEvents, audio.Snapshot().graphThreadToken);
    require(video.Snapshot().graphThreadToken != audio.Snapshot().graphThreadToken,
            "video and audio structural mutation authorities must use "
            "independent execution contexts");

    audio.Stop();
    video.Stop();
    clock.Stop();

    HidUnifiedPresentationSession hid;
    HidUnifiedPresentationOptions hidOptions;
    hidOptions.outputMode = PresentationOutputMode::SyntheticTest;
    hidOptions.presentationLeadMs = 300;
    require(hid.Start(SessionKey{"hid-runtime-session", 1}, hidOptions),
            "the non-default Unified HID capacity-one runtime must start on the product pipelines");

    nearcast::media::EncodedMediaDescriptor hidVideo;
    hidVideo.key = {"hid-runtime-session", 0x1001, 7};
    hidVideo.kind = nearcast::media::EncodedMediaKind::Video;
    hidVideo.codec = "h264";
    hidVideo.transportFormat = "annexb";
    hidVideo.alignment = "au";
    hidVideo.frameRate = 30;
    nearcast::media::EncodedMediaDescriptor hidAudio;
    hidAudio.key = {"hid-runtime-session", 0x2001, 9};
    hidAudio.kind = nearcast::media::EncodedMediaKind::Audio;
    hidAudio.codec = "aac";
    hidAudio.transportFormat = "adts";
    hidAudio.sampleRate = 48'000;
    hidAudio.channels = 2;
    require(hid.OpenStream(hidVideo),
            "the encoded HID video descriptor must build its session branch");
    require(hid.OpenStream(hidAudio),
            "the encoded HID audio descriptor must build its session branch");

    nearcast::media::EncodedMediaChunk unsafeVideo;
    unsafeVideo.key = hidVideo.key;
    unsafeVideo.seqId = 1;
    unsafeVideo.cursor = 1'000'000;
    unsafeVideo.sourceTimestampUs = 1'000'000;
    unsafeVideo.sourceTimestampValid = true;
    unsafeVideo.data = {0x00, 0x00, 0x01, 0x41, 0x00};
    require(hid.Submit(nearcast::media::EncodedMediaKind::Video, unsafeVideo) ==
                HidUnifiedRouteStatus::AwaitingSafeKeyFrame,
            "the runtime seam must preserve safe-IDR gating before appsrc submission");

    auto safeVideo = unsafeVideo;
    safeVideo.seqId = 2;
    safeVideo.sourceTimestampUs = 1'033'333;
    safeVideo.cursor = safeVideo.sourceTimestampUs;
    safeVideo.flags = nearcast::media::EncodedMediaChunkFlag::KeyFrame |
        nearcast::media::EncodedMediaChunkFlag::Config;
    safeVideo.data = {
        0x00, 0x00, 0x01, 0x67, 0x42, 0x00,
        0x00, 0x00, 0x01, 0x68, 0xCE,
        0x00, 0x00, 0x01, 0x65, 0x88,
    };
    nearcast::media::EncodedMediaChunk firstAudio;
    firstAudio.key = hidAudio.key;
    firstAudio.seqId = 1;
    firstAudio.cursor = safeVideo.sourceTimestampUs;
    firstAudio.sourceTimestampUs = safeVideo.sourceTimestampUs;
    firstAudio.sourceTimestampValid = true;
    firstAudio.data = {0xFF, 0xF1, 0x50, 0x80, 0x01, 0x3F, 0xFC, 0x00, 0x00};
    require(hid.Submit(nearcast::media::EncodedMediaKind::Video, safeVideo) ==
                    HidUnifiedRouteStatus::Routed &&
                hid.Submit(nearcast::media::EncodedMediaKind::Audio, firstAudio) ==
                    HidUnifiedRouteStatus::Routed,
            "encoded HID audio/video must enter their Unified session bins through one adapter mapping");
    const auto hidSnapshot = hid.Snapshot();
    require(hidSnapshot.started && hidSnapshot.model.videoTrackOpen &&
                hidSnapshot.model.audioTrackOpen &&
                hidSnapshot.videoPipeline.pipelineId != hidSnapshot.audioPipeline.pipelineId &&
                hidSnapshot.videoPipeline.baseTimeNs != hidSnapshot.audioPipeline.baseTimeNs,
            "the HID runtime must retain one logical session over independent video/audio pipeline base-times");

    require(hid.CloseStream(nearcast::media::EncodedMediaKind::Video, hidVideo.key),
            "the current HID video generation must detach from its product pipeline");
    require(hid.Submit(nearcast::media::EncodedMediaKind::Video, safeVideo) ==
                HidUnifiedRouteStatus::TrackNotOpen,
            "late callbacks after branch detach must fail the generation fence");
    hid.Stop();
    require(hid.Start(SessionKey{"hid-runtime-session", 2}, hidOptions) &&
                !hid.Snapshot().model.videoTrackOpen &&
                !hid.Snapshot().model.audioTrackOpen,
            "a physical reconnect must start a clean capacity-one generation");
    hid.Stop();

    HidConcurrentPresentationRuntime concurrent;
    HidUnifiedPresentationOptions concurrentOptions;
    concurrentOptions.outputMode = PresentationOutputMode::SyntheticTest;
    concurrentOptions.enableAudio = true;
    concurrentOptions.presentationLeadMs = 300;
    require(concurrent.Start(concurrentOptions),
            "the non-default concurrent HID runtime must start one shared product pipeline");
    const nearcast::presentation::ReceiverFence receiverA{1, 1, 1};
    const nearcast::presentation::ReceiverFence receiverB{1, 1, 1};
    const auto concurrentA = concurrent.OpenReceiverSession(
        nearcast::presentation::ReceiverBinding{"hid", "axent", "concurrent-a", 1,
                                                "endpoint-a"},
        receiverA);
    const auto concurrentB = concurrent.OpenReceiverSession(
        nearcast::presentation::ReceiverBinding{"hid", "axent", "concurrent-b", 1,
                                                "endpoint-b"},
        receiverB);
    require(concurrentA && concurrentB,
            "two independent Axent-backed receiver projections must coexist");

    auto descriptorA = hidVideo;
    descriptorA.key.sessionId = concurrentA->id;
    auto descriptorB = hidVideo;
    descriptorB.key.sessionId = concurrentB->id;
    auto audioDescriptorA = hidAudio;
    audioDescriptorA.key.sessionId = concurrentA->id;
    auto audioDescriptorB = hidAudio;
    audioDescriptorB.key.sessionId = concurrentB->id;
    require(concurrent.OpenStream(*concurrentA, receiverA, descriptorA) &&
                concurrent.OpenStream(*concurrentA, receiverA, audioDescriptorA) &&
                concurrent.OpenStream(*concurrentB, receiverB, descriptorB) &&
                concurrent.OpenStream(*concurrentB, receiverB, audioDescriptorB),
            "both sessions must prepare video and audio branches inside the shared product pipelines");
    const auto sharedBefore = concurrent.Snapshot();
    const auto sessionBeforeA = concurrent.SessionSnapshot(*concurrentA);
    const auto sessionBeforeB = concurrent.SessionSnapshot(*concurrentB);
    require(sharedBefore.sessionCount == 2 &&
                !sharedBefore.presentedSession.has_value() &&
                !sharedBefore.videoPipeline.pipelineId.empty() &&
                !sharedBefore.audioPipeline.pipelineId.empty() &&
                sessionBeforeA && sessionBeforeA->videoBranch &&
                sessionBeforeA->semantic.eligibility ==
                    nearcast::presentation::PresentationEligibility::Priming &&
                sessionBeforeB && sessionBeforeB->videoBranch &&
                sessionBeforeB->semantic.eligibility ==
                    nearcast::presentation::PresentationEligibility::Priming,
            "presence and priming must keep both sessions alive without selecting a renderer");

    auto concurrentFrameA = safeVideo;
    concurrentFrameA.key = descriptorA.key;
    concurrentFrameA.data.assign(64U * 64U * 4U, 0x20);
    auto concurrentFrameB = safeVideo;
    concurrentFrameB.key = descriptorB.key;
    concurrentFrameB.data.assign(64U * 64U * 4U, 0x60);
    require(concurrent.Submit(*concurrentA, receiverA,
                              nearcast::media::EncodedMediaKind::Video,
                              concurrentFrameA) == HidUnifiedRouteStatus::Routed,
            "session A safe media must enter only A's branch");
    const bool sessionAPresented = waitUntil([&]() {
                return concurrent.Snapshot().presentedSession == concurrentA;
            });
    if (!sessionAPresented) {
        const auto diagnostic = concurrent.SessionSnapshot(*concurrentA);
        std::cerr << "session-a branch-state="
                  << (diagnostic && diagnostic->videoBranch
                          ? static_cast<int>(diagnostic->videoBranch->state)
                          : -1)
                  << " semantic-eligibility="
                  << (diagnostic
                          ? static_cast<int>(diagnostic->semantic.eligibility)
                          : -1)
                  << " queued="
                  << (diagnostic ? diagnostic->semantic.queuedBuffers : 0)
                  << " control-events=" << concurrent.ControlEvents().size() << '\n';
    }
    require(sessionAPresented,
            "only A reaching MediaReady must commit A to the capacity-one slot");
    auto concurrentAudioA = firstAudio;
    concurrentAudioA.key = audioDescriptorA.key;
    concurrentAudioA.data.assign(480U * 2U * sizeof(float), 0);
    const auto audioAStatus = concurrent.Submit(
        *concurrentA, receiverA, nearcast::media::EncodedMediaKind::Audio,
        concurrentAudioA);
    const auto audioAActive = waitUntil([&]() {
        const auto session = concurrent.SessionSnapshot(*concurrentA);
        return session && session->audioBranch &&
            session->audioBranch->state == BranchLifecycleState::Active;
    });
    if (audioAStatus != HidUnifiedRouteStatus::Routed || !audioAActive) {
        const auto session = concurrent.SessionSnapshot(*concurrentA);
        const auto snapshot = concurrent.Snapshot();
        std::cerr << "audio A status=" << static_cast<int>(audioAStatus)
                  << " branch=" << (session && session->audioBranch
                        ? static_cast<int>(session->audioBranch->state) : -1)
                  << " service=" << (session && session->audioBranch
                        ? session->audioBranch->serviceCount : 0)
                  << " target=" << (session ? session->model.audioTrackGeneration : 0)
                  << " audioFailure=" << static_cast<int>(snapshot.audioPipeline.lastFailureScope)
                  << " recoveryEvents=" << concurrent.RecoveryEvents().size() << '\n';
    }
    require(audioAStatus == HidUnifiedRouteStatus::Routed && audioAActive,
            "presented A audio must activate asynchronously without changing the slot owner");

    require(concurrent.Submit(*concurrentB, receiverB,
                              nearcast::media::EncodedMediaKind::Video,
                              concurrentFrameB) == HidUnifiedRouteStatus::Routed,
            "session B safe media must progress while A remains active");
    require(waitUntil([&]() {
                return concurrent.Snapshot().presentedSession == concurrentB;
            }),
            "later MediaReady B must replace A through the capacity-one controller");
    auto concurrentAudioB = firstAudio;
    concurrentAudioB.key = audioDescriptorB.key;
    concurrentAudioB.data.assign(480U * 2U * sizeof(float), 0);
    const auto audioBStatus = concurrent.Submit(
        *concurrentB, receiverB, nearcast::media::EncodedMediaKind::Audio,
        concurrentAudioB);
    const auto audioBActive = waitUntil([&]() {
        const auto session = concurrent.SessionSnapshot(*concurrentB);
        return session && session->audioBranch &&
            session->audioBranch->state == BranchLifecycleState::Active;
    });
    if (audioBStatus != HidUnifiedRouteStatus::Routed || !audioBActive) {
        const auto session = concurrent.SessionSnapshot(*concurrentB);
        const auto snapshot = concurrent.Snapshot();
        std::cerr << "audio B status=" << static_cast<int>(audioBStatus)
                  << " branch=" << (session && session->audioBranch
                        ? static_cast<int>(session->audioBranch->state) : -1)
                  << " service=" << (session && session->audioBranch
                        ? session->audioBranch->serviceCount : 0)
                  << " audioFailure=" << static_cast<int>(snapshot.audioPipeline.lastFailureScope)
                  << " recoveryEvents=" << concurrent.RecoveryEvents().size() << '\n';
    }
    require(audioBStatus == HidUnifiedRouteStatus::Routed && audioBActive,
            "late B audio readiness must activate only B's branch after video cutover");
    const auto sharedAfter = concurrent.Snapshot();
    const auto concurrentRetention = concurrent.TakeRetentionRequests();
    require(sharedAfter.sessionCount == 2 &&
                sharedAfter.videoPipeline.pipelineId ==
                    sharedBefore.videoPipeline.pipelineId &&
                sharedAfter.videoPipeline.pipelineEpoch ==
                    sharedBefore.videoPipeline.pipelineEpoch &&
                sharedAfter.audioPipeline.pipelineId ==
                    sharedBefore.audioPipeline.pipelineId &&
                sharedAfter.audioPipeline.pipelineEpoch ==
                    sharedBefore.audioPipeline.pipelineEpoch &&
                concurrentRetention.size() == 1 &&
                concurrentRetention.front().session == *concurrentA,
            "cutover must reuse one shared pipeline and defer displaced-session disconnect to the provider boundary");
    auto replacementB = descriptorB;
    ++replacementB.key.generation;
    auto replacementFrameB = concurrentFrameB;
    replacementFrameB.key = replacementB.key;
    ++replacementFrameB.seqId;
    bool replacementOpened = false;
    auto replacementStatus = HidUnifiedRouteStatus::TrackNotOpen;
    bool replacementActive = false;
    const bool replacementCurrent =
        (replacementOpened = concurrent.OpenStream(*concurrentB, receiverB, replacementB)) &&
        (replacementStatus = concurrent.Submit(
            *concurrentB, receiverB, nearcast::media::EncodedMediaKind::Video,
            replacementFrameB)) == HidUnifiedRouteStatus::Routed &&
        (replacementActive = waitUntil([&]() {
            const auto session = concurrent.SessionSnapshot(*concurrentB);
            return session && session->videoBranch &&
                session->videoBranch->state == BranchLifecycleState::Active;
        })) &&
        concurrent.Snapshot().presentedSession == concurrentB &&
        concurrent.Snapshot().videoPipeline.pipelineEpoch ==
            sharedAfter.videoPipeline.pipelineEpoch;
    if (!replacementCurrent) {
        const auto session = concurrent.SessionSnapshot(*concurrentB);
        const auto replacementSnapshot = concurrent.Snapshot();
        std::cerr << "replacement B opened=" << replacementOpened
                  << " status=" << static_cast<int>(replacementStatus)
                  << " active=" << replacementActive
                  << " branch=" << (session && session->videoBranch
                        ? static_cast<int>(session->videoBranch->state) : -1)
                  << " service=" << (session && session->videoBranch
                        ? session->videoBranch->serviceCount : 0)
                  << " queued=" << (session && session->videoBranch
                        ? session->videoBranch->queuedBuffers : 0)
                  << " lastPts=" << (session && session->videoBranch
                        ? session->videoBranch->lastPipelinePtsNs : 0)
                  << " successfulService=" << (session && session->videoBranch
                        ? session->videoBranch->lastServiceSequence : 0)
                  << " eligibility=" << (session
                        ? static_cast<int>(session->semantic.eligibility) : -1)
                  << " presented=" << (replacementSnapshot.presentedSession == concurrentB)
                  << " videoEpoch=" << replacementSnapshot.videoPipeline.pipelineEpoch
                  << " previousEpoch=" << sharedAfter.videoPipeline.pipelineEpoch << '\n';
    }
    require(replacementCurrent,
            "a presented receiver may replace its track generation without rebinding the slot or rebuilding the pipeline");
    require(concurrent.CloseReceiverSession(*concurrentA, receiverA) &&
                concurrent.Snapshot().sessionCount == 1 &&
                concurrent.Snapshot().presentedSession == concurrentB,
            "provider retention must close only the displaced receiver session");
    concurrent.Stop();

    HidConcurrentPresentationRuntime twoView;
    auto twoViewOptions = concurrentOptions;
    twoViewOptions.presentationCapacity = 2;
    twoViewOptions.presentationSurfaceWidth = 1280;
    twoViewOptions.presentationSurfaceHeight = 720;
    require(twoView.Start(twoViewOptions),
            "the explicit non-default W2 control must start capacity two");
    HidConcurrentPresentationRuntime invalidCapacity;
    auto invalidCapacityOptions = concurrentOptions;
    invalidCapacityOptions.presentationCapacity = 5;
    require(!invalidCapacity.Start(invalidCapacityOptions),
            "the implementation control must fail closed above capacity four");
    HidConcurrentPresentationRuntime fourViewCapacity;
    auto fourViewOptions = concurrentOptions;
    fourViewOptions.presentationCapacity = 4;
    require(fourViewCapacity.Start(fourViewOptions),
            "the explicit non-default W4 control must start capacity four");
    fourViewCapacity.Stop();

    const auto openTwoView = [&](const char* id) {
        return twoView.OpenReceiverSession(
            nearcast::presentation::ReceiverBinding{
                "hid", "axent", id, 1, std::string("endpoint-") + id},
            receiverA);
    };
    const auto twoA = openTwoView("two-a");
    const auto twoB = openTwoView("two-b");
    const auto twoC = openTwoView("two-c");
    require(twoA && twoB && twoC,
            "capacity two must retain independent A/B/C receiver projections");

    const auto openTwoViewTracks = [&](const SessionKey& session) {
        auto videoDescriptor = hidVideo;
        videoDescriptor.key.sessionId = session.id;
        auto audioDescriptor = hidAudio;
        audioDescriptor.key.sessionId = session.id;
        require(twoView.OpenStream(session, receiverA, videoDescriptor) &&
                    twoView.OpenStream(session, receiverA, audioDescriptor),
                "each W2 receiver must prepare branches in the shared pair");
        return std::make_pair(videoDescriptor, audioDescriptor);
    };
    const auto tracksA = openTwoViewTracks(*twoA);
    const auto tracksB = openTwoViewTracks(*twoB);
    const auto tracksC = openTwoViewTracks(*twoC);
    const auto initialW2 = twoView.Snapshot();

    const auto submitTwoView = [&](const SessionKey& session,
                                   const nearcast::media::EncodedMediaDescriptor& videoDescriptor,
                                   const nearcast::media::EncodedMediaDescriptor& audioDescriptor,
                                   std::uint8_t fill) {
        auto frame = safeVideo;
        frame.key = videoDescriptor.key;
        frame.data.assign(64U * 64U * 4U, fill);
        auto audioFrame = firstAudio;
        audioFrame.key = audioDescriptor.key;
        audioFrame.data.assign(480U * 2U * sizeof(float), 0);
        require(twoView.Submit(session, receiverA,
                               nearcast::media::EncodedMediaKind::Audio,
                               audioFrame) == HidUnifiedRouteStatus::Routed &&
                    twoView.Submit(session, receiverA,
                                   nearcast::media::EncodedMediaKind::Video,
                                   frame) == HidUnifiedRouteStatus::Routed,
                "W2 media must route independently into its session branches");
    };
    submitTwoView(*twoA, tracksA.first, tracksA.second, 0x20);
    submitTwoView(*twoB, tracksB.first, tracksB.second, 0x60);
    require(waitUntil([&]() {
                const auto snapshot = twoView.Snapshot();
                return snapshot.presentedSessions.size() == 2 &&
                    snapshot.audibleSessions.size() == 1;
            }),
            "A and B must be simultaneously visible with exactly one audible session");
    const auto ab = twoView.Snapshot();
    require(ab.presentationCapacity == 2 && ab.slots.size() == 2 &&
                ab.slotGeometry.size() == 2 &&
                ab.videoPipeline.pipelineId == initialW2.videoPipeline.pipelineId &&
                ab.audioPipeline.pipelineId == initialW2.audioPipeline.pipelineId &&
                ab.videoPipeline.branchCount == 3 &&
                ab.videoPipeline.activeBranchCount == 2 &&
                ab.audioPipeline.branchCount == 3 &&
                ab.audioPipeline.activeBranchCount == 2 &&
                ab.slotGeometry[0].width == 640.0 &&
                ab.slotGeometry[1].width == 640.0,
            "W2 must expose two stable half-surface slots on one shared pipeline pair");
    const auto slotsBeforeFocus = ab.slots;
    const auto geometryBeforeFocus = ab.slotGeometry;
    require(twoView.SetAudioFocus(*twoA) && waitUntil([&]() {
                const auto snapshot = twoView.Snapshot();
                return snapshot.audibleSessions.size() == 1 &&
                    snapshot.audibleSessions.front() == *twoA;
            }),
            "SingleFocus must make the FIFO victim A the explicitly focused audible session");
    require(twoView.Snapshot().slots == slotsBeforeFocus &&
                twoView.Snapshot().slotGeometry == geometryBeforeFocus,
            "an audio focus change must not mutate video slots or geometry");

    const auto aBeforeReplacement = twoView.SessionSnapshot(*twoA);
    const auto bBeforeReplacement = twoView.SessionSnapshot(*twoB);
    const auto audioEventsBeforeReplacement =
        twoView.PipelineEvents(MediaKind::Audio).size();
    submitTwoView(*twoC, tracksC.first, tracksC.second, 0xA0);
    require(waitUntil([&]() {
                const auto snapshot = twoView.Snapshot();
                return snapshot.presentedSessions.size() == 2 &&
                    snapshot.presentedSessions[0] == *twoC &&
                    snapshot.presentedSessions[1] == *twoB;
            }),
            "C must replace the FIFO victim A while B remains presented");
    require(waitUntil([&]() {
                const auto snapshot = twoView.Snapshot();
                return snapshot.audibleSessions.size() == 1 &&
                    snapshot.audibleSessions.front() == *twoC;
            }),
            "a delayed C audio branch must inherit the displaced focus after readiness");
    const auto bc = twoView.Snapshot();
    const auto bAfterReplacement = twoView.SessionSnapshot(*twoB);
    const auto retentionW2 = twoView.TakeRetentionRequests();
    require(retentionW2.size() == 1 && retentionW2.front().session == *twoA &&
                bc.slots[0].slotId == slotsBeforeFocus[0].slotId &&
                bc.slots[0].occupant == twoC && bc.slots[1] == slotsBeforeFocus[1] &&
                bc.slotGeometry[1] == geometryBeforeFocus[1] &&
                bBeforeReplacement && bAfterReplacement &&
                bBeforeReplacement->videoBranch && bAfterReplacement->videoBranch &&
                bBeforeReplacement->videoBranch->serviceCount <=
                    bAfterReplacement->videoBranch->serviceCount &&
                bc.videoPipeline.pipelineEpoch == initialW2.videoPipeline.pipelineEpoch &&
                !bc.videoPipeline.wholePipelineEosEmitted,
            "full replacement must reuse only A's slot and leave B plus the shared pipeline current");
    require(aBeforeReplacement && aBeforeReplacement->videoBranch &&
                !twoView.SessionSnapshot(*twoA)->videoBranch.has_value(),
            "ordinary victim detach must be branch-local and stale A execution state must disappear");

    const auto replacementAudioEvents = twoView.PipelineEvents(MediaKind::Audio);
    std::vector<SessionKey> audibleDuringReplacement{*twoA};
    std::uint64_t victimMuteSequence = 0;
    std::uint64_t candidateAudibleSequence = 0;
    for (std::size_t index = audioEventsBeforeReplacement;
         index < replacementAudioEvents.size(); ++index) {
        const auto& event = replacementAudioEvents[index];
        if (event.kind != ExecutionEventKind::AudioParticipation ||
            !event.audible.has_value()) {
            continue;
        }
        const auto session = event.sessionId == twoA->id
            ? *twoA
            : (event.sessionId == twoB->id ? *twoB : *twoC);
        audibleDuringReplacement.erase(
            std::remove(audibleDuringReplacement.begin(), audibleDuringReplacement.end(),
                        session),
            audibleDuringReplacement.end());
        if (*event.audible) {
            audibleDuringReplacement.push_back(session);
        }
        require(audibleDuringReplacement.size() <= 1,
                "SingleFocus replacement must never expose two audible branches");
        if (session == *twoA && !*event.audible) {
            victimMuteSequence = event.mutationSequence;
        }
        if (session == *twoC && *event.audible) {
            candidateAudibleSequence = event.mutationSequence;
        }
    }
    require(victimMuteSequence != 0 && candidateAudibleSequence != 0 &&
                victimMuteSequence < candidateAudibleSequence &&
                bc.audibleSessions.size() == 1 && bc.audibleSessions.front() == *twoC,
            "focused victim must be muted before its replacement becomes audible");

    const auto bBeforeReset = twoView.SessionSnapshot(*twoB);
    const auto cBeforeReset = twoView.SessionSnapshot(*twoC);
    const auto slotsBeforeReset = twoView.Snapshot().slots;
    const auto videoEpochBeforeReset = twoView.Snapshot().videoPipeline.pipelineEpoch;
    const auto audioEpochBeforeReset = twoView.Snapshot().audioPipeline.pipelineEpoch;
    auto resetAudioB = firstAudio;
    resetAudioB.key = tracksB.second.key;
    resetAudioB.seqId = 2;
    resetAudioB.sourceTimestampUs += 21'333;
    resetAudioB.cursor = resetAudioB.sourceTimestampUs;
    resetAudioB.flags = nearcast::media::EncodedMediaChunkFlag::Discontinuity;
    resetAudioB.data.assign(480U * 2U * sizeof(float), 0);
    const auto resetSubmit = twoView.Submit(*twoB, receiverA,
                                           nearcast::media::EncodedMediaKind::Audio,
                                           resetAudioB);
    const bool resetReady = resetSubmit == HidUnifiedRouteStatus::Routed &&
                waitUntil([&]() {
                    const auto current = twoView.SessionSnapshot(*twoB);
                    return current && current->audioBranch && current->audioBranchHandle &&
                        current->audioBranch->state == BranchLifecycleState::Active &&
                        bBeforeReset && bBeforeReset->audioBranchHandle &&
                        current->audioBranchHandle->opaqueId !=
                            bBeforeReset->audioBranchHandle->opaqueId;
                });
    if (!resetReady) {
        const auto current = twoView.SessionSnapshot(*twoB);
        std::cerr << "ResetBranch diagnostic submit=" << static_cast<int>(resetSubmit)
                  << " branch=" << (current && current->audioBranch ?
                        static_cast<int>(current->audioBranch->state) : -1)
                  << " service=" << (current && current->audioBranch ?
                        current->audioBranch->serviceCount : 0)
                  << " queued=" << (current && current->audioBranch ?
                        current->audioBranch->queuedBuffers : 0)
                  << " lastPts=" << (current && current->audioBranch ?
                        current->audioBranch->lastPipelinePtsNs : 0)
                  << " successfulService=" << (current && current->audioBranch ?
                        current->audioBranch->lastServiceSequence : 0)
                  << " oldHandle=" << (bBeforeReset && bBeforeReset->audioBranchHandle ?
                        bBeforeReset->audioBranchHandle->opaqueId : 0)
                  << " newHandle=" << (current && current->audioBranchHandle ?
                        current->audioBranchHandle->opaqueId : 0) << '\n';
    }
    require(resetReady, "ResetBranch must rebuild only B audio and return it to Active");
    const auto bAfterReset = twoView.SessionSnapshot(*twoB);
    const auto cAfterReset = twoView.SessionSnapshot(*twoC);
    const auto afterReset = twoView.Snapshot();
    require(bBeforeReset && bAfterReset && cBeforeReset && cAfterReset &&
                bBeforeReset->model.session == bAfterReset->model.session &&
                bBeforeReset->model.audioTrackGeneration ==
                    bAfterReset->model.audioTrackGeneration &&
                cBeforeReset->videoBranchHandle == cAfterReset->videoBranchHandle &&
                cBeforeReset->audioBranchHandle == cAfterReset->audioBranchHandle &&
                afterReset.slots == slotsBeforeReset &&
                afterReset.videoPipeline.pipelineEpoch == videoEpochBeforeReset &&
                afterReset.audioPipeline.pipelineEpoch == audioEpochBeforeReset &&
                !afterReset.videoPipeline.wholePipelineEosEmitted &&
                !afterReset.audioPipeline.wholePipelineEosEmitted,
            "branch recovery must preserve both slots, C identity, and shared pipeline epochs");

    const auto bBeforeSupervisedRecovery = twoView.SessionSnapshot(*twoB);
    const auto cBeforeSupervisedRecovery = twoView.SessionSnapshot(*twoC);
    const auto enqueueCurrentFailure = [&twoView](RuntimeFailureNotification notification) {
        const auto current = twoView.Snapshot();
        notification.lifecycleGeneration = current.lifecycleGeneration;
        notification.presentationClockEpoch =
            current.videoPipeline.presentationClockEpoch;
        const auto disposition = ClassifyPresentationFailure(notification.observation);
        notification.pipelineEpoch = notification.branch
            ? notification.branch->pipelineEpoch
            : disposition.scope == FailureScope::SharedAudio
                ? current.audioPipeline.pipelineEpoch
                : current.videoPipeline.pipelineEpoch;
        return twoView.EnqueueFailure(std::move(notification));
    };
    require(bBeforeSupervisedRecovery && bBeforeSupervisedRecovery->videoBranchHandle &&
                cBeforeSupervisedRecovery && cBeforeSupervisedRecovery->videoBranchHandle,
            "supervised branch recovery fixture requires two current video branches");
    RuntimeFailureNotification branchFailure;
    branchFailure.observation = {FailureSource::BranchParser, MediaKind::Video, false,
                                 "fixture-parser-error"};
    branchFailure.branch = bBeforeSupervisedRecovery->videoBranchHandle;
    require(enqueueCurrentFailure(branchFailure) && twoView.WaitForRecoveryIdle(),
            "a product branch failure callback must enqueue and complete asynchronously");
    const auto bAfterSupervisedRecovery = twoView.SessionSnapshot(*twoB);
    const auto cAfterSupervisedRecovery = twoView.SessionSnapshot(*twoC);
    require(bAfterSupervisedRecovery && bAfterSupervisedRecovery->videoBranchHandle &&
                bAfterSupervisedRecovery->videoBranchHandle->branchGeneration ==
                    bBeforeSupervisedRecovery->videoBranchHandle->branchGeneration + 1 &&
                cAfterSupervisedRecovery &&
                cAfterSupervisedRecovery->videoBranchHandle ==
                    cBeforeSupervisedRecovery->videoBranchHandle &&
                twoView.Snapshot().videoPipeline.pipelineEpoch == videoEpochBeforeReset &&
                twoView.Snapshot().audioPipeline.pipelineEpoch == audioEpochBeforeReset,
            "supervised parser recovery must advance only B video branch generation");

    const auto beforeSharedVideo = twoView.Snapshot();
    RuntimeFailureNotification sharedVideoFailure;
    sharedVideoFailure.observation = {FailureSource::VideoCompositor, MediaKind::Video,
                                      false, "fixture-compositor-error"};
    require(enqueueCurrentFailure(sharedVideoFailure) && twoView.WaitForRecoveryIdle(),
            "shared-video recovery must complete on the recovery control lane");
    const auto afterSharedVideo = twoView.Snapshot();
    require(afterSharedVideo.videoPipeline.pipelineEpoch ==
                beforeSharedVideo.videoPipeline.pipelineEpoch + 1 &&
                afterSharedVideo.audioPipeline.pipelineEpoch ==
                    beforeSharedVideo.audioPipeline.pipelineEpoch &&
                afterSharedVideo.slots == beforeSharedVideo.slots &&
                afterSharedVideo.slotGeometry == beforeSharedVideo.slotGeometry,
            "shared-video recovery must preserve slots and leave audio current");
    auto unsafeAfterVideoRecovery = safeVideo;
    unsafeAfterVideoRecovery.key = tracksB.first.key;
    unsafeAfterVideoRecovery.flags = nearcast::media::EncodedMediaChunkFlag::None;
    unsafeAfterVideoRecovery.seqId += 100;
    unsafeAfterVideoRecovery.sourceTimestampUs += 15'000'000;
    require(twoView.Submit(*twoB, receiverA,
                           nearcast::media::EncodedMediaKind::Video,
                           unsafeAfterVideoRecovery) ==
                HidUnifiedRouteStatus::AwaitingSafeKeyFrame,
            "shared-video recovery must quarantine delta frames until a new safe keyframe");
    auto safeAfterVideoRecovery = unsafeAfterVideoRecovery;
    safeAfterVideoRecovery.flags = nearcast::media::EncodedMediaChunkFlag::KeyFrame |
        nearcast::media::EncodedMediaChunkFlag::Config;
    safeAfterVideoRecovery.key = tracksB.first.key;
    ++safeAfterVideoRecovery.seqId;
    require(twoView.Submit(*twoB, receiverA,
                           nearcast::media::EncodedMediaKind::Video,
                           safeAfterVideoRecovery) == HidUnifiedRouteStatus::Routed,
            "a safe B keyframe must resume B on the rebuilt shared graph");
    safeAfterVideoRecovery.key = tracksC.first.key;
    const auto safeCStatus = twoView.Submit(*twoC, receiverA,
        nearcast::media::EncodedMediaKind::Video, safeAfterVideoRecovery);
    const auto recoveredBranchesActive = waitUntil([&]() {
                    const auto b = twoView.SessionSnapshot(*twoB);
                    const auto c = twoView.SessionSnapshot(*twoC);
                    return b && c && b->videoBranch && c->videoBranch &&
                        b->videoBranch->state == BranchLifecycleState::Active &&
                        c->videoBranch->state == BranchLifecycleState::Active;
                });
    if (safeCStatus != HidUnifiedRouteStatus::Routed || !recoveredBranchesActive) {
        const auto b = twoView.SessionSnapshot(*twoB);
        const auto c = twoView.SessionSnapshot(*twoC);
        std::cerr << "recovered video C status=" << static_cast<int>(safeCStatus)
                  << " B=" << (b && b->videoBranch
                        ? static_cast<int>(b->videoBranch->state) : -1)
                  << " C=" << (c && c->videoBranch
                        ? static_cast<int>(c->videoBranch->state) : -1)
                  << " Bservice=" << (b && b->videoBranch
                        ? b->videoBranch->serviceCount : 0)
                  << " Cservice=" << (c && c->videoBranch
                        ? c->videoBranch->serviceCount : 0)
                  << " videoFailure="
                  << static_cast<int>(twoView.Snapshot().videoPipeline.lastFailureScope)
                  << " recoveryEvents=" << twoView.RecoveryEvents().size() << '\n';
    }
    require(safeCStatus == HidUnifiedRouteStatus::Routed && recoveredBranchesActive,
            "both committed video slots must reattach after their own safe keyframes");

    const auto beforeSharedAudio = twoView.Snapshot();
    RuntimeFailureNotification sharedAudioFailure;
    sharedAudioFailure.observation = {FailureSource::DefaultAudioEndpoint, MediaKind::Audio,
                                      false, "fixture-endpoint-change"};
    sharedAudioFailure.observation.endpointInvalid = true;
    require(enqueueCurrentFailure(sharedAudioFailure) && twoView.WaitForRecoveryIdle(),
            "default-endpoint recovery must complete on the recovery control lane");
    const auto afterSharedAudio = twoView.Snapshot();
    require(afterSharedAudio.audioPipeline.pipelineEpoch ==
                beforeSharedAudio.audioPipeline.pipelineEpoch + 1 &&
                afterSharedAudio.videoPipeline.pipelineEpoch ==
                    beforeSharedAudio.videoPipeline.pipelineEpoch &&
                afterSharedAudio.audibleSessions == beforeSharedAudio.audibleSessions,
            "shared-audio recovery must restore SingleFocus without touching video");

    const auto beforeClockObservation = twoView.Snapshot();
    RuntimeFailureNotification ordinaryClockLost;
    ordinaryClockLost.observation = {FailureSource::ClockLost, MediaKind::Video, false,
                                     "fixture-ordinary-clock-lost"};
    require(enqueueCurrentFailure(ordinaryClockLost) &&
                twoView.Snapshot().videoPipeline.presentationClockEpoch ==
                    beforeClockObservation.videoPipeline.presentationClockEpoch,
            "ordinary CLOCK_LOST must not authorize global recovery");
    RuntimeFailureNotification commonClockLost;
    commonClockLost.observation = {FailureSource::ClockLost, MediaKind::Video, true,
                                   "fixture-common-clock-invalid"};
    require(enqueueCurrentFailure(commonClockLost) && twoView.WaitForRecoveryIdle(),
            "confirmed common clock invalidity must execute explicit replacement");
    const auto afterClockReplacement = twoView.Snapshot();
    require(afterClockReplacement.videoPipeline.presentationClockEpoch !=
                beforeClockObservation.videoPipeline.presentationClockEpoch &&
                afterClockReplacement.videoPipeline.presentationClockEpoch ==
                    afterClockReplacement.audioPipeline.presentationClockEpoch &&
                afterClockReplacement.videoPipeline.pipelineEpoch ==
                    beforeClockObservation.videoPipeline.pipelineEpoch + 1 &&
                afterClockReplacement.audioPipeline.pipelineEpoch ==
                    beforeClockObservation.audioPipeline.pipelineEpoch + 1 &&
                twoView.SessionSnapshot(*twoB)->model.clockRenewalGeneration == 1 &&
                twoView.SessionSnapshot(*twoC)->model.clockRenewalGeneration == 1,
            "clock replacement must renew both domains and every current mapper");

    const auto recoveryEvents = twoView.RecoveryEvents();
    require(std::any_of(recoveryEvents.begin(), recoveryEvents.end(),
                        [](const RecoveryEvent& event) {
                            return event.scope == FailureScope::SessionVideo &&
                                event.phase == RecoveryPhase::Completed;
                        }) &&
                std::any_of(recoveryEvents.begin(), recoveryEvents.end(),
                            [](const RecoveryEvent& event) {
                                return event.scope == FailureScope::SharedVideo &&
                                    event.phase == RecoveryPhase::Completed &&
                                    event.baseTimeRebound &&
                                    event.branchReattachCount == 2;
                            }) &&
                std::any_of(recoveryEvents.begin(), recoveryEvents.end(),
                            [](const RecoveryEvent& event) {
                                return event.scope == FailureScope::PresentationClock &&
                                    event.phase == RecoveryPhase::Completed;
                            }),
            "structured Recovery evidence must reconstruct scoped and clock recovery");

    const auto videoEventsBeforeEos = twoView.PipelineEvents(MediaKind::Video).size();
    const auto bBeforeEos = twoView.SessionSnapshot(*twoB);
    require(twoView.CloseStream(*twoC, receiverA,
                                nearcast::media::EncodedMediaKind::Video,
                                tracksC.first.key),
            "C video EOS must close the exact current branch");
    const auto cAfterEos = twoView.SessionSnapshot(*twoC);
    const auto bAfterEos = twoView.SessionSnapshot(*twoB);
    const auto afterEos = twoView.Snapshot();
    const auto videoEventsAfterEos = twoView.PipelineEvents(MediaKind::Video);
    require(std::any_of(
                videoEventsAfterEos.begin() +
                    static_cast<std::ptrdiff_t>(videoEventsBeforeEos),
                videoEventsAfterEos.end(), [&](const ExecutionEvent& event) {
                    return event.kind == ExecutionEventKind::BranchEndOfStream &&
                        event.sessionId == twoC->id;
                }) &&
                cAfterEos && !cAfterEos->videoBranch.has_value() &&
                bBeforeEos && bAfterEos &&
                bBeforeEos->videoBranchHandle == bAfterEos->videoBranchHandle &&
                afterEos.slots == afterReset.slots &&
                afterEos.videoPipeline.pipelineEpoch ==
                    afterClockReplacement.videoPipeline.pipelineEpoch &&
                !afterEos.videoPipeline.wholePipelineEosEmitted,
            "branch EOS must be observed and detached without changing B or the shared pipeline");
    twoView.Stop();
    const auto stoppedGeneration = afterClockReplacement.lifecycleGeneration;
    require(twoView.Start(twoViewOptions),
            "a stopped recovery owner must allow a fresh lifecycle");
    RuntimeFailureNotification lateBus;
    lateBus.observation = {FailureSource::VideoCompositor, MediaKind::Video,
                           false, "old-lifecycle-bus-error"};
    lateBus.lifecycleGeneration = stoppedGeneration;
    lateBus.presentationClockEpoch =
        afterClockReplacement.videoPipeline.presentationClockEpoch;
    lateBus.pipelineEpoch = afterClockReplacement.videoPipeline.pipelineEpoch;
    const auto freshLifecycle = twoView.Snapshot();
    require(!twoView.EnqueueFailure(lateBus) &&
                twoView.Snapshot().videoPipeline.pipelineEpoch ==
                    freshLifecycle.videoPipeline.pipelineEpoch &&
                twoView.Snapshot().sessionCount == 0,
            "late bus callbacks from a stopped lifecycle must not resurrect state");
    twoView.Stop();

    HidConcurrentPresentationRuntime fourView;
    auto w4Options = concurrentOptions;
    w4Options.presentationCapacity = 4;
    w4Options.presentationSurfaceWidth = 1280;
    w4Options.presentationSurfaceHeight = 720;
    require(fourView.Start(w4Options), "explicit W4 runtime must start");
    std::vector<SessionKey> w4Sessions;
    std::vector<nearcast::media::EncodedMediaDescriptor> w4Video;
    std::vector<nearcast::media::EncodedMediaDescriptor> w4Audio;
    for (int index = 0; index < 5; ++index) {
        const auto name = std::string("w4-") + std::to_string(index);
        const auto session = fourView.OpenReceiverSession(
            nearcast::presentation::ReceiverBinding{"hid", "axent", name, 1,
                                                    "endpoint-" + name}, receiverA);
        require(session.has_value(), "W4 must retain five independent receiver projections");
        w4Sessions.push_back(*session);
        auto videoDescriptor = hidVideo;
        videoDescriptor.key.sessionId = session->id;
        auto audioDescriptor = hidAudio;
        audioDescriptor.key.sessionId = session->id;
        require(fourView.OpenStream(*session, receiverA, videoDescriptor) &&
                    fourView.OpenStream(*session, receiverA, audioDescriptor),
                "each W4 receiver must prepare video and audio in the shared pair");
        w4Video.push_back(videoDescriptor);
        w4Audio.push_back(audioDescriptor);
    }
    const auto w4Initial = fourView.Snapshot();
    const auto submitW4 = [&](int index) {
        auto frame = safeVideo;
        frame.key = w4Video[index].key;
        frame.data.assign(64U * 64U * 4U, static_cast<std::uint8_t>(index + 1));
        auto sound = firstAudio;
        sound.key = w4Audio[index].key;
        sound.data.assign(480U * 2U * sizeof(float), 0);
        require(fourView.Submit(w4Sessions[index], receiverA,
                                nearcast::media::EncodedMediaKind::Audio, sound) ==
                        HidUnifiedRouteStatus::Routed &&
                    fourView.Submit(w4Sessions[index], receiverA,
                                    nearcast::media::EncodedMediaKind::Video, frame) ==
                        HidUnifiedRouteStatus::Routed,
                "W4 media must enter independent branches");
    };
    for (int index = 0; index < 4; ++index) submitW4(index);
    require(waitUntil([&]() {
                const auto state = fourView.Snapshot();
                return state.presentedSessions.size() == 4 &&
                    state.audibleSessions.size() == 1;
            }), "W4 must present four sessions with only one audible");
    const auto w4Before = fourView.Snapshot();
    const bool w4GridReady = w4Before.presentationCapacity == 4 && w4Before.slots.size() == 4 &&
                w4Before.slotGeometry.size() == 4 &&
                w4Before.videoPipeline.pipelineId == w4Initial.videoPipeline.pipelineId &&
                w4Before.audioPipeline.pipelineId == w4Initial.audioPipeline.pipelineId &&
                w4Before.videoPipeline.activeBranchCount == 4 &&
                w4Before.audioPipeline.activeBranchCount == 4 &&
                std::all_of(w4Before.slotGeometry.begin(), w4Before.slotGeometry.end(),
                            [](const auto& geometry) {
                                return geometry.width == 640.0 && geometry.height == 360.0;
                            });
    if (!w4GridReady) {
        std::cerr << "W4 grid capacity=" << w4Before.presentationCapacity
                  << " slots=" << w4Before.slots.size()
                  << " geometry=" << w4Before.slotGeometry.size()
                  << " videoBranches=" << w4Before.videoPipeline.activeBranchCount
                  << " audioBranches=" << w4Before.audioPipeline.activeBranchCount
                  << " videoPipelineStable="
                  << (w4Before.videoPipeline.pipelineId == w4Initial.videoPipeline.pipelineId)
                  << " audioPipelineStable="
                  << (w4Before.audioPipeline.pipelineId == w4Initial.audioPipeline.pipelineId)
                  << '\n';
    }
    require(w4GridReady,
            "W4 must use a stable 2x2 grid on one shared pipeline pair");
    for (int index = 0; index < 4; ++index) {
        const auto& session = w4Sessions[index];
        const auto state = fourView.SessionSnapshot(session);
        require(state && state->videoBranch && state->audioBranch &&
                    state->videoBranch->lastServiceSequence > 0 &&
                    state->audioBranch->lastServiceSequence > 0 &&
                    state->videoBranch->maximumEligibleServiceGap <= 3 &&
                    state->audioBranch->maximumEligibleServiceGap <= 3,
                "W4 service diagnostics must prove independent bounded feeder progress");
    }
    require(fourView.SetAudioFocus(w4Sessions[0]) && waitUntil([&]() {
                const auto state = fourView.Snapshot();
                return state.audibleSessions.size() == 1 &&
                    state.audibleSessions.front() == w4Sessions[0];
            }) && fourView.Snapshot().slots == w4Before.slots &&
                fourView.Snapshot().slotGeometry == w4Before.slotGeometry,
            "W4 focus must not mutate video layout");
    submitW4(4);
    require(waitUntil([&]() {
                const auto state = fourView.Snapshot();
                return state.presentedSessions.size() == 4 &&
                    state.presentedSessions.front() == w4Sessions[4];
            }), "fifth W4 MediaReady candidate must replace FIFO victim");
    const auto w4After = fourView.Snapshot();
    require(w4After.slots[0].occupant == w4Sessions[4] &&
                w4After.slots[0].slotId == w4Before.slots[0].slotId &&
                w4After.slots[0].bindingGeneration ==
                    w4Before.slots[0].bindingGeneration + 1 &&
                w4After.slotGeometry == w4Before.slotGeometry &&
                w4After.videoPipeline.pipelineEpoch == w4Before.videoPipeline.pipelineEpoch &&
                w4After.audioPipeline.pipelineEpoch == w4Before.audioPipeline.pipelineEpoch,
            "fifth W4 session must reuse exact victim slot without rebuilding shared pipelines");
    for (int index = 1; index < 4; ++index) {
        require(w4After.slots[index] == w4Before.slots[index],
                "three unrelated W4 slot bindings must remain identical");
    }
    const bool w4FocusInherited = waitUntil([&]() {
                const auto state = fourView.Snapshot();
                return state.audibleSessions.size() == 1 &&
                    state.audibleSessions.front() == w4Sessions[4];
            });
    if (!w4FocusInherited) {
        const auto state = fourView.Snapshot();
        const auto incoming = fourView.SessionSnapshot(w4Sessions[4]);
        std::cerr << "W4 focus diagnostic selected="
                  << (state.audioFocus == w4Sessions[4])
                  << " audibleCount=" << state.audibleSessions.size()
                  << " incomingAudible="
                  << (state.audibleSessions.size() == 1 &&
                      state.audibleSessions.front() == w4Sessions[4])
                  << " incomingAudioState="
                  << (incoming && incoming->audioBranch
                        ? static_cast<int>(incoming->audioBranch->state) : -1)
                  << " incomingAudioService="
                  << (incoming && incoming->audioBranch
                        ? incoming->audioBranch->serviceCount : 0)
                  << " incomingAudioQueued="
                  << (incoming && incoming->audioBranch
                        ? incoming->audioBranch->queuedBuffers : 0)
                  << " incomingAudioLastPts="
                  << (incoming && incoming->audioBranch
                        ? incoming->audioBranch->lastPipelinePtsNs : 0)
                  << '\n';
    }
    require(w4FocusInherited, "replacement must inherit victim focus without dual audibility");
    const auto w4Retention = fourView.TakeRetentionRequests();
    require(w4Retention.size() == 1 && w4Retention.front().session == w4Sessions[0],
            "W4 retention must name only displaced receiver session");
    const auto w4BranchBefore = fourView.SessionSnapshot(w4Sessions[1]);
    const auto w4UnrelatedBefore = fourView.SessionSnapshot(w4Sessions[2]);
    require(w4BranchBefore && w4BranchBefore->videoBranchHandle && w4UnrelatedBefore,
            "W4 branch recovery fixture must expose current branch fences");
    const auto enqueueW4Failure = [&fourView](RuntimeFailureNotification notification) {
        const auto current = fourView.Snapshot();
        notification.lifecycleGeneration = current.lifecycleGeneration;
        notification.presentationClockEpoch = current.videoPipeline.presentationClockEpoch;
        notification.pipelineEpoch = notification.branch
            ? notification.branch->pipelineEpoch
            : ClassifyPresentationFailure(notification.observation).scope ==
                    FailureScope::SharedAudio
                ? current.audioPipeline.pipelineEpoch : current.videoPipeline.pipelineEpoch;
        return fourView.EnqueueFailure(std::move(notification));
    };
    RuntimeFailureNotification w4BranchFailure;
    w4BranchFailure.observation = {FailureSource::BranchParser, MediaKind::Video, false,
                                   "w4-branch-parser"};
    w4BranchFailure.branch = w4BranchBefore->videoBranchHandle;
    require(enqueueW4Failure(w4BranchFailure) && fourView.WaitForRecoveryIdle() &&
                fourView.SessionSnapshot(w4Sessions[1])->videoBranchHandle->branchGeneration ==
                    w4BranchBefore->videoBranchHandle->branchGeneration + 1 &&
                fourView.SessionSnapshot(w4Sessions[2])->videoBranchHandle ==
                    w4UnrelatedBefore->videoBranchHandle,
            "W4 branch recovery must preserve unrelated branch generations");
    const auto w4RecoveryBefore = fourView.Snapshot();
    RuntimeFailureNotification w4SharedVideo;
    w4SharedVideo.observation = {FailureSource::VideoCompositor, MediaKind::Video,
                                 false, "w4-shared-video"};
    require(enqueueW4Failure(w4SharedVideo) && fourView.WaitForRecoveryIdle(),
            "W4 shared-video recovery must complete");
    const auto w4VideoRebound = fourView.Snapshot();
    require(w4VideoRebound.videoPipeline.pipelineEpoch ==
                w4RecoveryBefore.videoPipeline.pipelineEpoch + 1 &&
                w4VideoRebound.audioPipeline.pipelineEpoch ==
                    w4RecoveryBefore.audioPipeline.pipelineEpoch &&
                w4VideoRebound.videoPipeline.presentationClockEpoch ==
                    w4RecoveryBefore.videoPipeline.presentationClockEpoch &&
                w4VideoRebound.slots == w4RecoveryBefore.slots &&
                w4VideoRebound.videoPipeline.branchCount == 4,
            "W4 shared-video rebuild must reattach four current branches without clock change");
    RuntimeFailureNotification w4SharedAudio;
    w4SharedAudio.observation = {FailureSource::AudioMixer, MediaKind::Audio,
                                 false, "w4-shared-audio"};
    require(enqueueW4Failure(w4SharedAudio) && fourView.WaitForRecoveryIdle(),
            "W4 shared-audio recovery must complete");
    const auto w4AudioRebound = fourView.Snapshot();
    require(w4AudioRebound.audioPipeline.pipelineEpoch ==
                w4VideoRebound.audioPipeline.pipelineEpoch + 1 &&
                w4AudioRebound.videoPipeline.pipelineEpoch ==
                    w4VideoRebound.videoPipeline.pipelineEpoch &&
                w4AudioRebound.audioPipeline.branchCount == 4 &&
                w4AudioRebound.audibleSessions.size() <= 1,
            "W4 shared-audio rebuild must preserve video and SingleFocus");
    fourView.Stop();
}

void verifyW4FeederFairness()
{
    PresentationClockDomainWinGst clock;
    require(clock.Start(), "W4 feeder fixture must start one common clock");
    VideoPresentationPipeline video;
    VideoPipelineConfig videoConfig;
    videoConfig.outputMode = PresentationOutputMode::SyntheticTest;
    videoConfig.syntheticWidth = 64;
    videoConfig.syntheticHeight = 64;
    videoConfig.ingressBufferCapacity = 32;
    videoConfig.ingressByteCapacity = 8U * 1024U * 1024U;
    AudioPresentationPipeline audio;
    AudioPipelineConfig audioConfig;
    audioConfig.outputMode = PresentationOutputMode::SyntheticTest;
    audioConfig.ingressBufferCapacity = 32;
    audioConfig.ingressByteCapacity = 2U * 1024U * 1024U;
    require(video.Start(clock, videoConfig) && audio.Start(clock, audioConfig),
            "W4 feeder fixture must share one pipeline per media domain");
    std::vector<PresentationBranchHandle> videoBranches;
    std::vector<PresentationBranchHandle> audioBranches;
    for (int index = 0; index < 4; ++index) {
        const SessionKey session{"fair-w4-" + std::to_string(index), 1};
        auto videoBranch = video.PrepareSyntheticBranch(session, 1, index + 1).get();
        auto audioBranch = audio.PrepareSyntheticBranch(session, 1, index + 1).get();
        require(videoBranch.accepted && videoBranch.handle && audioBranch.accepted &&
                    audioBranch.handle && video.Prime(*videoBranch.handle).get() &&
                    audio.Prime(*audioBranch.handle).get(),
                "W4 feeder must prepare four eligible branches in both media domains");
        videoBranches.push_back(*videoBranch.handle);
        audioBranches.push_back(*audioBranch.handle);
    }
    for (int index = 0; index < 4; ++index) {
        const auto target = targetAt(clock.Snapshot(), 250'000'000ULL, 10'000'000ULL);
        require(video.Submit(videoBranches[index], videoSample(target)).status ==
                    IngressSubmitStatus::Submitted &&
                audio.Submit(audioBranches[index], audioSample(target)).status ==
                    IngressSubmitStatus::Submitted,
                "W4 feeder branches must receive a boundary sample before activation");
    }
    require(waitUntil([&]() {
                for (int index = 0; index < 4; ++index) {
                    const auto v = video.Branch(videoBranches[index]);
                    const auto a = audio.Branch(audioBranches[index]);
                    if (!v || !a || v->state != BranchLifecycleState::Ready ||
                        a->state != BranchLifecycleState::Ready) return false;
                }
                return true;
            }), "W4 feeder branches must become Ready before activation");
    for (int index = 0; index < 4; ++index) {
        require(video.Activate(videoBranches[index]).get() &&
                    audio.Activate(audioBranches[index]).get(),
                "W4 feeder branches must enter Active before sustained service");
    }
    for (int round = 0; round < 8; ++round) {
        for (int index = 0; index < 4; ++index) {
            const auto target = targetAt(clock.Snapshot(),
                250'000'000ULL + static_cast<std::uint64_t>(round) * 35'000'000ULL,
                10'000'000ULL);
            require(video.Submit(videoBranches[index], videoSample(target)).status ==
                        IngressSubmitStatus::Submitted &&
                    audio.Submit(audioBranches[index], audioSample(target)).status ==
                        IngressSubmitStatus::Submitted,
                    "four W4 branches must accept queued media in each feeder domain");
        }
    }
    const bool allServiced = waitUntil([&]() {
                for (int index = 0; index < 4; ++index) {
                    const auto v = video.Branch(videoBranches[index]);
                    const auto a = audio.Branch(audioBranches[index]);
                    if (!v || !a || v->serviceCount < 9 || a->serviceCount < 9) return false;
                }
                return true;
            });
    if (!allServiced) {
        for (int index = 0; index < 4; ++index) {
            const auto v = video.Branch(videoBranches[index]);
            const auto a = audio.Branch(audioBranches[index]);
            std::cerr << "W4 feeder " << index << " video="
                      << (v ? v->serviceCount : 0) << "/" << (v ? v->queuedBuffers : 0)
                      << " audio=" << (a ? a->serviceCount : 0) << "/"
                      << (a ? a->queuedBuffers : 0) << '\n';
        }
    }
    require(allServiced, "W4 video and audio feeder domains must service every queued branch");
    for (int index = 0; index < 4; ++index) {
        const auto v = video.Branch(videoBranches[index]);
        const auto a = audio.Branch(audioBranches[index]);
        require(v->lastServiceSequence > 0 && a->lastServiceSequence > 0 &&
                    v->maximumEligibleServiceGap <= 3 &&
                    a->maximumEligibleServiceGap <= 3,
                "continuously eligible W4 branches must wait at most three other services");
    }
    const auto blockedVideo = video.RebuildBranch(videoBranches[0]).get();
    const auto blockedAudio = audio.RebuildBranch(audioBranches[0]).get();
    require(blockedVideo.accepted && blockedVideo.handle && blockedAudio.accepted &&
                blockedAudio.handle,
            "W4 backpressure fixture must leave one branch priming while three stay active");
    videoBranches[0] = *blockedVideo.handle;
    audioBranches[0] = *blockedAudio.handle;
    bool videoWouldBlock = false;
    bool audioWouldBlock = false;
    for (int index = 0; index < 2048 && !(videoWouldBlock && audioWouldBlock); ++index) {
        const auto target = targetAt(clock.Snapshot(),
            600'000'000ULL + static_cast<std::uint64_t>(index) * 35'000'000ULL,
            10'000'000ULL);
        if (!videoWouldBlock) {
            videoWouldBlock = video.Submit(videoBranches[0], videoSample(target)).status ==
                IngressSubmitStatus::WouldBlock;
        }
        if (!audioWouldBlock) {
            audioWouldBlock = audio.Submit(audioBranches[0], audioSample(target)).status ==
                IngressSubmitStatus::WouldBlock;
        }
    }
    if (!videoWouldBlock || !audioWouldBlock) {
        const auto v = video.Branch(videoBranches[0]);
        const auto a = audio.Branch(audioBranches[0]);
        std::cerr << "W4 backpressure videoWouldBlock=" << videoWouldBlock
                  << " audioWouldBlock=" << audioWouldBlock << " video="
                  << (v ? v->serviceCount : 0) << "/" << (v ? v->queuedBuffers : 0)
                  << " audio=" << (a ? a->serviceCount : 0) << "/"
                  << (a ? a->queuedBuffers : 0) << '\n';
    }
    require(videoWouldBlock && audioWouldBlock &&
                video.Branch(videoBranches[0])->wouldBlockCount > 0 &&
                audio.Branch(audioBranches[0])->wouldBlockCount > 0,
            "one W4 branch must expose bounded WouldBlock in both media domains");
    std::vector<std::uint64_t> healthyVideoBefore;
    std::vector<std::uint64_t> healthyAudioBefore;
    for (int index = 1; index < 4; ++index) {
        healthyVideoBefore.push_back(video.Branch(videoBranches[index])->serviceCount);
        healthyAudioBefore.push_back(audio.Branch(audioBranches[index])->serviceCount);
        const auto target = targetAt(clock.Snapshot(),
            750'000'000ULL + static_cast<std::uint64_t>(index) * 35'000'000ULL,
            10'000'000ULL);
        require(video.Submit(videoBranches[index], videoSample(target)).status ==
                    IngressSubmitStatus::Submitted &&
                audio.Submit(audioBranches[index], audioSample(target)).status ==
                    IngressSubmitStatus::Submitted,
                "three healthy W4 branches must accept ingress beside a full branch");
    }
    require(waitUntil([&]() {
                for (int index = 1; index < 4; ++index) {
                    const auto v = video.Branch(videoBranches[index]);
                    const auto a = audio.Branch(audioBranches[index]);
                    if (!v || !a || v->serviceCount <= healthyVideoBefore[index - 1] ||
                        a->serviceCount <= healthyAudioBefore[index - 1]) return false;
                }
                return true;
            }), "a WouldBlocked W4 branch must not starve the other three in either feeder");
    audio.Stop();
    video.Stop();
    clock.Stop();
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    std::wstring runtimeRoot;
    if (argc >= 2 && argv[1] != nullptr) {
        runtimeRoot = argv[1];
    }

    RuntimeConfig config;
    if (!runtimeRoot.empty()) {
        const std::filesystem::path root(runtimeRoot);
        const auto registry =
            std::filesystem::temp_directory_path() /
            (L"nearcast-unified-foundation-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
             std::to_wstring(GetTickCount64()) + L".bin");
        config.runtimeBinDirectory = utf8((root / L"bin").wstring());
        config.pluginPath = utf8((root / L"lib" / L"gstreamer-1.0").wstring());
        config.pluginSystemPath = config.pluginPath;
        config.pluginScanner =
            utf8((root / L"libexec" / L"gstreamer-1.0" / L"gst-plugin-scanner.exe").wstring());
        config.registryPath = utf8(registry.wstring());
    }

    if (!ConfigureGStreamerRuntime(config)) {
        const auto& report = LastGStreamerProbe();
        if (report.state == RuntimeState::BuildDisabled) {
            verifyUnavailableBuild();
            std::cout << "Unified Windows execution foundation unavailable profile "
                         "passed\n";
            return 0;
        }
        std::cerr << "runtime initialization failed: " << report.failureReason << '\n';
        return 1;
    }

    verifyExecutionFoundation();
    verifyW4FeederFairness();
    std::cout << "Unified Windows execution foundation tests passed\n";
    return 0;
}
