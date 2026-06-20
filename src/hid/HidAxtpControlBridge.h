#pragma once

#include <cstdint>
#include <functional>

#include <nlohmann/json.hpp>

#include "media/protocol/media_host.hpp"
#include "core/protocol/generated/axtp_ids_generated.h"
#include "core/runtime/broker/basic_broker.hpp"

namespace hid {

using HidAxtpControlResult = axtp::mediahost::OpenStreamResult;

struct HidAxtpControlCallbacks {
    std::function<HidAxtpControlResult(axtp::mediahost::MediaKind, nlohmann::json)> openStream;
    std::function<HidAxtpControlResult(axtp::mediahost::MediaKind, nlohmann::json)> closeStream;
    std::function<HidAxtpControlResult(nlohmann::json)> requestKeyFrame;
    std::function<HidAxtpControlResult(std::uint16_t, const char*, nlohmann::json)> forwardRpc;
};

void RegisterHidAxtpControlMethods(
    axtp::BasicBroker<>& broker,
    HidAxtpControlCallbacks callbacks);

} // namespace hid
