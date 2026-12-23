#pragma once

#include "media/EncodedMedia.h"
#include "media/gstreamer/HidGstAudioClockDiscipline.h"
#include "media/gstreamer/HidGstSessionClock.h"
#include "presentation/HidCapacityOneSessionCoordinator.h"
#include "presentation/PresentationTypes.h"
#include "presentation/PresentationCanvasLimits.h"
#include "presentation/PresentationLayoutEngine.h"
#include "presentation/MeetingPresentationPolicy.h"
#include "presentation/AudioPolicyEngine.h"
#include "presentation/PresentationControl.h"
#include "presentation/SessionTimeMapper.h"
#include "media/gstreamer/presentation/PresentationWinGstTypes.h"
#include "media/gstreamer/presentation/PresentationRecoverySupervisor.h"

#include <cstdint>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nearcast::media::gstreamer::presentation {

enum class PresentationExecutionProfile
{
    LegacySplitSingleSession,
    UnifiedPresentation,
};

const char* PresentationExecutionProfileName(PresentationExecutionProfile profile) noexcept;
std::optional<PresentationExecutionProfile>
ParsePresentationExecutionProfile(std::string_view value);

enum class PresentationCanvasMode { Adaptive, Fixed };

enum class HidUnifiedRouteStatus
{
    Routed,
    AwaitingSafeKeyFrame,
    SessionNotOpen,
    ProfileMismatch,
    StaleSession,
    TrackNotOpen,
    StaleTrack,
    Rejected,
};

enum class HidUnifiedRecoveryDirective
{
    None,
    NewSegment,
    FlushSegment,
    ResetBranch,
};

struct HidUnifiedRouteResult
{
    HidUnifiedRouteStatus status = HidUnifiedRouteStatus::Rejected;
    HidUnifiedRecoveryDirective recovery = HidUnifiedRecoveryDirective::None;
    std::optional<nearcast::presentation::PresentationClockTarget> target;
};

struct HidUnifiedSubmissionTiming
{
    std::uint64_t runtimeLockWaitNs = 0;
    std::uint64_t clockNowNs = 0;
    std::uint64_t pipelineBaseTimeNs = 0;
    std::optional<nearcast::presentation::PresentationClockTarget> target;
    HidUnifiedRecoveryDirective recovery = HidUnifiedRecoveryDirective::None;
    std::string ingressDetail;
    std::optional<BranchSnapshot> branch;
    std::optional<ProductPipelineSnapshot> pipeline;
};

struct HidUnifiedSessionSnapshot
{
    bool open = false;
    nearcast::presentation::SessionKey session;
    PresentationExecutionProfile profile =
        PresentationExecutionProfile::LegacySplitSingleSession;
    bool videoTrackOpen = false;
    bool audioTrackOpen = false;
    std::uint64_t videoTrackGeneration = 0;
    std::uint64_t audioTrackGeneration = 0;
    bool awaitingSafeVideoKeyFrame = false;
    std::uint64_t clockRenewalGeneration = 0;
};

// Protocol-neutral product projection for one HID logical session. Axent
// remains the physical device/session owner; this model consumes only the
// NearCast encoded-media contract and publishes absolute presentation targets.
class HidUnifiedSessionModel
{
  public:
    HidUnifiedSessionModel();
    ~HidUnifiedSessionModel();
    HidUnifiedSessionModel(const HidUnifiedSessionModel&) = delete;
    HidUnifiedSessionModel& operator=(const HidUnifiedSessionModel&) = delete;

    bool Begin(const nearcast::presentation::SessionKey& session,
               PresentationExecutionProfile profile,
               std::uint32_t presentationLeadMs);
    void End(std::uint64_t expectedSessionGeneration);

    bool OpenTrack(const nearcast::media::EncodedMediaDescriptor& descriptor);
    bool CloseTrack(nearcast::media::EncodedMediaKind kind,
                    const nearcast::media::EncodedStreamKey& key);

    HidUnifiedRouteResult Route(
        nearcast::media::EncodedMediaKind kind,
        const nearcast::media::EncodedMediaChunk& chunk,
        const nearcast::presentation::PresentationClockSnapshot& clock,
        std::uint64_t arrivalNs,
        std::uint64_t queueAgeMs = 0);

    void BeginBranchRecovery(nearcast::media::EncodedMediaKind kind);
    bool RenewPresentationClock(
        const nearcast::presentation::PresentationClockSnapshot& oldClock,
        const nearcast::presentation::PresentationClockSnapshot& newClock);

