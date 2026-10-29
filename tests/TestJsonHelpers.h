#pragma once

#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace nearcast::tests {

inline std::optional<std::string> JsonStringField(
    const nlohmann::json& object,
    std::string_view field)
{
    if (!object.is_object()) {
        return std::nullopt;
    }
    const auto value = object.find(std::string(field));
    if (value == object.end() || !value->is_string()) {
        return std::nullopt;
    }
    return value->get<std::string>();
}

} // namespace nearcast::tests
