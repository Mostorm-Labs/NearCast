#include <winsock2.h>
#include <ws2tcpip.h>
#include "webcast_native_fixture.h"
#include "webcast/LocalWebCastBackend.h"
#include "webcast/LocalWebCastDiscovery.h"
#include <ixwebsocket/IXWebSocket.h>
#include <ixwebsocket/IXHttpClient.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <dns_sd.h>
using namespace nearcast::webcast;
using namespace webcast_fixture;
using namespace std::chrono_literals;
static void check(bool ok,const char* why){std::cerr<<(ok?"PASS: ":"FAIL before unwind: ")<<why<<std::endl;if(!ok)throw std::runtime_error(why);}
struct DiscoveryProbe {
    DNSServiceRef browse=nullptr,resolve=nullptr;std::string name;bool found=false,removed=false,resolved=false;unsigned port=0;
    std::map<std::string,std::string> properties;
    ~DiscoveryProbe(){if(resolve)DNSServiceRefDeallocate(resolve);if(browse)DNSServiceRefDeallocate(browse);}
    static void DNSSD_API Resolved(DNSServiceRef,DNSServiceFlags,uint32_t,DNSServiceErrorType error,const char*,const char*,uint16_t port,uint16_t size,const unsigned char* txt,void* context){
        auto& self=*static_cast<DiscoveryProbe*>(context);if(error)return;
        uint8_t length=0;const auto* id=static_cast<const char*>(TXTRecordGetValuePtr(size,txt,"id",&length));
        self.resolved=id&&std::string(id,length)=="discovery-fixture"&&!TXTRecordContainsKey(size,txt,"pairCode")&&!TXTRecordContainsKey(size,txt,"token");self.port=ntohs(port);
        for(const auto* key:{"display","runtime","local-state","cloud-state","status-rev","capability"}){const auto* value=static_cast<const char*>(TXTRecordGetValuePtr(size,txt,key,&length));if(value)self.properties[key]=std::string(value,length);}
    }
    static void DNSSD_API Browsed(DNSServiceRef,DNSServiceFlags flags,uint32_t index,DNSServiceErrorType error,const char* name,const char* type,const char* domain,void* context){
        auto& self=*static_cast<DiscoveryProbe*>(context);if(error||self.name!=name)return;
        if(!(flags&kDNSServiceFlagsAdd)){self.removed=true;return;}self.found=true;
        if(!self.resolve)DNSServiceResolve(&self.resolve,0,index,name,type,domain,Resolved,&self);
    }
    void Start(const std::string& value){name=value;check(DNSServiceBrowse(&browse,0,0,"_nearcast._tcp","local.",Browsed,this)==kDNSServiceErr_NoError,"real Bonjour browse starts");}
    void Poll(){for(auto ref:{browse,resolve})if(ref){fd_set set;FD_ZERO(&set);const auto fd=DNSServiceRefSockFD(ref);FD_SET(fd,&set);timeval timeout{};if(select(0,&set,nullptr,nullptr,&timeout)>0)check(DNSServiceProcessResult(ref)==kDNSServiceErr_NoError,"real Bonjour result is processed");}}
};
struct Client {
    ix::WebSocket socket;std::mutex mutex;std::deque<Json> messages;std::atomic<bool> closed{false};
    Client(const std::string& url,const std::filesystem::path& ca,const std::string& origin=""){
        ix::SocketTLSOptions tls;tls.caFile=ca.u8string();socket.setTLSOptions(tls);socket.setUrl(url);socket.disableAutomaticReconnection();
        socket.setExtraHeaders({{"Origin",origin.empty()?"https://"+url.substr(6,url.find('/',6)-6):origin}});
        socket.setOnMessageCallback([this](const ix::WebSocketMessagePtr& m){
            if(m->type==ix::WebSocketMessageType::Error||m->type==ix::WebSocketMessageType::Close)closed=true;
            if(m->type!=ix::WebSocketMessageType::Message)return;auto j=Json::parse(m->str);
            if(j.value("type","")=="ping"){socket.sendText(Json{{"type","pong"},{"ts",j["ts"]}}.dump());return;}
            std::lock_guard<std::mutex> lock(mutex);if(messages.size()<256)messages.push_back(std::move(j));
        });socket.start();
    }
    ~Client(){socket.stop();}
    void Send(Json j){check(socket.sendText(j.dump()).success,"native local sender sends control");}
    std::optional<Json> Take(const char* type){std::lock_guard<std::mutex> lock(mutex);for(auto i=messages.begin();i!=messages.end();++i)if(i->value("type","")==type){auto j=*i;messages.erase(i);return j;}return {};}
};
static void service(const std::filesystem::path& data){
    WSADATA wsa{};check(WSAStartup(MAKEWORD(2,2),&wsa)==0,"fixture WSA");
    SOCKET occupied=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);check(occupied!=INVALID_SOCKET,"occupied fixture socket");BOOL reuse=TRUE;
    // Even a listener that permits address reuse must never share our endpoint.
    setsockopt(occupied,SOL_SOCKET,SO_REUSEADDR,reinterpret_cast<const char*>(&reuse),sizeof reuse);
    sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);check(bind(occupied,reinterpret_cast<sockaddr*>(&a),sizeof a)==0&&listen(occupied,1)==0,"fixture owns occupied port");int n=sizeof a;getsockname(occupied,reinterpret_cast<sockaddr*>(&a),&n);
    LocalWebCastOptions options;options.dataDirectory=data;options.bindAddress="127.0.0.1";options.port=ntohs(a.sin_port);
    options.deviceId="discovery-fixture";std::atomic<unsigned> displays{0};options.showCode=[&]{++displays;return true;};
    options.runtimeInstanceId="runtime-fixture";std::string displayedBackend;
    options.showBackendCode=[&](const CodeDisplayRequest& request){displayedBackend=request.backend;return true;};
    std::string shownFingerprint;options.showTrust=[&](const auto& pin){shownFingerprint=pin;return true;};
    options.displayName="NearCast test "+std::to_string(GetCurrentProcessId());DiscoveryProbe discovery;discovery.Start(options.displayName);
    LocalWebCastBackend backend;check(backend.Start(options),"TLS backend starts despite occupied preferred port");
    {const auto deadline=GetTickCount64()+8000;while(GetTickCount64()<deadline&&(!discovery.resolved||!backend.Snapshot().discoveryRegistered)){backend.Poll();discovery.Poll();std::this_thread::sleep_for(5ms);}}
    check(discovery.found&&discovery.resolved&&discovery.port==backend.Snapshot().port&&backend.Snapshot().discoveryRegistered,"real mDNS resolves one NearCast service with correct device and secret-free TXT");
    check(backend.Snapshot().port!=options.port&&backend.Snapshot().running,"backend selects its own free port instead of borrowing or killing listener");
    check(discovery.properties["runtime"]=="runtime-fixture"&&discovery.properties["local-state"]=="unavailable"&&discovery.properties["cloud-state"]=="unavailable","discovery separates listener availability from signaling readiness");
    backend.UpdateAvailability(true,false);backend.Poll();
    {const auto deadline=GetTickCount64()+5000;while(GetTickCount64()<deadline&&discovery.properties["local-state"]!="ready"){backend.Poll();discovery.Poll();std::this_thread::sleep_for(5ms);}}
    check(discovery.properties["local-state"]=="ready"&&discovery.properties["cloud-state"]=="unavailable"&&discovery.properties["status-rev"]=="2"&&!discovery.removed,"TXT readiness updates keep the same advertised device");
    const auto endpoint="https://localhost:"+std::to_string(backend.Snapshot().port);
    if(const auto* nativeProbe=std::getenv("NEARCAST_NATIVE_SIGNAL_PROBE")){
        // Only this isolated generated-identity fixture exports a public pin.
        // Production RX never reads the opt-in test environment variable.
        const auto port=std::to_string(backend.Snapshot().port);
        _putenv_s("NEARCAST_LOCAL_SIGNAL_FIXTURE_URL",("wss://127.0.0.1:"+port+"/?role=sender&runtime=runtime-fixture").c_str());
        _putenv_s("NEARCAST_LOCAL_SIGNAL_FIXTURE_PIN",backend.PublicKeyFingerprint().c_str());
        check(std::system((std::string("\"")+nativeProbe+"\" actual_rx_fixture_accepts_native_signaling_headers --ignored --nocapture --test-threads=1").c_str())==0,"actual TX native WSS owner connects to actual RX backend");
        _putenv_s("NEARCAST_LOCAL_SIGNAL_FIXTURE_URL","");_putenv_s("NEARCAST_LOCAL_SIGNAL_FIXTURE_PIN","");
    }
    ix::HttpClient http;ix::SocketTLSOptions tls;tls.caFile=(data/"local-cert.pem").u8string();http.setTLSOptions(tls);
    auto request=http.createRequest();request->connectTimeout=3;request->transferTimeout=3;
    auto response=http.get(endpoint+"/health",request);if(response->statusCode!=200)std::cerr<<"fixture HTTPS status="<<response->statusCode<<" error="<<static_cast<int>(response->errorCode)<<" detail="<<response->errorMsg<<'\n';check(response->statusCode==200&&Json::parse(response->body)["service"]=="nearcast-webcast","real HTTPS health works with only locally pinned CA");
    response=http.get(endpoint+"/",request);check(response->statusCode==200&&response->body.find("getDisplayMedia")!=std::string::npos&&response->body.find("RTCPeerConnection")!=std::string::npos,"offline sender page and data-first media flow are served without internet");
    check(response->headers.at("Cache-Control")=="no-store","HTTP page uses no-store");
    response=http.get(endpoint+"/local-key.pem",request);check(response->statusCode==404&&response->body=="Not found","service cannot expose its private identity file");
    request->extraHeaders["Content-Type"]="application/json";
    const Json display={{"type","nearcast.code_display.request"},{"version",1},{"deviceId",options.deviceId},{"requestId","display-1"},{"reason","sender-device-selected"}};
    for(unsigned i=0;i<3;++i){response=http.post(endpoint+"/nearcast/code-display",display.dump(),request);const auto result=Json::parse(response->body);check(response->statusCode==200&&result["status"]=="shown"&&result.size()==4,"HTTPS code-display returns only acknowledgement");}
    response=http.post(endpoint+"/nearcast/code-display",display.dump(),request);check(Json::parse(response->body)["status"]=="rate_limited"&&displays==3,"changing or repeating request ids cannot exceed source display budget");
    response=http.post(endpoint+"/nearcast/code-display",Json{{"type",17}}.dump(),request);check(Json::parse(response->body)["status"]=="invalid_argument"&&displays==3,"malformed typed requests cannot invoke display");
    response=http.post(endpoint+"/nearcast/code-display",std::string(1025,'x'),request);check(response->statusCode==413&&displays==3,"oversized request is bounded before UI");
    request->extraHeaders["Origin"]="https://untrusted.invalid";
    response=http.post(endpoint+"/nearcast/code-display",display.dump(),request);check(response->statusCode==400&&displays==3,"foreign browser origin cannot trigger code display");request->extraHeaders.erase("Origin");
    ix::HttpClient untrusted;auto untrustedRequest=untrusted.createRequest();untrustedRequest->connectTimeout=2;untrustedRequest->transferTimeout=2;
    check(untrusted.get(endpoint+"/health",untrustedRequest)->statusCode==0,"normal TLS client cannot silently trust the self-signed identity");
    auto transport=backend.NewReceiverTransport();std::atomic<bool> opened{false};std::atomic<unsigned> closed{0};std::mutex messagesMutex;std::vector<Json> messages;
    check(transport->Start(backend.ReceiverEndpoint(),"fixture","",[&]{opened=true;},[&](const auto& text){std::lock_guard<std::mutex> lock(messagesMutex);messages.push_back(Json::parse(text));},[&](auto code){closed=code;}),"owned receiver transport starts with scoped trust");
    const auto until=std::chrono::steady_clock::now()+8s;bool connected=false;
    while(std::chrono::steady_clock::now()<until){backend.Poll();{std::lock_guard<std::mutex> lock(messagesMutex);for(const auto& m:messages)if(m.value("type","")=="connected")connected=true;}if(connected)break;std::this_thread::sleep_for(5ms);}
    if(!connected){std::lock_guard<std::mutex> lock(messagesMutex);std::cerr<<"fixture WSS opened="<<opened<<" closed="<<closed<<" retained="<<backend.Snapshot().clients<<" types=";for(const auto& m:messages)std::cerr<<m.value("type","")<<',';std::cerr<<'\n';}
    check(connected,"authenticated local receiver completes verified WSS");
    const auto originalFingerprint=backend.PublicKeyFingerprint();
    const auto originalPort=backend.Snapshot().port;
    const auto newName=u8"\u4F1A\u8BAE\u5BA4 "+std::to_string(GetCurrentProcessId());
    DiscoveryProbe renamed;renamed.Start(newName);
    backend.SetDisplayName(newName);
    const auto renameDeadline=GetTickCount64()+8000;
    while(GetTickCount64()<renameDeadline&&(!discovery.removed||!renamed.resolved||!backend.Snapshot().discoveryRegistered)){
        backend.Poll();discovery.Poll();renamed.Poll();std::this_thread::sleep_for(5ms);
    }
    check(discovery.removed&&renamed.resolved&&renamed.port==originalPort&&renamed.properties["display"]==newName&&
        backend.PublicKeyFingerprint()==originalFingerprint,"rename replaces the Bonjour instance and TXT while retaining device identity and port");
    check(!closed&&transport->Send(R"({"type":"ping","ts":1234})"),"the existing LAN WebSocket stays open during rename");
    const auto pongDeadline=GetTickCount64()+4000;
    bool pong=false;
    while(GetTickCount64()<pongDeadline&&!pong){
        {std::lock_guard<std::mutex> lock(messagesMutex);
            pong=std::any_of(messages.begin(),messages.end(),[](const auto& m){
                return m.value("type","")=="pong"&&m.value("ts",0)==1234;
            });}
        if(!pong)std::this_thread::sleep_for(5ms);
    }
    check(pong,"same LAN WebSocket still exchanges messages after rename");
    transport->Stop();
    {
        Client unauthorized(backend.ReceiverEndpoint()+"/?role=receiver&owner=invalid",data/"local-cert.pem");
        const auto limit=std::chrono::steady_clock::now()+4s;while(!unauthorized.closed&&std::chrono::steady_clock::now()<limit)std::this_thread::sleep_for(5ms);
        check(unauthorized.closed&&!unauthorized.Take("connected"),"untrusted caller cannot claim receiver ownership even on loopback");
    }
    {
        Client crossOrigin(backend.ReceiverEndpoint()+"/?role=sender",data/"local-cert.pem","https://untrusted.invalid");
        const auto limit=std::chrono::steady_clock::now()+4s;while(!crossOrigin.closed&&std::chrono::steady_clock::now()<limit)std::this_thread::sleep_for(5ms);
        check(crossOrigin.closed&&!crossOrigin.Take("connected"),"browser cross-origin upgrade cannot enter local room");
    }
    std::ifstream publicFile(data/"local-cert.pem",std::ios::binary);const std::string before((std::istreambuf_iterator<char>(publicFile)),{});publicFile.close();backend.Stop();
    {const auto deadline=GetTickCount64()+5000;while(GetTickCount64()<deadline&&!renamed.removed){renamed.Poll();std::this_thread::sleep_for(5ms);}}
    check(renamed.removed&&!backend.Snapshot().discoveryRegistered,"owned service stop sends real mDNS removal");
    options.advertiseCodeDisplay=false;
    LocalWebCastBackend restart;check(restart.Start(options),"service can start a new owned lifecycle");
    response=http.post("https://localhost:"+std::to_string(restart.Snapshot().port)+"/nearcast/code-display",display.dump(),request);
    check(Json::parse(response->body)["status"]=="not_supported"&&displays==3,"disabled capability cannot invoke an installed callback");
    const Json trust={{"type","nearcast.trust_display.request"},{"version",1},{"deviceId",options.deviceId},{"requestId","trust-1"}};
    response=http.post("https://localhost:"+std::to_string(restart.Snapshot().port)+"/nearcast/trust-display",trust.dump(),request);
    const auto trustResult=Json::parse(response->body);
    check(trustResult["status"]=="shown"&&trustResult["type"]=="nearcast.trust_display.result"&&trustResult.size()==4&&shownFingerprint.size()==64&&shownFingerprint==backend.PublicKeyFingerprint()&&shownFingerprint==restart.PublicKeyFingerprint()&&displays==3,"trust bootstrap displays stable SPKI fingerprint without showing or returning a pairing code");
    restart.Stop();options.advertiseCodeDisplay=true;LocalWebCastBackend selected;check(selected.Start(options),"backend-specific display fixture");
    const auto selectedUrl="https://localhost:"+std::to_string(selected.Snapshot().port)+"/nearcast/code-display";
    auto selectedRequest=display;selectedRequest["version"]=2;selectedRequest["backend"]="local";selectedRequest["runtimeInstanceId"]="runtime-fixture";
    response=http.post(selectedUrl,selectedRequest.dump(),request);auto result=Json::parse(response->body);
    check(result["version"]==2&&result["status"]=="shown"&&result["backend"]=="local"&&result["deviceId"]==options.deviceId&&result["runtimeInstanceId"]=="runtime-fixture"&&!result.contains("pairCode")&&displayedBackend=="local","explicit local display acknowledgement contains the chosen backend without a code");
    selectedRequest["backend"]="cloud";response=http.post(selectedUrl,selectedRequest.dump(),request);check(Json::parse(response->body)["status"]=="shown"&&displayedBackend=="cloud","explicit cloud display cannot inherit local selection");
    selectedRequest["runtimeInstanceId"]="stale";response=http.post(selectedUrl,selectedRequest.dump(),request);check(Json::parse(response->body)["status"]=="unavailable","stale receiver runtime never shows a different room's code");selected.Stop();
    check(restart.Start(options)==false,"stopped backend cannot reopen old owner");
    LocalWebCastBackend finalBackend;check(finalBackend.Start(options),"final bounded-shutdown fixture");
    std::ifstream publicAgain(data/"local-cert.pem",std::ios::binary);const std::string after((std::istreambuf_iterator<char>(publicAgain)),{});
    check(before==after,"public certificate stays stable while addresses and validity remain usable");
    // A TCP client that never begins TLS must not spin the accept loop or keep
    // the owning receiver from stopping. The closer bounds even a broken build.
    SOCKET silent=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);a.sin_port=htons(finalBackend.Snapshot().port);
    check(connect(silent,reinterpret_cast<sockaddr*>(&a),sizeof a)==0,"silent TLS client connects");std::this_thread::sleep_for(100ms);
    std::thread release([silent]{std::this_thread::sleep_for(6s);closesocket(silent);});
    const auto stopFrom=std::chrono::steady_clock::now();finalBackend.Stop();const auto stopElapsed=std::chrono::steady_clock::now()-stopFrom;release.join();
    check(stopElapsed<4500ms,"silent TLS client cannot block owned shutdown beyond handshake deadline");
    int accepting=0;n=sizeof accepting;check(getsockopt(occupied,SOL_SOCKET,SO_ACCEPTCONN,reinterpret_cast<char*>(&accepting),&n)==0&&accepting,"occupied external fixture listener is untouched");closesocket(occupied);WSACleanup();
}
static void fallback(const std::filesystem::path& data){
    using namespace nearcast::media::gstreamer::presentation;
    auto runtime=std::make_shared<HidConcurrentPresentationRuntime>();HidUnifiedPresentationOptions output;output.outputMode=PresentationOutputMode::SyntheticTest;output.presentationCapacity=2;
    check(runtime->Start(output),"shared synthetic media runtime");auto wire=std::make_shared<Wire>();WebCastUnifiedHost host(runtime,[wire]{return std::make_unique<FakeTransport>(wire);});
    WebCastHostOptions options;options.stunServer="";options.localFallbackDelayMs=0;options.local.bindAddress="127.0.0.1";options.local.port=0;options.local.dataDirectory=data;
    unsigned openedChannels=0;
    options.diagnostic=[&](const std::string& reason){if(reason=="control_opened")++openedChannels;};
    check(host.Start(options),"cloud-first host starts");wire->opened();wire->message(R"({"type":"created","roomId":"r","userId":"h","hostUserId":"h","pairCode":"TEST","maxMembers":32})");wire->message(R"({"type":"reconnection_token","token":"fixture-cloud-only-token"})");host.Poll();
    check(host.Snapshot().cloudReady&&host.Snapshot().localRunning&&!host.Snapshot().localReady,"healthy cloud keeps one discovery listener without starting a second receiver");
    const auto discoveryPort=host.Snapshot().localPort;
    wire->message(R"({"type":"joined","roomId":"r","hostUserId":"h","userId":"cloud-sender"})");
    wire->message(R"({"type":"code_updated","roomId":"r","pairCode":"T234"})");host.Poll();Sender cloud;
    auto cloudSignal=[&](const std::string& type,const Json& payload){wire->message(Json{{"type",type},{"roomId","r"},{"userId","cloud-sender"},{"hostUserId","h"},{"targetId","h"},{type=="offer"?"offer":"candidate",payload}}.dump());};
    cloudSignal("offer",cloud.Offer());Client* local=nullptr;Sender* lan=nullptr;Json joined;bool cloudStopped=false;
    auto localSignal=[&](const std::string& type,const Json& payload){local->Send({{"type",type},{"roomId",joined["roomId"]},{"userId",joined["userId"]},{"hostUserId",joined["hostUserId"]},{type=="offer"?"offer":"candidate",payload}});};
    auto shareSelectionTime=std::chrono::steady_clock::now();
    auto pump=[&]{
        if(!cloudStopped){std::deque<Json> ice;std::deque<std::string> text;{std::lock_guard<std::mutex> lock(cloud.mutex);ice.swap(cloud.candidates);text.swap(cloud.data);}for(const auto& c:ice)cloudSignal("ice-candidate",c);for(const auto& t:text){auto j=Json::parse(t);if(j.value("action","")=="webrtc-signal")cloud.Apply(j["data"]["type"],j["data"]["payload"]);}}
        if(lan){std::deque<Json> ice;std::deque<std::string> text;{std::lock_guard<std::mutex> lock(lan->mutex);ice.swap(lan->candidates);text.swap(lan->data);}for(const auto& c:ice)localSignal("ice-candidate",c);for(const auto& t:text){auto j=Json::parse(t);if(j.value("action","")=="webrtc-signal")lan->Apply(j["data"]["type"],j["data"]["payload"]);}}
        host.Poll(shareSelectionTime);runtime->PollPresentation();
        while(!wire->sent.empty()){auto j=wire->sent.front();wire->sent.pop_front();if(!cloudStopped){if(j["type"]=="answer")cloud.Apply("answer",j["answer"]);else if(j["type"]=="ice-candidate")cloud.Apply("ice-candidate",j["candidate"]);}}
        if(lan){while(auto answer=local->Take("answer"))lan->Apply("answer",(*answer)["answer"]);while(auto candidate=local->Take("ice-candidate"))lan->Apply("ice-candidate",(*candidate)["candidate"]);}
    };
    auto wait=[&](auto predicate,const char* why){const auto until=std::chrono::steady_clock::now()+12s;while(std::chrono::steady_clock::now()<until){pump();if(predicate())return;std::this_thread::sleep_for(5ms);}throw std::runtime_error(why);};
    wait([&]{return cloud.Open();},"cloud fixture data channel");cloud.AddMedia();cloud.Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",cloud.Offer()}}}});
    wait([&]{return runtime->Snapshot().presentedSessions.size()==1&&host.Snapshot().videoBuffers>5&&host.Snapshot().audioBuffers>5;},"initial cloud video and audio progress");const auto cloudSession=runtime->Snapshot().presentedSessions.front();const auto before=host.Snapshot().videoBuffers;
    check(host.BackendObservation().selected==WebCastBackendKind::Cloud&&host.BackendObservation().cloud.connectedPeers==1,"owner backend cloud peer counts");
    wait([&]{return host.Snapshot().localReady;},"local room stays ready while cloud is healthy");
    wire->closed(12002);host.Poll();wait([&]{return host.Snapshot().localReady&&host.Snapshot().videoBuffers>before+4;},"cloud failure auto-starts actual HTTPS/WSS backend while old P2P media survives");
    check(host.Snapshot().localPort==discoveryPort&&host.Snapshot().localStartAttempts==1,"fallback reuses the existing discovery listener");
    check(host.BackendObservation().selected==WebCastBackendKind::Local&&host.BackendObservation().cloud.connectedPeers==1&&host.BackendObservation().localService==LocalWebCastServiceState::Running,"local new-join authority independent of retained cloud P2P");
    check(!host.Snapshot().cloudReady&&host.PrivatePairCode()==host.PrivateLocalPairCode()&&!host.PrivateLocalSenderUrls().empty(),"offline UI code and address belong to local authority");
    Client sender("wss://localhost:"+std::to_string(host.Snapshot().localPort)+"/?role=sender",data/"local-cert.pem");local=&sender;std::optional<Json> received;
    wait([&]{received=sender.Take("connected");return received.has_value();},"actual local sender WSS");
    auto joinLan=[&](Sender& media,unsigned expectedChannels){
        sender.Send({{"type","join"},{"pairCode",host.PrivateLocalPairCode()},{"name","LAN fixture"}});
        wait([&]{received=sender.Take("joined");return received.has_value();},"local code joins independent local room");
        joined=*received;lan=&media;localSignal("offer",lan->Offer());
        wait([&]{return lan->Open()&&openedChannels==expectedChannels&&!host.WaitingForSharePeers().empty();},"LAN data-first connection reaches waiting UI projection");
        return host.WaitingForSharePeers().front();
    };
    PeerKey expiredPeer;
    {
        Sender waiting;
        expiredPeer=joinLan(waiting,2);
        shareSelectionTime+=59999ms;pump();
        check(host.WaitingForSharePeers()==std::vector{expiredPeer}&&host.Snapshot().nativePeers==2,"unselected LAN peer stays connected for the full minute");
        shareSelectionTime+=1ms;pump();
        check(host.WaitingForSharePeers().empty()&&host.Snapshot().nativePeers==1,"receiver retires the waiting peer at the deadline");
        auto kicked=std::optional<Json>{};
        wait([&]{if(!kicked)kicked=sender.Take("peer_leave");return kicked.has_value()&&!waiting.Open();},"timeout kicks local membership and closes the peer connection");
        check(kicked->at("reason")=="kicked_by_host"&&runtime->Snapshot().presentedSessions==std::vector{cloudSession},"idle expiry leaves the cloud projection intact");
        lan=nullptr;
    }
    Sender localMedia;
    const auto rejoinedPeer=joinLan(localMedia,3);
    check(rejoinedPeer.id==expiredPeer.id&&rejoinedPeer.generation!=expiredPeer.generation,"rejoining starts a fresh selection window for the same sender");
    check(runtime->Snapshot().presentedSessions.size()==1,"waiting LAN peer does not displace cloud source");
    const auto cloudAudio=host.Snapshot().audioBuffers;lan->AddMedia();lan->Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",lan->Offer()}}}});
    wait([&]{return runtime->Snapshot().presentedSessions.size()==2&&host.Snapshot().audioBuffers>cloudAudio+5;},"LAN H264/Opus media shares existing product output");
    wire->opened();host.Poll();wire->message(R"({"type":"restored","roomId":"r","userId":"h","hostUserId":"h","needsRenegotiation":false})");host.Poll();
    const auto awaitingCode=host.BackendObservation();
    check(awaitingCode.cloud.state==SignalingState::AwaitingRestore&&awaitingCode.selected==WebCastBackendKind::Local&&
        host.PrivatePairCode()==host.PrivateLocalPairCode()&&!host.Snapshot().cloudReady,
        "local stays available until the restored cloud room confirms its code");
    wire->message(R"({"type":"code_updated","roomId":"r","pairCode":"BACK"})");host.Poll();
    check(host.Snapshot().cloudReady&&host.Snapshot().localReady&&runtime->Snapshot().presentedSessions.size()==2,"cloud recovery keeps LAN room and media alive");
    check(host.BackendObservation().selected==WebCastBackendKind::Cloud&&host.BackendObservation().local.connectedPeers==1,"cloud recovery does not migrate local peers in control facts");
    nearcast::presentation::RetentionRequest retire;retire.session=cloudSession;retire.action=nearcast::presentation::RetentionAction::Disconnect;check(host.ApplyRetention(retire),"exact cloud source retirement");cloudStopped=true;
    wait([&]{return runtime->Snapshot().presentedSessions.size()==1&&host.Snapshot().nativePeers==1;},"retiring cloud source cannot remove LAN source");
    const auto lanAudio=host.Snapshot().audioBuffers;wait([&]{return host.Snapshot().audioBuffers>lanAudio+5;},"remaining LAN Opus input continues after cloud retirement");
    retire.session=runtime->Snapshot().presentedSessions.front();check(host.ApplyRetention(retire),"exact local source retirement routes through local authority");
    auto stale=wire->message;host.Stop();stale(R"({"type":"joined","roomId":"r","hostUserId":"h","userId":"late"})");host.Poll();
    check(!host.Snapshot().localRunning&&host.PrivateLocalSenderUrls().empty()&&host.WaitingForSharePeers().empty(),"shutdown joins owned backend and fences late input");runtime->Stop();
}
static void unavailable(const std::filesystem::path& data){
    using namespace nearcast::media::gstreamer::presentation;
    auto runtime=std::make_shared<HidConcurrentPresentationRuntime>();HidUnifiedPresentationOptions output;output.outputMode=PresentationOutputMode::SyntheticTest;
    check(runtime->Start(output),"unavailable-cloud runtime");
    SOCKET blocked=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);BOOL exclusive=TRUE;setsockopt(blocked,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,reinterpret_cast<const char*>(&exclusive),sizeof exclusive);
    sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);check(bind(blocked,reinterpret_cast<sockaddr*>(&a),sizeof a)==0,"fixture owns non-listening primary port");int n=sizeof a;getsockname(blocked,reinterpret_cast<sockaddr*>(&a),&n);
    WebCastUnifiedHost host(runtime);WebCastHostOptions options;options.endpoint="wss://127.0.0.1:"+std::to_string(ntohs(a.sin_port));options.localFallbackDelayMs=200;options.local.bindAddress="127.0.0.1";options.local.port=0;options.local.dataDirectory=data;
    check(host.Start(options),"actual WinHTTP primary begins");const auto until=std::chrono::steady_clock::now()+10s;
    while(std::chrono::steady_clock::now()<until){host.Poll();if(host.Snapshot().localReady&&host.Snapshot().lastNetworkError)break;std::this_thread::sleep_for(5ms);}
    check(host.Snapshot().localReady&&!host.Snapshot().cloudReady&&host.Snapshot().lastNetworkError,"actual connection refusal triggers verified local fallback");
    check(host.Snapshot().localStartAttempts==1,"nested receiver reuses one root service without recursive discovery startup");host.Stop();closesocket(blocked);
    auto wire=std::make_shared<Wire>();WebCastUnifiedHost invalid(runtime,[wire]{return std::make_unique<FakeTransport>(wire);});options.endpoint="wss://cast.nearhub.us/";options.localFallbackDelayMs=0;options.local.dataDirectory="relative-path-is-rejected";
    check(invalid.Start(options),"primary remains available to retry if local configuration fails");for(unsigned i=0;i<20;++i)invalid.Poll();
    check(invalid.Snapshot().localError!=0&&!invalid.Snapshot().localRunning&&invalid.Snapshot().localStartAttempts==1,"local startup failure is explicit and bounded, without busy retry or insecure substitution");
    check(invalid.BackendObservation().localService==LocalWebCastServiceState::Failed&&invalid.BackendObservation().lastLocalStartError!=0,"owner local startup failure exposed safely");

    wire->opened();invalid.Poll();
    const auto expiredMessage=wire->message;
    const auto reconnectDeadline=std::chrono::steady_clock::now()+17s;
    while(wire->starts==1&&std::chrono::steady_clock::now()<reconnectDeadline){
        invalid.Poll();std::this_thread::sleep_for(5ms);
    }
    check(wire->starts==2&&wire->stops==1,"an open cloud transport without a room reply reconnects after timeout");
    wire->opened();
    expiredMessage(R"({"type":"created","roomId":"expired","userId":"h","hostUserId":"h","pairCode":"OLDX","maxMembers":32})");
    invalid.Poll();
    check(!invalid.Snapshot().cloudReady,"expired transport callbacks cannot publish a stale code");
    wire->message(R"({"type":"created","roomId":"fresh","userId":"h","hostUserId":"h","pairCode":"NEWX","maxMembers":32})");
    invalid.Poll();
    check(invalid.Snapshot().cloudReady&&invalid.PrivateCloudPairCode()=="NEWX","the new cloud transport publishes its confirmed code");
    invalid.Stop();runtime->Stop();
}
int main(int argc,char** argv){try{
    const auto data=std::filesystem::temp_directory_path()/("nearcast-local-test-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));std::filesystem::create_directories(data);
    const std::filesystem::path sdk(NEARCAST_UNIFIED_GST_ROOT);nearcast::media::gstreamer::RuntimeConfig config;config.runtimeBinDirectory=(sdk/"bin").u8string();config.pluginPath=(sdk/"lib/gstreamer-1.0").u8string();config.pluginSystemPath=config.pluginPath;config.pluginScanner=(sdk/"libexec/gstreamer-1.0/gst-plugin-scanner.exe").u8string();config.registryPath=(data/"registry.bin").u8string();
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "--discovery-only") {
        service(data / "service");
        std::cout << "Local HTTPS discovery endpoint tests passed\n";
        return 0;
    }
    check(nearcast::media::gstreamer::ConfigureGStreamerRuntime(config), "isolated GStreamer bootstrap");
    if (mode != "--fallback-only") service(data / "service");
    fallback(data / "fallback");
    unavailable(data / "unavailable");
    std::cout << "WebCast fallback and exact retirement tests passed\n";
    return 0;
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