    HidUnifiedSessionSnapshot Snapshot() const;

  private:
    struct TrackState;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct HidUnifiedPresentationOptions
{
    PresentationOutputMode outputMode = PresentationOutputMode::Product;
    nearcast::presentation::LayoutMode layoutMode = nearcast::presentation::LayoutMode::FixedRatio;
    nearcast::presentation::AudioControlMode audioControlMode = nearcast::presentation::AudioControlMode::Automatic;
    nearcast::presentation::AudioMixMode audioMixMode = nearcast::presentation::AudioMixMode::Exclusive;
    bool enableVideo = true;
    bool enableAudio = true;
    bool mediaDiagnostics = false;
    std::uint32_t presentationLeadMs = 300;
    std::uint32_t presentationCapacity = 1;
    std::uint32_t presentationSurfaceWidth = nearcast::presentation::kDefaultCanvasWidth;
    std::uint32_t presentationSurfaceHeight = nearcast::presentation::kDefaultCanvasHeight;
    PresentationCanvasMode canvasMode = PresentationCanvasMode::Adaptive;
    std::uint32_t canvasBaseWidth = nearcast::presentation::kDefaultCanvasWidth;
    std::uint32_t canvasBaseHeight = nearcast::presentation::kDefaultCanvasHeight;
    std::uint32_t canvasMaxWidth = nearcast::presentation::kCanvasMaxWidth;
    std::uint32_t canvasMaxHeight = nearcast::presentation::kCanvasMaxHeight;
    std::size_t videoBufferCapacity = 4;
    std::size_t videoByteCapacity = 8U * 1024U * 1024U;
    std::size_t audioBufferCapacity = 16;
    std::size_t audioByteCapacity = 2U * 1024U * 1024U;
    // Borrowed NearCast-owned video child HWND. Owner outlives all graph workers.
    std::uintptr_t videoWindowHandle = 0;
    nearcast::presentation::MeetingSettings meeting;
    bool startInPresentation = false;
};

struct HidUnifiedPresentationSnapshot
{
    bool started = false;
    HidUnifiedSessionSnapshot model;
    ProductPipelineSnapshot videoPipeline;
    ProductPipelineSnapshot audioPipeline;
    std::uint64_t submittedVideo = 0;
    std::uint64_t submittedAudio = 0;
    std::uint64_t rejected = 0;
};

// Runtime owner for the one-session Unified profile. It owns only NearCast
// presentation state and product pipelines; it never creates or duplicates an
// Axent transport/device/session pump.
class HidUnifiedPresentationSession
{
  public:
    HidUnifiedPresentationSession();
    ~HidUnifiedPresentationSession();
    HidUnifiedPresentationSession(const HidUnifiedPresentationSession&) = delete;
    HidUnifiedPresentationSession& operator=(const HidUnifiedPresentationSession&) = delete;

    bool Start(const nearcast::presentation::SessionKey& session,
               const HidUnifiedPresentationOptions& options = {});
    void Stop();
    bool OpenStream(const nearcast::media::EncodedMediaDescriptor& descriptor);
    bool CloseStream(nearcast::media::EncodedMediaKind kind,
                     const nearcast::media::EncodedStreamKey& key);
    HidUnifiedRouteStatus Submit(nearcast::media::EncodedMediaKind kind,
                                 const nearcast::media::EncodedMediaChunk& chunk,
                                 std::uint64_t arrivalNs = 0,
                                 std::uint64_t queueAgeMs = 0);
    HidUnifiedPresentationSnapshot Snapshot() const;

