import assert from 'node:assert/strict';
import { chromium } from 'playwright';
import { createServer } from 'vite';
import { mkdir } from 'node:fs/promises';
import { createServer as createTcpServer } from 'node:net';
import { fileURLToPath } from 'node:url';
import path from 'node:path';

// Synthetic protocol peer only. No physical receiver or desktop capture.
const server=await createServer({root:fileURLToPath(new URL('..',import.meta.url)),server:{host:'127.0.0.1',port:4183,strictPort:true}});
let browser;
try {
 await server.listen();browser=await chromium.launch({channel:'msedge',headless:true});
 const page=await browser.newPage({viewport:{width:1280,height:800}});page.setDefaultTimeout(15000);
 await page.addInitScript(()=>Object.defineProperty(navigator,'clipboard',{value:{writeText:async text=>window.__copied=text}}));
 const frames=[];const wireTexts=[];let peer;
 await page.routeWebSocket('ws://127.0.0.1:18723/',socket=>{
  peer=socket;socket.onMessage(raw=>{
   wireTexts.push(String(raw));const request=JSON.parse(String(raw));frames.push(request);
   if(request.op===2){socket.send(JSON.stringify({sid:'fixture-session',op:3,d:{}}));return;}
   if(request.op!==7)return;
   const unsupported=request.d.method==='cast.getControlCapabilities';
   socket.send(JSON.stringify({sid:'fixture-session',op:8,d:{id:request.d.id,status:unsupported?{ok:false,code:1}:{ok:true,code:0},...(unsupported?{}:{result:{echo:request.d.params}})}}));
  });socket.send(JSON.stringify({sid:'',op:0,d:{axtpVersion:'1.0'}}));
 });
 await page.goto('http://127.0.0.1:4183',{waitUntil:'domcontentloaded',timeout:30000});
 assert.equal(await page.title(),'NearHub Cast Debugger');
 assert.equal(await page.locator('.app-header .window-brand').count(),0,'the native title bar is the only brand header');
 assert.deepEqual(await page.getByRole('tablist',{name:'Workspaces'}).getByRole('tab').allTextContents(),
  ['Receiver','Protocol Lab 0','Tools','Diagnostics'],'Diagnostics has its own workspace');
 const mainTabs=page.getByRole('tablist',{name:'Workspaces'}).getByRole('tab');
 for(const tab of await mainTabs.all()){
  const box=await tab.boundingBox();
  assert.ok(box.height>=48 && box.width>=116,'all four main tabs have large click targets');
 }
 await page.getByRole('tab',{name:'Tools',exact:true}).click();
 const tools=page.getByRole('tabpanel',{name:'Tools',exact:true});
 assert.ok(await tools.getByRole('heading',{name:'Versions & installation'}).isVisible());
 assert.equal(await tools.getByRole('button',{name:'Save diagnostic ZIP'}).count(),0);
 assert.ok(await tools.getByRole('button',{name:'Query versions'}).isDisabled(),'browser mode cannot invoke local Windows tools');
 await page.getByRole('tab',{name:'Diagnostics',exact:true}).click();
 const diagnostics=page.getByRole('tabpanel',{name:'Diagnostics',exact:true});
 assert.ok(await diagnostics.getByRole('heading',{name:'GStreamer',exact:true}).isVisible());
 assert.ok(await diagnostics.getByRole('heading',{name:'Log bundle',exact:true}).isVisible());
 assert.ok((await diagnostics.locator('[data-tool-input="keepArchive"]').boundingBox()).width<22,'diagnostics uses a normal-sized checkbox');
 await page.getByRole('tab',{name:'Receiver',exact:true}).click();
 assert.equal(await page.locator('[data-workspace="protocol"]').count(),1,'Protocol Lab is a first-class entry, never buried in a details element');
 const moduleTabs=page.getByRole('tablist',{name:'Receiver modules'});
 assert.equal(await moduleTabs.count(),1,'receiver modules have their own navigation');
 const overview=moduleTabs.getByRole('tab',{name:'Overview',exact:true});
 assert.equal(await overview.getAttribute('aria-selected'),'true','receiver starts at its overview');
 assert.ok(await page.getByRole('tabpanel',{name:'Overview',exact:true}).isVisible());
 await overview.press('End');
 assert.equal(await moduleTabs.getByRole('tab',{name:'Receiver settings'}).getAttribute('aria-selected'),'true');
 assert.ok(await page.getByRole('tabpanel',{name:'Receiver settings'}).isVisible());
 assert.ok(!(await page.locator('#receiver-overview-panel').isVisible()),'other modules leave the viewport');
 await moduleTabs.getByRole('tab',{name:'Receiver settings'}).press('Home');
 assert.equal(await overview.getAttribute('aria-selected'),'true');
 const initialHeader=await page.locator('.app-header').boundingBox();
 assert.ok((await page.locator('.connect-strip').boundingBox()).height<=64,'connection uses one compact row');
 await page.locator('[data-workspace="protocol"]').click();
 await page.locator('[data-editor="raw"]').click();
 const rawDraft='{ "sid": "manual", "op": 99, "d": { "probe": true, "large": 9007199254740993 } }';await page.locator('#rawInput').fill(rawDraft);
 await page.locator('[data-editor="request"]').click();
 await page.locator('#methodInput').fill('cast.debugEcho');await page.locator('#paramsInput').fill('{"message":"manual","value":42}');
 await page.locator('.connection-options > summary').click();
 await page.locator('#eventMasksInput').fill('cast.*');await page.locator('#seedInput').fill('17');
 await page.locator('.connection-options > summary').click();
 assert.equal(await page.locator('#rawInput').inputValue(),rawDraft,'structured and Identify previews never overwrite Raw draft');
 await page.locator('#formatRequestButton').click();
 assert.deepEqual(JSON.parse(await page.locator('#paramsInput').inputValue()),{message:'manual',value:42});
 assert.equal(frames.length,0,'format, navigation and edits never send');
 const portReservation = createTcpServer();
 await new Promise((resolve, reject) => {
  portReservation.once('error', reject);
  portReservation.listen(0, '127.0.0.1', resolve);
 });
 const unavailablePort = portReservation.address().port;
 await new Promise((resolve, reject) => portReservation.close(error => error ? reject(error) : resolve()));
 await page.locator('#endpointInput').fill(`ws://127.0.0.1:${unavailablePort}/`);
 await page.locator('#connectButton').click();
 await page.waitForFunction(() => document.querySelector('#statusDetail').textContent.includes('Could not connect'), null, {timeout: 8000});
 assert.ok(await page.locator('#connectButton').isEnabled(), 'a failed connection leaves Connect available for a retry');
 const silentEndpoint = `ws://127.0.0.1:${unavailablePort}/silent`;
 await page.routeWebSocket(silentEndpoint, () => {});
 await page.locator('#endpointInput').fill(silentEndpoint);
 await page.locator('#connectButton').click();
 await page.waitForFunction(() => document.querySelector('#statusDetail').textContent.includes('No receiver handshake'));
 assert.ok(await page.locator('#connectButton').isEnabled(), 'a non-receiver WebSocket cannot hold Connect indefinitely');
 await page.locator('#endpointInput').fill('ws://127.0.0.1:18723/');await page.locator('#connectButton').click();
 await page.waitForFunction(()=>!document.querySelector('#sendEditedButton').disabled);
 await page.locator('.request-preview > summary').click();
 assert.equal(JSON.parse(await page.locator('#requestPreview').innerText()).d.id,Math.max(...frames.filter(f=>f.op===7).map(f=>f.d.id))+1,'preview follows automatic read IDs without modifying the Raw draft');
 await page.locator('.request-preview > summary').click();
 const beforeSelection=frames.length;
 await page.locator('#templateSearch').fill('cast.getSession');await page.locator('[data-template]').first().click();
 assert.equal(await page.locator('#methodInput').inputValue(),'cast.getSession');
 await page.waitForTimeout(100);assert.equal(frames.length,beforeSelection,'even query templates only prepare; Send is explicit');
 await page.locator('#methodInput').fill('cast.debugEcho');await page.locator('#paramsInput').fill('{bad json');
 assert.ok(await page.locator('#sendEditedButton').isDisabled());
 assert.match(await page.locator('#editorFeedback').innerText(),/JSON/i);
 await page.locator('#paramsInput').fill('{"message":"manual","value":42}');await page.locator('#paramsInput').press('Control+Enter');
 await page.waitForFunction(()=>document.querySelector('#selectedView').textContent.includes('"message": "manual"'));
 assert.deepEqual(frames.find(f=>f.d?.method==='cast.debugEcho').d.params,{message:'manual',value:42});
 await page.locator('.log-entry').first().click();
 const held=await page.locator('#selectedView').innerText();
 assert.equal(await page.locator('#followLatestInput').isChecked(),false);
 peer.send(JSON.stringify({sid:'fixture-session',op:6,d:{event:'cast.fixtureNotice',data:{message:'arrived later'}}}));
 await page.waitForFunction(()=>document.querySelector('#eventMetric').textContent==='1');
 assert.equal(await page.locator('#selectedView').innerText(),held,'new events do not replace a selected payload');
 await page.locator('#copySelectedButton').click();
 await page.waitForFunction(()=>typeof window.__copied==='string');
 assert.equal(JSON.parse(await page.evaluate(()=>window.__copied)).op,8);
 await page.locator('#followLatestInput').check();
 await page.locator('[data-filter="request"]').click();await page.locator('#logSearch').fill('debugEcho');
 assert.equal(await page.locator('.log-entry').count(),1,'request filter and method search compose');
 await page.locator('#logSearch').fill('no-such-fixture');assert.equal(await page.locator('.log-entry').count(),0);
 await page.locator('#logSearch').fill('');await page.locator('[data-filter="all"]').click();
 await page.locator('[data-editor="raw"]').click();assert.equal(await page.locator('#rawInput').inputValue(),rawDraft);
 await page.locator('#sendRawButton').click();await page.waitForTimeout(50);
 assert.ok(frames.some(f=>f.op===99&&f.sid==='manual'),'Raw sends the exact manually supplied envelope');
 assert.ok(wireTexts.includes(rawDraft),'Raw preserves original text and oversized numeric tokens without JSON.parse/stringify normalization');
 assert.ok((await page.locator('#selectedView').innerText()).includes('9007199254740993'),'inspector preserves the original Raw numeric token');
 await page.locator('[data-editor="request"]').click();
 await page.locator('#loadRawButton').click();assert.equal(JSON.parse(await page.locator('#rawInput').inputValue()).d.method,'cast.debugEcho');
 const countBeforeLayout=frames.length;
 for(const [width,height] of [[900,600],[1280,800],[1920,1080]]){
  await page.setViewportSize({width,height});
  for(const tab of ['receiver','protocol','tools','diagnostics']){
   await page.locator(`[data-workspace="${tab}"]`).click();
   if (tab==='receiver') {
    await moduleTabs.getByRole('tab',{name:'Receiver settings'}).click();
    const title=page.locator('#receiver-settings-panel h2');
    const before=await title.boundingBox();
    const scroll=page.locator('#receiver-settings-panel .receiver-module-content');
    await scroll.evaluate(panel=>panel.scrollTop=panel.scrollHeight);
    assert.equal((await title.boundingBox()).y,before.y,'receiver module heading stays in view while settings scroll');
    assert.ok(await moduleTabs.isVisible(),'receiver navigation stays in view while settings scroll');
   } else if (tab==='protocol') {
    await page.locator('[data-workspace-panel="protocol"]').evaluate(panel=>panel.scrollTop=panel.scrollHeight);
   }
   const header=await page.locator('.app-header').boundingBox();assert.equal(header.y,initialHeader.y,'workspace scroll never moves the app header');
   assert.ok((await page.locator('.connect-strip').boundingBox()).y>=header.height-1);
   const overflow=await page.evaluate(()=>document.documentElement.scrollWidth>window.innerWidth||document.documentElement.scrollHeight>window.innerHeight);
   assert.equal(overflow,false,`bounded viewport at ${width}x${height}, ${tab}`);
   if(tab==='protocol'){
    await page.locator('[data-editor="request"]').click();
    for(const selector of ['#methodInput','#paramsInput','#sendEditedButton','#logList','#selectedView']){
     const b=await page.locator(selector).boundingBox();assert.ok(b&&b.width>50&&b.height>15&&b.x>=0&&b.y>=0&&b.x+b.width<=width+1&&b.y+b.height<=height+1,`${selector} remains visible at ${width}x${height}`);
    }
   }
  }
 }
 assert.equal(frames.length,countBeforeLayout,'resizing and switching workspaces never sends');
 const native=await browser.newPage();
 await native.addInitScript(()=>{
  window.isTauri=true;
  window.toolRequests=[];
  window.__TAURI_INTERNALS__={transformCallback:()=>1,invoke:async (command,{request})=>{
   if(command!=='run_debugger_tool')throw Error('Unexpected native command');
   window.toolRequests.push(request);
   if(request.action==='inspect')return {ok:true,data:{target:'C:\\Program Files\\NearCast',directory:'C:\\Downloads',local:{version:'1.2.3.4',running:[{pid:9,version:'1.2.4.0',path:'C:\\Test\\nearcast.exe'}]}}};
   if(request.action==='queryVersions')return {ok:true,data:{versions:[
    {version:'1.2.4.0',state:'beta',type:'msi',updateId:'541',publishedAt:'2026-11-20T08:15:00Z',msiName:'NearCast-1.2.4.0.msi',hasMsiSha256:false,msiOnDisk:false,zipName:'NearCast-1.2.4.0.zip',hasSha256:true,zipOnDisk:true},
    {version:'1.2.3.4',state:'release',type:'msi',updateId:'537',publishedAt:'2026-11-19T08:15:00Z',msiName:'NearCast-1.2.3.4.msi',hasMsiSha256:true,msiOnDisk:true},
    {version:'1.2.3.4',state:'alpha',type:'msi',updateId:'532',publishedAt:'2026-11-18T08:15:00Z',msiName:'NearCast-1.2.3.4.msi',hasMsiSha256:true}
   ]}};
   if(request.action==='downloadTools')return {ok:true,data:{message:'Script tools downloaded',result:{success:true,version:request.version,updateId:request.updateId,zipPath:'C:\\Downloads\\NearCast-1.2.4.0.zip',sha256:'0'.repeat(64)}}};
   if(request.action==='downloadNearCastTools')return {ok:true,data:{message:'NearCast Tools downloaded',result:{
     success:true,source:'GitHub',version:request.version,zipPath:'C:\\Downloads\\NearCast-Tools-v1.2.4.0-windows-x64.zip',sha256:'1'.repeat(64)
   }}};
   return {ok:true,data:{message:'Fixture completed.'}};
  }};
 });
 await native.goto('http://127.0.0.1:4183');
 await native.getByRole('tab',{name:'Tools',exact:true}).click();
 await native.waitForFunction(()=>document.querySelector('[data-tools-installed]').textContent.includes('1.2.3.4'));
 await native.getByRole('button',{name:'Query versions'}).click();
 const catalog=native.getByRole('table',{name:'Available versions'});
 const beta=catalog.getByRole('row',{name:/1\.2\.4\.0/});
 const release=catalog.getByRole('row',{name:/1\.2\.3\.4.*Release/});
 assert.match(await beta.innerText(),/Beta.*SHA256 missing/s);
 assert.match(await beta.innerText(),/Running/);
 assert.match(await release.innerText(),/Installed/);
 await beta.getByRole('button',{name:'1.2.4.0',exact:true}).click();
 assert.equal(await native.locator('[data-tool-input="version"]').inputValue(),'1.2.4.0');
 assert.ok(await native.getByRole('button',{name:'Install MSI',exact:true}).isDisabled());
 await native.getByRole('button',{name:'Download script tools',exact:true}).click();
 await native.waitForFunction(()=>document.querySelector('[data-release-details]').textContent.includes('Verified this session'));
 const toolDownload=await native.evaluate(()=>window.toolRequests.find(request=>request.action==='downloadTools'));
 assert.deepEqual([toolDownload.version,toolDownload.channel,toolDownload.updateId],['1.2.4.0','beta','541']);
 await native.getByRole('button',{name:'Download NearCast Tools',exact:true}).click();
 await native.waitForFunction(()=>document.querySelector('[data-tools-status]').textContent.includes('NearCast Tools downloaded'));
 const separateDownload=await native.evaluate(()=>window.toolRequests.find(request=>request.action==='downloadNearCastTools'));
 assert.equal(separateDownload.version,'1.2.4.0');
 assert.equal(separateDownload.directory,toolDownload.directory);
 await native.locator('[data-tool-input="version"]').fill('1.2.3.4');
 assert.ok(await native.getByRole('button',{name:'Install MSI',exact:true}).isDisabled(),'duplicate versions require an exact row selection');
 assert.match(await native.locator('[data-release-details]').innerText(),/Multiple releases/);
 await native.locator('[data-release-filter]').fill('release');
 assert.equal(await catalog.locator('tbody tr').count(),1);
 await release.getByRole('button',{name:'1.2.3.4',exact:true}).click();
 await native.locator('[data-release-filter]').fill('');
 await native.getByRole('button',{name:'Install MSI',exact:true}).click();
 assert.match(await native.locator('[data-tools-confirm-text]:visible').innerText(),/1\.2\.3\.4/);
 await native.getByRole('button',{name:'Cancel',exact:true}).click();
 const out=process.env.NEARCAST_WORKSPACE_SCREENSHOTS;
 if(out){
  await mkdir(out,{recursive:true});
  await native.setViewportSize({width:1280,height:1024});
  await native.locator('#toolsWorkspace').evaluate(panel=>panel.scrollTop=0);
  await native.screenshot({path:path.join(out,'versions.png')});
 }
 await native.getByRole('tab',{name:'Diagnostics',exact:true}).click();
 if(out) await native.screenshot({path:path.join(out,'diagnostics.png')});
 await native.getByRole('button',{name:'Save diagnostic ZIP'}).click();
 await native.waitForFunction(()=>window.toolRequests.some(request=>request.action==='feedbackArchive'));
 await native.getByRole('button',{name:'Upload feedback'}).click();
 await native.getByRole('button',{name:'Cancel',exact:true}).click();
 assert.equal(await native.evaluate(()=>window.toolRequests.some(request=>request.action==='feedbackUpload')),false,'closing confirmation keeps feedback local');
 await native.getByRole('button',{name:'Upload feedback'}).click();
 await native.getByRole('button',{name:'Confirm',exact:true}).click();
 await native.waitForFunction(()=>window.toolRequests.some(request=>request.action==='feedbackUpload'));
 await native.close();
 if(out){await mkdir(out,{recursive:true});await page.setViewportSize({width:1280,height:800});await page.screenshot({path:path.join(out,'protocol-lab.png')});await page.locator('[data-workspace="receiver"]').click();await overview.click();await page.screenshot({path:path.join(out,'receiver.png')});}
 console.log('PASS: workspace navigation, independent protocol drafts, traffic inspection, exact version selection and verification status, layout at three sizes, and explicit feedback confirmation.');
}finally{await browser?.close();await server.close();}
