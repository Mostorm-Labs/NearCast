#pragma once

#include "media/EncodedMedia.h"
#include "presentation/GridLayoutEngine.h"
#include "presentation/PresentationCanvasLimits.h"
#include "presentation/PresentationTypes.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nearcast::media::gstreamer::presentation {

enum class FoundationAvailability
{
    Available,
    BuildDisabled,
    RuntimeUnavailable,
    CapabilityUnavailable,
};

enum class PresentationOutputMode
{
    Product,
    SyntheticTest
};

enum class BranchLifecycleState
{
    Detached,
    Building,
    AttachedBlocked,
    Priming,
    Ready,
    Active,
    Quiescing,
    Recovering,
    Failed,
};

enum class IngressSubmitStatus
{
    Submitted,
    WouldBlock,
    Stopped,
    Stale,
    Rejected
};

enum class BranchRecoveryAction
{
    None,
    NewSegment,
    FlushSegment,
    ResetBranch,
};
enum class FailureScope
{
    None,
    SessionVideo,
    SessionAudio,
    SharedVideo,
    SharedAudio,
    PresentationClock
};
enum class VideoInputDomainDecision
{
    AcceptedSelectedD3D11Domain,
    RejectedCrossAdapter,
    ExplicitSystemMemoryFallbackRequired,
    CapabilityUnavailable,
};

struct D3D11DomainIdentity
{
    bool available = false;
    std::string adapterName;
    std::uint64_t adapterLuid = 0;
    std::uint32_t adapterIndex = 0;
    std::uint64_t memoryBudgetBytes = 0;
};

struct UnifiedPresentationCapabilities
{
    FoundationAvailability availability = FoundationAvailability::BuildDisabled;
    bool unifiedPresentationAvailable = false;
    bool gstreamerVersionAtLeast124 = false;
    bool appsrcAvailable = false;
    bool queueAvailable = false;
    bool d3d11CompositorAvailable = false;
    bool d3d11CompositorIgnoreInactivePads = false;
    bool d3d11CompositorAdapterSelectable = false;
    bool d3d11MemoryCompositionAvailable = false;
    bool d3d11VideoSinkAvailable = false;
    bool d3d11VideoSinkAdapterSelectable = false;
    bool audioMixerAvailable = false;
    bool audioMixerIgnoreInactivePads = false;
    std::string audioSinkFactory;
    std::string audioFormat = "F32LE";
    std::uint32_t audioRate = 48'000;
    std::uint32_t audioChannels = 2;
    std::string audioLayout = "interleaved";
    bool audioSinkSync = true;
    bool audioSinkProvidesClock = false;
    bool audioSinkResampleSlave = true;
    D3D11DomainIdentity d3d11Domain;
    bool unifiedProfileDefault = false;
    std::string defaultExecutionProfile = "LegacySplitSingleSession";
    std::string effectiveExecutionProfile = "UnifiedPresentationFoundation";
    std::uint32_t validatedVideoPresentationCapacity = 1;
    std::uint32_t validatedAudioMixCapacity = 1;
    std::string unavailableReason;
};

struct VideoInputDomain
{
    bool d3d11Memory = false;
    std::uint64_t adapterLuid = 0;
};

struct ClockDomainSnapshot
{
    FoundationAvailability availability = FoundationAvailability::BuildDisabled;
    std::uint64_t presentationClockEpoch = 0;
    std::string clockIdentity;
    std::uint64_t nowClockTimeNs = 0;
};

struct VideoPipelineConfig
{
    PresentationOutputMode outputMode = PresentationOutputMode::Product;
    std::uint32_t syntheticWidth = 64;
    std::uint32_t syntheticHeight = 64;
    std::size_t ingressBufferCapacity = 4;
    std::size_t ingressByteCapacity = 8U * 1024U * 1024U;
    // The output canvas is independent of source/decoder dimensions.
    std::uint32_t presentationWidth = nearcast::presentation::kDefaultCanvasWidth;
    std::uint32_t presentationHeight = nearcast::presentation::kDefaultCanvasHeight;
    std::uintptr_t windowHandle = 0;
};

struct AudioPipelineConfig
{
    PresentationOutputMode outputMode = PresentationOutputMode::Product;
    std::size_t ingressBufferCapacity = 16;
    std::size_t ingressByteCapacity = 2U * 1024U * 1024U;
    bool diagnosticsEnabled = false;
};

struct PresentationBranchHandle
{
    nearcast::presentation::MediaKind mediaKind = nearcast::presentation::MediaKind::Video;
    nearcast::presentation::SessionKey session;
    std::uint64_t trackGeneration = 0;
    std::uint64_t slotBindingGeneration = 0;
    std::uint64_t pipelineEpoch = 0;
    std::uint64_t branchGeneration = 0;
    std::uint64_t opaqueId = 0;
};

inline bool operator==(const PresentationBranchHandle& lhs, const PresentationBranchHandle& rhs)
{
    return lhs.mediaKind == rhs.mediaKind && lhs.session == rhs.session &&
           lhs.trackGeneration == rhs.trackGeneration &&
           lhs.slotBindingGeneration == rhs.slotBindingGeneration &&
           lhs.pipelineEpoch == rhs.pipelineEpoch && lhs.branchGeneration == rhs.branchGeneration &&
           lhs.opaqueId == rhs.opaqueId;
}

