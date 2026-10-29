#include "media/gstreamer/presentation/AudioPresentationPipeline.h"
#include "media/gstreamer/presentation/ProductPresentationPipeline.h"

namespace nearcast::media::gstreamer::presentation {

class AudioPresentationPipeline::Impl
{
  public:
    ProductPresentationPipeline pipeline{nearcast::presentation::MediaKind::Audio};
};

AudioPresentationPipeline::AudioPresentationPipeline() : impl_(std::make_unique<Impl>()) {}
AudioPresentationPipeline::~AudioPresentationPipeline() = default;
bool AudioPresentationPipeline::Start(PresentationClockDomainWinGst& clock,
                                      const AudioPipelineConfig& config)
{
    return impl_->pipeline.Start(clock, config.outputMode, 0, 0, config.ingressBufferCapacity,
                                 config.ingressByteCapacity, 0, 0, config.diagnosticsEnabled);
}
void AudioPresentationPipeline::Stop() { impl_->pipeline.Stop(); }
std::future<BranchCommandResult>
AudioPresentationPipeline::PrepareSyntheticBranch(const nearcast::presentation::SessionKey& s,
                                                  std::uint64_t t, std::uint64_t b)
{
    return impl_->pipeline.PrepareSyntheticBranch(s, t, b);
}
std::future<BranchCommandResult>
AudioPresentationPipeline::PrepareEncodedBranch(
    const nearcast::presentation::SessionKey& s,
    const nearcast::media::EncodedMediaDescriptor& d,
    std::uint64_t b)
{
    return impl_->pipeline.PrepareEncodedBranch(s, d, b);
}
std::future<bool> AudioPresentationPipeline::Prime(const PresentationBranchHandle& h)
{
    return impl_->pipeline.Prime(h);
}
std::future<bool> AudioPresentationPipeline::Activate(const PresentationBranchHandle& h)
{
    return impl_->pipeline.Activate(h);
}
std::future<bool> AudioPresentationPipeline::ApplyParticipation(
    const std::vector<AudioBranchParticipation>& participation)
{
    return impl_->pipeline.ApplyAudioParticipation(participation);
}
std::future<bool> AudioPresentationPipeline::EndOfStreamAndDetach(
    const PresentationBranchHandle& h)
{
    return impl_->pipeline.EndOfStreamAndDetach(h);
}
std::future<bool> AudioPresentationPipeline::Detach(const PresentationBranchHandle& h)
{
    return impl_->pipeline.Detach(h);
}
std::future<BranchCommandResult>
AudioPresentationPipeline::RebuildBranch(const PresentationBranchHandle& h)
{
    return impl_->pipeline.RebuildBranch(h);
}
IngressSubmitResult AudioPresentationPipeline::Submit(const PresentationBranchHandle& h,
                                                      IngressSample s)
{
    return impl_->pipeline.Submit(h, std::move(s));
}
std::optional<BranchSnapshot>
AudioPresentationPipeline::Branch(const PresentationBranchHandle& h) const
{
    return impl_->pipeline.Branch(h);
}
ProductPipelineSnapshot AudioPresentationPipeline::Snapshot() const
{
    return impl_->pipeline.Snapshot();
}
std::vector<ExecutionEvent> AudioPresentationPipeline::Events() const
{
    return impl_->pipeline.Events();
}
std::future<PipelineRebuildResult> AudioPresentationPipeline::Rebuild()
{
    return impl_->pipeline.Rebuild();
}
std::future<PipelineRebuildResult>
AudioPresentationPipeline::RebindClock(PresentationClockDomainWinGst& clock)
{
    return impl_->pipeline.RebindClock(clock);
}
void AudioPresentationPipeline::SetFailureCallback(PresentationFailureCallback callback)
{
    impl_->pipeline.SetFailureCallback(std::move(callback));
}

} // namespace nearcast::media::gstreamer::presentation
