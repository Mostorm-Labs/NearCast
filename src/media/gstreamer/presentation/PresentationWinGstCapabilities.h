#pragma once

#include "media/gstreamer/presentation/PresentationWinGstTypes.h"

namespace nearcast::media::gstreamer::presentation {

UnifiedPresentationCapabilities ProbeUnifiedPresentationCapabilities();
VideoInputDomainDecision
EvaluateVideoInputDomain(const UnifiedPresentationCapabilities& capabilities,
                         const VideoInputDomain& input);

} // namespace nearcast::media::gstreamer::presentation
