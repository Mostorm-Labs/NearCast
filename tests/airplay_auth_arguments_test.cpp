#include "airplay/UxPlayAuthArguments.h"

#include <iostream>
#include <string>
#include <vector>

namespace {

bool ExpectArguments(
    const char* name,
    AirPlayAuthMode mode,
    const std::string& credential,
    const std::vector<std::string>& expected)
{
    const auto actual = BuildUxPlayAuthArguments(mode, credential);
    if (actual == expected) {
        return true;
    }
    std::cerr << name << " produced unexpected UxPlay authentication arguments\n";
    return false;
}

} // namespace

int main()
{
    bool ok = true;
    ok &= ExpectArguments("default", AirPlayAuthMode::None, "", {});
    ok &= ExpectArguments("random pin", AirPlayAuthMode::Pin, "", {"-pin"});
    ok &= ExpectArguments("fixed pin", AirPlayAuthMode::Pin, "1234", {"-pin", "1234"});
    ok &= ExpectArguments("random password", AirPlayAuthMode::RandomPassword, "", {"-pw"});
    ok &= ExpectArguments("fixed password", AirPlayAuthMode::FixedPassword, "1234", {"-pw", "1234"});
    return ok ? 0 : 1;
}
