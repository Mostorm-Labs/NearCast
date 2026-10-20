#include "airplay/AirPlayProtocolService.h"
#include "ProbeRunPolicy.h"
#if defined(NEARCAST_WITH_UNIFIED_HOST)
#include "casting/UnifiedCastHost.h"
#endif
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
#include "airplay/AirPlayReceiverProvider.h"
#include "media/gstreamer/GStreamerRuntime.h"
#include "ui/PresentationControlsHost.h"
#if defined(NEARCAST_WITH_WEBCAST)
#include "webcast/WebCastUnifiedHost.h"
#endif
#if defined(NEARCAST_AIRPLAY_WITH_HID)
#include "sources/UnifiedHidReceiverHost.h"
#include "airplay/MixedPresentationRetention.h"
#endif
#endif
#include <atomic>
#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstring>
#include <cwctype>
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
#if defined(NEARCAST_WITH_WEBCAST)
class PrivateWebCastDisplay {
    std::filesystem::path path_;std::string current_;
    void write(const std::string& code){std::ofstream out(path_,std::ios::trunc);out.exceptions(std::ios::badbit|std::ios::failbit);
        out<<"PRIVATE - NearCast WebCast current pairing code (not diagnostic evidence)\n";
        if(code.empty())out<<"No current code.\n";else out<<"WebCast code: "<<code<<'\n';out.flush();}
public:
    explicit PrivateWebCastDisplay(const std::string& path):path_(path){if(path_.empty())return;if(std::filesystem::exists(path_))throw std::runtime_error("WebCast code display must be a new private file");write("");}
    ~PrivateWebCastDisplay(){if(!path_.empty()){try{write("");}catch(...){}}}
    void Update(const std::string& code){if(!path_.empty()&&code!=current_){write(code);current_=code;}}
};
bool sameLocalPath(const std::string& a,const std::string& b){if(a.empty()||b.empty())return false;
    auto normalize=[](const std::string& p){auto text=std::filesystem::absolute(p).lexically_normal().wstring();std::transform(text.begin(),text.end(),text.begin(),[](wchar_t c){return std::towlower(c);});return text;};
    return normalize(a)==normalize(b);
}
#endif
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
        AirPlayProtocolService::Config config; unsigned seconds = 600; bool run = false, nameSpecified = false,untilClosed=false,secondsSpecified=false;
        std::string passwordFile;
#if defined(NEARCAST_WITH_WEBCAST)
        bool withWebCast=false,webcastUrlSpecified=false;std::string webcastUrl="wss://cast.nearhub.us/",webcastCodeFile;
#endif
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
        bool syntheticOutput = false, withHid = false;
        std::string controlsMode;
        auto layoutMode = nearcast::presentation::LayoutMode::FixedRatio;
        auto audioControlMode = nearcast::presentation::AudioControlMode::Automatic;
        auto audioMixMode = nearcast::presentation::AudioMixMode::Exclusive;
        bool audioControlSpecified=false,audioMixSpecified=false;
        bool layoutSpecified = false;
