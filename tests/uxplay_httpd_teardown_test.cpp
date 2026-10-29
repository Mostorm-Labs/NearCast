// Actual HTTP worker and loopback sockets. No copied state machine/private offsets.
#include <winsock2.h>
#include <windows.h>
extern "C" {
#include "httpd.h"
}
#include <atomic>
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
void require(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }
struct Context {
    std::mutex mutex;
    std::condition_variable cv;
    bool terminal = false, release = false;
    HANDLE worker = nullptr;
    bool holdTerminal = true;
    std::atomic<int> opened{0}, closed{0}, requests{0};
    std::atomic<bool> selectError{false}, faultApplied{false};
    httpd_t* service = nullptr;
    static void* open(void* cls, unsigned char*, int, unsigned char*, int, unsigned int) {
        auto* self = static_cast<Context*>(cls);
        ++self->opened;
        self->cv.notify_all();
        return self;
    }
    static void close(void* cls) { ++static_cast<Context*>(cls)->closed; }
    static void request(void* cls, http_request_t*, http_response_t** response) {
        ++static_cast<Context*>(cls)->requests;
        *response = http_response_create();
        http_response_init(*response, "RTSP/1.0", 200, "OK");
        http_response_finish(*response, nullptr, 0);
    }
    static void log(void* cls, int, const char* message) {
        auto& self = *static_cast<Context*>(cls);
        if (std::string(message).find("httpd error in select:") == 0) self.selectError = true;
        if (std::string(message) != "Exiting httpd thread" || !self.holdTerminal) return;
        std::unique_lock<std::mutex> lock(self.mutex);
        self.worker = OpenThread(SYNCHRONIZE, FALSE, GetCurrentThreadId());
        self.terminal = true;
        self.cv.notify_all();
        self.cv.wait(lock, [&] { return self.release; });
    }
    static void fault(void* cls) {
        auto& self = *static_cast<Context*>(cls);
        // Executed on the real worker after accept publication. No new handles
        // are allocated until cleanup completes, so this cannot close a reused fd.
        const int fd = httpd_get_connection_socket(self.service, &self);
        self.faultApplied = fd >= 0 && closesocket(static_cast<SOCKET>(fd)) == 0;
    }
    void waitTerminal() {
        std::unique_lock<std::mutex> lock(mutex);
        require(cv.wait_for(lock, 5s, [&] { return terminal; }), "HTTP worker did not reach terminal callback");
    }
};
struct Fixture {
    Context context;
    logger_t* logger = logger_init();
    explicit Fixture(bool hold = true) {
        context.holdTerminal = hold;
        logger_set_level(logger, LOGGER_DEBUG);
        logger_set_callback(logger, Context::log, &context);
        httpd_callbacks_t callbacks{};
        callbacks.opaque = &context; callbacks.conn_init = Context::open;
        callbacks.conn_destroy = Context::close; callbacks.conn_request = Context::request;
        context.service = httpd_init(logger, &callbacks, 0);
        require(context.service != nullptr, "HTTP init failed");
    }
    ~Fixture() { if (context.service) httpd_destroy(context.service); logger_destroy(logger); }
    unsigned short start() {
        unsigned short port = 0;
        require(httpd_start(context.service, &port) == 1 && port, "HTTP must start on ephemeral port");
        return port;
    }
};
SOCKET connectClient(unsigned short port) {
    SOCKET fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    require(fd != INVALID_SOCKET, "client socket allocation failed");
    sockaddr_in addr{};
    addr.sin_family = AF_INET; addr.sin_port = htons(port); addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    require(connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0, "loopback accept failed");
    DWORD timeout = 3000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&timeout), sizeof(timeout));
    return fd;
}
void finalCallback(bool selfExit) {
    Fixture fixture;
    auto& context = fixture.context;
    SOCKET client = connectClient(fixture.start());
    {
        std::unique_lock<std::mutex> lock(context.mutex);
        require(context.cv.wait_for(lock, 3s, [&] { return context.opened == 1; }), "connection must open");
    }
    if (selfExit) {
        httpd_request_deferred_callback(context.service, Context::fault, &context);
        context.waitTerminal();
        require(context.faultApplied && context.selectError, "must exercise actual self-exit, not normal stop");
    }
    std::promise<void> entered, returned;
    auto started = entered.get_future(), done = returned.get_future();
    std::thread owner([&] { entered.set_value(); httpd_destroy(context.service); returned.set_value(); });
    started.wait();
    if (!selfExit) context.waitTerminal();
    const bool waited = done.wait_for(150ms) == std::future_status::timeout;
    {
        std::lock_guard<std::mutex> lock(context.mutex);
        context.release = true;
        context.cv.notify_all();
    }
    require(done.wait_for(4s) == std::future_status::ready, "HTTP owner did not finish destroy");
    owner.join(); context.service = nullptr;
    require(context.worker && WaitForSingleObject(context.worker, 4000) == WAIT_OBJECT_0, "HTTP worker must exit before logger is freed");
    CloseHandle(context.worker); closesocket(client);
    require(context.closed == 1, "HTTP connection cleanup must finish once");
    require(waited, "HTTP destroy returned while final callback was held");
    std::cout << (selfExit ? "self-exit" : "normal-stop") << ": destroy joined terminal callback\n";
}
void restartAndResponse() {
    Fixture fixture(false);
    for (int cycle = 0; cycle < 3; ++cycle) {
        auto port = fixture.start();
        SOCKET client = connectClient(port);
        const std::string request = "GET /ping RTSP/1.0\r\nCSeq: 1\r\n\r\n";
        require(send(client, request.data(), static_cast<int>(request.size()), 0) == request.size(), "request send failed");
        char buffer[256]{};
        int count = recv(client, buffer, sizeof(buffer), 0);
        require(count > 0 && std::string(buffer, count).find("200 OK") != std::string::npos, "real HTTP response must survive restart");
        httpd_stop(fixture.context.service); httpd_stop(fixture.context.service);
        require(!httpd_is_running(fixture.context.service), "stopped worker must be joined");
        closesocket(client);
        require(fixture.context.opened == cycle + 1 && fixture.context.closed == cycle + 1, "connection callbacks must remain balanced");
    }
    std::cout << "real responses, repeated stop and restart preserved\n";
}
}
int main() {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) return 2;
    try { finalCallback(true); finalCallback(false); restartAndResponse(); WSACleanup(); return 0; }
    catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
