#pragma once

#include <array>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace nearcast::control::detail {

inline constexpr std::array<std::string_view, 26> kMediaLifecycleShadowFlowFields = {
    "mediaLifecycleShadowEnabled",
    "mediaLifecycleShadowAvailable",
    "mediaLifecycleShadowOpenedEvents",
    "mediaLifecycleShadowClosedEvents",
    "mediaLifecycleShadowDuplicateOpenedEvents",
    "mediaLifecycleShadowUnknownClosedEvents",
    "mediaLifecycleShadowStaleClosedEvents",
    "mediaLifecycleShadowContractFrames",
    "mediaLifecycleShadowLegacyFrames",
    "mediaLifecycleShadowContractMatchedFrames",
    "mediaLifecycleShadowLegacyMatchedFrames",
    "mediaLifecycleShadowContractUnboundFrames",
    "mediaLifecycleShadowLegacyUnboundFrames",
    "mediaLifecycleShadowContractFramesWithoutDescriptor",
    "mediaLifecycleShadowLegacyFramesWithoutDescriptor",
    "mediaLifecycleShadowContractStaleFrames",
    "mediaLifecycleShadowLegacyStaleFrames",
    "mediaLifecycleShadowContractKindCodecMismatches",
    "mediaLifecycleShadowLegacyKindCodecMismatches",
    "mediaLifecycleShadowDeliveryDropEvents",
    "mediaLifecycleShadowDroppedFrames",
    "mediaLifecycleShadowDroppedBytes",
    "mediaLifecycleShadowSubscriptionClosedEvents",
    "mediaLifecycleShadowSubscriptionClosedWithActiveStreams",
    "mediaLifecycleShadowActiveStreams",
    "mediaLifecycleShadowFrameCountMismatchKeys",
};

inline void CopyMediaLifecycleShadowFlowFields(
    const nlohmann::json& raw,
    nlohmann::json& result)
{
    const auto enabled = raw.find("mediaLifecycleShadowEnabled");
    if (enabled == raw.end() || !enabled->is_boolean() || !enabled->get<bool>()) {
        return;
    }

    for (const auto field : kMediaLifecycleShadowFlowFields) {
        if (raw.contains(field)) {
            result[std::string(field)] = raw.at(field);
        }
    }
}

} // namespace nearcast::control::detail