#endif
        for (int i = 1; i < argc; ++i) {
            std::string option = argv[i];
            if (option == "--help") {
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
                std::cout << "AirPlayUnifiedReceiver: explicit Unified video/audio validation entry. "
                    "One injected product runtime, no native UxPlay renderer. Same --run/--name/--key-file/"
                    "--capacity/--seconds/--airplay-password/--password-file options as protocol probe; "
                    "--synthetic-output is an explicit automated-test fakesink mode. "
                    "--layout-mode fixed-ratio|auto-fit-content selects video layout (default fixed-ratio). "
                    "--audio-control-mode automatic|manual and --audio-mix-mode exclusive|mix select independent audio policies (default automatic/exclusive). "
                    "--capacity accepts any integer 1..16; product choices are 1/2/4/9/16. "
                    "--controls webview|none selects right-side per-view mute/stop UI; product output defaults webview, synthetic output none. "
                    "--with-hid opts into real Axent/NT10 ingress sharing the same runtime (synthetic-output disables physical adapters). "
                    "--with-webcast --webcast-code-file <new private file> opts into native WebRTC via --webcast-url wss://cast.nearhub.us/ (default). "
                    "WebCast-enabled tests allow --seconds 1..1800; other entries remain bounded to 600. "
                    "--until-closed explicitly removes the Unified test timer for overnight use; incompatible with --seconds. "
                    "Closing the presentation hides it; explicit receiver lifetime stop ends the run. No automatic restart or product-default promotion.\n";
                return 0;
#endif
                std::cout << "AirPlayProtocolProbe --run --name <unique receiver name> --key-file <private PEM path> "
                             "[--capacity 1..16] [--seconds 1..600] [--port 0..65535] [--device-id XX:XX:XX:XX:XX:XX] "
                             "[--airplay-password --password-file <new private local display path>]\n"
                             "One name, headless mirroring metadata only; no audio/video playback or recording. "
                             "Probe rejects new logical sessions when full; not product FIFO. Never use the live receiver's name/key.\n"
                             "Bare --airplay-password requires a new random four-digit password for every casting connection; "
                             "codes go only to --password-file, outside published evidence, in an operator-only directory. "
                             "This probe does not accept a fixed password argument.\n";
                return 0;
            }
            if (option == "--run") { run = true; continue; }
#if defined(NEARCAST_WITH_WEBCAST)
            if(option=="--with-webcast"){if(withWebCast)throw std::runtime_error("duplicate --with-webcast");withWebCast=true;continue;}
            if(option=="--webcast-url"||option=="--webcast-code-file"){
                if(i+1>=argc)throw std::runtime_error("missing WebCast setting");
                if(option=="--webcast-url"){if(webcastUrlSpecified)throw std::runtime_error("duplicate WebCast URL");webcastUrlSpecified=true;webcastUrl=argv[++i];}
                else{if(!webcastCodeFile.empty())throw std::runtime_error("duplicate WebCast code display");webcastCodeFile=argv[++i];}continue;
            }
#endif
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
            if(option=="--until-closed"){if(untilClosed)throw std::runtime_error("duplicate --until-closed");untilClosed=true;continue;}
            if (option == "--synthetic-output") { syntheticOutput = true; continue; }
            if (option == "--controls") {
                if(!controlsMode.empty()||i+1>=argc)throw std::runtime_error("one explicit controls value required");
                controlsMode=argv[++i];
                if(controlsMode!="webview"&&controlsMode!="none")throw std::runtime_error("unsupported controls mode");
                continue;
            }
            if (option == "--with-hid") {
#if defined(NEARCAST_AIRPLAY_WITH_HID)
                if(withHid) throw std::runtime_error("duplicate --with-hid");
                withHid = true; continue;
#else
                throw std::runtime_error("mixed HID host unavailable in this build");
#endif
            }
            if (option == "--layout-mode") {
                if (layoutSpecified || i+1>=argc) throw std::runtime_error("one explicit layout-mode value required");
                const auto parsed=nearcast::presentation::ParseLayoutMode(argv[++i]);
                if (!parsed) throw std::runtime_error("unsupported layout mode");
                layoutMode=*parsed;layoutSpecified=true;continue;
            }
            if (option == "--audio-control-mode") {
                if(audioControlSpecified||i+1>=argc)throw std::runtime_error("one explicit audio-control-mode value required");
                const auto parsed=nearcast::presentation::ParseAudioControlMode(argv[++i]);
                if(!parsed)throw std::runtime_error("unsupported audio control mode");
                audioControlMode=*parsed;audioControlSpecified=true;continue;
            }
            if (option == "--audio-mix-mode") {
                if(audioMixSpecified||i+1>=argc)throw std::runtime_error("one explicit audio-mix-mode value required");
                const auto parsed=nearcast::presentation::ParseAudioMixMode(argv[++i]);
                if(!parsed)throw std::runtime_error("unsupported audio mix mode");
                audioMixMode=*parsed;audioMixSpecified=true;continue;
            }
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
            else if (option == "--seconds") {seconds = parseUnsigned(value);secondsSpecified=true;}
            else if (option == "--port") config.port = static_cast<unsigned short>(parseUnsigned(value));
            else if (option == "--device-id") config.receiverDeviceId = value;
            else throw std::runtime_error("unknown option: " + option);
        }
        unsigned maxSeconds=600;