  private:
    struct RuntimeImpl;
    std::unique_ptr<RuntimeImpl> runtime_;
};

struct HidConcurrentPresentationSnapshot
{
    nearcast::presentation::MeetingSettings meeting;
    bool presentationSelected=false,autoEnterSuppressed=false;
    std::optional<nearcast::presentation::SessionKey> primarySession;
    // Private UI selection hint; never persisted or added to the wire snapshot.
    std::optional<nearcast::presentation::SessionKey> preferredPrimarySession;
    std::uint64_t autoTouchbackRevision=0;
    nearcast::presentation::MeetingSettings configuredMeeting;
    std::uint64_t meetingRevision=0;
    bool meetingSuspended=false;
    nearcast::presentation::MeetingView meetingView=nearcast::presentation::MeetingView::Split;
    std::uint32_t sidebarPage=0,sidebarPageCount=1;
    std::vector<double> audioGains; // Aligned with successfully applied audibleSessions.
    bool started = false;
    std::size_t sessionCount = 0;
    std::uint32_t presentationCapacity = 1;
    std::optional<nearcast::presentation::SessionKey> presentedSession;
    std::vector<nearcast::presentation::SessionKey> presentedSessions;
    std::vector<nearcast::presentation::PresentationSlot> slots;
    std::vector<nearcast::presentation::SlotGeometry> slotGeometry;
    nearcast::presentation::LayoutMode layoutMode = nearcast::presentation::LayoutMode::FixedRatio;
    bool layoutSettling = false;
    nearcast::presentation::AudioControlMode audioControlMode = nearcast::presentation::AudioControlMode::Automatic;
    nearcast::presentation::AudioMixMode audioMixMode = nearcast::presentation::AudioMixMode::Exclusive;
    std::vector<nearcast::presentation::SessionKey> enabledAudioSessions;
    bool masterMuted=false;
    std::optional<nearcast::presentation::SessionKey> audioFocus;
    std::vector<nearcast::presentation::SessionKey> audibleSessions;
    ProductPipelineSnapshot videoPipeline;
    ProductPipelineSnapshot audioPipeline;
    std::uint64_t submittedVideo = 0;
    std::uint64_t submittedAudio = 0;
    std::uint64_t rejected = 0;
    std::uint64_t lifecycleGeneration = 0;
    bool recoveryInProgress = false;
    // UI and Touchback use the same logical coordinates as the compositor.
    std::uint32_t presentationSurfaceWidth = nearcast::presentation::kDefaultCanvasWidth;
    std::uint32_t presentationSurfaceHeight = nearcast::presentation::kDefaultCanvasHeight;
    PresentationCanvasMode canvasMode = PresentationCanvasMode::Adaptive;
    std::uint32_t canvasBaseWidth = nearcast::presentation::kDefaultCanvasWidth;
    std::uint32_t canvasBaseHeight = nearcast::presentation::kDefaultCanvasHeight;
    std::uint32_t canvasMaxWidth = nearcast::presentation::kCanvasMaxWidth;
    std::uint32_t canvasMaxHeight = nearcast::presentation::kCanvasMaxHeight;
};

struct RuntimeFailureNotification
{
    FailureObservation observation;
    std::optional<PresentationBranchHandle> branch;
    std::uint64_t lifecycleGeneration = 0;
    std::uint64_t presentationClockEpoch = 0;
    std::uint64_t pipelineEpoch = 0;
};

struct HidConcurrentSessionRuntimeSnapshot
{
    nearcast::presentation::SessionKey session;
    nearcast::presentation::ReceiverFence receiverFence;
    HidUnifiedSessionSnapshot model;
    nearcast::presentation::ConcurrentSessionSnapshot semantic;
    std::optional<PresentationBranchHandle> videoBranchHandle;
    std::optional<PresentationBranchHandle> audioBranchHandle;
    std::optional<BranchSnapshot> videoBranch;
    std::optional<BranchSnapshot> audioBranch;
};

struct HidConcurrentControlSnapshot {
    HidConcurrentPresentationSnapshot presentation;
    std::vector<HidConcurrentSessionRuntimeSnapshot> sessions;
    bool HasRenderedVideo(const nearcast::presentation::PresentationControlTarget& target) const;
};

enum class PresentationMutationStatus { Applied, StaleTarget, NotPresented, Unavailable, Failed };
struct PresentationMutationResult {
    PresentationMutationStatus status = PresentationMutationStatus::Unavailable;
    bool committed = false;
};

// Configured capacity-one/two multi-session owner for the non-default Unified profile. All
// logical HID sessions have independent timing/track/branch state while this
// runtime owns exactly one product video pipeline and one product audio
// pipeline. Axent receiver resources remain below this boundary.
class HidConcurrentPresentationRuntime
{
  public:
    HidConcurrentPresentationRuntime();
    ~HidConcurrentPresentationRuntime();
    HidConcurrentPresentationRuntime(const HidConcurrentPresentationRuntime&) = delete;
    HidConcurrentPresentationRuntime& operator=(const HidConcurrentPresentationRuntime&) = delete;

