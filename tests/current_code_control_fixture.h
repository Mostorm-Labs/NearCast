// Included inside the integration fixture's anonymous namespace, after Rpc.
void CheckCurrentCodes(const std::filesystem::path& data) {
    auto wire=std::make_shared<webcast_fixture::Wire>();casting::UnifiedCastHost host;casting::UnifiedCastHostOptions options;
    options.controls=false;options.syntheticOutput=true;options.controlPort=0;
    options.startupOverrides={{"enabledProtocols",Json::array({"airplay","webcast"})},{"capacity",4}};
    options.airplay.randomPassword=true;options.airplay.advertise=false;options.airplay.port=0;
    options.airplay.passwordAttemptTimeoutSeconds=30;
    options.webcast.stunServer="";options.webcast.localFallback=true;options.webcast.localFallbackDelayMs=200;
    options.webcast.local.bindAddress="127.0.0.1";options.webcast.local.port=0;options.webcast.local.dataDirectory=data/"code-local";
    options.webcastTransport=[wire]{return std::make_unique<webcast_fixture::FakeTransport>(wire);};
    std::string error;require(host.Start(std::move(options),error),"code-query fixture starts independently");Rpc rpc(host);
    const auto query=[&](const char* protocol,bool secret=true){return rpc.Success("cast.getPinCodeConfig",{{"protocol",protocol},{"includeSecret",secret}});};
    const auto initialAccess=query("airplay");
    require(initialAccess["hasPinCode"]&&initialAccess["scope"]=="access"&&initialAccess["challenges"].empty()&&!query("webcast")["hasPinCode"],"prepared AirPlay code exists before requests; WebCast code awaits its owner");
    wire->opened();host.Poll();wire->message(R"({"type":"created","roomId":"r","userId":"h","hostUserId":"h","pairCode":"C001","maxMembers":32})");host.Poll();
    wire->message(R"({"type":"reconnection_token","token":"isolated-fixture-only"})");host.Poll();
    require(query("webcast")["pinCode"]=="C001"&&query("webcast")["backend"]=="cloud","actual wire query exposes selected cloud code");
    require(!query("webcast",false).contains("pinCode"),"default query omits credential");
    wire->message(R"({"type":"code_updated","roomId":"r","pairCode":"C002"})");host.Poll();
    require(query("webcast")["pinCode"]=="C002","rotation query is current");
    airplay_test::Client apple(host.AirPlayService()->port());require(apple.request("POST","/pair-pin-start").status==200,"real pairing creates a live credential");
    auto air=query("airplay");require(air["hasPinCode"]&&air["pinCode"].get<std::string>().size()==4&&air["challenges"].size()==1,"real AirPlay code query exposes pending challenge");
    const auto first=air["challenges"][0];
    require(rpc.Success("cast.getPinCodeConfig",{{"includeSensitive",true}})["pinCode"]==air["pinCode"],"legacy sensitive alias and omitted protocol select AirPlay");
    require(rpc.Success("cast.getStatus",{{"includeSensitive",true}})["pinCode"]["pinCode"]==air["pinCode"],"legacy sensitive status remains compatible");
    require(!rpc.Success("cast.getStatus",Json::object())["pinCode"].contains("pinCode"),"ordinary legacy status is redacted");
    airplay_test::Client second(host.AirPlayService()->port());require(second.request("POST","/pair-pin-start").status==200,"second independent challenge");
    air=query("airplay");require(air["challenges"].size()==2&&air["pinCode"]==initialAccess["pinCode"],"parallel requests retain identities while the public prepared code stays explicit");
    require(rpc.Success("cast.getPinCodeConfig",{{"includeSecret",true},{"attemptId",first["attemptId"]}})["pinCode"]==first["pinCode"],"exact attempt query is fenced");
    require(!rpc.Success("cast.getPinCodeConfig",{{"includeSecret",true},{"attemptId","18446744073709551615"}})["hasPinCode"],"uint64 selector never aliases existing attempt");
    require(!rpc.Call("cast.getPinCodeConfig",{{"protocol","unknown"}})["status"]["ok"],"unknown protocol rejected");
    require(!rpc.Call("cast.getPinCodeConfig",{{"includeSecret","true"}})["status"]["ok"],"wrong sensitivity type rejected");
    require(!rpc.Call("cast.getPinCodeConfig",{{"attemptId",1}})["status"]["ok"],"JSON numeric attempt identity rejected");
    require(!rpc.Call("cast.getPinCodeConfig",{{"attemptId","01"}})["status"]["ok"],"noncanonical attempt identity rejected");
    require(rpc.Success("cast.stopSession",Json::object())["accepted"],"stop current authentication attempts");
    require(query("airplay")["hasPinCode"]&&query("airplay")["challenges"].empty()&&query("airplay")["pinCode"]==initialAccess["pinCode"],"retired challenges are cleared while future access remains available");
    wire->closed(12002);host.Poll();require(!query("webcast")["hasPinCode"],"disconnected cloud code never leaks through fallback");
    const auto until=std::chrono::steady_clock::now()+8s;
    while(!host.WebCast()->Snapshot().localReady&&std::chrono::steady_clock::now()<until){host.Poll();std::this_thread::sleep_for(5ms);}
    auto local=query("webcast");require(local["backend"]=="local"&&local["pinCode"]==host.WebCast()->PrivateLocalPairCode(),"local fallback query matches owned local service");
    wire->opened();host.Poll();wire->message(R"({"type":"restored","roomId":"r","userId":"h","hostUserId":"h","needsRenegotiation":false})");host.Poll();
    const auto awaitingCloudCode=query("webcast");
    const auto& cloudCode=awaitingCloudCode["backends"]["cloud"];
    require(awaitingCloudCode["backend"]=="local"&&awaitingCloudCode["pinCode"]==local["pinCode"]&&
        cloudCode["hasPinCode"]==false&&!cloudCode.contains("pinCode"),"local code stays selected while restored cloud waits for a fresh code");
    wire->message(R"({"type":"code_updated","roomId":"r","pairCode":"C003"})");host.Poll();
    require(query("webcast")["backend"]=="cloud"&&query("webcast")["pinCode"]=="C003","cloud recovery selects refreshed cloud code");
    const auto both=query("webcast");
    const auto localCode=host.WebCast()->PrivateLocalPairCode();
    require(!localCode.empty()&&both.contains("backends")&&both["backends"]["cloud"]["pinCode"]=="C003"&&
        both["backends"]["local"]["pinCode"]==localCode,"one explicit query exposes independent cloud and local codes");
    require(axent::control::validate_payload("cast.getPinCodeConfig",axent::control::PayloadRole::Response,both),
        "extended query still validates the generated credential schema");
    const auto metadata=query("webcast",false);
    require(!metadata.contains("pinCode")&&metadata["backends"]["cloud"]["hasPinCode"]==true&&
        metadata["backends"]["local"]["hasPinCode"]==true&&!metadata["backends"]["cloud"].contains("pinCode")&&
        !metadata["backends"]["local"].contains("pinCode"),"metadata queries never contain a backend credential");
    bool rotated=false,cleared=false,required=false;
    {std::lock_guard<std::mutex> lock(rpc.mutex);for(const auto& e:rpc.messages)if(e.at("op")==6){
        const auto name=e.at("d").value("event",std::string{});const auto& payload=e.at("d").at("data");
        if(name=="cast.pinCodeChanged"||name=="cast.pinCodeRequired"){
            require(axent::control::validate_payload(name,axent::control::PayloadRole::Event,payload),"credential event validates generated schema");
            const auto config=payload.value("config",Json::object());
            require(!config.contains("backends"),"backend credentials are kept in explicit query responses");
            if(config.value("protocol","")=="webcast"&&config.value("pinCode","")=="C002")rotated=true;
            if(config.value("protocol","")=="airplay"&&!config.value("hasPinCode",true))cleared=true;
            if(name=="cast.pinCodeRequired"&&payload.contains("pinCode"))required=true;
        }else require(e.dump().find("pinCode\":")==std::string::npos,"generic streams remain credential-free");
    }}
    require(rotated&&cleared&&required,"actual socket carries rotated code, withdrawal and required credential events");
    rpc.Reconnect();require(query("webcast")["pinCode"]=="C003"&&query("airplay")["challenges"].empty(),"reconnect recovers current access state without replay");
    host.Stop();std::cout<<"Actual AXTP code queries, exact attempts, aliases, invalidation, backend recovery and events passed (credentials not logged)\n";
}