#if defined(NEARCAST_WITH_WEBCAST)
        if(withWebCast)maxSeconds=1800;
        if(withWebCast!=!webcastCodeFile.empty()||(!withWebCast&&webcastUrlSpecified))throw std::runtime_error("WebCast requires opt-in and a private code display");
        if(withWebCast){nearcast::webcast::ParseWebCastEndpoint(webcastUrl);
            if(sameLocalPath(webcastCodeFile,config.keyFile)||sameLocalPath(webcastCodeFile,passwordFile))throw std::runtime_error("WebCast display must not overwrite other private files");}
#endif
        const bool validDuration=untilClosed?!secondsSpecified:(seconds>0&&seconds<=maxSeconds);
        if (!run || !nameSpecified || config.name.empty() || config.keyFile.empty() || !validDuration ||
            !AirPlayProtocolService::transportBudget(config.capacityPreset))
            throw std::runtime_error("explicit --run/--name/--key-file and valid capacity/duration required; see --help");
        if(untilClosed)seconds=0; // Report no deadline, not the bounded default.
        if (config.randomPassword != !passwordFile.empty())
            throw std::runtime_error("--airplay-password requires --password-file, and vice versa");
        if (!passwordFile.empty() && std::filesystem::absolute(passwordFile).lexically_normal() ==
            std::filesystem::absolute(config.keyFile).lexically_normal()) throw std::runtime_error("password display must not overwrite receiver key");
        config.advertise = true;
        config.controlDiagnostics = true; // This explicit headless diagnostic tool only; normal service defaults off.
        PrivatePasswordDisplay display(passwordFile);
#if defined(NEARCAST_WITH_WEBCAST)
        PrivateWebCastDisplay webcastDisplay(webcastCodeFile);
#endif
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
        using namespace nearcast::media::gstreamer;
        using namespace nearcast::media::gstreamer::presentation;
#if defined(NEARCAST_WITH_UNIFIED_HOST)
        if(controlsMode.empty())controlsMode=syntheticOutput?"none":"webview";
        Observer observer(16);
        nearcast::casting::UnifiedCastHost host;
        nearcast::casting::UnifiedCastHostOptions hostOptions;
        hostOptions.controlPort=0;hostOptions.controls=controlsMode=="webview";
        hostOptions.syntheticOutput=syntheticOutput;hostOptions.mediaDiagnostics=true;
        hostOptions.airplay=config;hostOptions.diagnostics=&observer;
        auto protocols=nlohmann::json::array({"airplay"});
        if(withHid)protocols.push_back("hid");
#if defined(NEARCAST_WITH_WEBCAST)
        if(withWebCast)protocols.push_back("webcast");
        hostOptions.webcast.endpoint=webcastUrl;hostOptions.webcast.name=config.name;
#endif
        hostOptions.startupOverrides={{"enabledProtocols",protocols},{"capacity",config.capacityPreset},
            {"layoutMode",nearcast::presentation::LayoutModeName(layoutMode)},
            {"audioControlMode",nearcast::presentation::AudioControlModeName(audioControlMode)},
            {"audioMixMode",nearcast::presentation::AudioMixModeName(audioMixMode)}};
        std::string error;
        std::cout << "{\"event\":\"startup-stage\",\"stage\":\"shared-host-start\"}\n" << std::flush;
        if(!host.Start(std::move(hostOptions),error))throw std::runtime_error(error);
        // Preserve the engineering entry's cold-bootstrap observation marker.
        std::cout << "{\"event\":\"startup-stage\",\"stage\":\"protocol-start\"}\n" << std::flush;
        auto runtime=host.Runtime();auto* controls=host.Controls();auto* hid=host.Hid();
        auto& provider=*host.AirPlayProvider();auto& service=*host.AirPlayService();
