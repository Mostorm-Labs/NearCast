#pragma once

#include "axent/host/axent_host.hpp"
#include "sources/UnifiedInputStreamOwner.h"

namespace nearcast::sources {

// Serial owner-side adapter. All callbacks use the exact existing media lease;
// no endpoint RPC bridge or second physical session is created.
class AxentInputProducer final : public UnifiedInputProducer {
public:
    AxentInputProducer(axent::AxentHost&, std::string session,
                       axent::input::SourceDescriptor);
    const axent::input::StreamCapability& Capability() const noexcept override;
    axent::input::StreamOpenResult Open(const axent::input::StreamOpenRequest&) override;
    axent::input::StreamResult Send(const axent::input::Packet&, std::string*) override;
    axent::input::StreamResult Close(std::string) override;
    axent::input::StreamRouteSnapshot Snapshot() const override;
private:
    axent::AxentHost& host_;
    std::string session_;
    std::uint64_t physicalGeneration_;
    std::size_t disconnectedRetirements_ = 0;
    axent::input::InputStreamRelay relay_;
    axent::input::InputStreamProducer producer_;
};

} // namespace nearcast::sources
