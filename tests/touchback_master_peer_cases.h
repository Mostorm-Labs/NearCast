#pragma once
// Actual WebRTC and an independent framed input endpoint. Fullscreen opens
// only the fixture-owned window. All modes use private in-process signaling.
enum class TouchbackPeerCase { Master, Presentation, FrameRate, AutoControl, Swap, ChannelFirst, Superseded, Disconnected };

// Hold only compositor output, leaving admission, decoding and both data
// channels live. The hook is installed in this isolated test process after
// the first peer case has initialized the production GStreamer runtime.
struct AutoControlTracer { GstTracer parent; };
struct AutoControlTracerClass { GstTracerClass parent; };
G_DEFINE_TYPE(AutoControlTracer, auto_control_tracer, GST_TYPE_TRACER)
std::atomic<bool> holdComposite{false};
std::atomic<unsigned> droppedComposites{0};
void interceptCompositor(GstTracer*,guint64,GstElement* element){
    auto* factory=gst_element_get_factory(element);
    if(!factory||std::string(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)))!="d3d11compositor")return;
    auto* pad=gst_element_get_static_pad(element,"src");
    if(!pad)return;
    gst_pad_add_probe(pad,GST_PAD_PROBE_TYPE_BUFFER,[](GstPad*,GstPadProbeInfo*,gpointer){
        if(!holdComposite.load())return GST_PAD_PROBE_REMOVE;
        ++droppedComposites;
        return GST_PAD_PROBE_DROP;
    },nullptr,nullptr);
    gst_object_unref(pad);
}
void auto_control_tracer_class_init(AutoControlTracerClass*){}
void auto_control_tracer_init(AutoControlTracer* tracer){
    gst_tracing_register_hook(GST_TRACER(tracer),"element-new",G_CALLBACK(interceptCompositor));
}

