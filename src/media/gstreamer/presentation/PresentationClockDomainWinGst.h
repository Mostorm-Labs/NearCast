#pragma once

#include "media/gstreamer/presentation/PresentationWinGstTypes.h"

#include <memory>

namespace nearcast::media::gstreamer::presentation {

class PresentationClockDomainWinGst
{
  public:
    PresentationClockDomainWinGst();
    ~PresentationClockDomainWinGst();
    PresentationClockDomainWinGst(const PresentationClockDomainWinGst&) = delete;
    PresentationClockDomainWinGst& operator=(const PresentationClockDomainWinGst&) = delete;

    bool Start();
    void Stop();
    ClockDomainSnapshot Snapshot() const;

  private:
    void* RetainNativeClock() const;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    friend class ProductPresentationPipeline;
};

} // namespace nearcast::media::gstreamer::presentation
