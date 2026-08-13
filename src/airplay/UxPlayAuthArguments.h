#pragma once

#include "airplay/AirPlayAuthMode.h"

#include <string>
#include <vector>

inline std::vector<std::string> BuildUxPlayAuthArguments(
    AirPlayAuthMode mode,
    const std::string& credential)
{
    switch (mode) {
    case AirPlayAuthMode::None:
        return {};
    case AirPlayAuthMode::Pin:
        return credential.empty()
            ? std::vector<std::string>{"-pin"}
            : std::vector<std::string>{"-pin", credential};
    case AirPlayAuthMode::RandomPassword:
        return {"-pw"};
    case AirPlayAuthMode::FixedPassword:
        return {"-pw", credential};
    }
    return {};
}
