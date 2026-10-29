#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

#include <nlohmann/json.hpp>

namespace nearcast::verification {

struct PresentationEvidenceSnapshot {
    std::string type = "legacy-runtime-snapshot";
    std::int64_t monotonicObservationUs = 0;
    std::uint64_t sourceEpoch = 0;
    std::string sessionId;
    std::string deviceId;
    nlohmann::json values = nlohmann::json::object();
};

class PresentationEvidenceRecorder final {
public:
    static PresentationEvidenceRecorder FromEnvironment() noexcept;

    PresentationEvidenceRecorder() = default;
    explicit PresentationEvidenceRecorder(std::filesystem::path eventsPath) noexcept;

    PresentationEvidenceRecorder(const PresentationEvidenceRecorder&) = delete;
    PresentationEvidenceRecorder& operator=(const PresentationEvidenceRecorder&) = delete;

    [[nodiscard]] bool enabled() const noexcept;
    [[nodiscard]] bool Record(const PresentationEvidenceSnapshot& snapshot) noexcept;

private:
    std::filesystem::path eventsPath_;
    mutable std::mutex mutex_;
};

} // namespace nearcast::verification
