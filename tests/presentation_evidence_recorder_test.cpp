#include "verification/PresentationEvidenceRecorder.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace {

bool Expect(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
    }
    return condition;
}

void SetEvidenceEnvironment(const std::string* value)
{
#ifdef _WIN32
    _putenv_s("NEARCAST_PRESENTATION_EVIDENCE_EVENTS", value ? value->c_str() : "");
#else
    if (value) {
        setenv("NEARCAST_PRESENTATION_EVIDENCE_EVENTS", value->c_str(), 1);
    } else {
        unsetenv("NEARCAST_PRESENTATION_EVIDENCE_EVENTS");
    }
#endif
}

std::vector<nlohmann::json> ReadJsonLines(const std::filesystem::path& path)
{
    std::ifstream stream(path);
    std::vector<nlohmann::json> lines;
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty()) {
            lines.push_back(nlohmann::json::parse(line));
        }
    }
    return lines;
}

} // namespace

int main()
{
    using nearcast::verification::PresentationEvidenceRecorder;
    using nearcast::verification::PresentationEvidenceSnapshot;

    bool ok = true;
    const auto root = std::filesystem::temp_directory_path() /
        ("nearcast-presentation-recorder-test-" + std::to_string(std::rand()));
    std::filesystem::create_directories(root);

    const auto disabledPath = root / "disabled.jsonl";
    SetEvidenceEnvironment(nullptr);
    auto disabled = PresentationEvidenceRecorder::FromEnvironment();
    ok &= Expect(!disabled.enabled(), "recorder must be disabled when the activation variable is absent");
    ok &= Expect(!disabled.Record(PresentationEvidenceSnapshot{}),
                 "disabled recorder must report that no diagnostic event was written");
    ok &= Expect(!std::filesystem::exists(disabledPath),
                 "disabled recorder must not create an evidence file");

    const auto enabledPath = root / "events.jsonl";
    const auto enabledPathText = enabledPath.string();
    SetEvidenceEnvironment(&enabledPathText);
    auto enabled = PresentationEvidenceRecorder::FromEnvironment();
    ok &= Expect(enabled.enabled(), "a non-empty activation path must enable the recorder");

    PresentationEvidenceSnapshot first;
    first.monotonicObservationUs = 123456;
    first.sourceEpoch = 7;
    first.sessionId = "session-\"quoted\"";
    first.deviceId = "device\\line\nvalue";
    first.values = {
        {"backendPipelineGeneration", 11},
        {"videoCodec", "h265"},
        {"playoutAvDeltaUs", -2500},
    };
    ok &= Expect(enabled.Record(first), "enabled recorder must write the first snapshot");

    PresentationEvidenceSnapshot second;
    second.monotonicObservationUs = 223456;
    second.sourceEpoch = 8;
    second.sessionId = "session-2";
    second.deviceId = "device-2";
    second.values = {{"videoInputFrames", 42}};
    ok &= Expect(enabled.Record(second), "enabled recorder must append an independent second snapshot");

    PresentationEvidenceSnapshot recovery;
    recovery.type = "RecoveryCompleted";
    recovery.monotonicObservationUs = 323456;
    recovery.sourceEpoch = 9;
    recovery.sessionId = "session-2";
    recovery.values = {
        {"recoveryScope", "SharedVideo"},
        {"recoveryAttempt", 1},
        {"presentationClockEpoch", 4},
        {"videoPipelineEpoch", 8},
        {"audioPipelineEpoch", 3},
        {"branchReattachCount", 2},
        {"baseTimeRebound", true},
        {"promotional", false},
    };
    ok &= Expect(enabled.Record(recovery),
                 "the recorder must serialize structured Recovery diagnostics");

    const auto lines = ReadJsonLines(enabledPath);
    ok &= Expect(lines.size() == 3, "each snapshot must occupy one independently parseable JSON line");
    if (lines.size() == 3) {
        ok &= Expect(lines[0].at("schema") == "nearcast.presentation.event/v1",
                     "event schema identity must survive serialization");
        ok &= Expect(lines[0].at("version") == 1, "event version must survive serialization");
        ok &= Expect(lines[0].at("type") == "legacy-runtime-snapshot",
                     "event type must survive serialization");
        ok &= Expect(lines[0].at("sourceEpoch") == 7, "source identity must survive serialization");
        ok &= Expect(lines[0].at("sessionId") == first.sessionId,
                     "quotes in identity fields must remain valid JSON");
        ok &= Expect(lines[0].at("deviceId") == first.deviceId,
                     "slashes and newlines in identity fields must remain valid JSON");
        ok &= Expect(lines[0].at("videoCodec") == "h265",
                     "copied diagnostic fields must survive serialization");
        ok &= Expect(lines[1].at("sourceEpoch") == 8,
                     "the second snapshot must not reuse the first snapshot identity");
        ok &= Expect(lines[2].at("type") == "RecoveryCompleted" &&
                         lines[2].at("recoveryScope") == "SharedVideo" &&
                         lines[2].at("videoPipelineEpoch") == 8 &&
                         lines[2].at("audioPipelineEpoch") == 3 &&
                         !lines[2].at("promotional").get<bool>(),
                     "Recovery evidence must preserve independent epochs and non-promotional identity");
    }

    const auto failurePath = root / "missing-parent" / "events.jsonl";
    const auto failurePathText = failurePath.string();
    SetEvidenceEnvironment(&failurePathText);
    auto failing = PresentationEvidenceRecorder::FromEnvironment();
    bool threw = false;
    bool wrote = true;
    try {
        wrote = failing.Record(first);
    } catch (...) {
        threw = true;
    }
    ok &= Expect(!threw, "recorder failure must never throw into the media diagnostics path");
    ok &= Expect(!wrote, "recorder failure must remain observable as a diagnostic false result");

    SetEvidenceEnvironment(nullptr);
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    return ok ? 0 : 1;
}
