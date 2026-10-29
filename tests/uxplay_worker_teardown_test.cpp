// Real protocol workers and sockets; no private structs or production test hooks.
// Regression: running=false must NOT let destroy escape a final callback.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
extern "C" {
#include "raop.h"
#include "raop_rtp.h"
#include "raop_rtp_mirror.h"
}
#include <array>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

using namespace std::chrono_literals;
namespace {
void require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
struct Barrier {
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false, released = false, finished = false;
    HANDLE worker = nullptr;
    void hold() {
        std::unique_lock<std::mutex> lock(mutex);
        worker = OpenThread(SYNCHRONIZE, FALSE, GetCurrentThreadId());
        entered = true;
        cv.notify_all();
        cv.wait(lock, [&] { return released; });
        finished = true;
        cv.notify_all();
    }
    void wait() {
        std::unique_lock<std::mutex> lock(mutex);
        require(cv.wait_for(lock, 4s, [&] { return entered; }), "real worker did not reach final callback");
    }
    void release() {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
        cv.notify_all();
    }
    void waitExited() {
        require(worker && WaitForSingleObject(worker, 4000) == WAIT_OBJECT_0, "worker must exit after barrier release");
        CloseHandle(worker);
        worker = nullptr;
    }
};
void reset(void* cls, int) { static_cast<Barrier*>(cls)->hold(); }
void videoReset(void* cls) { static_cast<Barrier*>(cls)->hold(); }
int codec(void*, video_codec_t) { return 0; }
raop_callbacks_t callbacks(Barrier* barrier) {
    raop_callbacks_t cb{};
    cb.cls = barrier;
    cb.conn_reset = reset;
    cb.video_reset = videoReset;
    cb.video_set_codec = codec;
    return cb;
}
struct Fixture {
    logger_t* logger = logger_init();
    raop_callbacks_t cb;
    raop_ntp_t* ntp;
    explicit Fixture(Barrier* barrier) : cb(callbacks(barrier)) {
        timing_protocol_t protocol = NTP;
        ntp = raop_ntp_init(logger, &cb, "127.0.0.1", 4, 9, &protocol);
        require(ntp != nullptr, "NTP allocation failed");
    }
    ~Fixture() { raop_ntp_destroy(ntp); logger_destroy(logger); }
};
SOCKET connectMirror(unsigned short port) {
    SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    require(client != INVALID_SOCKET, "client allocation failed");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    require(connect(client, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0, "mirror connection failed");
    return client;
}
template<class Action> bool waitsForCallback(Barrier& barrier, Action action) {
    std::promise<void> entered, returned;
    auto begin = entered.get_future();
    auto done = returned.get_future();
    std::thread owner([&] { entered.set_value(); action(); returned.set_value(); });
    begin.wait();
    // The blocked callback cannot finish until explicitly released below.
    const bool waited = done.wait_for(150ms) == std::future_status::timeout;
    barrier.release();
    if (done.wait_for(4s) != std::future_status::ready) {
        std::cerr << "lifecycle owner failed to join within deadline\n";
        std::abort();
    }
    owner.join();
    barrier.waitExited();
    require(barrier.finished, "callback must finish before teardown returns");
    return waited;
}
void mirrorFinalCallback(bool unsupported) {
    Barrier barrier;
    Fixture fixture(&barrier);
    unsigned char key[16]{};
    auto* mirror = raop_rtp_mirror_init(fixture.logger, &fixture.cb, fixture.ntp, "127.0.0.1", 4, key);
    require(mirror != nullptr, "mirror allocation failed");
    unsigned short port = 0;
    raop_rtp_mirror_start(mirror, &port, 0);
    require(port != 0, "mirror must bind ephemeral listener");
    SOCKET client = connectMirror(port);
    if (unsupported) {
        // Native 128-byte codec header: type 1, zero payload, not a stop packet.
        std::array<char, 128> header{};
        header[4] = 1;
        require(send(client, header.data(), static_cast<int>(header.size()), 0) == header.size(), "codec header send failed");
    } else {
        // Abortive close after accept deterministically enters native conn_reset.
        // First send a partial header so the worker has accepted this connection.
        char byte = 0;
        require(send(client, &byte, 1, 0) == 1, "partial header send failed");
        linger abortive{1, 0};
        setsockopt(client, SOL_SOCKET, SO_LINGER, reinterpret_cast<char*>(&abortive), sizeof(abortive));
        closesocket(client);
        client = INVALID_SOCKET;
    }
    barrier.wait();
    const bool waited = waitsForCallback(barrier, [&] { raop_rtp_mirror_destroy(mirror); });
    if (client != INVALID_SOCKET) closesocket(client);
    require(waited, unsupported ? "destroy returned while final video_reset was held" : "destroy returned while final conn_reset was held");
    SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET; addr.sin_port = htons(port); addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int connected = connect(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    closesocket(probe);
    require(connected == SOCKET_ERROR, "destroy must close mirror listener");
    std::cout << (unsupported ? "unsupported-codec" : "connection-reset") << ": final callback joined before destroy\n";
}
struct LogBarrier {
    Barrier barrier;
    std::string terminal;
    static void log(void* cls, int, const char* message) {
        auto& self = *static_cast<LogBarrier*>(cls);
        if (self.terminal == message) self.barrier.hold();
    }
};
struct ReservedPort {
    SOCKET socket = INVALID_SOCKET;
    unsigned short port = 0;
    explicit ReservedPort(bool udp, unsigned short requested = 0) {
        socket = ::socket(AF_INET, udp ? SOCK_DGRAM : SOCK_STREAM, udp ? IPPROTO_UDP : IPPROTO_TCP);
        require(socket != INVALID_SOCKET, "port reservation allocation failed");
        BOOL exclusive = TRUE;
        require(setsockopt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<char*>(&exclusive), sizeof(exclusive)) == 0,
                "exclusive reservation failed");
        sockaddr_in addr{};
        addr.sin_family = AF_INET; addr.sin_port = htons(requested);
        require(bind(socket, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0, "stopped worker must release its port");
        int size = sizeof(addr);
        require(getsockname(socket, reinterpret_cast<sockaddr*>(&addr), &size) == 0, "reservation address failed");
        port = ntohs(addr.sin_port);
    }
    ~ReservedPort() { closesocket(socket); }
};
void mirrorIdleAndBindFailure() {
    Barrier unused;
    Fixture fixture(&unused);
    unsigned char key[16]{};
    auto* mirror = raop_rtp_mirror_init(fixture.logger, &fixture.cb, fixture.ntp, "127.0.0.1", 4, key);
    for (int cycle = 0; cycle < 3; ++cycle) {
        unsigned short port = 0;
        raop_rtp_mirror_start(mirror, &port, 0);
        require(port != 0, "idle mirror must start");
        raop_rtp_mirror_stop(mirror); raop_rtp_mirror_stop(mirror);
        ReservedPort freed(false, port);
    }
    {
        ReservedPort busy(false);
        auto port = busy.port;
        raop_rtp_mirror_start(mirror, &port, 0);
        raop_rtp_mirror_stop(mirror);
    }
    raop_rtp_mirror_destroy(mirror);
    auto* audio = raop_rtp_init(fixture.logger, &fixture.cb, fixture.ntp, "127.0.0.1", 4, key, key);
    {
        ReservedPort busy(true);
        unsigned short remote = 0, control = busy.port, data = 0;
        unsigned char ct = 8; unsigned int rate = 44100;
        raop_rtp_start_audio(audio, &remote, &control, &data, &ct, &rate);
        require(!raop_rtp_is_running(audio), "failed audio bind must not publish running worker");
        raop_rtp_stop(audio);
        auto timing = busy.port;
        raop_ntp_start(fixture.ntp, &timing);
        raop_ntp_stop(fixture.ntp);
    }
    raop_rtp_destroy(audio);
    std::cout << "idle mirror restart/repeated stop and all socket-start failure cleanups\n";
}
void ordinaryWorkers() {
    Barrier unused;
    Fixture fixture(&unused);
    unsigned char key[16]{}, iv[16]{};
    auto* audio = raop_rtp_init(fixture.logger, &fixture.cb, fixture.ntp, "127.0.0.1", 4, key, iv);
    require(audio != nullptr, "audio allocation failed");
    for (int cycle = 0; cycle < 3; ++cycle) {
        unsigned short remote = 0, control = 0, data = 0, timing = 0;
        unsigned char ct = 8;
        unsigned int rate = 44100;
        raop_rtp_start_audio(audio, &remote, &control, &data, &ct, &rate);
        raop_ntp_start(fixture.ntp, &timing);
        require(control && data && timing, "real workers must bind sockets");
        raop_rtp_stop(audio); raop_rtp_stop(audio);
        raop_ntp_stop(fixture.ntp); raop_ntp_stop(fixture.ntp);
        ReservedPort freedControl(true, control), freedData(true, data), freedTiming(true, timing);
    }
    // Hold each worker's actual terminal logging callback, not a simulated task.
    LogBarrier audioLog;
    audioLog.terminal = "raop_rtp exiting thread";
    logger_set_level(fixture.logger, LOGGER_DEBUG);
    logger_set_callback(fixture.logger, LogBarrier::log, &audioLog);
    unsigned short remote = 0, control = 0, data = 0;
    unsigned char ct = 8; unsigned int rate = 44100;
    raop_rtp_start_audio(audio, &remote, &control, &data, &ct, &rate);
    std::promise<void> stopped;
    auto done = stopped.get_future();
    std::thread owner([&] { raop_rtp_stop(audio); stopped.set_value(); });
    audioLog.barrier.wait();
    const bool waited = done.wait_for(150ms) == std::future_status::timeout;
    audioLog.barrier.release();
    owner.join(); audioLog.barrier.waitExited();
    require(waited, "audio stop must join final worker activity");
    raop_rtp_destroy(audio);
    LogBarrier ntpLog;
    ntpLog.terminal = "raop_ntp exiting thread";
    logger_set_callback(fixture.logger, LogBarrier::log, &ntpLog);
    unsigned short timing = 0;
    raop_ntp_start(fixture.ntp, &timing);
    std::promise<void> ntpStopped;
    auto ntpDone = ntpStopped.get_future();
    std::thread ntpOwner([&] { raop_ntp_stop(fixture.ntp); ntpStopped.set_value(); });
    ntpLog.barrier.wait();
    const bool ntpWaited = ntpDone.wait_for(150ms) == std::future_status::timeout;
    ntpLog.barrier.release();
    ntpOwner.join(); ntpLog.barrier.waitExited();
    require(ntpWaited, "NTP stop must join final worker activity");
    logger_set_callback(fixture.logger, nullptr, nullptr);
    std::cout << "audio/NTP: active stop, repeated stop, restart and final worker join\n";
}
}
int main() {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 2;
    try {
        mirrorFinalCallback(false);
        mirrorFinalCallback(true);
        ordinaryWorkers();
        mirrorIdleAndBindFailure();
        WSACleanup();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
