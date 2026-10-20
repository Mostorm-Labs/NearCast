#include "webcast/WebCastSignaling.h"
#include "webcast/WinHttpWebSocket.h"
#include <atomic>
#include <chrono>
#include <iostream>
#include <mutex>
#include <thread>
using namespace nearcast::webcast;
static std::uint64_t nowMs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
int main(int argc,char** argv) {
    bool run=false;int seconds=15;std::string endpoint="wss://cast.nearhub.us/";
    try {
        for(int i=1;i<argc;++i) {
            std::string arg=argv[i];
            if(arg=="--help") {std::cout<<"WebCastSignalingProbe --run [--url wss://host/] [--seconds 1..60]\nMetadata only: no media, no pair-code/token/SDP logging, no automatic reconnect.\n";return 0;}
            if(arg=="--run")run=true;
            else if(arg=="--url"&&i+1<argc)endpoint=argv[++i];
            else if(arg=="--seconds"&&i+1<argc) {std::string value=argv[++i];std::size_t end=0;seconds=std::stoi(value,&end);if(end!=value.size())throw std::invalid_argument("seconds");}
            else throw std::invalid_argument("argument");
        }
        if(!run||seconds<1||seconds>60)throw std::invalid_argument("explicit bounded run required");
        ParseWebCastEndpoint(endpoint); // No CLI option weakens TLS for remote or local targets.
    }catch(const std::exception&) {std::cerr<<"Invalid WebCast probe arguments; use --help\n";return 2;}
    WebCastSignaling session("NearCast WebCast Signaling Test");WinHttpWebSocket socket;
    std::mutex mutex;std::atomic<bool> closed{false};std::atomic<std::uint32_t> closeError{0};
    std::uint64_t epoch=0,received=0;bool readyObserved=false;
    auto dispatch=[&](const Effects& effects) {
        for(const auto& effect:effects) {
            if(effect.kind==EffectKind::SocketSend)socket.Send(effect.payload.dump());
            // Deliberately refuse a sender: this tool is not a WebRTC receiver.
            if(effect.kind==EffectKind::PeerOpened)
                for(const auto& removal:session.Retire(effect.peer))
                    if(removal.kind==EffectKind::SocketSend)socket.Send(removal.payload.dump());
        }
    };
    auto sample=[&](const char* type) {
        auto value=session.Snapshot();readyObserved=readyObserved||value.state==SignalingState::Ready;
        std::cout<<Json({{"type",type},{"socketEpoch",value.socketEpoch},{"state",static_cast<int>(value.state)},
            {"peers",value.peers},{"codeAvailable",value.codeAvailable},{"tokenAvailable",value.tokenAvailable},
            {"receivedMessages",received},{"metadataOnly",true}}).dump()<<std::endl;
    };
    std::cout<<R"({"type":"starting","metadataOnly":true,"automaticReconnect":false})"<<std::endl;
    if(!socket.Start(endpoint,"NearCast WebCast Signaling Test",{},[&] {
        std::lock_guard<std::mutex> lock(mutex);dispatch(session.SocketOpened(nowMs()));epoch=session.Snapshot().socketEpoch;sample("opened");
    },[&](const std::string& text) {
        std::lock_guard<std::mutex> lock(mutex);++received;dispatch(session.Receive(epoch,text));sample("message");
    },[&](std::uint32_t error) {
        std::lock_guard<std::mutex> lock(mutex);session.SocketClosed(epoch,false);closeError=error;closed=true;
    })) {std::cerr<<"Native WebCast transport start rejected\n";return 2;}
    const auto deadline=nowMs()+static_cast<std::uint64_t>(seconds)*1000;
    while(!closed&&nowMs()<deadline) {
        {std::lock_guard<std::mutex> lock(mutex);dispatch(session.Tick(nowMs()));}
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    {std::lock_guard<std::mutex> lock(mutex);dispatch(session.Stop());}
    socket.Stop();
    std::cout<<Json({{"type","finished"},{"readyObserved",readyObserved},{"error",closeError.load()},{"receivedMessages",received},{"mediaVerified",false}}).dump()<<std::endl;
    return readyObserved&&closeError==0?0:1;
}
