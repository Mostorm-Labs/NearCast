// Included by the real WebSocket/Unified host integration fixture.
void CheckReceiverSettingsPersistence(){
    const auto path=std::filesystem::temp_directory_path()/("nearcast-rx-settings-"+control::NewControlUuid())/"receiver-settings.json";
    casting::UnifiedCastHost host;
    const auto start=[&](const Json& preferences){
        casting::UnifiedCastHostOptions options;
        options.controls=false;options.syntheticOutput=true;options.controlPort=0;
        options.settingsStore=control::OpenPresentationSettingsStore(path);
        options.initialSettings=options.settingsStore->Read();
        options.startupPreferences=preferences;
        for(const auto* field:{"capacity","enabledProtocols"})
            if(preferences.contains(field))options.startupOverrides[field]=preferences.at(field);
        options.airplay.name="nearcast-test";
        std::string error;
        const bool started=host.Start(std::move(options),error);
        require(started,("isolated receiver settings startup: "+error).c_str());
    };
    start({{"enabledProtocols",Json::array()},{"capacity",4},{"airplayName","Launcher Room"},{"airplayRandomPassword",true}});
    {
        Rpc rpc(host);
        const auto settings=[&]{return rpc.Success("cast.getReceiverSettings",Json::object());};
        const auto fence=[&]{
            const auto state=settings();
            return Json{{"runtimeInstanceId",state.at("runtimeInstanceId")},{"expectedStoreRevision",state.at("storeRevision")}};
        };
        const auto set=[&](Json patch,bool persist){
            auto params=fence();params["patch"]=std::move(patch);params["persist"]=persist;
            return rpc.Success("cast.setReceiverSettings",params);
        };
        auto state=settings();
        require(state.at("storeRevision")=="1" && state.at("persistedOverrides").at("capacity")==4 &&
            state.at("applied").at("airplayName")=="Launcher Room" && state.at("applied").at("airplayRandomPassword")==true,
            "explicit Launcher values are saved together and applied at first startup");

        auto capacity=rpc.Params();
        capacity["expectedSettingsRevision"]=rpc.Snapshot().at("presentationSettings").at("settingsRevision");
        capacity["persist"]=false;capacity["patch"]={{"capacity",9}};
        rpc.Success("cast.setPresentationSettings",capacity);
        const auto temporaryCapacity=rpc.Done(capacity);
        require(temporaryCapacity.at("state")=="applied" &&
            settings().at("persistedOverrides").at("capacity")==4,"temporary capacity never changes stored capacity");

        auto changedIntent=capacity;
        changedIntent["persist"]=true;
        require(rpc.Call("cast.setPresentationSettings",changedIntent).at("status").at("code")==
            axent::control::ControlStatus::invalid_argument().code,"same command with changed persistence returns INVALID_ARGUMENT");
        require(rpc.Success("cast.setPresentationSettings",capacity)==temporaryCapacity,"original intent replays the same operation");

        auto staleCapacity=rpc.Params();
        staleCapacity["expectedSettingsRevision"]=capacity.at("expectedSettingsRevision");
        staleCapacity["persist"]=true;staleCapacity["patch"]=capacity.at("patch");
        rpc.Success("cast.setPresentationSettings",staleCapacity);
        const auto rejected=rpc.Done(staleCapacity);
        require(rejected.at("state")=="rejected" && rejected.at("outcomeReason")=="SETTINGS_REVISION_CONFLICT" &&
            rejected.at("statusCode")==axent::control::ControlStatus::invalid_state().code,"new command with old settings revision reports a version conflict");

        capacity=rpc.Params();
        capacity["expectedSettingsRevision"]=rpc.Snapshot().at("presentationSettings").at("settingsRevision");
        capacity["persist"]=true;capacity["patch"]={{"capacity",9}};
        rpc.Success("cast.setPresentationSettings",capacity);
        require(rpc.Done(capacity).at("settingsResult").at("applicationStatus")=="pendingRestart","capacity save stages restart");
        auto stale=fence();
        const auto password=set({{"airplayRandomPassword",false}},true);
        require(password.at("applicationStatus")=="pendingRestart" &&
            password.at("settings").at("applied").at("airplayRandomPassword")==true &&
            password.at("settings").at("persistedOverrides").at("airplayRandomPassword")==false,
            "password policy save must not change authentication on the running service");
        stale["patch"]={{"airplayName","Stale edit"}};stale["persist"]=true;
        require(!rpc.Call("cast.setReceiverSettings",stale).at("status").at("ok").get<bool>(),"outdated store revision cannot overwrite a save");
        require(set({{"airplayName","WS Room"}},true).at("persistenceStatus")=="stored","WS name can be saved with the backend disabled");
        const auto temporary=set({{"airplayName","Temporary Room"}},false);
        require(temporary.at("settings").at("configured").at("airplayName")=="Temporary Room" &&
            temporary.at("settings").at("persistedOverrides").at("airplayName")=="WS Room",
            "temporary name never leaks into durable settings");
        const Json layoutPreferences={{"presentationAutoEnter",false},{"presentationMode","manual"},{"presentationAutoTouchback",false}};
        for(const auto& preference:layoutPreferences.items()){
            auto save=rpc.Params();
            save["expectedSettingsRevision"]=rpc.Snapshot().at("presentationSettings").at("settingsRevision");
            save["persist"]=true;
            save["patch"]={{preference.key(),preference.value()}};
            rpc.Success("cast.setPresentationSettings",save);
            const auto saved=rpc.Done(save);
            require(saved.at("state")=="applied" && saved.at("settingsResult").at("persistenceStatus")=="stored",
                "each layout menu preference can be persisted on its own");
        }
    }
    host.Stop();
    start(Json::object());
    {
        Rpc rpc(host);
        const auto state=rpc.Success("cast.getReceiverSettings",Json::object());
        require(state.at("supportsPersistence")==true,"stopping the previous RX releases the writer lease");
        require(state.at("applied").at("airplayName")=="WS Room" && state.at("applied").at("airplayRandomPassword")==false &&
            rpc.Snapshot().at("presentationSettings").at("activeStartup").at("capacity")==9,
            "new RX process options use saved WS settings with no Launcher preferences");
        const auto meeting=host.Runtime()->Snapshot().meeting;
        require(!meeting.autoEnter && meeting.mode==presentation::MeetingMode::Manual && !meeting.autoTouchback,
            "RX restores saved automatic entry, primary selection and automatic control independently on restart");
        auto restore=Json{{"source","defaults"},{"runtimeInstanceId",state.at("runtimeInstanceId")},{"expectedStoreRevision",state.at("storeRevision")}};
        const auto result=rpc.Success("cast.restoreReceiverSettings",restore);
        require(result.at("applicationStatus")=="pendingRestart" && result.at("settings").at("persistedOverrides").empty() &&
            result.at("settings").at("applied").at("airplayName")=="WS Room",
            "factory restore replaces next-start preferences without interrupting the active receiver");
        restore["source"]="backup";restore["expectedStoreRevision"]=result.at("settings").at("storeRevision");
        const auto backup=rpc.Success("cast.restoreReceiverSettings",restore);
        require(backup.at("settings").at("persistedOverrides").at("airplayName")=="WS Room" &&
            backup.at("settings").at("persistedOverrides").at("capacity")==9,"explicit backup restore reinstates saved preferences");
    }
    host.Stop();
}

