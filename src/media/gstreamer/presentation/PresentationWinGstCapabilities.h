#pragma once

#include "media/gstreamer/presentation/PresentationWinGstTypes.h"

#include <cstdint>
#include <optional>
#include <string_view>

namespace nearcast::media::gstreamer::presentation {

std::optional<std::uint32_t> ParseUnifiedPresentationCapacity(std::string_view value);
UnifiedPresentationCapabilities ProbeUnifiedPresentationCapabilities();
VideoInputDomainDecision
EvaluateVideoInputDomain(const UnifiedPresentationCapabilities& capabilities,
                         const VideoInputDomain& input);

} // namespace nearcast::media::gstreamer::presentation
