// Test-only native control clients; no real device, desktop or microphone input.
static void preparedAccessCodeIsFrozenAcrossConcurrentJoins() {
    PasswordObservation observer;AirPlayProtocolService service(observer);AirPlayProtocolService::Config config;
    config.randomPassword=true;config.capacityPreset=4;observer.limit=4;std::string error;
    using Clock=std::chrono::steady_clock;const auto starting=Clock::now();
    require(service.start(config,error),"prepared access-code service starts");
    const auto ready=Clock::now();
    const auto prepared=service.privateAccessCode();require(prepared.generation&&prepared.code[0],"startup prepares a private access code without opening a prompt");
    require(observer.pendingCount()==0,"preparation alone never requests a password UI");
    TimingPeer timing(17000);Client a(service.port()),b(service.port());a.timingPort=b.timingPort=timing.port;
    a.verify(false,"prepared-A");b.verify(false,"prepared-B");a.fairplay();b.fairplay();
    const auto verified=Clock::now();
    const auto aStart=a.setup("A");const auto pendingA=observer.last();
    const auto challengeAt=Clock::now();
    const auto bStart=b.setup("B");const auto pendingB=observer.last();
    require(aStart.status==401&&bStart.status==401&&pendingA.code==prepared.code&&pendingB.code==prepared.code&&
        pendingA.codeGeneration==prepared.generation&&pendingB.codeGeneration==prepared.generation&&pendingA.challengeId!=pendingB.challengeId,"parallel requests freeze the same prepared generation with independent identities/nonces");
    require(a.setup("A",Client::digest(Client::nonce(aStart),pendingA.code.data())).status==200,"A authenticates its bound code");
    const auto authenticated=Clock::now();
    require(service.privateAccessCode().generation==prepared.generation,"authentication alone never rotates the access code");
    auto rows=service.snapshots();require(rows.size()==1,"A has an exact admitted protocol handle");const auto first=rows[0].session;
    require(!service.presentationStarted(first.id,first.generation+1),"stale media generation cannot rotate prepared code");
    require(service.presentationStarted(first.id,first.generation),"actual presentation notification rotates future access");
    const auto afterA=service.privateAccessCode();require(afterA.generation>prepared.generation,"rotation uses a distinct generation even if digits repeat");
    require(!service.presentationStarted(first.id,first.generation)&&service.privateAccessCode().generation==afterA.generation,"duplicate presentation notifications cannot rotate twice");
    require(b.setup("B",Client::digest(Client::nonce(bStart),pendingB.code.data())).status==200,"A presentation rotation cannot invalidate B already waiting for input");
    Client c(service.port());c.timingPort=timing.port;c.verify(false,"prepared-C");c.fairplay();const auto cStart=c.setup("C");const auto pendingC=observer.last();
    require(cStart.status==401&&pendingC.code==afterA.code&&pendingC.codeGeneration==afterA.generation,"later joins freeze the newly advertised code");
    rows=service.snapshots();const auto second=std::find_if(rows.begin(),rows.end(),[&](const auto& row){return row.session.id!=first.id;});
    require(second!=rows.end(),"B exact media handle exists");
    const auto secondSession=second->session;
    require(service.presentationStarted(secondSession.id,secondSession.generation),"B presentation rotates the next generation independently");
    require(c.setup("C",Client::digest(Client::nonce(cStart),pendingC.code.data())).status==200,"B rotation cannot invalidate C already waiting");
    Client pairing(service.port());require(pairing.request("POST","/pair-pin-start").status==200,"initial SRP pairing uses the optional native PIN provider");
    const auto pairingCode=observer.last();const auto access=service.privateAccessCode();
    require(pairingCode.kind==ProtocolPasswordChallenge::Kind::PairingPin&&pairingCode.code==access.code&&pairingCode.codeGeneration==access.generation,"initial pairing and verified-device password draw from the same prepared access generation");
    rows=service.snapshots();const auto third=std::find_if(rows.begin(),rows.end(),[&](const auto& row){return row.session.id!=first.id&&row.session.id!=secondSession.id;});
    require(third!=rows.end(),"C exact media handle exists");require(service.presentationStarted(third->session.id,third->session.generation),"C presentation rotates while initial pairing is waiting");
    require(pairing.request("POST","/pair-pin-start").status==200,"same initial-pairing transport redisplays its pending request");
    const auto redisplayed=observer.last();
    require(redisplayed.challengeId==pairingCode.challengeId&&redisplayed.codeGeneration==pairingCode.codeGeneration&&redisplayed.code==pairingCode.code&&redisplayed.displayRequestId!=pairingCode.displayRequestId,
        "same-transport SRP redisplay preserves its bound code and challenge across public rotation");
    auto srp=plist_new_dict();plist_dict_set_item(srp,"method",plist_new_string("pin"));plist_dict_set_item(srp,"user",plist_new_string("prepared-pairing-fixture"));
    require(pairing.request("POST","/pair-setup-pin",binary(srp),"Content-Type: application/x-apple-binary-plist\r\n").status==200,"initial SRP request remains usable across another source's public rotation");
    const auto future=service.privateAccessCode();service.requestDisconnectAll();require(service.privateAccessCode().generation==future.generation,"stop-all retires connections while keeping future access available");
    service.stop();require(!service.privateAccessCode().generation,"service shutdown clears prepared secret state");
    const auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
    std::cout<<"Isolated native timing (not real sender): startupMs="<<ms(starting,ready)<<" twoPeerVerifyAndFairPlayMs="<<ms(ready,verified)
        <<" firstPasswordChallengeMs="<<ms(verified,challengeAt)<<" secondChallengeAndFirstAuthenticationMs="<<ms(challengeAt,authenticated)<<'\n';
    std::cout<<"Prepared access-code generations: startup, parallel waiting requests, exact admission, duplicate/stale fences, later joins, SRP provider and stop boundary passed (no credentials logged)\n";
}
