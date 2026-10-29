#include "media/gstreamer/presentation/AudioDiagnosticCapture.h"
#include <windows.h>
#include <atomic>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <thread>

using namespace nearcast::media::gstreamer::presentation;
namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::string Read(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary); return {std::istreambuf_iterator<char>(file), {}};
}
bool Admit(const std::shared_ptr<AudioDiagnosticCapture>& capture, AudioCaptureRecord record,
           const std::vector<std::uint8_t>& bytes) {
    for (unsigned n = 0; n < 100 && capture->Active(); ++n) {
        if (capture->Record(record, bytes.data(), bytes.size())) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}
}
int main() {
    try {
        SetEnvironmentVariableW(L"NEARCAST_AUDIO_CAPTURE_DIR", nullptr);
        Check(!AudioDiagnosticCapture::FromEnvironment("disabled"), "capture must be disabled by default");
        SetEnvironmentVariableW(L"NEARCAST_AUDIO_CAPTURE_DIR", L"");
        Check(!AudioDiagnosticCapture::FromEnvironment("empty-disabled"), "empty capture directory must disable capture");
        SetEnvironmentVariableW(L"NEARCAST_AUDIO_CAPTURE_DIR", nullptr);
        AudioCaptureOptions options;
        options.directory = std::filesystem::temp_directory_path() / "NearCast-audio-capture-tests";
        options.seconds = 2;
        auto invalid = options; invalid.seconds = 121;
        bool rejected = false; try { AudioDiagnosticCapture::Create(invalid, "bad"); } catch (...) { rejected = true; }
        Check(rejected, "invalid limits must be rejected");
        invalid = options; invalid.directory = "relative"; rejected = false;
        try { AudioDiagnosticCapture::Create(invalid, "bad"); } catch (...) { rejected = true; }
        Check(rejected, "relative capture path must be rejected");
        SetEnvironmentVariableW(L"NEARCAST_AUDIO_CAPTURE_DIR", options.directory.c_str());
        SetEnvironmentVariableW(L"NEARCAST_AUDIO_CAPTURE_SECONDS", L"");
        auto defaultDuration = AudioDiagnosticCapture::FromEnvironment("empty-seconds");
        Check(bool(defaultDuration), "empty capture seconds must use the default limit");
        defaultDuration->Stop();
        SetEnvironmentVariableW(L"NEARCAST_AUDIO_CAPTURE_DIR", nullptr);
        SetEnvironmentVariableW(L"NEARCAST_AUDIO_CAPTURE_SECONDS", nullptr);
        auto capture = AudioDiagnosticCapture::Create(options, "exact");
        AudioCaptureRecord record; record.stage = "before-mixer"; record.format = "S16LE";
        record.rate = 48000; record.channels = 2; record.frames = 64;
        record.pts = 18446744073709551614ULL; record.branchId = 9; record.pipelineEpoch = 2;
        std::vector<std::uint8_t> bytes(256); for (std::size_t n = 0; n < bytes.size(); ++n) bytes[n] = std::uint8_t(n);
        Check(Admit(capture, record, bytes), "first PCM capture admitted");
        auto second = bytes; second[0] = 99; record.stage = "after-mixer";
        Check(Admit(capture, record, second), "second PCM capture admitted");
        const auto directory = capture->Directory(); capture->Stop();
        Check(!capture->Record(record), "late callbacks after stop must be fenced"); capture->Stop();
        const auto pcm = Read(directory / "audio.pcm");
        Check(pcm.size() == 512, "PCM byte count preserved");
        Check(std::equal(bytes.begin(), bytes.end(), reinterpret_cast<const std::uint8_t*>(pcm.data())), "first PCM block bit exact");
        Check(std::equal(second.begin(), second.end(), reinterpret_cast<const std::uint8_t*>(pcm.data()) + 256), "second PCM block bit exact");
        const auto rows = Read(directory / "records.jsonl");
        Check(rows.find("18446744073709551614") != std::string::npos && rows.find("\"pcmOffset\":256") != std::string::npos,
              "timestamps and byte offsets retain full precision");
        Check(Read(directory / "summary.json").find("\"writtenBlocks\":2") != std::string::npos, "joined writer closes summary");
        options.maxBytes = 8192; auto bounded = AudioDiagnosticCapture::Create(options, "byte-limit");
        Check(Admit(bounded, record, bytes), "bounded first block admitted");
        bounded->Record(record, bytes.data(), bytes.size()); bounded->Stop();
        Check(Read(bounded->Directory() / "summary.json").find("byte-limit") != std::string::npos, "byte limit includes metadata");
        options.maxBytes = 1024 * 1024; options.seconds = 1;
        auto timed = AudioDiagnosticCapture::Create(options, "time-limit");
        for (unsigned n = 0; n < 140 && timed->Active(); ++n) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        Check(!timed->Active(), "idle recording expires without more media callbacks"); timed->Stop();
        Check(Read(timed->Directory() / "summary.json").find("time-limit") != std::string::npos, "wall-clock expiry recorded");
        options.seconds = 2; options.queueBytes = 4096;
        auto overflow = AudioDiagnosticCapture::Create(options, "queue-limit");
        std::vector<std::uint8_t> large(8192);
        Check(!overflow->Record(record, large.data(), large.size()), "oversized queued block rejected without blocking");
        overflow->Stop();
        Check(Read(overflow->Directory() / "summary.json").find("\"rejectedBlocks\":1") != std::string::npos,
              "capture loss is explicit, never represented as lossless evidence");
        options.queueBytes = 4U * 1024U * 1024U; options.maxBytes = 16U * 1024U * 1024U; options.seconds = 10;
        auto concurrent = AudioDiagnosticCapture::Create(options, "concurrent");
        std::atomic<unsigned> admitted{0}; std::vector<std::thread> producers;
        for (unsigned producer = 0; producer < 4; ++producer) producers.emplace_back([&, producer] {
            auto r = record; r.branchId = producer;
            for (unsigned n = 0; n < 200; ++n) {
                if (concurrent->Record(r, bytes.data(), bytes.size())) ++admitted;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        for (auto& producer : producers) producer.join(); concurrent->Stop();
        Check(admitted == 800 && Read(concurrent->Directory() / "summary.json").find("\"writtenBlocks\":800") != std::string::npos,
              "concurrent real-time paced producers do not lose records to the file writer");
        Check(Read(concurrent->Directory() / "audio.pcm").size() == 800 * bytes.size(), "concurrent payloads retained exactly");
        auto closing = AudioDiagnosticCapture::Create(options, "concurrent-stop");
        std::thread late([&] { for (unsigned n = 0; n < 10000; ++n) closing->Record(record, bytes.data(), bytes.size()); });
        std::this_thread::sleep_for(std::chrono::milliseconds(1)); closing->Stop(); late.join(); closing->Stop();
        Check(!closing->Record(record), "concurrent closure fences subsequent publication");
        std::cout << "Audio capture: opt-in, PCM integrity, uint64, bounded memory/disk/time, stop fence passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
