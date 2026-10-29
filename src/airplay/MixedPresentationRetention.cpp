#include "airplay/MixedPresentationRetention.h"
namespace nearcast::airplay {
bool ApplyMixedPresentationRetention(const nearcast::presentation::RetentionRequest& request,
    nearcast::sources::UnifiedHidReceiverHost& hid, AirPlayReceiverProvider& air, AirPlayProtocolService& service) {
    if (request.action != nearcast::presentation::RetentionAction::Disconnect) return false;
    return hid.ApplyRetention(request) || ApplyAirPlayPresentationRetention(request, air, service);
}
}
