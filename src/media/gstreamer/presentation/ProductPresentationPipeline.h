#pragma once

#include "media/gstreamer/presentation/AudioPresentationPipeline.h"

#include <memory>

namespace nearcast::media::gstreamer::presentation {

class ProductPresentationPipeline
{
  public:
    explicit ProductPresentationPipeline(nearcast::presentation::MediaKind kind);
    ~ProductPresentationPipeline();

    bool Start(PresentationClockDomainWinGst& clock, PresentationOutputMode outputMode,
               std::uint32_t width, std::uint32_t height, std::size_t bufferCapacity,
               std::size_t byteCapacity);
    void Stop();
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
    IngressSubmitResult Submit(const PresentationBranchHandle& handle, IngressSample sample);
    std::optional<BranchSnapshot> Branch(const PresentationBranchHandle& handle) const;
    ProductPipelineSnapshot Snapshot() const;
    std::vector<ExecutionEvent> Events() const;
    std::future<PipelineRebuildResult> Rebuild();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nearcast::media::gstreamer::presentation
