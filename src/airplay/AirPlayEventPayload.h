#pragma once

#include <nlohmann/json.hpp>

namespace nearcast::airplay {

// UxPlay events cross a C callback boundary as JSON. Treat null or a value of
// the wrong type as an absent optional field so malformed diagnostics cannot
// terminate the AirPlay supervisor loop.
template <typename T>
T JsonValueOr(const nlohmann::json& object, const char* key, T fallback)
{
    if (!object.is_object()) {
        return fallback;
    }

    const auto value = object.find(key);
    if (value == object.end() || value->is_null()) {
        return fallback;
    }

    try {
        return value->get<T>();
    } catch (const nlohmann::json::exception&) {
        return fallback;
    }
}

} // namespace nearcast::airplay
