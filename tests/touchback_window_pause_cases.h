#pragma once
// Real product host + local control RPC + WebRTC + independent R2 endpoint.
// UI consent uses real owned-window clicks; injected touches are fixture-only.
void CheckTouchbackWindowPause(){
    const auto previousDpi=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto com=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    require(SUCCEEDED(com)||com==RPC_E_CHANGED_MODE,"window pause fixture COM");
    struct DesktopOwner {DPI_AWARENESS_CONTEXT dpi;bool com;POINT cursor{};DesktopOwner(DPI_AWARENESS_CONTEXT d,bool c):dpi(d),com(c){GetCursorPos(&cursor);}~DesktopOwner(){SetCursorPos(cursor.x,cursor.y);SetThreadDpiAwarenessContext(dpi);if(com)CoUninitialize();}} desktop(previousDpi,SUCCEEDED(com));
    const auto dir=std::filesystem::temp_directory_path()/("nearcast-window-pause-"+control::NewControlUuid());
    auto wire=std::make_shared<webcast_fixture::Wire>();casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;
    options.syntheticOutput=true;options.visible=false;options.controlPort=0;options.installationEndpoint="window-pause-fixture";
    options.startupOverrides={{"enabledProtocols",Json::array({"webcast"})}};
    options.webcast.localFallback=false;options.webcast.stunServer="";options.webcast.local.bindAddress="127.0.0.1";options.webcast.local.port=0;options.webcast.local.dataDirectory=dir;
    options.webcastTransport=[wire]{return std::make_unique<webcast_fixture::FakeTransport>(wire);};
    std::string error;require(host.Start(std::move(options),error),"window pause product starts");
    wire->opened();wire->message(R"({"type":"created","roomId":"r","userId":"h","hostUserId":"h","pairCode":"1234","maxMembers":32})");host.Poll();
    wire->message(R"({"type":"joined","roomId":"r","hostUserId":"h","userId":"s"})");host.Poll();
    webcast_fixture::Sender sender;typed_input_fixture::Server endpoint([&](const auto& bytes){sender.SendBinary(bytes);});bool sourceSent=false;
    auto incoming=[&](const std::string& type,const Json& payload){wire->message(Json{{"type",type},{"roomId","r"},{"userId","s"},{"hostUserId","h"},{"targetId","h"},{type=="offer"?"offer":"candidate",payload}}.dump());};
    incoming("offer",sender.Offer());
    auto pump=[&]{
        std::deque<Json> candidates;std::deque<std::string> data;std::deque<std::vector<std::uint8_t>> binary;
        {std::lock_guard<std::mutex> lock(sender.mutex);candidates.swap(sender.candidates);data.swap(sender.data);binary.swap(sender.binary);}
        for(const auto& bytes:binary)endpoint.consume(bytes);
        for(const auto& candidate:candidates)incoming("ice-candidate",candidate);
        for(const auto& text:data){const auto j=Json::parse(text);if(j.value("action","")=="webrtc-signal")sender.Apply(j["data"]["type"],j["data"]["payload"]);else endpoint.product(j);}
        if(sender.Open()&&!sourceSent){sender.Send(endpoint.source());sourceSent=true;}
        require(host.Poll(),"window pause owner polls");
        while(!wire->sent.empty()){auto j=std::move(wire->sent.front());wire->sent.pop_front();if(j["type"]=="answer")sender.Apply("answer",j["answer"]);if(j["type"]=="ice-candidate")sender.Apply("ice-candidate",j["candidate"]);}
    };
    auto wait=[&](auto condition,const char* message){const auto until=GetTickCount64()+15000;while(GetTickCount64()<until){pump();if(condition())return;Sleep(5);}throw std::runtime_error(message);};
    wait([&]{return sender.Open();},"actual WebRTC input channel opens");
    sender.AddMedia();sender.Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",sender.Offer()}}}});
    wait([&]{return endpoint.ready&&!endpoint.target.is_null()&&!host.Runtime()->Snapshot().presentedSessions.empty();},"R2 handshake and actual media bind the target");
    Rpc rpc(host);auto state=[&]{const auto s=rpc.Snapshot();require(s.at("touchback").size()==1,"one window pause target");return s.at("touchback").at(0);};
    const auto target=state().at("target");
    auto enabled=[&](bool value){return rpc.Success("cast.setTouchbackEnabled",{{"target",target},{"enabled",value},{"commandId",control::NewControlUuid()}});};
    const HWND parent=GetParent(reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle()));
    SetWindowPos(parent,HWND_TOP,30,30,1440,900,SWP_NOACTIVATE);
    auto click=[&](POINT point){require(GetAncestor(WindowFromPoint(point),GA_ROOT)==parent,"input point belongs only to the fixture");require(SetCursorPos(point.x,point.y)!=FALSE,"owned pointer position");INPUT input[2]{};input[0].type=input[1].type=INPUT_MOUSE;input[0].mi.dwFlags=MOUSEEVENTF_LEFTDOWN;input[1].mi.dwFlags=MOUSEEVENTF_LEFTUP;require(SendInput(2,input,sizeof(INPUT))==2,"owned UI click");};
    auto activate=[&]{require(host.Controls()->RaiseWindow(),"raise owned input window");if(GetAncestor(GetForegroundWindow(),GA_ROOT)!=parent){const auto d=GetDpiForWindow(parent)/96.0;POINT p{LONG(400*d),LONG(28*d)};ClientToScreen(parent,&p);click(p);}wait([&]{return GetAncestor(GetForegroundWindow(),GA_ROOT)==parent;},"owned window is actually foreground");};
    activate();
    Microsoft::WRL::ComPtr<IUIAutomation> automation;require(SUCCEEDED(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&automation))),"real UI Automation client");
    auto clickNamed=[&](const wchar_t* name){
        Microsoft::WRL::ComPtr<IUIAutomationElement> root;automation->ElementFromHandle(parent,&root);if(!root)return false;
        VARIANT value{};value.vt=VT_BSTR;value.bstrVal=SysAllocString(name);Microsoft::WRL::ComPtr<IUIAutomationCondition> condition;
        const auto hr=automation->CreatePropertyCondition(UIA_NamePropertyId,value,&condition);VariantClear(&value);if(FAILED(hr))return false;
        Microsoft::WRL::ComPtr<IUIAutomationElementArray> elements;if(FAILED(root->FindAll(TreeScope_Descendants,condition.Get(),&elements)))return false;
        int count=0;elements->get_Length(&count);
        for(int i=0;i<count;++i){Microsoft::WRL::ComPtr<IUIAutomationElement> element;elements->GetElement(i,&element);CONTROLTYPEID type=0;element->get_CurrentControlType(&type);if(type!=UIA_ButtonControlTypeId&&type!=UIA_TabItemControlTypeId)continue;
            BOOL available=FALSE;element->get_CurrentIsEnabled(&available);POINT point{};BOOL clickable=FALSE;if(available&&SUCCEEDED(element->GetClickablePoint(&point,&clickable))&&clickable){click(point);return true;}}
        return false;
    };
    wait([&]{return clickNamed(L"Receiver settings");},"open real receiver settings");
    wait([&]{return clickNamed(L"Remote control");},"select real Remote control tab");
    wait([&]{return clickNamed(L"Enable control");},"local user consent reaches the product owner");
    wait([&]{return state().at("effectiveEnabled").get<bool>();},"actual R2 input context becomes effective");
    const auto stream=endpoint.activeStream,opened=endpoint.nextStream;
    require(stream!=0,"nonzero real stream");
    require(InitializeTouchInjection(10,TOUCH_FEEDBACK_NONE)!=FALSE,"owned native Touch injection fixture");
    const auto d=GetDpiForWindow(parent)/96.0;POINT touch{LONG(480*d),LONG(220*d)};ClientToScreen(parent,&touch);
    auto inject=[&](UINT32 id,DWORD flags){require(GetAncestor(WindowFromPoint(touch),GA_ROOT)==parent,"Touch point remains inside owned window");POINTER_TOUCH_INFO info{};info.pointerInfo.pointerType=PT_TOUCH;info.pointerInfo.pointerId=id;info.pointerInfo.ptPixelLocation=touch;info.pointerInfo.pointerFlags=flags;require(InjectTouchInput(1,&info)!=FALSE,"owned native touch sample");};
    Sleep(20);inject(1,POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
    wait([&]{return endpoint.contacts.size()==1;},"native Down traverses the actual R2 stream");
    HWND peer=CreateWindowExW(0,L"STATIC",L"Owned pause peer",WS_OVERLAPPEDWINDOW,1700,20,400,260,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    require(peer!=nullptr,"owned foreground peer");struct PeerOwner {HWND hwnd;~PeerOwner(){DestroyWindow(hwnd);}} peerOwner{peer};
    ShowWindow(peer,SW_SHOW);SetForegroundWindow(peer);
    wait([&]{const auto s=state();return GetAncestor(GetForegroundWindow(),GA_ROOT)==peer&&s.at("diagnosticReason")=="INPUT_WINDOW_INACTIVE";},"background window reports pause without revoking either gate");
    wait([&]{return endpoint.contacts.empty();},"pause Cancel reaches the peer while local capture is ineffective");
    const auto paused=state();require(paused.at("receiverOptIn").get<bool>()&&paused.at("controllerRequested").get<bool>()&&paused.at("lifecycleState")=="active"&&!paused.at("effectiveEnabled").get<bool>(),"paused control remains authorized with its original stream");
    inject(1,POINTER_FLAG_UP);ShowWindow(peer,SW_HIDE);activate();
    wait([&]{return state().at("effectiveEnabled").get<bool>();},"foreground recovery needs no enable command");
    auto gesture=[&](UINT32 id){Sleep(20);inject(id,POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);wait([&]{return endpoint.contacts.size()==1;},"fresh Down after restore");inject(id,POINTER_FLAG_UP);wait([&]{return endpoint.contacts.empty();},"fresh Up after restore");};
    gesture(2);
    for(bool hidden:{false,true}){
        if(hidden)SendMessageW(parent,WM_CLOSE,0,0);else ShowWindow(parent,SW_MINIMIZE);
        wait([&]{const auto s=state();return !s.at("effectiveEnabled").get<bool>()&&s.at("diagnosticReason")=="INPUT_WINDOW_INACTIVE";},"hide/minimize is a temporary pause");
        const auto video=host.WebCast()->Snapshot().videoBuffers;wait([&]{return host.WebCast()->Snapshot().videoBuffers>video+2;},"video continues while input window is unavailable");
        require(endpoint.activeStream==stream&&endpoint.nextStream==opened,"pause never closes or reopens the stream");
        activate();wait([&]{return state().at("effectiveEnabled").get<bool>();},"window restoration automatically resumes");gesture(hidden?4:3);
    }
    SetWindowPos(parent,nullptr,30,30,1000,700,SWP_NOZORDER|SWP_NOACTIVATE);
    wait([&]{return state().at("effectiveEnabled").get<bool>();},"ordinary smaller window preserves control");
    require(endpoint.activeStream==stream&&endpoint.nextStream==opened,"ordinary resize retains the input context");
    SetWindowPos(parent,nullptr,30,30,1440,900,SWP_NOZORDER|SWP_NOACTIVATE);
    wait([&]{return state().at("effectiveEnabled").get<bool>();},"restoring ordinary window size needs no enable");gesture(6);
    // A legitimate source change is not a malformed AXTP session. Cleanup and
    // explicit Enable must work on the same DC/media peer using the latest source.
    const auto beforeSource=endpoint.activeStream;
    Sleep(20);inject(7,POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
    wait([&]{return endpoint.contacts.size()==1;},"held contact before source invalidation");
    endpoint.sourceAvailable=false;sender.Send(endpoint.source());
    wait([&]{return endpoint.activeStream==0&&state().at("lifecycleState")=="inactive";},"source invalidation confirms release without destroying control DC");
    require(endpoint.contacts.empty()&&endpoint.ready&&state().at("receiverOptIn").get<bool>(),"old contacts release while local consent and session remain");
    inject(7,POINTER_FLAG_UP);
    enabled(true);
    wait([&]{const auto s=state();return s.at("controllerRequested").get<bool>()&&!s.at("effectiveEnabled").get<bool>()&&s.at("diagnosticReason")=="NATIVE_GEOMETRY_UNAVAILABLE";},"Enable reports unsupported geometry rather than pretending input is active");
    endpoint.sourceBindingId="native-source-2";endpoint.geometryRevision="geometry-2";endpoint.sourceAvailable=true;
    sender.Send(endpoint.source());
    wait([&]{return state().at("effectiveEnabled").get<bool>();},"pending explicit Enable recovers when the valid source returns");
    require(endpoint.activeStream!=beforeSource&&endpoint.ready,"recovery allocates a new stream in the same AXTP session");gesture(7);
    endpoint.geometryRevision="geometry-3";
    sender.Send(endpoint.source());
    wait([&]{return endpoint.activeStream==0&&state().at("lifecycleState")=="inactive";},"geometry revision alone performs confirmed cleanup");
    enabled(true);wait([&]{return state().at("effectiveEnabled").get<bool>();},"Enable can recover after a source resize without restarting the share");gesture(8);
    enabled(false);wait([&]{return state().at("lifecycleState")=="inactive";},"explicit Off closes the first context");
    endpoint.holdOpenResponse=true;enabled(true);wait([&]{return endpoint.heldOpenResponse.has_value();},"hold successful open response");
    ShowWindow(parent,SW_MINIMIZE);wait([&]{return host.Controls()->WindowState().minimized;},"pending open window actually minimizes");
    endpoint.rpc(*endpoint.heldOpenResponse);endpoint.heldOpenResponse.reset();endpoint.holdOpenResponse=false;
    wait([&]{return state().at("lifecycleState")=="active";},"open while minimized retains authorization");
    const auto secondStream=endpoint.activeStream,secondOpened=endpoint.nextStream;
    activate();wait([&]{return state().at("effectiveEnabled").get<bool>();},"minimized open becomes effective on restoration");gesture(5);
    require(endpoint.activeStream==secondStream&&endpoint.nextStream==secondOpened,"minimized open requires only one context");
    ShowWindow(parent,SW_MINIMIZE);wait([&]{return state().at("diagnosticReason")=="INPUT_WINDOW_INACTIVE";},"pause before explicit Off");
    enabled(false);wait([&]{return endpoint.activeStream==0&&state().at("lifecycleState")=="inactive";},"explicit Off during pause releases its context");
    activate();require(!state().at("controllerRequested").get<bool>()&&!state().at("effectiveEnabled").get<bool>(),"restoration cannot undo explicit Off");
    enabled(true);wait([&]{return state().at("effectiveEnabled").get<bool>();},"enable before queued native Escape");
    ShowWindow(parent,SW_MINIMIZE);wait([&]{return state().at("diagnosticReason")=="INPUT_WINDOW_INACTIVE";},"pause before queued explicit exit");
    SendMessageW(parent,WM_KEYDOWN,VK_ESCAPE,0);
    wait([&]{return endpoint.activeStream==0&&!state().at("controllerRequested").get<bool>();},"queued explicit Escape during pause stops the retained context");
    activate();require(!state().at("effectiveEnabled").get<bool>(),"restoration cannot undo explicit Escape");
    host.Stop();std::cout<<"Real R2 window pause/release/restore, retained stream, late open and Off regression passed\n";
}
