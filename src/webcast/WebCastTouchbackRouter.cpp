#include "webcast/WebCastTouchbackRouter.h"
#include <limits>

namespace nearcast::webcast {
namespace {
std::pair<std::string, std::uint64_t> key(const PeerKey& peer) { return {peer.id, peer.generation}; }
}

bool WebCastTouchbackRouter::Bind(const PeerKey& peer,
                                  const nearcast::presentation::PresentationControlTarget& target,
                                  std::uint32_t epoch, std::string bindingToken) {
    if (peer.id.empty() || peer.generation == 0 || target.session.id.empty() || target.session.generation == 0 ||
        target.bindingGeneration == 0 || target.lifecycleGeneration == 0 || epoch == 0) return false;
    const auto existing = bindings_.find(key(peer));
    if (existing != bindings_.end() && existing->second.target == target) {
        if (existing->second.epoch == 0) existing->second.epoch = epoch;
        return true;
    }
    if (bindingToken.empty()) bindingToken = peer.id + ":" + std::to_string(peer.generation) + ":" + std::to_string(target.bindingGeneration) + ":" + std::to_string(target.lifecycleGeneration);
    if (existing != bindings_.end()) {
        if (existing->second.epoch == std::numeric_limits<std::uint32_t>::max()) return false;
        epoch = std::max(epoch, existing->second.epoch + 1);
    }
    bindings_[key(peer)] = TouchbackBinding{peer, target, target.slotId + 1U, 0, 0, epoch, 0, 0, true, std::move(bindingToken)};
    bindings_[key(peer)].state = TouchbackStreamState::Bound;
    return true;
}

void WebCastTouchbackRouter::Fence(const PeerKey& peer) { bindings_.erase(key(peer)); }

TouchbackResult WebCastTouchbackRouter::Accept(const PeerKey& peer, const TouchbackFrame& frame) {
    auto it = bindings_.find(key(peer));
    if (it == bindings_.end()) return TouchbackResult::Stale;
    auto& binding = it->second;
    if (!binding.enabled || binding.state != TouchbackStreamState::Active) return TouchbackResult::Stale;
    if (frame.streamId != binding.streamId) return TouchbackResult::Stale;
    if (frame.canvasToken != 0 || frame.geometryToken != 0) {
        if (binding.canvasToken == 0 && binding.geometryToken == 0) {
            binding.canvasToken = frame.canvasToken;
            binding.geometryToken = frame.geometryToken;
        } else if (binding.canvasToken != frame.canvasToken || binding.geometryToken != frame.geometryToken) {
            return TouchbackResult::Stale;
        }
    }
    if (frame.kind == TouchbackFrameKind::Reset) {
        if (frame.epoch <= binding.epoch) return TouchbackResult::Stale;
        binding.epoch = frame.epoch;
        binding.nextSequence = frame.sequence;
        // A remote reset fences both directions of this per-peer stream. The
        // receiver must not continue its outgoing sequence from the old
        // epoch, otherwise the sender's next frame is rejected as a gap.
        binding.nextOutgoingSequence = 0;
        return TouchbackResult::Applied;
    }
    if (frame.epoch != binding.epoch) return TouchbackResult::Stale;
    if (frame.kind == TouchbackFrameKind::Capability || frame.kind == TouchbackFrameKind::Bind)
        return TouchbackResult::Applied;
    if (frame.kind != TouchbackFrameKind::Batch) return TouchbackResult::InvalidState;
    if (frame.sequence < binding.nextSequence) return TouchbackResult::Applied;
    if (frame.sequence != binding.nextSequence) {
        return TouchbackResult::InvalidState;
    }
    if (frame.records.size() > 1024 || frame.records.size() > 0xffffffffu - binding.nextSequence) return TouchbackResult::Busy;
    ++binding.nextSequence;
    return TouchbackResult::Accepted;
}

TouchbackStreamState WebCastTouchbackRouter::State(const PeerKey& peer) const {
    const auto it = bindings_.find(key(peer));
    return it == bindings_.end() ? TouchbackStreamState::Fenced : it->second.state;
}

bool WebCastTouchbackRouter::BeginOpen(const PeerKey& peer, const std::string& commandId, const std::string& preferredMode) {
    auto it = bindings_.find(key(peer));
    if (it == bindings_.end() || commandId.empty() || (preferredMode != "touch" && preferredMode != "mouse") ||
        (it->second.state != TouchbackStreamState::Bound && it->second.state != TouchbackStreamState::Unavailable)) return false;
    it->second.pendingCommandId = commandId;
    it->second.requestedMode = preferredMode;
    it->second.state = TouchbackStreamState::Opening;
    return true;
}

bool WebCastTouchbackRouter::AcceptOpen(const PeerKey& peer, const std::string& commandId, std::uint32_t streamId,
                                        std::uint32_t epoch, std::uint32_t canvasToken, std::uint32_t geometryToken,
                                        const std::string& acceptedMode, const std::string& revision) {
    auto it = bindings_.find(key(peer));
    if (it == bindings_.end() || it->second.state != TouchbackStreamState::Opening ||
        commandId != it->second.pendingCommandId || streamId == 0 || epoch == 0 ||
        (acceptedMode != "touch" && acceptedMode != "mouse") || revision.empty()) return false;
    auto& binding = it->second;
    binding.streamId = streamId; binding.epoch = epoch; binding.canvasToken = canvasToken; binding.geometryToken = geometryToken;
    binding.nextSequence = 0; binding.nextOutgoingSequence = 0; binding.negotiatedMode = acceptedMode; binding.revision = revision;
    binding.pendingCommandId.clear(); binding.state = TouchbackStreamState::Active;
    return true;
}

bool WebCastTouchbackRouter::BeginClose(const PeerKey& peer, const std::string& commandId) {
    auto it = bindings_.find(key(peer));
    if (it == bindings_.end() || commandId.empty() || it->second.state != TouchbackStreamState::Active) return false;
    it->second.pendingCommandId = commandId; it->second.state = TouchbackStreamState::Closing; return true;
}

bool WebCastTouchbackRouter::AcceptClose(const PeerKey& peer, const std::string& commandId, std::uint32_t epoch) {
    auto it = bindings_.find(key(peer));
    if (it == bindings_.end() || it->second.state != TouchbackStreamState::Closing ||
        commandId != it->second.pendingCommandId || epoch != it->second.epoch) return false;
    it->second.pendingCommandId.clear(); it->second.state = TouchbackStreamState::Bound; it->second.nextSequence = 0; it->second.nextOutgoingSequence = 0;
    it->second.negotiatedMode.clear(); it->second.revision.clear(); return true;
}

std::optional<TouchbackFrame> WebCastTouchbackRouter::BuildReset(const PeerKey& peer, std::uint32_t reason) {
    auto it = bindings_.find(key(peer));
    if (it == bindings_.end()) return std::nullopt;
    auto& binding = it->second;
    if (binding.epoch == std::numeric_limits<std::uint32_t>::max()) return std::nullopt;
    TouchbackFrame frame;
    frame.kind = TouchbackFrameKind::Reset;
    frame.streamId = binding.streamId;
    frame.epoch = ++binding.epoch;
    frame.sequence = 0;
    binding.nextSequence = 0;
    binding.nextOutgoingSequence = 0;
    frame.controlPayload = {static_cast<std::uint8_t>(reason), 0, 0, 0};
    return frame;
}

std::optional<TouchbackBinding> WebCastTouchbackRouter::Binding(const PeerKey& peer) const {
    auto it = bindings_.find(key(peer));
    if (it == bindings_.end()) return std::nullopt;
    return it->second;
}
std::vector<PeerKey> WebCastTouchbackRouter::Peers() const {
    std::vector<PeerKey> result; result.reserve(bindings_.size());
    for (const auto& entry : bindings_) result.push_back(entry.second.peer);
    return result;
}
std::optional<TouchbackFrame> WebCastTouchbackRouter::PrepareOutgoing(
    const nearcast::presentation::PresentationControlTarget& target, TouchbackFrame frame) {
    for (auto& entry : bindings_) {
        auto& binding = entry.second;
        if (!(binding.target == target) || !binding.enabled || binding.state != TouchbackStreamState::Active) continue;
        frame.epoch = binding.epoch;
        frame.streamId = binding.streamId;
        frame.canvasToken = binding.canvasToken;
        frame.geometryToken = binding.geometryToken;
        frame.sequence = binding.nextOutgoingSequence;
        if (frame.kind == TouchbackFrameKind::Batch) {
            if (frame.records.empty() || binding.nextOutgoingSequence == 0xffffffffu) return std::nullopt;
            ++binding.nextOutgoingSequence;
        }
        return frame;
    }
    return std::nullopt;
}
}
