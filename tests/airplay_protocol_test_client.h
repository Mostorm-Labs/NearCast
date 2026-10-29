#pragma once
// Real RTSP/crypto test peer. Synthetic media fixtures are not Apple-device interop evidence.
#include <winsock2.h>
#include <ws2tcpip.h>
extern "C" {
#include "pairing.h"
#include "fairplay.h"
#include "byteutils.h"
#include <plist/plist.h>
}
#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace airplay_test {
inline void putInt(unsigned char* data, int offset, uint32_t value) { std::memcpy(data + offset, &value, 4); }
inline void putLong(unsigned char* data, int offset, uint64_t value) { std::memcpy(data + offset, &value, 8); }
inline void putIntBe(unsigned char* data, int offset, uint32_t value) {
    for (int i = 0; i < 4; ++i) data[offset + i] = static_cast<unsigned char>(value >> (24 - i * 8));
}
inline void putShortBe(unsigned char* data, int offset, unsigned short value) {
    data[offset] = static_cast<unsigned char>(value >> 8); data[offset + 1] = static_cast<unsigned char>(value);
}
inline void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
template<class P> void waitFor(P predicate, const char* message) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    do {
        if (predicate()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    } while (std::chrono::steady_clock::now() < end);
    require(false, message);
}
struct Response {
    int status{};
    std::string headers, body;
    std::string header(const std::string& name) const {
        const auto start = headers.find("\r\n" + name + ": ");
        if (start == std::string::npos) return {};
        const auto from = start + name.size() + 4;
        return headers.substr(from, headers.find("\r\n", from) - from);
    }
};
inline std::string binary(plist_t node) {
    char* data{}; uint32_t len{};
    plist_to_bin(node, &data, &len);
    std::string result(data, len);
    plist_mem_free(data); plist_free(node);
    return result;
}
struct Socket {
    SOCKET fd = INVALID_SOCKET;
    Socket() = default;
    Socket(const Socket&) = delete;
    void close() { if (fd != INVALID_SOCKET) { closesocket(fd); fd = INVALID_SOCKET; } }
    ~Socket() { close(); }
    void tcp(unsigned short port) {
        fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        require(fd != INVALID_SOCKET, "open TCP client");
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(port);
        require(connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0, "connect TCP client");
        DWORD ms = 3000;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
    }
    void write(const std::string& data) {
        size_t at = 0;
        while (at < data.size()) {
            const auto n = send(fd, data.data() + at, static_cast<int>(data.size() - at), 0);
            require(n > 0, "write complete client request"); at += n;
        }
    }
};
struct Client {
    Socket socket;
    int cseq{};
    std::array<unsigned char, 32> publicKey{}, secret{};
    std::array<unsigned char, 16> mediaKey{}, iv{};
    unsigned short audioPort{}, controlPort{}, videoPort{};
    unsigned short timingPort{};
    Socket videoSocket;
    aes_ctx_t* videoAes{};
    uint64_t streamId = 17;
    explicit Client(unsigned short port) { socket.tcp(port); }
    ~Client() { if (videoAes) aes_ctr_destroy(videoAes); }
    Response request(const std::string& method, const std::string& url, const std::string& body = {},
                     const std::string& headers = {}, const std::string& protocol = "RTSP/1.0", bool includeCseq = true) {
        ++cseq;
        socket.write(method + " " + url + " " + protocol + (includeCseq ? "\r\nCSeq: " + std::to_string(cseq) : "") +
                     "\r\nUser-Agent: AirPlayProtocolTest/1\r\nContent-Length: " + std::to_string(body.size()) +
                     "\r\n" + headers + "\r\n" + body);
        Response r; char buf[4096]; std::string all;
        size_t split;
        while ((split = all.find("\r\n\r\n")) == std::string::npos) {
            int n = recv(socket.fd, buf, sizeof(buf), 0);
            if (n <= 0) throw std::runtime_error("read response headers: " + method + " " + url + " CSeq=" +
                std::to_string(cseq) + " recv=" + std::to_string(n) + " WSA=" + std::to_string(WSAGetLastError()));
            all.append(buf, n);
        }
        r.headers = all.substr(0, split + 2); r.status = std::stoi(all.substr(9, 3));
        size_t len = 0;
        const auto value = r.header("Content-Length"); if (!value.empty()) len = std::stoul(value);
        r.body = all.substr(split + 4);
        while (r.body.size() < len) {
            int n = recv(socket.fd, buf, sizeof(buf), 0); require(n > 0, "read response body"); r.body.append(buf, n);
        }
        require(r.body.size() == len, "no unexpected pipelined response"); return r;
    }
    void verify(bool corruptSignature = false, const char* stableSenderIdentity = nullptr) {
        int generated{};
        static std::atomic<unsigned> senderSerial{0};
        const auto identity = stableSenderIdentity ? std::string(stableSenderIdentity) : "synthetic-sender-" + std::to_string(++senderSerial);
        auto* ed = ed25519_key_generate(identity.c_str(), "", &generated);
        auto* x = x25519_key_generate();
        require(ed && x, "generate independent sender keys");
        std::array<unsigned char, 32> xraw{}; x25519_key_get_raw(xraw.data(), x); ed25519_key_get_raw(publicKey.data(), ed);
        auto setup = request("POST", "/pair-setup", std::string(32, '\0'));
        require(setup.status == 200 && setup.body.size() == 32, "pair-setup returns receiver key, including for second sender");
        std::string first(68, '\0'); first[0] = 1;
        std::memcpy(first.data() + 4, xraw.data(), 32); std::memcpy(first.data() + 36, publicKey.data(), 32);
        auto response = request("POST", "/pair-verify", first);
        require(response.status == 200 && response.body.size() == 96, "pair-verify first response");
        auto* remote = x25519_key_from_raw(reinterpret_cast<const unsigned char*>(response.body.data()));
        x25519_derive_secret(secret.data(), x, remote); x25519_key_destroy(remote);
        unsigned char key[64]{}, ivHash[64]{};
        auto derive = [&](const char* salt, unsigned char* out) {
            auto* sha = sha_init(); sha_update(sha, reinterpret_cast<const unsigned char*>(salt), static_cast<int>(strlen(salt)));
            sha_update(sha, secret.data(), 32); sha_final(sha, out, nullptr); sha_destroy(sha);
        };
        derive("Pair-Verify-AES-Key", key); derive("Pair-Verify-AES-IV", ivHash);
        auto* aes = aes_ctr_init(key, ivHash);
        unsigned char signature[64]{}, decrypted[64]{};
        aes_ctr_decrypt(aes, reinterpret_cast<const unsigned char*>(response.body.data() + 32), decrypted, 64);
        unsigned char message[64]{}; std::memcpy(message, response.body.data(), 32); std::memcpy(message + 32, xraw.data(), 32);
        auto* serverEd = ed25519_key_from_raw(reinterpret_cast<const unsigned char*>(setup.body.data()));
        require(ed25519_verify(decrypted, 64, message, 64, serverEd) != 0, "verify receiver signature independently");
        ed25519_key_destroy(serverEd);
        std::memcpy(message, xraw.data(), 32); std::memcpy(message + 32, response.body.data(), 32);
        ed25519_sign(signature, 64, message, 64, ed); if (corruptSignature) signature[0] ^= 1;
        std::string last(68, '\0'); aes_ctr_encrypt(aes, signature, reinterpret_cast<unsigned char*>(last.data() + 4), 64);
        aes_ctr_destroy(aes); ed25519_key_destroy(ed); x25519_key_destroy(x);
        auto finish = request("POST", "/pair-verify", last);
        require(finish.status == (corruptSignature ? 470 : 200), "pair-verify signature result");
    }
    std::string setupBody(const char* name) {
        auto root = plist_new_dict();
        plist_dict_set_item(root, "deviceID", plist_new_string("claimed-device-not-identity"));
        plist_dict_set_item(root, "name", plist_new_string(name)); plist_dict_set_item(root, "model", plist_new_string("Fixture"));
        plist_dict_set_item(root, "eiv", plist_new_data(reinterpret_cast<const char*>(iv.data()), iv.size()));
        plist_dict_set_item(root, "ekey", plist_new_data(std::string(72, '\0').data(), 72));
        plist_dict_set_item(root, "timingPort", plist_new_uint(timingPort));
        plist_dict_set_item(root, "timingProtocol", plist_new_string("NTP"));
        return binary(root);
    }
    Response setup(const char* name, const std::string& authorization = {}) {
        return request("SETUP", "/stream", setupBody(name), "Content-Type: application/x-apple-binary-plist\r\n" +
                       (authorization.empty() ? "" : "Authorization: " + authorization + "\r\n"));
    }
    void fairplay() {
        // Deterministic synthetic handshake/key envelope, not captured Apple content.
        std::string handshake(164, '\0'); handshake[4] = 3;
        require(request("POST", "/fp-setup", handshake).body.size() == 32, "FairPlay handshake response");
        auto* log = logger_init(); auto* fp = fairplay_init(log);
        unsigned char reply[32]{}, envelope[72]{}, plainKey[16]{}, derived[64]{};
        require(fairplay_handshake(fp, reinterpret_cast<const unsigned char*>(handshake.data()), reply) == 0,
                "synthetic FairPlay fixture initializes");
        require(fairplay_decrypt(fp, envelope, plainKey) == 0, "derive fixture AES key");
        fairplay_destroy(fp); logger_destroy(log);
        auto* sha = sha_init(); sha_update(sha, plainKey, 16); sha_update(sha, secret.data(), 32);
        sha_final(sha, derived, nullptr); sha_destroy(sha); std::copy_n(derived, 16, mediaKey.begin());
    }
    void tracks(unsigned char ct = 8) {
        auto root = plist_new_dict(), streams = plist_new_array();
        auto a = plist_new_dict(); plist_dict_set_item(a, "type", plist_new_uint(96));
        plist_dict_set_item(a, "ct", plist_new_uint(ct)); plist_dict_set_item(a, "spf", plist_new_uint(480));
        plist_dict_set_item(a, "audioFormat", plist_new_uint(0x1000000000000001ULL));
        plist_dict_set_item(a, "usingScreen", plist_new_bool(1)); plist_array_append_item(streams, a);
        auto v = plist_new_dict(); plist_dict_set_item(v, "type", plist_new_uint(110));
        plist_dict_set_item(v, "streamConnectionID", plist_new_uint(streamId)); plist_array_append_item(streams, v);
        plist_dict_set_item(root, "streams", streams);
        auto r = request("SETUP", "/stream", binary(root)); require(r.status == 200, "configure independent tracks");
        plist_t response{}; plist_from_bin(r.body.data(), static_cast<uint32_t>(r.body.size()), &response);
        auto list = plist_dict_get_item(response, "streams"); require(plist_array_get_size(list) == 2, "two configured tracks");
        uint64_t val{};
        plist_get_uint_val(plist_dict_get_item(plist_array_get_item(list, 0), "dataPort"), &val); audioPort = static_cast<unsigned short>(val);
        plist_get_uint_val(plist_dict_get_item(plist_array_get_item(list, 0), "controlPort"), &val); controlPort = static_cast<unsigned short>(val);
        plist_get_uint_val(plist_dict_get_item(plist_array_get_item(list, 1), "dataPort"), &val); videoPort = static_cast<unsigned short>(val);
        plist_free(response); require(audioPort && controlPort && videoPort, "nonzero distinct media listeners");
        videoSocket.tcp(videoPort);
        unsigned char key[64]{}, ivHash[64]{};
        auto derive = [&](const char* label, unsigned char* out) {
            auto value = std::string(label) + std::to_string(streamId); auto* sha = sha_init();
            sha_update(sha, reinterpret_cast<const unsigned char*>(value.data()), static_cast<int>(value.size()));
            sha_update(sha, mediaKey.data(), 16); sha_final(sha, out, nullptr); sha_destroy(sha);
        };
        derive("AirPlayStreamKey", key); derive("AirPlayStreamIV", ivHash); videoAes = aes_ctr_init(key, ivHash);
    }
    void video(unsigned char marker, uint64_t remoteSeconds) {
        std::string frame(160, '\0'); putInt(reinterpret_cast<unsigned char*>(frame.data()), 0, 32);
        putLong(reinterpret_cast<unsigned char*>(frame.data()), 8, remoteSeconds << 32);
        unsigned char plain[32]{}; putIntBe(plain, 0, 28); plain[4] = 0x61;
        std::fill(plain + 5, plain + 32, marker);
        aes_ctr_encrypt(videoAes, plain, reinterpret_cast<unsigned char*>(frame.data() + 128), 32);
        videoSocket.write(frame);
    }
    void videoConfig(float width, float height, uint64_t remoteSeconds) {
        std::string frame(143, '\0'); auto* p = reinterpret_cast<unsigned char*>(frame.data());
        putInt(p, 0, 15); p[4] = 1; p[6] = 0x16; p[7] = 1; putLong(p, 8, remoteSeconds << 32);
        for (int offset : {16, 40, 56}) std::memcpy(p + offset, &width, 4);
        for (int offset : {20, 44, 60}) std::memcpy(p + offset, &height, 4);
        auto* payload = p + 128; payload[0] = 1; putShortBe(payload, 6, 2);
        payload[8] = 0x67; payload[10] = 1; putShortBe(payload, 11, 2); payload[13] = 0x68;
        videoSocket.write(frame);
    }
    void audio(unsigned char marker, unsigned short sequence, uint32_t rtpTime, uint64_t remoteSeconds) {
        Socket udp; udp.fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); require(udp.fd != INVALID_SOCKET, "open UDP sender");
        auto sendTo = [&](unsigned short port, const unsigned char* data, int size) {
            sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); address.sin_port = htons(port);
            require(sendto(udp.fd, reinterpret_cast<const char*>(data), size, 0, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == size,
                    "write audio UDP packet");
        };
        unsigned char sync[20]{}; sync[0] = 0x90; sync[1] = 0xd4;
        putIntBe(sync, 4, rtpTime); byteutils_put_long_be(sync, 8, (remoteSeconds + SECONDS_FROM_1900_TO_1970) << 32);
        putIntBe(sync, 16, rtpTime + 7497); sendTo(controlPort, sync, 20);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        unsigned char packet[60]{}, plain[48]{}; std::fill_n(plain, 48, marker);
        packet[0] = 0x80; packet[1] = 0x60; putShortBe(packet, 2, sequence); putIntBe(packet, 4, rtpTime);
        auto* aes = aes_cbc_init(mediaKey.data(), iv.data(), AES_ENCRYPT);
        aes_cbc_encrypt(aes, plain, packet + 12, 48); aes_cbc_destroy(aes); sendTo(audioPort, packet, 60);
    }
    static std::string nonce(const Response& r) {
        auto h = r.header("WWW-Authenticate"); auto p = h.find("nonce=\"");
        require(p != std::string::npos, "server challenge contains nonce"); p += 7;
        return h.substr(p, h.find('"', p) - p);
    }
    static std::string digest(const std::string& nonce, const char* password = "test-password") {
        auto md5 = [](std::string data) { char* hash = get_md5(data.data()); std::string r(hash); free(hash); return r; };
        auto response = md5(md5(std::string("sender:raop:") + password) + ":" + nonce + ":" + md5("SETUP:/stream"));
        return "Digest username=\"sender\", realm=\"raop\", nonce=\"" + nonce + "\", uri=\"/stream\", response=\"" + response + "\"";
    }
};
// Real UDP timing peer: supplies independent remote clock origins per sender.
struct TimingPeer {
    Socket socket;
    unsigned short port{};
    std::atomic<bool> stop{false};
    std::atomic<int> responses{0};
    std::thread worker;
    explicit TimingPeer(uint64_t remoteSeconds) {
        socket.fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); require(socket.fd != INVALID_SOCKET, "open timing peer");
        sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        require(bind(socket.fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "bind timing peer");
        int size = sizeof(address); getsockname(socket.fd, reinterpret_cast<sockaddr*>(&address), &size); port = ntohs(address.sin_port);
        DWORD ms = 50; setsockopt(socket.fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
        worker = std::thread([this, remoteSeconds] {
            while (!stop) {
                unsigned char data[128]{}; sockaddr_in from{}; int len = sizeof(from);
                if (recvfrom(socket.fd, reinterpret_cast<char*>(data), sizeof(data), 0, reinterpret_cast<sockaddr*>(&from), &len) < 32) continue;
                unsigned char response[32]{}; response[0] = 0x80; response[1] = 0xd3;
                std::memcpy(response + 8, data + 24, 8);
                byteutils_put_long_be(response, 16, (remoteSeconds + SECONDS_FROM_1900_TO_1970) << 32);
                byteutils_put_long_be(response, 24, (remoteSeconds + SECONDS_FROM_1900_TO_1970) << 32);
                sendto(socket.fd, reinterpret_cast<char*>(response), 32, 0, reinterpret_cast<sockaddr*>(&from), len); ++responses;
            }
        });
    }
    ~TimingPeer() { stop = true; if (worker.joinable()) worker.join(); }
};
}
