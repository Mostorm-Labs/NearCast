#include "airplay/AirPlayProtocolService.h"
#include <atomic>
#include <array>
#include <chrono>
#include <csignal>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

using namespace nearcast::airplay;
namespace {
std::atomic<bool> interrupted{false};
void signalStop(int) { interrupted.store(true); }
std::string quote(const std::string& text) {
    std::ostringstream out; out << '"';
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') out << '\\' << static_cast<char>(c);
        else if (c < 32) { const char hex[] = "0123456789abcdef"; out << "\\u00" << hex[c >> 4] << hex[c & 15]; }
        else out << static_cast<char>(c);
    }
    return out.str() + '"';
}
std::string peerKey(const ProtocolSession& s) {
    const char h[] = "0123456789abcdef"; std::string result;
    for (auto b : s.verifiedPeerKey) { result += h[b >> 4]; result += h[b & 15]; } return result;
}
struct Observer final : ProtocolObserver {
    explicit Observer(unsigned capacity) : capacity(capacity) {}
    unsigned capacity;
    std::mutex mutex;
    std::set<uint64_t> live;
    std::atomic<uint64_t> admitted{0}, refused{0}, ended{0}, resets{0};
    struct Event { const char* kind{}; uint64_t id{}, generation{}, unixMs{}; int code{}; std::array<char, 256> text{}; };
    std::array<Event, 64> events{};
    size_t eventCount{};
    uint64_t eventDrops{};
    void enqueue(const char* kind, const ProtocolSession* s, int code, const char* text) noexcept {
        // Called with mutex held; bounded copy only. Never write a file/console on a protocol worker.
        if (eventCount == events.size()) { ++eventDrops; return; }
        auto& e = events[eventCount++]; e = {}; e.kind = kind; e.code = code;
        e.unixMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
        if (s) { e.id = s->id; e.generation = s->generation; }
        if (text) for (size_t i = 0; i + 1 < e.text.size() && text[i]; ++i) e.text[i] = text[i];
    }
    bool admit(const ProtocolSession& s) noexcept override {
        std::lock_guard<std::mutex> lock(mutex);
        if (live.size() >= capacity) { ++refused; enqueue("refused", &s, 453, nullptr); return false; }
        live.insert(s.id); ++admitted; enqueue("admitted", &s, 0, s.claimedName.c_str()); return true;
    }
    void closed(const ProtocolSession& s) noexcept override {
        std::lock_guard<std::mutex> lock(mutex); live.erase(s.id); ++ended; enqueue("closed", &s, 0, nullptr);
    }
    void discontinuity(const ProtocolSession& s, const char* kind, int reason) noexcept override {
        std::lock_guard<std::mutex> lock(mutex); if (reason) ++resets; enqueue("discontinuity", &s, reason, kind);
    }
    // Media payload is not recorded/copied/decoded; service snapshots provide counters.
    void diagnostic(int level, const char* text) noexcept override {
        std::lock_guard<std::mutex> lock(mutex);
        enqueue("diagnostic", nullptr, level, text);
    }
    void drain() {
        std::array<Event, 64> copy; size_t count; uint64_t dropped;
        { std::lock_guard<std::mutex> lock(mutex); copy = events; count = eventCount; eventCount = 0; dropped = eventDrops; }
        for (size_t i = 0; i < count; ++i) {
            const auto& e = copy[i];
            std::cout << "{\"event\":" << quote(e.kind) << ",\"id\":\"" << e.id << "\",\"generation\":\"" << e.generation
                      << "\",\"unixMs\":" << e.unixMs << ",\"code\":" << e.code << ",\"detail\":" << quote(e.text.data()) << "}\n";
        }
        if (dropped) std::cout << "{\"event\":\"event-overflow\",\"totalDropped\":" << dropped << "}\n";
    }
};
void sample(AirPlayProtocolService& service, Observer& observer, uint64_t elapsedMs) {
    auto rows = service.snapshots();
    observer.drain();
    std::cout << "{\"event\":\"sample\",\"elapsedMs\":" << elapsedMs << ",\"active\":" << rows.size()
              << ",\"admitted\":" << observer.admitted.load() << ",\"refused\":" << observer.refused.load()
              << ",\"closed\":" << observer.ended.load() << ",\"sessions\":[";
    bool comma = false;
    for (const auto& r : rows) {
        if (comma) std::cout << ','; comma = true;
        std::cout << "{\"id\":\"" << r.session.id << "\",\"generation\":\"" << r.session.generation
                  << "\",\"verifiedPeerKey\":" << quote(peerKey(r.session)) << ",\"claimedName\":" << quote(r.session.claimedName)
                  << ",\"claimedDeviceId\":" << quote(r.session.claimedDeviceId) << ",\"audioUnits\":\"" << r.audioUnits
                  << "\",\"videoUnits\":\"" << r.videoUnits << "\",\"audioBytes\":\"" << r.audioBytes
                  << "\",\"videoBytes\":\"" << r.videoBytes << "\",\"ct\":" << unsigned(r.audio.compressionType)
                  << ",\"samplesPerFrame\":" << r.audio.samplesPerFrame << ",\"audioFormat\":\"" << r.audio.audioFormat
                  << "\",\"sampleRate\":" << r.audio.sampleRate << ",\"videoCodec\":" << int(r.video.codec)
                  << ",\"sourceWidth\":" << r.video.sourceWidth << ",\"sourceHeight\":" << r.video.sourceHeight
                  << ",\"displayWidth\":" << r.video.displayWidth << ",\"displayHeight\":" << r.video.displayHeight
                  << ",\"sizeValid\":" << (r.video.sizeValid ? "true" : "false")
                  << ",\"lastAudioLocalNtpNs\":\"" << r.lastAudioLocalNs << "\",\"lastAudioRemoteNtpNs\":\"" << r.lastAudioRemoteNs
                  << "\",\"lastVideoLocalNtpNs\":\"" << r.lastVideoLocalNs << "\",\"lastVideoRemoteNtpNs\":\"" << r.lastVideoRemoteNs
                  << "\",\"audioTimeValid\":" << (r.audioTimeValid ? "true" : "false")
                  << ",\"videoTimeValid\":" << (r.videoTimeValid ? "true" : "false")
                  << ",\"flushes\":\"" << r.flushes << "\",\"resets\":\"" << r.resets << "\"}";
    }
    std::cout << "]}\n" << std::flush;
}
unsigned parseUnsigned(const std::string& value) {
    size_t consumed{}; auto n = std::stoul(value, &consumed);
    if (consumed != value.size() || value.empty() || value[0] == '-' || n > 65535) throw std::runtime_error("invalid numeric argument");
    return static_cast<unsigned>(n);
}
}
int main(int argc, char** argv) {
    try {
        AirPlayProtocolService::Config config; unsigned seconds = 600; bool run = false, nameSpecified = false;
        for (int i = 1; i < argc; ++i) {
            std::string option = argv[i];
            if (option == "--help") {
                std::cout << "AirPlayProtocolProbe --run --name <unique receiver name> --key-file <private PEM path> "
                             "[--capacity 1|4|9|16] [--seconds 1..600] [--port 0..65535] [--device-id XX:XX:XX:XX:XX:XX]\n"
                             "One name, headless mirroring metadata only; no audio/video playback or recording. "
                             "Probe rejects new logical sessions when full; not product FIFO. Never use the live receiver's name/key.\n";
                return 0;
            }
            if (option == "--run") { run = true; continue; }
            if (i + 1 >= argc) throw std::runtime_error("missing argument value");
            const std::string value = argv[++i];
            if (option == "--name") { config.name = value; nameSpecified = true; }
            else if (option == "--key-file") config.keyFile = value;
            else if (option == "--capacity") config.capacityPreset = parseUnsigned(value);
            else if (option == "--seconds") seconds = parseUnsigned(value);
            else if (option == "--port") config.port = static_cast<unsigned short>(parseUnsigned(value));
            else if (option == "--device-id") config.receiverDeviceId = value;
            else throw std::runtime_error("unknown option: " + option);
        }
        if (!run || !nameSpecified || config.name.empty() || config.keyFile.empty() || !seconds || seconds > 600 ||
            !AirPlayProtocolService::transportBudget(config.capacityPreset))
            throw std::runtime_error("explicit --run/--name/--key-file and valid capacity/duration required; see --help");
        config.advertise = true;
        Observer observer(config.capacityPreset); AirPlayProtocolService service(observer); std::string error;
        if (!service.start(config, error)) throw std::runtime_error(error);
        std::signal(SIGINT, signalStop); std::signal(SIGTERM, signalStop);
        const auto start = std::chrono::steady_clock::now();
        const auto wallMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        std::cout << "{\"event\":\"started\",\"unixMs\":" << wallMs << ",\"name\":" << quote(config.name)
                  << ",\"port\":" << service.port() << ",\"capacity\":" << config.capacityPreset
                  << ",\"transportBudget\":" << AirPlayProtocolService::transportBudget(config.capacityPreset)
                  << ",\"maxSeconds\":" << seconds << ",\"outputOwner\":\"metadata-only\"}\n";
        while (!interrupted) {
            if (!service.running()) throw std::runtime_error("protocol listener exited or discovery registration failed");
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            sample(service, observer, static_cast<uint64_t>(elapsed));
            if (elapsed >= seconds * 1000) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        service.stop();
        observer.drain();
        std::cout << "{\"event\":\"finished\",\"reason\":\"" << (interrupted ? "interrupted" : "time-limit")
                  << "\",\"admitted\":" << observer.admitted.load() << ",\"closed\":" << observer.ended.load()
                  << ",\"hardwareResult\":\"requires operator interpretation\"}\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "probe-error: " << error.what() << '\n'; return 1;
    }
}