inline bool operator!=(const PresentationBranchHandle& lhs, const PresentationBranchHandle& rhs)
{
    return !(lhs == rhs);
}

struct IngressSample
{
    nearcast::presentation::PresentationClockTarget target;
    std::vector<std::uint8_t> payload;
    BranchRecoveryAction recovery = BranchRecoveryAction::None;
};

struct IngressSubmitResult
{
    IngressSubmitStatus status = IngressSubmitStatus::Rejected;
    std::string detail;
};

struct BranchCommandResult
{
    bool accepted = false;
    std::optional<PresentationBranchHandle> handle;
    FailureScope failureScope = FailureScope::None;
    std::string detail;
};

struct MediaStageProgress
{
    std::uint64_t buffers = 0;
    std::uint64_t gapBuffers = 0;
    std::uint64_t lastPtsNs = ~std::uint64_t{0};
    std::uint64_t lastHostNs = 0;
};

struct AudioOutputDiagnostics
{
    bool statsValid = false;
    std::uint64_t sampledHostNs = 0;
    std::uint64_t rendered = 0;
    std::uint64_t dropped = 0;
    bool deviceClockValid = false;
    std::uint64_t deviceInternalNs = 0;
    std::uint64_t deviceAdjustedNs = 0;
    std::uint64_t calibrationInternalNs = 0;
    std::uint64_t calibrationExternalNs = 0;
    std::uint64_t calibrationNumerator = 0;
    std::uint64_t calibrationDenominator = 0;
    std::uint64_t samplesDone = 0;
    bool ringBufferValid = false;
    std::uint64_t delaySamples = 0;
};

struct BranchSnapshot
{
    BranchLifecycleState state = BranchLifecycleState::Detached;
    std::uint64_t lastPipelinePtsNs = 0;
    std::size_t queuedBuffers = 0;
    std::size_t queuedBytes = 0;
    std::uint64_t serviceCount = 0;
    std::uint64_t wouldBlockCount = 0;
    bool visible = false;
    bool audible = false;
    std::optional<nearcast::presentation::SlotGeometry> geometry;
    std::uint64_t lastServiceSequence = 0;
    std::uint64_t maximumEligibleServiceGap = 0;
    bool diagnosticsEnabled = false;
    MediaStageProgress decoded;
    MediaStageProgress branchPcm;
    // Negotiated compositor-input display ratio (including PAR); zero is unavailable.
    double videoDisplayAspectRatio = 0.0;
    // Decoder/first raw-source output, before a converter can resize/pad it.
    double decodedVideoDisplayAspectRatio = 0.0;
    double audioGain = 0.0;
    // A visible composite containing this binding reached the video sink.
    bool firstFrameRendered = false;
};

struct VideoBranchLayout
{
    PresentationBranchHandle handle;
    std::uint64_t slotBindingGeneration = 0;
    nearcast::presentation::SlotGeometry geometry;
};

struct VideoLayoutCommandResult
{
    bool applied = false;
    std::vector<PresentationBranchHandle> handles;
};

struct AudioBranchParticipation
{
    PresentationBranchHandle handle;
    bool audible = false;
    std::optional<double> gain; // Explicit final product weight; absent preserves legacy 1/N.
};

struct ProductPipelineSnapshot
{
    FoundationAvailability availability = FoundationAvailability::BuildDisabled;
    std::string clockIdentity;
    std::uint64_t presentationClockEpoch = 0;
    std::string pipelineId;
    std::uint64_t baseTimeNs = 0;
    std::uint64_t pipelineEpoch = 0;
    std::uint64_t outputProgress = 0;
    std::size_t branchCount = 0;
    std::size_t activeBranchCount = 0;
    bool wholePipelineEosEmitted = false;
    FailureScope lastFailureScope = FailureScope::None;
    std::uint64_t graphThreadToken = 0;
    bool diagnosticsEnabled = false;
    MediaStageProgress mixed;
    MediaStageProgress sinkInput;
    AudioOutputDiagnostics audioOutput;
    std::uintptr_t videoWindowHandle = 0;
    std::uint32_t videoFrameRateLimit = 0;
};

struct PipelineRebuildResult
{
    bool rebuilt = false;
    std::uint64_t oldPipelineEpoch = 0;
    std::uint64_t newPipelineEpoch = 0;
    std::uint64_t oldBaseTimeNs = 0;
    std::uint64_t newBaseTimeNs = 0;
    struct Reattachment
    {
        PresentationBranchHandle oldHandle;
        PresentationBranchHandle newHandle;
    };
    std::vector<Reattachment> reattachments;
    FailureScope failureScope = FailureScope::None;
};

enum class ExecutionEventKind
{
    Lifecycle,
    AudioParticipation,
    BranchEndOfStream,
    Recovery,
};

struct ExecutionEvent
{
    ExecutionEventKind kind = ExecutionEventKind::Lifecycle;
    nearcast::presentation::MediaKind mediaKind = nearcast::presentation::MediaKind::Video;
    BranchLifecycleState branchState = BranchLifecycleState::Detached;
    bool structuralMutation = false;
    std::uint64_t graphThreadToken = 0;
    std::uint64_t mutationSequence = 0;
    FailureScope failureScope = FailureScope::None;
    std::uint64_t pipelineEpoch = 0;
    std::uint64_t branchGeneration = 0;
    std::string sessionId;
    std::optional<bool> audible;
};

} // namespace nearcast::media::gstreamer::presentation
