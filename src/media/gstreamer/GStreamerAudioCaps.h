#pragma once

#include <cstdint>
#include <string>

#include "media/EncodedMedia.h"

namespace nearcast::media::gstreamer {

// A GStreamer-independent description of the caps that may be placed on the
// HID audio appsrc.  Keeping descriptor validation out of the Gst control
// thread makes unsupported device contracts fail deterministically before a
// branch is asked to negotiate them.
struct AudioInputCapsSpec {
    bool supported = false;
    std::string failureReason;
    std::string mediaType;
    std::int32_t mpegVersion = 0;
    std::string streamFormat;
    std::uint32_t sampleRate = 0;
    std::uint32_t channels = 0;
    std::string pcmFormat;
    EncodedMediaBytes codecData;

    explicit operator bool() const noexcept
    {
        return supported;
    }
};

// Resolve the existing JSON-free EncodedMediaDescriptor into AAC appsrc caps.
// No AXTP fields are inferred here.  Empty transportFormat is the sole legacy
// exception and preserves NearCast's established ADTS default.
AudioInputCapsSpec ResolveAudioInputCaps(const EncodedMediaDescriptor& descriptor);

} // namespace nearcast::media::gstreamer
