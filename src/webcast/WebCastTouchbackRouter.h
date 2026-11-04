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
enum class TouchbackStreamState { Fenced, Bound, Opening, Active, Closing, Unavailable };

struct TouchbackBinding {
    PeerKey peer;
    nearcast::presentation::PresentationControlTarget target;
    std::uint32_t streamId = 0;
    std::uint32_t canvasToken = 0;
    std::uint32_t geometryToken = 0;
    std::uint32_t epoch = 0;
    std::uint32_t nextSequence = 0;
    std::uint32_t nextOutgoingSequence = 0;
    bool enabled = false;
    std::string bindingToken;
    TouchbackStreamState state = TouchbackStreamState::Bound;
    std::string pendingCommandId;
    std::string requestedMode = "touch";
    std::string negotiatedMode;
    std::string revision;
};

class WebCastTouchbackRouter {
public:
    bool Bind(const PeerKey&, const nearcast::presentation::PresentationControlTarget&, std::uint32_t epoch, std::string bindingToken = {});
    void Fence(const PeerKey&);
    TouchbackResult Accept(const PeerKey&, const TouchbackFrame&);
    TouchbackStreamState State(const PeerKey&) const;
    bool BeginOpen(const PeerKey&, const std::string& commandId, const std::string& preferredMode);
    bool AcceptOpen(const PeerKey&, const std::string& commandId, std::uint32_t streamId, std::uint32_t epoch,
                    std::uint32_t canvasToken, std::uint32_t geometryToken, const std::string& acceptedMode,
                    const std::string& revision);
    bool BeginClose(const PeerKey&, const std::string& commandId);
    bool AcceptClose(const PeerKey&, const std::string& commandId, std::uint32_t epoch);
    std::optional<TouchbackFrame> BuildReset(const PeerKey&, std::uint32_t reason);
    std::optional<TouchbackBinding> Binding(const PeerKey&) const;
    std::vector<PeerKey> Peers() const;
    std::optional<TouchbackFrame> PrepareOutgoing(const nearcast::presentation::PresentationControlTarget&, TouchbackFrame);
private:
    std::map<std::pair<std::string, std::uint64_t>, TouchbackBinding> bindings_;
};

} // namespace nearcast::webcast