void CheckControlEndpointPreferences(){
    const auto path=std::filesystem::temp_directory_path()/("nearcast-control-endpoint-"+control::NewControlUuid())/"receiver-settings.json";
    casting::UnifiedCastHost host;
    const auto start=[&](std::optional<std::uint16_t> port,std::optional<std::string> bind){
        casting::UnifiedCastHostOptions options;
        options.controls=false;options.syntheticOutput=true;
        options.startupOverrides={{"enabledProtocols",Json::array()}};
        options.settingsStore=control::OpenPresentationSettingsStore(path);
        if(port)options.controlPort=*port;
        if(bind)options.controlBindAddress=*bind;
        std::string error;
        require(host.Start(std::move(options),error),("isolated endpoint startup: "+error).c_str());
    };
    start(0,std::nullopt);
    const auto activePort=host.ControlPort();
    control::ControlPlane temporaryListener;
    require(SUCCEEDED(temporaryListener.Start(0,"127.0.0.1",{})),"reserve a distinct loopback port");
    const auto savedPort=temporaryListener.LocalPort();
    require(savedPort && savedPort!=activePort,"valid next endpoint port");
    temporaryListener.Stop();
    const auto get=[](Rpc& rpc){
        auto state=rpc.Success("cast.getReceiverSettings",Json::object());
        require(axent::control::validate_payload("cast.getReceiverSettings",axent::control::PayloadRole::Response,state),
            "live endpoint settings match the generated AXTP response schema");
        return state;
    };
    const auto write=[&](Rpc& rpc,Json patch,bool persist){
        const auto state=get(rpc);
        return rpc.Call("cast.setReceiverSettings",{{"runtimeInstanceId",state.at("runtimeInstanceId")},
            {"expectedStoreRevision",state.at("storeRevision")},{"patch",std::move(patch)},{"persist",persist}});
    };
    {
        Rpc rpc(host);
        const auto before=get(rpc);
        require(before.at("configured").value("controlPort",0)==7020 &&
            before.at("configured").value("controlListenOnLan",true)==false &&
            before.at("applied").value("controlPort",0)==activePort &&
            !before.at("persistedOverrides").contains("controlPort"),"report the default separately from the active and persisted port");
        const auto savedDefault=write(rpc,{{"controlPort",7020}},true);
        require(savedDefault.at("status").at("ok").get<bool>() &&
            savedDefault.at("result").at("settings").at("persistedOverrides").at("controlPort")==7020,
            "explicitly saving the default port persists it");
        for(const auto& invalid:std::vector<Json>{0,65536,"7020",12.5,true})
            require(!write(rpc,{{"controlPort",invalid}},true)["status"]["ok"].get<bool>(),"reject invalid persisted port");
        require(!write(rpc,{{"controlListenOnLan","true"}},true)["status"]["ok"].get<bool>() &&
            !write(rpc,{{"controlPort",savedPort}},false)["status"]["ok"].get<bool>(),
            "network preferences require typed values and explicit persistence");
        for(const auto& patch:{Json{{"controlPort",savedPort}},Json{{"controlListenOnLan",true}}}) {
            const auto saved=write(rpc,patch,true);
            require(saved.at("status").at("ok").get<bool>() &&
                axent::control::validate_payload("cast.setReceiverSettings",axent::control::PayloadRole::Response,saved.at("result")),
                "saved endpoint result matches the generated AXTP write schema");
        }
        const auto staged=get(rpc);
        require(staged.at("configured").at("controlPort")==savedPort &&
            staged.at("configured").at("controlListenOnLan")==true &&
            staged.at("applied").at("controlPort")==activePort && staged.at("applied").at("controlListenOnLan")==false &&
            staged.at("pendingRestart")==Json::array({"controlPort","controlListenOnLan"}),
            "persisted endpoint changes leave the current listener intact until restart");
    }
    host.Stop();start(std::nullopt,std::nullopt);
    {
        Rpc rpc(host);
        const auto state=get(rpc);
        require(host.ControlPort()==savedPort && state.at("applied").at("controlListenOnLan")==true &&
            state.at("pendingRestart").empty(),"the restarted host uses the saved port and LAN setting");
        require(state.at("supportsPersistence")==false &&
            write(rpc,{{"controlListenOnLan",false}},true)["status"]["ok"]==false,
            "LAN listening does not grant persistent writes to an unauthenticated endpoint");
    }
    host.Stop();start(std::nullopt,std::string("127.0.0.1"));
    {
        Rpc rpc(host);
        const auto state=get(rpc);
        require(state.at("supportsPersistence")==true && state.at("configured").at("controlListenOnLan")==true &&
            state.at("applied").at("controlListenOnLan")==false &&
            write(rpc,{{"controlListenOnLan",false}},true)["status"]["ok"]==true,
            "one-time loopback override allows editing without overwriting saved startup preferences");
    }
    host.Stop();
}

