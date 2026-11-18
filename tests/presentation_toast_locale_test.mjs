// Runs the shipping page in a headless browser; never changes Windows language or desktop input.
import assert from 'node:assert/strict';
import {spawn,execFileSync} from 'node:child_process';
import {mkdtemp,mkdir,readFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import path from 'node:path';
import {pathToFileURL} from 'node:url';
const [exe,out]=process.argv.slice(2);
assert(exe&&out,'Usage: node presentation_toast_locale_test.mjs page-exe output-directory');
await mkdir(out,{recursive:true});const pageFile=path.join(out,'receiver-page.html');
execFileSync(exe,['--dump-page',pageFile],{windowsHide:true,stdio:'pipe'});
const profile=await mkdtemp(path.join(tmpdir(),'nearcast-toast-locale-'));
const browser=spawn(process.env.NEARCAST_TEST_EDGE||'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe',
  ['--headless=new','--disable-gpu','--no-first-run','--disable-extensions','--remote-debugging-port=0','--remote-allow-origins=*',`--user-data-dir=${profile}`,'about:blank'],{windowsHide:true,stdio:'ignore'});
const sleep=ms=>new Promise(ok=>setTimeout(ok,ms));let socket;
try{
  let port;
  for(let i=0;i<200;++i){try{port=Number((await readFile(path.join(profile,'DevToolsActivePort'),'utf8')).split('\n')[0]);break;}catch{await sleep(50);}}
  assert(port,'headless browser starts');
  const tabs=await(await fetch(`http://127.0.0.1:${port}/json/list`)).json();
  socket=new WebSocket(tabs.find(tab=>tab.type==='page').webSocketDebuggerUrl);
  await new Promise((ok,no)=>{socket.onopen=ok;socket.onerror=no;});
  let next=0,loaded=0;const pending=new Map();
  socket.onmessage=e=>{const m=JSON.parse(e.data),p=pending.get(m.id);if(m.method==='Page.loadEventFired')++loaded;if(p){pending.delete(m.id);clearTimeout(p.timer);m.error?p.no(Error(JSON.stringify(m.error))):p.ok(m.result);}};
  const cdp=(method,params={})=>new Promise((ok,no)=>{const id=++next,timer=setTimeout(()=>no(Error(method+' timed out')),10000);pending.set(id,{ok,no,timer});socket.send(JSON.stringify({id,method,params}));});
  const js=async expression=>{const r=await cdp('Runtime.evaluate',{expression,returnByValue:true,awaitPromise:true});assert(!r.exceptionDetails,JSON.stringify(r.exceptionDetails));return r.result.value;};
  await cdp('Page.enable');const userAgent=(await cdp('Browser.getVersion')).userAgent;
  const catalog=JSON.parse(await readFile(new URL('../resources/ui/receiver-text.json',import.meta.url),'utf8'));
  await cdp('Emulation.setDeviceMetricsOverride',{width:1280,height:720,deviceScaleFactor:1,mobile:false});
  await cdp('Page.addScriptToEvaluateOnNewDocument',{source:"globalThis.chrome={webview:{postMessage:()=>{},addEventListener:(name,fn)=>{globalThis.receive=fn;}}};"});
  const frame={type:'frame',rows:[],window:{visible:false},meeting:{supported:true,enabled:true,view:'focus',layoutMode:'presentation',revision:'1',settingsRevision:'1',mode:'automatic',page:0,pageCount:1},viewToast:{visible:true,layout:'Grid layout',view:'Focus view'}};
  const cases=[
    ['ja-JP','ja','グリッドモード','フォーカス表示','プレゼンテーションモード'],
    ['en-US','en','Grid Mode','Focus view','Presentation Mode'],
    ['zh-CN','zh','网格模式','聚焦视图','演示模式'],
    ['zh-TW','zh-Hant','網格模式','聚焦檢視','簡報模式'],
    ['zh-HK','zh-Hant','網格模式','聚焦檢視','簡報模式'],
    ['zh-Hans-HK','zh','网格模式','聚焦视图','演示模式'],
    ['de-DE','de','Rastermodus','Fokusansicht','Präsentationsmodus'],
    ['de-CH','de','Rastermodus','Fokusansicht','Präsentationsmodus'],
    ['fr-FR','en','Grid Mode','Focus view','Presentation Mode']
  ];
  for(const [language,wantLocale,grid,focus,presentation]of cases){
    await cdp('Network.setUserAgentOverride',{userAgent,acceptLanguage:language});
    const before=loaded;await cdp('Page.navigate',{url:pathToFileURL(path.resolve(pageFile)).href});
    for(let i=0;i<200&&loaded===before;++i)await sleep(30);
    assert(loaded>before,'page loaded for '+language);
    await js(`receive({data:${JSON.stringify(frame)}})`);
    assert.equal(await js("document.getElementById('toast-layout').textContent"),grid,language+' layout toast');
    assert.equal(await js("document.getElementById('toast-view').textContent"),focus,language+' view toast');
    assert.equal(await js("document.getElementById('layout-presentation-label').textContent"),presentation,language+' layout selector');
    assert.equal(await js('document.documentElement.lang'),wantLocale,language+' normalized page language');
    for(const viewport of [1280,360]){
      await cdp('Emulation.setDeviceMetricsOverride',{width:viewport,height:720,deviceScaleFactor:1,mobile:false});
      for(const [key,text]of Object.entries(catalog[wantLocale]).filter(([key])=>key.startsWith('notice'))){
        const width=Math.min(520,viewport-8);
        await js(`receive({data:${JSON.stringify({...frame,viewToast:{visible:true,text:text.replace('{source}','NearHub Cast / AirPlay / WebCast'),bounds:{x:4,y:500,width,height:64}}})}})`);
        const fits=await js("(()=>{const outer=document.getElementById('view-toast').getBoundingClientRect(),inner=document.getElementById('toast-layout').getBoundingClientRect();return inner.left>=outer.left&&inner.right<=outer.right&&inner.top>=outer.top&&inner.bottom<=outer.bottom})()");
        assert.equal(fits,true,language+' '+key+' fits '+viewport+'px viewport');
      }
    }
    await cdp('Emulation.setDeviceMetricsOverride',{width:1280,height:720,deviceScaleFactor:1,mobile:false});
  }
  // Windows display language has authority over a differing WebView language.
  await js(`receive({data:${JSON.stringify({...frame,locale:'ja'})}})`);
  assert.equal(await js("document.getElementById('toast-layout').textContent"),'グリッドモード','native locale overrides browser locale');
  await js(`receive({data:${JSON.stringify({...frame,locale:'es-MX'})}})`);
  assert.equal(await js("document.getElementById('toast-layout').textContent"),'Grid Mode','unsupported native locale falls back to English');
  await js(`receive({data:${JSON.stringify({...frame,locale:'de',viewToast:{visible:true,layout:'Presentation layout',view:'Sidebar view'}})}})`);
  assert.equal(await js("document.getElementById('toast-view').textContent"),'Seitenleistenansicht');
  console.log('PASS: shipping toast and layout UI in en/zh/ja/de, regional variants, English fallback and native display-language authority.');
}finally{socket?.close();browser.kill();}
