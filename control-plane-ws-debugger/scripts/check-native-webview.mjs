import { createRequire } from 'node:module';
import { writeFileSync } from 'node:fs';
import path from 'node:path';
import assert from 'node:assert/strict';
const require=createRequire(new URL('../package.json',import.meta.url));
const {chromium}=require('playwright');
const endpoint=`http://127.0.0.1:${Number(process.argv[2])}`;
const deadline=Date.now()+45000;let browser;let lastError='No response';
while(Date.now()<deadline){
 try{const r=await fetch(endpoint+'/json/version',{signal:AbortSignal.timeout(1000)});if(r.ok){browser=await chromium.connectOverCDP(endpoint,{timeout:3000});break;}lastError=`HTTP ${r.status}`;}catch(error){lastError=error.message;}
 await new Promise(ok=>setTimeout(ok,200));
}
if(!browser){console.error('Owned WebView test endpoint unavailable:',endpoint,lastError);process.exit(1);}
const pages=browser.contexts().flatMap(context=>context.pages());
const page=pages.find(p=>!p.url().startsWith('devtools:'))??pages[0];
if(!page){console.error('Owned WebView has no app page');process.exit(1);}
const errors=[];page.on('pageerror',e=>errors.push(e.message));
try{
 await page.waitForFunction(()=>document.querySelector('[data-workspace="protocol"]'),{},{timeout:20000});
 assert.equal(await page.title(),'NearHub Cast Debugger');
 assert.equal(await page.getByRole('tablist',{name:'Workspaces'}).getByRole('tab').count(),4);
 assert.equal(await page.locator('#statusText').innerText(),'Disconnected','owned debugger never auto-connects to a real receiver');
 const version=process.argv[4];
 await page.getByText(`Debugger ${version}`,{exact:true}).waitFor({state:'visible',timeout:10000});
 await page.locator('[data-workspace="tools"]').evaluate(e=>e.click());
 await page.waitForFunction(()=>document.querySelector('#toolsWorkspace [data-tools-status]')?.textContent==='Local receiver status refreshed.',{},{timeout:20000});
 assert.equal(await page.locator('[data-tool-action="queryVersions"]').isEnabled(),true,'actual Windows tool backend is available without a WS connection');
 assert.equal(await page.getByRole('table',{name:'Available versions'}).isVisible(),true);
 await page.locator('[data-workspace="diagnostics"]').evaluate(e=>e.click());
 assert.equal(await page.getByRole('heading',{name:'GStreamer',exact:true}).isVisible(),true);
 assert.equal(await page.getByRole('heading',{name:'Log bundle',exact:true}).isVisible(),true);
 assert.equal(await page.getByRole('button',{name:'Save diagnostic ZIP',exact:true}).isEnabled(),true);
 await page.locator('[data-workspace="protocol"]').evaluate(e=>e.click());
 assert.equal(await page.locator('#protocolWorkspace').getAttribute('hidden'),null);
 await page.locator('[data-editor="raw"]').evaluate(e=>e.click());
 await page.locator('#rawInput').evaluate(e=>{e.value='{"op":99,"d":{"owned":true}}';e.dispatchEvent(new Event('input',{bubbles:true}));});
 await page.locator('[data-editor="request"]').evaluate(e=>e.click());
 assert.equal(await page.locator('#rawInput').inputValue(),'{"op":99,"d":{"owned":true}}');
 assert.deepEqual(errors,[]);
 const result={result:'passed',actualNativeWebView:true,compiledWorkspaceLoaded:true,version,localToolsIpc:true,diagnosticsWorkspace:true,independentRawDraft:true,autoConnected:false,desktopCapture:false};
 writeFileSync(path.join(process.argv[3],'native-webview.json'),JSON.stringify(result,null,2));console.log(JSON.stringify(result));
 // End only this CDP client. Native Close is independently tested by its owner.
 process.exit(0);
}catch(error){console.error('Owned native page:',page.url(),error.message);process.exit(1);}
