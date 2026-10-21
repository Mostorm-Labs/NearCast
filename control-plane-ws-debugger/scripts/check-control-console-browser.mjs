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
  const target={session:{id:'fixture-airplay',generation:'18446744073709551614'},slotId:0,bindingGeneration:'9007199254740993',lifecycleGeneration:'12'};
  const values={layoutMode:'auto-fit-content',audioControlMode:'manual',audioMixMode:'exclusive',capacity:2,enabledProtocols:['hid','airplay','webcast'],profileHint:'unified',presentationEnabled:true,presentationMode:'manual',presentationSidebar:'right',presentationAudioFollow:true};
  const caps={runtimeInstanceId:epoch,supportedControlVersions:[1],methods:['cast.setPresentationSettings','cast.stopPresentation','cast.setSessionAudioEnabled','cast.setPresentationFocus','cast.getControlOperation'],events:[],audioPolicy:{supportsPerSessionEnable:true},presentationSettings:{fields:Object.keys(values),supportsPersistence:true},meetingPresentation:{}};
  const snapshot={controlSync:{controlVersion:1,runtimeInstanceId:epoch,revision:'9007199254740993',eventSequence:'10'},receivers:[{receiverId:'airplay',protocol:'airplay',state:'ready'}],sessions:[{receiverId:'airplay',protocol:'airplay',session:target.session}],presentation:{lifecycleGeneration:'12',slots:[{occupied:true,slotId:0,bindingGeneration:target.bindingGeneration,target}],meeting:{revision:'23',primary:null,sidebarPageCount:1}},audioPolicy:{enabledSessions:[]},window:{},presentationSettings:{settingsRevision:'9007199254740993',settingsEventSequence:'20',lockedFields:[],configured:{...values},applied:{...values},activeStartup:{...values},persistedValues:{...values},pendingRestart:[],unsavedFields:[],unappliedFields:[],storageState:'ready',storeRevision:'5',appliedControlRevision:'9007199254740993'}};
  const writes=[];let operation;let hold=false;let peer;
  await page.routeWebSocket('ws://127.0.0.1:18720/', socket=>{
    peer=socket;
    socket.onMessage(raw=>{
      const request=JSON.parse(String(raw));
      if(request.op===2){socket.send(JSON.stringify({op:3,sid:'fixture-session',d:{}}));return;}
      if(request.op!==7)return;
      const {id,method,params}=request.d;
      let result;
      if(method==='cast.getControlCapabilities')result=caps;
      else if(method==='cast.getStatus'){if(hold)return;result=snapshot;}
      else if(method==='cast.getControlOperation')result=operation;
      else {
        writes.push(structuredClone({method,params}));
        operation={controlVersion:1,runtimeInstanceId:epoch,clientInstanceId:params.clientInstanceId,commandId:params.commandId,state:'applied'};
        if(method==='cast.setPresentationSettings'){
          Object.assign(snapshot.presentationSettings.configured,params.patch);
          snapshot.presentationSettings.settingsRevision=String(BigInt(snapshot.presentationSettings.settingsRevision)+1n);
          snapshot.presentationSettings.pendingRestart=['capacity'];
          if(params.persist)Object.assign(snapshot.presentationSettings.persistedValues,params.patch);
        }
        result=operation;
      }
      socket.send(JSON.stringify({op:8,sid:'fixture-session',d:{id,status:{ok:true},result}}));
    });
    socket.send(JSON.stringify({op:0,sid:'',d:{axtpVersion:'1.0'}}));
  });
  await page.goto('http://127.0.0.1:4179');
  assert.equal(await page.locator('[data-apply]:enabled').count(),0);
  await page.locator('#endpointInput').fill('ws://127.0.0.1:18720/');
  await page.locator('#connectButton').click();
  await page.waitForFunction(()=>document.querySelectorAll('[data-apply]:enabled').length===10);
  assert.equal(await page.locator('.source-card').count(),1);
  assert.equal(writes.length,0);
  await page.locator('[data-group="Next startup"]').click();
  await page.locator('[data-field="capacity"] select').selectOption('4');
  await page.locator('[data-console-persist]').check();
  assert.equal(writes.length,0,'editing is not a mutation');
  await page.locator('[data-apply="capacity"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="capacity"] .setting-values').textContent.includes('Configured: 4'));
  assert.equal(writes.length,1);assert.deepEqual(writes[0].params.patch,{capacity:4});assert.equal(writes[0].params.persist,true);
  assert.equal(writes[0].params.expectedSettingsRevision,'9007199254740993');
  assert.match(await page.locator('[data-field="capacity"] .setting-values').innerText(),/Applied: 2.*Saved: 4.*Startup: 2/);
  assert.match(await page.locator('[data-field="capacity"] .setting-flags').innerText(),/Restart pending/);
  await page.locator('[data-source-action="audio"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-source-action="stop"]').disabled===false);
  assert.deepEqual(writes[1].params.target,target,'target fences retain decimal uint64 strings');
  await page.locator('[data-source-action="stop"]').click();assert.equal(writes.length,2,'stop requires confirmation');
  await page.locator('[data-cancel-stop]').click();assert.equal(writes.length,2);
  snapshot.presentationSettings.lockedFields=['capacity'];
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(()=>document.querySelector('[data-apply="capacity"]').disabled);
  assert.match(await page.locator('[data-field="capacity"] .setting-flags').innerText(),/Locked/);
  // A partial feature commit invalidates the whole UI until a complete snapshot arrives.
  hold=true;
  peer.send(JSON.stringify({op:6,d:{event:'cast.sessionsChanged',data:{context:{controlVersion:1,runtimeInstanceId:epoch,eventSequence:'11',revision:'9007199254740994',partIndex:0,partCount:2,batchId:'11'},sessions:[]}}}));
  await page.waitForFunction(()=>document.querySelectorAll('[data-apply]:enabled').length===0);
  assert.equal(writes.length,2);
  assert.equal(await page.locator('.advanced-workspace').getAttribute('open'),null,'raw inspector is collapsed');
  assert.equal(await page.evaluate(()=>document.documentElement.scrollWidth>innerWidth),false,'no horizontal overflow');
  hold=false;snapshot.controlSync.eventSequence='12';snapshot.controlSync.revision='9007199254740994';snapshot.presentationSettings.appliedControlRevision='9007199254740994';
  await page.locator('[data-refresh]').click();
  await page.waitForFunction(()=>document.querySelectorAll('[data-apply]:enabled').length===9);
  const out=process.env.NEARCAST_UI_ARTIFACTS;
  if(out){await mkdir(out,{recursive:true});await page.screenshot({path:path.join(out,'control-console.png'),fullPage:true});}
  await page.locator('#disconnectButton').click();
  assert.equal(writes.length,2);assert.deepEqual(errors,[]);
  console.log('PASS: actual console DOM/AXTP connect, 10 fields, explicit one-field save, exact fencing, confirmation, locks and commit barrier; no write replay.');
} finally {await browser?.close();await server.close();}
