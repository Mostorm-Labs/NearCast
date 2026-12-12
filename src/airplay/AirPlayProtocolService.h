#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#define NEARCAST_AIRPLAY_SESSION_DISCONNECT_API_VERSION 1

namespace nearcast::airplay {
struct ProtocolAccessCode { std::array<char,5> code{}; uint64_t generation{}; };
struct ProtocolPasswordChallenge {
    uint64_t candidateId{}, challengeId{}; // Authentication attempt/challenge, may span TCPs; NOT a media session.
    std::array<char, 5> code{}; // Four digits + NUL; private UI/credential channel, never diagnostics.
    enum class Kind { SessionPassword, PairingPin } kind = Kind::SessionPassword;
    // Local display occurrence, not an authentication generation or wire value.
    // Reattaching a retained challenge on a new verified control transport
    // requests another bounded UI lease without rotating its code/deadline.
    uint64_t displayRequestId{};
    uint64_t codeGeneration{}; // Frozen access-code generation, not the display lease.
};
struct ProtocolAuthenticationEvent {
    enum class State { Incoming, WaitingForPassword, Authenticated, Ended, Failed, TimedOut };
    uint64_t attemptId{}, challengeId{}, displayRequestId{};
    State state=State::Incoming;
    const char* reason=""; // Static bounded category only, never client text/secrets.
};
struct ProtocolDiscoveryState { std::string name, publishState; };
struct ProtocolSession {
    uint64_t id{};             // Service-minted, never a socket/IP/claimed device ID.
    uint64_t generation{};
    std::array<unsigned char, 32> verifiedPeerKey{};
    std::string claimedDeviceId, claimedModel, claimedName;
    bool passwordAuthenticated{};
    uint64_t authenticationCandidateId{}, passwordChallengeId{};
};
struct ProtocolAudioFormat {
    uint8_t compressionType{}; // Native negotiated ct; NOT unconditionally AAC ADTS.
    uint16_t samplesPerFrame{};
    uint64_t audioFormat{};
    uint32_t sampleRate = 44100; // Current UxPlay RTP implementation's supported rate.
    bool usingScreen{}, isMedia{};
};
struct ProtocolVideoFormat {
    enum class Codec { Unknown, H264, H265 } codec = Codec::Unknown;
    float sourceWidth{}, sourceHeight{}, displayWidth{}, displayHeight{};
    bool sizeValid{};          // Reported dimensions, not a detected active/crop rectangle.
};
struct ProtocolMediaUnit {
    const unsigned char* data{}; // Borrowed ONLY until onAudio/onVideo returns.
    size_t size{};
    uint64_t recoveredLocalNtpNs{}, remoteNtpNs{};
    bool recoveredTimeValid{};
    uint64_t rtpTime{};
    uint16_t sequence{};
    // Video is Annex-B AU (may include config); duration/keyframe/PAR/crop are unavailable here.
};
struct ProtocolSnapshot {
    ProtocolSession session;
    ProtocolAudioFormat audio;
    ProtocolVideoFormat video;
    uint64_t audioUnits{}, videoUnits{}, audioBytes{}, videoBytes{}, flushes{}, resets{};
    uint64_t lastAudioLocalNs{}, lastAudioRemoteNs{}, lastVideoLocalNs{}, lastVideoRemoteNs{};
    bool audioTimeValid{}, videoTimeValid{};
};
// Fixed metadata only. No client strings/addresses, Authorization, keys or payload.
// IDs describe control transports, NOT authenticated identities or media slots.
struct ProtocolControlDiagnostic {
    enum class Stage { Opened = 1, Request, Response, Closed } stage{};
    enum class Method { None, Get, Post, Options, Setup, Record, Teardown, Flush, GetParameter, SetParameter, Put, Other } method{};
    enum class Path { None, Info, PairSetup, PairVerify, FpSetup, PairPinStart, PairSetupPin, Feedback, Stream, ServerInfo, FpSetup2, Other } path{};
    enum class Protocol { None, Rtsp10, Http11, Other } protocol{};
    uint64_t connectionId{}, requestNumber{};
    int status{}; // Constructed response status, NOT a confirmed socket write.
    bool cseqPresent{}, authorizationPresent{}, peerVerified{}, passwordAuthenticated{}, mediaActive{};
};
class ProtocolObserver {
public:
    virtual ~ProtocolObserver() = default;
    // External admission owner; synchronous reservation, no graph/control waits.
    // Return false to refuse without starting media. Closed also rolls back startup.
    virtual bool admit(const ProtocolSession&) noexcept = 0;
    // Bounded, serialized secret delivery. Do not re-enter service APIs from
    // these two callbacks, or send codes to ordinary diagnostics/telemetry.
    // passwordRequired may repeat the same candidate/challenge with a fresh
    // displayRequestId when a new verified transport resumes that attempt.
    virtual void passwordRequired(const ProtocolPasswordChallenge&) noexcept {}
    virtual void passwordDismissed(uint64_t candidateId, uint64_t challengeId) noexcept {}
    virtual void authenticationChanged(const ProtocolAuthenticationEvent&) noexcept {}
    virtual void closed(const ProtocolSession&) noexcept {}
    virtual void audioFormat(const ProtocolSession&, const ProtocolAudioFormat&) noexcept {}
    virtual void audioVolumeChanged(const ProtocolSession&, float decibels) noexcept {}
    virtual void videoFormat(const ProtocolSession&, const ProtocolVideoFormat&) noexcept {}
    virtual void onAudio(const ProtocolSession&, const ProtocolAudioFormat&, const ProtocolMediaUnit&) noexcept {}
    virtual void onVideo(const ProtocolSession&, const ProtocolVideoFormat&, const ProtocolMediaUnit&) noexcept {}
    virtual void discontinuity(const ProtocolSession&, const char* kind, int reason) noexcept {}
    virtual void diagnostic(int level, const char* text) noexcept {}
    virtual void controlDiagnostic(const ProtocolControlDiagnostic&) noexcept {} // Bounded, copy-only; no re-entry.
};
// Explicit embedded protocol service; no uxplay main, renderer, mixer, shared
// mapper, audio output, product admission policy or background lifecycle owner.
// Owner serializes start/stop/destruction; never invoke them from callbacks.
// Observer must outlive stop, be thread-safe/bounded/noexcept and copy borrowed
// payload before returning. A closed session/generation must invalidate queues.
class AirPlayProtocolService {
public:
    struct Config {
        std::string name = "NearCast Protocol Probe";
        std::string receiverDeviceId = "02:4E:43:41:50:01";
        std::string keyFile; // Empty = deterministic in-memory TEST identity; forbidden when advertising.
        // Legacy field name retained for callers. Core accepts every integer 1..16;
        // product choices (1/2/4/9/16) are not protocol validation rules.
        unsigned capacityPreset = 1; // Derives transport budget only; observer owns logical admission.
        unsigned short port{};
        bool advertise{}; // Explicit opt-in; automated loopback tests do not advertise.
        bool randomPassword{}; // Fresh four-digit Digest authentication for each casting session.
        bool controlDiagnostics{}; // Explicit opt-in. Does not enable raw native DEBUG logging.
        unsigned passwordAttemptTimeoutSeconds = 120; // 1..600, fixed deadline, not extended by TCP reconnect.
    };
    explicit AirPlayProtocolService(ProtocolObserver&);
    ~AirPlayProtocolService();
    AirPlayProtocolService(const AirPlayProtocolService&) = delete;
    AirPlayProtocolService& operator=(const AirPlayProtocolService&) = delete;
    bool start(const Config&, std::string& error);
    void stop() noexcept;
    unsigned short port() const noexcept;
    bool running() const noexcept;
    void poll() noexcept; // Owner tick for prompt timeout display; requests/results also enforce expiry.
    // Owner-side exact media handle only; serialize against start/stop. Shuts
    // down that control transport, never waits/joins or stops another sender.
    // Success means shutdown requested; closed/snapshots prove completion.
    bool requestDisconnect(uint64_t sessionId, uint64_t generation) noexcept;
    unsigned requestDisconnectAll() noexcept;
    bool requestRename(const std::string& name) noexcept;
    ProtocolDiscoveryState discoveryState() const;
    // Private explicit credential channel. Never include in ordinary telemetry.
    ProtocolAccessCode privateAccessCode() const;
    // Owner calls once shared media has actually committed this exact source.
    bool presentationStarted(uint64_t sessionId,uint64_t generation) noexcept;
    std::vector<ProtocolSnapshot> snapshots() const;
    static unsigned transportBudget(unsigned capacityPreset) noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
