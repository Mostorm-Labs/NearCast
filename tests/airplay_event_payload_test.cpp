#include <iostream>
#include <string>

#include <nlohmann/json.hpp>

#include "airplay/AirPlayEventPayload.h"

namespace {

int failures = 0;

void Expect(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

} // namespace

int main()
{
    using nearcast::airplay::JsonValueOr;

    const nlohmann::json payload = {
        {"device", nullptr},
        {"sessionId", 17},
        {"enabled", true},
        {"name", "NT10"},
    };

    Expect(JsonValueOr(payload, "device", std::string("fallback")) == "fallback",
           "a null string field must use its fallback");
    Expect(JsonValueOr(payload, "sessionId", std::string("current")) == "current",
           "a wrong-type string field must use its fallback");
    Expect(JsonValueOr(payload, "missing", 42) == 42,
           "a missing field must use its fallback");
    Expect(JsonValueOr(payload, "enabled", false),
           "a valid boolean field must be returned");
    Expect(JsonValueOr(payload, "name", std::string()) == "NT10",
           "a valid string field must be returned");
    Expect(JsonValueOr(nlohmann::json::array(), "name", std::string("fallback")) == "fallback",
           "a non-object payload must use its fallback");

    if (failures != 0) {
        return 1;
    }
    std::cout << "AirPlay event payload tests passed\n";
    return 0;
}
