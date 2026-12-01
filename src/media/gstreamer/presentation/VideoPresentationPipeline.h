#pragma once

#include "media/gstreamer/presentation/PresentationClockDomainWinGst.h"
#include "media/gstreamer/presentation/PresentationRecoverySupervisor.h"

#include <future>
#include <functional>
#include <memory>

namespace nearcast::media::gstreamer::presentation {

class VideoPresentationPipeline
{
  public:
    VideoPresentationPipeline();
    ~VideoPresentationPipeline();
    VideoPresentationPipeline(const VideoPresentationPipeline&) = delete;
    VideoPresentationPipeline& operator=(const VideoPresentationPipeline&) = delete;

    bool Start(PresentationClockDomainWinGst& clock, const VideoPipelineConfig& config);
    void Stop();
    // Zero restores the compositor's normal source-driven frame rate.
    std::future<bool> SetFrameRateLimit(std::uint32_t maxFps);
    std::future<BranchCommandResult>
    PrepareSyntheticBranch(const nearcast::presentation::SessionKey& session,
                           std::uint64_t trackGeneration, std::uint64_t slotBindingGeneration);
    std::future<BranchCommandResult>
    PrepareEncodedBranch(const nearcast::presentation::SessionKey& session,
                         const nearcast::media::EncodedMediaDescriptor& descriptor,
                         std::uint64_t slotBindingGeneration);
    std::future<bool> Prime(const PresentationBranchHandle& handle);
    std::future<bool> Activate(const PresentationBranchHandle& handle);
    std::future<VideoLayoutCommandResult> ApplyLayout(
        const std::vector<VideoBranchLayout>& layout,
        const std::vector<PresentationBranchHandle>& withdrawing = {});
    std::future<bool> EndOfStreamAndDetach(const PresentationBranchHandle& handle);
    std::future<bool> Detach(const PresentationBranchHandle& handle);
    std::future<BranchCommandResult> RebuildBranch(const PresentationBranchHandle& handle);
    IngressSubmitResult Submit(const PresentationBranchHandle& handle, IngressSample sample);
    std::optional<BranchSnapshot> Branch(const PresentationBranchHandle& handle) const;
    ProductPipelineSnapshot Snapshot() const;
    std::vector<ExecutionEvent> Events() const;
    std::future<PipelineRebuildResult> Rebuild();
    std::future<PipelineRebuildResult> ReconfigureCanvas(std::uint32_t width,
                                                          std::uint32_t height);
    std::future<PipelineRebuildResult> RebindClock(PresentationClockDomainWinGst& clock);
    void SetFailureCallback(PresentationFailureCallback callback);

  private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nearcast::media::gstreamer::presentation
