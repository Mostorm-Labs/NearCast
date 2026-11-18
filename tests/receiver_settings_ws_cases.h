// Included by the real WebSocket/Unified host integration fixture.
// Catches settings present in the UI but absent from WS, owner application,
// or the live capability. The debug UI is disabled throughout this check.
void CheckReceiverSettingsWs(){
    casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;
    options.controls=false;options.internalDebug=false;options.syntheticOutput=true;options.controlPort=0;
    options.startupOverrides={{"enabledProtocols",Json::array()}};
    std::string error;require(host.Start(std::move(options),error),"settings audit starts without user windows or devices");
    Rpc rpc(host);const auto capabilities=rpc.Success("cast.getControlCapabilities",Json::object());
    const auto fields=capabilities.at("presentationSettings").at("liveFields");
    const Json patches={
        {"layoutMode","grid"},{"contentAdaptation","fixed"},
        {"presentationAutoEnter",false},{"presentationMode","manual"},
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
    require(!actual.meeting.autoEnter&&actual.meeting.mode==presentation::MeetingMode::Manual&&
        actual.meeting.sidebar==presentation::MeetingSidebar::Left&&!actual.meeting.audioFollow&&
        !actual.meeting.focusOnDoubleClick&&actual.meeting.gridOnDoubleClick,
        "every presentation preference reaches the native runtime, without a debug UI");
    auto empty=rpc.Params();empty["persist"]=false;empty["patch"]={{"layoutMode","presentation"}};
    empty["expectedSettingsRevision"]=rpc.Snapshot().at("presentationSettings").at("settingsRevision");
    const auto denied=rpc.Call("cast.setPresentationSettings",empty);
    require(!denied.at("status").at("ok").get<bool>()&&denied.at("status").at("code")==axent::control::ControlStatus::invalid_state().code,
        "Presentation Mode cannot fabricate a source when nothing is presented");
    require(!host.Runtime()->Snapshot().presentationSelected,"rejected layout leaves Grid Mode applied");
    host.Stop();std::cout<<"Receiver layout settings over real WS: live fields, owner application and empty-source rejection passed\n";
}
