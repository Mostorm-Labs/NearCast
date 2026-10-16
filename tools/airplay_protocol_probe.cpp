#include "airplay/AirPlayProtocolService.h"
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
#include "airplay/AirPlayReceiverProvider.h"
#include "media/gstreamer/GStreamerRuntime.h"
#endif
#include <atomic>
#include <array>
#include <chrono>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

using namespace nearcast::airplay;
namespace {
std::atomic<bool> interrupted{false};
void signalStop(int) { interrupted.store(true); }
template<class T, size_t N> const char* label(T value, const char* const (&labels)[N]) {
    const auto index = static_cast<size_t>(value);
    return index < N ? labels[index] : "other";
}
constexpr const char* stages[] = {"none", "opened", "request", "response", "closed"};
constexpr const char* methods[] = {"none", "GET", "POST", "OPTIONS", "SETUP", "RECORD", "TEARDOWN", "FLUSH", "GET_PARAMETER", "SET_PARAMETER", "PUT", "other"};
constexpr const char* paths[] = {"none", "info", "pair-setup", "pair-verify", "fp-setup", "pair-pin-start", "pair-setup-pin", "feedback", "stream", "server-info", "fp-setup2", "other"};
constexpr const char* protocols[] = {"none", "RTSP/1.0", "HTTP/1.1", "other"};
std::string quote(const std::string& text) {
    std::ostringstream out; out << '"';
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') out << '\\' << static_cast<char>(c);
        else if (c < 32) { const char hex[] = "0123456789abcdef"; out << "\\u00" << hex[c >> 4] << hex[c & 15]; }
        else out << static_cast<char>(c);
    }
    return out.str() + '"';
}
struct Observer final : ProtocolObserver {
    explicit Observer(unsigned capacity) : capacity(capacity) {}
    unsigned capacity;
    std::mutex mutex;
    std::set<uint64_t> live;
    std::atomic<uint64_t> admitted{0}, refused{0}, ended{0}, resets{0};
    struct Event { const char* kind{}; uint64_t id{}, generation{}, unixMs{}, authCandidate{}, authChallenge{}; int code{}; std::array<char, 256> text{}; ProtocolControlDiagnostic control; };
    std::array<Event, 64> events{};
    size_t eventCount{};
    uint64_t eventDrops{};
    std::array<ProtocolPasswordChallenge, 52> passwords{};
    uint64_t passwordVersion{};
    void passwordRequired(const ProtocolPasswordChallenge& p) noexcept override {
        std::lock_guard<std::mutex> lock(mutex);
        for (auto& slot : passwords) if (!slot.challengeId || slot.candidateId == p.candidateId) {
            slot = p; ++passwordVersion;
            if (auto* event = enqueue("password-required", nullptr, 0, nullptr)) { event->authCandidate = p.candidateId; event->authChallenge = p.challengeId; }
            return;
        }
        ++eventDrops; // Never put secrets in diagnostic events, including overflow.
    }
    void passwordDismissed(uint64_t candidate, uint64_t challenge) noexcept override {
        std::lock_guard<std::mutex> lock(mutex);
        for (auto& slot : passwords) if (slot.candidateId == candidate && slot.challengeId == challenge) {
            slot = {}; ++passwordVersion;
            if (auto* event = enqueue("password-dismissed", nullptr, 0, nullptr)) { event->authCandidate = candidate; event->authChallenge = challenge; }
            return;
        }
    }
    Event* enqueue(const char* kind, const ProtocolSession* s, int code, const char* text) noexcept {
        // Called with mutex held; bounded copy only. Never write a file/console on a protocol worker.
        if (eventCount == events.size()) { ++eventDrops; return nullptr; }
        auto& e = events[eventCount++]; e = {}; e.kind = kind; e.code = code;
        e.unixMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
        if (s) { e.id = s->id; e.generation = s->generation; }
        if (text) for (size_t i = 0; i + 1 < e.text.size() && text[i]; ++i) e.text[i] = text[i];
        return &e;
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
    void controlDiagnostic(const ProtocolControlDiagnostic& input) noexcept override {
        std::lock_guard<std::mutex> lock(mutex);
        if (auto* event = enqueue("protocol-control", nullptr, 0, nullptr)) event->control = input;
    }
    void drain() {
        std::array<Event, 64> copy; size_t count; uint64_t dropped;
        { std::lock_guard<std::mutex> lock(mutex); copy = events; count = eventCount; eventCount = 0; dropped = eventDrops; }
        for (size_t i = 0; i < count; ++i) {
            const auto& e = copy[i];
            if (!std::strcmp(e.kind, "protocol-control")) {
                const auto& c = e.control;
                std::cout << "{\"event\":\"protocol-control\",\"unixMs\":" << e.unixMs
                          << ",\"connectionId\":\"" << c.connectionId << "\",\"requestNumber\":\"" << c.requestNumber
                          << "\",\"stage\":\"" << label(c.stage, stages) << "\",\"method\":\"" << label(c.method, methods)
                          << "\",\"pathClass\":\"" << label(c.path, paths) << "\",\"protocol\":\"" << label(c.protocol, protocols)
                          << "\",\"status\":" << c.status << ",\"cseqPresent\":" << (c.cseqPresent ? "true" : "false")
                          << ",\"authorizationPresent\":" << (c.authorizationPresent ? "true" : "false")
                          << ",\"peerVerified\":" << (c.peerVerified ? "true" : "false")
                          << ",\"passwordAuthenticated\":" << (c.passwordAuthenticated ? "true" : "false")
                          << ",\"mediaActive\":" << (c.mediaActive ? "true" : "false") << "}\n";
                continue;
            }
            std::cout << "{\"event\":" << quote(e.kind) << ",\"id\":\"" << e.id << "\",\"generation\":\"" << e.generation
                      << "\",\"unixMs\":" << e.unixMs << ",\"code\":" << e.code
                      << ",\"authenticationCandidateId\":\"" << e.authCandidate << "\",\"passwordChallengeId\":\"" << e.authChallenge
                      << "\",\"detail\":" << quote(e.text.data()) << "}\n";
        }
        if (dropped) std::cout << "{\"event\":\"event-overflow\",\"totalDropped\":" << dropped << "}\n";
    }
};
class PrivatePasswordDisplay {
    std::filesystem::path path;
    uint64_t version = UINT64_MAX;
    void clear() {
        std::ofstream out(path, std::ios::trunc); out.exceptions(std::ios::badbit | std::ios::failbit);
        out << "NearCast AirPlay protocol test - no password pending.\n";
        out.flush();
    }
public:
    explicit PrivatePasswordDisplay(const std::string& file) : path(file) {
        if (path.empty()) return;
        if (std::filesystem::exists(path)) throw std::runtime_error("password display must be a new private file");
        clear(); // Fail before advertising if password display is unavailable.
    }
    ~PrivatePasswordDisplay() { if (!path.empty()) { try { clear(); } catch (...) {} } }
    void update(Observer& observer) {
        if (path.empty()) return;
        std::array<ProtocolPasswordChallenge, 52> copy{}; uint64_t current;
        { std::lock_guard<std::mutex> lock(observer.mutex);
          current = observer.passwordVersion; if (current == version) return; copy = observer.passwords; }
        std::ofstream out(path, std::ios::trunc); out.exceptions(std::ios::badbit | std::ios::failbit);
        out << "PRIVATE - NearCast AirPlay random passwords (not diagnostic evidence)\n"
               "Connect one sender at a time to associate its prompt with a candidate.\n";
        bool any = false;
        for (const auto& p : copy) if (p.challengeId) {
            any = true; out << "Authentication attempt " << p.candidateId << " / challenge " << p.challengeId << " : " << p.code.data() << '\n';
        }
        if (!any) out << "No password pending.\n";
        out.flush(); // Propagate display write errors so the service fails closed.
        version = current;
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
                  << "\",\"claimedName\":" << quote(r.session.claimedName)
                  << ",\"passwordAuthenticated\":" << (r.session.passwordAuthenticated ? "true" : "false")
                  << ",\"authenticationCandidateId\":\"" << r.session.authenticationCandidateId
                  << "\",\"passwordChallengeId\":\"" << r.session.passwordChallengeId << '"'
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
        std::string passwordFile;
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
        bool syntheticOutput = false;
#endif
        for (int i = 1; i < argc; ++i) {
            std::string option = argv[i];
            if (option == "--help") {
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
                std::cout << "AirPlayUnifiedReceiver: explicit Unified video/audio validation entry. "
                    "One injected product runtime, no native UxPlay renderer. Same --run/--name/--key-file/"
                    "--capacity/--seconds/--airplay-password/--password-file options as protocol probe; "
                    "--synthetic-output is an explicit automated-test fakesink mode. No product-default promotion.\n";
                return 0;
#endif
                std::cout << "AirPlayProtocolProbe --run --name <unique receiver name> --key-file <private PEM path> "
                             "[--capacity 1|4|9|16] [--seconds 1..600] [--port 0..65535] [--device-id XX:XX:XX:XX:XX:XX] "
                             "[--airplay-password --password-file <new private local display path>]\n"
                             "One name, headless mirroring metadata only; no audio/video playback or recording. "
                             "Probe rejects new logical sessions when full; not product FIFO. Never use the live receiver's name/key.\n"
                             "Bare --airplay-password requires a new random four-digit password for every casting connection; "
                             "codes go only to --password-file, outside published evidence, in an operator-only directory. "
                             "This probe does not accept a fixed password argument.\n";
                return 0;
            }
            if (option == "--run") { run = true; continue; }
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
            if (option == "--synthetic-output") { syntheticOutput = true; continue; }
#endif
            if (option == "--airplay-password") {
                if (config.randomPassword) throw std::runtime_error("duplicate --airplay-password");
                config.randomPassword = true; continue;
            }
            if (i + 1 >= argc) throw std::runtime_error("missing argument value");
            const std::string value = argv[++i];
            if (option == "--name") { config.name = value; nameSpecified = true; }
            else if (option == "--key-file") config.keyFile = value;
            else if (option == "--password-file") passwordFile = value;
            else if (option == "--capacity") config.capacityPreset = parseUnsigned(value);
            else if (option == "--seconds") seconds = parseUnsigned(value);
            else if (option == "--port") config.port = static_cast<unsigned short>(parseUnsigned(value));
            else if (option == "--device-id") config.receiverDeviceId = value;
            else throw std::runtime_error("unknown option: " + option);
        }
        if (!run || !nameSpecified || config.name.empty() || config.keyFile.empty() || !seconds || seconds > 600 ||
            !AirPlayProtocolService::transportBudget(config.capacityPreset))
            throw std::runtime_error("explicit --run/--name/--key-file and valid capacity/duration required; see --help");
        if (config.randomPassword != !passwordFile.empty())
            throw std::runtime_error("--airplay-password requires --password-file, and vice versa");
        if (!passwordFile.empty() && std::filesystem::absolute(passwordFile).lexically_normal() ==
            std::filesystem::absolute(config.keyFile).lexically_normal()) throw std::runtime_error("password display must not overwrite receiver key");
        config.advertise = true;
        config.controlDiagnostics = true; // This explicit headless diagnostic tool only; normal service defaults off.
        PrivatePasswordDisplay display(passwordFile);
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
        using namespace nearcast::media::gstreamer;
        using namespace nearcast::media::gstreamer::presentation;
        const std::filesystem::path gstRoot(NEARCAST_UNIFIED_GST_ROOT);
        RuntimeConfig bootstrap;
        bootstrap.runtimeBinDirectory=(gstRoot/"bin").u8string();
        bootstrap.pluginPath=(gstRoot/"lib/gstreamer-1.0").u8string();
        bootstrap.pluginSystemPath=bootstrap.pluginPath;
        bootstrap.pluginScanner=(gstRoot/"libexec/gstreamer-1.0/gst-plugin-scanner.exe").u8string();
        std::cout << "{\"event\":\"startup-stage\",\"stage\":\"runtime-bootstrap\"}\n" << std::flush;
        if (!ConfigureGStreamerRuntime(bootstrap)) throw std::runtime_error("Unified GStreamer bootstrap failed");
        auto runtime=std::make_shared<HidConcurrentPresentationRuntime>();
        HidUnifiedPresentationOptions output;
        output.outputMode=syntheticOutput?PresentationOutputMode::SyntheticTest:PresentationOutputMode::Product;
        output.presentationCapacity=config.capacityPreset;
        output.mediaDiagnostics=true;
        std::cout << "{\"event\":\"startup-stage\",\"stage\":\"shared-output-start\"}\n" << std::flush;
        if(!runtime->Start(output)) throw std::runtime_error("Unified product pipelines unavailable");
        Observer observer(16); // Product MediaReady policy owns displayed capacity, not this recorder.
        AirPlayReceiverProvider provider(runtime,&observer);
        AirPlayProtocolService service(provider); std::string error;
        std::cout << "{\"event\":\"startup-stage\",\"stage\":\"protocol-start\"}\n" << std::flush;
#else
        Observer observer(config.capacityPreset); AirPlayProtocolService service(observer); std::string error;
#endif
        if (!service.start(config, error)) throw std::runtime_error(error);
        std::signal(SIGINT, signalStop); std::signal(SIGTERM, signalStop);
        const auto start = std::chrono::steady_clock::now();
        const auto wallMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        std::cout << "{\"event\":\"started\",\"unixMs\":" << wallMs << ",\"name\":" << quote(config.name)
                  << ",\"port\":" << service.port() << ",\"capacity\":" << config.capacityPreset
                  << ",\"transportBudget\":" << AirPlayProtocolService::transportBudget(config.capacityPreset)
                  << ",\"maxSeconds\":" << seconds << ",\"randomPasswordPerCastingSession\":" << (config.randomPassword ? "true" : "false")
                  << ",\"passwordAttemptTimeoutSeconds\":" << (config.randomPassword ? config.passwordAttemptTimeoutSeconds : 0)
                  << ",\"controlDiagnostics\":true"
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
                  << ",\"outputOwner\":\"UnifiedPresentation\",\"syntheticOutput\":" << (syntheticOutput?"true":"false") << "}\n";
#else
                  << ",\"outputOwner\":\"metadata-only\"}\n";
#endif
        std::cout << std::flush;
        while (!interrupted) {
            if (!service.running()) throw std::runtime_error("protocol listener exited or discovery registration failed");
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            service.poll();
            sample(service, observer, static_cast<uint64_t>(elapsed));
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
            const auto view=runtime->Snapshot(); const auto input=provider.Snapshot();
            std::cout << "{\"event\":\"unified-sample\",\"elapsedMs\":" << elapsed
                << ",\"sessions\":" << view.sessionCount << ",\"presented\":" << view.presentedSessions.size()
                << ",\"submittedVideo\":" << view.submittedVideo << ",\"submittedAudio\":" << view.submittedAudio
                << ",\"providerDropped\":" << input.dropped << ",\"providerRejected\":" << input.rejected
                << ",\"mixed\":" << view.audioPipeline.mixed.buffers << ",\"mixedGap\":" << view.audioPipeline.mixed.gapBuffers
                << ",\"sinkInput\":" << view.audioPipeline.sinkInput.buffers << "}\n" << std::flush;
#endif
            display.update(observer);
            if (elapsed >= seconds * 1000) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        service.stop();
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
        provider.Stop(); runtime->Stop();
#endif
        display.update(observer);
        observer.drain();
        std::cout << "{\"event\":\"finished\",\"reason\":\"" << (interrupted ? "interrupted" : "time-limit")
                  << "\",\"admitted\":" << observer.admitted.load() << ",\"closed\":" << observer.ended.load()
                  << ",\"hardwareResult\":\"requires operator interpretation\"}\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "probe-error: " << error.what() << '\n'; return 1;
    }
}
