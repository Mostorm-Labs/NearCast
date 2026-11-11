#include "sources/AxentInputProducer.h"

namespace nearcast::sources {
using namespace axent::input;

AxentInputProducer::AxentInputProducer(axent::AxentHost& host, std::string session,
                                     SourceDescriptor source)
    : host_(host), session_(std::move(session)), physicalGeneration_(source.physical_generation),
      relay_(std::move(source.capability),
          [this](const StreamOpenRequest& request) {
              if (host_.input_session_generation(session_) != physicalGeneration_)
                  return StreamOpenResult{StreamResult::Stale, {}, {}, 0, "INPUT_CONNECTION_CHANGED"};
              return host_.open_input_stream(session_, request);
          },
          [this](const StreamFrame& frame) {
              return host_.input_session_generation(session_) == physicalGeneration_ &&
                  host_.send_input_frame(session_, frame) == StreamResult::Accepted;
          },
          [this](const StreamHandle& handle, std::string& reason) {
              // Physical disconnect destroys the old AXTP owner. Never send
              // the old close on the replacement session.
              if (host_.input_session_generation(session_) != physicalGeneration_) {
                  ++disconnectedRetirements_;
                  return true;
              }
              const auto result = host_.close_input_stream(session_, handle, "requested");
              if (result == StreamResult::Accepted || result == StreamResult::Closed) return true;
              reason = "INPUT_CLEANUP_PENDING";
              return false;
          }), producer_(relay_) {}

const StreamCapability& AxentInputProducer::Capability() const noexcept { return producer_.capability(); }
StreamOpenResult AxentInputProducer::Open(const StreamOpenRequest& request) { return producer_.open(request); }
StreamResult AxentInputProducer::Send(const Packet& packet, std::string* reason) {
    const auto remote = Snapshot();
    if (remote.state != StreamState::Active) {
        if (reason) *reason = remote.last_reason.empty() ? "INPUT_NOT_ACTIVE" : remote.last_reason;
        return StreamResult::InvalidState;
    }
    return producer_.send(packet, reason);
}
StreamResult AxentInputProducer::Close(std::string reason) { return producer_.close(std::move(reason)); }
StreamRouteSnapshot AxentInputProducer::Snapshot() const {
    auto local = producer_.snapshot();
    // Retiring a disconnected local context is not a remote native-release ACK.
    local.native_release_confirmed -= disconnectedRetirements_;
    if (local.state == StreamState::Active) {
        const auto remote = host_.input_stream_snapshot(session_);
        if (host_.input_session_generation(session_) != physicalGeneration_ ||
            remote.state != StreamState::Active || remote.handle.stream_id != local.handle.stream_id ||
            remote.handle.generation != local.handle.generation) {
            local.state = StreamState::Blocked;
            local.last_reason = remote.last_reason.empty() ? "INPUT_CONTEXT_CHANGED" : remote.last_reason;
        }
    }
    return local;
}
} // namespace nearcast::sources