    bool Start(const HidUnifiedPresentationOptions& options = {});
    void Stop();
    std::optional<nearcast::presentation::SessionKey> OpenReceiverSession(
        const nearcast::presentation::ReceiverBinding& binding,
        const nearcast::presentation::ReceiverFence& receiverFence);
    bool CloseReceiverSession(
        const nearcast::presentation::SessionKey& session,
        const nearcast::presentation::ReceiverFence& receiverFence);
    bool QuiesceReceiverSession(
        const nearcast::presentation::SessionKey& session,
        const nearcast::presentation::ReceiverFence& receiverFence);
    bool OpenStream(const nearcast::presentation::SessionKey& session,
                    const nearcast::presentation::ReceiverFence& receiverFence,
                    const nearcast::media::EncodedMediaDescriptor& descriptor);
    bool OpenStream(const nearcast::media::EncodedMediaDescriptor& descriptor);
    bool CloseStream(const nearcast::presentation::SessionKey& session,
                     const nearcast::presentation::ReceiverFence& receiverFence,
                     nearcast::media::EncodedMediaKind kind,
                     const nearcast::media::EncodedStreamKey& key);
    bool CloseStream(nearcast::media::EncodedMediaKind kind,
                     const nearcast::media::EncodedStreamKey& key);
    HidUnifiedRouteStatus Submit(
        const nearcast::presentation::SessionKey& session,
        const nearcast::presentation::ReceiverFence& receiverFence,
        nearcast::media::EncodedMediaKind kind,
        const nearcast::media::EncodedMediaChunk& chunk,
        std::uint64_t arrivalNs = 0,
        std::uint64_t queueAgeMs = 0,
        HidUnifiedSubmissionTiming* timing = nullptr);
    HidUnifiedRouteStatus Submit(
        nearcast::media::EncodedMediaKind kind,
        const nearcast::media::EncodedMediaChunk& chunk,
        std::uint64_t arrivalNs = 0,
        std::uint64_t queueAgeMs = 0);
    void PollPresentation();
    bool SetLayoutMode(nearcast::presentation::LayoutMode mode);
    bool SetPresentationLayout(bool presentation);
    // Product input intent scoped to exact, currently presented slot bindings.
    bool SetTouchbackLayoutProtection(std::vector<nearcast::presentation::PresentationControlTarget> targets,
        std::uint64_t expectedAutoTouchbackRevision=0);
    bool SetVideoFrameRateLimit(std::uint32_t maxFps);
    bool SetMasterMuted(bool muted);
    bool SetMeetingSettings(const nearcast::presentation::MeetingSettings&);
    void SetTouchbackMasterEnabled(bool enabled);
    bool SetAudioFocus(const nearcast::presentation::SessionKey& session);
    bool SetAudioControlMode(nearcast::presentation::AudioControlMode mode);
    bool SetAudioMixMode(nearcast::presentation::AudioMixMode mode);
    bool SetCanvasMode(PresentationCanvasMode mode);
    bool SetCanvasDimension(const std::string& field, std::uint32_t value);
    bool SetAudioEnabled(const nearcast::presentation::SessionKey& session, bool enabled);
    // Source attenuation composes with the receiver's own mute and mix policy.
    bool SetSourceAudioGain(const nearcast::presentation::SessionKey&,
        const nearcast::presentation::ReceiverFence&, double gain);
    bool ApplyPresentationControl(const nearcast::presentation::PresentationControlTarget& target,
        nearcast::presentation::PresentationControlAction action, bool enabled = false);
    PresentationMutationResult ApplyPresentationControlDetailed(
        const nearcast::presentation::PresentationControlTarget& target,
        nearcast::presentation::PresentationControlAction action, bool enabled = false,
        std::optional<std::uint64_t> expectedMeetingRevision = {},std::optional<std::uint32_t> sidebarPage = {},
        bool sidebarDoubleClick = false);
    bool HasPendingRetentionRequest(const nearcast::presentation::SessionKey& session) const;
    std::vector<nearcast::presentation::RetentionRequest> TakeRetentionRequests();
    HidConcurrentPresentationSnapshot Snapshot() const;
    HidConcurrentControlSnapshot CaptureControlSnapshot() const;
    std::optional<HidConcurrentSessionRuntimeSnapshot> SessionSnapshot(
        const nearcast::presentation::SessionKey& session) const;
    std::vector<nearcast::presentation::PresentationControlEvent> ControlEvents() const;
    std::vector<ExecutionEvent> PipelineEvents(
        nearcast::presentation::MediaKind kind) const;
    bool EnqueueFailure(RuntimeFailureNotification notification);
    bool WaitForRecoveryIdle(std::uint32_t timeoutMs = 5'000);
    std::vector<RecoveryEvent> RecoveryEvents() const;

  private:
    struct RuntimeImpl;
    std::unique_ptr<RuntimeImpl> runtime_;
};

} // namespace nearcast::media::gstreamer::presentation
