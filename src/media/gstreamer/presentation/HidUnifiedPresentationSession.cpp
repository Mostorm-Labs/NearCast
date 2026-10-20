#include "media/gstreamer/presentation/HidUnifiedPresentationSession.h"

#include "media/gstreamer/HidGstSplitPolicy.h"
#include "media/gstreamer/GStreamerAudioCaps.h"
#include "media/gstreamer/presentation/AudioPresentationPipeline.h"
#include "media/gstreamer/presentation/PresentationClockDomainWinGst.h"
#include "media/gstreamer/presentation/PresentationWinGstCapabilities.h"
#include "media/gstreamer/presentation/VideoPresentationPipeline.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <limits>
#include <string>
#include <mutex>
#include <utility>

namespace nearcast::media::gstreamer::presentation {
namespace {

using nearcast::media::EncodedMediaChunk;
using nearcast::media::EncodedMediaChunkFlag;
using nearcast::media::EncodedMediaDescriptor;
using nearcast::media::EncodedMediaKind;
using nearcast::presentation::MapStatus;
using nearcast::presentation::MediaKind;
using nearcast::presentation::PresentationClockSnapshot;
using nearcast::presentation::RecoveredMediaTime;
using nearcast::presentation::SessionKey;
using nearcast::presentation::TrackKey;

std::string canonicalProfile(std::string_view value)
{
    std::string result;
    result.reserve(value.size());
    for (const unsigned char character : value) {
        if (character == '-' || character == '_' || std::isspace(character)) {
            continue;
        }
        result.push_back(static_cast<char>(std::tolower(character)));
    }
    return result;
}

std::uint64_t sourceTimeNs(std::uint64_t sourceTimestampUs)
{
    constexpr auto scale = std::uint64_t{1000};
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    return sourceTimestampUs > maximum / scale ? maximum : sourceTimestampUs * scale;
}

std::uint64_t videoDurationNs(const EncodedMediaDescriptor& descriptor)
{
    return std::uint64_t{1'000'000'000} /
        std::max<std::uint32_t>(1, descriptor.frameRate == 0 ? 30 : descriptor.frameRate);
}

std::uint64_t audioSamples(const EncodedMediaDescriptor& descriptor,
                           const EncodedMediaChunk& chunk)
{
    const auto transport = nearcast::media::CanonicalVideoContractToken(
        descriptor.transportFormat);
    std::optional<std::uint64_t> parsed;
    if (transport.empty() || transport == "adts") {
        parsed = nearcast::media::gstreamer::hidGstAdtsSamplesInChunk(
            chunk.data.data(), chunk.data.size());
    } else if (transport == "loas" || transport == "latm") {
        parsed = nearcast::media::gstreamer::hidGstLoasSamplesInChunk(
            chunk.data.data(), chunk.data.size());
    }
    return parsed.value_or(nearcast::media::gstreamer::kHidGstAacSamplesPerRawBlock);
}

HidUnifiedRecoveryDirective recoveryDirective(
    nearcast::media::gstreamer::HidGstAudioRecoveryAction action)
{
    using Action = nearcast::media::gstreamer::HidGstAudioRecoveryAction;
    switch (action) {
    case Action::ContinuePll:
        return HidUnifiedRecoveryDirective::None;
    case Action::NewSegment:
        return HidUnifiedRecoveryDirective::NewSegment;
    case Action::FlushSegment:
        return HidUnifiedRecoveryDirective::FlushSegment;
    case Action::ResetBranch:
        return HidUnifiedRecoveryDirective::ResetBranch;
    }
    return HidUnifiedRecoveryDirective::None;
}

} // namespace

const char* PresentationExecutionProfileName(PresentationExecutionProfile profile) noexcept
{
    return profile == PresentationExecutionProfile::UnifiedPresentation
        ? "UnifiedPresentation"
        : "LegacySplitSingleSession";
}

std::optional<PresentationExecutionProfile>
ParsePresentationExecutionProfile(std::string_view value)
{
    const auto token = canonicalProfile(value);
    if (token.empty() || token == "legacy" || token == "legacysplit" ||
        token == "legacyhidsplit" || token == "legacysplitsinglesession") {
        return PresentationExecutionProfile::LegacySplitSingleSession;
    }
    if (token == "unified" || token == "unifiedpresentation") {
        return PresentationExecutionProfile::UnifiedPresentation;
    }
    return std::nullopt;
}

struct HidUnifiedSessionModel::TrackState
{
    EncodedMediaDescriptor descriptor;
    TrackKey track;
    bool open = false;
    bool mapperOpen = false;
    bool awaitingSafeKeyFrame = false;
    bool timelinePreviouslyOpened = false;
    bool pendingDiscontinuity = false;
    nearcast::media::gstreamer::HidGstAudioClockDiscipline audioClock;
};

struct HidUnifiedSessionModel::Impl
{
    bool open = false;
    SessionKey session;
    PresentationExecutionProfile profile =
        PresentationExecutionProfile::LegacySplitSingleSession;
    std::uint32_t presentationLeadMs = 300;
    std::unique_ptr<nearcast::media::gstreamer::HidGstSessionClock> sessionClock;
    std::unique_ptr<nearcast::presentation::SessionTimeMapper> mapper;
    TrackState video;
    TrackState audio;
    std::uint64_t clockRenewalGeneration = 0;
    std::optional<std::uint64_t> recoveredSourceAnchor;
    std::uint64_t recoveredTargetAnchor = 0;

