// Exercises the shipping page in an isolated headless Edge, without desktop input.
// Catches exposing the debug panel by default, stale/optimistic layout state,
// missing settings fences, and native/DOM menu bounds disagreeing after resize.
import assert from 'node:assert/strict';
import {spawn, execFileSync} from 'node:child_process';
import {mkdtemp, mkdir, readFile, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import path from 'node:path';
import {pathToFileURL} from 'node:url';

let [pageFile, outputDirectory, testOutput] = process.argv.slice(2);
if(pageFile==='--page-exe') {
  await mkdir(testOutput,{recursive:true});
  const executable=outputDirectory;outputDirectory=testOutput;pageFile=path.join(testOutput,'presentation-page.html');
  execFileSync(executable,['--dump-page',pageFile],{windowsHide:true,stdio:'pipe'});
}
assert(pageFile && outputDirectory, 'Usage: node presentation_layout_selector_test.mjs page.html output-directory');
const profile = await mkdtemp(path.join(tmpdir(), 'nearcast-layout-test-'));
const edge = process.env.NEARCAST_TEST_EDGE || 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe';
const browser = spawn(edge, ['--headless=new', '--disable-gpu', '--no-first-run', '--disable-extensions',
  '--remote-debugging-port=0', '--remote-allow-origins=*', `--user-data-dir=${profile}`, 'about:blank'],
  {windowsHide:true, stdio:'ignore'});
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
let socket;
try {
  let port;
  for (let i=0; i<200; ++i) {
    try { port = Number((await readFile(path.join(profile,'DevToolsActivePort'),'utf8')).split('\n')[0]); break; }
    catch { await sleep(50); }
  }
  assert(port, 'isolated headless browser starts');
  const tabs = await (await fetch(`http://127.0.0.1:${port}/json/list`)).json();
  socket = new WebSocket(tabs.find(tab=>tab.type==='page').webSocketDebuggerUrl);
  await new Promise((resolve,reject)=>{socket.onopen=resolve;socket.onerror=reject;});
  let next=0,loaded=0;const pending=new Map();
  socket.onmessage=event=>{
    const message=JSON.parse(event.data), task=pending.get(message.id);
    if(message.method==='Page.loadEventFired')++loaded;
    if(task){pending.delete(message.id);clearTimeout(task.timer);message.error?task.reject(Error(JSON.stringify(message.error))):task.resolve(message.result);}
  };
  const cdp=(method,params={})=>new Promise((resolve,reject)=>{
    const id=++next,timer=setTimeout(()=>{pending.delete(id);reject(Error('CDP timeout: '+method));},10000);
    pending.set(id,{resolve,reject,timer});socket.send(JSON.stringify({id,method,params}));
  });
  const js=async expression=>{
    const result=await cdp('Runtime.evaluate',{expression,returnByValue:true,awaitPromise:true});
    assert(!result.exceptionDetails,JSON.stringify(result.exceptionDetails));return result.result.value;
  };
  const navigate=async()=>{
    const before=loaded;await cdp('Page.navigate',{url:pathToFileURL(path.resolve(pageFile)).href});
    for(let i=0;i<200&&loaded===before;++i)await sleep(30);
    assert(loaded>before,'test page finished navigating');
  };
  await cdp('Page.enable');
  const userAgent=(await cdp('Browser.getVersion')).userAgent;
  await cdp('Network.setUserAgentOverride',{userAgent,acceptLanguage:'en-US,en'});
  await cdp('Page.addScriptToEvaluateOnNewDocument',{source:`
    globalThis.__rxMessages=[];
    globalThis.chrome={webview:{postMessage:m=>__rxMessages.push(m),addEventListener:(name,fn)=>{globalThis.__rxReceive=fn;}}};
  `});
  await cdp('Emulation.setDeviceMetricsOverride',{width:1280,height:720,deviceScaleFactor:1,mobile:false});
  await navigate();
  for(let i=0;i<100&&!(await js('typeof __rxReceive===\"function\"'));++i)await sleep(30);
  assert.equal(await js('!!document.getElementById("layout-toggle")'),true,'normal mode has a separate layout selector');
  const target={session:{id:'layout-fixture',generation:'9007199254740993'},slotId:0,bindingGeneration:'4',lifecycleGeneration:'7'};
  let frame={type:'frame',nativeMaterial:true,internalDebug:false,rows:[],
    window:{visible:true,bounds:{x:0,y:0,width:1280,height:56}},
    meeting:{supported:true,enabled:true,autoEnter:true,autoTouchback:false,view:'split',mode:'automatic',layoutMode:'grid',contentAdaptation:'auto-fit',
      revision:'9007199254740993',settingsRevision:'9007199254740994',menuOpen:false,layoutMenuOpen:false,
      layoutMenuBounds:{x:8,y:60,width:260,height:428},presentationTarget:target,page:0,pageCount:1},
    touchback:{available:true,masterEnabled:true,targets:[]}};
  const send=()=>js(`__rxReceive({data:${JSON.stringify(frame)}})`);
  const messages=()=>js('__rxMessages.splice(0)');
  await send();await messages();
  assert.equal(await js('document.getElementById("meeting-toggle").hidden'),true,'debug entry is hidden by default');
  const originalWindow={...frame.window};
  frame.window={...originalWindow,showBackground:false,showLayout:true,showMinimize:true,showMaximize:false};
  await send();
  assert.equal(await js('getComputedStyle(document.querySelector("#window-toolbar")).backgroundColor'),'rgba(0, 0, 0, 0)','layout and minimize can appear without a full-width background');
  assert.equal(await js('document.querySelector("#layout-toggle").hidden'),false);
  assert.equal(await js('getComputedStyle(document.querySelector("#window-maximize")).display'),'none');
  assert.equal(await js('document.querySelector("#window-minimize").getBoundingClientRect().right'),1274,'minimize takes the rightmost slot on its own');
  frame.window.showMaximize=true;frame.window.showLayout=false;frame.internalDebug=true;
  await send();
  assert.equal(await js('document.querySelector("#window-minimize").getBoundingClientRect().right'),1222,'minimize stays one slot left of maximize');
  assert.equal(await js('document.querySelector("#meeting-toggle").getBoundingClientRect().left'),8,'debug uses the leftmost slot when layout is hidden');
  assert.equal(await js('document.querySelector("#layout-toggle").hidden'),true);
  frame.window=originalWindow;frame.internalDebug=false;
  await send();await messages();
  await js('document.getElementById("meeting-toggle").click()');
  assert.deepEqual(await messages(),[],'hidden debug entry cannot open the settings panel');
  await js('document.getElementById("layout-toggle").click()');
  assert.deepEqual(await messages(),[{type:'layout-menu',open:true}]);
  frame.meeting.layoutMenuOpen=true;await send();
  const autoTouchback='document.getElementById("layout-auto-touchback")';
  assert.equal(await js(`getComputedStyle(${autoTouchback}).display`),'flex','Grid shows automatic control with master on');
  assert.equal(await js(`${autoTouchback}.getAttribute("aria-checked")`),'false');
  await js(`${autoTouchback}.click()`);
  const turnOn=(await messages()).find(m=>m.type==='meeting-setting');
  assert.equal(turnOn.field,'presentationAutoTouchback');assert.equal(turnOn.value,true);
  Object.assign(frame.meeting,{layoutMode:'presentation',view:'sidebar',mode:'manual',autoTouchback:true});
  await send();
  await js(`__rxReceive({data:${JSON.stringify({type:'ack',requestId:turnOn.requestId,accepted:true})}})`);
  assert.equal(await js('["layout-grid","layout-auto-enter","layout-auto-primary","meeting-grid","meeting-mode","meeting-auto-enter"].every(id=>document.getElementById(id).disabled)'),true,'both settings panels lock the layout and automation');
  assert.equal(await js(`${autoTouchback}.disabled`),false,'switch remains available to unlock');
  Object.assign(frame.meeting,{layoutMode:'grid',view:'split',mode:'automatic',autoTouchback:false});
  await send();await messages();
  delete frame.meeting.presentationTarget;await send();
  assert.equal(await js('document.getElementById("layout-presentation").disabled'),true,'no presented source disables Presentation Mode');
  assert.equal(await js('getComputedStyle(document.getElementById("layout-presentation")).cursor'),'default','unavailable is not a pending operation');
  assert.equal(await js('document.getElementById("layout-presentation").title'),'Start sharing to use Presentation Mode');
  const autoEnter='document.getElementById("layout-auto-enter")';
  assert.equal(await js(`${autoEnter}?.getAttribute("role")`),'switch','auto-entry is available from the public layout menu');
  assert.equal(await js(`${autoEnter}.disabled`),false,'auto-entry can be configured before anyone shares');
  assert.equal(await js(`${autoEnter}.getAttribute("aria-checked")`),'true','the switch displays the authoritative preference');
  await js(`${autoEnter}.click();${autoEnter}.click()`);
  const autoCommands=(await messages()).filter(m=>m.type==='meeting-setting');
  assert.equal(autoCommands.length,1,'a pending switch ignores a second click');
  assert.equal(autoCommands[0].field,'presentationAutoEnter');
  assert.equal(autoCommands[0].value,false);
  assert.equal(autoCommands[0].expectedSettingsRevision,frame.meeting.settingsRevision);
  assert.equal(await js(`${autoEnter}.getAttribute("aria-checked")`),'true','the switch waits for committed state');
  const pendingMenu=await js(`(()=>{
    const menu=document.getElementById('layout-menu');
    return {overflow:menu.scrollHeight-menu.clientHeight,gutter:menu.offsetWidth-menu.clientWidth-2*menu.clientLeft,
      scrollbar:getComputedStyle(menu).scrollbarWidth};
  })()`);
  assert.equal(pendingMenu.gutter,0,'the pending auto-entry message does not expose a scrollbar gutter: '+JSON.stringify(pendingMenu));
  assert.equal(pendingMenu.scrollbar,'none','the pending menu also hides overlay scrollbars');
  frame.meeting.autoEnter=false;await send();
  await js(`__rxReceive({data:${JSON.stringify({type:'ack',requestId:autoCommands[0].requestId,accepted:true})}})`);
  assert.equal(await js(`${autoEnter}.getAttribute("aria-checked")`),'false');
  assert.equal(await js('document.getElementById("layout-menu").hidden'),false,'saving auto-entry keeps the menu open');
  await js(`${autoEnter}.click()`);
  const retry=(await messages()).find(m=>m.type==='meeting-setting');
  assert.equal(retry.value,true,'the confirmed Off state can be turned back On');
  await js(`__rxReceive({data:${JSON.stringify({type:'ack',requestId:retry.requestId,accepted:false})}})`);
  assert.equal(await js(`${autoEnter}.getAttribute("aria-checked")`),'false','a rejected change leaves the switch unchanged');
  assert.equal(await js(`${autoEnter}.disabled`),false,'a rejected change remains retryable');
  const autoPrimary='document.getElementById("layout-auto-primary")';
  assert.equal(await js(`${autoPrimary}?.getAttribute("role")`),'switch','the public layout menu exposes primary selection');
  assert.equal(await js(`${autoPrimary}.disabled`),false,'primary selection can be set before anyone shares');
  assert.equal(await js(`${autoPrimary}.getAttribute("aria-checked")`),'true');
  await js(`${autoPrimary}.click();${autoPrimary}.click()`);
  const primaryCommands=(await messages()).filter(m=>m.type==='meeting-setting');
  assert.equal(primaryCommands.length,1);
  assert.equal(primaryCommands[0].field,'presentationMode');
  assert.equal(primaryCommands[0].value,'manual');
  assert.equal(primaryCommands[0].expectedSettingsRevision,frame.meeting.settingsRevision);
  assert.equal(await js(`${autoPrimary}.getAttribute("aria-checked")`),'true','the switch waits for the confirmed mode');
  await js(`__rxReceive({data:${JSON.stringify({type:'ack',requestId:primaryCommands[0].requestId,accepted:false})}})`);
  assert.equal(await js(`${autoPrimary}.getAttribute("aria-checked")`),'true','rejecting a change preserves the received mode');
  assert.equal(await js(`${autoPrimary}.disabled`),false);
  await js(`${autoPrimary}.click()`);
  const retryPrimary=(await messages()).find(m=>m.type==='meeting-setting');
  frame.meeting.mode='manual';await send();
  await js(`__rxReceive({data:${JSON.stringify({type:'ack',requestId:retryPrimary.requestId,accepted:true})}})`);
  assert.equal(await js(`${autoPrimary}.getAttribute("aria-checked")`),'false');
  assert.equal(await js(`${autoEnter}.getAttribute("aria-checked")`),'false','primary selection leaves auto-entry alone');
  assert.equal(await js('document.getElementById("layout-menu").hidden'),false,'saving primary selection keeps the menu open');
  await js(`${autoPrimary}.click()`);
  const enablePrimary=(await messages()).find(m=>m.type==='meeting-setting');
  assert.equal(enablePrimary.value,'automatic','turning the switch back on selects Automatic');
  frame.meeting.mode='automatic';await send();
  await js(`__rxReceive({data:${JSON.stringify({type:'ack',requestId:enablePrimary.requestId,accepted:true})}})`);
  frame.meeting.mode='manual';await send();
  assert.equal(await js(`${autoPrimary}.getAttribute("aria-checked")`),'false','changes from another settings entry update the same switch');
  frame.meeting.presentationTarget=target;await send();
  assert.equal(await js('document.getElementById("layout-menu").hidden'),false);
  assert.equal(await js('document.getElementById("layout-grid").getAttribute("aria-checked")'),'true');
  assert.deepEqual(await js('["layout-grid-label","layout-presentation-label"].map(id=>document.getElementById(id).textContent)'),['Grid Mode','Presentation Mode']);
  assert.deepEqual(await js('(()=>{const r=document.getElementById("layout-menu").getBoundingClientRect();return [r.x,r.y,r.width,r.height]})()'),[8,60,260,428]);
  const icon=await js('(async()=>{const image=document.querySelector("#layout-toggle img");await image.decode();const r=image.getBoundingClientRect();return {w:image.naturalWidth,h:image.naturalHeight,rendered:r.width,local:image.src.startsWith("data:image/svg+xml,")}})()');
  assert.equal(icon.local,true,'layout glyph has no temporary Figma dependency');assert.equal(icon.w,48);assert.equal(icon.h,48);
  assert(Math.abs(icon.rendered-16)<.05,'complete SVG is scaled with the entire 48px icon slot');
  // Compare the rendered glyph, including any CSS pieces, to the complete
  // vector exported from the visible Figma node. Matching only naturalWidth
  // cannot catch a malformed Boolean-group export or a misplaced CSS piece.
  await cdp('Emulation.setDeviceMetricsOverride',{width:1280,height:720,deviceScaleFactor:3,mobile:false});
  const glyphBounds=await js('(()=>{const r=document.querySelector("#layout-toggle .layout-symbol").getBoundingClientRect();return {x:r.x,y:r.y,width:r.width,height:r.height,scale:1}})()');
  const actualGlyph=await cdp('Page.captureScreenshot',{format:'png',clip:glyphBounds});
  const canonicalSvg=await readFile(new URL('../resources/ui/layout-controls/mode-switch-complete.svg',import.meta.url));
  const glyphComparison=await js(`(async()=>{
    const load=src=>new Promise((resolve,reject)=>{const image=new Image();image.onload=()=>resolve(image);image.onerror=reject;image.src=src;});
    const actual=await load('data:image/png;base64,${actualGlyph.data}');
    const wanted=await load('data:image/svg+xml;base64,${canonicalSvg.toString('base64')}');
    const canvas=document.createElement('canvas');canvas.width=canvas.height=48;const ctx=canvas.getContext('2d',{willReadFrequently:true});
    ctx.drawImage(actual,0,0,48,48);const a=ctx.getImageData(0,0,48,48).data;
    ctx.clearRect(0,0,48,48);ctx.drawImage(wanted,0,0,48,48);const b=ctx.getImageData(0,0,48,48).data;
    let different=0,foreground=0;
    for(let y=0;y<48;++y){const bg=(a[y*48*4]+a[y*48*4+1]+a[y*48*4+2])/3;
      for(let x=0;x<48;++x){const i=(y*48+x)*4,v=(a[i]+a[i+1]+a[i+2])/3;
        const visible=v>bg+(255-bg)*.5,reference=b[i+3]>=128;if(reference)++foreground;if(visible!==reference)++different;}}
    const slot=document.querySelector('#layout-toggle .layout-symbol').getBoundingClientRect(),art=document.querySelector('#layout-toggle .layout-symbol-art').getBoundingClientRect();
    return {different,foreground,width:actual.naturalWidth,height:actual.naturalHeight,originX:art.x-slot.x,originY:art.y-slot.y};
  })()`);
  await writeFile(path.join(outputDirectory,'layout-glyph-actual.png'),Buffer.from(actualGlyph.data,'base64'));
  assert.equal(glyphComparison.width,48);assert.equal(glyphComparison.height,48);
  assert.equal(glyphComparison.originX,0);assert.equal(glyphComparison.originY,0);
  assert(glyphComparison.different<=35,'layout glyph contour differs from the complete Figma export: '+JSON.stringify(glyphComparison));
  console.log('Figma layout glyph comparison: '+JSON.stringify(glyphComparison));
  await cdp('Emulation.setDeviceMetricsOverride',{width:1280,height:720,deviceScaleFactor:1,mobile:false});
  const hover=await js('(()=>{const r=document.getElementById("layout-presentation").getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+20}})()');
  await cdp('Input.dispatchMouseEvent',{type:'mouseMoved',...hover});await sleep(150);
  assert.equal(await js('getComputedStyle(document.querySelector("#layout-presentation .layout-preview")).borderColor'),'rgba(255, 255, 255, 0.45)','hover highlights a card without selecting it');
  assert.equal(await js('document.getElementById("layout-grid").getAttribute("aria-checked")'),'true');
  await js('document.getElementById("layout-presentation").click();document.getElementById("layout-presentation").click()');
  let commands=(await messages()).filter(m=>m.type==='meeting-setting');assert.equal(commands.length,1,'pending click cannot duplicate a mutation');
  assert.equal(commands[0].field,'layoutMode');assert.equal(commands[0].value,'presentation');
  assert.equal(commands[0].expectedSettingsRevision,'9007199254740994','layout mutation retains the full uint64 fence');
  assert.equal(await js('document.getElementById("layout-menu").getAttribute("aria-busy")'),'true','only a submitted mutation marks the menu busy');
  assert.equal(await js('getComputedStyle(document.getElementById("layout-presentation")).cursor'),'progress','pending work has a distinct cursor');
  assert.equal(await js('document.getElementById("layout-grid").getAttribute("aria-checked")'),'true','selection waits for committed state');
  await js(`__rxReceive({data:${JSON.stringify({type:'ack',requestId:commands[0].requestId,accepted:false})}})`);
  assert.equal(await js('document.getElementById("layout-menu").hidden'),false,'rejected switch keeps retry controls available');
  assert.equal(await js('document.getElementById("layout-menu").getAttribute("aria-busy")'),'false','a rejected mutation ends the busy state');
  assert.equal(await js('getComputedStyle(document.getElementById("layout-presentation")).cursor'),'pointer','an available retry is no longer processing');
  assert.equal(await js('!!document.getElementById("layout-result").textContent'),true,'failed switch is visible');
  await js('document.getElementById("layout-presentation").click()');commands=(await messages()).filter(m=>m.type==='meeting-setting');
  assert.equal(commands.length,1);frame.meeting.layoutMode='presentation';frame.meeting.view='focus';frame.meeting.primaryTarget=target;await send();
  await js(`__rxReceive({data:${JSON.stringify({type:'ack',requestId:commands[0].requestId,accepted:true})}})`);
  assert.equal(await js('document.getElementById("layout-presentation").getAttribute("aria-checked")'),'true','Focus still belongs to Presentation Mode');
  frame.meeting.autoTouchback=true;frame.meeting.autoEnter=true;
  await send();await messages();
  assert.equal(await js(`${autoTouchback}.hidden`),false,'Presentation shows automatic control even with manual primary selection');
  assert.equal(await js(`${autoTouchback}.getAttribute("aria-checked")`),'true');
  await js(`${autoTouchback}.click();${autoTouchback}.click()`);
  const autoControl=(await messages()).filter(m=>m.type==='meeting-setting');
  assert.equal(autoControl.length,1);
  assert.equal(autoControl[0].field,'presentationAutoTouchback');
  assert.equal(autoControl[0].value,false);
  assert.equal(autoControl[0].expectedSettingsRevision,frame.meeting.settingsRevision);
  assert.equal(await js(`${autoTouchback}.getAttribute("aria-checked")`),'true','automatic control waits for the saved preference');
  frame.meeting.autoTouchback=false;await send();
  await js(`__rxReceive({data:${JSON.stringify({type:'ack',requestId:autoControl[0].requestId,accepted:true})}})`);
  assert.equal(await js(`${autoTouchback}.getAttribute("aria-checked")`),'false');
  frame.touchback.masterEnabled=false;await send();
  assert.equal(await js(`getComputedStyle(${autoTouchback}).display`),'none','master off hides automatic control');
  assert.equal(await js('document.getElementById("input-auto-touchback").hidden'),true);
  frame.touchback.masterEnabled=true;await send();
  assert.equal(await js(`${autoTouchback}.getAttribute("aria-checked")`),'false','master changes preserve the preference');
  await messages();frame.internalDebug=true;frame.meeting.layoutMenuOpen=false;frame.meeting.menuOpen=true;await send();
  assert.equal(await js('document.getElementById("meeting-toggle").hidden'),false,'explicit debug startup exposes the original panel');
  assert.equal(await js('document.getElementById("meeting-menu").hidden'),false);
  assert.equal(await js('document.getElementById("input-auto-touchback").getAttribute("aria-checked")'),'false','single-share settings use the same preference');
  frame.internalDebug=false;frame.meeting.layoutMenuOpen=true;await send();
  assert.equal(await js('document.getElementById("meeting-menu").hidden'),true,'stale open state cannot bypass the debug gate');
  await js('document.dispatchEvent(new KeyboardEvent("keydown",{key:"Escape",bubbles:true}))');
  assert((await messages()).some(m=>m.type==='layout-menu'&&m.open===false),'Escape dismisses the layout menu');
  await cdp('Emulation.setDeviceMetricsOverride',{width:300,height:240,deviceScaleFactor:1.5,mobile:false});
  frame.window.bounds.width=300;frame.meeting.layoutMenuBounds={x:8,y:60,width:260,height:172};await send();
  const geometry=await js('(()=>{const menu=document.getElementById("layout-menu").getBoundingClientRect();return {right:menu.right,bottom:menu.bottom,scroll:document.documentElement.scrollWidth}})()');
  assert(geometry.right<=300&&geometry.bottom<=240&&geometry.scroll<=300,'compact viewport retains both modes without overflow');
  await cdp('Input.dispatchMouseEvent',{type:'mouseWheel',x:120,y:182,deltaX:0,deltaY:96});
  for(let i=0;i<30&&!(await js('document.getElementById("layout-menu").scrollTop>0'));++i)await sleep(20);
  assert.equal(await js('document.getElementById("layout-menu").scrollTop>0'),true,'a short layout menu still scrolls with the wheel');
  assert.equal(await js(`(()=>{const button=${autoPrimary},menu=document.getElementById('layout-menu');button.scrollIntoView({block:'nearest'});return button.getBoundingClientRect().bottom<=menu.getBoundingClientRect().bottom;})()`),true,
    'primary selection can be reached in a short window');
  await js('document.getElementById("layout-menu").scrollTop=0');
  await cdp('Emulation.setDeviceMetricsOverride',{width:1280,height:720,deviceScaleFactor:1,mobile:false});
  frame.window.bounds.width=1280;frame.meeting.layoutMenuBounds.height=428;await send();
  const screenshot=await cdp('Page.captureScreenshot',{format:'png'});
  await writeFile(path.join(outputDirectory,'layout-selector-headless.png'),Buffer.from(screenshot.data,'base64'));
  const catalog=JSON.parse(await readFile(new URL('../resources/ui/receiver-text.json',import.meta.url),'utf8'));
  for(const [language,wanted] of [
    ['zh-CN',['网格模式','演示模式','自动进入演示模式','自动切换主分享']],
    ['zh-TW',['網格模式','簡報模式','自動進入簡報模式','自動切換主分享']],
    ['ja-JP',['グリッドモード','プレゼンテーションモード','プレゼンテーションに自動切替','メイン共有を自動切替']],
    ['de-DE',['Rastermodus','Präsentationsmodus','Automatisch zur Präsentation','Hauptfreigabe automatisch wechseln']],
    ['fr-FR',['Grid Mode','Presentation Mode','Auto-enter Presentation','Auto-switch primary share']]
  ]){
    await cdp('Network.setUserAgentOverride',{userAgent,acceptLanguage:language});
    await navigate();
    for(let i=0;i<100&&!(await js('typeof __rxReceive===\"function\"&&!!document.getElementById("layout-toggle")'));++i)await sleep(30);
    await send();
    assert.deepEqual(await js('["layout-grid-label","layout-presentation-label","layout-auto-enter-label","layout-auto-primary-label"].map(id=>document.getElementById(id).textContent)'),wanted,'layout controls follow the user language and English fallback');
    const locale=await js('document.documentElement.lang');
    assert.equal(await js('document.getElementById("layout-auto-primary-help").textContent'),catalog[locale].autoPrimarySelectionHelp,
      'primary selection help follows the same locale as its label');
    assert.equal(await js('document.getElementById("layout-auto-touchback-label").textContent'),catalog[locale].autoTouchback);
    assert.equal(await js('document.getElementById("layout-auto-touchback-help").textContent'),catalog[locale].autoTouchbackHelp);
    assert.equal(await js('document.getElementById("layout-menu").scrollHeight<=document.getElementById("layout-menu").clientHeight'),true,'all localized switches fit the regular menu in '+language);
  }
  console.log('Headless layout selector: default/debug gates, fenced commands, confirmed selection, rejection, Escape, geometry, Figma glyph, hover and translations passed.');
  await cdp('Browser.close').catch(()=>{});
} finally {socket?.close();browser.kill();}