#if defined(NEARCAST_WITH_WEBCAST)
        auto* webcast=host.WebCast();
#endif
#else
        const std::filesystem::path gstRoot(NEARCAST_UNIFIED_GST_ROOT);
        RuntimeConfig bootstrap;
        bootstrap.runtimeBinDirectory=(gstRoot/"bin").u8string();
        bootstrap.pluginPath=(gstRoot/"lib/gstreamer-1.0").u8string();
        bootstrap.pluginSystemPath=bootstrap.pluginPath;
        bootstrap.pluginScanner=(gstRoot/"libexec/gstreamer-1.0/gst-plugin-scanner.exe").u8string();
        std::cout << "{\"event\":\"startup-stage\",\"stage\":\"runtime-bootstrap\"}\n" << std::flush;
        if (!ConfigureGStreamerRuntime(bootstrap)) throw std::runtime_error("Unified GStreamer bootstrap failed");
        if(controlsMode.empty())controlsMode=syntheticOutput?"none":"webview";
        // UI owns the borrowed HWND and must outlive the graph, including errors.
        std::unique_ptr<nearcast::ui::PresentationControlsHost> controls;
        if(controlsMode=="webview"){
            controls=std::make_unique<nearcast::ui::PresentationControlsHost>();
            if(!controls->Start())throw std::runtime_error(controls->Error());
        }
        auto runtime=std::make_shared<HidConcurrentPresentationRuntime>();
        HidUnifiedPresentationOptions output;
        output.outputMode=syntheticOutput?PresentationOutputMode::SyntheticTest:PresentationOutputMode::Product;
        output.presentationCapacity=config.capacityPreset;
        output.layoutMode=layoutMode;
        output.audioControlMode=audioControlMode;
        output.audioMixMode=audioMixMode;
        output.mediaDiagnostics=true;
        if(controls)output.videoWindowHandle=controls->VideoWindowHandle();
        std::cout << "{\"event\":\"startup-stage\",\"stage\":\"shared-output-start\"}\n" << std::flush;
        if(!runtime->Start(output)) throw std::runtime_error("Unified product pipelines unavailable");
        Observer observer(16); // Product MediaReady policy owns displayed capacity, not this recorder.
#if defined(NEARCAST_AIRPLAY_WITH_HID)
        std::unique_ptr<nearcast::sources::UnifiedHidReceiverHost> hid;
        if(withHid) {
            std::cout << "{\"event\":\"startup-stage\",\"stage\":\"hid-start\"}\n" << std::flush;
            hid=std::make_unique<nearcast::sources::UnifiedHidReceiverHost>(runtime,
                nearcast::sources::DefaultUnifiedHidReceiverOptions(syntheticOutput));
            if(!hid->Start()) throw std::runtime_error("Unified Axent HID host unavailable");
        }
#endif
        AirPlayReceiverProvider provider(runtime,&observer);
        AirPlayProtocolService service(provider); std::string error;
#if defined(NEARCAST_WITH_WEBCAST)
        std::unique_ptr<nearcast::webcast::WebCastUnifiedHost> webcast;
        if(withWebCast){
            webcast=std::make_unique<nearcast::webcast::WebCastUnifiedHost>(runtime);
            nearcast::webcast::WebCastHostOptions settings;settings.endpoint=webcastUrl;settings.name=config.name;settings.capacity=config.capacityPreset;
            if(!webcast->Start(settings))throw std::runtime_error("WebCast owner startup failed");
        }
#endif
        // Declared after all blocking owners so exception unwinding seals UI
        // before their destructors. The borrowed HWND still outlives the graph.
        struct ControlsShutdown {
            nearcast::ui::PresentationControlsHost* host;
            ~ControlsShutdown(){if(host)host->BeginShutdown();}
        } controlsShutdown{controls.get()};
        std::cout << "{\"event\":\"startup-stage\",\"stage\":\"protocol-start\"}\n" << std::flush;
#endif // shared host / standalone legacy composition
#else
        Observer observer(config.capacityPreset); AirPlayProtocolService service(observer); std::string error;
