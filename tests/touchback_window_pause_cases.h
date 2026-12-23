#pragma once
// Real product host + local control RPC + WebRTC + independent R2 endpoint.
// UI consent uses real owned-window clicks; injected touches are fixture-only.
void CheckTouchbackWindowPause(bool channelLossOnly=false,bool monitorSwitchOnly=false,bool inputModeOnly=false){
    const auto previousDpi=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto com=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    require(SUCCEEDED(com)||com==RPC_E_CHANGED_MODE,"window pause fixture COM");
    struct DesktopOwner {DPI_AWARENESS_CONTEXT dpi;bool com;POINT cursor{};DesktopOwner(DPI_AWARENESS_CONTEXT d,bool c):dpi(d),com(c){GetCursorPos(&cursor);}~DesktopOwner(){SetCursorPos(cursor.x,cursor.y);SetThreadDpiAwarenessContext(dpi);if(com)CoUninitialize();}} desktop(previousDpi,SUCCEEDED(com));
    const auto dir=std::filesystem::temp_directory_path()/("nearcast-window-pause-"+control::NewControlUuid());
    auto wire=std::make_shared<webcast_fixture::Wire>();casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;
    options.syntheticOutput=true;options.visible=false;options.internalDebug=true;options.controlPort=0;options.installationEndpoint="window-pause-fixture";
    // These cases exercise touchback. Keep its consent entry point visible when idle.
    options.startupOverrides={{"enabledProtocols",Json::array({"webcast"})},{"topBarTrigger","always"},{"presentationAutoTouchback",false}};
    options.webcast.localFallback=false;options.webcast.stunServer="";options.webcast.local.bindAddress="127.0.0.1";options.webcast.local.port=0;options.webcast.local.dataDirectory=dir;
    options.webcastTransport=[wire]{return std::make_unique<webcast_fixture::FakeTransport>(wire);};
    std::string error;require(host.Start(std::move(options),error),"window pause product starts");
    Rpc rpc(host);
    rpc.Success("cast.setTouchbackMaster",{{"enabled",true},{"commandId","enable-master-for-window-test"}});
    wire->opened();wire->message(R"({"type":"created","roomId":"r","userId":"h","hostUserId":"h","pairCode":"1234","maxMembers":32})");host.Poll();
    wire->message(R"({"type":"joined","roomId":"r","hostUserId":"h","userId":"s"})");
    wire->message(R"({"type":"code_updated","roomId":"r","pairCode":"2345"})");host.Poll();
    webcast_fixture::Sender sender;typed_input_fixture::Server endpoint([&](const auto& bytes){sender.SendBinary(bytes);});bool sourceSent=false;endpoint.mouseSupported=inputModeOnly;
    auto incoming=[&](const std::string& type,const Json& payload){wire->message(Json{{"type",type},{"roomId","r"},{"userId","s"},{"hostUserId","h"},{"targetId","h"},{type=="offer"?"offer":"candidate",payload}}.dump());};
    incoming("offer",sender.Offer());
    auto pump=[&]{
        // The temporary foreground peer belongs to this fixture thread. Keep
        // its native input queue responsive while the product UI runs on its
        // own thread, including when Windows releases a captured Touch.
        MSG nativeMessage{};while(PeekMessageW(&nativeMessage,nullptr,0,0,PM_REMOVE)){TranslateMessage(&nativeMessage);DispatchMessageW(&nativeMessage);}
        std::deque<Json> candidates;std::deque<std::string> data;std::deque<std::vector<std::uint8_t>> binary;
        {std::lock_guard<std::mutex> lock(sender.mutex);candidates.swap(sender.candidates);data.swap(sender.data);binary.swap(sender.binary);}
        for(const auto& bytes:binary)endpoint.consume(bytes);
        for(const auto& candidate:candidates)incoming("ice-candidate",candidate);
        for(const auto& text:data){const auto j=Json::parse(text);if(j.value("action","")=="webrtc-signal")sender.Apply(j["data"]["type"],j["data"]["payload"]);else endpoint.product(j);}
        if(sender.Open()&&!sourceSent){sender.Send(endpoint.sourceInfo());sender.Send(endpoint.source());sourceSent=true;}
        require(host.Poll(),"window pause owner polls");
        while(!wire->sent.empty()){
            auto j=std::move(wire->sent.front());wire->sent.pop_front();
            if(j["type"]=="answer")sender.Apply("answer",j["answer"]);
            else if(j["type"]=="ice-candidate")sender.Apply("ice-candidate",j["candidate"]);
            else if(j["type"]=="refresh_code")wire->message(R"({"type":"code_updated","roomId":"r","pairCode":"3456"})");
            else if(j["type"]=="ping")wire->message(Json{{"type","pong"},{"ts",j["ts"]}}.dump());
        }
    };
    auto wait=[&](auto condition,const char* message){const auto until=GetTickCount64()+15000;while(GetTickCount64()<until){pump();if(condition())return;Sleep(5);}throw std::runtime_error(message);};
    wait([&]{return sender.Open();},"actual WebRTC input channel opens");
    sender.AddMedia();sender.Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",sender.Offer()}}}});
    wait([&]{return endpoint.ready&&!endpoint.target.is_null()&&!host.Runtime()->Snapshot().presentedSessions.empty();},"R2 handshake and actual media bind the target");
    auto state=[&]{const auto s=rpc.Snapshot();require(s.at("touchback").size()==1,"one window pause target");return s.at("touchback").at(0);};
    const auto target=state().at("target");
    // Pause/resize tests exercise native Touch explicitly. The input-mode
    // case below verifies that a new product target instead defaults to Mouse.
    if(!inputModeOnly)rpc.Success("cast.setInputMode",{{"target",target},{"inputMode","native"},{"commandId",control::NewControlUuid()}});
    auto enabled=[&](bool value){
        if(value)wait([&]{const auto s=state();return s.at("lifecycleState")!="closing"&&s.at("lifecycleState")!="opening";},"previous input transition completes before a new explicit Enable");
        return rpc.Success("cast.setTouchbackEnabled",{{"target",target},{"enabled",value},{"commandId",control::NewControlUuid()}});
    };
    const HWND parent=GetParent(reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle()));
    const auto bounds=nearcast::test::PresentationFixtureBounds(parent,1440,900);
    SetWindowPos(parent,HWND_TOP,bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top,SWP_NOACTIVATE);
    auto clickOwned=[&](HWND owner,POINT point){require(GetAncestor(WindowFromPoint(point),GA_ROOTOWNER)==owner,"input point belongs only to the fixture");require(SetCursorPos(point.x,point.y)!=FALSE,"owned pointer position");INPUT input[2]{};input[0].type=input[1].type=INPUT_MOUSE;input[0].mi.dwFlags=MOUSEEVENTF_LEFTDOWN;input[1].mi.dwFlags=MOUSEEVENTF_LEFTUP;require(SendInput(2,input,sizeof(INPUT))==2,"owned UI click");};
    auto click=[&](POINT point){clickOwned(parent,point);};
    auto activate=[&]{require(host.Controls()->RaiseWindow(),"raise owned input window");if(GetAncestor(GetForegroundWindow(),GA_ROOT)!=parent){const auto d=GetDpiForWindow(parent)/96.0;POINT p{LONG(400*d),LONG(28*d)};ClientToScreen(parent,&p);click(p);}wait([&]{return GetAncestor(GetForegroundWindow(),GA_ROOT)==parent;},"owned window is actually foreground");SendMessageW(parent,WM_TIMER,1,0);Sleep(100);SendMessageW(parent,WM_TIMER,1,0);};
    activate();
    Microsoft::WRL::ComPtr<IUIAutomation> automation;require(SUCCEEDED(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&automation))),"real UI Automation client");
    RECT inputBounds{};
    require(GetClientRect(parent,&inputBounds)!=FALSE,"read the owned client area for input");
    const auto controlLabel=ui::ReceiverText(host.Controls()->Language(),"controlToggle");
    const auto labelLength=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,controlLabel.c_str(),-1,nullptr,0);
    require(labelLength>0,"measure the localized control button name");
    std::wstring controlName(labelLength,L'\0');
    require(MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,controlLabel.c_str(),-1,controlName.data(),labelLength)==labelLength,
        "convert the localized control button name");
    const auto clickSourceControl=[&]{
        Microsoft::WRL::ComPtr<IUIAutomationElement> root;
        automation->ElementFromHandle(nearcast::test::PresentationControlsWindow(parent),&root);if(!root)return false;
        VARIANT match{};match.vt=VT_BSTR;match.bstrVal=SysAllocString(controlName.c_str());
        Microsoft::WRL::ComPtr<IUIAutomationCondition> condition;
        const auto hr=automation->CreatePropertyCondition(UIA_NamePropertyId,match,&condition);VariantClear(&match);if(FAILED(hr))return false;
        Microsoft::WRL::ComPtr<IUIAutomationElementArray> elements;if(FAILED(root->FindAll(TreeScope_Descendants,condition.Get(),&elements)))return false;
        int count=0;elements->get_Length(&count);
        for(int i=0;i<count;++i){
            Microsoft::WRL::ComPtr<IUIAutomationElement> element;
            if(FAILED(elements->GetElement(i,&element))||!element)continue;
            CONTROLTYPEID type=0;element->get_CurrentControlType(&type);if(type!=UIA_ButtonControlTypeId)continue;
            BOOL available=FALSE;element->get_CurrentIsEnabled(&available);if(!available)continue;
            POINT point{};BOOL clickable=FALSE;
            if(FAILED(element->GetClickablePoint(&point,&clickable))||!clickable)continue;
            require(GetAncestor(WindowFromPoint(point),GA_ROOTOWNER)==parent,"accessible action belongs only to the fixture");
            Microsoft::WRL::ComPtr<IUIAutomationInvokePattern> invoke;
            if(SUCCEEDED(element->GetCurrentPatternAs(UIA_InvokePatternId,IID_PPV_ARGS(&invoke)))&&invoke)return SUCCEEDED(invoke->Invoke());
            click(point);return true;
        }
        return false;
    };
    // Reveal the bound source's toolbar. These cases test the input session
    // after local consent, independent of the debug panel's scroll position.
    ULONGLONG nextConsentClick=0;
    unsigned revealPulse=0;
    wait([&]{
        if(state().at("controllerRequested").get<bool>())return true;
        const auto now=GetTickCount64();
        if(now>=nextConsentClick){
            SendMessageW(parent,WM_MOUSEMOVE,0,MAKELPARAM(inputBounds.right/2+(++revealPulse%7),inputBounds.bottom/2));
            if(clickSourceControl())nextConsentClick=now+500;
        }
        return false;
    },"local user consent reaches the product owner");
    try{wait([&]{const auto s=state();return s.at("controllerRequested").get<bool>()&&s.at("lifecycleState")=="active";},"actual R2 input context opens after local consent");}
    catch(...){std::cerr<<"consent state="<<state().dump()<<'\n';throw;}
    activate();
    wait([&]{return state().at("effectiveEnabled").get<bool>();},"foreground R2 input context becomes effective");
    Sleep(30);pump();
    const auto stream=endpoint.activeStream,opened=endpoint.nextStream;
    require(stream!=0,"nonzero real stream");
    if(channelLossOnly){
        endpoint.sourceAvailable=false;endpoint.sourceDisabledReason="CAPTURE_UNAVAILABLE";sender.Send(endpoint.source());
        wait([&]{return endpoint.activeStream==0&&!state().at("effectiveEnabled").get<bool>();},"recovery waits without a native owner");
        require(state().at("controllerRequested").get<bool>(),"waiting recovery retains intent before channel loss");
        std::cerr<<"resize-case: close input channel in isolated owner\n";
        gst_webrtc_data_channel_close(sender.channel);
        wait([&]{return !sender.Open()&&!state().at("controllerRequested").get<bool>();},"channel loss cancels retained recovery even after close reset the attempt flag");
        const auto video=host.WebCast()->Snapshot().videoBuffers;wait([&]{return host.WebCast()->Snapshot().videoBuffers>video+3;},"input-channel loss leaves video running");
        host.Stop();return;
    }
    require(InitializeTouchInjection(10,TOUCH_FEEDBACK_NONE)!=FALSE,"owned native Touch injection fixture");
    POINT touch{inputBounds.right/2,inputBounds.bottom/2};
    require(ClientToScreen(parent,&touch)!=FALSE,"map the owned Touch point to the desktop");
    NativeTouchInjector touchDevice;
    auto inject=[&](UINT32 id,DWORD flags){require(GetAncestor(WindowFromPoint(touch),GA_ROOT)==parent,"Touch point remains inside owned window");POINTER_TOUCH_INFO info{};info.pointerInfo.pointerType=PT_TOUCH;info.pointerInfo.pointerId=id;info.pointerInfo.ptPixelLocation=touch;info.pointerInfo.pointerFlags=flags;LARGE_INTEGER now{};require(QueryPerformanceCounter(&now)!=FALSE,"fixture current Touch timestamp");info.pointerInfo.PerformanceCount=now.QuadPart;touchDevice.Send({info});};
    if(inputModeOnly){
        auto mode=[&]{return rpc.Success("cast.getInputMode",{{"target",target}});};
        auto select=[&](const char* value){return rpc.Success("cast.setInputMode",{{"target",target},{"inputMode",value},{"commandId",control::NewControlUuid()}});};
        require(rpc.Success("cast.getControlCapabilities",Json::object()).at("touchback").value("selectionHoldMs",0)==1000,
            "debugger receives the selection hold duration through the control endpoint");
        require(mode().at("inputMode")=="touch-to-mouse"&&state().at("acceptedInputTypes")==Json::array({"mouse"})&&
            endpoint.openedTypes.front()==Json::array({"mouse"}),"new product target defaults to gestures and opens Mouse-only over actual R2");
        const auto defaultBegin=endpoint.samples.size();
        Sleep(20);inject(1,POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);pump();Sleep(50);inject(1,POINTER_FLAG_UP);
        wait([&]{return endpoint.samples.size()>=defaultBegin+2;},"default gesture tap reaches peer as a Mouse click");
        for(auto i=defaultBegin;i<endpoint.samples.size();++i)require(endpoint.samples[i].inputType==axent::input::Type::Mouse,"default gesture never sends native Touch");
        select("native");wait([&]{return state().at("effectiveEnabled").get<bool>()&&endpoint.activeStream!=stream;},"explicit native choice reopens the default gesture stream");
        const auto nativeStream=endpoint.activeStream;
        Sleep(20);inject(1,POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
        wait([&]{return endpoint.contacts.size()==1;},"hold native Touch before mode switch");
        const auto buffers=host.WebCast()->Snapshot().videoBuffers;
        select("touch-to-mouse");
        wait([&]{return state().at("effectiveEnabled").get<bool>()&&endpoint.activeStream!=nativeStream;},"mode switch reopens Mouse-only without another enable");
        require(endpoint.contacts.empty()&&endpoint.openedTypes.back()==Json::array({"mouse"})&&state().at("acceptedInputTypes")==Json::array({"mouse"}),"switch releases Touch and negotiates only Mouse");
        require(mode().at("inputMode")=="touch-to-mouse"&&state().at("receiverOptIn").get<bool>()&&state().at("controllerRequested").get<bool>(),"mode selection and both gates remain observed");
        inject(1,POINTER_FLAG_UP);
        const auto begin=endpoint.samples.size();
        Sleep(20);inject(2,POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
        const auto until=GetTickCount64()+100;while(GetTickCount64()<until){pump();Sleep(5);}
        inject(2,POINTER_FLAG_UP);
        wait([&]{return endpoint.samples.size()>=begin+2;},"physical Touch reaches peer as Mouse click");
        for(auto i=begin;i<endpoint.samples.size();++i)require(endpoint.samples[i].inputType==axent::input::Type::Mouse,"conversion never leaks raw Touch");
        require(endpoint.mouseButtons==0,"converted tap ends released");
        const auto holdBegin=endpoint.samples.size();
        Sleep(20);inject(3,POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
        const auto heldUntil=GetTickCount64()+1700;while(GetTickCount64()<heldUntil){pump();Sleep(5);}
        require(endpoint.samples.size()==holdBegin+1&&endpoint.samples.back().inputType==axent::input::Type::Mouse&&
            endpoint.samples.back().mouse.kind==axent::input::MouseKind::Buttons&&endpoint.mouseButtons==1,
            "stationary hold sends one left press to the peer and keeps it held");
        touch.x+=40;inject(3,POINTER_FLAG_UPDATE|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
        wait([&]{return endpoint.samples.size()>holdBegin+1&&endpoint.samples.back().mouse.kind==axent::input::MouseKind::Move&&endpoint.mouseButtons==1;},
            "moving after the selection hold drags with the already pressed left button");
        auto gestures=mode().at("gestureSettings");require(gestures.at("scrollSpeed")==1&&gestures.at("rightClick")=="two-finger-tap"&&gestures.at("scrollDirection")=="reverse",
            "default gestures use 1x reversed scrolling and two-finger right click");
        const auto settingsStream=endpoint.activeStream;gestures["scrollSpeed"]=2;
        auto legacyGestures=gestures;legacyGestures["rightClick"]="both";legacyGestures["rightHoldMs"]=1100;
        rpc.Success("cast.setInputMode",{{"target",target},{"gestureSettings",legacyGestures},{"commandId",control::NewControlUuid()}});
        wait([&]{return endpoint.mouseButtons==0;},"applying settings releases existing synthetic drag");
        require(endpoint.activeStream==settingsStream&&state().at("effectiveEnabled").get<bool>()&&mode().at("gestureSettings")==gestures,"settings update retains stream, both gates and observed configuration");
        inject(3,POINTER_FLAG_UP);touch.x-=40;
        Sleep(20);inject(5,POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
        wait([&]{return endpoint.mouseButtons==1;},"new stationary hold presses left after old finger releases");
        const auto mouseStream=endpoint.activeStream;select("native");
        wait([&]{return state().at("effectiveEnabled").get<bool>()&&endpoint.activeStream!=mouseStream;},"switch back restores native without enable");
        require(endpoint.mouseButtons==0&&endpoint.openedTypes.back()==Json::array({"touch","mouse"}),"switch back releases drag and restores native types");
        inject(5,POINTER_FLAG_UP);
        Sleep(20);inject(4,POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);wait([&]{return endpoint.contacts.size()==1;},"native Touch restored");
        inject(4,POINTER_FLAG_UP);wait([&]{return endpoint.contacts.empty();},"native contact releases after mode roundtrip");
        wait([&]{return host.WebCast()->Snapshot().videoBuffers>buffers+3;},"mode switch leaves media running");
        enabled(false);wait([&]{return endpoint.activeStream==0;},"final mode fixture cleanup");
        select("touch-to-mouse");require(!state().at("controllerRequested").get<bool>()&&endpoint.activeStream==0,"changing mode while Off never enables input");
        require(mode().at("inputMode")=="touch-to-mouse","Off mode is observable without active stream");
        endpoint.mouseSupported=false;sender.Send(endpoint.source());select("native");enabled(true);
        wait([&]{return state().at("effectiveEnabled").get<bool>();},"Touch-only source still opens native mode");
        select("touch-to-mouse");
        wait([&]{return state().at("diagnosticReason")=="INPUT_MODE_UNSUPPORTED";},"Touch-only source rejects conversion explicitly");
        require(state().at("controllerRequested").get<bool>()&&state().at("receiverOptIn").get<bool>()&&!state().at("effectiveEnabled").get<bool>(),"unsupported conversion retains intent without pretending active");
        select("native");wait([&]{return state().at("effectiveEnabled").get<bool>();},"choosing supported native mode recovers a failed conversion");
        enabled(false);wait([&]{return endpoint.activeStream==0;},"unsupported mode fixture final cleanup");
        host.Stop();return;
    }
    if(monitorSwitchOnly){
        const auto initialTarget=state().at("target");
        for(unsigned monitor=0;monitor<2;++monitor){
            const auto previousStream=endpoint.activeStream;
            const auto previousVideoGeneration=host.Runtime()->CaptureControlSnapshot().sessions.front().model.videoTrackGeneration;
            const auto buffers=host.WebCast()->Snapshot().videoBuffers;
            Sleep(20);inject(1,POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
            wait([&]{return endpoint.contacts.size()==1;},"hold Touch before stopping screen sharing");
            // TX stopStream replaces its video sender with null, without an SDP
            // stop or closing the paired connection. Its source becomes absent.
            sender.SetVideoActive(false);endpoint.sourceAvailable=false;endpoint.sourceDisabledReason="CAPTURE_UNAVAILABLE";sender.Send(endpoint.source());
            wait([&]{return endpoint.activeStream==0&&!state().at("effectiveEnabled").get<bool>();},"stopping sharing releases the old native context");
            require(endpoint.contacts.empty()&&state().at("controllerRequested").get<bool>()&&state().at("receiverOptIn").get<bool>(),"stopping capture preserves enabled intent after releasing all contacts");
            inject(1,POINTER_FLAG_UP);
            const auto stoppedOpens=endpoint.nextStream;
            const auto stoppedUntil=GetTickCount64()+1500;while(GetTickCount64()<stoppedUntil){pump();Sleep(5);}
            require(endpoint.nextStream==stoppedOpens&&!state().at("effectiveEnabled").get<bool>(),"absent capture never opens or accepts another input stream");
            endpoint.sourceBindingId=monitor?"primary-screen-return":"secondary-screen";endpoint.geometryRevision=monitor?"primary-geometry-return":"secondary-geometry";
            sender.SetVideoSize(monitor?160:320,monitor?90:200);sender.SetVideoActive(true);endpoint.sourceAvailable=true;sender.Send(endpoint.source());
            sender.Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",sender.Offer()}}}});
            wait([&]{const auto snapshot=host.Runtime()->CaptureControlSnapshot();const auto current=rpc.Snapshot();return !snapshot.sessions.empty()&&snapshot.sessions.front().model.videoTrackGeneration>previousVideoGeneration&&!current.at("touchback").empty()&&current.at("touchback").front().at("effectiveEnabled").get<bool>()&&endpoint.activeStream!=previousStream;},"monitor replacement and actual video-format rebuild retain enabled touchback");
            require(state().at("target").at("sessionId")==initialTarget.at("sessionId")&&state().at("target").at("sessionGeneration")==initialTarget.at("sessionGeneration"),"switching monitors retains the authenticated media session");
            require(state().at("controllerRequested").get<bool>()&&state().at("receiverOptIn").get<bool>()&&sender.Open(),"monitor replacement preserves both gates and input transport");
            wait([&]{return host.WebCast()->Snapshot().videoBuffers>buffers+5;},"new monitor video keeps arriving");
            Sleep(20);inject(1,POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);wait([&]{return endpoint.contacts.size()==1;},"fresh Touch after monitor replacement");
            inject(1,POINTER_FLAG_UP);wait([&]{return endpoint.contacts.empty();},"new monitor has no stuck contact");
        }
        sender.SetVideoActive(false);endpoint.sourceAvailable=false;sender.Send(endpoint.source());
        wait([&]{return endpoint.activeStream==0;},"stop once more before canceling retained intent");
        enabled(false);const auto canceledOpens=endpoint.nextStream;
        sender.SetVideoActive(true);endpoint.sourceAvailable=true;endpoint.sourceBindingId="after-explicit-off";sender.Send(endpoint.source());
        const auto afterOffBuffers=host.WebCast()->Snapshot().videoBuffers;
        wait([&]{return host.WebCast()->Snapshot().videoBuffers>afterOffBuffers+5;},"video resumes after explicit Off");
        require(!state().at("controllerRequested").get<bool>()&&endpoint.nextStream==canceledOpens&&endpoint.activeStream==0,"reselecting a screen must not undo explicit Off while stopped");
        enabled(false);wait([&]{return endpoint.activeStream==0;},"monitor fixture confirms final cleanup");host.Stop();return;
    }
    Sleep(20);inject(1,POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
    wait([&]{return endpoint.contacts.size()==1;},"native Down traverses the actual R2 stream");
    MONITORINFO monitor{sizeof(monitor)};
    require(GetMonitorInfoW(MonitorFromWindow(parent,MONITOR_DEFAULTTONEAREST),&monitor),"owned foreground peer monitor");
    const auto& workArea=monitor.rcWork;
    constexpr int peerWidth=360,peerHeight=240;
    HWND peer=CreateWindowExW(0,L"STATIC",L"Owned pause peer",WS_OVERLAPPEDWINDOW,
        workArea.right-peerWidth-16,workArea.top+16,peerWidth,peerHeight,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    require(peer!=nullptr,"owned foreground peer");struct PeerOwner {HWND hwnd;~PeerOwner(){DestroyWindow(hwnd);}} peerOwner{peer};
    ShowWindow(peer,SW_SHOW);SetForegroundWindow(peer);
    if(GetAncestor(GetForegroundWindow(),GA_ROOT)!=peer){
        require(SetWindowPos(peer,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE)!=FALSE,"foreground peer is reachable");
        POINT peerPoint{24,24};
        require(ClientToScreen(peer,&peerPoint)!=FALSE,"foreground peer coordinates");
        clickOwned(peer,peerPoint);
    }
    wait([&]{return GetAncestor(GetForegroundWindow(),GA_ROOT)==peer;},"owned foreground peer actually takes focus");
    wait([&]{return state().at("diagnosticReason")=="INPUT_WINDOW_INACTIVE";},"background window reports pause without revoking either gate");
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
    const auto smaller=nearcast::test::PresentationFixtureBounds(parent,1000,700);
    SetWindowPos(parent,nullptr,smaller.left,smaller.top,smaller.right-smaller.left,smaller.bottom-smaller.top,SWP_NOZORDER|SWP_NOACTIVATE);
    wait([&]{return state().at("effectiveEnabled").get<bool>();},"ordinary smaller window preserves control");
    require(endpoint.activeStream==stream&&endpoint.nextStream==opened,"ordinary resize retains the input context");
    SetWindowPos(parent,nullptr,bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top,SWP_NOZORDER|SWP_NOACTIVATE);
    wait([&]{return state().at("effectiveEnabled").get<bool>();},"restoring ordinary window size needs no enable");gesture(6);
    // A legitimate source change is not a malformed AXTP session. Cleanup and
    // explicit Enable must work on the same DC/media peer using the latest source.
    const auto beforeSource=endpoint.activeStream;
    std::cerr<<"resize-case: held source invalidation\n";
    Sleep(20);inject(7,POINTER_FLAG_DOWN|POINTER_FLAG_INRANGE|POINTER_FLAG_INCONTACT);
    wait([&]{return endpoint.contacts.size()==1;},"held contact before source invalidation");
    endpoint.sourceAvailable=false;sender.Send(endpoint.source());
    wait([&]{return endpoint.activeStream==0&&!state().at("effectiveEnabled").get<bool>();},"source invalidation confirms release without destroying control DC");
    require(endpoint.contacts.empty()&&endpoint.ready&&state().at("receiverOptIn").get<bool>(),"old contacts release while local consent and session remain");
    inject(7,POINTER_FLAG_UP);
    require(state().at("controllerRequested").get<bool>(),"temporary source loss preserves the user's enabled intent");
    wait([&]{const auto s=state();return s.at("controllerRequested").get<bool>()&&!s.at("effectiveEnabled").get<bool>()&&s.at("diagnosticReason")=="NATIVE_GEOMETRY_UNAVAILABLE";},"Enable reports unsupported geometry rather than pretending input is active");
    endpoint.sourceBindingId="native-source-2";endpoint.geometryRevision="geometry-2";endpoint.sourceAvailable=true;
    sender.Send(endpoint.source());
    wait([&]{return state().at("effectiveEnabled").get<bool>();},"pending explicit Enable recovers when the valid source returns");
    require(endpoint.activeStream!=beforeSource&&endpoint.ready,"recovery allocates a new stream in the same AXTP session");gesture(7);
    endpoint.geometryRevision="geometry-3";
    sender.Send(endpoint.source());
    const auto beforeResize=endpoint.activeStream;
    wait([&]{return endpoint.activeStream!=beforeResize&&state().at("effectiveEnabled").get<bool>();},"source resize automatically reopens after confirmed cleanup without another Enable");gesture(8);
    enabled(false);wait([&]{return endpoint.activeStream==0;},"close before pending-open resize");
    endpoint.holdOpenResponse=true;enabled(true);wait([&]{return endpoint.heldOpenResponse.has_value();},"prepare can be pending during source resize");
    const auto stalePrepareStream=endpoint.activeStream;
    std::cerr<<"resize-case: late successful prepare\n";
    endpoint.geometryRevision="geometry-late";sender.Send(endpoint.source());
    wait([&]{return state().at("diagnosticReason")=="INPUT_SOURCE_CHANGED";},"retire the pending source before its prepare returns");
    endpoint.holdOpenResponse=false;endpoint.rpc(*endpoint.heldOpenResponse);endpoint.heldOpenResponse.reset();
    wait([&]{return endpoint.activeStream!=stalePrepareStream&&state().at("effectiveEnabled").get<bool>();},"late successful prepare is released before a fresh source automatically opens");gesture(9);
    enabled(false);wait([&]{return endpoint.activeStream==0;},"close before rejected pending prepare");
    endpoint.holdOpenResponse=true;enabled(true);wait([&]{return endpoint.heldOpenResponse.has_value();},"hold a prepare that the source change will reject");
    std::cerr<<"resize-case: late rejected prepare\n";
    endpoint.geometryRevision="geometry-rejected-prepare";sender.Send(endpoint.source());
    wait([&]{return state().at("diagnosticReason")=="INPUT_SOURCE_CHANGED";},"observe replacement before rejected prepare completes");
    // The endpoint confirms that the unpublished prepare owns no native state.
    endpoint.activeStream=0;endpoint.contacts.clear();auto rejected=*endpoint.heldOpenResponse;
    rejected["d"]["status"]={{"ok",false},{"code",15}};rejected["d"].erase("result");
    endpoint.holdOpenResponse=false;endpoint.heldOpenResponse.reset();endpoint.rpc(rejected);
    wait([&]{return endpoint.activeStream!=0&&state().at("effectiveEnabled").get<bool>();},"a retired prepare rejection preserves intent until a fresh source opens");gesture(1);
    endpoint.sourceAvailable=false;sender.Send(endpoint.source());
    wait([&]{return endpoint.activeStream==0&&!state().at("effectiveEnabled").get<bool>();},"temporary pause closes before later permission withdrawal");
    require(state().at("controllerRequested").get<bool>(),"recovery remains requested while the source is temporarily unavailable");
    endpoint.sourceDisabledReason="LOCAL_INPUT_DISABLED";sender.Send(endpoint.source());
    std::cerr<<"resize-case: queued permission withdrawal\n";
    const auto revokedOpens=endpoint.nextStream;endpoint.sourceAvailable=true;endpoint.sourceDisabledReason="NATIVE_GEOMETRY_UNAVAILABLE";sender.Send(endpoint.source());
    wait([&]{return !state().at("controllerRequested").get<bool>();},"back-to-back denial and restoration cannot hide permission withdrawal during closed recovery");
    const auto revokedVideo=host.WebCast()->Snapshot().videoBuffers;wait([&]{return host.WebCast()->Snapshot().videoBuffers>revokedVideo+3;},"media continues after permission withdrawal");
    require(endpoint.activeStream==0&&endpoint.nextStream==revokedOpens&&!state().at("controllerRequested").get<bool>(),"restored sender permission cannot revive a revoked request");
    enabled(true);wait([&]{return state().at("effectiveEnabled").get<bool>();},"explicit Enable can authorize a fresh request after revocation");
    endpoint.sourceAvailable=false;sender.Send(endpoint.source());
    wait([&]{return endpoint.activeStream==0&&!state().at("effectiveEnabled").get<bool>();},"pause before explicit cancellation");
    enabled(false);const auto canceledOpens=endpoint.nextStream;
    std::cerr<<"resize-case: explicit Off during recovery\n";
    endpoint.sourceAvailable=true;endpoint.geometryRevision="geometry-4";sender.Send(endpoint.source());
    const auto waitingVideo=host.WebCast()->Snapshot().videoBuffers;wait([&]{return host.WebCast()->Snapshot().videoBuffers>waitingVideo+3;},"media continues while source recovers after Off");
    require(!state().at("controllerRequested").get<bool>()&&endpoint.activeStream==0&&endpoint.nextStream==canceledOpens,"source recovery cannot undo explicit Off");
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
    std::cerr<<"resize-case: stop host\n";host.Stop();std::cout<<"Real R2 window pause/release/restore, retained stream, late open and Off regression passed\n";
}
