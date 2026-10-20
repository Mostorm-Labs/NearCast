#pragma once
#include "webcast/WebCastSignaling.h"

namespace nearcast::webcast {
enum class WebCastBackendKind { None, Cloud, Local };
enum class LocalWebCastServiceState { Disabled, Dormant, Running, Failed, Stopped };
struct WebCastSignalingObservation {
    SignalingState state=SignalingState::Offline;
    bool transportConnected=false;
    std::size_t retainedPeers=0,connectedPeers=0;
    std::uint32_t lastNetworkError=0;
};
// Owner-lane facts only. No pair codes, tokens, endpoints or media counters.
// Selection is the authority offered to NEW joins; peers can remain elsewhere.
struct WebCastBackendObservation {
    bool enabled=false,stopped=false,fallbackEnabled=false;
    WebCastBackendKind selected=WebCastBackendKind::None;
    WebCastSignalingObservation cloud,local;
    LocalWebCastServiceState localService=LocalWebCastServiceState::Disabled;
    std::uint16_t localPort=0;
    std::uint64_t localStartAttempts=0;
    std::uint32_t lastLocalStartError=0;
};
}