#endif
#if !defined(NEARCAST_WITH_UNIFIED_HOST)
        if (!service.start(config, error)) throw std::runtime_error(error);
#endif
        std::signal(SIGINT, signalStop); std::signal(SIGTERM, signalStop);
        const auto start = std::chrono::steady_clock::now();
        const auto wallMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        std::cout << "{\"event\":\"started\",\"unixMs\":" << wallMs << ",\"name\":" << quote(config.name)
                  << ",\"port\":" << service.port() << ",\"capacity\":" << config.capacityPreset
                  << ",\"transportBudget\":" << AirPlayProtocolService::transportBudget(config.capacityPreset)
                  << ",\"maxSeconds\":" << seconds << ",\"untilClosed\":" << (untilClosed?"true":"false") << ",\"randomPasswordPerCastingSession\":" << (config.randomPassword ? "true" : "false")
                  << ",\"passwordAttemptTimeoutSeconds\":" << (config.randomPassword ? config.passwordAttemptTimeoutSeconds : 0)
                  << ",\"controlDiagnostics\":true"
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
                  << ",\"outputOwner\":\"UnifiedPresentation\",\"syntheticOutput\":" << (syntheticOutput?"true":"false")
                  << ",\"hidEnabled\":" << (withHid?"true":"false")
#if defined(NEARCAST_WITH_WEBCAST)
                  << ",\"webcastEnabled\":" << (withWebCast?"true":"false")
#endif
                  << ",\"controls\":" << quote(controlsMode)
                  << ",\"presentationCapacity\":" << runtime->Snapshot().presentationCapacity
                  << ",\"layoutMode\":" << quote(nearcast::presentation::LayoutModeName(layoutMode))
                  << ",\"audioControlMode\":" << quote(nearcast::presentation::AudioControlModeName(audioControlMode))
                  << ",\"audioMixMode\":" << quote(nearcast::presentation::AudioMixModeName(audioMixMode)) << "}\n";
#else
                  << ",\"outputOwner\":\"metadata-only\"}\n";
#endif
        std::cout << std::flush;
        uint64_t nextSampleMs=0;
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
        std::vector<nearcast::presentation::SessionKey> uiStops;
