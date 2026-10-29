#include "media/gstreamer/presentation/PresentationClockDomainWinGst.h"

#include <atomic>
#include <mutex>
#include <sstream>

#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
#include <gst/gst.h>
#endif

namespace nearcast::media::gstreamer::presentation {

namespace {
std::atomic<std::uint64_t> gClockEpoch{0};
}

struct PresentationClockDomainWinGst::Impl
{
    mutable std::mutex mutex;
    ClockDomainSnapshot snapshot;
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    GstClock* clock = nullptr;
#endif
};

PresentationClockDomainWinGst::PresentationClockDomainWinGst() : impl_(std::make_unique<Impl>()) {}

PresentationClockDomainWinGst::~PresentationClockDomainWinGst() { Stop(); }

bool PresentationClockDomainWinGst::Start()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    if (impl_->clock != nullptr) {
        return true;
    }
    if (!gst_is_initialized()) {
        impl_->snapshot.availability = FoundationAvailability::RuntimeUnavailable;
        return false;
    }
    impl_->clock = gst_system_clock_obtain();
    if (impl_->clock == nullptr) {
        impl_->snapshot.availability = FoundationAvailability::RuntimeUnavailable;
        return false;
    }
    impl_->snapshot.availability = FoundationAvailability::Available;
    impl_->snapshot.presentationClockEpoch = ++gClockEpoch;
    std::ostringstream identity;
    identity << "GstSystemClock@" << static_cast<const void*>(impl_->clock) << ":"
             << impl_->snapshot.presentationClockEpoch;
    impl_->snapshot.clockIdentity = identity.str();
    impl_->snapshot.nowClockTimeNs = gst_clock_get_time(impl_->clock);
    return true;
#else
    impl_->snapshot.availability = FoundationAvailability::BuildDisabled;
    return false;
#endif
}

void PresentationClockDomainWinGst::Stop()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    if (impl_->clock != nullptr) {
        gst_object_unref(impl_->clock);
        impl_->clock = nullptr;
    }
#endif
}

ClockDomainSnapshot PresentationClockDomainWinGst::Snapshot() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto result = impl_->snapshot;
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    if (impl_->clock != nullptr) {
        result.nowClockTimeNs = gst_clock_get_time(impl_->clock);
    }
#endif
    return result;
}

void* PresentationClockDomainWinGst::RetainNativeClock() const
{
#if NEARCAST_ENABLE_GSTREAMER_RUNTIME
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->clock == nullptr ? nullptr : gst_object_ref(impl_->clock);
#else
    return nullptr;
#endif
}

} // namespace nearcast::media::gstreamer::presentation
