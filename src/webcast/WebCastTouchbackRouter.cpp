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
    bindings_[key(peer)] = TouchbackBinding{peer, target, epoch, 0, 0, true, false, std::move(bindingToken)};
    return true;
}

void WebCastTouchbackRouter::Fence(const PeerKey& peer) { bindings_.erase(key(peer)); }

TouchbackResult WebCastTouchbackRouter::Accept(const PeerKey& peer, const TouchbackFrame& frame) {
    auto it = bindings_.find(key(peer));
    if (it == bindings_.end()) return TouchbackResult::Stale;
    auto& binding = it->second;
    if (!binding.enabled) return TouchbackResult::Stale;
    if (frame.kind == TouchbackFrameKind::Reset) {
        if (frame.epoch <= binding.epoch) return TouchbackResult::Stale;
        binding.epoch = frame.epoch;
        binding.nextSequence = frame.sequence;
        binding.awaitingResetAck = false;
        return TouchbackResult::Applied;
    }
    if (frame.epoch != binding.epoch) return TouchbackResult::Stale;
    if (frame.kind == TouchbackFrameKind::ResetAck) {
        if (!binding.awaitingResetAck) return TouchbackResult::Stale;
        binding.awaitingResetAck = false;
        return TouchbackResult::Applied;
    }
    if (frame.kind == TouchbackFrameKind::Capability || frame.kind == TouchbackFrameKind::Bind || frame.kind == TouchbackFrameKind::Ack)
        return TouchbackResult::Applied;
    if (frame.kind != TouchbackFrameKind::Batch) return TouchbackResult::InvalidState;
    if (binding.awaitingResetAck) return TouchbackResult::Busy;
    if (frame.sequence < binding.nextSequence) return TouchbackResult::Applied;
    if (frame.sequence != binding.nextSequence) {
        binding.awaitingResetAck = true;
        return TouchbackResult::InvalidState;
    }
    if (frame.records.size() > 1024 || frame.records.size() > 0xffffffffu - binding.nextSequence) return TouchbackResult::Busy;
    binding.nextSequence += static_cast<std::uint32_t>(frame.records.size());
    return TouchbackResult::Accepted;
}

std::optional<TouchbackFrame> WebCastTouchbackRouter::BuildReset(const PeerKey& peer, std::uint32_t reason) {
    auto it = bindings_.find(key(peer));
    if (it == bindings_.end()) return std::nullopt;
    auto& binding = it->second;
    if (binding.epoch == std::numeric_limits<std::uint32_t>::max()) return std::nullopt;
    TouchbackFrame frame;
    frame.kind = TouchbackFrameKind::Reset;
    frame.epoch = ++binding.epoch;
    frame.sequence = 0;
    binding.awaitingResetAck = true;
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
        if (!(binding.target == target) || !binding.enabled || binding.awaitingResetAck) continue;
        frame.epoch = binding.epoch;
        frame.sequence = binding.nextOutgoingSequence;
        if (frame.kind == TouchbackFrameKind::Batch) {
            if (frame.records.empty() || frame.records.size() > 0xffffffffu - binding.nextOutgoingSequence) return std::nullopt;
            binding.nextOutgoingSequence += static_cast<std::uint32_t>(frame.records.size());
        }
        return frame;
    }
    return std::nullopt;
}
}
