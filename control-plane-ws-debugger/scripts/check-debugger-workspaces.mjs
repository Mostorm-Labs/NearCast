import assert from 'node:assert/strict';
import { chromium } from 'playwright';
import { createServer } from 'vite';
import { mkdir } from 'node:fs/promises';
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
  for(const tab of ['receiver','protocol']){
   await page.locator(`[data-workspace="${tab}"]`).click();
   if (tab==='receiver') {
    await moduleTabs.getByRole('tab',{name:'Receiver settings'}).click();
    const title=page.locator('#receiver-settings-panel h2');
    const before=await title.boundingBox();
    const scroll=page.locator('#receiver-settings-panel .receiver-module-content');
    await scroll.evaluate(panel=>panel.scrollTop=panel.scrollHeight);
    assert.equal((await title.boundingBox()).y,before.y,'receiver module heading stays in view while settings scroll');
    assert.ok(await moduleTabs.isVisible(),'receiver navigation stays in view while settings scroll');
   } else {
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
 const out=process.env.NEARCAST_WORKSPACE_SCREENSHOTS;
 if(out){await mkdir(out,{recursive:true});await page.setViewportSize({width:1280,height:800});await page.screenshot({path:path.join(out,'protocol-lab.png')});await page.locator('[data-workspace="receiver"]').click();await overview.click();await page.screenshot({path:path.join(out,'receiver.png')});}
 console.log('PASS: receiver module navigation and scrolling, explicit manual/custom/raw sending, independent drafts, inline errors, traffic inspection and three viewport sizes; synthetic peer only.');
}finally{await browser?.close();await server.close();}