// Catches settings present in the UI but absent from WS, owner application,
// or the live capability. The debug UI is disabled throughout this check.
void CheckReceiverNameSync(){
    const auto path=std::filesystem::temp_directory_path()/("nearcast-rx-name-"+control::NewControlUuid())/"receiver-settings.json";
    auto wire=std::make_shared<webcast_fixture::Wire>();
    casting::UnifiedCastHost host;
    casting::UnifiedCastHostOptions options;
    options.controls=false;options.syntheticOutput=true;options.controlPort=0;
    options.settingsStore=control::OpenPresentationSettingsStore(path);
    options.initialSettings=options.settingsStore->Read();
    options.startupOverrides={{"enabledProtocols",Json::array({"airplay","webcast"})}};
    options.airplay.name="Initial RX Name";options.airplay.advertise=false;options.airplay.port=0;
    options.webcast.localDiscovery=false;options.webcast.localFallback=false;options.webcast.stunServer.clear();
    options.webcastTransport=[wire]{return std::make_unique<webcast_fixture::FakeTransport>(wire);};
    std::string error;
    require(host.Start(std::move(options),error),("isolated receiver name fixture: "+error).c_str());
    Rpc rpc(host);

    const auto wait=[&](auto predicate,const char* message){
        const auto deadline=std::chrono::steady_clock::now()+4s;
        while(std::chrono::steady_clock::now()<deadline){
            host.Poll();
            if(predicate())return;
            std::this_thread::sleep_for(5ms);
        }
        throw std::runtime_error(message);
    };
    const auto created=[&](const char* room,const char* code){
        wire->message(Json{{"type","created"},{"roomId",room},{"userId","host"},{"hostUserId","host"},
            {"pairCode",code},{"maxMembers",32}}.dump());
        host.Poll();
    };
    const auto requested=[&](const char* name){
        return std::any_of(wire->sent.begin(),wire->sent.end(),[&](const auto& message){
            return message.value("type","")=="create_room"&&message.value("name","")==name;
        });
    };
    wire->opened();host.Poll();
    require(requested("Initial RX Name"),"cloud room starts with the AirPlay name");
    created("old-room","2345");
    wire->message(R"({"type":"joined","roomId":"old-room","hostUserId":"host","userId":"sender"})");
    wire->message(R"({"type":"code_updated","roomId":"old-room","pairCode":"2456"})");
    host.Poll();
    require(host.WebCast()->Snapshot().nativePeers==1,"cloud sender is present before the rename");

    rpc.Success("cast.setAirPlayName",{{"displayName","Live RX Name"}});
    wait([&]{return host.AirPlayService()->discoveryState().name=="Live RX Name";},
        "AirPlay owner applies the live name");
    host.Poll();
    require(!requested("Live RX Name")&&host.WebCast()->Snapshot().nativePeers==1&&
        host.WebCast()->PrivateCloudPairCode()=="2456","renaming preserves the connected cloud sender and its room");
    wire->message(R"({"type":"member_left","roomId":"old-room","userId":"sender"})");
    wait([&]{return requested("Live RX Name");},"idle cloud room uses the new name from cast.setAirPlayName");
    require(wire->sent.size()>=2&&wire->sent[wire->sent.size()-2].value("type","")=="peer_leave"&&
        wire->sent[wire->sent.size()-2].value("roomId","")=="old-room",
        "the old cloud room is released before creating its replacement");
    require(host.WebCast()->PrivateCloudPairCode().empty(),"the retired cloud code is withdrawn");
    created("renamed-room","3456");
    require(wire->starts==1&&host.WebCast()->PrivateCloudPairCode()=="3456",
        "idle room replacement reuses the cloud transport and applies the new code");
    const auto sentBeforeRepeat=wire->sent.size();
    rpc.Success("cast.setAirPlayName",{{"displayName","Live RX Name"}});
    host.Poll();
    require(wire->sent.size()==sentBeforeRepeat,"saving the same name keeps the current cloud room");

    const auto state=rpc.Success("cast.getReceiverSettings",Json::object());
    const auto result=rpc.Success("cast.setReceiverSettings",{
        {"runtimeInstanceId",state.at("runtimeInstanceId")},{"expectedStoreRevision",state.at("storeRevision")},
        {"patch",{{"airplayName","Saved RX Name"}}},{"persist",true}});
    require(result.at("settings").at("persistedOverrides").at("airplayName")=="Saved RX Name",
        "the receiver-settings path still persists the name");
    wait([&]{return requested("Saved RX Name");},"idle cloud room uses the saved receiver setting");
}

