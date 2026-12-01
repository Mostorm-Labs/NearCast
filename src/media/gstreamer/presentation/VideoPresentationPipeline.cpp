#include "media/gstreamer/presentation/VideoPresentationPipeline.h"
#include "media/gstreamer/presentation/ProductPresentationPipeline.h"

namespace nearcast::media::gstreamer::presentation {

class VideoPresentationPipeline::Impl
{
  public:
    ProductPresentationPipeline pipeline{nearcast::presentation::MediaKind::Video};
};

VideoPresentationPipeline::VideoPresentationPipeline() : impl_(std::make_unique<Impl>()) {}
VideoPresentationPipeline::~VideoPresentationPipeline() = default;
bool VideoPresentationPipeline::Start(PresentationClockDomainWinGst& clock,
                                      const VideoPipelineConfig& config)
{
    return impl_->pipeline.Start(clock, config.outputMode, config.syntheticWidth,
                                 config.syntheticHeight, config.ingressBufferCapacity,
                                 config.ingressByteCapacity, config.presentationWidth,
                                 config.presentationHeight, false, config.windowHandle);
}
void VideoPresentationPipeline::Stop() { impl_->pipeline.Stop(); }
std::future<bool> VideoPresentationPipeline::SetFrameRateLimit(std::uint32_t maxFps)
{
    return impl_->pipeline.SetVideoFrameRateLimit(maxFps);
}
std::future<BranchCommandResult>
VideoPresentationPipeline::PrepareSyntheticBranch(const nearcast::presentation::SessionKey& s,
                                                  std::uint64_t t, std::uint64_t b)
{
    return impl_->pipeline.PrepareSyntheticBranch(s, t, b);
}
std::future<BranchCommandResult>
VideoPresentationPipeline::PrepareEncodedBranch(
    const nearcast::presentation::SessionKey& s,
    const nearcast::media::EncodedMediaDescriptor& d,
    std::uint64_t b)
{
    return impl_->pipeline.PrepareEncodedBranch(s, d, b);
}
std::future<bool> VideoPresentationPipeline::Prime(const PresentationBranchHandle& h)
{
    return impl_->pipeline.Prime(h);
}
std::future<bool> VideoPresentationPipeline::Activate(const PresentationBranchHandle& h)
{
    return impl_->pipeline.Activate(h);
}
std::future<VideoLayoutCommandResult> VideoPresentationPipeline::ApplyLayout(
    const std::vector<VideoBranchLayout>& layout,
    const std::vector<PresentationBranchHandle>& withdrawing)
{
    return impl_->pipeline.ApplyVideoLayout(layout, withdrawing);
}
std::future<bool> VideoPresentationPipeline::EndOfStreamAndDetach(
    const PresentationBranchHandle& h)
{
    return impl_->pipeline.EndOfStreamAndDetach(h);
}
std::future<bool> VideoPresentationPipeline::Detach(const PresentationBranchHandle& h)
{
    return impl_->pipeline.Detach(h);
}
std::future<BranchCommandResult>
VideoPresentationPipeline::RebuildBranch(const PresentationBranchHandle& h)
{
    return impl_->pipeline.RebuildBranch(h);
}
IngressSubmitResult VideoPresentationPipeline::Submit(const PresentationBranchHandle& h,
                                                      IngressSample s)
{
    return impl_->pipeline.Submit(h, std::move(s));
}
std::optional<BranchSnapshot>
VideoPresentationPipeline::Branch(const PresentationBranchHandle& h) const
{
    return impl_->pipeline.Branch(h);
}
ProductPipelineSnapshot VideoPresentationPipeline::Snapshot() const
{
    return impl_->pipeline.Snapshot();
}
std::vector<ExecutionEvent> VideoPresentationPipeline::Events() const
{
    return impl_->pipeline.Events();
}
std::future<PipelineRebuildResult> VideoPresentationPipeline::Rebuild()
{
    return impl_->pipeline.Rebuild();
}
std::future<PipelineRebuildResult> VideoPresentationPipeline::ReconfigureCanvas(
    std::uint32_t width, std::uint32_t height)
{
    return impl_->pipeline.ReconfigureCanvas(width, height);
}
std::future<PipelineRebuildResult>
VideoPresentationPipeline::RebindClock(PresentationClockDomainWinGst& clock)
{
    return impl_->pipeline.RebindClock(clock);
}
void VideoPresentationPipeline::SetFailureCallback(PresentationFailureCallback callback)
{
    impl_->pipeline.SetFailureCallback(std::move(callback));
}

} // namespace nearcast::media::gstreamer::presentation