    TrackState& track(EncodedMediaKind kind)
    {
        return kind == EncodedMediaKind::Audio ? audio : video;
    }

    const TrackState& track(EncodedMediaKind kind) const
    {
        return kind == EncodedMediaKind::Audio ? audio : video;
    }

    void resetTracks()
    {
        video = {};
        audio = {};
    }
};

HidUnifiedSessionModel::HidUnifiedSessionModel() : impl_(std::make_unique<Impl>()) {}
HidUnifiedSessionModel::~HidUnifiedSessionModel() = default;

bool HidUnifiedSessionModel::Begin(const SessionKey& session,
                                   PresentationExecutionProfile profile,
                                   std::uint32_t presentationLeadMs)
{
    if (session.id.empty() || session.generation == 0) {
        return false;
    }
    if (impl_->open) {
        if (impl_->session == session) {
            return impl_->profile == profile;
        }
        End(impl_->session.generation);
    }
    impl_->open = true;
    impl_->session = session;
    impl_->profile = profile;
    impl_->presentationLeadMs = presentationLeadMs;
    impl_->sessionClock =
        std::make_unique<nearcast::media::gstreamer::HidGstSessionClock>(
            presentationLeadMs);
    impl_->sessionClock->reset(presentationLeadMs, session.generation);
    impl_->mapper = std::make_unique<nearcast::presentation::SessionTimeMapper>(session);
    impl_->resetTracks();
    impl_->clockRenewalGeneration = 0;
    impl_->recoveredSourceAnchor.reset();
    return true;
}

void HidUnifiedSessionModel::BeginBranchRecovery(EncodedMediaKind kind)
{
    auto& state = impl_->track(kind);
    if (!impl_->open || !state.open) {
        return;
    }
    if (kind == EncodedMediaKind::Video) {
        state.awaitingSafeKeyFrame = true;
    }
}

bool HidUnifiedSessionModel::RenewPresentationClock(
    const PresentationClockSnapshot& oldClock,
    const PresentationClockSnapshot& newClock)
{
    if (!impl_->open || !impl_->mapper ||
        !impl_->mapper->RenewPresentationClock(oldClock, newClock)) {
        return false;
    }
    ++impl_->clockRenewalGeneration;
    impl_->recoveredSourceAnchor.reset();
    if (impl_->video.open) impl_->video.awaitingSafeKeyFrame = true;
    return true;
}

void HidUnifiedSessionModel::End(std::uint64_t expectedSessionGeneration)
{
    if (!impl_->open || impl_->session.generation != expectedSessionGeneration) {
        return;
    }
    if (impl_->mapper) {
        impl_->mapper->Close(expectedSessionGeneration);
    }
    impl_->resetTracks();
    impl_->mapper.reset();
    impl_->sessionClock.reset();
    impl_->session = {};
    impl_->profile = PresentationExecutionProfile::LegacySplitSingleSession;
    impl_->open = false;
}

bool HidUnifiedSessionModel::OpenTrack(const EncodedMediaDescriptor& descriptor)
{
    if (!impl_->open || impl_->profile != PresentationExecutionProfile::UnifiedPresentation ||
        descriptor.key.sessionId != impl_->session.id || descriptor.key.streamId == 0 ||
        descriptor.key.generation == 0) {
        return false;
    }
    if (descriptor.kind == EncodedMediaKind::Video) {
        if (!nearcast::media::ResolveVideoStreamContract(descriptor).has_value()) {
            return false;
        }
    } else if (!nearcast::media::gstreamer::ResolveAudioInputCaps(descriptor)) {
        return false;
    }

    auto& state = impl_->track(descriptor.kind);
    if (state.open && descriptor.key.generation <= state.descriptor.key.generation) {
        return state.descriptor.key.streamId == descriptor.key.streamId &&
            state.descriptor.key.generation == descriptor.key.generation;
    }
    const bool previousTimeline = state.timelinePreviouslyOpened;
    state = {};
    state.timelinePreviouslyOpened = previousTimeline;
    state.pendingDiscontinuity = previousTimeline;
    state.descriptor = descriptor;
    state.track.session = impl_->session;
    state.track.id =
        std::string(descriptor.kind == EncodedMediaKind::Audio ? "audio:" : "video:") +
        std::to_string(descriptor.key.streamId);
    state.track.generation = descriptor.key.generation;
    state.open = true;
    state.awaitingSafeKeyFrame = descriptor.kind == EncodedMediaKind::Video;
    if (descriptor.kind == EncodedMediaKind::Audio) {
        state.audioClock.open(descriptor.sampleRate == 0 ? 48000 : descriptor.sampleRate);
    }
    return true;
}

bool HidUnifiedSessionModel::CloseTrack(EncodedMediaKind kind,
                                        const nearcast::media::EncodedStreamKey& key)
{
    auto& state = impl_->track(kind);
    if (!impl_->open || !state.open || state.descriptor.key.sessionId != key.sessionId ||
        state.descriptor.key.streamId != key.streamId ||
        state.descriptor.key.generation != key.generation) {
        return false;
    }
    const bool previousTimeline = state.timelinePreviouslyOpened;
    state = {};
    state.timelinePreviouslyOpened = previousTimeline;
    return true;
}

HidUnifiedRouteResult HidUnifiedSessionModel::Route(
    EncodedMediaKind kind,
    const EncodedMediaChunk& chunk,
    const PresentationClockSnapshot& clock,
    std::uint64_t arrivalNs,
    std::uint64_t queueAgeMs)
{
    HidUnifiedRouteResult result;
    if (!impl_->open) {
        result.status = HidUnifiedRouteStatus::SessionNotOpen;
        return result;
    }
    if (impl_->profile != PresentationExecutionProfile::UnifiedPresentation) {
        result.status = HidUnifiedRouteStatus::ProfileMismatch;
        return result;
    }
    if (chunk.key.sessionId != impl_->session.id) {
        result.status = HidUnifiedRouteStatus::StaleSession;
        return result;
    }
    auto& state = impl_->track(kind);
    if (!state.open) {
        result.status = HidUnifiedRouteStatus::TrackNotOpen;
        return result;
    }
    if (state.descriptor.key.streamId != chunk.key.streamId ||
        state.descriptor.key.generation != chunk.key.generation) {
        result.status = HidUnifiedRouteStatus::StaleTrack;
        return result;
    }
    const bool recoveredSession = state.descriptor.timingBasis == nearcast::media::MediaTimingBasis::RecoveredSessionTime;
    if (recoveredSession || state.descriptor.timingBasis == nearcast::media::MediaTimingBasis::RecoveredLocalNtp) {
        if (!chunk.recoveredTimestampValid || !clock.presentationClockEpoch || !clock.nowClockTimeNs)
            return result;
        if (recoveredSession && !chunk.recoveredPlayoutAgeValid) return result;
        state.pendingDiscontinuity = state.pendingDiscontinuity ||
            nearcast::media::hasFlag(chunk.flags, EncodedMediaChunkFlag::Discontinuity);
        if (kind == EncodedMediaKind::Video) {
            if (state.pendingDiscontinuity) state.awaitingSafeKeyFrame = true;
            if (state.awaitingSafeKeyFrame && !nearcast::media::hasFlag(chunk.flags, EncodedMediaChunkFlag::KeyFrame)) {
                result.status = HidUnifiedRouteStatus::AwaitingSafeKeyFrame; return result;
            }
            state.awaitingSafeKeyFrame = false;
        }
        const auto lead = std::uint64_t{impl_->presentationLeadMs} * 1'000'000;
        const auto maximum = std::numeric_limits<std::uint64_t>::max();
        if (clock.nowClockTimeNs > maximum - lead) return result;
        // The WebRTC helper has already spent part of this playout budget in
        // jitter/RTCP recovery. Only durations cross clock domains here; its
        // running-time stamp is never treated as the product clock or NTP.
        const auto remainingLead = recoveredSession
            ? lead - std::min(lead, chunk.recoveredPlayoutAgeNs) : lead;
        const auto live = clock.nowClockTimeNs + remainingLead;
        if (!impl_->recoveredSourceAnchor) {
            impl_->recoveredSourceAnchor = chunk.recoveredTimestampNs;
            impl_->recoveredTargetAnchor = live;
        }
        std::uint64_t initial = live;
        if (chunk.recoveredTimestampNs >= *impl_->recoveredSourceAnchor) {
            const auto delta = chunk.recoveredTimestampNs - *impl_->recoveredSourceAnchor;
            if (delta <= maximum - impl_->recoveredTargetAnchor) initial = impl_->recoveredTargetAnchor + delta;
        } else {
            const auto delta = *impl_->recoveredSourceAnchor - chunk.recoveredTimestampNs;
            if (delta < impl_->recoveredTargetAnchor) initial = impl_->recoveredTargetAnchor - delta;
        }
        const auto domain = "recovered:" + impl_->session.id;
        if (!state.mapperOpen) {
            state.mapperOpen = impl_->mapper->OpenTrack(state.track, domain, state.descriptor.key.generation,
                chunk.recoveredTimestampNs, initial, clock);
            if (!state.mapperOpen) return result;
        }
        RecoveredMediaTime media{impl_->session, state.track, domain, state.descriptor.key.generation,
            chunk.recoveredTimestampNs, 0, state.pendingDiscontinuity};
        if (kind == EncodedMediaKind::Video) media.durationNs = videoDurationNs(state.descriptor);
        else {
            auto samples = std::uint64_t{state.descriptor.samplesPerFrame};
            if (state.descriptor.codec == "pcm") samples = chunk.data.size() /
                (2U * std::max(1U, state.descriptor.channels));
            if (!samples) samples = audioSamples(state.descriptor, chunk);
            media.durationNs = samples * std::uint64_t{1'000'000'000} / std::max(1U, state.descriptor.sampleRate);
        }
        auto mapped = impl_->mapper->Map(media, clock);
        const bool expired = mapped.target && mapped.target->targetClockTimeNs < clock.nowClockTimeNs;
        const bool outsideLiveWindow = mapped.target && mapped.target->targetClockTimeNs > live &&
            mapped.target->targetClockTimeNs - live > lead;
        if (state.pendingDiscontinuity || expired || outsideLiveWindow || mapped.status == MapStatus::NeedsNewSegment) {
            media.discontinuity = true;
            mapped = impl_->mapper->Reanchor(media, clock, live);
            result.recovery = HidUnifiedRecoveryDirective::NewSegment;
        }
        if (mapped.status != MapStatus::Mapped || !mapped.target) return result;
        result.status = HidUnifiedRouteStatus::Routed; result.target = mapped.target;
        state.pendingDiscontinuity = false; state.timelinePreviouslyOpened = true;
        return result;
    }
    if (!chunk.sourceTimestampValid || clock.presentationClockEpoch == 0 ||
        clock.nowClockTimeNs == 0 || !impl_->sessionClock || !impl_->mapper) {
        result.status = HidUnifiedRouteStatus::Rejected;
        return result;
    }

    if (nearcast::media::hasFlag(chunk.flags, EncodedMediaChunkFlag::Discontinuity)) {
        state.pendingDiscontinuity = true;
    }
    const bool discontinuity = state.pendingDiscontinuity;
    if (kind == EncodedMediaKind::Video) {
        if (discontinuity) {
            state.awaitingSafeKeyFrame = true;
        }
        if (state.awaitingSafeKeyFrame && !nearcast::media::hasFlag(
                chunk.flags, EncodedMediaChunkFlag::KeyFrame)) {
            result.status = HidUnifiedRouteStatus::AwaitingSafeKeyFrame;
            return result;
        }
        state.awaitingSafeKeyFrame = false;
    }

    // A new/restarted track owns a fresh source origin. Reanchor only that
    // track; the common pipeline clock/base and other track's mapper stay put.
    // Keep this pending across unsafe delta frames until the first usable AU.
    const auto absoluteTarget = discontinuity
        ? impl_->sessionClock->currentTargetNs(clock.nowClockTimeNs)
        : impl_->sessionClock->absoluteTargetNs(
              chunk.sourceTimestampUs, clock.nowClockTimeNs, impl_->session.generation);
    if (absoluteTarget == nearcast::media::gstreamer::HidGstSessionClock::kNoTime) {
        result.status = HidUnifiedRouteStatus::StaleSession;
        return result;
    }
    if (discontinuity) {
        // Publish the new source-origin seed for tracks that have not opened
        // a mapper yet. Already-open track mappers keep their independent phase.
        impl_->sessionClock->setAnchor(
            chunk.sourceTimestampUs, absoluteTarget, impl_->session.generation);
    }
    if (!state.mapperOpen) {
        state.mapperOpen = impl_->mapper->OpenTrack(
            state.track,
            "hid:" + impl_->session.id,
            state.descriptor.key.generation,
            sourceTimeNs(chunk.sourceTimestampUs),
            absoluteTarget,
            clock);
        if (!state.mapperOpen) {
            result.status = HidUnifiedRouteStatus::Rejected;
            return result;
        }
    }

    RecoveredMediaTime media;
    media.session = impl_->session;
    media.track = state.track;
    media.syncDomainId = "hid:" + impl_->session.id;
    media.mediaSegmentId = state.descriptor.key.generation;
    media.mediaTimeNs = sourceTimeNs(chunk.sourceTimestampUs);
    media.durationNs = kind == EncodedMediaKind::Video
        ? videoDurationNs(state.descriptor)
        : std::uint64_t{0};
    media.discontinuity = discontinuity;

    auto mapped = discontinuity
        ? impl_->mapper->Reanchor(media, clock, absoluteTarget)
        : impl_->mapper->Map(media, clock);
    if (mapped.status != MapStatus::Mapped || !mapped.target) {
        result.status = mapped.status == MapStatus::Stale
            ? HidUnifiedRouteStatus::StaleTrack
            : HidUnifiedRouteStatus::Rejected;
        return result;
    }

    if (kind == EncodedMediaKind::Audio) {
        const auto samples = audioSamples(state.descriptor, chunk);
        const auto rate = state.descriptor.sampleRate == 0
            ? 48000U
            : state.descriptor.sampleRate;
        nearcast::media::gstreamer::HidGstAudioClockObservation observation;
        observation.seqId = chunk.seqId;
        observation.cursorUs = chunk.sourceTimestampUs;
        observation.samples = samples;
        observation.arrivalNs = arrivalNs;
        observation.deviceTargetNs = mapped.target->targetClockTimeNs;
        observation.liveTargetNs = impl_->sessionClock->currentTargetNs(clock.nowClockTimeNs);
        observation.clockNowNs = clock.nowClockTimeNs;
        observation.playoutDelayMs = impl_->presentationLeadMs;
        observation.resumeTargetNs =
            nearcast::media::gstreamer::hidGstAudioResumeTargetNs(
                clock.nowClockTimeNs,
                0,
                samples * std::uint64_t{1'000'000'000} / std::max<std::uint32_t>(1, rate),
                impl_->presentationLeadMs);
        observation.queueAgeMs = queueAgeMs;
        observation.sampleRate = rate;
        observation.explicitDiscontinuity = discontinuity;
        const auto decision = state.audioClock.observe(observation);
        if (!decision.accepted) {
            result.status = HidUnifiedRouteStatus::StaleTrack;
            return result;
        }
        mapped.target->targetClockTimeNs = decision.ptsNs;
        mapped.target->durationNs = decision.durationNs;
        mapped.target->discontinuity = decision.discontinuity;
        result.recovery = recoveryDirective(decision.recoveryAction);
    }

    result.status = HidUnifiedRouteStatus::Routed;
    result.target = std::move(mapped.target);
    state.timelinePreviouslyOpened = true;
    state.pendingDiscontinuity = false;
    return result;
}

HidUnifiedSessionSnapshot HidUnifiedSessionModel::Snapshot() const
{
    HidUnifiedSessionSnapshot result;
    result.open = impl_->open;
    result.session = impl_->session;
    result.profile = impl_->profile;
    result.videoTrackOpen = impl_->video.open;
    result.audioTrackOpen = impl_->audio.open;
    result.videoTrackGeneration = impl_->video.open
        ? impl_->video.descriptor.key.generation
        : 0;
    result.audioTrackGeneration = impl_->audio.open
        ? impl_->audio.descriptor.key.generation
        : 0;
    result.awaitingSafeVideoKeyFrame = impl_->video.awaitingSafeKeyFrame;
    result.clockRenewalGeneration = impl_->clockRenewalGeneration;
    return result;
}

struct HidUnifiedPresentationSession::RuntimeImpl
{
    mutable std::mutex mutex;
    bool started = false;
    SessionKey session;
    HidUnifiedPresentationOptions options;
    HidUnifiedSessionModel model;
    std::unique_ptr<PresentationClockDomainWinGst> clock;
    std::unique_ptr<VideoPresentationPipeline> video;
    std::unique_ptr<AudioPresentationPipeline> audio;
    std::optional<PresentationBranchHandle> videoHandle;
    std::optional<PresentationBranchHandle> audioHandle;
    std::optional<EncodedMediaDescriptor> videoDescriptor;
    std::optional<EncodedMediaDescriptor> audioDescriptor;
    std::uint64_t submittedVideo = 0;
    std::uint64_t submittedAudio = 0;
    std::uint64_t rejected = 0;

    std::optional<PresentationBranchHandle>& handle(EncodedMediaKind kind)
    {
        return kind == EncodedMediaKind::Audio ? audioHandle : videoHandle;
    }

    std::optional<EncodedMediaDescriptor>& descriptor(EncodedMediaKind kind)
    {
        return kind == EncodedMediaKind::Audio ? audioDescriptor : videoDescriptor;
    }

    void stopLocked()
    {
        if (videoHandle && video) video->Detach(*videoHandle).get();
        if (audioHandle && audio) audio->Detach(*audioHandle).get();
        videoHandle.reset();
        audioHandle.reset();
        videoDescriptor.reset();
        audioDescriptor.reset();
        if (audio) audio->Stop();
        if (video) video->Stop();
        if (clock) clock->Stop();
        if (session.generation != 0) model.End(session.generation);
        audio.reset();
        video.reset();
        clock.reset();
        session = {};
        started = false;
    }

    bool prepareLocked(const EncodedMediaDescriptor& value)
    {
        BranchCommandResult prepared;
        if (value.kind == EncodedMediaKind::Video) {
            if (!video) return false;
            prepared = video->PrepareEncodedBranch(session, value, 1).get();
        } else {
            if (!audio) return false;
            prepared = audio->PrepareEncodedBranch(session, value, 1).get();
        }
        if (!prepared.accepted || !prepared.handle) return false;
        const bool primed = value.kind == EncodedMediaKind::Video
            ? video->Prime(*prepared.handle).get()
            : audio->Prime(*prepared.handle).get();
        if (!primed) {
            if (value.kind == EncodedMediaKind::Video)
                video->Detach(*prepared.handle).get();
            else
                audio->Detach(*prepared.handle).get();
            return false;
        }
        handle(value.kind) = *prepared.handle;
        descriptor(value.kind) = value;
        return true;
    }

    bool rebuildLocked(EncodedMediaKind kind)
    {
        auto& currentHandle = handle(kind);
        auto& currentDescriptor = descriptor(kind);
        if (!currentHandle || !currentDescriptor) return false;
        // prepareLocked() publishes the replacement descriptor back into this
        // optional.  Keep an owning copy across Detach/reset so recovery never
        // passes an aliased value to optional::operator=.
        const auto descriptorCopy = *currentDescriptor;
        if (kind == EncodedMediaKind::Video)
            video->Detach(*currentHandle).get();
        else
            audio->Detach(*currentHandle).get();
        currentHandle.reset();
        currentDescriptor.reset();
        return prepareLocked(descriptorCopy);
    }
};

HidUnifiedPresentationSession::HidUnifiedPresentationSession()
    : runtime_(std::make_unique<RuntimeImpl>())
{
}

HidUnifiedPresentationSession::~HidUnifiedPresentationSession()
{
    Stop();
}

bool HidUnifiedPresentationSession::Start(
    const SessionKey& session,
    const HidUnifiedPresentationOptions& options)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    runtime_->stopLocked();
    if (session.id.empty() || session.generation == 0 ||
        (!options.enableVideo && !options.enableAudio)) {
        return false;
    }
    const auto capabilities = ProbeUnifiedPresentationCapabilities();
    if (!capabilities.unifiedPresentationAvailable) {
        return false;
    }
    runtime_->clock = std::make_unique<PresentationClockDomainWinGst>();
    if (!runtime_->clock->Start()) {
        runtime_->stopLocked();
        return false;
    }
    runtime_->session = session;
    runtime_->options = options;
    if (!runtime_->model.Begin(session, PresentationExecutionProfile::UnifiedPresentation,
                               options.presentationLeadMs)) {
        runtime_->stopLocked();
        return false;
    }
    if (options.enableVideo) {
        runtime_->video = std::make_unique<VideoPresentationPipeline>();
        VideoPipelineConfig config;
        config.outputMode = options.outputMode;
        config.presentationWidth = options.presentationSurfaceWidth;
        config.presentationHeight = options.presentationSurfaceHeight;
        config.ingressBufferCapacity = options.videoBufferCapacity;
        config.ingressByteCapacity = options.videoByteCapacity;
        if (!runtime_->video->Start(*runtime_->clock, config)) {
            runtime_->stopLocked();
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
            runtime_->stopLocked();
            return false;
        }
    }
    runtime_->started = true;
    return true;
}

void HidUnifiedPresentationSession::Stop()
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    runtime_->stopLocked();
}

bool HidUnifiedPresentationSession::OpenStream(const EncodedMediaDescriptor& descriptor)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (!runtime_->started || descriptor.key.sessionId != runtime_->session.id) return false;
    auto& previousHandle = runtime_->handle(descriptor.kind);
    auto& previousDescriptor = runtime_->descriptor(descriptor.kind);
    if (previousHandle && previousDescriptor &&
        previousDescriptor->key.streamId == descriptor.key.streamId &&
        previousDescriptor->key.generation == descriptor.key.generation) {
        return true;
    }
    if (previousHandle && previousDescriptor) {
        if (descriptor.kind == EncodedMediaKind::Video)
            runtime_->video->Detach(*previousHandle).get();
        else
            runtime_->audio->Detach(*previousHandle).get();
        runtime_->model.CloseTrack(descriptor.kind, previousDescriptor->key);
        previousHandle.reset();
        previousDescriptor.reset();
    }
    if (!runtime_->model.OpenTrack(descriptor)) return false;
    if (!runtime_->prepareLocked(descriptor)) {
        runtime_->model.CloseTrack(descriptor.kind, descriptor.key);
        return false;
    }
    return true;
}

bool HidUnifiedPresentationSession::CloseStream(
    EncodedMediaKind kind,
    const nearcast::media::EncodedStreamKey& key)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    auto& currentHandle = runtime_->handle(kind);
    auto& currentDescriptor = runtime_->descriptor(kind);
    if (!runtime_->started || !currentHandle || !currentDescriptor ||
        currentDescriptor->key.sessionId != key.sessionId ||
        currentDescriptor->key.streamId != key.streamId ||
        currentDescriptor->key.generation != key.generation) {
        return false;
    }
    const bool detached = kind == EncodedMediaKind::Video
        ? runtime_->video->Detach(*currentHandle).get()
        : runtime_->audio->Detach(*currentHandle).get();
    if (!detached) return false;
    currentHandle.reset();
    currentDescriptor.reset();
    return runtime_->model.CloseTrack(kind, key);
}

