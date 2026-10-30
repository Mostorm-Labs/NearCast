#pragma once

#include "presentation/PresentationControl.h"
#include "webcast/TouchbackCodec.h"
#include "webcast/WebCastSignaling.h"
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace nearcast::webcast {

enum class TouchbackResult { Accepted, Applied, Stale, Busy, NotSupported, InvalidState };

struct TouchbackBinding {
    PeerKey peer;
    nearcast::presentation::PresentationControlTarget target;
    std::uint32_t epoch = 0;
    std::uint32_t nextSequence = 0;
    std::uint32_t nextOutgoingSequence = 0;
    bool enabled = false;
    bool awaitingResetAck = false;
    std::string bindingToken;
};

class WebCastTouchbackRouter {
public:
    bool Bind(const PeerKey&, const nearcast::presentation::PresentationControlTarget&, std::uint32_t epoch, std::string bindingToken = {});
    void Fence(const PeerKey&);
    TouchbackResult Accept(const PeerKey&, const TouchbackFrame&);
    std::optional<TouchbackFrame> BuildReset(const PeerKey&, std::uint32_t reason);
    std::optional<TouchbackBinding> Binding(const PeerKey&) const;
    std::vector<PeerKey> Peers() const;
    std::optional<TouchbackFrame> PrepareOutgoing(const nearcast::presentation::PresentationControlTarget&, TouchbackFrame);
private:
    std::map<std::pair<std::string, std::uint64_t>, TouchbackBinding> bindings_;
};

} // namespace nearcast::webcast
