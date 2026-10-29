// Actual RAOP accept/request/close boundary; no Bonjour registration or renderer.
// A transport callback scope is NOT an authenticated logical AirPlay sender.
#include <winsock2.h>
#include <ws2tcpip.h>
#include "raop.h"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
struct Event { int scope; std::string kind; };
struct Harness;
struct Context { Harness* owner; int scope; };
struct Harness {
    Context service{this, 0};
    std::mutex mutex;
    std::vector<Event> events;
    int nextScope = 0;
    bool rejectNext = false;
    bool invalidNext = false;
    void record(int id, const char* kind) {
        std::lock_guard<std::mutex> lock(mutex);
        events.push_back({id, kind});
    }
    std::vector<Event> read() {
        std::lock_guard<std::mutex> lock(mutex);
        return events;
    }
    int count(int id, const char* kind) {
        const auto copy = read();
        return static_cast<int>(std::count_if(copy.begin(), copy.end(), [&](const auto& e) {
            return e.scope == id && e.kind == kind;
        }));
    }
};
void note(void* cls, const char* kind) {
    auto* context = static_cast<Context*>(cls);
    context->owner->record(context->scope, kind);
}
void opened(void* cls) { note(cls, "open"); }
void closed(void* cls) { note(cls, "close"); }
void flushed(void* cls) { note(cls, "flush"); }
void feedback(void* cls) { note(cls, "feedback"); }
void audio(void* cls, raop_ntp_t*, audio_decode_struct*) { note(cls, "audio"); }
void video(void* cls, raop_ntp_t*, video_decode_struct*) { note(cls, "video"); }
raop_callbacks_t callbacks(Context* context) {
    raop_callbacks_t result{};
    result.cls = context;
    result.audio_process = audio;
    result.video_process = video;
    result.conn_init = opened;
    result.conn_destroy = closed;
    result.video_flush = flushed;
    result.conn_feedback = feedback;
    return result;
}
#if defined(RAOP_CALLBACK_SCOPES_API_VERSION)
int createScope(void* cls, raop_callbacks_t* output) {
    auto* harness = static_cast<Harness*>(cls);
    std::lock_guard<std::mutex> lock(harness->mutex);
    if (std::exchange(harness->rejectNext, false)) {
        harness->events.push_back({0, "rejected"});
        return -1;
    }
    auto* context = new Context{harness, ++harness->nextScope};
    *output = callbacks(context);
    if (std::exchange(harness->invalidNext, false)) output->video_process = nullptr;
    harness->events.push_back({context->scope, "created"});
    return 0;
}
void releaseScope(void*, const raop_callbacks_t* table) {
    auto* context = static_cast<Context*>(table->cls);
    note(context, "released");
    delete context;
}
#endif
template<class Predicate> void waitFor(Predicate predicate, const char* message) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do {
        if (predicate()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    } while (std::chrono::steady_clock::now() < limit);
    require(false, message);
}
struct Client {
    SOCKET socket = INVALID_SOCKET;
    explicit Client(unsigned short port) {
        socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        require(socket != INVALID_SOCKET, "loopback client socket must open");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
            close();
            require(false, "loopback client must connect");
        }
        DWORD timeout = 2000;
        setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    }
    Client(const Client&) = delete;
    void close() {
        if (socket != INVALID_SOCKET) { closesocket(socket); socket = INVALID_SOCKET; }
    }
    ~Client() { close(); }
    void sendFeedback() {
        const std::string request = "POST /feedback RTSP/1.0\r\nCSeq: 1\r\nContent-Length: 0\r\n\r\n";
        require(send(socket, request.data(), static_cast<int>(request.size()), 0) == request.size(),
                "feedback request must be written");
        std::string response;
        char bytes[1024];
        while (response.find("\r\n\r\n") == std::string::npos) {
            const auto size = recv(socket, bytes, sizeof(bytes), 0);
            require(size > 0, "feedback response must complete");
            response.append(bytes, size);
        }
        require(response.find("RTSP/1.0 200 OK") == 0, "surviving peer must receive a successful response");
    }
};
struct Server {
    raop_t* raop = nullptr;
    unsigned short port = 0;
    Server(Harness& harness, bool scoped) {
        auto table = callbacks(&harness.service);
        raop = raop_init(&table);
        require(raop != nullptr, "RAOP service must initialize");
        raop_set_log_level(raop, 3);
#if defined(RAOP_CALLBACK_SCOPES_API_VERSION)
        if (scoped) {
            raop_callback_factory_t invalid{&harness, createScope, nullptr};
            require(raop_set_callback_factory(raop, &invalid) != 0,
                    "factory without a release owner must be rejected");
            raop_callback_factory_t factory{&harness, createScope, releaseScope};
            require(raop_set_callback_factory(raop, &factory) == 0, "factory must configure before init2");
        }
#else
        (void)scoped; // Run the same identity oracle against the pre-feature implementation.
#endif
        // Empty keyfile keeps a disposable test identity in memory only.
        require(raop_init2(raop, 0, "callback-scope-test", "") == 0, "RAOP HTTP core must initialize");
        require(raop_start_httpd(raop, &port) > 0 && port != 0, "ephemeral RAOP listener must start");
#if defined(RAOP_CALLBACK_SCOPES_API_VERSION)
        require(raop_set_callback_factory(raop, nullptr) != 0, "factory cannot change after init2");
#endif
    }
    void stop() { if (raop) { raop_destroy(raop); raop = nullptr; } }
    ~Server() { stop(); }
};
void scopedConnections() {
    Harness harness;
    Server server(harness, true);
    Client a(server.port), b(server.port);
    waitFor([&] {
        const auto events = harness.read();
        return std::count_if(events.begin(), events.end(), [](const auto& e) { return e.kind == "open"; }) == 2;
    }, "two real transport connections must be accepted");
    require(harness.count(1, "open") == 1 && harness.count(2, "open") == 1 &&
                harness.count(0, "open") == 0,
            "two accepted transports must not share the service callback context");
#if defined(RAOP_CALLBACK_SCOPES_API_VERSION)
    {
        std::lock_guard<std::mutex> lock(harness.mutex);
        harness.rejectNext = true;
    }
    Client rejected(server.port);
    waitFor([&] { return harness.count(0, "rejected") == 1; }, "factory refusal must reject the new scope");
    {
        std::lock_guard<std::mutex> lock(harness.mutex);
        harness.invalidNext = true;
    }
    Client invalid(server.port);
    waitFor([&] { return harness.count(3, "released") == 1; }, "invalid callback table must be released");
    require(harness.count(3, "open") == 0, "invalid callback table must never be published");
#endif
    a.close();
    waitFor([&] { return harness.count(1, "released") == 1; }, "A context must be reclaimed");
    require(harness.count(1, "flush") == 1 && harness.count(2, "flush") == 0 &&
                harness.count(2, "close") == 0 && harness.count(2, "released") == 0,
            "closing A must not flush, close or release B");
    b.sendFeedback();
    require(harness.count(2, "feedback") == 1, "B request must retain B's callback context");
    server.stop();
    require(harness.count(2, "flush") == 1 && harness.count(2, "released") == 1,
            "service stop must release its remaining scope exactly once");
    for (int id : {1, 2}) {
        const auto events = harness.read();
        const auto flush = std::find_if(events.begin(), events.end(), [&](const auto& e) { return e.scope == id && e.kind == "flush"; });
        const auto release = std::find_if(events.begin(), events.end(), [&](const auto& e) { return e.scope == id && e.kind == "released"; });
        require(flush < release, "context release must follow the last connection flush");
    }
    for (const auto& event : harness.read())
        std::cout << "scope=" << event.scope << " event=" << event.kind << '\n';
}
void legacyConnection() {
    Harness harness;
    Server server(harness, false);
    Client client(server.port);
    client.sendFeedback();
    server.stop();
    require(harness.count(0, "open") == 1 && harness.count(0, "feedback") == 1 &&
                harness.count(0, "close") == 1 && harness.count(0, "flush") == 1,
            "unconfigured Legacy path must preserve service callbacks");
}
}
int main() {
    try {
        scopedConnections();
        legacyConnection();
        std::cout << "RAOP callback scope isolation passed (not authenticated media concurrency)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