void CheckReceiverSettingsWs(){
    casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;
    options.controls=false;options.internalDebug=false;options.syntheticOutput=true;options.controlPort=0;
    options.startupOverrides={{"enabledProtocols",Json::array()}};
    std::string error;require(host.Start(std::move(options),error),"settings audit starts without user windows or devices");
    Rpc rpc(host);const auto capabilities=rpc.Success("cast.getControlCapabilities",Json::object());
    const auto fields=capabilities.at("presentationSettings").at("liveFields");
    const Json patches={
        {"layoutMode","grid"},{"contentAdaptation","fixed"},
        {"presentationAutoEnter",false},{"presentationMode","manual"},{"presentationAutoTouchback",false},
        {"presentationSidebar","left"},{"presentationAudioFollow",false},
        {"presentationFocusOnDoubleClick",false},{"presentationGridOnDoubleClick",true}};
    for(const auto& item:patches.items()){
        require(std::find(fields.begin(),fields.end(),item.key())!=fields.end(),"every layout panel setting is advertised as live");
        const auto snapshot=rpc.Snapshot();auto command=rpc.Params();
        command["persist"]=false;command["expectedSettingsRevision"]=snapshot.at("presentationSettings").at("settingsRevision");
        command["patch"]={{item.key(),item.value()}};
        rpc.Success("cast.setPresentationSettings",command);
        require(rpc.Done(command).at("state")=="applied","each setting commits through actual WebSocket operation queue");
        const auto after=rpc.Snapshot().at("presentationSettings");
        require(after.at("configured").at(item.key())==item.value()&&after.at("applied").at(item.key())==item.value(),"WS readback reflects the committed setting");
    }
    const auto actual=host.Runtime()->Snapshot();
    require(!actual.presentationSelected&&actual.layoutMode==presentation::LayoutMode::FixedRatio,
        "layout and adaptation reach the real renderer policy owner");
    require(!actual.meeting.autoEnter&&!actual.meeting.autoTouchback&&actual.meeting.mode==presentation::MeetingMode::Manual&&
        actual.meeting.sidebar==presentation::MeetingSidebar::Left&&!actual.meeting.audioFollow&&
        !actual.meeting.focusOnDoubleClick&&actual.meeting.gridOnDoubleClick,
        "every presentation preference reaches the native runtime, without a debug UI");
    auto empty=rpc.Params();empty["persist"]=false;empty["patch"]={{"layoutMode","presentation"}};
    empty["expectedSettingsRevision"]=rpc.Snapshot().at("presentationSettings").at("settingsRevision");
    const auto denied=rpc.Call("cast.setPresentationSettings",empty);
    require(!denied.at("status").at("ok").get<bool>()&&denied.at("status").at("code")==axent::control::ControlStatus::invalid_state().code,
        "Presentation Mode cannot fabricate a source when nothing is presented");
    require(!host.Runtime()->Snapshot().presentationSelected,"rejected layout leaves Grid Mode applied");
    host.Stop();
    CheckReceiverSettingsPersistence();
    CheckControlEndpointPreferences();
    CheckReceiverNameSync();
    std::cout<<"Receiver settings over real WS: live layout, saved endpoint, restart, restore and WebCast rename passed\n";
}