HidUnifiedRouteStatus HidUnifiedPresentationSession::Submit(
    EncodedMediaKind kind,
    const EncodedMediaChunk& chunk,
    std::uint64_t arrivalNs,
    std::uint64_t queueAgeMs)
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (!runtime_->started || !runtime_->clock) {
        return HidUnifiedRouteStatus::SessionNotOpen;
    }
    if (arrivalNs == 0) {
        arrivalNs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    const auto clockSnapshot = runtime_->clock->Snapshot();
    const nearcast::presentation::PresentationClockSnapshot clock{
        clockSnapshot.presentationClockEpoch,
        clockSnapshot.nowClockTimeNs,
    };
    auto routed = runtime_->model.Route(kind, chunk, clock, arrivalNs, queueAgeMs);
    if (routed.status != HidUnifiedRouteStatus::Routed || !routed.target) {
        if (routed.status != HidUnifiedRouteStatus::AwaitingSafeKeyFrame)
            ++runtime_->rejected;
        return routed.status;
    }
    auto& currentHandle = runtime_->handle(kind);
    if (!currentHandle) {
        ++runtime_->rejected;
        return HidUnifiedRouteStatus::TrackNotOpen;
    }
    if (routed.recovery == HidUnifiedRecoveryDirective::ResetBranch &&
        !runtime_->rebuildLocked(kind)) {
        ++runtime_->rejected;
        return HidUnifiedRouteStatus::Rejected;
    }
    auto& handle = runtime_->handle(kind);
    auto branch = kind == EncodedMediaKind::Video
        ? runtime_->video->Branch(*handle)
        : runtime_->audio->Branch(*handle);
    if (branch && branch->state == BranchLifecycleState::Ready) {
        const bool activated = kind == EncodedMediaKind::Video
            ? runtime_->video->Activate(*handle).get()
            : runtime_->audio->Activate(*handle).get();
        if (!activated) {
            ++runtime_->rejected;
            return HidUnifiedRouteStatus::Rejected;
        }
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
        ? runtime_->video->Submit(*handle, std::move(sample))
        : runtime_->audio->Submit(*handle, std::move(sample));
    if (submitted.status == IngressSubmitStatus::Submitted) {
        if (kind == EncodedMediaKind::Video)
            ++runtime_->submittedVideo;
        else
            ++runtime_->submittedAudio;
        return HidUnifiedRouteStatus::Routed;
    }
    ++runtime_->rejected;
    return submitted.status == IngressSubmitStatus::Stale
        ? HidUnifiedRouteStatus::StaleTrack
        : HidUnifiedRouteStatus::Rejected;
}

HidUnifiedPresentationSnapshot HidUnifiedPresentationSession::Snapshot() const
{
    std::lock_guard<std::mutex> lock(runtime_->mutex);
    HidUnifiedPresentationSnapshot result;
    result.started = runtime_->started;
    result.model = runtime_->model.Snapshot();
    if (runtime_->video) result.videoPipeline = runtime_->video->Snapshot();
    if (runtime_->audio) result.audioPipeline = runtime_->audio->Snapshot();
    result.submittedVideo = runtime_->submittedVideo;
    result.submittedAudio = runtime_->submittedAudio;
    result.rejected = runtime_->rejected;
    return result;
}

} // namespace nearcast::media::gstreamer::presentation
