#pragma once
#include "media/EncodedMedia.h"
#include "webcast/WebCastSignaling.h"
#include <chrono>
#include <memory>
#include <cstdint>
#include <vector>
namespace nearcast::webcast {
struct WebCastMediaFrame {
    nearcast::media::EncodedMediaDescriptor descriptor;
    nearcast::media::EncodedMediaChunk chunk;
    std::uint64_t copiedHostNs = 0;
    std::uint64_t shareGeneration = 0;
};
enum class RtcEventKind { Signal, ChannelOpened, ChannelClosed, Data, BinaryData, Media, TrackClosed, Fault };
struct RtcEvent {
    RtcEventKind kind;
    std::string type;
    Json payload;
    WebCastMediaFrame frame;
    std::vector<std::uint8_t> binary;
    std::uint64_t channelGeneration=0;
};
struct RtcSnapshot {
    std::uint64_t videoBuffers = 0, audioBuffers = 0, dropped = 0, rejected = 0;
    std::size_t queuedBytes = 0;
    bool channelOpen = false, negotiating = false;
};
// One protocol helper per peer; no product sink and no runtime calls from its
// callbacks. Owner polls asynchronous SDP/control results and recovered media.
class GstWebRtcReceiver {
public:
    GstWebRtcReceiver();
    ~GstWebRtcReceiver();
    // Check before publishing a room/code; a working renderer alone does not
    // imply that the deployed SDK contains the WebRTC transport plugins.
    static std::string RuntimeFailure();
    bool Start(const std::string& stunServer = "stun://stun.l.nearhub.us:3478");
    bool ReceiveSignal(const std::string& type, const Json& payload);
    bool SendData(const std::string&);
    bool SendData(const std::vector<std::uint8_t>&);
    void CloseControlChannel();
    void WaitForControlChannelClose(std::chrono::steady_clock::time_point deadline);
    bool RequestControlChannel();
    void SetSharing(bool);
    bool AcceptsMedia(const WebCastMediaFrame&)const;
    std::vector<RtcEvent> Poll();
    void Seal();
    void Stop();
    RtcSnapshot Snapshot() const;
private:
    struct State;
    std::shared_ptr<State> state_;
};
}
