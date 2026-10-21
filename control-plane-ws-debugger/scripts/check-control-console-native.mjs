import assert from 'node:assert/strict';
import { spawn, execFileSync } from 'node:child_process';
import { mkdtemp, readFile, mkdir } from 'node:fs/promises';
import { chromium } from 'playwright';
import { createServer } from 'vite';
import { fileURLToPath } from 'node:url';
import path from 'node:path';
import os from 'node:os';
import net from 'node:net';

const exe=process.env.NEARCAST_ISOLATED_EXE;
if(!exe)throw new Error('Set NEARCAST_ISOLATED_EXE to an independent test build, never the active receiver');
const data=await mkdtemp(path.join(os.tmpdir(),'nearcast-console-native-'));
const dependencies=path.resolve(process.env.NEARCAST_TEST_DEPENDENCIES ?? fileURLToPath(new URL('../../third_party/prebuilt/airplay',import.meta.url)));
const packaged=process.env.NEARCAST_PACKAGED_RUNTIME==='1';
const gstRoot=packaged?path.join(path.dirname(path.resolve(exe)),'runtime/gstreamer'):path.join(dependencies,'gstreamer/1.0/msvc_x86_64');
const basePath=packaged?(process.env.PATH??'').split(path.delimiter).filter(p=>!/gstreamer|vcpkg|dnssd|[/\\]sdk[/\\]bin/i.test(p)).join(path.delimiter):process.env.PATH;
const receiverPath=packaged?basePath:[path.join(dependencies,'dnssd/Bin'),path.join(dependencies,'vcpkg/installed/x64-windows/bin'),path.join(gstRoot,'bin'),basePath].join(path.delimiter);
const store=path.join(data,'settings.json'),port=19820;
const guard=net.createServer();
await new Promise((ok,no)=>guard.once('error',no).listen(port,'127.0.0.1',ok));
await new Promise(ok=>guard.close(ok));
const server=await createServer({root:fileURLToPath(new URL('..',import.meta.url)),server:{host:'127.0.0.1',port:4180,strictPort:true}});
let receiver,browser,page;
try {
  await server.listen();
  // All protocols disabled: no device, identity, discovery or public signaling is started.
  receiver=spawn(exe,['--profile','unified','--protocols','none','--capacity','4','--control-bind','127.0.0.1','--control-port',String(port),'--settings-file',store],
    {cwd:data,windowsHide:true,stdio:'ignore',env:{...process.env,
      PATH:receiverPath,GSTREAMER_1_0_ROOT_MSVC_X86_64:gstRoot,
      NEARCAST_WEBVIEW_PROFILE_ROOT:path.join(data,'webview'),
      GST_REGISTRY:path.join(data,'registry.bin'),GST_REGISTRY_1_0:path.join(data,'registry.bin')}});
  receiver.on('error',e=>{throw e;});
  let ready=false;
  for(let attempt=0;attempt<100;++attempt){
    if(receiver.exitCode!==null)throw new Error(`Isolated receiver exited: ${receiver.exitCode}`);
    ready=await new Promise(ok=>{const s=net.connect(port,'127.0.0.1');s.once('connect',()=>{s.destroy();ok(true);});s.once('error',()=>ok(false));});
    if(ready)break;await new Promise(ok=>setTimeout(ok,150));
  }
  assert.ok(ready,'isolated native endpoint became ready');
  browser=await chromium.launch({channel:'msedge',headless:true});
  page=await browser.newPage({viewport:{width:1280,height:900}});page.setDefaultTimeout(15000);
  await page.goto('http://127.0.0.1:4180');
  await page.locator('#endpointInput').fill(`ws://127.0.0.1:${port}/`);await page.locator('#connectButton').click();
  await page.waitForFunction(()=>document.querySelectorAll('[data-apply]:enabled').length===10);
  assert.equal(await page.locator('.source-card').count(),0);
  await page.locator('[data-console-persist]').check();
  await page.locator('[data-group="Meeting"]').click();
  await page.locator('[data-field="presentationAudioFollow"] select').selectOption('false');
  await page.locator('[data-apply="presentationAudioFollow"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="presentationAudioFollow"] .setting-values').textContent.includes('Configured: Off  ·  Applied: Off  ·  Saved: Off'));
  await page.locator('[data-group="Next startup"]').click();
  await page.locator('[data-field="capacity"] select').selectOption('2');await page.locator('[data-apply="capacity"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="capacity"] .setting-values').textContent.includes('Configured: 2  ·  Applied: 4  ·  Saved: 2  ·  Startup: 4'));
  assert.match(await page.locator('[data-field="capacity"] .setting-flags').innerText(),/Restart pending/);
  const saved=JSON.parse(await readFile(store,'utf8'));assert.ok(JSON.stringify(saved).includes('presentationAudioFollow'));
  await page.locator('#disconnectButton').click();await page.locator('#connectButton').click();
  await page.waitForFunction(()=>document.querySelectorAll('[data-apply]:enabled').length===10);
  assert.match(await page.locator('[data-field="capacity"] .setting-values').innerText(),/Configured: 2.*Applied: 4.*Saved: 2.*Startup: 4/);
  assert.equal(receiver.exitCode,null,'no automatic receiver restart');
  const out=process.env.NEARCAST_UI_ARTIFACTS;
  if(out){await mkdir(out,{recursive:true});await page.screenshot({path:path.join(out,'control-console-native.png'),fullPage:true});}
  console.log('PASS: real native Unified App + Axent WebSocket + browser console; typed live save, next-start capacity, disk store and reconnect. Protocols disabled; no physical AV claim.');
} catch(error) {
  if(page){console.error('Isolated setting state:',await page.locator('[data-field="presentationAudioFollow"]').innerText());
    console.error('Isolated operation:',await page.locator('.console-operation').innerText());}
  throw error;
} finally {
  await browser?.close();await server.close();
  if(receiver && receiver.exitCode===null){
    // Close only this retained child, by posting WM_QUIT to its own window thread.
    const script=`$p=Get-Process -Id ${receiver.pid} -ErrorAction Stop; if($p.MainModule.FileName -ne '${path.resolve(exe).replaceAll("'","''")}'){throw 'Wrong process'}; Add-Type -TypeDefinition 'using System;using System.Runtime.InteropServices;public class QuitOwnedConsoleFixture{delegate bool E(IntPtr w,IntPtr p);[DllImport("user32.dll")]static extern bool EnumWindows(E e,IntPtr p);[DllImport("user32.dll")]static extern uint GetWindowThreadProcessId(IntPtr w,out uint p);[DllImport("user32.dll")]static extern bool PostThreadMessage(uint t,uint m,IntPtr w,IntPtr l);public static void Quit(uint pid){EnumWindows((w,p)=>{uint actual;uint thread=GetWindowThreadProcessId(w,out actual);if(actual==pid)PostThreadMessage(thread,18,IntPtr.Zero,IntPtr.Zero);return true;},IntPtr.Zero);}}';[QuitOwnedConsoleFixture]::Quit(${receiver.pid})`;
    try{execFileSync('powershell.exe',['-NoProfile','-Command',script],{windowsHide:true,stdio:'pipe'});}catch(error){console.error('Owned fixture graceful shutdown unavailable:',error.status);}
    await Promise.race([new Promise(ok=>receiver.once('exit',ok)),new Promise(ok=>setTimeout(ok,5000))]);
    if(receiver.exitCode===null){receiver.kill();await new Promise(ok=>receiver.once('exit',ok));}
  }
}
