#include "airplay_protocol_test_client.h"
#include "raop.h"
#include "airplay/AirPlayProtocolService.h"
#include <iostream>
#include <mutex>
#include <map>
#include <set>

using namespace airplay_test;
namespace {
struct Harness;
struct Context { Harness* owner; int transport; };
struct Harness {
    int next{};
    std::mutex mutex;
    std::set<int> admitted;
    std::vector<std::array<unsigned char, 32>> peerKeys;
    bool randomPin{};
    std::map<int, std::string> pins;
    std::map<int, int> pinAnnouncements;
};
void audio(void*, raop_ntp_t*, audio_decode_struct*) {}
void video(void*, raop_ntp_t*, video_decode_struct*) {}
void feedback(void*) {}
const char* password(void* cls, int* len) {
    *len = static_cast<Context*>(cls)->owner->randomPin ? -1 : 13; return "test-password";
}
void pin(void* cls, char* value) {
    auto& c = *static_cast<Context*>(cls); std::lock_guard<std::mutex> lock(c.owner->mutex);
    c.owner->pins[c.transport] = value; ++c.owner->pinAnnouncements[c.transport];
}
#ifdef RAOP_SESSION_SERVICE_API_VERSION
int begin(void* cls, const raop_session_info_t* info) {
    auto& c = *static_cast<Context*>(cls); std::lock_guard<std::mutex> lock(c.owner->mutex);
    require(info->peer_verified, "only completed pair-verify key reaches admission");
    std::array<unsigned char, 32> key{}; std::copy_n(info->peer_public_key, 32, key.begin());
    c.owner->peerKeys.push_back(key); c.owner->admitted.insert(c.transport); return 0;
}
void end(void* cls) {
    auto& c = *static_cast<Context*>(cls); std::lock_guard<std::mutex> lock(c.owner->mutex);
    c.owner->admitted.erase(c.transport);
}
#endif
int create(void* cls, raop_callbacks_t* out) {
    auto* h = static_cast<Harness*>(cls); out->cls = new Context{h, ++h->next};
    out->audio_process = audio; out->video_process = video; out->conn_feedback = feedback; out->passwd = password;
    out->display_pin = pin;
#ifdef RAOP_SESSION_SERVICE_API_VERSION
    out->session_begin = begin; out->session_end = end;
#endif
    return 0;
}
void release(void*, const raop_callbacks_t* table) { delete static_cast<Context*>(table->cls); }
struct Server {
    raop_t* core{}; unsigned short port{};
    Server(Harness& h, bool concurrent) {
        raop_callbacks_t base{}; base.audio_process = audio; base.video_process = video;
        core = raop_init(&base); require(core, "initialize RAOP"); raop_set_log_level(core, 3);
        raop_callback_factory_t f{&h, create, release}; require(raop_set_callback_factory(core, &f) == 0, "configure scopes");
#ifdef RAOP_SESSION_SERVICE_API_VERSION
        if (concurrent) require(raop_enable_session_service(core, 16) == 0, "enable bounded service");
#else
        (void)concurrent; // Run behavioral oracle against the exact old implementation.
#endif
        require(raop_init2(core, 0, "session-test", "") == 0, "init HTTP");
        require(raop_start_httpd(core, &port) > 0, "start real listener");
    }
    ~Server() { raop_destroy(core); }
};
void authenticationIsolation() {
    Harness h; Server s(h, true); Client a(s.port), b(s.port);
    a.timingPort = b.timingPort = 9; // No media workers: this test intentionally omits FairPlay.
    a.verify(); b.verify();
    auto aChallenge = a.setup("A"); require(aChallenge.status == 401, "A receives password challenge");
    auto bChallenge = b.setup("B"); require(bChallenge.status == 401, "B receives independent password challenge");
    auto aNonce = Client::nonce(aChallenge), bNonce = Client::nonce(bChallenge);
    require(aNonce != bNonce, "distinct connection challenges");
    require(a.setup("A", Client::digest(aNonce)).headers.find("470 FairPlay setup required") != std::string::npos,
            "B challenge must not invalidate A authentication; A reaches the next independent crypto prerequisite");
    auto retry = b.setup("B", "Digest nonsense");
    require(retry.status == 401, "malformed Digest is a challenge, not a crash or successful authentication");
    auto cross = b.setup("B", Client::digest(aNonce));
    require(cross.status == 401, "A authorization cannot be replayed on B");
    require(b.setup("B", Client::digest(Client::nonce(cross))).headers.find("470 FairPlay setup required") != std::string::npos,
            "B can authenticate after its own failures");
    Client unverified(s.port);
    require(unverified.setup("C").status == 470, "unverified claims never reach logical admission");
    Client bad(s.port); bad.verify(true);
    require(h.admitted.empty(), "invalid crypto/timing SETUP reserves no logical sessions");
    std::cout << "independent authenticated CSeq transports and Digest challenges passed\n";
}
using namespace nearcast::airplay;
struct Observation : ProtocolObserver {
    struct Frame { uint64_t id, generation, remoteNs, localNs; bool valid, video; std::vector<unsigned char> bytes; };
    std::mutex mutex;
    std::vector<ProtocolSession> live, ended;
    std::vector<Frame> frames;
    unsigned limit = 2;
    bool lateCallback{};
    bool admit(const ProtocolSession& session) noexcept override {
        std::lock_guard<std::mutex> lock(mutex);
        if (live.size() >= limit) return false;
        live.push_back(session); return true;
    }
    void closed(const ProtocolSession& session) noexcept override {
        std::lock_guard<std::mutex> lock(mutex); ended.push_back(session);
        live.erase(std::remove_if(live.begin(), live.end(), [&](const auto& s){ return s.id == session.id; }), live.end());
    }
    void receive(const ProtocolSession& session, const ProtocolMediaUnit& unit, bool video) noexcept {
        std::lock_guard<std::mutex> lock(mutex);
        if (std::none_of(live.begin(), live.end(), [&](const auto& s){ return s.id == session.id && s.generation == session.generation; }))
            lateCallback = true;
        frames.push_back({session.id, session.generation, unit.remoteNtpNs, unit.recoveredLocalNtpNs, unit.recoveredTimeValid,
                          video, std::vector<unsigned char>(unit.data, unit.data + unit.size)});
    }
    void onAudio(const ProtocolSession& s, const ProtocolAudioFormat&, const ProtocolMediaUnit& u) noexcept override { receive(s, u, false); }
    void onVideo(const ProtocolSession& s, const ProtocolVideoFormat&, const ProtocolMediaUnit& u) noexcept override { receive(s, u, true); }
    size_t count(uint64_t id, bool video) {
        std::lock_guard<std::mutex> lock(mutex);
        return std::count_if(frames.begin(), frames.end(), [&](const auto& f) { return f.id == id && f.video == video; });
    }
};
void mediaIsolationAndService() {
    Observation o; AirPlayProtocolService service(o); AirPlayProtocolService::Config config;
    config.capacityPreset = 4; std::string error;
    require(service.start(config, error), "headless session service starts without advertising");
    Client metadata(service.port());
    require(metadata.request("GET", "/info").status == 503, "unadvertised test service does not dereference absent discovery metadata");
    require(metadata.request("GET", "/api/pin", {}, {}, "HTTP/1.1").status == 501,
            "CSeq must not smuggle HTTP global controls into mirroring-only session mode");
    require(!service.start(config, error), "duplicate start rejected without replacing owner");
    TimingPeer ta(1000), tb(2000); Client a(service.port()), b(service.port());
    a.timingPort = ta.port; b.timingPort = tb.port;
    a.verify(); b.verify(); a.fairplay(); b.fairplay();
    require(a.publicKey != b.publicKey && a.mediaKey != b.mediaKey, "independent verified peer keys and media secrets");
    require(a.setup("same-claimed-name").status == 200, "accept A authenticated crypto SETUP");
    require(b.setup("same-claimed-name").status == 200, "accept B without evicting A");
    require(a.setup("replacement").status == 409, "repeat initial SETUP cannot discard active child state");
    require(a.request("POST", "/pair-setup", std::string(32, '\0')).status == 409, "live session cannot replace pairing keys");
    auto snapshots = service.snapshots(); require(snapshots.size() == 2, "two admitted logical sessions");
    auto idFor = [&](const auto& key) {
        auto it = std::find_if(snapshots.begin(), snapshots.end(), [&](const auto& s){ return s.session.verifiedPeerKey == key; });
        require(it != snapshots.end(), "session bound to verified key, not same claimed name/deviceID"); return it->session.id;
    };
    const auto aId = idFor(a.publicKey), bId = idFor(b.publicKey); require(aId != bId, "opaque distinct session handles");
    a.tracks(8); b.tracks(2); a.videoConfig(1920, 1080, 1000); b.videoConfig(750, 1624, 2000);
    waitFor([&]{ return ta.responses > 0 && tb.responses > 0; }, "independent timing responses");
    a.video(0x41, 1000); b.video(0x42, 2000);
    a.audio(0x31, 1, 44100, 1000); b.audio(0x32, 1, 88200, 2000);
    waitFor([&]{ return o.count(aId, true) && o.count(bId, true) && o.count(aId, false) && o.count(bId, false); },
            "both encrypted audio/video streams reach session callbacks");
    {
        std::lock_guard<std::mutex> lock(o.mutex);
        for (const auto& f : o.frames) {
            const bool isA = f.id == aId; require(isA || f.id == bId, "no anonymous transport media");
            const auto nowNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
            const auto clockError = nowNs > f.localNs ? nowNs - f.localNs : f.localNs - nowNs;
            require(f.remoteNs == (isA ? 1000ULL : 2000ULL) * 1000000000ULL && f.valid && f.localNs != 0,
                    "protocol recovered remote/local timestamps retain independent clocks");
            require(clockError < 5000000000ULL, "both independently offset remote clocks recover near local wall time, not a peer's NTP offset");
            require(!f.bytes.empty() && f.bytes.back() == (f.video ? (isA ? 0x41 : 0x42) : (isA ? 0x31 : 0x32)),
                    "decrypted payload must match its sender's independent key");
            if (!f.video) require(f.bytes == std::vector<unsigned char>(48, isA ? 0x31 : 0x32), "full decrypted audio payload identity");
            else require(f.bytes.size() >= 32 && f.bytes[0] == 0 && f.bytes[3] == 1 &&
                std::all_of(f.bytes.end() - 27, f.bytes.end(), [&](auto byte){ return byte == (isA ? 0x41 : 0x42); }),
                "video Annex-B payload bytes preserve sender identity, not a raw encrypted buffer");
        }
    }
    snapshots = service.snapshots();
    for (const auto& s : snapshots) {
        const bool isA = s.session.id == aId;
        require(s.audio.compressionType == (isA ? 8 : 2) && s.audio.samplesPerFrame == 480 &&
                s.audio.audioFormat == 0x1000000000000001ULL, "negotiated audio fields preserved without narrowing/ADTS guessing");
        require(s.video.sizeValid && s.video.displayWidth == (isA ? 1920 : 750) &&
                s.video.codec == ProtocolVideoFormat::Codec::H264, "per-session reported dimensions/codec");
    }
    const auto bAudioBefore = o.count(bId, false), bVideoBefore = o.count(bId, true);
    require(a.request("FLUSH", "/stream").status == 200, "A flush handled");
    require(a.request("TEARDOWN", "/stream", binary(plist_new_dict())).status == 200, "A full teardown handled");
    a.videoSocket.close();
    snapshots = service.snapshots(); require(snapshots.size() == 1 && snapshots[0].session.id == bId, "A teardown leaves B admitted");
    b.video(0x42, 2000); b.audio(0x32, 2, 88200, 2000);
    waitFor([&]{return o.count(bId, false) > bAudioBefore && o.count(bId, true) > bVideoBefore;}, "B media continues after A teardown");
    require(a.setup("A-again").status == 200, "new media generation on ended transport");
    auto newSnapshots = service.snapshots();
    auto restarted = std::find_if(newSnapshots.begin(), newSnapshots.end(), [&](const auto& s){return s.session.verifiedPeerKey == a.publicKey;});
    require(restarted != newSnapshots.end() && restarted->session.id != aId && restarted->session.generation == 2,
            "new media identity/generation never aliases queued old media");
    a.videoSocket.close(); b.videoSocket.close(); service.stop(); service.stop();
    {
        std::lock_guard<std::mutex> lock(o.mutex);
        require(o.live.empty() && o.ended.size() == 3 && !o.lateCallback, "exactly-once close after callbacks drain");
    }
    require(service.snapshots().empty() && service.port() == 0, "stop releases all contexts and listener");
    require(service.start(config, error), "service restarts after joined stop"); service.stop();
    std::cout << "real pair-verify/FairPlay/UDP audio/TCP mirror: payload, format, time, teardown and generation isolation passed\n";
}
void capacityAndRollback() {
    Observation observer; AirPlayProtocolService service(observer); std::string error;
    for (unsigned n : {1u, 4u, 9u, 16u}) require(AirPlayProtocolService::transportBudget(n) == 3*n+4, "bounded preset transport budget");
    require(AirPlayProtocolService::transportBudget(2) == 0, "non-product preset not silently accepted");
    AirPlayProtocolService::Config config; config.capacityPreset = 2;
    require(!service.start(config, error), "invalid preset fails before allocating service"); config.capacityPreset = 1;
    observer.limit = 1; require(service.start(config, error), "capacity-one probe service");
    TimingPeer timing(3000); Client a(service.port()), b(service.port()); a.timingPort = b.timingPort = timing.port;
    a.verify(); b.verify(); a.fairplay(); b.fairplay();
    require(a.setup("A").status == 200 && b.setup("B").status == 453, "logical capacity refusal is not a transport refusal or eviction");
    require(service.snapshots().size() == 1, "refused setup owns no logical slot/children");
    a.socket.close(); waitFor([&]{return service.snapshots().empty();}, "disconnect reclaims only A reservation");
    require(b.setup("B").status == 200, "refused candidate can retry after slot released");
    service.stop();
    for (unsigned n : {4u, 9u, 16u}) {
        config.capacityPreset = n; observer.limit = n;
        require(service.start(config, error), "preset service start");
        TimingPeer peer(4000); std::vector<std::unique_ptr<Client>> clients;
        for (unsigned i = 0; i < n + 1; ++i) {
            auto c = std::make_unique<Client>(service.port()); c->timingPort = peer.port;
            c->verify(); c->fairplay();
            require(c->setup("same-claim").status == (i < n ? 200 : 453), "N logical slots enforced independently of N+1 candidate transport");
            clients.push_back(std::move(c));
        }
        require(service.snapshots().size() == n, "exact preset logical cardinality");
        clients[0]->socket.close(); waitFor([&]{return service.snapshots().size() == n-1;}, "closed slot reclaimed");
        require(clients.back()->setup("retry").status == 200 && service.snapshots().size() == n,
                "refused candidate commits after external admission has room");
        service.stop();
    }
    // Real occupied listener startup failure must roll back and remain restartable.
    Socket occupied; occupied.fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    require(occupied.fd != INVALID_SOCKET, "open exclusive occupied listener");
    BOOL exclusive = TRUE;
    require(setsockopt(occupied.fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) == 0,
            "exclusive test listener");
    sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_ANY);
    require(bind(occupied.fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 && listen(occupied.fd, 1) == 0,
            "occupy listener for startup rollback");
    int addressSize = sizeof(address); getsockname(occupied.fd, reinterpret_cast<sockaddr*>(&address), &addressSize);
    config.port = ntohs(address.sin_port);
    require(!service.start(config, error) && service.port() == 0 && service.snapshots().empty(), "failed listener startup rolls back service");
    occupied.close(); require(service.start(config, error), "startup can retry after failed listener"); service.stop();
    std::cout << "capacity presets and logical reservation rollback passed (probe reject-new, not product FIFO)\n";
}
void partialConstruction() {
    raop_callbacks_t callbacks{}; callbacks.audio_process = audio; callbacks.video_process = video;
    auto* core = raop_init(&callbacks); require(core, "RAOP partially initialized core");
    require(raop_enable_session_service(core, 7) != 0, "factory is mandatory before session mode");
    raop_destroy(core); // init2 can fail; its caller must still own a destroyable core.
}
void legacyAdmission() {
    Harness h; Server s(h, false); Client a(s.port), b(s.port);
    require(a.request("OPTIONS", "*").status == 200, "Legacy first sender");
    require(b.request("OPTIONS", "*").status == 409, "Legacy second sender remains refused");
}
void randomPinIsolation() {
    Harness h; h.randomPin = true; Server server(h, true); Client a(server.port), b(server.port);
    a.timingPort = b.timingPort = 9;
    a.verify(); b.verify();
    auto challengeA = a.setup("A"); require(challengeA.status == 401, "A random PIN challenge");
    std::string pinA; int countA;
    { std::lock_guard<std::mutex> lock(h.mutex); pinA = h.pins.at(1); countA = h.pinAnnouncements.at(1); }
    auto challengeB = b.setup("B");
    for (int i = 0; i < 7; ++i) {
        challengeB = b.setup("B", "Digest malformed"); require(challengeB.status == 401, "B failed PIN attempts remain scoped");
    }
    { std::lock_guard<std::mutex> lock(h.mutex);
      require(h.pins.at(1) == pinA && h.pinAnnouncements.at(1) == countA, "B retries/rotation cannot change or reannounce A PIN"); }
    require(a.setup("A", Client::digest(Client::nonce(challengeA), pinA.c_str())).headers.find("470 FairPlay setup required") != std::string::npos,
            "A outstanding PIN/nonce survives B retry rotation");
    std::cout << "random PIN retry/rotation and outstanding nonce isolation passed\n";
}
}
int main() {
    WSADATA sockets{};
    if (WSAStartup(MAKEWORD(2, 2), &sockets)) return 1;
    struct NetworkOwner { ~NetworkOwner() { WSACleanup(); } } networkOwner;
    try { partialConstruction(); authenticationIsolation(); randomPinIsolation(); legacyAdmission(); mediaIsolationAndService(); capacityAndRollback(); return 0; }
    catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
