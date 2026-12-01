#pragma once

#include "media/gstreamer/presentation/AudioPresentationPipeline.h"
#include "media/gstreamer/presentation/PresentationRecoverySupervisor.h"

#include <functional>
#include <memory>

namespace nearcast::media::gstreamer::presentation {

class ProductPresentationPipeline
{
  public:
    using FailureCallback = PresentationFailureCallback;
    explicit ProductPresentationPipeline(nearcast::presentation::MediaKind kind);
    ~ProductPresentationPipeline();

    bool Start(PresentationClockDomainWinGst& clock, PresentationOutputMode outputMode,
               std::uint32_t width, std::uint32_t height, std::size_t bufferCapacity,
               std::size_t byteCapacity, std::uint32_t canvasWidth = 0,
               std::uint32_t canvasHeight = 0, bool audioDiagnostics = false,
               std::uintptr_t videoWindowHandle = 0);
    void Stop();
    std::future<bool> SetVideoFrameRateLimit(std::uint32_t maxFps);
    std::future<BranchCommandResult>
    PrepareSyntheticBranch(const nearcast::presentation::SessionKey& session,
                           std::uint64_t trackGeneration, std::uint64_t slotBindingGeneration);
    std::future<BranchCommandResult>
    PrepareEncodedBranch(const nearcast::presentation::SessionKey& session,
                         const nearcast::media::EncodedMediaDescriptor& descriptor,
                         std::uint64_t slotBindingGeneration);
    std::future<bool> Prime(const PresentationBranchHandle& handle);
    std::future<bool> Activate(const PresentationBranchHandle& handle);
    std::future<VideoLayoutCommandResult> ApplyVideoLayout(
        const std::vector<VideoBranchLayout>& layout,
        const std::vector<PresentationBranchHandle>& withdrawing = {});
    std::future<bool> ApplyAudioParticipation(
        const std::vector<AudioBranchParticipation>& participation);
    std::future<bool> EndOfStreamAndDetach(const PresentationBranchHandle& handle);
    std::future<bool> Detach(const PresentationBranchHandle& handle);
    std::future<BranchCommandResult> RebuildBranch(const PresentationBranchHandle& handle);
    IngressSubmitResult Submit(const PresentationBranchHandle& handle, IngressSample sample);
    std::optional<BranchSnapshot> Branch(const PresentationBranchHandle& handle) const;
    ProductPipelineSnapshot Snapshot() const;
    std::vector<ExecutionEvent> Events() const;
    std::future<PipelineRebuildResult> Rebuild();
    // Changes the shared video compositor surface without changing clock or
    // branch identity. The graph owner performs the caps mutation serially.
    std::future<PipelineRebuildResult> ReconfigureCanvas(std::uint32_t width,
                                                          std::uint32_t height);
    std::future<PipelineRebuildResult> RebindClock(PresentationClockDomainWinGst& clock);
    void SetFailureCallback(FailureCallback callback);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nearcast::media::gstreamer::presentation
