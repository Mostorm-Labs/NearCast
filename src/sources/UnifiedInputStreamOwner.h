#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>

#include "axent/input/input_route.hpp"
#include "presentation/PresentationControl.h"
#include "ui/PresentationControls.h"

namespace nearcast::sources {

enum class UnifiedInputState { Unbound, Preparing, Active, Paused, Closing, Blocked, Retired, Faulted };

struct UnifiedInputBinding {
    presentation::PresentationControlTarget target;
    std::string authenticatedSession;
    std::string sourceBindingId;
    std::string runtimeInstanceId;
};

struct UnifiedInputSnapshot {
    UnifiedInputState state = UnifiedInputState::Unbound;
    std::uint32_t streamId = 0;
    std::uint64_t generation = 0;
    std::uint64_t forwardedFrames = 0;
    std::uint64_t nativeReleaseAttempts = 0;
    std::uint64_t nativeReleaseConfirmed = 0;
    std::size_t maxContacts = 0;
    axent::input::Limits limits;
    std::vector<std::string> inputTypes;
    std::string diagnosticReason;
};

// Descriptor from device integration or the explicit NA20 default compatibility
// policy. A compatibility reference is local, not a device-reported identity.
struct UnifiedInputSource {
    axent::input::StreamCapability capability;
    std::uint64_t physicalGeneration = 0;
};

// Product-facing seam for an authenticated AXTP input stream.  NearCast owns
// the target/gate policy; the implementation owns the transport session and
// uses only Axent contracts.  Keeping this seam here lets the same owner be
// used by the existing WebCast test producer and by an Axent/NA20 provider.
class UnifiedInputProducer {
public:
    virtual ~UnifiedInputProducer() = default;
    virtual const axent::input::StreamCapability& Capability() const noexcept = 0;
    virtual axent::input::StreamOpenResult Open(const axent::input::StreamOpenRequest&) = 0;
    virtual axent::input::StreamResult Send(const axent::input::Packet&, std::string*) = 0;
    virtual axent::input::StreamResult Close(std::string) = 0;
    virtual axent::input::StreamRouteSnapshot Snapshot() const = 0;
};

class UnifiedInputProducerAdapter final : public UnifiedInputProducer {
public:
    explicit UnifiedInputProducerAdapter(axent::input::InputStreamProducer& producer);
    const axent::input::StreamCapability& Capability() const noexcept override;
    axent::input::StreamOpenResult Open(const axent::input::StreamOpenRequest&) override;
    axent::input::StreamResult Send(const axent::input::Packet&, std::string*) override;
    axent::input::StreamResult Close(std::string) override;
    axent::input::StreamRouteSnapshot Snapshot() const override;
private:
    axent::input::InputStreamProducer& producer_;
};

class UnifiedInputStreamOwner {
public:
    explicit UnifiedInputStreamOwner(UnifiedInputProducer& producer);

    static std::optional<UnifiedInputSource> SourceFromCapability(
        const axent::input::StreamCapability& capability,
        std::uint64_t physicalGeneration);

    bool Bind(UnifiedInputBinding binding);
    bool Enable(nearcast::ui::TouchbackInputMode mode=nearcast::ui::TouchbackInputMode::Native);
    bool Send(const nearcast::ui::PresentationTouchSample& sample);
    // Window inactivity cancels held contacts but retains the AXTP stream.
    bool SetWindowActive(bool active, std::uint64_t timeUs);
    // Source/geometry invalidation closes ownership before a new binding/open.
    bool Pause(std::string reason);
    bool Resume();
    bool Retire();
    UnifiedInputState State() const noexcept;
    UnifiedInputSnapshot Snapshot() const;

private:
    bool Open();
    bool Close(std::string reason);
    UnifiedInputProducer& producer_;
    UnifiedInputBinding binding_;
    UnifiedInputState state_ = UnifiedInputState::Unbound;
    std::string diagnosticReason_;
    bool bound_ = false;
    nearcast::ui::TouchbackInputMode mode_=nearcast::ui::TouchbackInputMode::Native;
    std::uint32_t nextSequence_ = 1;
    bool windowPaused_ = false;
    std::size_t maxContacts_ = 0;
    axent::input::Limits limits_;
    axent::input::Mouse mouse_;
    bool mouseActive_=false;
    std::uint64_t resumedAtUs_ = 0, lastTimeUs_ = 0;
    std::map<std::uint16_t, axent::input::Contact> contacts_;
};

} // namespace nearcast::sources
