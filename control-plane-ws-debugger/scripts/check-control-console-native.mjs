import assert from 'node:assert/strict';
import { settingDefinitions } from '../src/control-console-model.ts';
import { spawn, execFileSync } from 'node:child_process';
import { mkdtemp, readFile, mkdir, readdir, unlink, cp, copyFile } from 'node:fs/promises';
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
const fixture=process.env.NEARCAST_SYNTHETIC_HOST_FIXTURE;
let executable=exe;
let gstRoot=packaged?path.join(path.dirname(path.resolve(exe)),'runtime/gstreamer'):path.join(dependencies,'gstreamer/1.0/msvc_x86_64');
if(fixture){
  executable=path.join(data,'synthetic-host.exe');await copyFile(fixture,executable);
  if(packaged){
    // Only the package's public runtime, never settings/identity/private keys.
    await cp(path.join(path.dirname(path.resolve(exe)),'runtime'),path.join(data,'runtime'),{recursive:true});
    gstRoot=path.join(data,'runtime/gstreamer');
  }else{
    await copyFile(path.join(path.dirname(path.resolve(fixture)),'WebView2Loader.dll'),path.join(data,'WebView2Loader.dll'));
  }
}
const basePath=packaged?(process.env.PATH??'').split(path.delimiter).filter(p=>!/gstreamer|vcpkg|dnssd|[/\\]sdk[/\\]bin/i.test(p)).join(path.delimiter):process.env.PATH;
const fixtureRuntime=packaged?path.join(data,'runtime'):dependencies;
const receiverPath=packaged&&!fixture?basePath:[path.join(fixtureRuntime,'dnssd/Bin'),path.join(fixtureRuntime,packaged?'vcpkg/bin':'vcpkg/installed/x64-windows/bin'),path.join(gstRoot,'bin'),basePath].join(path.delimiter);
const store=path.join(data,'settings.json'),port=19820;
const guard=net.createServer();
await new Promise((ok,no)=>guard.once('error',no).listen(port,'127.0.0.1',ok));
await new Promise(ok=>guard.close(ok));
const server=await createServer({root:fileURLToPath(new URL('..',import.meta.url)),server:{host:'127.0.0.1',port:4180,strictPort:true}});
let receiver,browser,page,stderr='';
async function ownLogs(){
  if(!receiver?.pid)return [];
  const directory=path.dirname(path.resolve(executable));
  const owned=new RegExp(`^nearcast-(?:\\d+-\\d+-${receiver.pid}-\\d+|early-\\d+-\\d+-${receiver.pid})\\.log$`);
  return (await readdir(directory)).filter(name=>owned.test(name)).map(name=>path.join(directory,name));
}
try {
  await server.listen();
  // All protocols disabled: no device, identity, discovery or public signaling is started.
  const args=fixture?['--console-fixture',store,String(port),gstRoot]:['--profile','unified','--protocols','none','--capacity','4','--control-bind','127.0.0.1','--control-port',String(port),'--settings-file',store,'--log'];
  receiver=spawn(executable,args,
    {cwd:data,windowsHide:true,stdio:['ignore','ignore','pipe'],env:{...process.env,
      PATH:receiverPath,GSTREAMER_1_0_ROOT_MSVC_X86_64:gstRoot,
      NEARCAST_WEBVIEW_PROFILE_ROOT:path.join(data,'webview'),
      GST_REGISTRY:path.join(data,'registry.bin'),GST_REGISTRY_1_0:path.join(data,'registry.bin')}});
  receiver.stderr.on('data',chunk=>{stderr=(stderr+chunk.toString()).slice(-65536);});
  receiver.on('error',e=>{throw e;});
  let ready=false;
  for(let attempt=0;attempt<300;++attempt){
    if(receiver.exitCode!==null)throw new Error(`Isolated receiver exited: ${receiver.exitCode}`);
    ready=await new Promise(ok=>{const s=net.connect(port,'127.0.0.1');s.once('connect',()=>{s.destroy();ok(true);});s.once('error',()=>ok(false));});
    if(ready)break;await new Promise(ok=>setTimeout(ok,150));
  }
  assert.ok(ready,'isolated native endpoint became ready');
  browser=await chromium.launch({channel:'msedge',headless:true});
  page=await browser.newPage({viewport:{width:1280,height:900}});page.setDefaultTimeout(15000);
  await page.goto('http://127.0.0.1:4180');
  const openModule = name => page.getByRole('tablist', {name:'Receiver modules'}).getByRole('tab', {name, exact:true}).click();
  await page.locator('#endpointInput').fill(`ws://127.0.0.1:${port}/`);await page.locator('#connectButton').click();
  await page.waitForFunction(count=>document.querySelectorAll('[data-apply]:enabled').length===count,settingDefinitions.length);
  await page.waitForFunction(()=>document.querySelector('[data-touchback-master]')?.disabled===false);
  await openModule('Remote control');
  assert.equal(await page.locator('[data-touchback-master]').innerText(),'Receiver input: Off','actual AXTP master starts disabled in the console');
  assert.equal(await page.locator('[data-touchback-refresh]').isEnabled(),true);
  assert.equal(await page.locator('.source-card').count(),0);
  await openModule('Receiver settings');
  await page.locator('[data-console-persist]').check();
  await page.locator('[data-group="Meeting"]').click();
  await page.locator('[data-field="presentationAudioFollow"] select').selectOption('false');
  await page.locator('[data-apply="presentationAudioFollow"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="presentationAudioFollow"] .setting-values').textContent.includes('Configured: Off  ·  Applied: Off  ·  Saved: Off'));
  await page.locator('[data-group="Window"]').click();
  for(const [field,expected] of Object.entries({topBarShowLayout:'On',topBarShowDebug:'Off',topBarShowMinimize:'Off',
    topBarShowMaximize:'Off',topBarShowCastCode:'Off',topBarShowBackground:'Off'}))
    assert.match(await page.locator(`[data-field="${field}"] .setting-values`).innerText(),new RegExp(`Configured: ${expected}.*Applied: ${expected}`));
  await page.locator('[data-field="topBarShowMinimize"] select').selectOption('true');
  await page.locator('[data-apply="topBarShowMinimize"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="topBarShowMinimize"] .setting-values').textContent.includes('Configured: On  ·  Applied: On  ·  Saved: On'));
  assert.match(await page.locator('[data-field="topBarShowMaximize"] .setting-values').innerText(),/Configured: Off.*Applied: Off/);
  await page.locator('[data-field="topBarTrigger"] select').selectOption('"canvas-click"');
  await page.locator('[data-apply="topBarTrigger"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="topBarTrigger"] .setting-values').textContent.includes('Configured: canvas-click  ·  Applied: canvas-click  ·  Saved: canvas-click'));
  await page.locator('[data-field="startupWindowMode"] select').selectOption('"windowed"');
  await page.locator('[data-apply="startupWindowMode"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="startupWindowMode"] .setting-flags').textContent.includes('Restart pending'));
  assert.match(await page.locator('[data-field="startupWindowMode"] .setting-values').innerText(),/Applied: fullscreen.*Saved: windowed.*Startup: fullscreen/);
  await page.locator('[data-group="Next startup"]').click();
  await page.locator('[data-field="capacity"] select').selectOption('2');await page.locator('[data-apply="capacity"]').click();
  await page.waitForFunction(()=>document.querySelector('[data-field="capacity"] .setting-values').textContent.includes('Saved: 2'));
  assert.match(await page.locator('[data-field="capacity"] .setting-values').innerText(),/Configured: 2.*Applied: 4.*Startup: 4/);
  const saved=JSON.parse(await readFile(store,'utf8'));
  assert.equal(saved.overrides.presentationAudioFollow,false);
  assert.equal(saved.overrides.topBarShowMinimize,true);
  assert.equal(Object.hasOwn(saved.overrides,'topBarShowMaximize'),false);
  assert.equal(saved.overrides.topBarTrigger,'canvas-click');
  assert.equal(saved.overrides.startupWindowMode,'windowed');
  await page.locator('#disconnectButton').click();await page.locator('#connectButton').click();
  await page.waitForFunction(count=>document.querySelectorAll('[data-apply]:enabled').length===count,settingDefinitions.length);
  assert.match(await page.locator('[data-field="capacity"] .setting-values').innerText(),/Configured: 2.*Applied: 4.*Startup: 4/);
  assert.equal(receiver.exitCode,null,'no automatic receiver restart');
  const out=process.env.NEARCAST_UI_ARTIFACTS;
  if(out){await mkdir(out,{recursive:true});await page.screenshot({path:path.join(out,'control-console-native.png'),fullPage:true});}
  console.log(`PASS: real native Unified ${fixture?'host (synthetic media fixture)':'App (product output)'} + Axent WebSocket + browser console; live window settings, restart-only persistence and reconnect.`);
} catch(error) {
  if(stderr)console.error('Owned isolated receiver stderr:',stderr.slice(-4096));
  for(const file of await ownLogs()){
    const failures=(await readFile(file,'utf8')).split(/\r?\n/).filter(line=>/Unified App startup failed:|Invalid Unified App configuration:/.test(line));
    for(const line of failures)console.error('Owned isolated receiver startup:',line);
  }
  if(page){console.error('Isolated setting state:',await page.locator('[data-field="presentationAudioFollow"]').innerText());
    console.error('Isolated operation:',await page.locator('.console-operation').innerText());}
  throw error;
} finally {
  await browser?.close();await server.close();
  if(receiver && receiver.exitCode===null){
    // Close only this retained child, by posting WM_QUIT to its own window thread.
    const script=`$p=Get-Process -Id ${receiver.pid} -ErrorAction Stop; if($p.MainModule.FileName -ne '${path.resolve(executable).replaceAll("'","''")}'){throw 'Wrong process'}; Add-Type -TypeDefinition 'using System;using System.Runtime.InteropServices;public class QuitOwnedConsoleFixture{delegate bool E(IntPtr w,IntPtr p);[DllImport("user32.dll")]static extern bool EnumWindows(E e,IntPtr p);[DllImport("user32.dll")]static extern uint GetWindowThreadProcessId(IntPtr w,out uint p);[DllImport("user32.dll")]static extern bool PostThreadMessage(uint t,uint m,IntPtr w,IntPtr l);public static void Quit(uint pid){EnumWindows((w,p)=>{uint actual;uint thread=GetWindowThreadProcessId(w,out actual);if(actual==pid)PostThreadMessage(thread,18,IntPtr.Zero,IntPtr.Zero);return true;},IntPtr.Zero);}}';[QuitOwnedConsoleFixture]::Quit(${receiver.pid})`;
    try{execFileSync('powershell.exe',['-NoProfile','-Command',script],{windowsHide:true,stdio:'pipe'});}catch(error){console.error('Owned fixture graceful shutdown unavailable:',error.status);}
    await Promise.race([new Promise(ok=>receiver.once('exit',ok)),new Promise(ok=>setTimeout(ok,5000))]);
    if(receiver.exitCode===null){receiver.kill();await new Promise(ok=>receiver.once('exit',ok));}
  }
  // Never ship fixture logs in the subsequently generated MSI. Only remove
  // files belonging to the child retained by this driver, never other logs.
  for(const file of await ownLogs())await unlink(file);
}