#endif
        while (!interrupted) {
#if defined(NEARCAST_WITH_WEBCAST)
            if(webcast){
#if !defined(NEARCAST_WITH_UNIFIED_HOST)
                webcast->Poll();
#endif
                webcastDisplay.Update(webcast->PrivatePairCode());}
#endif
            if (!service.running()) throw std::runtime_error("protocol listener exited or discovery registration failed");
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
#if defined(NEARCAST_WITH_UNIFIED_HOST)
            if(!host.Poll()){interrupted=true;break;}
#else
            service.poll();
#endif
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER) && !defined(NEARCAST_WITH_UNIFIED_HOST)
            if(controls){
                if(!controls->Error().empty())throw std::runtime_error(controls->Error());
                if(controls->CloseRequested()){interrupted=true;break;}
                for(const auto& command:controls->TakeCommands()){
                    const bool accepted=runtime->ApplyPresentationControl(command.target,command.action,command.enabled);
                    std::cout << "{\"event\":\"presentation-control\",\"unixMs\":"
                        << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()
                        << ",\"session\":" << quote(command.target.session.id)
                        << ",\"generation\":\"" << command.target.session.generation
                        << "\",\"slotId\":" << command.target.slotId
                        << ",\"bindingGeneration\":\"" << command.target.bindingGeneration
                        << "\",\"action\":" << quote(command.action==nearcast::presentation::PresentationControlAction::StopCasting?"stop":"set-audio-enabled")
                        << ",\"enabled\":" << (command.enabled?"true":"false")
                        << ",\"accepted\":" << (accepted?"true":"false") << "}\n" << std::flush;
                    if(accepted&&command.action==nearcast::presentation::PresentationControlAction::StopCasting)uiStops.push_back(command.target.session);
                    controls->Acknowledge(command.requestId,accepted);
                }
                const auto state=runtime->Snapshot();
                nearcast::ui::ControlsFrame frame;
                frame.canvasWidth=output.presentationSurfaceWidth;frame.canvasHeight=output.presentationSurfaceHeight;
                for(const auto& slot:state.slots)if(slot.occupant){
                    const auto geometry=std::find_if(state.slotGeometry.begin(),state.slotGeometry.end(),[&](const auto& g){return g.slotId==slot.slotId;});
                    if(geometry==state.slotGeometry.end())continue;
                    const auto enabled=std::find(state.enabledAudioSessions.begin(),state.enabledAudioSessions.end(),*slot.occupant)!=state.enabledAudioSessions.end();
                    const auto effective=std::find(state.audibleSessions.begin(),state.audibleSessions.end(),*slot.occupant)!=state.audibleSessions.end();
                    frame.regions.push_back({{*slot.occupant,slot.slotId,slot.bindingGeneration,state.lifecycleGeneration},*geometry,enabled,effective});
                }
                if(config.randomPassword){
                    // The protocol owns challenge consumption/expiry. Only
                    // currently pending attempts are projected, never logged.
                    {std::lock_guard<std::mutex> lock(observer.mutex);
                        for(const auto& pending:observer.passwords)if(pending.challengeId){
                            frame.pairing.push_back({"AirPlay #"+std::to_string(pending.candidateId),pending.code.data(),""});
                            frame.incomingRequests.push_back(std::to_string(pending.candidateId)+":"+std::to_string(pending.challengeId));
                        }}
                    if(frame.pairing.empty())frame.pairing.push_back({"AirPlay","",u8"\u8fde\u63a5\u65f6\u663e\u793a\u672c\u6b21\u65b0\u5bc6\u7801"});
                }else frame.pairing.push_back({"AirPlay","",u8"\u65e0\u5bc6\u7801"});
#if defined(NEARCAST_WITH_WEBCAST)
                if(webcast){
                    const auto state=webcast->Snapshot();const auto code=webcast->PrivatePairCode();
                    frame.pairing.push_back({state.localReady&&!state.cloudReady?u8"WebCast · 本地":"WebCast",code,code.empty()?u8"\u8fde\u63a5\u4e2d\uff0c\u6682\u65e0\u6709\u6548\u6295\u5c4f\u7801":""});
                    if(state.cloudReady&&state.localReady)frame.pairing.push_back({u8"WebCast · 本地",webcast->PrivateLocalPairCode(),""});
                    for(const auto& url:webcast->PrivateLocalSenderUrls())frame.pairing.push_back({u8"本地投屏地址 · 首次需确认本机证书","",url});
                    for(const auto& peer:webcast->WaitingForSharePeers())
                        frame.waitingShares.push_back(nlohmann::json::array({peer.id,std::to_string(peer.generation)}).dump());
                }
#endif
                controls->Update(std::move(frame));
            }
