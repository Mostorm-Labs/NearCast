#pragma once
#include <nlohmann/json.hpp>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace nearcast::webcast {
using Json = nlohmann::json;
struct PeerKey {
    std::string id;
    std::uint64_t generation = 0;
    bool operator==(const PeerKey& other) const { return id == other.id && generation == other.generation; }
};
enum class EffectKind { SocketSend, DataSend, BinaryDataSend, PeerOpened, PeerClosed, RemoteSignal, ShareState, SourceInfo, ControlMessage, CodeChanged, Restored, Fault, Reconnect };
struct Effect {
    EffectKind kind;
    PeerKey peer;
    Json payload;
    std::vector<std::uint8_t> binary;
};
using Effects = std::vector<Effect>;
enum class SignalingState { Offline, CreatingRoom, AwaitingRestore, Ready, Failed, Stopped };
struct SignalingSnapshot {
    SignalingState state;
    std::uint64_t socketEpoch;
    std::size_t peers;
    bool codeAvailable;
    bool tokenAvailable;
};

// Serial owner only. Effects are commands to the owner, never callbacks under a
// protocol lock. Payloads can contain private code/token/SDP/ICE: do not log them.
class WebCastSignaling {
public:
    explicit WebCastSignaling(std::string name = "NearHub Cast", std::uint32_t ingressBudget = 32);
    void SetDisplayName(std::string name);
    Effects SocketOpened(std::uint64_t monotonicMs);
    Effects SocketClosed(std::uint64_t epoch, bool resumable);
    Effects Receive(std::uint64_t epoch, const std::string& text);
    Effects ReceiveData(const PeerKey&, const std::string& text);
    Effects SendProductMessage(const PeerKey&,const std::string& action,const Json& data);
    void ChannelState(const PeerKey&, bool open);
    Effects SendSignal(const PeerKey&, const std::string& type, const Json& payload);
    Effects DataSendFailed(const Effect&);
    Effects Retire(const PeerKey&);
    Effects Tick(std::uint64_t monotonicMs);
    Effects RefreshCode();
    Effects Stop();
    SignalingSnapshot Snapshot() const;
    std::string PrivatePairCode() const;
    std::string PrivateReconnectionToken() const;
    std::vector<PeerKey> Peers() const;
    Json SourceInfo(const PeerKey&) const;
    std::optional<bool> ShareSelection(const PeerKey&) const;
private:
    struct Peer { PeerKey key; bool channelOpen = false; bool shareKnown=false,sharing=false; std::uint64_t shareRevision=0;
        bool sourceKnown=false;std::uint64_t sourceRevision=0;Json source; };
    Peer* Find(const PeerKey&);
    Effects ApplyShareState(Peer&,const Json&);
    Effects SignalShareState(Peer&,const std::string&,const Json&);
    Effects CreateRoom();
    Effects Reconnect(const char* reason, bool resumable);
    void ResetCodeWait();
    void ClearRoom(Effects&);
    void RemovePeer(const std::string&, Effects&);
    Json WithContext(Json) const;
    bool RoomMatches(const Json&, bool optional = false) const;
    std::string name_, roomName_, roomId_, receiverId_, pairCode_, token_;
    std::uint32_t ingressBudget_;
    std::uint64_t epoch_ = 0, generation_ = 0, restoreDeadline_ = 0;
    std::uint64_t lastMessageAt_ = 0;
    std::optional<std::uint64_t> codeWaitSince_, probeSentAt_;
    bool messageReceived_ = false, codeUpdatePending_ = false, codeRefreshRetried_ = false;
    bool socketOpen_ = false;
    SignalingState state_ = SignalingState::Offline;
    std::map<std::string, Peer> peers_;
    std::set<std::string> pendingKicks_;
};
}
