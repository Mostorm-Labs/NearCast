#include "verification/PresentationEvidenceRecorder.h"

#include <cstdlib>
#include <fstream>
#include <system_error>
#include <utility>

namespace nearcast::verification {
namespace {

constexpr const char* kEventsEnvironment = "NEARCAST_PRESENTATION_EVIDENCE_EVENTS";

bool IsReservedField(const std::string& key)
{
    return key == "schema" || key == "version" || key == "type" ||
        key == "monotonicObservationUs" || key == "sourceEpoch" ||
        key == "sessionId" || key == "deviceId";
}

} // namespace

PresentationEvidenceRecorder PresentationEvidenceRecorder::FromEnvironment() noexcept
{
    try {
        const char* configuredPath = std::getenv(kEventsEnvironment);
        if (configuredPath == nullptr || configuredPath[0] == '\0') {
            return PresentationEvidenceRecorder{};
        }

        std::filesystem::path path(configuredPath);
        std::error_code error;
        const auto absolutePath = std::filesystem::absolute(path, error);
        if (!error) {
            path = absolutePath;
        }
        return PresentationEvidenceRecorder(std::move(path));
    } catch (...) {
        return PresentationEvidenceRecorder{};
    }
}

PresentationEvidenceRecorder::PresentationEvidenceRecorder(std::filesystem::path eventsPath) noexcept
    : eventsPath_(std::move(eventsPath))
{
}

bool PresentationEvidenceRecorder::enabled() const noexcept
{
    return !eventsPath_.empty();
}

bool PresentationEvidenceRecorder::Record(const PresentationEvidenceSnapshot& snapshot) noexcept
{
    if (!enabled()) {
        return false;
    }

    try {
        nlohmann::ordered_json event = {
            {"schema", "nearcast.presentation.event/v1"},
            {"version", 1},
            {"type", snapshot.type.empty() ? "legacy-runtime-snapshot" : snapshot.type},
            {"monotonicObservationUs", snapshot.monotonicObservationUs},
            {"sourceEpoch", snapshot.sourceEpoch},
            {"sessionId", snapshot.sessionId},
            {"deviceId", snapshot.deviceId},
        };

        if (snapshot.values.is_object()) {
            for (auto field = snapshot.values.cbegin(); field != snapshot.values.cend(); ++field) {
                if (!IsReservedField(field.key())) {
                    event[field.key()] = field.value();
                }
            }
        }

        const std::string line = event.dump();
        std::lock_guard<std::mutex> lock(mutex_);
        std::ofstream stream(eventsPath_, std::ios::binary | std::ios::app);
        if (!stream) {
            return false;
        }
        stream << line << '\n';
        stream.flush();
        return stream.good();
    } catch (...) {
        return false;
    }
}

} // namespace nearcast::verification