#endif
            if(elapsed<nextSampleMs){std::this_thread::sleep_for(std::chrono::milliseconds(16));continue;}
            nextSampleMs=static_cast<uint64_t>(elapsed)+250;
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
#if defined(NEARCAST_AIRPLAY_WITH_HID)
            if(hid) {
#if !defined(NEARCAST_WITH_UNIFIED_HOST)
                hid->Poll();
#endif
                const auto h=hid->Snapshot();
                std::cout << "{\"event\":\"hid-sample\",\"elapsedMs\":" << elapsed
                    << ",\"axentRunning\":" << (h.axentRunning?"true":"false")
                    << ",\"hidTransport\":" << quote(syntheticOutput?"none":"axtp")
                    << ",\"activeProjections\":" << h.provider.activeProjectionCount << ",\"devices\":[";
                bool comma=false;
                for(const auto& d:h.inventory) {
                    if(comma) std::cout<<',';comma=true;
                    const auto t=hid->ControlHost()->transport_diagnostics(d.snapshot.id);
                    std::cout<<"{\"key\":"<<quote(d.key)<<",\"online\":"<<(d.online?"true":"false")
                        <<",\"eligible\":"<<(d.eligible?"true":"false")<<",\"ambiguous\":"<<(d.ambiguous?"true":"false")
                        <<",\"transportOpen\":"<<(t.open?"true":"false")
                        <<",\"readReports\":\""<<t.read_reports<<"\",\"readErrors\":\""<<t.read_errors
                        <<"\",\"writeErrors\":\""<<t.write_errors<<"\"}";
                }
                std::cout<<"],\"projections\":[";comma=false;
                for(const auto& p:h.provider.projections) {
                    if(comma)std::cout<<',';comma=true;
                    const auto s=runtime->SessionSnapshot(p.presentationSession);
                    std::cout<<"{\"inventoryKey\":"<<quote(p.inventoryKey)<<",\"session\":"<<quote(p.presentationSession.id)
                        <<",\"generation\":\""<<p.presentationSession.generation<<"\",\"videoBranchValid\":"
                        <<(s&&s->videoBranch?"true":"false")<<",\"audioBranchValid\":"<<(s&&s->audioBranch?"true":"false")
                        <<",\"videoServices\":\""
                        <<(s&&s->videoBranch?s->videoBranch->serviceCount:0)<<"\",\"audioServices\":\""
                        <<(s&&s->audioBranch?s->audioBranch->serviceCount:0)<<"\",\"decodedDisplayRatio\":"
                        <<(s&&s->videoBranch?s->videoBranch->decodedVideoDisplayAspectRatio:0)<<'}';
                }
                std::cout<<"],\"parkedProjections\":[";comma=false;
                for(const auto& p:h.provider.parkedProjections){
                    if(comma)std::cout<<',';comma=true;
                    std::cout<<"{\"inventoryKey\":"<<quote(p.inventoryKey)<<",\"axentSession\":"<<quote(p.axentSessionId)
                        <<",\"awaitingSourceRestart\":true,\"parkedFramesDropped\":\""<<p.parkedFramesDropped
                        <<"\",\"sourceRestarts\":\""<<p.sourceRestarts<<"\",\"lifecycleEventsProcessed\":\""<<p.lifecycleEventsProcessed<<"\"}";
                }
                std::cout<<"]}\n";
            }
#endif
#if !defined(NEARCAST_WITH_UNIFIED_HOST)
            // Drain once, then route to the exact protocol owner. HID keeps a
            // parked lifecycle observer; AirPlay requests a protocol disconnect.
            for(const auto& request:runtime->TakeRetentionRequests()) {
                const auto uiStop=std::find(uiStops.begin(),uiStops.end(),request.session);
                const bool fromUi=uiStop!=uiStops.end();if(fromUi)uiStops.erase(uiStop);
                bool hidTarget=false;
#if defined(NEARCAST_AIRPLAY_WITH_HID)
                if(hid){const auto state=hid->Snapshot().provider;
                    hidTarget=std::any_of(state.projections.begin(),state.projections.end(),[&](const auto& p){return p.presentationSession==request.session;});}
#endif
                bool requested=false;
#if defined(NEARCAST_WITH_WEBCAST)
                if(webcast)requested=webcast->ApplyRetention(request);
#endif
                if(!requested)requested=
#if defined(NEARCAST_AIRPLAY_WITH_HID)
                    hid ? ApplyMixedPresentationRetention(request,*hid,provider,service) :
#endif
                    ApplyAirPlayPresentationRetention(request,provider,service);
                std::cout << "{\"event\":\"receiver-disconnect\",\"session\":" << quote(request.session.id)
                    << ",\"generation\":\"" << request.session.generation << "\",\"requested\":"
                    << (requested?"true":"false") << ",\"elapsedMs\":" << elapsed
                    << ",\"cause\":" << quote(fromUi?"ui-stop":"capacity-replacement")
                    << ",\"ownerAction\":" << quote(!requested?"not-applied":(hidTarget?"park-source-observer":"protocol-disconnect")) << "}\n";
            }
