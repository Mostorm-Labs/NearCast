#include "airplay_protocol_test_client.h"
#include "raop.h"
#include "airplay/AirPlayProtocolService.h"
#include <iostream>
#include <mutex>
#include <map>
#include <set>
#include <filesystem>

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
    bool promoteFailedDigest{};
    uint64_t passwordChallengeId = 1;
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
#if RAOP_SESSION_SERVICE_API_VERSION >= 2
const char* scopedTestPassword(void* cls, const raop_session_info_t*, uint64_t* challengeId) {
    auto& c = *static_cast<Context*>(cls); std::lock_guard<std::mutex> lock(c.owner->mutex);
    *challengeId = c.owner->passwordChallengeId; return "1234";
}
bool unsafePasswordResult(void*, bool) { return true; } // Deliberately untrusted provider oracle.
#endif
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
#if RAOP_SESSION_SERVICE_API_VERSION >= 2
    if (h->promoteFailedDigest) { out->session_password = scopedTestPassword; out->session_password_result = unsafePasswordResult; }
#endif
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
bool requestDisconnect(AirPlayProtocolService& service, uint64_t id, uint64_t generation) {
#ifdef NEARCAST_AIRPLAY_SESSION_DISCONNECT_API_VERSION
    return service.requestDisconnect(id,generation);
#else
    (void)service;(void)id;(void)generation;return false; // RED against the previous API.
#endif
}
struct Observation : ProtocolObserver {
    struct Frame { uint64_t id, generation, remoteNs, localNs; bool valid, video; std::vector<unsigned char> bytes; };
    std::mutex mutex;
    std::vector<ProtocolSession> live, ended;
    std::vector<Frame> frames;
    std::map<std::pair<uint64_t,uint64_t>, float> volumeChanges;
    unsigned limit = 2;
    bool lateCallback{};
    std::atomic<unsigned> controlEvents{0};
    std::vector<ProtocolAuthenticationEvent> authentication;
    void authenticationChanged(const ProtocolAuthenticationEvent& event) noexcept override { std::lock_guard<std::mutex> lock(mutex);authentication.push_back(event); }
    bool noLiveAuthentication() {
        std::lock_guard<std::mutex> lock(mutex);std::map<std::uint64_t,ProtocolAuthenticationEvent::State> latest;
        for(const auto& event:authentication)latest[event.attemptId]=event.state;
        return std::none_of(latest.begin(),latest.end(),[](const auto& item){const auto s=item.second;return s==ProtocolAuthenticationEvent::State::Incoming||s==ProtocolAuthenticationEvent::State::WaitingForPassword||s==ProtocolAuthenticationEvent::State::Authenticated;});
    }
    void controlDiagnostic(const ProtocolControlDiagnostic&) noexcept override { ++controlEvents; }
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
    void audioVolumeChanged(const ProtocolSession& s, float decibels) noexcept override {
        std::lock_guard<std::mutex> lock(mutex);
        volumeChanges[{s.id,s.generation}] = decibels;
    }
    bool observedVolume(uint64_t id, uint64_t generation, double decibels) {
        std::lock_guard<std::mutex> lock(mutex);
        const auto found = volumeChanges.find({id,generation});
        return found != volumeChanges.end() && found->second == decibels;
    }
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
    const std::string volumeHeaders = "Content-Type: text/parameters\r\n";
    const auto reportsVolume = [&](Client& peer, double expected) {
        const auto response = peer.request("GET_PARAMETER", "/stream", "volume\r\n", volumeHeaders);
        return response.status == 200 && response.body.rfind("volume: ", 0) == 0 &&
            std::stod(response.body.substr(8)) == expected;
    };
    const auto setAndObserveVolume = [&](double db) {
        require(a.request("SET_PARAMETER", "/stream", "volume: " + std::to_string(db) + "\r\n",
                          volumeHeaders).status == 200, "active AirPlay audio accepts sender volume");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        do {
            if (reportsVolume(a, db) && o.observedVolume(aId, 1, db)) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    };
    const bool reducedVolume = setAndObserveVolume(-20.0);
    const bool senderMute = setAndObserveVolume(-144.0);
    const bool independentVolume = reportsVolume(b, 0.0);
    const auto bAudioBefore = o.count(bId, false), bVideoBefore = o.count(bId, true);
    require(a.request("FLUSH", "/stream").status == 200, "A flush handled");
    require(a.request("TEARDOWN", "/stream", binary(plist_new_dict())).status == 200, "A full teardown handled");
    a.videoSocket.close();
    snapshots = service.snapshots(); require(snapshots.size() == 1 && snapshots[0].session.id == bId, "A teardown leaves B admitted");
    b.video(0x42, 2000); b.audio(0x32, 2, 88200, 2000);
    waitFor([&]{return o.count(bId, false) > bAudioBefore && o.count(bId, true) > bVideoBefore;}, "B media continues after A teardown");
    require(a.setup("A-again").status == 200, "new media generation on ended transport");
    const bool resetVolume = reportsVolume(a, 0.0);
    auto newSnapshots = service.snapshots();
    auto restarted = std::find_if(newSnapshots.begin(), newSnapshots.end(), [&](const auto& s){return s.session.verifiedPeerKey == a.publicKey;});
    require(restarted != newSnapshots.end() && restarted->session.id != aId && restarted->session.generation == 2,
            "new media identity/generation never aliases queued old media");
    a.videoSocket.close(); b.videoSocket.close(); service.stop(); service.stop();
    require(reducedVolume && senderMute, "AirPlay volume reaches the session observer and GET_PARAMETER readback");
    require(independentVolume && resetVolume, "sender volume is scoped to its session generation");
    {
        std::lock_guard<std::mutex> lock(o.mutex);
        require(o.live.empty() && o.ended.size() == 3 && !o.lateCallback, "exactly-once close after callbacks drain");
    }
    require(service.snapshots().empty() && service.port() == 0, "stop releases all contexts and listener");
    require(service.start(config, error), "service restarts after joined stop"); service.stop();
    require(o.controlEvents == 0, "normal service control diagnostics remain disabled without explicit opt-in");
    std::cout << "real pair-verify/FairPlay/UDP audio/TCP mirror: payload, format, time, teardown and generation isolation passed\n";
}
void capacityAndRollback() {
    Observation observer; AirPlayProtocolService service(observer); std::string error;
    const unsigned budgets[] = {7,10,13,16,19,22,25,28,31,34,37,40,43,46,49,52};
    for (unsigned n=1;n<=16;++n)
        require(AirPlayProtocolService::transportBudget(n) == budgets[n-1],
                "core capacity accepts every integer 1..16, independently of product presets");
    AirPlayProtocolService::Config config;
    for (const unsigned invalid : {0u,17u,65535u,~0u}) {
        require(AirPlayProtocolService::transportBudget(invalid) == 0, "out-of-range capacity never overflows transport budget");
        config.capacityPreset=invalid;
        require(!service.start(config,error) && service.port()==0 && service.snapshots().empty(),
                "invalid core capacity fails before allocating service");
    }
    config.capacityPreset = 1;
    observer.limit = 1; require(service.start(config, error), "capacity-one probe service");
    TimingPeer timing(3000); Client a(service.port()), b(service.port()); a.timingPort = b.timingPort = timing.port;
    a.verify(); b.verify(); a.fairplay(); b.fairplay();
    require(a.setup("A").status == 200 && b.setup("B").status == 453, "logical capacity refusal is not a transport refusal or eviction");
    require(service.snapshots().size() == 1, "refused setup owns no logical slot/children");
    a.socket.close(); waitFor([&]{return service.snapshots().empty();}, "disconnect reclaims only A reservation");
    require(b.setup("B").status == 200, "refused candidate can retry after slot released");
    service.stop();
    for (unsigned n : {2u, 3u, 4u, 5u, 9u, 16u}) {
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
    std::cout << "generic core capacities and logical reservation rollback passed (probe reject-new, not product FIFO)\n";
}
void receiverDisconnectIsScoped() {
    Observation o; AirPlayProtocolService service(o); AirPlayProtocolService::Config config;
    config.capacityPreset=2; std::string error; require(service.start(config,error),"receiver disconnect service");
    TimingPeer timing(19000); Client a(service.port()),b(service.port());
    a.timingPort=b.timingPort=timing.port;a.verify();b.verify();a.fairplay();b.fairplay();
    require(a.setup("identical-claim").status==200 && b.setup("identical-claim").status==200,"both peers admitted");
    auto sessions=service.snapshots();
    auto find=[&](const auto& peer){auto i=std::find_if(sessions.begin(),sessions.end(),[&](const auto& s){return s.session.verifiedPeerKey==peer;});require(i!=sessions.end(),"find exact verified session");return i->session;};
    const auto sa=find(a.publicKey),sb=find(b.publicKey);
    a.tracks(8);b.tracks(2);a.videoConfig(640,480,19000);b.videoConfig(640,480,19000);
    a.video(0x41,19000);b.video(0x42,19000);a.audio(0x31,1,44100,19000);b.audio(0x32,1,44100,19000);
    waitFor([&]{return o.count(sa.id,true) && o.count(sb.id,true) && o.count(sa.id,false) && o.count(sb.id,false);},"real media before receiver disconnect");
    require(!requestDisconnect(service,0,0) && !requestDisconnect(service,sa.id,sa.generation+1),"wrong/zero generation never disconnects a live peer");
    require(a.request("OPTIONS","*").status==200 && b.request("OPTIONS","*").status==200,"invalid disconnect leaves both controls usable");
    a.socket.write("OPT");
    require(b.request("OPTIONS","*").status==200,"fragmented A request leaves B responsive");
    a.socket.write("IONS * RTSP/1.0\r\nCSeq: 999\r\nContent-Length: 0\r\n\r\n");
    std::string fragmentedReply;char fragment[512];
    while(fragmentedReply.find("\r\n\r\n")==std::string::npos){const int n=recv(a.socket.fd,fragment,sizeof(fragment),0);require(n>0,"fragmented request response arrives");fragmentedReply.append(fragment,n);}
    require(fragmentedReply.find("RTSP/1.0 200 ")==0,"prefix fragments preserve normal protocol parsing");
    // A quiet/partial request must not prevent an operator from closing this connection.
    a.socket.write("O");std::this_thread::sleep_for(std::chrono::milliseconds(40));
    require(b.request("OPTIONS","*").status==200,"a partial A prefix must not monopolize B or the lifecycle owner");
    require(requestDisconnect(service,sa.id,sa.generation),"receiver must request exact session transport disconnect");
    try {waitFor([&]{const auto s=service.snapshots();return s.size()==1 && s.front().session.id==sb.id;},"only A closes after receiver request");}
    catch(...) {char probe{};std::cerr<<"disconnect timeout running="<<service.running()<<" target="<<sa.id<<" survivors=";
        for(const auto& s:service.snapshots())std::cerr<<s.session.id<<',';
        std::cerr<<" controlPeek="<<recv(a.socket.fd,&probe,1,MSG_PEEK)<<'\n';
        a.videoSocket.close();std::this_thread::sleep_for(std::chrono::milliseconds(500));
        std::cerr<<"after mirror peer closes active="<<service.snapshots().size()<<'\n';
        a.socket.close();std::this_thread::sleep_for(std::chrono::milliseconds(500));
        std::cerr<<"after control peer closes active="<<service.snapshots().size()<<'\n';throw;}
    char byte{};const int controlRead=recv(a.socket.fd,&byte,1,0);
    require(controlRead==0 || (controlRead==SOCKET_ERROR && WSAGetLastError()!=WSAETIMEDOUT),"A control socket observes remote close, not timeout");
    const int videoRead=recv(a.videoSocket.fd,&byte,1,0);
    require(videoRead==0 || (videoRead==SOCKET_ERROR && WSAGetLastError()!=WSAETIMEDOUT),"A mirror child socket also closes");
    const auto beforeAudio=o.count(sb.id,false),beforeVideo=o.count(sb.id,true);
    b.video(0x42,19000);b.audio(0x32,2,88200,19000);
    waitFor([&]{return o.count(sb.id,true)>beforeVideo && o.count(sb.id,false)>beforeAudio;},"B media continues after A receiver disconnect");
    require(b.request("OPTIONS","*").status==200,"B control remains usable");
    Client fresh(service.port());fresh.timingPort=timing.port;fresh.verify();fresh.fairplay();
    require(fresh.setup("identical-claim").status==200,"new connection can cast again");
    require(!requestDisconnect(service,sa.id,sa.generation) && fresh.request("OPTIONS","*").status==200,"stale target cannot close a new session");
    const auto current=service.snapshots();
    auto next=std::find_if(current.begin(),current.end(),[&](const auto& s){return s.session.id!=sb.id;});
    require(next!=current.end() && requestDisconnect(service,sb.id,sb.generation) && requestDisconnect(service,next->session.id,next->session.generation),"two pending disconnects cannot overwrite one another");
    waitFor([&]{return service.snapshots().empty();},"both requested sessions close");
    service.stop();require(!requestDisconnect(service,sb.id,sb.generation),"stopped service refuses stale requests");
    {std::lock_guard<std::mutex> lock(o.mutex);require(o.ended.size()==3 && !o.lateCallback && o.live.empty(),"each exact session closes once after its callbacks drain");}
    std::cout<<"receiver scoped disconnect closes transport/media, survives partial reads and preserves peers\n";
}
void partialConstruction() {
    raop_callbacks_t callbacks{}; callbacks.audio_process = audio; callbacks.video_process = video;
    auto* core = raop_init(&callbacks); require(core, "RAOP partially initialized core");
    require(raop_enable_session_service(core, 7) != 0, "factory is mandatory before session mode");
    raop_destroy(core); // init2 can fail; its caller must still own a destroyable core.
}
void persistedReceiverIdentityMustStartAndReload() {
    const auto directory = std::filesystem::temp_directory_path() / ("nearcast-airplay-key-test-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    require(std::filesystem::create_directory(directory), "fresh private test identity directory");
    Observation observer; AirPlayProtocolService service(observer); AirPlayProtocolService::Config config;
    config.keyFile = (directory / "receiver.pem").string(); std::string error;
    require(service.start(config, error), "service starts with a real newly persisted receiver key");
    Client a(service.port()); const auto first = a.request("POST", "/pair-setup", std::string(32, '\0'));
    require(first.status == 200 && first.body.size() == 32 && std::filesystem::file_size(config.keyFile) > 0,
            "real file-backed receiver identity is usable, not only in-memory fixtures");
    a.socket.close(); service.stop();
    require(service.start(config, error), "service reloads its persisted receiver key");
    Client b(service.port()); const auto second = b.request("POST", "/pair-setup", std::string(32, '\0'));
    require(second.status == 200 && second.body == first.body, "restart preserves the persisted receiver public identity");
    b.socket.close(); service.stop();
    require(std::filesystem::remove(config.keyFile) && std::filesystem::remove(directory), "remove only this fixture's generated private key/directory");
    std::cout << "file-backed receiver identity starts and reloads with stable public key\n";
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
void randomPasswordMustNotSurviveFullTeardown() {
    Harness h; h.randomPin = true; Server server(h, true); TimingPeer timing(5000);
    Client a(server.port); a.timingPort = timing.port; a.verify(); a.fairplay();
    auto first = a.setup("A"); require(first.status == 401, "initial random password required");
    std::string code;
    { std::lock_guard<std::mutex> lock(h.mutex); code = h.pins.at(1); }
    const auto oldAuthorization = Client::digest(Client::nonce(first), code.c_str());
    require(a.setup("A", oldAuthorization).status == 200, "initial random password authenticates media");
    require(a.request("FLUSH", "/stream").status == 200, "flush preserves current casting session");
    require(a.setup("duplicate").status == 409, "flush does not reopen or reauthenticate live media");
    require(a.request("TEARDOWN", "/stream", binary(plist_new_dict())).status == 200, "end casting but keep control TCP");
    auto second = a.setup("A-again");
    require(second.status == 401, "full teardown must require a fresh random password on reused control TCP");
    require(Client::nonce(second) != Client::nonce(first), "restarted casting has a fresh Digest challenge");
    auto replay = a.setup("A-again", oldAuthorization);
    require(replay.status == 401, "old casting authorization must not admit the new casting session");
    { std::lock_guard<std::mutex> lock(h.mutex); code = h.pins.at(1); }
    require(a.setup("A-again", Client::digest(Client::nonce(replay), code.c_str())).status == 200,
            "fresh random password can authenticate restarted casting");
    require(a.request("TEARDOWN", "/stream").status == 200, "empty-body full teardown cannot free uninitialized plist diagnostic storage");
    require(a.setup("after-empty-teardown").status == 401, "empty teardown preserves the fresh-password requirement on the next casting session");
    std::cout << "full teardown requires fresh random password, including same TCP reuse\n";
}
struct PasswordObservation : Observation {
    std::vector<ProtocolPasswordChallenge> challenges;
    std::map<uint64_t, ProtocolPasswordChallenge> pending;
    void passwordRequired(const ProtocolPasswordChallenge& challenge) noexcept override {
        std::lock_guard<std::mutex> lock(mutex); challenges.push_back(challenge); pending[challenge.candidateId] = challenge;
    }
    void passwordDismissed(uint64_t candidate, uint64_t challenge) noexcept override {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = pending.find(candidate);
        if (it != pending.end() && it->second.challengeId == challenge) pending.erase(it);
    }
    ProtocolPasswordChallenge last() {
        std::lock_guard<std::mutex> lock(mutex); require(!challenges.empty(), "password delivered to private observer"); return challenges.back();
    }
    size_t pendingCount() { std::lock_guard<std::mutex> lock(mutex); return pending.size(); }
    size_t displayCount() { std::lock_guard<std::mutex> lock(mutex); return challenges.size(); }
};
void discoveryRenameAndStopAll() {
    PasswordObservation o;AirPlayProtocolService service(o);AirPlayProtocolService::Config cfg;
    cfg.randomPassword=true;cfg.capacityPreset=4;std::string error;
    require(service.start(cfg,error),"discovery/stop-all isolated service");
    TimingPeer timing(32000);Client playing(service.port()),waiting(service.port());
    playing.timingPort=timing.port;playing.verify();playing.fairplay();auto challenge=playing.setup("playing");auto secret=o.last();
    require(playing.setup("playing",Client::digest(Client::nonce(challenge),secret.code.data())).status==200,"active fixture admission");
    require(waiting.request("POST","/pair-pin-start").status==200&&o.pendingCount()==1,"pre-verification password request exists independently");
    const auto identity=service.snapshots().front().session;const auto port=service.port();
    require(service.requestRename("NearCast isolated renamed"),"live name reconfiguration accepted on native owner");
    for(unsigned i=0;i<200&&service.discoveryState().name!="NearCast isolated renamed";++i)std::this_thread::sleep_for(std::chrono::milliseconds(5));
    require(service.discoveryState().name=="NearCast isolated renamed"&&service.discoveryState().publishState=="unpublished","unadvertised fixture never claims DNS publication");
    require(service.snapshots().size()==1&&service.snapshots()[0].session.id==identity.id&&service.port()==port&&playing.request("OPTIONS","*").status==200,"rename preserves verified media transport, identity and listener");
    require(service.requestDisconnectAll()>=2&&o.pendingCount()==0,"stop-all covers active and unauthenticated password transports");
    for(unsigned i=0;i<200&&!service.snapshots().empty();++i)std::this_thread::sleep_for(std::chrono::milliseconds(5));
    require(service.snapshots().empty()&&service.running()&&service.port()==port,"cleanup completes without stopping receiver listener");
    Client later(service.port());require(later.request("POST","/pair-pin-start").status==200&&o.pendingCount()==1,"a genuinely later request is still accepted");
    {std::lock_guard<std::mutex> lock(o.mutex);require(std::any_of(o.authentication.begin(),o.authentication.end(),[](const auto& e){return e.state==ProtocolAuthenticationEvent::State::WaitingForPassword;})&&std::any_of(o.authentication.begin(),o.authentication.end(),[](const auto& e){return e.state==ProtocolAuthenticationEvent::State::Ended;}),"secret-free authentication progress and closure are observable");}
    service.stop();
    std::cout<<"discovery owner rename, active/pending stop boundary and later authentication passed\n";
}
void advertisedRenamePreservesMedia() {
    Observation o;AirPlayProtocolService service(o);AirPlayProtocolService::Config cfg;
    const auto suffix=std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto directory=std::filesystem::temp_directory_path()/("nearcast-discovery-"+suffix);
    std::filesystem::create_directories(directory);cfg.keyFile=(directory/"isolated-discovery-key.pem").string();
    cfg.advertise=true;cfg.name="NearCast isolated "+suffix;cfg.receiverDeviceId="02:CA:26:10:24:01";
    std::string error;if(!service.start(cfg,error))throw std::runtime_error("isolated advertised service start failed: "+error);
    require(service.discoveryState().publishState=="published","both Bonjour registrations acknowledged, not merely requested");
    TimingPeer timing(34000);Client c(service.port());c.timingPort=timing.port;c.verify();c.fairplay();require(c.setup("discovery-fixture").status==200,"active transport before published rename");
    const auto session=service.snapshots().front().session;const auto renamed="NearCast renamed "+suffix;
    c.tracks(8);c.videoConfig(96,64,34000);c.video(0x51,34000);c.audio(0x61,1,44100,34000);
    waitFor([&]{return o.count(session.id,true)>0&&o.count(session.id,false)>0;},"encrypted audio/video ingress active before rename");
    const auto videoBefore=o.count(session.id,true),audioBefore=o.count(session.id,false);
    require(service.requestRename(renamed),"published rename accepted");
    for(unsigned i=0;i<800&&service.discoveryState().publishState=="republishing";++i)std::this_thread::sleep_for(std::chrono::milliseconds(5));
    require(service.discoveryState().name==renamed&&service.discoveryState().publishState=="published","replacement RAOP and AirPlay services acknowledged");
    require(service.snapshots().size()==1&&service.snapshots()[0].session.id==session.id&&c.request("OPTIONS","*").status==200&&c.request("GET","/info").status==200,"discovery replacement retains the active media owner and live metadata reader");
    c.video(0x52,34000);c.audio(0x62,2,44580,34000);
    waitFor([&]{return o.count(session.id,true)>videoBefore&&o.count(session.id,false)>audioBefore;},"the same encrypted media binding continues after discovery replacement without reauthentication");
    service.stop();std::filesystem::remove(cfg.keyFile);std::filesystem::remove(directory);
    std::cout<<"actual Bonjour name replacement preserves active transport and metadata lifetime\n";
}
void pairingPinHasAnIndependentPrivateLifetime() {
    PasswordObservation o;AirPlayProtocolService service(o);AirPlayProtocolService::Config cfg;
    cfg.randomPassword=true;cfg.passwordAttemptTimeoutSeconds=1;std::string error;
    require(service.start(cfg,error),"pairing PIN lifecycle service starts");
    Client a(service.port()),b(service.port());
    require(a.request("POST","/pair-pin-start").status==200,"RTSP pairing start supported");
    const auto pa=o.last();require(pa.kind==ProtocolPasswordChallenge::Kind::PairingPin&&o.pendingCount()==1,"pre-verification PIN is explicitly typed and privately delivered");
    require(b.request("POST","/pair-pin-start",{},"Host: localhost\r\n","HTTP/1.1",false).status==200,"HTTP pairing control supported");
    const auto pb=o.last();require(pa.candidateId!=pb.candidateId&&pa.challengeId!=pb.challengeId&&o.pendingCount()==2,"unverified transports cannot alias another pairing prompt");
    require(service.snapshots().empty(),"pairing challenge grants neither verified-peer identity nor media admission");
    require(a.request("POST","/pair-setup-pin","invalid").status==470&&o.pendingCount()==1,"failed PIN pairing retires only its own prompt");
    require(a.request("POST","/pair-pin-start").status==200,"fresh pairing attempt on same control transport");
    require(o.last().challengeId!=pa.challengeId,"pairing rotation cannot revive stale display identity");
    a.socket.close();
    require(b.request("OPTIONS","*").status==200&&o.pendingCount()==1,"closing an SRP transport retires its PIN, unlike a verified-peer Digest reconnect");
    const auto expiry=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(o.pendingCount()&&std::chrono::steady_clock::now()<expiry){service.poll();std::this_thread::sleep_for(std::chrono::milliseconds(10));}
    require(o.pendingCount()==0,"bounded timeout retires pairing prompt");
    auto start=plist_new_dict();plist_dict_set_item(start,"method",plist_new_string("pin"));plist_dict_set_item(start,"user",plist_new_string("expired-fixture"));
    require(b.request("POST","/pair-setup-pin",binary(start),"Content-Type: application/x-apple-binary-plist\r\n").status==470,"expired pairing PIN cannot resume SRP");
    require(b.request("POST","/play",{},"Host: localhost\r\n","HTTP/1.1",false).status==501,"pairing exception never enables HLS");
    service.stop();require(o.pendingCount()==0,"pairing shutdown keeps display empty");
    std::cout<<"Pre-verification PIN: RTSP/HTTP display, isolation, failure, cancellation and expiry passed\n";
}
void pendingPasswordMustSurviveControlReconnect() {
    pairingPinHasAnIndependentPrivateLifetime();
    PasswordObservation o; AirPlayProtocolService service(o); AirPlayProtocolService::Config cfg;
    cfg.randomPassword = true; cfg.capacityPreset = 4; std::string error;
    require(service.start(cfg, error), "cross-TCP password service");
    TimingPeer timing(7000); Client a(service.port()), b(service.port());
    a.timingPort = b.timingPort = timing.port;
    a.verify(false, "pending-password-A"); b.verify(false, "pending-password-B"); a.fairplay(); b.fairplay();
    auto ca = a.setup("identical-claim"); require(ca.status == 401, "A waits for user password"); const auto pa = o.last();
    auto cb = b.setup("identical-claim"); require(cb.status == 401, "B independently waits for user password"); const auto pb = o.last();
    const auto displaysBeforeReconnect = o.displayCount();
    a.socket.close();
    require(b.request("OPTIONS", "*").status == 200, "process earlier A closure before B control response");
    require(o.pendingCount() == 2, "A pending password must survive closed control TCP while user enters it");
    Client again(service.port()); again.timingPort = timing.port; again.verify(false, "pending-password-A"); again.fairplay();
    require(again.publicKey == a.publicKey && again.secret != a.secret, "same verified sender, independent new TCP ephemeral secret");
    auto fresh = again.setup("identical-claim"); require(fresh.status == 401, "reconnected TCP still needs its own Digest challenge");
    require(Client::nonce(fresh) != Client::nonce(ca) && o.pendingCount() == 2, "same pending password, independent nonce, no duplicate candidate");
    require(o.displayCount() == displaysBeforeReconnect + 1,
            "reconnecting verified sender reannounces its pending password for a new display lease");
    const auto redisplayed = o.last();
    require(redisplayed.candidateId == pa.candidateId && redisplayed.challengeId == pa.challengeId && redisplayed.code == pa.code,
            "redisplay preserves the original authentication attempt, challenge and password");
    require(pa.displayRequestId && redisplayed.displayRequestId > pb.displayRequestId,
            "redisplay carries a fresh local occurrence independent of the authentication challenge");
    auto replay = again.setup("identical-claim", Client::digest(Client::nonce(ca), pa.code.data()));
    require(replay.status == 401, "old TCP Digest cannot authenticate new TCP");
    require(o.displayCount() == displaysBeforeReconnect + 1,
            "repeated SETUP and failed Digest on the same transport do not renew the display lease");
    require(o.last().displayRequestId == redisplayed.displayRequestId,
            "same-transport retry retains its display occurrence");
    require(again.setup("identical-claim", Client::digest(Client::nonce(replay), pa.code.data())).status == 200,
            "original user-visible password authenticates same verified sender after TCP reconnect");
    require(b.setup("identical-claim", Client::digest(Client::nonce(cb), pb.code.data())).status == 200,
            "A reconnect does not alter B pending password or nonce");
    auto rows = service.snapshots(); require(rows.size() == 2 && o.pendingCount() == 0, "both isolated attempts consumed on authentication");
    for (const auto& row : rows) {
        const auto& expected = row.session.verifiedPeerKey == a.publicKey ? pa : pb;
        require(row.session.passwordAuthenticated && row.session.authenticationCandidateId == expected.candidateId &&
                row.session.passwordChallengeId == expected.challengeId, "session binds original authentication-attempt handles across TCP");
    }
    service.stop(); require(o.pendingCount() == 0, "stop clears pending state");
    std::cout << "pending password survives verified-peer TCP reconnect; nonces and other peers remain isolated\n";
}
void expiredAndConsumedPasswordsCannotAuthorizeReconnect() {
    PasswordObservation o; AirPlayProtocolService service(o); AirPlayProtocolService::Config cfg;
    cfg.randomPassword = true; cfg.capacityPreset = 4; std::string error;
    cfg.passwordAttemptTimeoutSeconds = 0; require(!service.start(cfg, error), "zero password deadline rejected");
    cfg.passwordAttemptTimeoutSeconds = 601; require(!service.start(cfg, error), "unbounded password deadline rejected");
    cfg.passwordAttemptTimeoutSeconds = 2; require(service.start(cfg, error), "expiring password attempts");
    TimingPeer timing(8000); Client unverified(service.port());
    require(unverified.setup("unverified").status == 470 && o.pendingCount() == 0, "unverified claims allocate no pending password");
    Client a(service.port()); a.timingPort = timing.port; a.verify(false, "password-expiry-peer"); a.fairplay();
    auto ca = a.setup("same-claim"); require(ca.status == 401, "initial expiring attempt"); const auto pa = o.last();
    a.socket.close(); std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    Client b(service.port()); b.timingPort = timing.port; b.verify(false, "password-expiry-peer"); b.fairplay();
    auto cb = b.setup("same-claim"); require(cb.status == 401 && o.pendingCount() == 1, "reconnect attaches original pending attempt");
    require(o.last().challengeId == pa.challengeId, "reconnect does not generate/extend a pending challenge");
    require(o.last().displayRequestId != pa.displayRequestId, "redisplay does not extend the fixed authentication expiry");
    std::this_thread::sleep_for(std::chrono::milliseconds(1100)); service.poll();
    require(o.pendingCount() == 0, "original deadline expires even after a later control reconnect");
    auto expired = b.setup("same-claim", Client::digest(Client::nonce(cb), pa.code.data()));
    require(expired.status == 401, "expired original authorization cannot authenticate");
    const auto pb = o.last(); require(pb.candidateId != pa.candidateId && pb.challengeId != pa.challengeId, "expired attempt receives fresh handles");
    require(b.setup("same-claim", Client::digest(Client::nonce(expired), pb.code.data())).status == 200, "fresh attempt authenticates after expiry");
    Client c(service.port()); c.timingPort = timing.port; c.verify(false, "password-expiry-peer"); c.fairplay();
    auto cc = c.setup("same-claim"); require(cc.status == 401, "consumed attempt is not reusable on a new TCP");
    const auto pc = o.last(); require(pc.candidateId != pb.candidateId && pc.challengeId != pb.challengeId, "same verified peer gets a new attempt after consumption");
    require(c.setup("same-claim", Client::digest(Client::nonce(expired), pb.code.data())).status == 401, "consumed old Digest cannot authorize new attempt");
    service.stop(); require(o.pendingCount() == 0, "stop clears pending passwords after authenticated and unauthenticated transports drain");
    std::cout << "pending deadline is fixed across TCPs; expired and consumed authorization cannot admit\n";
}
void pendingPasswordsAreBoundedIndependentlyOfOpenTcpCount() {
    PasswordObservation o; AirPlayProtocolService service(o); AirPlayProtocolService::Config cfg;
    cfg.randomPassword = true; cfg.capacityPreset = 1; std::string error;
    require(service.start(cfg, error), "bounded password pool service");
    for (unsigned i = 0; i < 7; ++i) { // Hand-derived product preset 1 -> 7 candidate transports/attempts.
        Client c(service.port()); c.verify();
        require(c.setup("identical-claim").status == 401, "verified distinct peer reserves one pending attempt");
    }
    require(o.pendingCount() == 7 && service.snapshots().empty(), "closed TCPs retain only a bounded pending pool, no media slots");
    Client excess(service.port()); excess.verify();
    require(excess.setup("identical-claim").status == 503 && o.pendingCount() == 7, "new peer denied without evicting another waiting password");
    service.stop(); require(o.pendingCount() == 0, "stop retires a full pending pool");
    require(service.start(cfg, error), "pool starts empty after stop");
    Client next(service.port()); next.verify(); require(next.setup("next").status == 401 && o.pendingCount() == 1, "fresh pending admission after stop");
    service.stop();
    std::cout << "pending password bounds survive sequential TCP churn and reset on stop\n";
}
void passwordProviderCannotPromoteFailedDigest() {
#if RAOP_SESSION_SERVICE_API_VERSION >= 2
    Harness h; h.promoteFailedDigest = true; Server server(h, true); TimingPeer timing(9000);
    Client c(server.port); c.timingPort = timing.port; c.verify(); c.fairplay();
    auto challenge = c.setup("candidate"); require(challenge.status == 401, "provider still requires a native Digest challenge");
    auto bad = c.setup("candidate", Client::digest(Client::nonce(challenge), "0000"));
    require(bad.status == 401 && h.admitted.empty(), "provider returning true cannot promote failed native Digest");
    { std::lock_guard<std::mutex> lock(h.mutex); ++h.passwordChallengeId; }
    // Force identical digits across distinct challenges, not a probabilistic RNG test.
    auto replaced = c.setup("candidate", Client::digest(Client::nonce(bad), "1234"));
    require(replaced.status == 401 && h.admitted.empty(), "new password challenge invalidates old nonce even when random digits repeat");
    require(c.setup("candidate", Client::digest(Client::nonce(replaced), "1234")).status == 200, "current challenge nonce plus native Digest and provider approval admits");
    std::cout << "optional password provider cannot bypass native Digest verification\n";
#endif
}
void serviceRandomPasswordIsScopedAndRenewed() {
    PasswordObservation o; AirPlayProtocolService service(o); AirPlayProtocolService::Config cfg;
    cfg.randomPassword = true; cfg.capacityPreset = 4; std::string error;
    require(service.start(cfg, error), "random-password service starts");
    TimingPeer timing(6000); Client a(service.port()), b(service.port());
    a.timingPort = b.timingPort = timing.port; a.verify(); b.verify(); a.fairplay(); b.fairplay();
    auto ca = a.setup("A"); require(ca.status == 401, "service requires random password before A admission");
    const auto pa = o.last();
    require(pa.candidateId && pa.challengeId && pa.code[4] == 0 &&
            std::all_of(pa.code.begin(), pa.code.begin()+4, [](char c){return c >= '0' && c <= '9';}), "four random digits, no fallback/empty code");
    auto cb = b.setup("B"); require(cb.status == 401, "B also requires independent password");
    auto pb = o.last();
    require(pa.candidateId != pb.candidateId && pa.challengeId != pb.challengeId && o.pendingCount() == 2,
            "independent pending candidate challenges, not logical media sessions");
    require(service.snapshots().empty(), "password candidates consume no logical media slots");
    const auto wrongCode = std::string(pb.code.data()) == "0000" ? "0001" : "0000";
    cb = b.setup("B", Client::digest(Client::nonce(cb), wrongCode));
    require(cb.status == 401, "valid Digest with a wrong four-digit code cannot authenticate");
    for (int i = 0; i < 7; ++i) { cb = b.setup("B", "Digest malformed"); require(cb.status == 401, "B wrong password cannot admit"); }
    pb = o.last();
    require(a.setup("A", Client::digest(Client::nonce(ca), pa.code.data())).status == 200, "B retries do not invalidate A code/nonce");
    require(b.setup("B", Client::digest(Client::nonce(cb), pb.code.data())).status == 200, "B rotated code admits B only");
    auto rows = service.snapshots(); require(rows.size() == 2 && o.pendingCount() == 0, "accepted passwords dismissed from display");
    for (const auto& row : rows) {
        const bool isA = row.session.verifiedPeerKey == a.publicKey;
        require(row.session.passwordAuthenticated && row.session.authenticationCandidateId == (isA ? pa.candidateId : pb.candidateId) &&
                row.session.passwordChallengeId == (isA ? pa.challengeId : pb.challengeId), "admission binds successful private challenge to verified session");
    }
    require(a.request("FLUSH", "/stream").status == 200 && o.pendingCount() == 0, "pause/flush does not rotate passwords");
    require(a.request("TEARDOWN", "/stream", binary(plist_new_dict())).status == 200, "A complete casting teardown");
    auto again = a.setup("A-again"); require(again.status == 401, "new casting on old control TCP requires new password");
    auto pa2 = o.last();
    require(pa2.candidateId != pa.candidateId && pa2.challengeId != pa.challengeId, "new casting has fresh attempt handles even on same TCP");
    require(service.snapshots().size() == 1 && service.snapshots()[0].session.verifiedPeerKey == b.publicKey, "B stays authenticated during A reconnect");
    auto old = a.setup("A-again", Client::digest(Client::nonce(ca), pa.code.data()));
    require(old.status == 401, "old Digest cannot authorize new casting");
    require(a.setup("A-again", Client::digest(Client::nonce(old), pa2.code.data())).status == 200, "new code works on same TCP");
    Client c(service.port()); c.timingPort = timing.port; c.verify(); c.fairplay();
    require(c.setup("C").status == 401, "fresh TCP requires its own random code");
    require(o.last().candidateId != pa.candidateId && o.last().candidateId != pb.candidateId, "fresh transport gets a nonaliasing candidate handle");
    c.socket.close(); require(b.request("OPTIONS", "*").status == 200 && o.pendingCount() == 1, "disconnect alone does not cancel C's waiting password");
    Client d(service.port()); d.timingPort = timing.port; d.verify(); d.fairplay();
    auto cd = d.setup("D"); require(cd.status == 401, "capacity candidate authenticates before admission");
    auto pd = o.last();
    require(d.setup("D", Client::digest(Client::nonce(cd), pd.code.data())).status == 453, "correct password does not bypass capacity");
    require(o.pendingCount() == 1, "successful D authentication clears D even if capacity refuses; C remains independent");
    require(b.request("TEARDOWN", "/stream", binary(plist_new_dict())).status == 200, "B frees a logical slot");
    require(d.setup("D-retry").status == 200, "authenticated but never admitted candidate can retry after capacity frees");
    service.stop(); require(o.pendingCount() == 0, "stop clears password display state");
    require(o.noLiveAuthentication(),"complete stop leaves no phantom incoming attempt after reconnect/teardown");
    std::cout << "service random passwords: challenge isolation, retry, same/new TCP reconnect and private dismissal passed\n";
}
}
#include "prepared_access_code_fixture.h"
int main() {
    WSADATA sockets{};
    if (WSAStartup(MAKEWORD(2, 2), &sockets)) return 1;
    struct NetworkOwner { ~NetworkOwner() { WSACleanup(); } } networkOwner;
    try { preparedAccessCodeIsFrozenAcrossConcurrentJoins(); pairingPinHasAnIndependentPrivateLifetime(); advertisedRenamePreservesMedia(); discoveryRenameAndStopAll(); partialConstruction(); persistedReceiverIdentityMustStartAndReload(); pendingPasswordMustSurviveControlReconnect(); expiredAndConsumedPasswordsCannotAuthorizeReconnect(); pendingPasswordsAreBoundedIndependentlyOfOpenTcpCount(); passwordProviderCannotPromoteFailedDigest(); authenticationIsolation(); randomPinIsolation(); randomPasswordMustNotSurviveFullTeardown(); serviceRandomPasswordIsScopedAndRenewed(); legacyAdmission(); mediaIsolationAndService(); receiverDisconnectIsScoped(); capacityAndRollback(); return 0; }
    catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
