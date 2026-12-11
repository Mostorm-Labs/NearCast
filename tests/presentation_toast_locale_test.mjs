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
  await cdp('Page.addScriptToEvaluateOnNewDocument',{source:"globalThis.messages=[];globalThis.chrome={webview:{postMessage:message=>messages.push(message),addEventListener:(name,fn)=>{globalThis.receive=fn;}}};"});
  const frame={type:'frame',rows:[],window:{visible:false},meeting:{supported:true,enabled:true,view:'focus',layoutMode:'presentation',revision:'1',settingsRevision:'1',mode:'automatic',page:0,pageCount:1},viewToast:{visible:true,layout:'Grid layout',view:'Focus view'}};
  const macControlNames={
    en:['System Settings','Displays','built-in display','Use as','Mirror for Tail','Optimize for'],
    zh:['系统设置','显示器','内建显示器','用途','Tail 的镜像','适配'],
    'zh-Hant':['系統設定','顯示器','內建顯示器','做為','用作','Tail 的鏡像','最佳化'],
    ja:['システム設定','ディスプレイ','内蔵ディスプレイ','使用形態','解像度の設定'],
    de:['Systemeinstellungen','Displays','integrierte Display','Verwenden als','Optimieren für']
  };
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
    for(const viewport of [1280,360,320]){
      await cdp('Emulation.setDeviceMetricsOverride',{width:viewport,height:720,deviceScaleFactor:1,mobile:false});
      for(const [key,text]of Object.entries(catalog[wantLocale]).filter(([key])=>key.startsWith('notice'))){
        const width=Math.min(520,viewport);
        const helpAction=key==='noticeAppleTailTouchback',height=(width<420?88:64)+(helpAction?40:0);
        const message=text.replace('{source}','NearHub Cast / NearHub Cast Device / AirPlay / WebCast').replace('{device}',catalog[wantLocale].touchbackFirmwareBoth);
        await js(`receive({data:${JSON.stringify({...frame,viewToast:{visible:true,text:message,helpAction,bounds:{x:(viewport-width)/2,y:500,width,height}}})}})`);
        const fits=await js("(()=>{const outer=document.getElementById('view-toast').getBoundingClientRect(),inner=document.getElementById('toast-layout').getBoundingClientRect(),action=document.getElementById('toast-touchback-help');const bottom=action.hidden?outer.bottom:action.getBoundingClientRect().top;return inner.left>=outer.left&&inner.right<=outer.right&&inner.top>=outer.top&&inner.bottom<=bottom})()");
        assert.equal(fits,true,language+' '+key+' fits '+viewport+'px viewport');
      }
      const helpWidth=Math.min(500,viewport-24);
      const helpHeight=viewport===320?216:440;
      await js(`receive({data:${JSON.stringify({...frame,touchbackHelp:{visible:true,bounds:{x:(viewport-helpWidth)/2,y:12,width:helpWidth,height:helpHeight}}})}})`);
      assert.equal(await js("document.getElementById('touchback-help-title').textContent"),catalog[wantLocale].touchbackHelp);
      assert.equal(await js("document.getElementById('touchback-help-ios-devices').textContent"),catalog[wantLocale].touchbackHelpIosDevices);
      assert.equal(await js("document.getElementById('touchback-help-ios-unavailable').textContent"),catalog[wantLocale].touchbackHelpIosUnavailable);
      assert.equal(await js("document.getElementById('touchback-help-app').textContent"),catalog[wantLocale].touchbackHelpApp);
      const emphasized=await js("[...document.querySelectorAll('#touchback-help strong')].map(term=>term.textContent)");
      for(const term of macControlNames[wantLocale])assert(emphasized.includes(term),language+' emphasizes '+term);
      if(wantLocale!=='en')assert(!emphasized.includes('Optimize for'),language+' uses the localized macOS label');
      assert.equal(await js("[...document.querySelectorAll('#touchback-help li')].map(item=>item.textContent).join(' | ')"),
        ['touchbackHelpDisplays','touchbackHelpMirrorBuiltIn','touchbackHelpOptimizeForTail'].map(key=>catalog[wantLocale][key].replaceAll('**','')).join(' | '));
      assert.equal(await js("document.querySelector('#touchback-help a')===null"),true,language+' receiver help has no hyperlinks');
      assert.equal(await js("document.getElementById('touchback-help-download').textContent"),catalog[wantLocale].touchbackHelpDownload,
        language+' instructions tell the sender where to download the app');
      assert.equal(await js("document.getElementById('touchback-help-download-url').textContent"),'https://nearhub.us/castapp');
      const helpBounds=await js("(()=>{const help=document.getElementById('touchback-help');help.scrollTop=help.scrollHeight;return {visible:!help.hidden,width:help.clientWidth,contentWidth:help.scrollWidth,canReachDownload:document.getElementById('touchback-help-download-url').getBoundingClientRect().bottom<=help.getBoundingClientRect().bottom};})()");
      assert(helpBounds.visible&&helpBounds.contentWidth<=helpBounds.width&&helpBounds.canReachDownload,language+' help and download address are readable at '+viewport+'px '+JSON.stringify(helpBounds));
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

  const settingsFrame={...frame,internalDebug:true,window:{visible:true},meeting:{...frame.meeting,menuOpen:true,section:'input'},
    touchbackHelp:{visible:true,bounds:{x:400,y:160,width:480,height:420}}};
  const showLanguage=async(locale,languagePreference,extra={})=>js(`receive({data:${JSON.stringify({...settingsFrame,locale,languagePreference,...extra})}})`);
  const selector="document.getElementById('receiver-language')";
  await showLanguage('en','system');
  assert.equal(await js(`!!${selector}?.getClientRects().length`),true,'open Debug settings exposes the language selector');
  assert.deepEqual(await js(`[...${selector}.options].map(option=>option.value)`),['system','zh','en','ja','de','zh-Hant']);
  for(const choice of ['zh','en','ja','de','zh-Hant','system']){
    await js(`(()=>{messages.length=0;const select=${selector};select.value=${JSON.stringify(choice)};select.dispatchEvent(new Event('change',{bubbles:true}));})()`);
    assert.deepEqual(await js("messages.filter(message=>message.type==='receiver-language')"),[{type:'receiver-language',language:choice}]);
    const locale=choice==='system'?'es-MX':choice,expected=choice==='system'?'en':choice;
    await showLanguage(locale,choice);
    assert.equal(await js(`${selector}.value`),choice,'the receiver confirms the chosen preference independently of the effective language');
    assert.equal(await js('document.documentElement.lang'),expected);
    assert.equal(await js("document.getElementById('input-help').textContent"),catalog[expected].touchbackHelp);
    assert.equal(await js("document.getElementById('touchback-help-ios-unavailable').textContent"),catalog[expected].touchbackHelpIosUnavailable);
    assert.equal(await js("document.getElementById('toast-layout').textContent"),catalog[expected].grid);
  }
  await showLanguage('en','system',{internalDebug:false});
  assert.equal(await js(`!!${selector}.getClientRects().length`),false,'language selection stays behind the Debug settings entry');
  await js(`(()=>{messages.length=0;const select=${selector};select.value='ja';select.dispatchEvent(new Event('change',{bubbles:true}));})()`);
  assert.deepEqual(await js("messages.filter(message=>message.type==='receiver-language')"),[],'hidden settings cannot request a language change');
  console.log('PASS: Debug language selection, shipping toast and touchback help in en/zh/zh-Hant/ja/de, regional variants and native display-language authority.');
}finally{socket?.close();browser.kill();}
