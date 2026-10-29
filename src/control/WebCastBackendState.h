#pragma once
#include "webcast/WebCastBackendObservation.h"
#include <nlohmann/json.hpp>

namespace nearcast::control {
nlohmann::json WebCastBackendCapability();
nlohmann::json ProjectWebCastBackend(const webcast::WebCastBackendObservation&);
bool ValidateWebCastBackendSnapshot(const nlohmann::json&);
}