#endif
#endif // standalone retention drain
            sample(service, observer, static_cast<uint64_t>(elapsed));
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
            const auto view=runtime->Snapshot(); const auto input=provider.Snapshot();
#if defined(NEARCAST_WITH_WEBCAST)
            if(webcast){const auto w=webcast->Snapshot();
                std::cout<<"{\"event\":\"webcast-sample\",\"elapsedMs\":"<<elapsed
                    <<",\"state\":"<<static_cast<unsigned>(w.signaling.state)<<",\"codeAvailable\":"<<(w.signaling.codeAvailable?"true":"false")
                    <<",\"peers\":"<<w.nativePeers<<",\"sessions\":"<<w.provider.sessions<<",\"reaping\":"<<w.reaping
                    <<",\"videoBuffers\":"<<w.videoBuffers<<",\"audioBuffers\":"<<w.audioBuffers
                    <<",\"submitted\":"<<w.provider.submitted<<",\"dropped\":"<<w.provider.dropped<<",\"rejected\":"<<w.provider.rejected
                    <<",\"nativeDropped\":"<<w.nativeDropped<<",\"nativeRejected\":"<<w.nativeRejected
                    <<",\"faults\":"<<w.faults<<",\"reconnects\":"<<w.reconnects<<",\"networkError\":"<<w.lastNetworkError<<"}\n";
            }
#endif
            std::cout << "{\"event\":\"unified-sample\",\"elapsedMs\":" << elapsed
                << ",\"sessions\":" << view.sessionCount << ",\"presented\":" << view.presentedSessions.size()
                << ",\"presentationCapacity\":" << view.presentationCapacity
                << ",\"submittedVideo\":" << view.submittedVideo << ",\"submittedAudio\":" << view.submittedAudio
                << ",\"providerDropped\":" << input.dropped << ",\"providerRejected\":" << input.rejected
                << ",\"videoPipelineId\":" << quote(view.videoPipeline.pipelineId)
                << ",\"audioPipelineId\":" << quote(view.audioPipeline.pipelineId)
                << ",\"audibleCount\":" << view.audibleSessions.size()
                << ",\"audioControlMode\":" << quote(nearcast::presentation::AudioControlModeName(view.audioControlMode))
                << ",\"audioMixMode\":" << quote(nearcast::presentation::AudioMixModeName(view.audioMixMode))
                << ",\"enabledAudioCount\":" << view.enabledAudioSessions.size()
                << ",\"mixed\":" << view.audioPipeline.mixed.buffers << ",\"mixedGap\":" << view.audioPipeline.mixed.gapBuffers
                << ",\"sinkInput\":" << view.audioPipeline.sinkInput.buffers
                << ",\"layoutMode\":" << quote(nearcast::presentation::LayoutModeName(view.layoutMode))
                << ",\"layoutSettling\":" << (view.layoutSettling?"true":"false") << "}\n" << std::flush;
#endif
            display.update(observer);
            if (nearcast::tools::ProbeRunLimitReached(static_cast<std::uint64_t>(elapsed),seconds,untilClosed)) break;
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
#else
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
#endif
        }
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
        if(controls)controls->BeginShutdown();
        std::cout << "{\"event\":\"presentation-stopping\",\"unixMs\":"
            << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()
            << ",\"reason\":\"" << (interrupted?"interrupted":"time-limit")
            << "\",\"controlsSealed\":" << (controls?"true":"false") << "}\n" << std::flush;
#endif
#if defined(NEARCAST_WITH_UNIFIED_HOST)
        host.Stop();
#if defined(NEARCAST_WITH_WEBCAST)
        webcastDisplay.Update("");
#endif
#else
        service.stop();
#if defined(NEARCAST_WITH_WEBCAST)
        if(webcast){webcast->Stop();webcastDisplay.Update("");}
#endif
#if defined(NEARCAST_AIRPLAY_UNIFIED_RECEIVER)
        provider.Stop();
#if defined(NEARCAST_AIRPLAY_WITH_HID)
        if(hid) hid->Stop();
#endif
        runtime->Stop();
#endif
#endif // host / standalone shutdown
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
