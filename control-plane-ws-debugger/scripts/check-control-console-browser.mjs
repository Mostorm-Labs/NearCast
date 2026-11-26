import assert from 'node:assert/strict';
import { chromium } from 'playwright';
import { createServer } from 'vite';
import { mkdir } from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

// Real app DOM and connection flow; the wire fixture owns no media or device identity.
const server = await createServer({root:fileURLToPath(new URL('..',import.meta.url)),server:{host:'127.0.0.1',port:4179,strictPort:true}});
await server.listen();
let browser;
try {
  browser = await chromium.launch(process.platform === 'win32' ? {channel:'msedge',headless:true} : {headless:true});
  const page = await browser.newPage({viewport:{width:1280,height:900}});
  page.setDefaultTimeout(15000);
  const errors=[]; page.on('pageerror', error=>errors.push(error.message));
  const epoch='00000000-0000-4000-8000-000000000001';
  const target={session:{id:'fixture-webcast',generation:'18446744073709551614'},slotId:0,bindingGeneration:'9007199254740993',lifecycleGeneration:'12'};
  const values={layoutMode:'grid',contentAdaptation:'auto-fit',audioControlMode:'manual',audioMixMode:'exclusive',capacity:2,enabledProtocols:['hid','airplay','webcast'],profileHint:'unified',presentationAutoEnter:true,presentationMode:'manual',presentationSidebar:'right',presentationAudioFollow:true,presentationFocusOnDoubleClick:true,presentationGridOnDoubleClick:false,canvasMode:'adaptive',baseWidth:1280,baseHeight:720,maxWidth:1920,maxHeight:1080};
  const restartCalls=[];
  let localInspections = 0;
  const launchConfiguration = { capacity: 4, enabledProtocols: ['airplay', 'webcast'],
    controlPort: 18724, controlBindAddress: '0.0.0.0', startupWindowMode: 'windowed', storageState: 'loaded',
    settingsFile: 'C:\\ProgramData\\NearCast\\Settings\\receiver-settings.json' };
  const commandLine='"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe" -File "C:\\Receiver Build\\Run-NearCast.ps1" -r -path "C:\\Receiver Build\\nearcast.exe"';
  const plan={processId:42,startTicks:'639307614096777003',executable:'C:\\Receiver Build\\nearcast.exe',port:18720,binding:'127.0.0.1',nextPort:18724,nextBinding:'0.0.0.0',receiptHash:'abc',commandLine};
  await page.exposeFunction('testRestartInvoke', (method, args) => {
    if (method === 'plugin:app|version') return '1.0.12+987';
    if (method === 'run_debugger_tool') {
      assert.equal(args.request.action, 'inspect');
      localInspections++;
      return {ok:true,data:{local:{version:'1.0.12.236',receiverOwnsSettings:true,
        receiverOwnsControlEndpoint:true,launchConfiguration,options:{ControlPort:7020,Capacity:1}}}};
    }
    restartCalls.push({method,args});
    if(method==='receiver_restart_plan')return args.localOnly ?
      {...plan,port:args.port,nextBinding:'127.0.0.1',localOnly:true,commandLine:commandLine+' --control-bind 127.0.0.1'} : plan;
    assert.equal(method,'restart_receiver');
    const newRuntime='00000000-0000-4000-8000-000000000002';
    caps.runtimeInstanceId=snapshot.controlSync.runtimeInstanceId=prefs.runtimeInstanceId=newRuntime;
    Object.assign(prefs.applied,prefs.configured);
    if(prefs.applied.controlListenOnLan) {
      caps.presentationSettings.supportsPersistence=false;
      prefs.supportsPersistence=false;
    }
    return {processId:43,commandLine,address:'127.0.0.1',port:prefs.applied.controlPort};
  });
  await page.addInitScript(()=>{
    window.isTauri=true;
    window.__TAURI_INTERNALS__={invoke:(method,args)=>window.testRestartInvoke(method,args),transformCallback:()=>1,unregisterCallback:()=>{}};
  });
  const caps={runtimeInstanceId:epoch,supportedControlVersions:[1],methods:['cast.setPresentationSettings','cast.stopPresentation','cast.setSessionAudioEnabled','cast.setPresentationFocus','cast.getControlOperation','cast.setMuted','cast.stopSession','cast.setWindowState','cast.setAirPlayName','cast.getTouchbackState','cast.setTouchbackEnabled','cast.setTouchbackResolutionPreference','cast.getInputMode','cast.setInputMode','cast.getTouchbackMaster','cast.setTouchbackMaster'],events:["cast.presentationChanged","cast.presentationSettingsChanged","cast.audioPolicyChanged","cast.controlOperationChanged","cast.touchbackChanged"],audioPolicy:{supportsPerSessionEnable:true,supportsMasterMute:true},presentationSettings:{fields:Object.keys(values),supportsPersistence:true,canvasMaxWidth:1920,canvasMaxHeight:1080},meetingPresentation:{supportsFocusView:true},touchback:{protocols:['webcast'],inputTypes:['touch'],formats:['input-sample-v1'],supportsPerTarget:true,supportsControlPlane:true},airplayControl:{supportsLiveRename:true}};
  const snapshot={controlSync:{controlVersion:1,runtimeInstanceId:epoch,revision:'9007199254740993',eventSequence:'10'},receivers:[{receiverId:'webcast',protocol:'webcast',state:'ready'}],sessions:[{receiverId:'webcast',protocol:'webcast',session:target.session}],presentation:{layoutMode:'grid',contentAdaptation:'auto-fit',lifecycleGeneration:'12',slots:[{occupied:true,slotId:0,bindingGeneration:target.bindingGeneration,target}],meeting:{revision:'23',autoEnter:true,autoEnterSuppressed:false,mode:'manual',sidebar:'right',audioFollow:true,focusOnDoubleClick:true,gridOnDoubleClick:false,sidebarPage:0,sidebarPageCount:2}},touchback:[{target:{sessionId:target.session.id,sessionGeneration:target.session.generation,slotId:'0',bindingGeneration:target.bindingGeneration,lifecycleGeneration:target.lifecycleGeneration},receiverOptIn:true,controllerRequested:false,effectiveEnabled:false,acceptedInputTypes:[],lifecycleState:'inactive',format:'input-sample-v1',canvasRevision:'12',geometryRevision:'9',revision:'0',diagnosticReason:'DISABLED',resolutionPreference:'inherit'}],airplay:{enabled:true,displayName:'NearCast browser fixture',publishState:'published',randomPasswordEnabled:true,attempts:[{attemptId:'18446744073709551614',state:'waitingForPassword'}]},audioPolicy:{masterMuted:false,enabledSessions:[],effectiveAudioSessions:[]},window:{},presentationSettings:{settingsRevision:'9007199254740993',settingsEventSequence:'20',lockedFields:[],configured:{...values},applied:{...values},activeStartup:{...values},persistedValues:{...values},pendingRestart:[],unsavedFields:[],unappliedFields:[],storageState:'ready',storeRevision:'5',appliedControlRevision:'9007199254740993'}};
  // A connected HID device and an ended connection are session records, not
  // additional sharing sources. Only the occupied presentation slot is active.
  snapshot.sessions.push(
    {receiverId:'hid',protocol:'hid',session:{id:'idle-device',generation:'1'},presentationEligibility:'notEligible'},
    {receiverId:'webcast',protocol:'webcast',session:{id:'ended-peer',generation:'1'},presentationEligibility:'notPresented'}
  );
  snapshot.presentation.appliedCapacity=2;
  snapshot.presentation.slots.push({occupied:false,slotId:1,bindingGeneration:'0'});
  const writes=[];const touchWrites=[];let operation;let hold=false;let peer;let timeoutNext=false;let currentCode='TEST';let inputMode='native';let gestureSettings={rightClick:'both',rightHoldMs:2000,scrollDirection:'reverse',feedback:true};const modeWrites=[];const masterWrites=[];let legacyInput=false,failInputReads=false;let masterEnabled=true;let masterRevision='0';
  let localCode='LAN1';
  const prefs={runtimeInstanceId:epoch,storeRevision:'9007199254740997',storageState:'loaded',supportsPersistence:true,backupAvailable:true,
    recoveredFromBackup:false,configured:{airplayName:'Saved fixture',airplayRandomPassword:true},
    applied:{airplayName:'NearCast browser fixture',airplayRandomPassword:true},persistedOverrides:{airplayName:'Saved fixture',airplayRandomPassword:true}};
  const advanceStore=()=>{prefs.storeRevision=String(BigInt(prefs.storeRevision)+1n);snapshot.presentationSettings.storeRevision=prefs.storeRevision;};
  await page.routeWebSocket(/^ws:\/\/127\.0\.0\.1:(18720|18724)\/$/, socket=>{
    peer=socket;
    socket.onMessage(raw=>{
      const request=JSON.parse(String(raw));
      if(request.op===2){socket.send(JSON.stringify({op:3,sid:'fixture-session',d:{}}));return;}
      if(request.op!==7)return;
      const {id,params}=request.d;let method=request.d.method;
      if(method.startsWith('nearcast.')){
        assert.equal(legacyInput,true,'only advertised legacy methods may be used');
        assert.equal('controlVersion' in params,false);assert.equal('runtimeInstanceId' in params,false);
        method=method.replace('nearcast.','cast.');
      }
      if(failInputReads&&['cast.getInputMode','cast.getTouchbackMaster'].includes(method)){
        socket.send(JSON.stringify({op:8,sid:'fixture-session',d:{id,status:{ok:false,code:10},result:{reason:'READ_FIXTURE_UNAVAILABLE'}}}));return;
      }
      let result;
      if(method==='cast.setMuted'&&timeoutNext){timeoutNext=false;writes.push({method,params});socket.send(JSON.stringify({op:8,sid:'fixture-session',d:{id,status:{ok:false,code:6,msg:'TIMEOUT'}}}));return;}

      if(method==='cast.getPinCodeConfig'){
        result=params.protocol==='webcast'
          ? {protocol:'webcast',enabled:true,backend:'cloud',hasPinCode:!!currentCode,pinCode:currentCode||undefined,
            backends:{cloud:{hasPinCode:!!currentCode,pinCode:currentCode||undefined},local:{hasPinCode:!!localCode,pinCode:localCode||undefined}}}
          : {protocol:'airplay',enabled:true,hasPinCode:true,pinCode:'1234'};
      }
      else if(method==='cast.getControlCapabilities')result=caps;
      else if(method==='cast.getStatus'){if(hold)return;result=snapshot;}
      else if(method==='cast.getReceiverSettings')result=structuredClone(prefs);
      else if(method==='cast.setReceiverSettings'||method==='cast.restoreReceiverSettings'){
        assert.equal(params.runtimeInstanceId,epoch);
        assert.equal(params.expectedStoreRevision,prefs.storeRevision);
        writes.push(structuredClone({method,params}));
        advanceStore();
        if(params.source==='defaults')prefs.persistedOverrides={};
        else if(params.source==='backup')prefs.persistedOverrides={airplayName:'Backup Room',airplayRandomPassword:true};
        else{
          assert.equal(params.persist,true);
          Object.assign(prefs.persistedOverrides,params.patch);
          for (const key of prefs.restartOnlyFields ?? []) if (key in params.patch) prefs.configured[key]=params.patch[key];
          prefs.pendingRestart=(prefs.restartOnlyFields ?? []).filter(key=>prefs.configured[key]!==prefs.applied[key]);
        }
        result={persistenceStatus:'stored',applicationStatus:params.patch?.airplayName?'pending':'pendingRestart',settings:structuredClone(prefs)};
      }
      else if(method==='cast.getControlOperation')result=operation;
      else if(method==='cast.getTouchbackMaster')result={enabled:masterEnabled,revision:masterRevision,...(legacyInput?{}:{runtimeInstanceId:epoch})};
      else if(method==='cast.setTouchbackMaster'){masterWrites.push(structuredClone(params));masterEnabled=params.enabled;masterRevision=String(BigInt(masterRevision)+1n);result={enabled:masterEnabled,revision:masterRevision,runtimeInstanceId:epoch};}
      else if(method==='cast.getInputMode')result={target:params.target,inputMode,gestureSettings,supported:true,gestureControlSupported:true,source:{platform:'windows',clientKind:'desktop',displaySurface:'monitor'},state:snapshot.touchback[0],switching:false};
      else if(method==='cast.setInputMode'){modeWrites.push(structuredClone(params));if(params.inputMode)inputMode=params.inputMode;if(params.gestureSettings)gestureSettings=params.gestureSettings;snapshot.touchback[0].revision=String(BigInt(snapshot.touchback[0].revision)+1n);result={target:params.target,inputMode,gestureSettings,state:snapshot.touchback[0],switching:false};}
      else {
        (method.startsWith('cast.setTouchback') ? touchWrites : writes).push(structuredClone({method,params}));
        operation={controlVersion:1,runtimeInstanceId:epoch,clientInstanceId:params.clientInstanceId,commandId:params.commandId,state:'applied'};
        if(method==='cast.setPresentationSettings'){
          Object.assign(snapshot.presentationSettings.configured,params.patch);
          snapshot.presentationSettings.settingsRevision=String(BigInt(snapshot.presentationSettings.settingsRevision)+1n);

          if(params.persist){
            Object.assign(snapshot.presentationSettings.persistedValues,params.patch);
            if(caps.methods.includes('cast.getReceiverSettings')){
              advanceStore();
              Object.assign(prefs.persistedOverrides,params.patch);
              snapshot.presentationSettings.pendingRestart.push(...Object.keys(params.patch));
            }
          }
        }
        if(method==='cast.setMuted')snapshot.audioPolicy.masterMuted=params.muted;
        if(method==='cast.setAirPlayName')snapshot.airplay.displayName=params.displayName;
        if(method==='cast.setTouchbackEnabled')Object.assign(snapshot.touchback[0],{controllerRequested:params.enabled,effectiveEnabled:false,acceptedInputTypes:[],lifecycleState:params.enabled?'opening':'closing'});
        if(method==='cast.setTouchbackResolutionPreference')snapshot.touchback[0].resolutionPreference=params.resolutionPreference;
        if(method==='cast.setPresentationFocus'){
          snapshot.presentation.layoutMode=params.display==='grid'?'grid':'presentation';
          snapshot.presentation.meeting.primary=params.display==='grid'?null:target.session;
          snapshot.presentation.meeting.view=params.display==='grid'?undefined:params.display;
          if(params.sidebarPage!==undefined)snapshot.presentation.meeting.sidebarPage=params.sidebarPage;
          snapshot.presentation.meeting.revision=String(BigInt(snapshot.presentation.meeting.revision)+1n);
          snapshot.controlSync.eventSequence=String(BigInt(snapshot.controlSync.eventSequence)+1n);
          snapshot.controlSync.revision=String(BigInt(snapshot.controlSync.revision)+1n);
          socket.send(JSON.stringify({op:6,d:{event:'cast.presentationChanged',data:{context:{controlVersion:1,runtimeInstanceId:epoch,eventSequence:snapshot.controlSync.eventSequence,revision:snapshot.controlSync.revision,partIndex:0,partCount:1,batchId:snapshot.controlSync.eventSequence},presentation:snapshot.presentation}}}));
        }
        result=method.startsWith('cast.setTouchback')?structuredClone(snapshot.touchback[0]):operation;
      }
      socket.send(JSON.stringify({op:8,sid:'fixture-session',d:{id,status:{ok:true},result}}));
    });
    socket.send(JSON.stringify({op:0,sid:'',d:{axtpVersion:'1.0'}}));
  });
  await page.goto('http://127.0.0.1:4179');
  const version = page.getByText('Debugger 1.0.12.987', {exact:true});
  await version.waitFor({state:'visible',timeout:3000});
  const openModule = name => page.getByRole('tablist', {name:'Receiver modules'}).getByRole('tab', {name, exact:true}).click();
  assert.equal(await page.locator('[data-apply]:enabled').count(),0);
  await page.locator('#endpointInput').fill('ws://127.0.0.1:18720/');
  await page.locator('#connectButton').click();
  await page.waitForFunction(count=>document.querySelectorAll('[data-apply]:enabled').length===count,Object.keys(values).length);
  assert.equal(await page.locator('.receiver-sidebar').getByRole('button',{name:'Refresh state'}).count(),1,
    'receiver refresh is available in the sidebar across modules');
  await openModule('Pairing codes');
  await page.waitForFunction(()=>document.querySelector('[data-code="webcast-cloud"]').textContent==='TEST');
  assert.equal(await page.locator('[data-code="webcast-local"]').textContent(),'LAN1');
  assert.equal(await page.locator('[data-code="airplay"]').textContent(),'1234');
  localCode='LAN2';
  peer.send(JSON.stringify({op:6,d:{event:'cast.pinCodeChanged',data:{config:{protocol:'webcast',backend:'cloud',hasPinCode:true,pinCode:currentCode},redactionRequired:true,changedFields:['backends']}}}));
  await page.waitForFunction(()=>document.querySelector('[data-code="webcast-local"]').textContent==='LAN2');
  assert.equal(await page.locator('[data-code="webcast-cloud"]').textContent(),'TEST','local code changes refresh alongside the selected cloud code');
  currentCode='NEXT';peer.send(JSON.stringify({op:6,d:{event:'cast.pinCodeChanged',data:{config:{protocol:'webcast',hasPinCode:true,pinCode:currentCode},redactionRequired:true,changedFields:['pinCode']}}}));
  await page.waitForFunction(()=>document.querySelector('[data-code="webcast-cloud"]').textContent==='NEXT');
  await page.locator('[data-workspace="protocol"]').click();await page.locator('#followLatestInput').uncheck();
  await page.locator('#logList [data-log-id]').filter({hasText:'cast.pinCodeChanged'}).first().click();
  const credentialFrame=await page.locator('#selectedView').textContent();
  assert.ok(credentialFrame.includes('[redacted]')&&!credentialFrame.includes('NEXT'),'actual event inspector stores a redacted copy');
  await page.locator('#methodInput').fill('cast.getPinCodeConfig');
  await page.locator('#paramsInput').fill('{"protocol":"webcast","includeSecret":true}');
  await page.locator('#sendEditedButton').click();
  await page.waitForFunction(()=>document.querySelector('#credentialQueryJson').textContent.includes('NEXT'));
  assert.equal(await page.locator('#credentialQueryResult').isVisible(),true,'explicit manual secret query is visibly answered in Protocol Lab');
  const queryGeometry=await page.evaluate(()=>{const panel=document.querySelector('.composer-panel').getBoundingClientRect(),result=document.querySelector('#credentialQueryResult').getBoundingClientRect(),send=document.querySelector('#sendEditedButton').getBoundingClientRect();return{panelBottom:panel.bottom,resultBottom:result.bottom,sendBottom:send.bottom,resultTop:result.top};});
  assert.ok(queryGeometry.resultBottom<=queryGeometry.panelBottom&&queryGeometry.sendBottom<=queryGeometry.resultTop,'explicit result and Send remain inside the composer without overlapping');
  assert.match(await page.locator('#editorFeedback').textContent(),/Current code is displayed below/);
  currentCode='';peer.send(JSON.stringify({op:6,d:{event:'cast.pinCodeChanged',data:{config:{protocol:'webcast',hasPinCode:false},changedFields:['pinCode']}}}));
  await page.waitForFunction(()=>document.querySelector('#credentialQueryJson').textContent.includes('"hasPinCode": false'));
  assert.equal((await page.locator('#credentialQueryJson').textContent()).includes('NEXT'),false,'expired code is removed from the explicit display');
  await page.locator('[data-workspace="receiver"]').click();
  assert.ok(await page.getByRole('tabpanel',{name:'Pairing codes'}).isVisible(),'workspace switches retain the last receiver module');
  assert.equal(await page.locator('[data-code="webcast-cloud"]').textContent(),'No active code');
  assert.equal(await page.locator('[data-code="webcast-local"]').textContent(),'LAN2','cloud code loss keeps the independent local code visible');
  await openModule('Remote control');
  assert.equal(await page.locator('.touchback-workspace').count(),1,'Touchback has a dedicated control-plane section');
  assert.equal(await page.locator('[data-touchback-target]').count(),1);
  assert.doesNotMatch(await page.locator('.touchback-workspace').innerText(),/select Touch or Mouse|mode selector/i,'control UI describes typed input without the retired mode workflow');
  assert.equal(await page.locator('[data-touchback-mode]').count(),0,'receiver has one input gate and no per-stream mode selector');
  assert.equal(await page.locator('.source-card .source-touchback').count(),0,'Touchback has one dedicated per-route control only');
  await page.waitForFunction(()=>document.querySelector('[data-touchback-toggle]')?.textContent.includes('Enable'));
  await page.waitForFunction(()=>document.querySelector('[data-touchback-input-mode]')?.disabled===false);
  assert.equal(await page.locator('[data-touchback-input-mode]').inputValue(),'native');
  await page.locator('[data-touchback-input-mode]').selectOption('touch-to-mouse');
  await page.waitForFunction(()=>document.querySelector('[data-touchback-input-mode]')?.value==='touch-to-mouse'&&document.querySelector('[data-touchback-input-mode]')?.disabled===false);
  assert.equal(modeWrites.length,1,'mode selector sends one explicit write');
  assert.deepEqual(modeWrites[0].target,snapshot.touchback[0].target,'mode write fences exact input target');
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-input-mode]')?.disabled===false);
  assert.equal(modeWrites.length,1,'state refresh never replays mode writes');
  assert.equal(await page.locator('[data-touchback-input-mode]').inputValue(),'touch-to-mouse','queried product mode survives state refresh');
  await page.locator('.touchback-gestures summary').click();
  assert.equal(await page.locator('[data-gesture-field=rightHoldMs]').inputValue(),'2000');
  assert.equal(await page.locator('[data-gesture-field=rightClick]').inputValue(),'both');
  assert.equal(await page.locator('[data-gesture-field=scrollDirection]').inputValue(),'reverse');
  assert.equal(await page.locator('[data-gesture-field=scrollSpeed]').inputValue(),'1');
  await page.locator('[data-touchback-target]').screenshot({path:'../build-touchback-msvc/na20-debug-20261110/gesture-settings-preview.png'});
  await page.locator('[data-gesture-field=rightClick]').selectOption('two-finger-tap');
  assert.equal(await page.locator('[data-gesture-field=rightHoldMs]').isDisabled(),true);
  await page.locator('[data-gesture-field=rightClick]').selectOption('long-press');
  assert.equal(await page.locator('[data-gesture-field=rightHoldMs]').isDisabled(),false);
  await page.locator('[data-gesture-field=rightHoldMs]').fill('1100');
  await page.locator('[data-gesture-field=scrollSpeed]').fill('3');
  await page.locator('[data-gesture-field=scrollDirection]').selectOption('reverse');
  await page.locator('[data-gesture-field=feedback]').uncheck();
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-input-mode]')?.disabled===false);
  assert.equal(await page.locator('[data-gesture-field=rightHoldMs]').inputValue(),'1100','refresh retains dirty gesture draft');
  assert.equal(modeWrites.length,1,'editing gestures never sends until Apply');
  await page.locator('[data-touchback-gestures]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-gestures]')?.disabled===true&&document.querySelector('[data-touchback-input-mode]')?.disabled===false);
  assert.equal(modeWrites.length,2,'Apply submits one explicit settings write');
  assert.equal(modeWrites[1].inputMode,undefined,'settings do not alter input mode');
  assert.deepEqual(modeWrites[1].gestureSettings,{rightClick:'long-press',rightHoldMs:1100,scrollDirection:'reverse',scrollSpeed:3,feedback:false});
  assert.deepEqual(modeWrites[1].target,snapshot.touchback[0].target,'gesture write fences current target');
  await page.locator('[data-gesture-field=rightHoldMs]').fill('500');
  assert.equal(await page.locator('[data-touchback-gestures]').isDisabled(),true,'right hold cannot precede drag readiness');
  await page.locator('[data-gesture-field=rightHoldMs]').fill('1100');

  const inputCard=await page.locator('[data-touchback-target]').elementHandle();
  await page.locator('[data-touchback-toggle]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-toggle]')?.textContent.includes('Cancel request'));
  assert.equal(touchWrites.at(-1).method,'cast.setTouchbackEnabled');
  assert.equal(touchWrites.at(-1).params.enabled,true);assert.equal('mode' in touchWrites.at(-1).params,false);
  assert.match(await page.locator('[data-touchback-target]').innerText(),/Not active/,'accepted intent is separate from native readiness');
  assert.equal(await inputCard.evaluate(node=>node.isConnected),true,'state refresh preserves the current card and keyboard focus');
  snapshot.touchback[0].receiverOptIn=false;
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-target]')?.textContent.includes('Receiver permission')&&document.querySelector('[data-touchback-toggle]')?.disabled===false);
  await page.locator('[data-touchback-toggle]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-phase]')?.textContent==='Stopping');
  assert.equal(touchWrites.at(-1).params.enabled,false,'permission revocation still allows an explicit stop');
  Object.assign(snapshot.touchback[0],{controllerRequested:false,lifecycleState:'cleanup_blocked',streamId:9});
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-toggle]')?.textContent==='Retry release');
  assert.equal(await page.locator('[data-touchback-toggle]').isEnabled(),true);
  delete snapshot.touchback[0].streamId;
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-toggle]')?.textContent==='Release on sender');
  assert.equal(await page.locator('[data-touchback-toggle]').isDisabled(),true);
  Object.assign(snapshot.touchback[0],{receiverOptIn:true,lifecycleState:'faulted',diagnosticReason:'NATIVE_GEOMETRY_UNAVAILABLE'});
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-target]')?.textContent.includes('capture geometry is not ready'));
  Object.assign(snapshot.touchback[0],{lifecycleState:'inactive',diagnosticReason:'DISABLED'});
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-phase]')?.textContent==='Off');
  const qualityWrites=touchWrites.length;
  await page.locator('[data-touchback-resolution]').selectOption('prefer1080p');
  await page.waitForFunction(()=>document.querySelector('[data-touchback-resolution]')?.disabled===false);
  assert.equal(touchWrites.length,qualityWrites+1,'advertised quality option sends exactly one explicit write');
  assert.equal(touchWrites.at(-1).params.resolutionPreference,'prefer1080p');
  caps.methods=caps.methods.filter(method=>method!=='cast.setTouchbackResolutionPreference');
  Object.assign(snapshot.touchback[0],{resolutionPreference:'inherit',resolutionState:'inherit'});
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-resolution]')?.closest('label')?.hidden===true);
  assert.match(await page.locator('[data-touchback-target]').innerText(),/Video quality: Follows the shared source/);
    await page.waitForFunction(()=>document.querySelector('[data-touchback-master]').disabled===false);
  await page.locator('[data-touchback-master]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-master]').textContent.includes('Off')&&!document.querySelector('[data-touchback-master]').disabled);
  assert.equal(masterWrites.length,1);assert.equal(masterWrites[0].controlVersion,1);assert.equal(masterWrites[0].runtimeInstanceId,epoch);
  masterEnabled=true;masterRevision=String(BigInt(masterRevision)+1n);
  peer.send(JSON.stringify({op:6,d:{event:'cast.touchbackMasterChanged',data:{state:{enabled:true,revision:masterRevision,runtimeInstanceId:epoch}}}}));
  await page.waitForFunction(()=>document.querySelector('[data-touchback-master]').textContent.includes('On')&&!document.querySelector('[data-touchback-master]').disabled);
  assert.equal(masterWrites.length,1,'master events and resnapshot cannot replay writes');
  assert.equal(modeWrites[0].controlVersion,1);assert.equal(modeWrites[0].runtimeInstanceId,epoch);
  if(process.env.NEARCAST_UI_ARTIFACTS){
  const out=process.env.NEARCAST_UI_ARTIFACTS;await mkdir(out,{recursive:true});
    await page.locator('.touchback-workspace').screenshot({path:path.join(out,'touchback-console-desktop.png')});
    await page.setViewportSize({width:390,height:844});
    assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),true,'small control console has no horizontal overflow');
    await page.locator('.touchback-workspace').screenshot({path:path.join(out,'touchback-console-mobile.png')});
    await page.setViewportSize({width:1280,height:900});
  }
  await openModule('Overview');
  assert.equal(await page.locator('.source-card').count(),1);
  assert.equal(await page.locator('.receiver-overview > div').first().locator('strong').innerText(),'1 / 2','summary counts occupied sharing slots, not idle devices or session history');
  assert.equal(await page.locator('.source-count').innerText(),'1','summary and source cards use the same sharing-source population');
  assert.equal(writes.length,0);
  await openModule('Receiver settings');
  await page.locator('[data-group="Canvas"]').click();
  const settingsPanel=page.getByRole('tabpanel',{name:'Receiver settings'});
  const settingsBody=settingsPanel.locator('.receiver-module-content');
  const settingsTabs=settingsPanel.getByRole('navigation',{name:'Settings groups'});
  const viewport=page.viewportSize();
  await page.setViewportSize({width:960,height:600});
  const tabsBefore=await settingsTabs.boundingBox();
  assert.ok(await settingsBody.evaluate(body=>{
    body.scrollTop=body.scrollHeight;
    return body.scrollTop>0;
  }),'the settings body actually scrolls at a shorter window height');
  assert.deepEqual(await settingsTabs.boundingBox(),tabsBefore,'settings categories sit outside the scrolling settings body');
  assert.ok(tabsBefore.y+tabsBefore.height<=(await settingsBody.boundingBox()).y,
    'tabs reserve their own space above the settings scrollport');
  await settingsBody.evaluate(body=>body.scrollTop=0);
  await page.setViewportSize(viewport);
  assert.equal(await page.locator('[data-field="baseWidth"] input').getAttribute('max'),'1920');
  assert.equal(await page.locator('[data-field="maxHeight"] input').getAttribute('max'),'1080');
  assert.equal(await page.locator('[data-field="canvasMode"]').isVisible(),true);
  assert.equal(await page.locator('[data-field="baseWidth"] input').inputValue(),'1280');
  await page.locator('[data-field="baseWidth"] input').fill('1920');
  await page.locator('[data-apply="baseWidth"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="baseWidth"] .setting-values').textContent.includes('Configured: 1920'));
  assert.deepEqual(writes[0].params.patch,{baseWidth:1920});
  await page.locator('[data-group="Next startup"]').click();
  await page.locator('[data-field="capacity"] select').selectOption('4');
  await openModule('WebCast backend');
  await openModule('Receiver settings');
  assert.equal(await page.locator('[data-field="capacity"] select').inputValue(),'4','module switches retain an unsent settings draft');
  await page.locator('[data-console-persist]').check();
  assert.equal(writes.length,1,'editing is not a mutation');
  await page.locator('[data-apply="capacity"]').click();
  await page.waitForFunction(()=>document.querySelector('.startup-command').textContent.includes('--capacity 4'));
  assert.equal(writes.length,1,'startup-only preview never mutates the running receiver');
  assert.match(await page.locator('[data-field="capacity"] .setting-values').innerText(),/Configured: 2.*Applied: 2.*Startup: 2/);
  await page.locator('[data-group="Layout & audio"]').click();
  await page.locator('[data-field="contentAdaptation"] select').selectOption('"fixed"');
  await page.locator('[data-apply="contentAdaptation"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="contentAdaptation"] .setting-values').textContent.includes('Configured: fixed'));
  assert.equal(writes.length,2);assert.deepEqual(writes[1].params.patch,{contentAdaptation:'fixed'});assert.equal(writes[1].params.persist,true);
  assert.equal(writes[1].params.expectedSettingsRevision,'9007199254740994');
  await openModule('Overview');
  await page.locator('[data-source-action="audio"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-source-action="stop"]').disabled===false);
  assert.deepEqual(writes[2].params.target,target,'target fences retain decimal uint64 strings');
  await page.locator('[data-source-action="stop"]').click();assert.equal(writes.length,3,'stop requires confirmation');
  await page.locator('[data-cancel-stop]').click();assert.equal(writes.length,3);
  assert.match(await page.locator('.presentation-state').innerText(),/Layout: grid/);
  await page.locator('[data-source-action="focus"]').click();
  await page.waitForFunction(()=>document.querySelector('.presentation-state').textContent.includes('View: sidebar')&&!document.querySelector('[data-presentation-view="focus"]').disabled);
  assert.deepEqual(writes[3].params.target,target);assert.equal(writes[3].params.expectedMeetingRevision,'23');
  await openModule('Layout & view');
  await page.locator('[data-presentation-view="focus"]').click();
  await page.waitForFunction(()=>document.querySelector('.presentation-state').textContent.includes('View: focus')&&!document.querySelector('[data-presentation-view="sidebar"]').disabled);
  assert.equal(writes[4].params.display,'focus');
  await page.locator('[data-presentation-view="sidebar"]').click();
  await page.waitForFunction(()=>document.querySelector('.presentation-state').textContent.includes('View: sidebar')&&!document.querySelector('[data-presentation-page="1"]').disabled);
  await page.locator('[data-presentation-page="1"]').click();
  await page.waitForFunction(()=>document.querySelector('.presentation-state').textContent.includes('Page: 2/2')&&!document.querySelector('[data-presentation-view="grid"]').disabled);
  assert.equal(writes[6].params.sidebarPage,1);
  await page.locator('[data-presentation-view="grid"]').click();
  await page.waitForFunction(()=>document.querySelector('.presentation-state').textContent.includes('Layout: grid'));
  assert.equal(writes.length,8);assert.equal(writes[7].params.display,'grid');
  await page.locator('.presentation-events summary').click();
  assert.equal(await page.locator('.presentation-event-list li').count(),5);
  assert.match(await page.locator('.presentation-event-list').innerText(),/cast.presentationChanged/);
  await openModule('Overview');
  await page.locator('[data-global-action="mute"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-global-action="mute"]').textContent.includes('Unmute'));
  assert.deepEqual(writes.at(-1),{method:'cast.setMuted',params:{muted:true}});
  await page.locator('[data-global-action="mute"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-global-action="mute"]').textContent.includes('Mute all'));
  await openModule('AirPlay');
  assert.match(await page.locator('.airplay-state').innerText(),/published/);
  await page.locator('[data-airplay-name]').fill('NearCast renamed fixture');await page.locator('[data-airplay-rename]').click();
  await page.waitForFunction(()=>document.querySelector('[data-airplay-rename]').disabled===false);
  assert.equal(writes.at(-1).method,'cast.setAirPlayName');
  await openModule('Overview');
  await page.locator('[data-global-action="stop-all"]').click();assert.equal(writes.length,11,'stop-all first click only confirms');
  await page.locator('[data-global-action="stop-all"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-global-action="stop-all"]').disabled===false);
  assert.equal(writes.at(-1).method,'cast.stopSession');assert.equal(writes.length,12);
  timeoutNext=true;await page.locator('[data-global-action="mute"]').click();
  await page.waitForFunction(()=>document.querySelector('.console-operation').textContent.includes('Result unknown'));
  assert.equal(writes.length,13,'a canonical error frame without a result body never triggers replay');
  assert.equal(await page.locator('[data-apply]:enabled').count(),0,'unknown legacy result requires resynchronization');
  await page.locator('[data-refresh]').click();await page.waitForFunction(count=>document.querySelectorAll('[data-apply]:enabled').length===count,Object.keys(values).length);
  snapshot.presentationSettings.lockedFields=['capacity'];
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('[data-apply="capacity"]').disabled);
  assert.match(await page.locator('[data-field="capacity"] .setting-flags').innerText(),/Locked/);
  // A partial feature commit invalidates the whole UI until a complete snapshot arrives.
  hold=true;
  const nextSequence=String(BigInt(snapshot.controlSync.eventSequence)+1n);
  peer.send(JSON.stringify({op:6,d:{event:'cast.sessionsChanged',data:{context:{controlVersion:1,runtimeInstanceId:epoch,eventSequence:nextSequence,revision:snapshot.controlSync.revision,partIndex:0,partCount:2,batchId:'11'},sessions:[]}}}));
  await page.waitForFunction(()=>document.querySelectorAll('[data-apply]:enabled').length===0);
  assert.equal(writes.length,13);
  await openModule('Layout & view');
  assert.match(await page.locator('.presentation-state').innerText(),/Synchronizing/);
  assert.match(await page.locator('.presentation-event-list').innerText(),/Waiting for complete state/);
  assert.equal(await page.locator('[data-workspace="protocol"]').count(),1,'manual protocol workspace is always discoverable');
  assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth>innerWidth),false,'no horizontal overflow');
  assert.equal(await page.evaluate(()=>document.querySelector('.console-operation').getBoundingClientRect().top>=document.querySelector('.console-columns').getBoundingClientRect().bottom),true,'operation result never overlaps AirPlay or source actions');
  hold=false;snapshot.controlSync.eventSequence=String(BigInt(nextSequence)+1n);snapshot.presentationSettings.appliedControlRevision=snapshot.controlSync.revision;
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(count=>document.querySelectorAll('[data-apply]:enabled').length===count,Object.keys(values).length-1);
  // Failed policy reads are visible and retryable, never recast as a web/unsupported source.
  snapshot.touchback[0].controllerRequested=false;snapshot.touchback[0].receiverOptIn=false;snapshot.touchback[0].lifecycleState='inactive';
  failInputReads=true;
  await openModule('Remote control');
  await page.locator('[data-touchback-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('.touchback-master-status').textContent.includes('READ_FIXTURE_UNAVAILABLE'));
  await page.waitForFunction(()=>document.querySelector('.touchback-feedback').textContent.includes('READ_FIXTURE_UNAVAILABLE'));
  assert.equal(await page.locator('[data-touchback-input-mode]').isVisible(),true,'mode selector stays discoverable on read failure');
  assert.equal(await page.locator('[data-touchback-input-mode]').isDisabled(),true);
  assert.equal(await page.locator('[data-touchback-input-mode]').inputValue(),'unknown');
  assert.doesNotMatch(await page.locator('[data-touchback-target]').innerText(),/仅支持.*原生客户端/,'failed read must not fabricate source classification');
  failInputReads=false;legacyInput=true;
  caps.methods=caps.methods.map(name=>/cast\.(getInputMode|setInputMode|getTouchbackMaster|setTouchbackMaster)$/.test(name)?name.replace('cast.','nearcast.'):name);
  await page.locator('[data-touchback-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-master]').disabled===false&&document.querySelector('[data-touchback-input-mode]').disabled===false);
  await page.locator('[data-touchback-input-mode]').selectOption('native');
  await page.waitForFunction(()=>document.querySelector('[data-touchback-input-mode]').value==='native'&&!document.querySelector('[data-touchback-input-mode]').disabled);
  await page.locator('[data-touchback-master]').click();
  await page.waitForFunction(()=>document.querySelector('[data-touchback-master]').textContent.includes('Off')&&!document.querySelector('[data-touchback-master]').disabled);
  assert.equal(masterWrites.length,2,'one explicit legacy master mutation');
  assert.equal(modeWrites.length,3,'one explicit legacy policy mutation');
  assert.equal('runtimeInstanceId' in modeWrites.at(-1),false,'legacy request preserves historical fields');
  // A receiver without the policy methods shows the missing capability instead of silently hiding everything.
  caps.methods=caps.methods.filter(name=>!name.startsWith('nearcast.'));
  await page.locator('[data-touchback-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('.touchback-master-status').textContent.includes('未宣告'));
  assert.match(await page.locator('.touchback-feedback').innerText(),/未宣告/);
  assert.equal(writes.length,13,'older receivers keep their preview and temporary rename');

  await openModule('Receiver settings');
  await page.locator('[data-group="Next startup"]').click();
  const portRow=page.locator('[data-receiver-control="controlPort"]');
  const portEditor=portRow.locator('input');
  const lanEditor=page.locator('[data-receiver-control="controlListenOnLan"] select');
  assert.equal(await portRow.isVisible(),true,'an older RX still shows where WS port settings belong');
  assert.equal(await portEditor.isDisabled(),true,'an older RX cannot save the endpoint');
  assert.match(await portRow.locator('.setting-values').textContent(),/Default: 7020/);
  assert.match(await page.locator('[data-control-endpoint-status]').textContent(),/does not support/);

  caps.methods.push('cast.getReceiverSettings','cast.setReceiverSettings','cast.restoreReceiverSettings');
  snapshot.presentationSettings.lockedFields=['profileHint'];
  snapshot.presentationSettings.storeRevision=prefs.storeRevision;
  await page.locator('[data-refresh]').click();
  await openModule('Receiver settings');
  await page.locator('[data-group="Next startup"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="capacity"] .setting-flags').textContent.includes('Locked')===false);
  assert.equal(await page.locator('[data-apply="capacity"]').textContent(),'Save for next launch');
  await page.waitForFunction(()=>document.querySelector('[data-rx-restore="backup"]')?.disabled===false);
  assert.equal(writes.length,13,'discovering stored preferences sends no writes');
  await page.locator('[data-field="capacity"] select').selectOption('9');
  await page.locator('[data-apply="capacity"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="capacity"] .setting-values').textContent.includes('Saved: 9'));
  assert.deepEqual(writes.at(-1).params.patch,{capacity:9});
  assert.equal(writes.at(-1).params.persist,true,'a next-launch setting must survive restart');
  await page.locator('[data-field="enabledProtocols"] input[value="webcast"]').uncheck();
  await page.locator('[data-apply="enabledProtocols"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="enabledProtocols"] .setting-values').textContent.includes('Saved: airplay, hid'));
  assert.deepEqual(writes.at(-1).params.patch,{enabledProtocols:['airplay','hid']});
  await openModule('AirPlay');
  await page.waitForFunction(()=>!document.querySelector('[data-airplay-rename]').disabled);
  assert.equal(await page.locator('[data-airplay-name]').inputValue(),'Saved fixture');
  await page.locator('[data-airplay-name]').fill('Next restart room');
  await page.locator('[data-airplay-rename]').click();
  await page.waitForFunction(()=>document.querySelector('.console-operation').textContent.includes('stored')&&!document.querySelector('[data-airplay-name]').disabled);
  assert.deepEqual(writes.at(-1),{method:'cast.setReceiverSettings',params:{runtimeInstanceId:epoch,expectedStoreRevision:'9007199254740999',persist:true,patch:{airplayName:'Next restart room'}}});
  await page.locator('[data-airplay-password-policy]').selectOption('false');
  await page.locator('[data-airplay-save-password]').click();
  await page.waitForFunction(()=>document.querySelector('.console-operation').textContent.includes('Restart pending')&&!document.querySelector('[data-airplay-save-password]').disabled);
  assert.deepEqual(writes.at(-1).params.patch,{airplayRandomPassword:false});
  assert.match(await page.locator('.password-policy').textContent(),/Current: On.*Saved: Off/);
  await openModule('Receiver settings');
  await page.locator('[data-rx-restore="backup"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-airplay-name]').value==='Backup Room'&&!document.querySelector('[data-rx-restore="defaults"]').disabled);
  assert.equal(writes.at(-1).params.source,'backup');
  await page.locator('[data-rx-restore="defaults"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-airplay-name]').value===''&&!document.querySelector('[data-rx-restore="defaults"]').disabled);
  assert.equal(writes.at(-1).params.source,'defaults');
  assert.match(await page.locator('.console-operation').textContent(),/Restart pending/);

  caps.presentationSettings.supportsPersistence=false;prefs.supportsPersistence=false;
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('.settings-help').textContent.includes('read-only'));
  assert.equal(await page.locator('[data-rx-restore="defaults"]').isDisabled(),true);
  assert.equal(await page.locator('[data-apply="capacity"]').isDisabled(),true);
  await page.waitForFunction(()=>document.querySelector('[data-airplay-rename]').textContent==='Rename for this run'&&!document.querySelector('[data-airplay-rename]').disabled,undefined,{timeout:2500});
  assert.equal(writes.length,19,'read-only mode sends no extra requests that change settings');
  await page.locator('[data-group="Window"]').click();
  assert.equal(await page.locator('[data-apply="topBarTrigger"]').isDisabled(),true);
  const windowDefaults={topBarTrigger:'canvas-click',topBarShowLayout:true,topBarShowDebug:false,topBarShowMinimize:false,
    topBarShowMaximize:false,topBarShowCastCode:false,topBarShowBackground:false,startupWindowMode:'fullscreen'};
  caps.presentationSettings.fields.push(...Object.keys(windowDefaults));
  caps.presentationSettings.supportsPersistence=true;prefs.supportsPersistence=true;
  for(const key of ['configured','applied','persistedValues'])
    Object.assign(snapshot.presentationSettings[key],windowDefaults);
  snapshot.presentationSettings.activeStartup.startupWindowMode='fullscreen';
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(()=>!document.querySelector('[data-apply="topBarTrigger"]').disabled);
  const saveChanges = page.locator('[data-console-persist]');
  assert.equal(await saveChanges.isChecked(),true,'a read-only connection does not clear the selected save policy');
  assert.equal(await page.locator('[data-apply="topBarTrigger"]').textContent(),'Apply & save');
  assert.equal(await page.locator('[data-field="topBarTrigger"] select').inputValue(),'"canvas-click"');
  assert.match(await page.locator('[data-field="topBarTrigger"] option:checked').textContent(),/Auto-hide after 4 s idle/);
  await page.locator('[data-field="topBarTrigger"] select').selectOption('"top-click"');
  await page.locator('[data-apply="topBarTrigger"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="topBarTrigger"] .setting-values').textContent.includes('Configured: top-click'));
  assert.deepEqual(writes.at(-1).params.patch,{topBarTrigger:'top-click'});
  assert.equal(writes.at(-1).params.persist,true);
  assert.match(await page.locator('[data-field="topBarTrigger"] .setting-values').textContent(),/Saved: top-click/);
  await saveChanges.uncheck();
  await page.locator('[data-field="topBarShowCastCode"] select').selectOption('true');
  await page.locator('[data-apply="topBarShowCastCode"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="topBarShowCastCode"] .setting-values').textContent.includes('Configured: On'));
  assert.deepEqual(writes.at(-1).params.patch,{topBarShowCastCode:true});
  assert.equal(writes.at(-1).params.persist,false,'the unchecked preference keeps live changes temporary');
  assert.match(await page.locator('[data-field="topBarShowCastCode"] .setting-values').textContent(),/Saved: Off/);
  await page.locator('[data-field="startupWindowMode"] select').selectOption('"windowed"');
  await page.locator('[data-apply="startupWindowMode"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="startupWindowMode"] .setting-flags').textContent.includes('Restart pending'));
  assert.deepEqual(writes.at(-1).params.patch,{startupWindowMode:'windowed'});
  assert.equal(writes.at(-1).params.persist,true);
  await saveChanges.check();
  const writeCount = writes.length;
  await page.reload();
  await openModule('Receiver settings');
  await page.locator('[data-group="Window"]').click();
  assert.equal(await saveChanges.isChecked(),true,'reopening the debugger remembers the save policy');
  assert.equal(await saveChanges.isDisabled(),true);
  assert.match(await page.locator('.settings-help').textContent(),/Connect to the receiver/);
  assert.equal(await page.locator('[data-field="topBarTrigger"] select').inputValue(),'','disconnected fields do not display an unconfirmed value');
  assert.doesNotMatch(await page.locator('[data-field="topBarTrigger"] .setting-flags').textContent(),/Not supported/);
  await page.locator('#connectButton').click();
  await page.waitForFunction(()=>!document.querySelector('[data-console-persist]').disabled);
  assert.equal(await page.locator('[data-apply="topBarTrigger"]').textContent(),'Apply & save');
  assert.equal(await page.locator('[data-field="topBarTrigger"] select').inputValue(),'"top-click"');
  assert.match(await page.locator('[data-field="startupWindowMode"] .setting-values').textContent(),/Saved: windowed/);
  assert.equal(writes.length,writeCount,'reopening and connecting reads the receiver without replaying writes');
  prefs.restartOnlyFields=['controlPort','controlListenOnLan'];
  Object.assign(prefs.configured,{controlPort:7020,controlListenOnLan:false});
  Object.assign(prefs.applied,{controlPort:18720,controlListenOnLan:false});
  await page.locator('[data-refresh]').click();
  await page.locator('[data-group="Next startup"]').click();
  await page.waitForFunction(()=>!document.querySelector('[data-receiver-control="controlPort"] input').disabled);
  assert.equal(await portEditor.inputValue(),'7020','the receiver default is a real editable setting');
  assert.match(await portRow.locator('.setting-values').textContent(),/Active: 18720 · Next launch: 7020/);
  await page.getByRole('tab',{name:/Protocol Lab/}).click();
  await page.getByRole('button',{name:/Set WS debugger port/}).click();
  assert.equal(await page.locator('#methodInput').inputValue(),'cast.setReceiverSettings');
  assert.deepEqual(JSON.parse(await page.locator('#paramsInput').inputValue()),{
    persist:true,patch:{controlPort:7020},runtimeInstanceId:prefs.runtimeInstanceId,expectedStoreRevision:prefs.storeRevision
  });
  assert.equal(writes.length,writeCount,'choosing a template prepares the request without sending it');
  await page.getByRole('tab',{name:'Receiver',exact:true}).click();
  await portEditor.fill('18724');
  await page.locator('[data-save-receiver-control="controlPort"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-receiver-control="controlPort"] .setting-values').textContent.includes('Next launch: 18724'));
  assert.deepEqual(writes.at(-1).params.patch,{controlPort:18724});
  assert.equal(writes.at(-1).params.persist,true);
  assert.match(await page.locator('[data-receiver-control="controlPort"] .setting-values').textContent(),/Active: 18720/);
  await lanEditor.selectOption('true');
  await page.locator('[data-save-receiver-control="controlListenOnLan"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-receiver-control="controlListenOnLan"] .setting-values').textContent.includes('Next launch: On'));
  assert.deepEqual(writes.at(-1).params.patch,{controlListenOnLan:true});
  assert.equal(writes.at(-1).params.persist,true);
  assert.equal(await page.locator('#endpointInput').inputValue(),'ws://127.0.0.1:18720/','saving does not reconnect the current session');
  const out=process.env.NEARCAST_UI_ARTIFACTS;
  if (out) {
    await mkdir(out,{recursive:true});
    await page.screenshot({path:path.join(out,'receiver-settings.png')});
    await openModule('Overview');
    await page.screenshot({path:path.join(out,'control-console.png')});
  }
  await openModule('Receiver settings');
  const restartDialog=page.getByRole('dialog',{name:'Restart receiver'});
  assert.equal(await restartDialog.isVisible(),false,'restart preview does not occupy space while idle');
  assert.equal(await settingsPanel.locator('header').getByRole('button',{name:'Restart receiver…',exact:true}).count(),1);
  await page.locator('[data-plan-restart]').click();
  await restartDialog.locator('[data-confirm-restart]').waitFor();
  assert.equal(await page.locator('[data-restart-command]').textContent(),commandLine);
  assert.match(await page.locator('[data-restart-notice]').textContent(), /0\.0\.0\.0:18724/);
  const targetEndpoint={address:'127.0.0.1',port:18720};
  assert.deepEqual(restartCalls,[{method:'receiver_restart_plan',args:targetEndpoint}]);
  await page.locator('[data-cancel-restart]').click();
  assert.equal(await restartDialog.isVisible(),false);
  assert.equal(await page.locator('[data-restart-command]').isVisible(),false);
  assert.equal(restartCalls.length,1,'canceling a restart only discards its preview');
  await page.locator('[data-plan-restart]').click();
  await page.locator('[data-confirm-restart]').click();
  await page.waitForFunction(()=>document.querySelector('[data-restart-status]').textContent.includes('restarted and connected'));
  assert.deepEqual(restartCalls.at(-1),{method:'restart_receiver',args:{...targetEndpoint,expected:plan}});
  assert.equal(await page.locator('#endpointInput').inputValue(),'ws://127.0.0.1:18724/','reconnect uses the verified replacement port');
  assert.equal(await page.locator('[data-restart-command]').textContent(),commandLine);
  await restartDialog.getByRole('button',{name:'Close',exact:true}).click();
  await page.locator('[data-plan-local-restart]').click();
  await page.locator('[data-confirm-restart]').waitFor();
  assert.deepEqual(restartCalls.at(-1),{method:'receiver_restart_plan',args:{...targetEndpoint,port:18724,localOnly:true}});
  assert.match(await page.locator('[data-restart-command]').textContent(),/--control-bind 127\.0\.0\.1/);
  await page.locator('[data-cancel-restart]').click();
  await page.locator('#disconnectButton').click();
  await page.waitForFunction(()=>document.querySelector('#credentialQueryResult').hidden&&document.querySelector('#credentialQueryJson').textContent==='');
  assert.ok(await version.isVisible(),'the build version is independent of the connected receiver');
  await page.getByRole('tab', {name:'Tools',exact:true}).click();
  await page.getByText('Launch options', {exact:true}).click();
  const savedStartup = page.getByRole('region', {name:'Saved startup preferences'});
  await savedStartup.waitFor();
  assert.equal(await savedStartup.locator('[data-saved-startup="capacity"]').textContent(),'4');
  assert.match(await savedStartup.locator('[data-saved-startup="endpoint"]').textContent(), /18724 · Local network/);
  assert.equal(await savedStartup.locator('[data-launch-settings-file]').textContent(),launchConfiguration.settingsFile);
  assert.equal(await page.getByText('Presets for older receivers', {exact:true}).isVisible(),false);
  await page.getByLabel('Override WS settings for this launch').check();
  const toolsPort = page.getByRole('tabpanel', {name:'Tools',exact:true}).getByLabel('WS debugger port', {exact:true});
  await toolsPort.fill('18729');
  await page.getByRole('tab', {name:'Receiver',exact:true}).click();
  launchConfiguration.capacity=9;
  await page.getByRole('tab', {name:'Tools',exact:true}).click();
  await page.waitForFunction(() => document.querySelector('[data-saved-startup="capacity"]').textContent === '9');
  assert.equal(localInspections,2,'returning to Tools reads the current receiver preferences');
  assert.equal(await toolsPort.inputValue(),'18729','refresh leaves a one-time override draft intact');
  assert.deepEqual(errors,[]);
  console.log('PASS: console DOM/AXTP, presentation settings, startup saves and restart, AirPlay policy, backup/default restore, read-only and historical receiver compatibility.');
} finally {await browser?.close();await server.close();}
