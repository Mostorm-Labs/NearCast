#include <winsock2.h>
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <UIAutomationClient.h>
#include <wrl/client.h>
#include "airplay_protocol_test_client.h"
#include "casting/UnifiedCastHost.h"
#include "casting/UnifiedAppConfiguration.h"
#include "App.h"
#include "control/UnifiedControlMirror.h"
#include "webcast_native_fixture.h"
#include <ixwebsocket/IXWebSocket.h>
#include <ixwebsocket/IXHttpClient.h>
#include <future>
#include <bcrypt.h>
#include <gst/app/gstappsink.h>
#include <fstream>
#include "typed_input_native_fixture.h"
#include "native_touch_injector.h"
#include "presentation_controls_native_fixture.h"

using namespace nearcast;
using Json=nlohmann::json;
using airplay_test::require;
using namespace std::chrono_literals;
namespace {
struct Rpc {
    casting::UnifiedCastHost& host;ix::WebSocket socket;std::mutex mutex;std::deque<Json> messages;std::map<std::string,unsigned> eventCounts;
    std::string sid;unsigned next=0;
    explicit Rpc(casting::UnifiedCastHost& h,const std::string& address="127.0.0.1"):host(h) {
        socket.setUrl("ws://"+address+":"+std::to_string(host.ControlPort())+"/");socket.disableAutomaticReconnection();
        socket.setOnMessageCallback([this](const ix::WebSocketMessagePtr& m){if(m->type==ix::WebSocketMessageType::Message){std::lock_guard<std::mutex> lock(mutex);auto value=Json::parse(m->str);if(value.at("op")==6)++eventCounts[value.at("d").value("event",std::string{})];messages.push_back(std::move(value));}});
        Identify();
    }
    void Identify() {
        socket.start();const auto hello=Take(0);require(hello["d"]["axtpVersion"]==std::string(axent::control::protocol_spec_version()),"exact development handshake provenance");
        socket.sendText(Json{{"sid",""},{"op",2},{"d",{{"randomSeed",12345},{"eventMasks","cast.*"}}}}.dump());sid=Take(3).at("sid");
    }
    void Reconnect(){socket.stop();{std::lock_guard<std::mutex> lock(mutex);messages.clear();}Identify();}
    ~Rpc(){socket.stop();}
    unsigned Events(const char* name){std::lock_guard<std::mutex> lock(mutex);return eventCounts[name];}
    Json Take(unsigned op,unsigned id=0) {
        const auto until=std::chrono::steady_clock::now()+8s;
        while(std::chrono::steady_clock::now()<until) {
            host.Poll();
            {std::lock_guard<std::mutex> lock(mutex);for(auto i=messages.begin();i!=messages.end();++i)
                if(i->at("op")==op && (!id || i->at("d").value("id",0U)==id)) {auto result=*i;messages.erase(i);return result;}}
            std::this_thread::sleep_for(5ms);
        }
        throw std::runtime_error("isolated AXTP response timeout");
    }
    Json Call(const char* method,Json params) {
        if(std::string(method)=="cast.setInputMode"||std::string(method)=="cast.setTouchbackMaster"){
            if(!params.contains("controlVersion"))params["controlVersion"]=1;
            if(!params.contains("runtimeInstanceId"))params["runtimeInstanceId"]=host.Control()->RuntimeInstanceId();
        }
        const auto id=++next;socket.sendText(Json{{"sid",sid},{"op",7},{"d",{{"id",id},{"method",method},{"params",params}}}}.dump());return Take(8,id).at("d");
    }
    Json Success(const char* method,const Json& params) {
        const auto response=Call(method,params);if(!response.at("status").at("ok"))throw std::runtime_error(std::string("actual AXTP method failed: ")+method+" status="+response.at("status").dump());return response.at("result");
    }
    Json Snapshot(){return Success("cast.getStatus",{{"controlVersion",1},{"include",Json::array({"unifiedControl","presentationSettings"})}});}
    Json Params(){return {{"controlVersion",1},{"runtimeInstanceId",host.Control()->RuntimeInstanceId()},{"clientInstanceId",client},{"commandId",control::NewControlUuid()}};}
    Json Done(const Json& params) {
        auto query=params;for(auto it=query.begin();it!=query.end();)if(it.key()!="controlVersion" && it.key()!="runtimeInstanceId" && it.key()!="clientInstanceId" && it.key()!="commandId")it=query.erase(it);else ++it;
        for(unsigned i=0;i<100;++i){auto result=Success("cast.getControlOperation",query);if(result.at("state")!="queued")return result;std::this_thread::sleep_for(5ms);}
        throw std::runtime_error("isolated operation timeout");
    }
    std::string client=control::NewControlUuid();
};
void CheckWebCastCodeDisplay(const std::filesystem::path& data){
    auto wire=std::make_shared<webcast_fixture::Wire>();casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;
    // Allow private prompts, while the idle media window remains hidden.
    options.syntheticOutput=true;options.visible=true;options.controlPort=0;
    options.startupOverrides={{"enabledProtocols",Json::array({"webcast"})}};
    options.installationEndpoint="code-display-fixture";options.webcast.localFallback=false;
    options.webcast.local.bindAddress="127.0.0.1";options.webcast.local.port=0;options.webcast.local.dataDirectory=data;
    options.webcastTransport=[wire]{return std::make_unique<webcast_fixture::FakeTransport>(wire);};
    std::string error;const bool started=host.Start(std::move(options),error);require(started,("isolated WebCast display host starts: "+error).c_str());
    Rpc rpc(host);
    const auto instance=host.Control()->RuntimeInstanceId();
    const auto port=host.WebCast()->Snapshot().localPort;
    require(port!=0,"healthy-cloud discovery has an owned HTTPS listener");
    const HWND parent=GetParent(reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle()));
    const auto thread=GetWindowThreadProcessId(parent,nullptr);
    const auto visible=[&]{HWND candidate=nullptr;while((candidate=FindWindowExW(nullptr,candidate,L"NearCastWebCastCodeToast",nullptr)))if(GetWindowThreadProcessId(candidate,nullptr)==thread&&IsWindowVisible(candidate))return true;return false;};
    const auto post=[&](bool trust=false,std::string backend={},bool shuttingDown=false){
        return std::async(std::launch::async,[&,trust,backend=std::move(backend),shuttingDown]{
            ix::HttpClient http;ix::SocketTLSOptions tls;tls.caFile=(data/"local-cert.pem").u8string();http.setTLSOptions(tls);
            auto request=http.createRequest();request->connectTimeout=3;request->transferTimeout=5;request->extraHeaders["Content-Type"]="application/json";
            Json body={{"type",trust?"nearcast.trust_display.request":"nearcast.code_display.request"},{"version",1},
                {"deviceId","code-display-fixture"},{"requestId","display-"+backend}};
            if(!trust)body["reason"]="sender-device-selected";
            if(!backend.empty()){
                body["version"]=2;body["backend"]=backend;body["runtimeInstanceId"]=instance;
            }
            const auto response=http.post("https://localhost:"+std::to_string(port)+(trust?"/nearcast/trust-display":"/nearcast/code-display"),body.dump(),request);
            if(response->statusCode!=200){
                // Shutdown may close the connection before the cancellation acknowledgement.
                if(shuttingDown)return Json{{"status","unavailable"},{"transportError",true}};
                std::cerr<<"display status="<<response->statusCode<<" error="<<static_cast<int>(response->errorCode)<<" detail="<<response->errorMsg<<'\n';
                require(false,"real product HTTPS display acknowledgement");
            }
            return Json::parse(response->body);
        });
    };
    const auto pump=[&](auto& future){while(future.wait_for(0ms)!=std::future_status::ready){require(host.Poll(),"display owner continues polling");std::this_thread::sleep_for(5ms);}return future.get();};
    const auto requireDisplayEvent=[&](const std::string& backend,const std::string& code,const std::string& requestId={}){
        Json event;
        do{event=rpc.Take(6).at("d");}while(event["event"]!="cast.pinCodeRequired");
        const auto& payload=event.at("data");
        const auto& config=payload.at("config");
        require(axent::control::validate_payload("cast.pinCodeRequired",axent::control::PayloadRole::Event,payload),"WebCast display event validates the PIN event schema");
        require(config["protocol"]=="webcast"&&config["backend"]==backend&&config["pinCode"]==code&&payload["pinCode"]==code&&
            payload["redactionRequired"]==true&&payload.value("requestId",std::string{})==requestId,"event carries only the displayed backend's code and request identity");
    };
    auto initial=post(true);require(pump(initial)["status"]=="shown"&&!visible(),"trust bootstrap displays fingerprint with no code and cannot reveal a stale code prompt");
    // Three display requests share a ten-second limiter with the trust prompt.
    const auto quotaReset=GetTickCount64()+10100;
    const auto localDeadline=GetTickCount64()+8000;
    while(!host.WebCast()->Snapshot().localReady&&GetTickCount64()<localDeadline){host.Poll();std::this_thread::sleep_for(5ms);}
    const auto localCode=host.WebCast()->PrivateLocalPairCode();
    require(!localCode.empty(),"independent local WebCast code is ready");
    const std::string cloudCode="C234";
    wire->opened();wire->message(R"({"type":"created","roomId":"r","userId":"h","hostUserId":"h","pairCode":"C234","maxMembers":32})");host.Poll();
    auto display=post();const auto result=pump(display);
    require(result["status"]=="shown"&&result.size()==4&&visible()&&!host.Controls()->WindowState().visible,"HTTPS crosses owner queue to independent prompt without opening media or returning code");
    requireDisplayEvent("cloud",cloudCode);
    auto local=post(false,"local");const auto localResult=pump(local);
    require(localResult["status"]=="shown"&&!localResult.contains("pinCode")&&visible()&&host.WebCast()->PrivatePairCode()==cloudCode,
        "explicit local request displays while cloud remains the default");
    requireDisplayEvent("local",localCode,"display-local");
    while(GetTickCount64()<quotaReset){host.Poll();std::this_thread::sleep_for(10ms);}
    auto cloud=post(false,"cloud");const auto cloudResult=pump(cloud);
    require(cloudResult["status"]=="shown"&&!cloudResult.contains("pinCode")&&visible(),"explicit cloud request displays without returning its code over HTTPS");
    requireDisplayEvent("cloud",cloudCode,"display-cloud");
    wire->closed(12002);host.Poll();
    const auto until=GetTickCount64()+2000;while(visible()&&GetTickCount64()<until){host.Poll();std::this_thread::sleep_for(5ms);}
    require(!visible(),"code retirement withdraws actual product prompt");
    auto pending=post(false,{},true);std::this_thread::sleep_for(150ms);host.Stop();
    require(pending.wait_for(5s)==std::future_status::ready&&pending.get()["status"]=="unavailable"&&!visible(),"shutdown seals an outstanding HTTP owner request before listener join");
    require(rpc.Events("cast.pinCodeRequired")==3,"only successful code display requests emit a credential event");
    std::cout<<"Product HTTPS/owner/UI display lifecycle and WebCast PIN events passed\n";
}
template<typename Pump>
presentation::SessionKey SubmitHidFixtureCast(casting::UnifiedCastHost& host,const std::string& id,const Pump& pump){
    auto* bus=host.Hid()->ControlHost();
    axent::DeviceSnapshot device;device.id=id;device.adapter="fixture";device.endpoint_id="endpoint/"+id;
    device.connection.online=true;device.connection.transport="hid";
    bus->upsert_device(device);pump();
    const auto projections=host.Hid()->Snapshot().provider.projections;
    const auto projection=std::find_if(projections.begin(),projections.end(),[&](const auto& p){return p.deviceId==id;});
    require(projection!=projections.end(),"HID fixture gets an Axent session");
    axent::MediaStreamDescriptor descriptor;descriptor.key={projection->axentSessionId,0x5101,1};
    descriptor.kind=axent::MediaKind::Video;descriptor.codec=axent::MediaCodec::H264;
    descriptor.source="wireless_cast_video";descriptor.transport_format="annexb";
    descriptor.alignment="au";descriptor.cursor_unit="timestampUs";
    require(bus->publish_media_stream_event(projection->axentSessionId,{axent::MediaStreamEventKind::Opened,descriptor}),
        "real Axent media lifecycle");
    for(unsigned i=1;i<=4;++i){
        axent::MediaFrame frame;frame.session_id=projection->axentSessionId;frame.stream_id=0x5101;frame.generation=1;
        frame.kind=axent::MediaKind::Video;frame.codec=axent::MediaCodec::H264;frame.sequence_id=i;
        frame.timestamp_us=frame.cursor=i*33333ULL;
        frame.flags=axent::MediaFrameFlag::KeyFrame|axent::MediaFrameFlag::EndOfFrame;
        frame.payload.assign(64*64*4,0x80);
        require(bus->publish_media_frame(projection->axentSessionId,std::move(frame)),"HID fixture payload through Axent");
        pump();
    }
    return projection->presentationSession;
}
#include "touchback_window_pause_cases.h"
#include "touchback_master_peer_cases.h"
#include "receiver_settings_ws_cases.h"
std::string AudioLibraryFingerprint() {
    const auto module=GetModuleHandleW(L"gstaudio-1.0-0.dll");require(module!=nullptr,"patched audio module actually loaded");
    std::wstring path(32768,L'\0');const auto length=GetModuleFileNameW(module,path.data(),static_cast<DWORD>(path.size()));require(length>0,"audio module path");path.resize(length);
    std::ifstream file(std::filesystem::path(path),std::ios::binary);std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)),{});
    BCRYPT_ALG_HANDLE algorithm=nullptr;BCRYPT_HASH_HANDLE hash=nullptr;std::array<unsigned char,32> digest{};
    require(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0,"audio hash provider");
    require(BCryptCreateHash(algorithm,&hash,nullptr,0,nullptr,0,0)>=0 && BCryptHashData(hash,data.data(),static_cast<ULONG>(data.size()),0)>=0 && BCryptFinishHash(hash,digest.data(),32,0)>=0,"audio hash");
    BCryptDestroyHash(hash);BCryptCloseAlgorithmProvider(algorithm,0);std::string text;constexpr char digits[]="0123456789ABCDEF";
    for(const auto b:digest){text.push_back(digits[b>>4]);text.push_back(digits[b&15]);}
    std::cout<<"Loaded public audio library: "<<std::filesystem::path(path).u8string()<<" SHA256="<<text<<'\n';return text;
}
Json TargetFor(const Json& snapshot,const char* protocol) {
    for(const auto& session:snapshot.at("sessions"))if(session.at("protocol")==protocol)
        for(const auto& slot:snapshot.at("presentation").at("slots"))if(slot.value("occupied",false) && slot.at("target").at("session")==session.at("session"))return slot.at("target");
    throw std::runtime_error("expected protocol not presented");
}
void CheckTouchbackMaster(){
    casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;options.syntheticOutput=true;options.visible=false;options.controlPort=0;
    options.controls=false;
    options.startupOverrides={{"enabledProtocols",Json::array()}};
    std::string error;require(host.Start(std::move(options),error),"master fixture starts without protocols or user windows");
    {
        Rpc rpc(host);const auto cap=rpc.Success("cast.getControlCapabilities",Json::object());
        require(std::find(cap["methods"].begin(),cap["methods"].end(),"cast.setTouchbackMaster")!=cap["methods"].end(),"master methods are advertised on actual AXTP endpoint");
        const auto initial=rpc.Success("cast.getTouchbackMaster",Json::object());
        require(!initial.at("enabled").get<bool>()&&initial.at("revision")=="0","master starts disabled");
        const Json on={{"enabled",true},{"commandId","master-on"}};
        const auto enabled=rpc.Success("cast.setTouchbackMaster",on);
        require(enabled.at("enabled").get<bool>()&&enabled.at("revision")=="1","standard AXTP route enables master without a source");
        require(rpc.Success("cast.setTouchbackMaster",on)==enabled,"master replay is idempotent on product owner");
        require(!rpc.Call("cast.setTouchbackMaster",{{"enabled",false},{"commandId","master-on"}}).at("status").at("ok").get<bool>(),"conflicting master command cannot disable input");
        const auto off=rpc.Success("cast.setTouchbackMaster",{{"enabled",false},{"commandId","master-off"}});
        require(!off.at("enabled").get<bool>()&&off.at("revision")=="2","new command disables master");
        const auto eventDeadline=std::chrono::steady_clock::now()+2s;
        while(rpc.Events("cast.touchbackMasterChanged")<2&&std::chrono::steady_clock::now()<eventDeadline){
            host.Poll();std::this_thread::sleep_for(5ms);
        }
        require(rpc.Events("cast.touchbackMasterChanged")==2,"standard master event emitted once per actual change");
        auto stale=Json{{"enabled",true},{"commandId","stale-master"},{"controlVersion",1},{"runtimeInstanceId",control::NewControlUuid()}};
        require(!rpc.Call("cast.setTouchbackMaster",stale).at("status").at("ok").get<bool>(),"stale runtime cannot enable current master");
        require(!rpc.Success("cast.getTouchbackMaster",Json::object()).at("enabled").get<bool>(),"stale runtime leaves master disabled");
    }
    host.Stop();std::cout<<"Actual AXTP receiver master query, mutation, replay and conflict passed\n";
}
void CheckTouchbackMasterPersistence(){
    const auto path=std::filesystem::temp_directory_path()/
        ("nearcast-touchback-master-"+control::NewControlUuid())/"receiver-settings.json";
    {
        auto existing=control::OpenPresentationSettingsStore(path);
        require(existing->Save("capacity",4,existing->Read().identity).status==control::SettingsSaveStatus::Stored,
            "existing receiver preferences are saved before the master field is used");
    }
    casting::UnifiedCastHost host;
    const auto start=[&](std::optional<std::string> bind={}){
        casting::UnifiedCastHostOptions options;
        options.syntheticOutput=true;options.controls=false;options.controlPort=0;
        options.controlBindAddress=std::move(bind);
        options.startupOverrides={{"enabledProtocols",Json::array()}};
        options.settingsStore=control::OpenPresentationSettingsStore(path);
        std::string error;
        if(!host.Start(std::move(options),error))throw std::runtime_error("master persistence fixture startup: "+error);
    };

    start();
    Json firstRuntime;
    {
        Rpc rpc(host);
        const auto initial=rpc.Success("cast.getTouchbackMaster",Json::object());
        require(initial.at("enabled")==false,"an older settings file defaults the master to off");
        firstRuntime=initial.at("runtimeInstanceId");
        const auto on=rpc.Success("cast.setTouchbackMaster",{{"enabled",true},{"commandId","persist-master-on"}});
        require(on.at("enabled")==true,"local AXTP sets the current master on");
    }
    host.Stop();
    start(std::string("0.0.0.0"));
    {
        Rpc rpc(host);
        const auto initial=rpc.Success("cast.getTouchbackMaster",Json::object());
        require(initial.at("enabled")==true && initial.at("revision")=="0" && initial.at("runtimeInstanceId")!=firstRuntime,
            "receiver restart restores the last saved master with a fresh runtime identity and revision");
        const auto startup=host.Runtime()->Snapshot();
        require(startup.presentationSelected&&startup.meeting.autoTouchback&&startup.meeting.autoEnter&&
            startup.meeting.mode==presentation::MeetingMode::Manual&&!startup.autoTouchbackRevision,
            "a saved master with no automatic control preference starts locked without granting input");
        const auto preferences=rpc.Success("cast.getReceiverSettings",Json::object());
        require(axent::control::validate_payload("cast.getReceiverSettings",axent::control::PayloadRole::Response,preferences) &&
            preferences.at("persistedOverrides")==Json{{"capacity",4},{"touchbackMasterEnabled",true}},
            "master persistence preserves other receiver preferences and the existing response schema");
        const auto temporary=rpc.Success("cast.setTouchbackMaster",{{"enabled",false},{"commandId","temporary-lan-off"}});
        require(temporary.at("enabled")==false,"LAN listener permits a temporary master change");
    }
    host.Stop();
    {
        const auto competingWriter=control::OpenPresentationSettingsStore(path);
        require(competingWriter->Read().writable,"fixture holds the receiver settings writer lease");
        start();
        {
            Rpc rpc(host);
            const auto off=rpc.Call("cast.setTouchbackMaster",{{"enabled",false},{"commandId","unsaved-master-off"}});
            require(off.at("status").at("code")==axent::control::ControlStatus::busy().code &&
                rpc.Success("cast.getTouchbackMaster",Json::object()).at("enabled")==false,
                "a blocked save reports BUSY while turning off the running master");
            const auto on=rpc.Call("cast.setTouchbackMaster",{{"enabled",true},{"commandId","unsaved-master-on"}});
            require(on.at("status").at("code")==axent::control::ControlStatus::busy().code &&
                rpc.Success("cast.getTouchbackMaster",Json::object()).at("enabled")==false,
                "a blocked save reports BUSY before turning on the running master");
        }
        host.Stop();
    }
    start();
    {
        Rpc rpc(host);
        require(rpc.Success("cast.getTouchbackMaster",Json::object()).at("enabled")==true,
            "temporary LAN changes and failed saves preserve the saved master preference");
        rpc.Success("cast.setTouchbackMaster",{{"enabled",false},{"commandId","persist-master-off"}});
    }
    host.Stop();
    start();
    {
        Rpc rpc(host);
        require(rpc.Success("cast.getTouchbackMaster",Json::object()).at("enabled")==false,
            "receiver restart restores the explicitly disabled master");
        const auto saved=control::ReadPresentationSettingsFile(path);
        require(saved.overrides==Json{{"capacity",4},{"touchbackMasterEnabled",false}},
            "both master values are saved alongside existing settings");
    }
    host.Stop();
}
void CheckStartupSelections(const std::filesystem::path& data) {
    const std::array<Json,6> selections={Json::array(),Json::array({"hid"}),Json::array({"airplay"}),
        Json::array({"webcast"}),Json::array({"airplay","webcast"}),Json::array({"hid","airplay","webcast"})};
    unsigned index=0;
    for(auto selected:selections) {
        auto wire=std::make_shared<webcast_fixture::Wire>();casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;
        options.controls=false;options.syntheticOutput=true;options.controlPort=0;options.settingsPath=data/("selection-"+std::to_string(index++)+".json");
        options.startupOverrides={{"enabledProtocols",selected}};options.airplay.advertise=false;options.airplay.port=0;options.webcast.stunServer="";options.webcast.localFallback=false;
        options.webcastTransport=[wire]{return std::make_unique<webcast_fixture::FakeTransport>(wire);};
        auto hid=sources::DefaultUnifiedHidReceiverOptions(true);hid.eligibleAdapter="fixture";options.hid=hid;
        std::string error;require(host.Start(std::move(options),error),"isolated protocol-selection host starts");
        Rpc rpc(host);const auto snapshot=rpc.Snapshot();std::sort(selected.begin(),selected.end());
        require(snapshot["presentationSettings"]["activeStartup"]["enabledProtocols"]==selected,"selected startup protocols are captured exactly");
        const auto& configured=snapshot["presentationSettings"]["configured"];
        require(configured["layoutMode"]=="presentation" && configured["presentationAutoEnter"]==true &&
            snapshot["presentation"]["layoutMode"]=="presentation" && !snapshot["presentation"]["meeting"].contains("primary") &&
            configured["capacity"]==1 && configured["contentAdaptation"]=="auto-fit" &&
            configured["audioControlMode"]=="manual" && configured["audioMixMode"]=="exclusive","fresh Unified defaults");
        const auto caps=rpc.Success("cast.getControlCapabilities",Json::object());
        require(caps.contains("webcastBackend")&&caps["webcastBackend"]["supportsEvents"]==true,"real AXTP discovers backend feature");
        const auto backend=rpc.Success("cast.getWebCastBackendState",{{"controlVersion",1}});
        const auto joint=rpc.Success("cast.getStatus",{{"controlVersion",1},{"include",Json::array({"unifiedControl","presentationSettings","webcastBackend"})}});
        require(joint["webcastBackend"]==backend&&backend["backendContext"]["runtimeInstanceId"]==snapshot["controlSync"]["runtimeInstanceId"],"shared host atomic backend capture/epoch");
        const bool webEnabled=std::find(selected.begin(),selected.end(),"webcast")!=selected.end();
        require(backend["state"]["enabled"]==webEnabled&&(webEnabled||backend["state"]["state"]=="disabled"),"disabled protocol is reported explicitly through real AXTP");
        const auto actual=host.Runtime()->Snapshot();
        require(actual.presentationCapacity==1 && actual.layoutMode==presentation::LayoutMode::AutoFitContent &&
            actual.audioControlMode==presentation::AudioControlMode::Manual && actual.audioMixMode==presentation::AudioMixMode::Exclusive,
            "fresh defaults reach the actual media owner");
        auto enabled=[&](const char* protocol){return std::find(selected.begin(),selected.end(),protocol)!=selected.end();};
        require((host.Hid()!=nullptr)==enabled("hid") && (host.WebCast()!=nullptr)==enabled("webcast") &&
            host.AirPlayService()->running()==enabled("airplay"),"disabled protocols do not start their receivers");
        if(enabled("hid")){
            axent::DeviceSnapshot device;device.id="idle-na20";device.adapter="fixture";
            device.endpoint_id="endpoint/idle-na20";device.connection.online=true;device.connection.transport="hid";
            host.Hid()->ControlHost()->upsert_device(device);host.Poll();
            const auto raw=rpc.Snapshot();const auto legacy=rpc.Success("cast.getStatus",Json::object());
            const auto session=rpc.Success("cast.getSession",Json::object());
            require(raw["sessions"].size()==1&&raw["sessions"][0]["protocol"]=="hid"&&
                !raw["sessions"][0]["videoTrackOpen"].get<bool>()&&!raw["sessions"][0]["audioTrackOpen"].get<bool>(),"real Axent idle control connection is retained by the new API");
            require(legacy["receiver"]["receiverPhase"]=="idle"&&legacy["activeProtocol"]=="none"&&
                !session.contains("sessionId"),"capacity1 legacy AXTP reports no cast for an idle NA20 connection");
            for(const auto& slot:raw["presentation"]["slots"])require(!slot.value("occupied",false),"idle NA20 consumes no presentation slot");
        }
        for(const auto& receiver:snapshot["receivers"]) {
            const auto protocol=receiver["protocol"].get<std::string>();const bool active=enabled(protocol.c_str());
            require(active?(receiver["state"]!="disabled" && receiver["state"]!="failed"):receiver["state"]=="disabled","receiver state agrees with actual startup ownership");
        }
        host.Stop();std::cout<<"Isolated startup selection passed: "<<selected.dump()<<'\n';
    }
}
void CheckWindowControl(const std::filesystem::path& data){
    casting::UnifiedCastHost host;
    const auto start=[&]{
        casting::UnifiedCastHostOptions options;
        options.syntheticOutput=true;options.visible=false;options.controlPort=0;options.settingsPath=data/"window-settings.json";
        options.settingsStore=control::OpenPresentationSettingsStore(options.settingsPath);
        options.startupOverrides={{"enabledProtocols",Json::array()},{"capacity",2}};
        std::string error;require(host.Start(std::move(options),error),"isolated UI/control host starts hidden");
    };
    start();Rpc rpc(host);
    const HWND parent=GetParent(reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle()));
    const auto epoch=host.Control()->RuntimeInstanceId();const auto before=rpc.Success("cast.getWindowState",Json::object());
    require(before["hasWindow"]==true && before["visible"]==false && before["mode"]=="fullscreen" && before["fullscreen"]==true,
        "new receiver prepares a fullscreen window without showing it");
    auto raised=rpc.Success("cast.setWindowState",{{"alwaysOnTop",true}});
    require(raised["visible"]==true && raised["alwaysOnTop"]==false,"real AXTP restores hidden window with a raise-once action");
    const auto video=reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle());
    SendMessageW(video,WM_LBUTTONDOWN,0,MAKELPARAM(400,180));
    const auto dpi=GetDpiForWindow(parent);
    const auto invoke=[&](int x,int y,const char* failure){
        POINT point{MulDiv(x,dpi,96),MulDiv(y,dpi,96)};ClientToScreen(parent,&point);
        const auto deadline=std::chrono::steady_clock::now()+5s;
        do {
            require(host.Poll(),"receiver polls while waiting for the public layout menu");
            if(test::InvokePresentationButton(parent,point))return;
            std::this_thread::sleep_for(30ms);
        } while(std::chrono::steady_clock::now()<deadline);
        throw std::runtime_error(failure);
    };
    require(host.Runtime()->Snapshot().meeting.autoEnter,"multi-slot product starts with automatic entry on");
    invoke(28,28,"open the public layout menu with internal debug off");
    invoke(142,205,"invoke the auto-entry switch from the public layout menu");
    const auto deadline=std::chrono::steady_clock::now()+5s;
    while(host.Runtime()->Snapshot().meeting.autoEnter&&std::chrono::steady_clock::now()<deadline) {
        require(host.Poll(),"receiver drains the public auto-entry setting");
        std::this_thread::sleep_for(10ms);
    }
    require(!host.Runtime()->Snapshot().meeting.autoEnter,"public layout switch applies the live setting");
    require(control::ReadPresentationSettingsFile(data/"window-settings.json").overrides.value("presentationAutoEnter",true)==false,
        "public layout switch persists the same receiver preference");
    SendMessageW(parent,WM_CLOSE,0,0);require(!host.Controls()->CloseRequested()&&!IsWindowVisible(parent),"close retains the same listening control host");
    raised=rpc.Success("cast.setWindowState",{{"alwaysOnTop",true}});require(raised["visible"]==true,"control can override manual hide");
    SendMessageW(parent,WM_SYSCOMMAND,SC_MINIMIZE,0);raised=rpc.Success("cast.setWindowState",{{"alwaysOnTop",true}});
    require(raised["visible"]==true&&!IsIconic(parent)&&host.Control()->RuntimeInstanceId()==epoch,"control can override minimization without restarting media/runtime");
    require(rpc.Call("cast.setWindowState",{{"alwaysOnTop",true},{"fullscreen",true}})["status"]["code"]==3,"unsupported window mutations are not silently acknowledged");
    require(rpc.Snapshot()["sessions"].empty(),"raise never invents a media session");
    auto preference=rpc.Params();
    preference["patch"]={{"startupWindowMode","windowed"}};
    preference["persist"]=true;
    preference["expectedSettingsRevision"]=rpc.Snapshot()["presentationSettings"]["settingsRevision"];
    rpc.Success("cast.setPresentationSettings",preference);
    require(rpc.Done(preference)["settingsResult"]["applicationStatus"]=="pendingRestart"&&host.Controls()->WindowState().fullscreen,
        "AXTP saves windowed startup without resizing the running fullscreen window");
    host.Stop();start();Rpc restarted(host);
    const auto next=restarted.Snapshot();
    require(!host.Runtime()->Snapshot().meeting.autoEnter,"public auto-entry preference survives a real host restart");
    require(next["window"]["mode"]=="normal"&&next["window"]["visible"]==false&&
        next["presentationSettings"]["activeStartup"]["startupWindowMode"]=="windowed"&&
        next["presentationSettings"]["applied"]["startupWindowMode"]=="windowed",
        "stored startup window mode applies after a real host restart");
    host.Stop();
}
void CheckPasswordReconnectPrompt(const std::filesystem::path& data){
    struct PasswordObserver final:airplay::ProtocolObserver {
        std::mutex mutex;airplay::ProtocolPasswordChallenge current{};
        bool admit(const airplay::ProtocolSession&)noexcept override{return true;}
        void passwordRequired(const airplay::ProtocolPasswordChallenge& value)noexcept override{std::lock_guard<std::mutex> lock(mutex);current=value;}
        void passwordDismissed(std::uint64_t candidate,std::uint64_t challenge)noexcept override{std::lock_guard<std::mutex> lock(mutex);if(current.candidateId==candidate&&current.challengeId==challenge)current={};}
        auto Capture(){std::lock_guard<std::mutex> lock(mutex);return current;}
    } observer;
    casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;
    options.syntheticOutput=true;options.controlPort=0;options.settingsPath=data/"retry-auth-settings.json";
    options.startupOverrides={{"enabledProtocols",Json::array({"airplay"})}};
    options.airplay.advertise=false;options.airplay.port=0;options.airplay.randomPassword=true;
    options.airplay.passwordAttemptTimeoutSeconds=30;options.diagnostics=&observer;
    std::string error;require(host.Start(std::move(options),error),"isolated retry password/UI host starts");
    const HWND parent=GetParent(reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle()));
    const DWORD thread=GetWindowThreadProcessId(parent,nullptr);
    const auto promptVisible=[&]{HWND candidate=nullptr;while((candidate=FindWindowExW(nullptr,candidate,L"NearCastAirPlayPasswordToast",nullptr)))if(GetWindowThreadProcessId(candidate,nullptr)==thread&&IsWindowVisible(candidate))return true;return false;};
    const auto wait=[&](auto predicate,const char* why){
        const auto end=std::chrono::steady_clock::now()+10s;
        while(std::chrono::steady_clock::now()<end){require(host.Poll(),"retry password/UI host remains active");if(predicate())return;std::this_thread::sleep_for(5ms);}throw std::runtime_error(why);
    };
    airplay_test::TimingPeer timing(28100);
    airplay_test::Client first(host.AirPlayService()->port());first.timingPort=timing.port;
    first.verify(false,"popup-cancel-retry-fixture");first.fairplay();
    require(first.setup("popup-cancel-retry-fixture").status==401,"first retry fixture requests a password");
    wait(promptVisible,"initial retry fixture shows a popup");const auto original=observer.Capture();
    wait([&]{return !promptVisible();},"first display lease ends before the retained authentication attempt expires");
    first.socket.close();require(host.Poll(),"process canceled transport without retiring its verified-peer password");
    airplay_test::Client retry(host.AirPlayService()->port());retry.timingPort=timing.port;
    retry.verify(false,"popup-cancel-retry-fixture");retry.fairplay();
    require(retry.publicKey==first.publicKey,"retry uses the same verified sender identity");
    const auto retryStarted=GetTickCount64();
    const auto response=retry.setup("popup-cancel-retry-fixture");require(response.status==401,"retry sender receives a new password dialog challenge");
    wait(promptVisible,"cancel then reconnect must reopen the actual popup for the retained password");
    const auto current=observer.Capture();
    require(current.candidateId==original.candidateId&&current.challengeId==original.challengeId&&current.code==original.code,
        "retry display preserves the pending authentication secret and challenge");
    require(current.displayRequestId!=original.displayRequestId,"host receives a new display occurrence for the retained challenge");
    const auto refreshAt=std::chrono::steady_clock::now()+4s;
    while(std::chrono::steady_clock::now()<refreshAt){require(host.Poll(),"pump retained retry display");std::this_thread::sleep_for(5ms);}
    const auto repeated=retry.setup("popup-cancel-retry-fixture");
    require(repeated.status==401,"same transport may repeat unauthenticated SETUP");
    wait([&]{return !promptVisible();},"reopened popup still expires despite repeated requests on the same transport");
    require(GetTickCount64()-retryStarted>=7900&&GetTickCount64()-retryStarted<10000,"retry grants one bounded eight-second display lease");
    require(retry.setup("popup-cancel-retry-fixture",airplay_test::Client::digest(airplay_test::Client::nonce(repeated),original.code.data())).status==200,
        "original password still authenticates after the retry display lease expires");
    wait([&]{return !observer.Capture().challengeId&&!promptVisible();},"authentication retires retry display state");
    require(retry.request("TEARDOWN","/stream").status==200,"retry fixture ends only its own media session");
    host.Stop();require(!promptVisible(),"retry shutdown leaves no private prompt");
    std::cout<<"Cancel/reconnect reopens a bounded popup without rotating the password or extending authentication (credentials not logged)\n";
}
void CheckPasswordPrompt(const std::filesystem::path& data){
    struct PasswordObserver final:airplay::ProtocolObserver {
        std::mutex mutex;airplay::ProtocolPasswordChallenge current{};
        bool admit(const airplay::ProtocolSession&)noexcept override{return true;}
        void passwordRequired(const airplay::ProtocolPasswordChallenge& value)noexcept override{std::lock_guard<std::mutex> lock(mutex);current=value;}
        void passwordDismissed(std::uint64_t candidate,std::uint64_t challenge)noexcept override{std::lock_guard<std::mutex> lock(mutex);if(current.candidateId==candidate&&current.challengeId==challenge)current={};}
        auto Capture(){std::lock_guard<std::mutex> lock(mutex);return current;}
    } observer;
    casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;
    options.syntheticOutput=true;options.controlPort=0;options.settingsPath=data/"auth-settings.json";
    options.startupOverrides={{"enabledProtocols",Json::array({"airplay"})}};
    options.airplay.advertise=false;options.airplay.port=0;options.airplay.randomPassword=true;
    options.airplay.passwordAttemptTimeoutSeconds=5;options.diagnostics=&observer;
    std::string error;const bool started=host.Start(std::move(options),error);require(started,("isolated real AirPlay password/UI host starts: "+error).c_str());
    std::cout<<"password fixture: host ready\n";
    Rpc rpc(host);
    const HWND parent=GetParent(reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle()));
    const DWORD thread=GetWindowThreadProcessId(parent,nullptr);
    const auto promptVisible=[&]{
        HWND candidate=nullptr;
        while((candidate=FindWindowExW(nullptr,candidate,L"NearCastAirPlayPasswordToast",nullptr)))
            if(GetWindowThreadProcessId(candidate,nullptr)==thread&&IsWindowVisible(candidate))return true;
        return false;
    };
    const auto wait=[&](auto predicate,const char* why){
        const auto end=std::chrono::steady_clock::now()+10s;
        while(std::chrono::steady_clock::now()<end){require(host.Poll(),"password/UI host remains active");if(predicate())return;std::this_thread::sleep_for(5ms);}throw std::runtime_error(why);
    };
    airplay_test::TimingPeer timing(28000);
    for(const std::string mode:{"hidden","visible","maximized","fullscreen","minimized"}){
        std::cout<<"password fixture: begin "<<mode<<'\n';
        if(mode=="hidden")SendMessageW(parent,WM_CLOSE,0,0);
        else {
            require(host.Controls()->RaiseWindow(),"prepare independently visible auth host");
            if(mode=="maximized")SendMessageW(parent,WM_SYSCOMMAND,SC_MAXIMIZE,0);
            if(mode=="fullscreen")SendMessageW(reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle()),WM_KEYDOWN,VK_F11,0);
            if(mode=="minimized")SendMessageW(parent,WM_SYSCOMMAND,SC_MINIMIZE,0);
        }
        airplay_test::Client sender(host.AirPlayService()->port());sender.timingPort=timing.port;
        const auto identity="popup-fixture-"+mode;sender.verify(false,identity.c_str());sender.fairplay();
        const auto challenge=sender.setup("popup-fixture");require(challenge.status==401,"real RTSP request raises password challenge");
        std::cout<<"password fixture: challenge delivered\n";
        wait(promptVisible,"real password request shows the private popup in every main-window state");
        std::cout<<"password fixture: auth surface available\n";
        if(mode=="hidden")require(!host.Controls()->WindowState().visible,"authentication cannot open a hidden presentation");
        if(mode=="minimized")require(host.Controls()->WindowState().minimized,"authentication cannot undo minimization");
        const auto password=observer.Capture();require(password.challengeId!=0,"private protocol owner delivered a current challenge");
        require(rpc.Success("cast.getPinCodeConfig",{{"includeSecret",true}})["pinCode"]==password.code.data(),"wire query matches the actual usable RTSP password");
        const auto authenticated=sender.setup("popup-fixture",airplay_test::Client::digest(airplay_test::Client::nonce(challenge),password.code.data()));
        require(authenticated.status==200,"the displayed private challenge remains valid in the real protocol owner");
        require(!rpc.Success("cast.getPinCodeConfig",{{"includeSecret",true},{"attemptId",std::to_string(password.candidateId)}})["hasPinCode"],"authentication consumes the exact bound credential");
        std::cout<<"password fixture: authenticated\n";
        wait([&]{return !promptVisible();},"successful real authentication withdraws the popup");
        std::cout<<"password fixture: prompt consumed\n";
        require(sender.request("TEARDOWN","/stream").status==200,"fixture ends its own authenticated session");
        std::cout<<"password fixture: RTSP teardown acknowledged\n";
        wait([&]{return host.AirPlayService()->snapshots().empty();},"fixture teardown drains its exact presentation");
        if(mode=="fullscreen")SendMessageW(reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle()),WM_KEYDOWN,VK_ESCAPE,0);
        if(mode=="maximized")SendMessageW(parent,WM_SYSCOMMAND,SC_RESTORE,0);
        std::cout<<"password fixture: presentation retired\n";
    }
    airplay_test::Client expired(host.AirPlayService()->port());expired.timingPort=timing.port;
    expired.verify(false,"popup-expiry-fixture");expired.fairplay();require(expired.setup("popup-expiry-fixture").status==401,"real expiring auth request");
    wait(promptVisible,"expiry fixture prompt appears");
    const auto expiring=observer.Capture();
    wait([&]{return !promptVisible()&&!observer.Capture().challengeId;},"protocol expiry clears the actual popup without a media admission");
    require(!rpc.Success("cast.getPinCodeConfig",{{"includeSecret",true},{"attemptId",std::to_string(expiring.candidateId)}})["hasPinCode"],"expired RTSP password is unavailable to the exact control query");
    std::cout<<"password fixture: expiry retired\n";
    host.Stop();require(!promptVisible(),"native protocol/UI shutdown removes all owned prompts");
    std::cout<<"Real RTSP password challenge, hidden/visible/maximized/fullscreen/minimized popup, Digest consumption and expiry passed (credentials not logged)\n";
    CheckPasswordReconnectPrompt(data);
}
void CheckPairingPinPrompt(const std::filesystem::path& data,bool http,int appShowCommand=-1){
    casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;
    if(appShowCommand>=0){
        AppOptions app;app.presentationProfile="unified";
        app.presentationStartupOverrides=R"({"enabledProtocols":[]})";
        options=casting::MakeUnifiedAppOptions(app,appShowCommand);
    }
    options.syntheticOutput=true;options.controlPort=0;options.settingsPath=data/"pin-settings.json";
    options.startupOverrides={{"enabledProtocols",Json::array({"airplay"})}};
    options.airplay.advertise=false;options.airplay.port=0;options.airplay.randomPassword=true;
    options.airplay.passwordAttemptTimeoutSeconds=2;
    std::string error;const bool started=host.Start(std::move(options),error);require(started,("isolated pairing PIN host starts: "+error).c_str());
    const HWND parent=GetParent(reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle()));
    const DWORD thread=GetWindowThreadProcessId(parent,nullptr);
    const auto promptVisible=[&]{HWND candidate=nullptr;while((candidate=FindWindowExW(nullptr,candidate,L"NearCastAirPlayPasswordToast",nullptr)))if(GetWindowThreadProcessId(candidate,nullptr)==thread&&IsWindowVisible(candidate))return true;return false;};
    airplay_test::Client sender(host.AirPlayService()->port());
    const auto response=sender.request("POST","/pair-pin-start",{},http?"Host: localhost\r\n":"",http?"HTTP/1.1":"RTSP/1.0",!http);
    require(response.status==200,"pre-verification pairing PIN request is supported, without enabling HLS");
    const auto end=std::chrono::steady_clock::now()+5s;
    while(std::chrono::steady_clock::now()<end&&!promptVisible()){require(host.Poll(),"pairing PIN host remains active");std::this_thread::sleep_for(5ms);}
    require(promptVisible(),"pair-pin-start must deliver the native private prompt before pair-verify and SETUP");
    require(!host.Controls()->WindowState().visible&&host.AirPlayService()->snapshots().empty(),"pairing request cannot open media window or reserve a media slot");
    host.Stop();require(!promptVisible(),"pairing PIN shutdown removes its private prompt");
}
void CheckHiddenAppProcess(){
    wchar_t executable[32768]{};require(GetModuleFileNameW(nullptr,executable,32768)>0,"self executable");
    std::wstring command=L"\""+std::wstring(executable)+L"\" --hidden-app-child";
    STARTUPINFOW startup{sizeof(startup)};startup.dwFlags=STARTF_USESHOWWINDOW;startup.wShowWindow=SW_HIDE;
    PROCESS_INFORMATION process{};
    require(CreateProcessW(executable,command.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&startup,&process),"real Hidden process startup");
    CloseHandle(process.hThread);
    const auto waited=WaitForSingleObject(process.hProcess,60000);DWORD code=1;
    GetExitCodeProcess(process.hProcess,&code);CloseHandle(process.hProcess);
    require(waited==WAIT_OBJECT_0&&code==0,"Hidden App policy must allow initial AirPlay PIN display (child process)");
}
void CheckLegacyPendingBoundary() {
    auto wire=std::make_shared<webcast_fixture::Wire>();casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;
    options.controls=false;options.syntheticOutput=true;options.controlPort=0;
    options.startupOverrides={{"enabledProtocols",Json::array({"airplay","webcast"})},{"capacity",4}};
    options.airplay.randomPassword=true;options.airplay.advertise=false;options.airplay.port=0;
    options.webcast.stunServer="";options.webcast.localFallback=false;
    options.webcastTransport=[wire]{return std::make_unique<webcast_fixture::FakeTransport>(wire);};
    std::string error;const bool started=host.Start(std::move(options),error);require(started,("pending-connection compatibility host: "+error).c_str());Rpc rpc(host);
    wire->opened();host.Poll();wire->message(R"({"type":"created","roomId":"r","userId":"h","hostUserId":"h","pairCode":"4321","maxMembers":32})");host.Poll();
    wire->message(R"({"type":"joined","roomId":"r","hostUserId":"h","userId":"s"})");host.Poll();wire->sent.clear();
    webcast_fixture::Sender sender;wire->message(Json{{"type","offer"},{"roomId","r"},{"userId","s"},{"hostUserId","h"},{"targetId","h"},{"offer",sender.Offer()}}.dump());
    airplay_test::Client apple(host.AirPlayService()->port());require(apple.request("POST","/pair-pin-start").status==200,"pending AirPlay PIN without a media session");
    for(unsigned i=0;i<5;++i)host.Poll();
    auto before=rpc.Snapshot();require(!before["airplay"]["attempts"].empty()&&before["sessions"].empty()&&host.WebCast()->Snapshot().nativePeers==1,"auth and data-only peers are independently visible without fabricated media");
    require(axent::control::validate_payload("cast.getPinCodeConfig",axent::control::PayloadRole::Request,Json::object()),"legacy empty PIN query validates");
    require(rpc.Success("cast.getPinCodeConfig",Json::object())["hasPinCode"]==true,"old PIN metadata remains available without exposing digits");
    require(rpc.Success("cast.getSession",Json::object())["receiverPhase"]=="authenticating","old session query projects pending authentication");
    require(rpc.Success("cast.setAirPlayName",{{"displayName","NearCast compatibility fixture"}}).contains("publishState"),"old live-name call has truthful publication status");
    for(unsigned i=0;i<200&&rpc.Success("cast.getAirPlayName",Json::object())["displayName"]!="NearCast compatibility fixture";++i)std::this_thread::sleep_for(5ms);
    require(rpc.Success("cast.getAirPlayName",Json::object())["displayName"]=="NearCast compatibility fixture","old getter and atomic state observe native discovery rename");
    const auto timeoutId=++rpc.next;
    rpc.socket.sendText(Json{{"sid",rpc.sid},{"op",7},{"d",{{"id",timeoutId},{"method","cast.setMuted"},{"params",{{"muted",true}}}}}}.dump());
    const auto responseDeadline=std::chrono::steady_clock::now()+8s;bool responded=false;
    while(!responded&&std::chrono::steady_clock::now()<responseDeadline){
        {std::lock_guard<std::mutex> lock(rpc.mutex);responded=std::any_of(rpc.messages.begin(),rpc.messages.end(),[&](const auto& m){return m.at("op")==8&&m.at("d").value("id",0U)==timeoutId;});}
        if(!responded)std::this_thread::sleep_for(5ms); // Deliberately do not pump the host owner.
    }
    require(responded,"bounded legacy request returns while its owner is unavailable");const auto timedOut=rpc.Take(8,timeoutId).at("d");
    require(timedOut.at("status").at("code")==axent::control::ControlStatus::timeout().code&&!host.Runtime()->Snapshot().masterMuted,"canonical wire timeout carries no success body; queued command is never executed or replayed by later owner polls");
    require(rpc.Success("cast.setMuted",{{"muted",true}})["muted"]==true,"mute is available before media arrives");
    require(rpc.Success("cast.stopSession",Json::object())["accepted"]==true,"targetless old stop accepts all existing connections");
    for(unsigned i=0;i<20;++i){host.Poll();std::this_thread::sleep_for(5ms);}
    auto after=rpc.Snapshot();require(host.WebCast()->Snapshot().nativePeers==0&&host.AirPlayService()->running()&&host.AirPlayService()->port()!=0,"stop retires pending peers while retaining listener");
    require(rpc.Success("cast.getPinCodeConfig",Json::object())["challenges"].empty()&&after["presentation"]["layoutMode"]=="grid"&&after["audioPolicy"]["masterMuted"]==true,"pending password cleared, Grid reset and master intention retained");
    bool newEvent=false;{std::lock_guard<std::mutex> lock(rpc.mutex);for(const auto& e:rpc.messages)if(e.at("op")==6&&e.at("d").value("event","")=="cast.airplayChanged"){
        newEvent=true;require(axent::control::validate_payload("cast.airplayChanged",axent::control::PayloadRole::Event,e.at("d").at("data")),"new authentication event uses generated schema");
        require(e.dump().find("pinCode\":")==std::string::npos&&e.dump().find("password\":")==std::string::npos,"generic event never carries a password");}}
    require(newEvent,"actual subscribed AXTP delivers AirPlay atomic events");
    airplay_test::Client later(host.AirPlayService()->port());require(later.request("POST","/pair-pin-start").status==200,"stop-all does not block later authentication");host.Stop();
}
#include "current_code_control_fixture.h"
void Run() {
    CheckLegacyPendingBoundary();
    const auto data=std::filesystem::temp_directory_path()/("nearcast-control-host-"+control::NewControlUuid());
    CheckCurrentCodes(data);
    std::filesystem::create_directories(data);const auto registry=(data/"registry.bin").wstring();
    require(SetEnvironmentVariableW(L"GST_REGISTRY_1_0",registry.c_str()) && SetEnvironmentVariableW(L"GST_REGISTRY",registry.c_str()),"isolated GStreamer registry");
    auto wire=std::make_shared<webcast_fixture::Wire>();casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;
    unsigned codeHandoffs=0;options.initialWebCastCode=[&](const std::string& code){require(code=="4321","private startup handoff contains only fixture WebCast code");++codeHandoffs;};
    options.controls=true;options.visible=false;options.syntheticOutput=true;options.controlPort=0;options.settingsPath=data/"settings.json";
    options.settingsStore=control::OpenPresentationSettingsStore(options.settingsPath); // Explicit contract fixture, not product persistence.
    options.installationEndpoint="endpoint/isolated-control-host";options.startupOverrides={{"enabledProtocols",Json::array({"hid","airplay","webcast"})},{"capacity",4},{"contentAdaptation","fixed"},{"audioControlMode","automatic"}};
    options.airplay.advertise=false;options.airplay.port=0;options.airplay.randomPassword=true;options.webcast.stunServer="";options.webcast.localFallback=false;
    options.webcastTransport=[wire]{return std::make_unique<webcast_fixture::FakeTransport>(wire);};
    auto hid=sources::DefaultUnifiedHidReceiverOptions(true);hid.eligibleAdapter="fixture";options.hid=hid;
    std::string error;require(host.Start(std::move(options),error),"isolated shared product host starts");
    Rpc backendRpc(host);
    const auto initialBackend=backendRpc.Success("cast.getWebCastBackendState",{{"controlVersion",1}});
    const auto fingerprint=AudioLibraryFingerprint();const auto expected=std::getenv("NEARCAST_TEST_PATCHED_AUDIO_SHA256");
    require(expected && fingerprint==expected,"test refuses original audio dependency");
    Rpc rpc(host);auto caps=rpc.Success("cast.getControlCapabilities",Json::object());
    require(rpc.Call("cast.getControlCapabilities",Json::array())["status"]["code"]==10,"non-object parameters retain type through Axent and are rejected");
    const auto fields=caps.at("presentationSettings").at("fields");
    for(const auto* key:control::kTopBarVisibilityFields)
        require(std::find(fields.begin(),fields.end(),key)!=fields.end(),"actual product advertises window preferences");
    require(caps.contains("meetingPresentation"),"actual product advertises meeting preferences");
    const auto info=rpc.Success("device.getInfo",Json::object());require(info["identity"]["deviceId"]=="endpoint/isolated-control-host","device info independent of HID leases");
    wire->opened();host.Poll();wire->message(R"({"type":"created","roomId":"r","userId":"h","hostUserId":"h","pairCode":"4321","maxMembers":32})");
    host.Poll();host.Poll();require(codeHandoffs==1,"opt-in startup WebCast code handoff occurs exactly once before first source");
    wire->message(R"({"type":"joined","roomId":"r","hostUserId":"h","userId":"s"})");host.Poll();wire->sent.clear();
    const auto readyBackend=backendRpc.Success("cast.getWebCastBackendState",{{"controlVersion",1}});
    require(readyBackend["state"]["selectedBackend"]=="cloud"&&readyBackend["backendContext"]!=initialBackend["backendContext"],"production host captures actual signaling room transition");
    bool observedBackend=false;
    // The event callback runs on the WebSocket thread. A snapshot response is
    // not a delivery barrier for that callback; wait for the exact generated
    // event rather than assuming it has arrived when the RPC returns.
    const auto backendEventDeadline=std::chrono::steady_clock::now()+8s;
    while(!observedBackend&&std::chrono::steady_clock::now()<backendEventDeadline){
        require(host.Poll(),"backend event fixture host remains active");
        {std::lock_guard<std::mutex> lock(backendRpc.mutex);for(const auto& event:backendRpc.messages)
            if(event.at("op")==6&&event.at("d").value("event","")=="cast.webcastBackendChanged"&&event.at("d").at("data")==readyBackend)observedBackend=true;}
        if(!observedBackend)std::this_thread::sleep_for(5ms);
    }
    require(observedBackend,"real subscribed AXTP publishes generated validated backend event");
    backendRpc.Reconnect();require(backendRpc.Success("cast.getWebCastBackendState",{{"controlVersion",1}})==readyBackend,"reconnect backend snapshot barrier retains current epoch");

    webcast_fixture::Sender sender;
    auto incoming=[&](const std::string& type,const Json& payload){wire->message(Json{{"type",type},{"roomId","r"},{"userId","s"},{"hostUserId","h"},{"targetId","h"},{type=="offer"?"offer":"candidate",payload}}.dump());};
    incoming("offer",sender.Offer());
    auto pump=[&]{
        std::deque<Json> ice;std::deque<std::string> dataMessages;{std::lock_guard<std::mutex> lock(sender.mutex);ice.swap(sender.candidates);dataMessages.swap(sender.data);}
        for(const auto& item:ice)incoming("ice-candidate",item);
        for(const auto& text:dataMessages){const auto j=Json::parse(text);if(j["action"]=="webrtc-signal")sender.Apply(j["data"]["type"],j["data"]["payload"]);}
        require(host.Poll(),"host remains active");
        while(!wire->sent.empty()){const auto j=std::move(wire->sent.front());wire->sent.pop_front();if(j["type"]=="answer")sender.Apply("answer",j["answer"]);if(j["type"]=="ice-candidate")sender.Apply("ice-candidate",j["candidate"]);}
    };
    auto wait=[&](auto predicate,const char* why){const auto until=std::chrono::steady_clock::now()+12s;while(std::chrono::steady_clock::now()<until){pump();if(predicate())return;std::this_thread::sleep_for(5ms);}throw std::runtime_error(why);};
    wait([&]{return sender.Open()&&!host.WebCast()->WaitingForSharePeers().empty();},"shared host real data-first WebRTC opens");
    const HWND uiParent=GetParent(reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle()));
    const HWND overlay=test::PresentationControlsWindow(uiParent);
    RECT uiClient{};GetClientRect(uiParent,&uiClient);
    const auto guide=ui::WebCastWaitingRect(false,2,uiClient.right,uiClient.bottom,GetDpiForWindow(uiParent));
    const POINT guidePoint{static_cast<LONG>(guide.x+24),static_cast<LONG>(guide.y+guide.height/2)};
    auto guideClipped=[&]{HRGN r=CreateRectRgn(0,0,0,0);GetWindowRgn(overlay,r);const bool inside=PtInRegion(r,guidePoint.x,guidePoint.y);DeleteObject(r);return inside;};
    wait(guideClipped,"real data-first connection reaches product composition and native waiting artwork");
    require(host.Runtime()->Snapshot().sessionCount==0,"waiting UI does not invent a product media session");
    sender.AddMedia();sender.Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",sender.Offer()}}}});
    wait([&]{return host.WebCast()->Snapshot().audioBuffers>10 && host.Runtime()->Snapshot().presentedSessions.size()==1;},"actual WebCast media reaches shared output");
    require(host.Runtime()->Snapshot().primarySession==host.Runtime()->Snapshot().presentedSessions.front()&&rpc.Snapshot()["presentation"]["layoutMode"]=="presentation","first startup source selects real Presentation primary");
    wait([&]{return !guideClipped();},"first real video removes the guide through the shared product UI");
    SubmitHidFixtureCast(host,"fixture-hid",pump);
    wait([&]{return host.Runtime()->Snapshot().presentedSessions.size()==2;},"HID plus WebCast actual runtime slots");
    // Real loopback RTSP/crypto admission, independently encoded fixture
    // ingress into the same provider (not an Apple-device interop claim).
    airplay_test::TimingPeer timing(25000);airplay_test::Client apple(host.AirPlayService()->port());apple.timingPort=timing.port;
    const auto preparedBeforeMedia=rpc.Success("cast.getPinCodeConfig",{{"includeSecret",true}});
    apple.verify();apple.fairplay();const auto needPassword=apple.setup("isolated-fixture");require(needPassword.status==401,"real native peer requests the prepared code");
    const auto bound=rpc.Success("cast.getPinCodeConfig",{{"includeSecret",true}}).at("challenges").at(0);
    require(apple.setup("isolated-fixture",airplay_test::Client::digest(airplay_test::Client::nonce(needPassword),bound.at("pinCode").get<std::string>().c_str())).status==200,"real native AirPlay service authenticates the bound prepared code");
    require(rpc.Success("cast.getPinCodeConfig",{{"includeSecret",true}}).at("codeGeneration")==preparedBeforeMedia.at("codeGeneration"),"protocol admission without video does not rotate future access");
    const auto air=host.AirPlayService()->snapshots().front().session;
    GError* fixtureError=nullptr;auto* encoder=gst_parse_launch("videotestsrc num-buffers=12 ! video/x-raw,width=96,height=64,framerate=30/1 ! x264enc tune=zerolatency key-int-max=1 ! video/x-h264,stream-format=byte-stream,alignment=au ! appsink name=out sync=false",&fixtureError);
    require(encoder && !fixtureError,"independent encoded AirPlay fixture");auto* sink=gst_bin_get_by_name(GST_BIN(encoder),"out");gst_element_set_state(encoder,GST_STATE_PLAYING);
    airplay::ProtocolVideoFormat format;format.codec=airplay::ProtocolVideoFormat::Codec::H264;format.sizeValid=true;format.sourceWidth=96;format.sourceHeight=64;unsigned frameNumber=0;
    while(auto* sample=gst_app_sink_try_pull_sample(GST_APP_SINK(sink),2*GST_SECOND)) {
        GstMapInfo map{};require(gst_buffer_map(gst_sample_get_buffer(sample),&map,GST_MAP_READ),"fixture map");airplay::ProtocolMediaUnit unit;
        unit.data=map.data;unit.size=map.size;unit.recoveredTimeValid=true;unit.recoveredLocalNtpNs=1792133600000000123ULL+(frameNumber++)*33333333ULL;
        host.AirPlayProvider()->onVideo(air,format,unit);gst_buffer_unmap(gst_sample_get_buffer(sample),&map);gst_sample_unref(sample);pump();
    }
    gst_element_set_state(encoder,GST_STATE_NULL);gst_object_unref(sink);gst_object_unref(encoder);
    wait([&]{return host.Runtime()->Snapshot().presentedSessions.size()==3;},"three protocols share actual product runtime");
    const auto preparedAfterMedia=rpc.Success("cast.getPinCodeConfig",{{"includeSecret",true}});
    require(preparedAfterMedia.at("codeGeneration")!=preparedBeforeMedia.at("codeGeneration"),"shared host actual AirPlay presentation commits a new public access generation");
    require(rpc.Success("cast.getPinCodeConfig",{{"includeSecret",true}}).at("codeGeneration")==preparedAfterMedia.at("codeGeneration"),"later host polls do not rotate access again");
    require(host.Runtime()->Snapshot().primarySession&&host.Runtime()->Snapshot().meeting.mode==presentation::MeetingMode::Automatic&&
        rpc.Snapshot()["presentation"]["meeting"]["primary"]==TargetFor(rpc.Snapshot(),"airplay")["session"],
        "default Presentation uses the latest real admission as primary");
    auto airStop=rpc.Params();airStop["target"]=TargetFor(rpc.Snapshot(),"airplay");rpc.Success("cast.stopPresentation",airStop);
    require(rpc.Done(airStop)["state"]=="applied","AirPlay exact control reaches real protocol disconnect");
    wait([&]{return host.AirPlayService()->snapshots().empty();},"AirPlay protocol closed evidence");
    require(host.Hid()->Snapshot().provider.activeProjectionCount==1 && host.WebCast()->Snapshot().nativePeers==1,"AirPlay stop preserves HID and WebCast");
    // This scenario exercises operator Grid and automatic primary selection.
    // Explicitly opt out before granting the master permission.
    auto manualInput=rpc.Params();
    manualInput["expectedSettingsRevision"]=rpc.Snapshot()["presentationSettings"]["settingsRevision"];
    manualInput["patch"]={{"presentationAutoTouchback",false}};manualInput["persist"]=true;
    rpc.Success("cast.setPresentationSettings",manualInput);
    require(rpc.Done(manualInput)["state"]=="applied","operator can disable automatic control");
    rpc.Success("cast.setTouchbackMaster",{{"enabled",true},{"commandId","enable-master-for-hid-capability-test"}});
    const auto before=rpc.Snapshot();const auto hidTarget=TargetFor(before,"hid"),webTarget=TargetFor(before,"webcast");
    const Json hidInputTarget={{"sessionId",hidTarget.at("session").at("id")},{"sessionGeneration",hidTarget.at("session").at("generation")},
        {"slotId",std::to_string(hidTarget.at("slotId").get<unsigned>())},{"bindingGeneration",hidTarget.at("bindingGeneration")},{"lifecycleGeneration",hidTarget.at("lifecycleGeneration")}};
    const auto unsupportedHid=rpc.Success("cast.getTouchbackState",{{"target",hidInputTarget}});
    require(unsupportedHid.at("diagnosticReason")=="INPUT_SOURCE_BINDING_UNAVAILABLE"&&!unsupportedHid.at("effectiveEnabled").get<bool>()&&
        unsupportedHid.at("acceptedInputTypes").empty(),"real HID media alone cannot fabricate NT10 input capability");
    const auto hidOff=rpc.Success("cast.setTouchbackEnabled",{{"target",hidInputTarget},{"enabled",false},{"commandId",control::NewControlUuid()}});
    require(!hidOff.at("controllerRequested").get<bool>(),"HID Off is idempotent when no input source is advertised");
    const auto mediaIdentity=host.Runtime()->Snapshot();
    auto focus=rpc.Params();focus["target"]=webTarget;focus["display"]="sidebar";
    focus["expectedMeetingRevision"]=before["presentation"]["meeting"]["revision"];
    rpc.Success("cast.setPresentationFocus",focus);const auto focused=rpc.Done(focus);
    require(focused["state"]=="applied"&&rpc.Snapshot()["presentation"]["meeting"]["primary"]==webTarget["session"],"actual AXTP focus reaches shared product owner");
    require(rpc.Success("cast.setPresentationFocus",focus)==focused,"same focus command deduplicates after meeting revision changes");
    auto staleFocus=rpc.Params();staleFocus["target"]=hidTarget;staleFocus["display"]="sidebar";staleFocus["expectedMeetingRevision"]=focus["expectedMeetingRevision"];
    rpc.Success("cast.setPresentationFocus",staleFocus);require(rpc.Done(staleFocus)["state"]=="rejected","old meeting revision rejected on actual owner");
    auto changed=host.Runtime()->Snapshot();
    require(changed.slots==mediaIdentity.slots&&changed.videoPipeline.pipelineEpoch==mediaIdentity.videoPipeline.pipelineEpoch&&changed.videoPipeline.baseTimeNs==mediaIdentity.videoPipeline.baseTimeNs,"focus preserves slots and real video graph identity");
    const double expectedPrimaryWidth=changed.presentationSurfaceWidth*.84;
    require(std::any_of(changed.slotGeometry.begin(),changed.slotGeometry.end(),[&](const auto& g){
        return g.slotId==webTarget["slotId"].get<unsigned>()&&std::abs(g.width-expectedPrimaryWidth)<.01;
    }),"actual video owner applies fixed 84 percent geometry");
    auto expand=rpc.Params();expand["target"]=webTarget;expand["display"]="focus";
    expand["expectedMeetingRevision"]=rpc.Snapshot()["presentation"]["meeting"]["revision"];
    const auto beforeExpand=host.Runtime()->Snapshot();rpc.Success("cast.setPresentationFocus",expand);
    const auto expanded=rpc.Done(expand);require(expanded["state"]=="applied"&&rpc.Snapshot()["presentation"]["meeting"]["view"]=="focus","real AXTP transport, adapter, service and runtime share Focus state");
    require(host.Runtime()->Snapshot().slots==beforeExpand.slots&&host.Runtime()->Snapshot().audibleSessions==beforeExpand.audibleSessions,"real Focus request retains media bindings and audio selection");
    require(rpc.Success("cast.setPresentationFocus",expand)==expanded,"real Focus request deduplicates across revision advance");
    auto restore=rpc.Params();restore["target"]=webTarget;restore["display"]="sidebar";restore["expectedMeetingRevision"]=rpc.Snapshot()["presentation"]["meeting"]["revision"];
    rpc.Success("cast.setPresentationFocus",restore);require(rpc.Done(restore)["state"]=="applied"&&rpc.Snapshot()["presentation"]["meeting"]["view"]=="sidebar","legacy primary request restores sidebar from Focus");
    auto followOff=rpc.Params();followOff["expectedSettingsRevision"]=rpc.Snapshot()["presentationSettings"]["settingsRevision"];
    auto splitPreference=rpc.Params();splitPreference["expectedSettingsRevision"]=rpc.Snapshot()["presentationSettings"]["settingsRevision"];
    splitPreference["patch"]={{"presentationGridOnDoubleClick",true}};splitPreference["persist"]=true;
    rpc.Success("cast.setPresentationSettings",splitPreference);
    require(rpc.Done(splitPreference)["state"]=="applied"&&host.Runtime()->Snapshot().meeting.gridOnDoubleClick,"actual Split preference reaches runtime and store independently");
    auto focusPreference=rpc.Params();focusPreference["expectedSettingsRevision"]=rpc.Snapshot()["presentationSettings"]["settingsRevision"];
    focusPreference["patch"]={{"presentationFocusOnDoubleClick",false}};focusPreference["persist"]=true;
    rpc.Success("cast.setPresentationSettings",focusPreference);
    require(rpc.Done(focusPreference)["state"]=="applied"&&!host.Runtime()->Snapshot().meeting.focusOnDoubleClick,"actual AXTP preference reaches runtime and file store");
    followOff["expectedSettingsRevision"]=rpc.Snapshot()["presentationSettings"]["settingsRevision"];
    followOff["patch"]={{"presentationAudioFollow",false}};followOff["persist"]=true;
    rpc.Success("cast.setPresentationSettings",followOff);require(rpc.Done(followOff)["state"]=="applied"&&!host.Runtime()->Snapshot().meeting.audioFollow,"actual field store saves follow false before live apply");
    auto automatic=rpc.Params();automatic["expectedSettingsRevision"]=rpc.Snapshot()["presentationSettings"]["settingsRevision"];
    automatic["patch"]={{"presentationMode","automatic"}};automatic["persist"]=false;
    rpc.Success("cast.setPresentationSettings",automatic);require(rpc.Done(automatic)["state"]=="applied"&&rpc.Snapshot()["presentation"]["meeting"]["primary"]==webTarget["session"],"Automatic changes future admission policy, preserving the explicitly selected primary");
    auto split=rpc.Params();split["target"]=webTarget;split["display"]="grid";split["expectedMeetingRevision"]=rpc.Snapshot()["presentation"]["meeting"]["revision"];
    rpc.Success("cast.setPresentationFocus",split);require(rpc.Done(split)["state"]=="applied","actual automatic view can return to split");
    for(unsigned i=0;i<5;++i)host.Poll();
    require(rpc.Snapshot()["presentation"]["layoutMode"]=="grid"&&!rpc.Snapshot()["presentation"]["meeting"].contains("primary"),"state polls do not re-enter Presentation after returning to Grid");
    require(rpc.Snapshot()["presentation"]["meeting"]["autoEnter"]==true&&rpc.Snapshot()["presentation"]["meeting"]["autoEnterSuppressed"]==true,"explicit Grid suspends entry without rewriting the preference");
    require(host.Runtime()->Snapshot().preferredPrimarySession&&*host.Runtime()->Snapshot().preferredPrimarySession==presentation::SessionKey{webTarget["session"]["id"].get<std::string>(),std::stoull(webTarget["session"]["generation"].get<std::string>())},
        "private UI Layout entry remembers the live prior main without exposing a new wire field");
    auto entryOff=rpc.Params();entryOff["patch"]={{"presentationAutoEnter",false}};entryOff["persist"]=false;entryOff["expectedSettingsRevision"]=rpc.Snapshot()["presentationSettings"]["settingsRevision"];
    rpc.Success("cast.setPresentationSettings",entryOff);require(rpc.Done(entryOff)["state"]=="applied"&&!host.Runtime()->Snapshot().meeting.autoEnter,"live auto-entry toggle reaches actual media owner");
    auto entryOn=rpc.Params();entryOn["patch"]={{"presentationAutoEnter",true}};entryOn["persist"]=false;entryOn["expectedSettingsRevision"]=rpc.Snapshot()["presentationSettings"]["settingsRevision"];
    rpc.Success("cast.setPresentationSettings",entryOn);require(rpc.Done(entryOn)["state"]=="applied"&&rpc.Snapshot()["presentation"]["layoutMode"]=="presentation"&&rpc.Snapshot()["presentation"]["meeting"]["autoEnterSuppressed"]==false,"re-enabling entry with two real sources enters Sidebar immediately");
    auto grid=rpc.Params();grid["patch"]={{"layoutMode","grid"}};grid["persist"]=false;grid["expectedSettingsRevision"]=rpc.Snapshot()["presentationSettings"]["settingsRevision"];
    rpc.Success("cast.setPresentationSettings",grid);require(rpc.Done(grid)["state"]=="applied"&&rpc.Snapshot()["presentation"]["layoutMode"]=="grid","explicit P1 Layout selector respects Grid with auto-entry on");
    const auto intentions=host.Runtime()->Snapshot().enabledAudioSessions;
    require(rpc.Success("cast.setMuted",{{"muted",true}})["muted"]==true,"old targetless mute sets independent global output gate");
    require(rpc.Success("cast.getAudio",Json::object())["muted"]==true&&host.Runtime()->Snapshot().audibleSessions.empty()&&host.Runtime()->Snapshot().enabledAudioSessions==intentions,"global mute preserves every per-source intention");
    require(rpc.Snapshot()["audioPolicy"]["masterMuted"]==true,"atomic state exposes the master gate");
    require(rpc.Success("cast.getSession",Json::object())["receiverPhase"]=="rendering","old query aggregates multiple sources");
    require(rpc.Call("cast.setPinCode",{{"pinCode","1234"}})["status"]["ok"]==false,"fixed PIN cannot report false success");
    require(rpc.Success("cast.setMuted",{{"muted",false}})["muted"]==false&&host.Runtime()->Snapshot().enabledAudioSessions==intentions,"unmute restores original intentions without replacing policy");
    auto setting=rpc.Params();setting["patch"]={{"contentAdaptation","auto-fit"}};setting["persist"]=true;setting["expectedSettingsRevision"]=rpc.Snapshot()["presentationSettings"]["settingsRevision"];
    rpc.Success("cast.setPresentationSettings",setting);const auto savedOperation=rpc.Done(setting);
    require(savedOperation["state"]=="applied" && host.Runtime()->Snapshot().layoutMode==presentation::LayoutMode::AutoFitContent,"P1 actual store and actual live layout owner");
    const auto videoEpoch=host.Runtime()->Snapshot().videoPipeline.pipelineEpoch;rpc.Reconnect();
    require(rpc.Done(setting)==savedOperation && rpc.Snapshot()["controlSync"]["runtimeInstanceId"]==caps["runtimeInstanceId"] &&
        host.Runtime()->Snapshot().videoPipeline.pipelineEpoch==videoEpoch,"actual control reconnect recovers original operation and state without replay or media restart");
    auto audio=rpc.Params();audio["target"]=webTarget;audio["enabled"]=false;rpc.Success("cast.setSessionAudioEnabled",audio);require(rpc.Done(audio)["state"]=="applied","P0 actual audio owner intent");
    auto stop=rpc.Params();stop["target"]=hidTarget;rpc.Success("cast.stopPresentation",stop);require(rpc.Done(stop)["state"]=="applied","exact HID retirement through common owner");
    require(host.Hid()->Snapshot().provider.activeProjectionCount==0 && host.WebCast()->Snapshot().nativePeers==1,"stopping HID preserves WebCast");
    const auto video=host.WebCast()->Snapshot().videoBuffers;wait([&]{return host.WebCast()->Snapshot().videoBuffers>video+4;},"WebCast progresses after independent HID stop");
    stop=rpc.Params();stop["target"]=webTarget;rpc.Success("cast.stopPresentation",stop);require(rpc.Done(stop)["state"]=="applied" && host.WebCast()->Snapshot().nativePeers==0,"exact WebCast native peer retirement");
    wait([&]{return rpc.Events("cast.sessionStopped")>0;},"last source produces an aggregate legacy stop notification");
    require(rpc.Snapshot()["presentation"]["layoutMode"]=="grid"&&rpc.Snapshot()["presentation"]["meeting"]["autoEnterSuppressed"]==false,"actual final withdrawal resets Grid and rearms automatic layout entry");
    require(rpc.Events("cast.sessionStarted")==1&&rpc.Events("cast.sessionStopped")==1,"old lifecycle observes first presentation and final withdrawal; independent source stops do not falsify the receiver lifecycle");
    const auto epoch=host.Control()->RuntimeInstanceId();host.Stop();require(!host.Runtime(),"joined native/media teardown");
    casting::UnifiedCastHostOptions restart;restart.syntheticOutput=true;restart.controls=false;restart.controlPort=0;restart.settingsPath=data/"settings.json";restart.settingsStore=control::OpenPresentationSettingsStore(restart.settingsPath);restart.startupOverrides={{"enabledProtocols",Json::array()}};
    require(host.Start(std::move(restart),error),"all-disabled still has independent product control host");Rpc next(host);const auto restored=next.Snapshot();
    require(host.Control()->RuntimeInstanceId()!=epoch && restored["presentationSettings"]["configured"]["contentAdaptation"]=="auto-fit","saved field reload and new runtime epoch");
    require(restored["presentationSettings"]["configured"]["presentationAudioFollow"]==false&&!host.Runtime()->Snapshot().meeting.audioFollow,"saved follow false survives actual host restart");
    require(restored["presentationSettings"]["configured"]["presentationFocusOnDoubleClick"]==false&&!host.Runtime()->Snapshot().meeting.focusOnDoubleClick,"saved Focus preference survives actual host restart");
    require(restored["presentationSettings"]["configured"]["presentationGridOnDoubleClick"]==true&&host.Runtime()->Snapshot().meeting.gridOnDoubleClick,"saved Split preference reloads independently from Focus off");
    require(!host.Runtime()->Snapshot().meeting.autoTouchback,"explicit automatic control Off survives restart");
    require(restored["receivers"].size()==3 && restored["sessions"].empty(),"truthful disabled receiver projection");
    require(restored["airplay"]["attempts"].empty()&&restored["audioPolicy"]["masterMuted"]==false,"new runtime cannot inherit old authentication observations or master mute");
    require(next.Success("cast.setMuted",{{"muted",true}})["muted"]==true&&next.Success("cast.setMuted",{{"muted",false}})["muted"]==false,"legacy owner command lane reopens after a complete host lifecycle");
    // An engineering host without a selected store ignores legacy paths.
    host.Stop();casting::UnifiedCastHostOptions volatileOptions;
    volatileOptions.controls=false;volatileOptions.syntheticOutput=true;volatileOptions.controlPort=0;
    volatileOptions.settingsPath=data/"settings.json";volatileOptions.startupOverrides={{"enabledProtocols",Json::array()}};
    const auto previousStore=control::OpenPresentationSettingsStore(volatileOptions.settingsPath)->Read().overrides;
    require(host.Start(std::move(volatileOptions),error),"stateless product composition starts with old file present");
    Rpc volatileRpc(host);const auto fresh=volatileRpc.Snapshot();
    require(!volatileRpc.Success("cast.getControlCapabilities",Json::object())["presentationSettings"]["supportsPersistence"].get<bool>(),"host without a store does not advertise persistence");
    require(fresh["presentationSettings"]["configured"]["capacity"]==1 &&
        fresh["presentationSettings"]["configured"]["presentationAudioFollow"]==true &&
        fresh["presentationSettings"]["configured"]["presentationGridOnDoubleClick"]==false,"old persisted preferences do not affect startup");
    auto forbiddenSave=volatileRpc.Params();forbiddenSave["patch"]={{"contentAdaptation","fixed"}};forbiddenSave["persist"]=true;
    forbiddenSave["expectedSettingsRevision"]=fresh["presentationSettings"]["settingsRevision"];
    require(!host.Control()->Call("cast.setPresentationSettings",forbiddenSave).status.ok(),"persist=true is explicitly rejected");
    require(control::OpenPresentationSettingsStore(data/"settings.json")->Read().overrides==previousStore,"old settings file remains untouched");
    host.Stop();
    AppOptions app;
    require(casting::SelectUnifiedProfile(app),"product default profile is Unified and ignores saved files");
    app.presentationProfile="unified";app.presentationStartupOverrides=R"({"enabledProtocols":[]})";
    const auto appOptions=casting::MakeUnifiedAppOptions(app);
    require(!appOptions.internalDebug,"formal App hides the internal panel by default");
    app.internalDebug=true;require(casting::MakeUnifiedAppOptions(app).internalDebug,"explicit App internal debug reaches the UI owner");
    require(casting::SelectUnifiedProfile(app) && appOptions.airplay.keyFile.empty(),"explicit Unified profile wins; disabled AirPlay does not touch product identity");
    require(!appOptions.controlBindAddress,"formal App leaves the default or saved endpoint binding to the Unified host");
    app.controlBindAddress=L"0.0.0.0";
    auto lanOptions=casting::MakeUnifiedAppOptions(app);
    require(lanOptions.controlBindAddress=="0.0.0.0","formal App forwards explicit LAN control bind");
    lanOptions.controlPort=0;lanOptions.controls=false;lanOptions.syntheticOutput=true;
    casting::UnifiedCastHost lanHost;require(lanHost.Start(std::move(lanOptions),error),"explicit wildcard Unified control starts");
    {
        // A different loopback destination proves this is not silently bound
        // back to 127.0.0.1; final startup separately probes actual NIC addresses.
        Rpc lan(lanHost,"127.0.0.2");const auto remote=lan.Snapshot();
        require(remote["sessions"].empty()&&remote["presentationSettings"]["activeStartup"]["enabledProtocols"].empty(),"AXTP identify and joint snapshot work through non-default bind");
    }
    lanHost.Stop();
    host.Stop();CheckStartupSelections(data);CheckWindowControl(data);
    std::cout<<"Isolated shared host + AXTP WebSocket + Axent HID fixture + real native WebRTC + field store passed; physical AV remains unverified. Evidence data: "<<data.u8string()<<'\n';
}
}
int main(int argc,char** argv){try{
    std::cout.setf(std::ios::unitbuf);
    WSADATA networkData{};require(WSAStartup(MAKEWORD(2,2),&networkData)==0,"fixture owns a Winsock lifetime independently of receiver start/stop");
    struct NetworkOwner {~NetworkOwner(){WSACleanup();}} networkOwner;
    // Never share WebView browser/cache state with a live receiver or another
    // test process. Preserve an explicit fixture root supplied by the driver.
    std::wstring webviewProfile(32768,L'\0');const auto profileLength=GetEnvironmentVariableW(L"NEARCAST_WEBVIEW_PROFILE_ROOT",webviewProfile.data(),static_cast<DWORD>(webviewProfile.size()));
    if(profileLength&&profileLength<webviewProfile.size())webviewProfile.resize(profileLength);
    else webviewProfile=(std::filesystem::temp_directory_path()/("nearcast-control-webview-"+control::NewControlUuid())).wstring();
    std::filesystem::create_directories(webviewProfile);
    require(SetEnvironmentVariableW(L"NEARCAST_WEBVIEW_PROFILE_ROOT",webviewProfile.c_str())&&SetEnvironmentVariableW(L"WEBVIEW2_USER_DATA_FOLDER",webviewProfile.c_str()),"process-isolated WebView fixture profile");
    const std::string mode=argc>1?argv[1]:"";
    if(mode=="--receiver-settings-ws-only"){CheckReceiverSettingsWs();return 0;}
    if(mode=="--touchback-master-only"){CheckTouchbackMaster();CheckTouchbackMasterPersistence();return 0;}
    if(mode=="--touchback-master-peer-only"){CheckTouchbackMasterPeer();return 0;}
    if(mode=="--touchback-presentation-only"){CheckTouchbackMasterPeer(TouchbackPeerCase::Presentation);return 0;}
    if(mode=="--auto-touchback-only"){
        CheckTouchbackMasterPeer(TouchbackPeerCase::AutoControl);
        CheckTouchbackMasterPeer(TouchbackPeerCase::Swap);
        auto* tracer=GST_TRACER(g_object_new(auto_control_tracer_get_type(),nullptr));
        gst_object_ref_sink(tracer);gst_object_unref(tracer);
        for(const auto test:{TouchbackPeerCase::ChannelFirst,TouchbackPeerCase::Superseded,TouchbackPeerCase::Disconnected})
            CheckTouchbackMasterPeer(test);
        return 0;
    }
    if(mode=="--touchback-frame-rate-only"){CheckTouchbackMasterPeer(TouchbackPeerCase::FrameRate);return 0;}
    if(mode=="--touchback-window-pause-only"){CheckTouchbackWindowPause();CheckTouchbackWindowPause(true);return 0;}
    if(mode=="--touchback-input-mode-only"){CheckTouchbackWindowPause(false,false,true);return 0;}
    if(mode=="--touchback-monitor-switch-only"){CheckTouchbackWindowPause(false,true);return 0;}
    if(mode=="--webcast-code-display-only"){
        CheckWebCastCodeDisplay(std::filesystem::temp_directory_path()/("nearcast-code-display-"+control::NewControlUuid()));return 0;
    }
    if(mode=="--console-fixture"){
        require(argc==5,"console fixture requires isolated settings, port and runtime root");
        const auto port=std::stoul(argv[3]);require(port>0&&port<=65535,"isolated console port");
        casting::UnifiedCastHostOptions options;options.syntheticOutput=true;options.visible=false;
        options.settingsPath=std::filesystem::u8path(argv[2]);options.controlPort=static_cast<std::uint16_t>(port);
        options.settingsStore=control::OpenPresentationSettingsStore(options.settingsPath); // Explicit test fixture only.
        options.controlBindAddress="127.0.0.1";options.gstreamerRoot=argv[4];
        options.startupOverrides={{"enabledProtocols",Json::array()},{"capacity",4}};
        casting::UnifiedCastHost host;std::string error;
        if(!host.Start(std::move(options),error))throw std::runtime_error("console fixture: "+error);
        std::cout<<"Real Unified host/store/AXTP with synthetic media output; no physical audio/video assertion.\n";
        while(host.Poll())std::this_thread::sleep_for(5ms);
        host.Stop();return 0;
    }
    if(mode=="--hidden-app-startup"){CheckHiddenAppProcess();return 0;}
    if(mode=="--password-prompt-only"||mode=="--pairing-pin-only"||mode=="--pairing-http-only"||mode=="--hidden-app-child"){
        const auto data=std::filesystem::temp_directory_path()/("nearcast-password-prompt-"+control::NewControlUuid());
        std::filesystem::create_directories(data);const auto registry=(data/"registry.bin").wstring();
        require(SetEnvironmentVariableW(L"GST_REGISTRY_1_0",registry.c_str())&&SetEnvironmentVariableW(L"GST_REGISTRY",registry.c_str()),"isolated password fixture registry");
        if(mode=="--password-prompt-only")CheckPasswordPrompt(data);
        else if(mode=="--hidden-app-child"){
            STARTUPINFOW startup{sizeof(startup)};GetStartupInfoW(&startup);
            require((startup.dwFlags&STARTF_USESHOWWINDOW)&&startup.wShowWindow==SW_HIDE,"fixture really inherited Hidden startup");
            CheckPairingPinPrompt(data,true,startup.wShowWindow);
        }else CheckPairingPinPrompt(data,mode=="--pairing-http-only");
    }else Run();
    return 0;
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
