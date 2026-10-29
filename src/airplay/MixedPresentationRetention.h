#pragma once
#include "airplay/AirPlayReceiverProvider.h"
#include "sources/UnifiedHidReceiverHost.h"
namespace nearcast::airplay {
// Only the common owner drains the runtime queue. Protocol-specific owners
// must never consume or discard one another's unhandled requests.
bool ApplyMixedPresentationRetention(const nearcast::presentation::RetentionRequest&,
    nearcast::sources::UnifiedHidReceiverHost&, AirPlayReceiverProvider&, AirPlayProtocolService&);
}