void CheckTouchbackMasterPeer(TouchbackPeerCase test=TouchbackPeerCase::Master){
    const auto dir=std::filesystem::temp_directory_path()/("nearcast-master-peer-"+control::NewControlUuid());
    auto wire=std::make_shared<webcast_fixture::Wire>();casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;
    options.syntheticOutput=true;options.visible=false;options.controlPort=0;options.installationEndpoint="master-peer-fixture";
    options.startupOverrides={{"enabledProtocols",Json::array({"webcast"})}};
    if(test==TouchbackPeerCase::FrameRate)options.startupOverrides["startupWindowMode"]="windowed";
    const bool channelFirst=test==TouchbackPeerCase::ChannelFirst||test==TouchbackPeerCase::Superseded||test==TouchbackPeerCase::Disconnected;
    const bool automatic=test==TouchbackPeerCase::AutoControl||test==TouchbackPeerCase::Swap||channelFirst;
    holdComposite=channelFirst;droppedComposites=0;
    if(test==TouchbackPeerCase::Presentation||automatic){
        const unsigned capacity=test==TouchbackPeerCase::ChannelFirst?1:2;
        options.startupOverrides={{"enabledProtocols",Json::array({"webcast","hid"})},{"capacity",capacity},
            {"layoutMode","grid"},{"contentAdaptation","fixed"},{"presentationAutoEnter",!automatic},{"presentationMode","automatic"},
            {"presentationAutoTouchback",automatic}};
        auto hid=sources::DefaultUnifiedHidReceiverOptions(true);hid.eligibleAdapter="fixture";options.hid=hid;
    }
    options.webcast.localFallback=false;options.webcast.stunServer="";options.webcast.local.bindAddress="127.0.0.1";options.webcast.local.port=0;options.webcast.local.dataDirectory=dir;
    options.webcastTransport=[wire]{return std::make_unique<webcast_fixture::FakeTransport>(wire);};
    std::string error;require(host.Start(std::move(options),error),"hidden master peer product starts");
    Rpc rpc(host);
    if(automatic)rpc.Success("cast.setTouchbackMaster",{{"enabled",true},{"commandId","automatic-master"}});
    if(automatic){
        const auto settings=rpc.Snapshot().at("presentationSettings");
        require(settings.at("applied").at("layoutMode")=="presentation"&&settings.at("applied").at("presentationAutoEnter")==true&&
            settings.at("applied").at("presentationMode")=="manual"&&settings.at("configured").at("layoutMode")=="grid"&&
            settings.at("configured").at("presentationAutoEnter")==false&&settings.at("configured").at("presentationMode")=="automatic",
            "master and automatic control enforce presentation without rewriting the original settings");
        for(const auto& [name,value]:Json::object_t{{"layoutMode","grid"},{"presentationAutoEnter",false},{"presentationMode","automatic"}}){
            auto change=rpc.Params();change["patch"]={{name,value}};change["persist"]=false;
            change["expectedSettingsRevision"]=settings.at("settingsRevision");
            require(!rpc.Call("cast.setPresentationSettings",change).at("status").at("ok").get<bool>(),"locked WS fields reject changes");
        }
    }
    wire->opened();wire->message(R"({"type":"created","roomId":"r","userId":"h","hostUserId":"h","pairCode":"1234","maxMembers":32})");host.Poll();
    wire->message(R"({"type":"joined","roomId":"r","hostUserId":"h","userId":"s"})");
    wire->message(R"({"type":"code_updated","roomId":"r","pairCode":"2345"})");host.Poll();
    webcast_fixture::Sender sender;typed_input_fixture::Server endpoint([&](const auto& bytes){sender.SendBinary(bytes);});bool sourceSent=false;endpoint.mouseSupported=true;
    std::unique_ptr<webcast_fixture::Sender> second;
    if(test==TouchbackPeerCase::Swap)endpoint.sourceAvailable=false;
    typed_input_fixture::Server other([&](const auto& bytes){second->SendBinary(bytes);});
    bool otherSent=false;
    auto incoming=[&](const std::string& type,const Json& payload,const char* id="s"){wire->message(Json{{"type",type},{"roomId","r"},{"userId",id},{"hostUserId","h"},{"targetId","h"},{type=="offer"?"offer":"candidate",payload}}.dump());};
    incoming("offer",sender.Offer());
    auto drive=[&](auto& peer,auto& server,const char* id,bool& sent){
        std::deque<Json> candidates;std::deque<std::string> data;std::deque<std::vector<std::uint8_t>> binary;
        {std::lock_guard<std::mutex> lock(peer.mutex);candidates.swap(peer.candidates);data.swap(peer.data);binary.swap(peer.binary);}
        for(const auto& bytes:binary)server.consume(bytes);
        for(const auto& candidate:candidates)incoming("ice-candidate",candidate,id);
        for(const auto& text:data){const auto j=Json::parse(text);if(j.value("action","")=="webrtc-signal")peer.Apply(j["data"]["type"],j["data"]["payload"]);else server.product(j);}
        if(peer.Open()&&!sent&&test!=TouchbackPeerCase::AutoControl){
            auto info=server.sourceInfo(),source=server.source();
            info["data"]["senderUserId"]=source["data"]["senderUserId"]=id;
            peer.Send(info);peer.Send(source);sent=true;
        }
    };
    auto pump=[&]{
        drive(sender,endpoint,"s",sourceSent);
        if(second)drive(*second,other,"t",otherSent);
        require(host.Poll(),"hidden master peer polls");
        while(!wire->sent.empty()){
            auto j=std::move(wire->sent.front());wire->sent.pop_front();
            auto& peer=second&&j.value("targetId","")=="t"?*second:sender;
            if(j["type"]=="answer")peer.Apply("answer",j["answer"]);
            else if(j["type"]=="ice-candidate")peer.Apply("ice-candidate",j["candidate"]);
            else if(j["type"]=="refresh_code")wire->message(R"({"type":"code_updated","roomId":"r","pairCode":"3456"})");
            else if(j["type"]=="ping")wire->message(Json{{"type","pong"},{"ts",j["ts"]}}.dump());
        }
    };
    auto wait=[&](auto condition,const char* message){const auto until=GetTickCount64()+15000;while(GetTickCount64()<until){pump();if(condition())return;Sleep(5);}throw std::runtime_error(message);};
    wait([&]{return sender.Open();},"real WebRTC control channel opens");
    sender.AddMedia();sender.Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",sender.Offer()}}}});
    wait([&]{return (test==TouchbackPeerCase::AutoControl||(endpoint.ready&&!endpoint.target.is_null()))&&!host.Runtime()->Snapshot().presentedSessions.empty();},"media and typed handshake bind exact target");
    const auto state=[&]{const auto s=rpc.Snapshot();require(s.at("touchback").size()==1,"one master peer route");return s.at("touchback").at(0);};
    if(test==TouchbackPeerCase::Swap){
        // Native TX advertises an available binding only after it receives
        // the target. The text and binary channels can arrive in either order.
        endpoint.sourceAvailable=true;sender.Send(endpoint.source());
        wait([&]{return endpoint.activeStream&&state().at("lifecycleState")=="active";},"first sender is controlled");
        const auto first=host.Runtime()->Snapshot().primarySession;
        const auto stream=endpoint.activeStream;
        second=std::make_unique<webcast_fixture::Sender>();other.mouseSupported=true;
        wire->message(R"({"type":"joined","roomId":"r","hostUserId":"h","userId":"t"})");
        wire->message(R"({"type":"code_updated","roomId":"r","pairCode":"4567"})");host.Poll();
        incoming("offer",second->Offer(),"t");
        wait([&]{return second->Open();},"second real WebRTC channel opens");
        second->AddMedia();second->Send({{"action","webrtc-signal"},{"data",{{"type","offer"},{"payload",second->Offer()}}}});
        wait([&]{return other.ready&&!other.target.is_null()&&host.Runtime()->Snapshot().presentedSessions.size()==2;},"second desktop enters sidebar");
        require(first&&host.Runtime()->Snapshot().primarySession==first&&endpoint.activeStream==stream&&!other.activeStream,
            "ready second sender cannot take over");
        const HWND parent=GetParent(reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle()));
        const HWND surface=FindWindowExW(parent,nullptr,L"NearCastPresentationGestureSurface",nullptr);
        RECT client{};require(surface&&GetClientRect(parent,&client),"two desktop gesture surface");
        auto swap=[&](auto& old,auto& next){
            for(int i=0;i<15;++i){pump();Sleep(5);}
            const auto point=MAKELPARAM(static_cast<int>(client.right*.92),client.bottom/2);
            SendMessageW(surface,WM_LBUTTONDOWN,0,point);SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);
            wait([&]{return !old.activeStream&&next.activeStream&&
                rpc.Success("cast.getTouchbackState",{{"target",next.target}}).at("lifecycleState")=="active";},
                "double-click alone closes previous input and arms the other desktop");
        };
        swap(endpoint,other);swap(other,endpoint);
        require(host.Runtime()->Snapshot().primarySession==first&&endpoint.activeStream!=stream&&
            endpoint.openedTypes.size()==2&&other.openedTypes.size()==1,"round trip opens fresh streams only on promotion");
        host.Stop();return;
    }
    require(!state().at("receiverOptIn").get<bool>(),"new sender starts without route consent");
    if(automatic){
        const auto initial=host.Runtime()->Snapshot();
        require(initial.primarySession&&initial.autoTouchbackRevision&&initial.meeting.autoTouchback,
            "the first automatic primary waits for actual capability without taking control");
        const auto webSession=*initial.primarySession;
        const auto target=state().at("target");
        const presentation::PresentationControlTarget route{webSession,static_cast<unsigned>(std::stoul(target.at("slotId").get<std::string>())),
            std::stoull(target.at("bindingGeneration").get<std::string>()),initial.lifecycleGeneration};
        const auto rendered=[&]{return host.Runtime()->CaptureControlSnapshot().HasRenderedVideo(route);};
        const auto settle=[&]{for(unsigned i=0;i<12;++i){pump();Sleep(5);}};
        if(channelFirst){
            wait([&]{
                const auto binding=host.WebCast()->TouchbackBindingFor(route);
                return binding&&binding->sourceReady&&binding->transportReady&&droppedComposites.load()>=2;
            },"typed channel and compositor are live before the first rendered frame");
            require(!rendered()&&!state().at("controllerRequested").get<bool>()&&endpoint.openedTypes.empty(),
                "even a decoded and selected primary cannot open while all composites are dropped");
            if(test==TouchbackPeerCase::ChannelFirst){
                holdComposite=false;
                wait([&]{return endpoint.activeStream!=0;},"first successful render releases channel-first request");
                require(rendered()&&endpoint.openedTypes.size()==1,"exact route rendered before opening");
                wait([&]{return state().at("lifecycleState")=="active";},"the single slot is controlled");
                const auto incoming=SubmitHidFixtureCast(host,"overflow",pump);
                wait([&]{
                    const auto events=host.Runtime()->ControlEvents();
                    return std::any_of(events.begin(),events.end(),[&](const auto& e){
                        return e.candidate==incoming&&e.kind==presentation::PresentationControlEventKind::CandidateMediaReady;
                    });
                },"the overflow cast reaches admission");
                settle();
                require(host.Runtime()->Snapshot().primarySession==webSession&&endpoint.activeStream&&
                    state().at("lifecycleState")=="active","single-slot overflow cannot evict the controlled primary");
                host.Stop();return;
            }
            auto victim=webSession;
            if(test==TouchbackPeerCase::Superseded){
                victim=SubmitHidFixtureCast(host,"newer-cast",pump);
                wait([&]{return host.Runtime()->Snapshot().presentedSessions.size()==2;},"second source enters sidebar");
                const auto s=rpc.Snapshot();auto select=rpc.Params();
                for(const auto& slot:s.at("presentation").at("slots"))
                    if(slot.at("occupied")&&slot.at("target").at("session").at("id")==victim.id)select["target"]=slot.at("target");
                select["display"]="sidebar";select["expectedMeetingRevision"]=s.at("presentation").at("meeting").at("revision");
                rpc.Success("cast.setPresentationFocus",select);
                require(rpc.Done(select).at("state")=="applied","explicit selection supersedes the pending first share");
                holdComposite=false;
                wait(rendered,"old route can first render in the sidebar");
            }
            auto stop=rpc.Params();
            const auto snapshot=rpc.Snapshot();
            for(const auto& slot:snapshot.at("presentation").at("slots"))
                if(slot.at("occupied")&&slot.at("target").at("session").at("id")==victim.id)stop["target"]=slot.at("target");
            rpc.Success("cast.stopPresentation",stop);
            require(rpc.Done(stop).at("state")=="applied","disconnect during first-frame wait or after supersession");
            holdComposite=false;settle();
            const auto fallback=host.Runtime()->Snapshot();
            require((test==TouchbackPeerCase::Superseded?fallback.primarySession==webSession:!fallback.primarySession)&&
                !fallback.autoTouchbackRevision&&endpoint.openedTypes.empty()&&!endpoint.consentRequest.is_object(),
                "neither withdrawn output nor fallback to a rendered preview can replay selection");
            host.Stop();return;
        }
        wait(rendered,"the first route renders before its typed handshake");
        require(!endpoint.ready&&!state().at("controllerRequested").get<bool>(),"picture alone cannot grant input");
        auto setting=[&](const char* field,const Json& value){
            auto patch=rpc.Params();patch["expectedSettingsRevision"]=rpc.Snapshot().at("presentationSettings").at("settingsRevision");
            patch["patch"]={{field,value}};patch["persist"]=false;
            rpc.Success("cast.setPresentationSettings",patch);
            require(rpc.Done(patch).at("state")=="applied","automatic control test preference applies");
        };
        // The desktop sender can announce its capture before the receiver's
        // target arrives, then probes native capabilities for that target.
        endpoint.sourceAvailable=false;endpoint.sourceDisabledReason="TARGET_UNBOUND";
        sender.Send(endpoint.sourceInfo());sender.Send(endpoint.source());
        const auto waitForProbe=[&]{
            wait([&]{
                const auto b=host.WebCast()->TouchbackBindingFor(route);
                return endpoint.ready&&endpoint.target==target&&b&&b->transportReady&&
                    b->sourceUnavailableReason==endpoint.sourceDisabledReason;
            },"paired transport sees a provisional native source");
            settle();
            require(!rpc.Success("cast.getTouchbackState",{{"target",target}}).at("controllerRequested").get<bool>()&&!endpoint.consentRequest.is_object()&&
                !endpoint.activeStream,"a provisional sender cannot authorize input");
        };
        waitForProbe();
        endpoint.sourceDisabledReason="TARGET_CHANGED";sender.Send(endpoint.source());waitForProbe();
        endpoint.sourceDisabledReason="LOCAL_INPUT_DISABLED";sender.Send(endpoint.source());
        wait([&]{return endpoint.ready&&endpoint.target==target&&endpoint.consentRequest.is_object();},"delayed native desktop capability requests sender permission");
        require(endpoint.consentRequest.at("timeoutMs")==8000&&!endpoint.activeStream,"automatic enable preserves sender authorization");
        endpoint.sourceAvailable=true;
        auto permission=endpoint.source();
        permission["data"]["controlConsent"]={{"requestId","stale-request"},{"status","accepted"}};
        sender.Send(permission);settle();
        require(!endpoint.activeStream&&state().at("lifecycleState")=="opening","a stale grant cannot start control");
        permission["data"]["controlConsent"]["requestId"]=endpoint.consentRequest.at("requestId");
        sender.Send(permission);
        wait([&]{return endpoint.activeStream&&state().at("lifecycleState")=="active";},"the exact grant opens the automatically selected route");
        const auto active=endpoint.activeStream;
        const auto hidSession=SubmitHidFixtureCast(host,"non-controllable",pump);
        wait([&]{return host.Runtime()->Snapshot().presentedSessions.size()==2;},"second cast joins");
        require(host.Runtime()->Snapshot().primarySession==webSession&&endpoint.activeStream==active,"an arrival cannot preempt automatically armed input");
        rpc.Success("cast.setTouchbackEnabled",{{"target",target},{"enabled",false},{"commandId","automatic-stop"}});
        wait([&]{return !endpoint.activeStream;},"manual Off releases automatic input");
        setting("presentationAutoTouchback",false);
        const auto unlocked=host.Runtime()->Snapshot();
        require(!unlocked.presentationSelected&&!unlocked.meeting.autoEnter&&unlocked.meeting.mode==presentation::MeetingMode::Automatic,
            "unlock restores Grid, auto-entry and primary mode");
        setting("presentationAutoTouchback",true);settle();
        require(!endpoint.activeStream&&endpoint.openedTypes.size()==1,"polls and changes of layout or preference never replay Off");
        auto select=[&](const presentation::SessionKey& session){
            const auto snapshot=rpc.Snapshot();
            auto command=rpc.Params();
            for(const auto& slot:snapshot.at("presentation").at("slots"))
                if(slot.at("occupied")&&slot.at("target").at("session").at("id")==session.id)command["target"]=slot.at("target");
            command["display"]="sidebar";command["expectedMeetingRevision"]=snapshot.at("presentation").at("meeting").at("revision");
            rpc.Success("cast.setPresentationFocus",command);
            require(rpc.Done(command).at("state")=="applied"&&host.Runtime()->Snapshot().primarySession==session,"ordinary WS selection commits");
        };
        select(hidSession);select(webSession);settle();
        require(!endpoint.activeStream&&!host.Runtime()->Snapshot().autoTouchbackRevision,"WS selection is not a native sidebar gesture");
        const auto promotePreview=[&]{
            select(hidSession);settle();
            require(rendered(),"the promoted preview has already rendered in its current binding");
            const HWND parent=GetParent(reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle()));
            const HWND surface=FindWindowExW(parent,nullptr,L"NearCastPresentationGestureSurface",nullptr);
            RECT client{};require(surface&&GetClientRect(parent,&client),"gesture fixture has an owned native surface");
            const auto point=MAKELPARAM(static_cast<int>(client.right*.92),client.bottom/2);
            SendMessageW(surface,WM_LBUTTONDOWN,0,point);SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);
            wait([&]{return host.Runtime()->Snapshot().primarySession==webSession;},"sidebar double-click promotes the preview");
        };
        endpoint.sourceAvailable=false;endpoint.sourceDisabledReason="SOURCE_PREPARING";endpoint.consentRequest=nullptr;
        sender.Send(endpoint.source());waitForProbe();
        endpoint.holdOpenResponse=true;promotePreview();waitForProbe();
        endpoint.sourceAvailable=true;sender.Send(endpoint.source());
        wait([&]{return endpoint.heldOpenResponse.has_value();},"native promotion requests control even in manual mode");
        setting("presentationAutoTouchback",false);
        endpoint.rpc(*endpoint.heldOpenResponse);endpoint.heldOpenResponse.reset();endpoint.holdOpenResponse=false;
        wait([&]{return !endpoint.activeStream;},"a stale open is closed on the same authenticated channel");
        setting("presentationAutoTouchback",true);settle();
        require(!endpoint.activeStream&&endpoint.openedTypes.size()==2,"turning auto control back on never restores a withdrawn prepare");
        endpoint.sourceAvailable=false;endpoint.sourceDisabledReason="LOCAL_INPUT_DISABLED";endpoint.consentRequest=nullptr;
        sender.Send(endpoint.source());settle();
        promotePreview();
        wait([&]{return endpoint.consentRequest.is_object();},"a new gesture initiates its own consent");
        const auto requestId=endpoint.consentRequest.at("requestId");
        select(hidSession);
        wait([&]{return endpoint.consentRequest.at("cancel")==true;},"demotion withdraws the pending prompt");
        endpoint.sourceAvailable=true;
        permission=endpoint.source();
        permission["data"]["controlConsent"]={{"requestId",requestId},{"status","accepted"}};
        sender.Send(permission);settle();
        require(!endpoint.activeStream&&endpoint.openedTypes.size()==2,"a preview cannot revive a late consent");
        promotePreview();
        wait([&]{return endpoint.activeStream!=0;},"a fresh double-click can start control after stale cleanup");
        wait([&]{return host.Controls()->TouchbackArmed(route);},"promoted share is armed");
        const HWND parent=GetParent(reinterpret_cast<HWND>(host.Controls()->VideoWindowHandle()));
        const HWND surface=FindWindowExW(parent,nullptr,L"NearCastPresentationGestureSurface",nullptr);
        RECT client{};require(surface&&GetClientRect(parent,&client),"sidebar available while armed");
        const auto point=MAKELPARAM(static_cast<int>(client.right*.92),client.bottom/2);
        SendMessageW(surface,WM_LBUTTONDOWN,0,point);SendMessageW(surface,WM_LBUTTONDBLCLK,0,point);
        wait([&]{return host.Runtime()->Snapshot().primarySession==hidSession&&!endpoint.activeStream&&
            !host.Controls()->TouchbackArmed(route);},"sidebar double-click releases the former primary's active stream");
        endpoint.requestControl(true);settle();
        require(!endpoint.activeStream&&!rpc.Success("cast.getTouchbackState",{{"target",target}}).at("receiverOptIn").get<bool>(),
            "a sidebar source cannot re-enable its input stream");
        host.Stop();return;
    }
    endpoint.requestControl(true);
    wait([&]{return !endpoint.productResponses.empty();},"sender receives the startup master-off response");
    require(!endpoint.productResponses.back().at("status").at("ok").get<bool>()&&endpoint.activeStream==0&&
        !state().at("receiverOptIn").get<bool>(),"a sender cannot open or authorize a route with the master off");
    rpc.Success("cast.setTouchbackMaster",{{"enabled",true},{"commandId","enable-master-for-test"}});
    for(unsigned i=0;i<8;++i){pump();Sleep(5);}
    require(!endpoint.activeStream&&!state().at("controllerRequested").get<bool>(),"master On never replays an earlier admission");
    endpoint.requestControl(true);
    wait([&]{return endpoint.activeStream!=0&&state().at("lifecycleState")=="active";},"sender initiation grants exact route and RX opens the typed stream");
    require(state().at("receiverOptIn").get<bool>()&&state().at("controllerRequested").get<bool>(),"sender request updates RX switch intent without local dialog");
    require(state().at("acceptedInputTypes")==Json::array({"mouse"})&&endpoint.openedTypes.front()==Json::array({"mouse"}),"sender-initiated control uses the RX gesture default too");
    require(!host.Controls()->ControlsVisible(),"successful control cannot expose native top bar while hidden");
    const auto target=state().at("target");
    if(test==TouchbackPeerCase::FrameRate){
        auto& controls = *host.Controls();
        const auto parent = GetParent(reinterpret_cast<HWND>(controls.VideoWindowHandle()));
        const auto output = [&]{ return host.Runtime()->Snapshot().videoPipeline; };
        require(parent && controls.RaiseWindow(), "show the owned frame-rate fixture");
        if (GetForegroundWindow() != parent) {
            require(SetWindowPos(parent, HWND_TOPMOST, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE), "make the fixture reachable");
            POINT restore{}, body{180, 140};
            GetCursorPos(&restore);
            ClientToScreen(parent, &body);
            require(GetAncestor(WindowFromPoint(body), GA_ROOT) == parent,
                    "the frame-rate fixture owns its activation point");
            require(SetCursorPos(body.x, body.y), "position the cursor on the fixture");
            POINT cursor{};
            INPUT click[2]{};
            click[0].type = click[1].type = INPUT_MOUSE;
            click[0].mi.dwFlags = MOUSEEVENTF_MIDDLEDOWN;
            click[1].mi.dwFlags = MOUSEEVENTF_MIDDLEUP;
            const bool activated = GetCursorPos(&cursor) && cursor.x == body.x && cursor.y == body.y &&
                GetAncestor(WindowFromPoint(cursor), GA_ROOT) == parent &&
                SendInput(2, click, sizeof(INPUT)) == 2;
            SetCursorPos(restore.x, restore.y);
            require(activated, "activate the fixture with owned input");
        }
        wait([&]{ return state().at("effectiveEnabled").get<bool>(); }, "foreground touchback becomes effective");
        const auto activeStream = endpoint.activeStream;
        require(!controls.WindowState().fullscreen && output().videoFrameRateLimit == 0,
                "windowed touchback uses normal video cadence");
        SendMessageW(parent, WM_KEYDOWN, VK_F11, 0);
        wait([&]{ return controls.WindowState().fullscreen && output().videoFrameRateLimit == 30; },
             "active fullscreen touchback applies the 30 FPS video limit");
        const auto capped = output();
        wait([&]{ return output().outputProgress >= capped.outputProgress + 3; },
             "video keeps presenting with the fullscreen touchback limit");
        SendMessageW(parent, WM_KEYDOWN, VK_F11, 0);
        wait([&]{ return !controls.WindowState().fullscreen && output().videoFrameRateLimit == 0; },
             "leaving fullscreen restores normal video cadence");
        require(endpoint.activeStream == activeStream, "the frame rate limit preserves the input stream");
        SendMessageW(parent, WM_KEYDOWN, VK_F11, 0);
        wait([&]{ return output().videoFrameRateLimit == 30; }, "re-entering fullscreen applies the limit again");
        rpc.Success("cast.setTouchbackEnabled", {{"target", target}, {"enabled", false}, {"commandId", "fps-stop"}});
        wait([&]{ return endpoint.activeStream == 0 && output().videoFrameRateLimit == 0; },
             "turning off touchback removes the limit while still fullscreen");
        require(controls.WindowState().fullscreen, "stopping touchback preserves fullscreen");
        host.Stop();
        return;
    }
    if(test==TouchbackPeerCase::Presentation){
        const auto initial=host.Runtime()->Snapshot();
        const auto controlled=initial.presentedSessions.front();
        const auto slot=std::find_if(initial.slots.begin(),initial.slots.end(),[&](const auto& s){return s.occupant==controlled;});
        require(slot!=initial.slots.end(),"controlled session occupies a slot");
        const presentation::PresentationControlTarget capture{controlled,slot->slotId,slot->bindingGeneration,initial.lifecycleGeneration};
        require(initial.meetingView==presentation::MeetingView::Split&&!initial.primarySession,
            "single controlled cast starts in Grid with auto-entry enabled");
        const auto activeStream=endpoint.activeStream;
        auto admit=[&](const std::string& id){
            const auto session=SubmitHidFixtureCast(host,id,pump);
            wait([&]{const auto sessions=host.Runtime()->Snapshot().presentedSessions;
                return std::find(sessions.begin(),sessions.end(),session)!=sessions.end();},"new cast commits a presentation slot");
            return session;
        };
        admit("second-cast");
        auto current=host.Runtime()->Snapshot();
        require(current.meetingView==presentation::MeetingView::Sidebar&&current.primarySession==controlled,
            "auto-entry keeps the controlled cast in the main pane when a second source appears");
        admit("third-cast");
        current=host.Runtime()->Snapshot();
        require(current.primarySession==controlled,
            "a full Presentation replaces the oldest unprotected preview and retains the controlled primary");
        const auto main=std::find_if(current.slotGeometry.begin(),current.slotGeometry.end(),[&](const auto& g){return g.slotId==capture.slotId;});
        require(main!=current.slotGeometry.end()&&main->visible&&main->width>current.presentationSurfaceWidth/2.0,
            "controlled source remains in the video compositor's main pane");
        const auto active=rpc.Success("cast.getTouchbackState",{{"target",target}});
        require(endpoint.activeStream==activeStream&&active.at("lifecycleState")=="active"&&host.Controls()->TouchbackArmed(capture),
            "automatic layout changes retain native capture and the same typed control stream");
        rpc.Success("cast.setTouchbackEnabled",{{"target",target},{"enabled",false},{"commandId","rx-stop-presentation"}});
        wait([&]{return endpoint.activeStream==0;},"explicit Off releases the protected control stream");
        require(host.Runtime()->Snapshot().primarySession==controlled,"turning off control does not change the current main pane");
        const auto fourth=admit("fourth-cast");
        require(host.Runtime()->Snapshot().primarySession==fourth,"after Off the next new cast becomes primary again");
        host.Stop();return;
    }
    // The receiver's local opt-in remains set while its controller gate stops;
    // this allows a later RX-side request without fabricating new UI consent.
    rpc.Success("cast.setTouchbackEnabled",{{"target",target},{"enabled",false},{"commandId","rx-stop"}});wait([&]{return endpoint.activeStream==0;},"receiver can stop its owned route");
    endpoint.sourceAvailable=false;endpoint.sourceDisabledReason="LOCAL_INPUT_DISABLED";sender.Send(endpoint.source());
    presentation::PresentationControlTarget nativeTarget{{target.at("sessionId").get<std::string>(),std::stoull(target.at("sessionGeneration").get<std::string>())},static_cast<std::uint32_t>(std::stoul(target.at("slotId").get<std::string>())),std::stoull(target.at("bindingGeneration").get<std::string>()),std::stoull(target.at("lifecycleGeneration").get<std::string>())};
    wait([&]{const auto binding=host.WebCast()->TouchbackBindingFor(nativeTarget);return binding&&binding->sourceUnavailableReason=="LOCAL_INPUT_DISABLED";},"disabled source observed before RX consent request");
    rpc.Success("cast.setTouchbackEnabled",{{"target",target},{"enabled",true},{"commandId","rx-consent"}});
    wait([&]{return endpoint.consentRequest.is_object();},"RX enable requests TX consent over actual WebRTC product target message");
    require(endpoint.consentRequest.at("timeoutMs")==8000&&state().at("lifecycleState")=="opening","RX waits for consent without pretending control is active");
    auto permission=endpoint.source();permission["data"]["controlConsent"]={{"requestId",endpoint.consentRequest.at("requestId")},{"status","denied"}};sender.Send(permission);
    wait([&]{return state().at("diagnosticReason")=="INPUT_PERMISSION_DENIED";},"TX rejection ends RX request with observable reason");
    require(!state().at("controllerRequested").get<bool>()&&endpoint.activeStream==0,"rejected consent cannot open native input");
    endpoint.sourceAvailable=true;sender.Send(endpoint.source());for(unsigned i=0;i<10;++i){pump();Sleep(5);}
    endpoint.requestControl(true);wait([&]{return endpoint.activeStream!=0;},"fresh TX request works after denied RX consent");
    const auto off=Json{{"enabled",false},{"commandId","master-off"}};
    rpc.Success("cast.setTouchbackMaster",off);
    wait([&]{return endpoint.activeStream==0;},"master off confirms release on the real typed stream");
    require(!state().at("effectiveEnabled").get<bool>()&&!state().at("controllerRequested").get<bool>(),"master off clears route intent and capture");
    const auto opened=endpoint.nextStream;const auto count=endpoint.productResponses.size();endpoint.requestControl(true);
    wait([&]{return endpoint.productResponses.size()>count;},"sender receives master-off rejection");
    require(!endpoint.productResponses.back().at("status").at("ok").get<bool>()&&endpoint.nextStream==opened,"master off prevents a remote reopen");
    rpc.Success("cast.setTouchbackMaster",{{"enabled",true},{"commandId","master-on"}});
    for(unsigned i=0;i<10;++i){pump();Sleep(5);}require(endpoint.activeStream==0,"restoring master does not replay old enable");
    endpoint.holdOpenResponse=true;endpoint.requestControl(true);
    wait([&]{return endpoint.heldOpenResponse.has_value();},"new sender request reaches native prepare");
    rpc.Success("cast.setTouchbackMaster",{{"enabled",false},{"commandId","master-off-pending"}});
    endpoint.rpc(*endpoint.heldOpenResponse);endpoint.heldOpenResponse.reset();endpoint.holdOpenResponse=false;
    wait([&]{return endpoint.activeStream==0;},"late native open success is released after master withdrawal");
    require(!state().at("effectiveEnabled").get<bool>(),"late open cannot restore captured input");
    const auto mode=rpc.Success("cast.getInputMode",{{"target",target}});
    require(mode.at("supported")==true&&mode.at("source").at("platform")=="windows"&&mode.at("source").at("displaySurface")=="monitor","control console receives source classification independently of permission");
    auto android=endpoint.sourceInfo();android["data"]["revision"]="2";android["data"]["source"]["platform"]="android";android["data"]["source"]["clientKind"]="mobile";
    sender.Send(android);
    wait([&]{const auto value=rpc.Success("cast.getInputMode",{{"target",target}});return value.at("supported")==true&&value.at("source").at("platform")=="android";},"Android native client is an eligible full-screen route over real WebRTC");
    require(rpc.Success("cast.getInputMode",{{"target",target}}).at("inputMode")=="native","Android chooses native control before any manual mode selection");
    require(endpoint.activeStream==0,"selecting an Android default cannot enable input while the master is off");
    rpc.Success("cast.setTouchbackMaster",{{"enabled",true},{"commandId","source-master-on"}});
    endpoint.requestControl(true);wait([&]{return endpoint.activeStream!=0;},"source change fixture opens input");
    wait([&]{return state().at("lifecycleState")=="active";},"source change fixture confirms open on hidden receiver");
    const auto androidTypes=state().at("acceptedInputTypes");
    require(std::find(androidTypes.begin(),androidTypes.end(),"touch")!=androidTypes.end(),"Android native default negotiates touch records");
    auto gestures=rpc.Success("cast.getInputMode",{{"target",target}}).at("gestureSettings");gestures["feedback"]=false;
    rpc.Success("cast.setInputMode",{{"target",target},{"gestureSettings",gestures},{"commandId",control::NewControlUuid()}});
    auto mac=android;mac["data"]["revision"]="3";mac["data"]["source"]["platform"]="macos";mac["data"]["source"]["clientKind"]="desktop";
    const auto androidStream=endpoint.activeStream;sender.Send(mac);
    wait([&]{const auto value=rpc.Success("cast.getInputMode",{{"target",target}});return value.at("inputMode")=="touch-to-mouse"&&endpoint.activeStream!=0&&endpoint.activeStream!=androidStream&&state().at("acceptedInputTypes")==Json::array({"mouse"});},"macOS default changes an active route through release and reopen; gesture-only edits do not pin native mode");
    android["data"]["revision"]="4";const auto macStream=endpoint.activeStream;sender.Send(android);
    wait([&]{const auto types=state().at("acceptedInputTypes");return rpc.Success("cast.getInputMode",{{"target",target}}).at("inputMode")=="native"&&endpoint.activeStream!=0&&endpoint.activeStream!=macStream&&std::find(types.begin(),types.end(),"touch")!=types.end();},"returning Android metadata restores the unpinned native default safely");
    rpc.Success("cast.setInputMode",{{"target",target},{"inputMode","native"},{"commandId",control::NewControlUuid()}});
    const auto pinnedStream=endpoint.activeStream;auto windows=endpoint.sourceInfo();windows["data"]["revision"]="5";sender.Send(windows);
    wait([&]{const auto value=rpc.Success("cast.getInputMode",{{"target",target}});const auto types=state().at("acceptedInputTypes");return value.at("source").at("platform")=="windows"&&value.at("inputMode")=="native"&&endpoint.activeStream!=0&&endpoint.activeStream!=pinnedStream&&std::find(types.begin(),types.end(),"touch")!=types.end();},"an explicit same-value native choice survives a later platform update and reopen");
    auto info=windows;info["data"]["revision"]="6";info["data"]["source"]["clientKind"]="web";info["data"]["source"]["product"]="webcast";
    sender.Send(info);
    wait([&]{return endpoint.activeStream==0&&!state().at("effectiveEnabled").get<bool>();},"web reclassification immediately stops samples and confirms release");
    require(!rpc.Success("cast.getInputMode",{{"target",target}}).at("supported").get<bool>(),"web source remains video-only after release");
    const auto responseCount=endpoint.productResponses.size();endpoint.requestControl(true);
    wait([&]{return endpoint.productResponses.size()>responseCount;},"unsupported source receives explicit enable rejection");
    require(!endpoint.productResponses.back().at("status").at("ok").get<bool>()&&endpoint.activeStream==0,"sender cannot bypass classification with an enable RPC");
    host.Stop();std::cout<<"Real WebRTC sender initiation, master rejection, owned release and late-open fencing passed\n";
}
