#pragma once
namespace nearcast::ui {
inline const wchar_t* PresentationControlsPage() { return LR"html(<!doctype html>
<html><head><meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'">
<style>
*{box-sizing:border-box}html,body{margin:0;width:100%;height:100%;overflow:hidden;background:transparent;font-family:'Segoe UI',sans-serif}
.toolbar{position:absolute;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:8px;padding:4px 6px;border-radius:28px;background:rgba(20,22,27,.68);opacity:0;visibility:hidden;transition:opacity .18s,visibility .18s;pointer-events:none}
.toolbar.visible{opacity:1;visibility:visible;pointer-events:auto}
button{width:44px;height:44px;flex:0 0 44px;display:grid;place-items:center;border:1px solid rgba(255,255,255,.3);border-radius:50%;background:rgba(0,0,0,.4);color:#fff;cursor:pointer;touch-action:manipulation;padding:9px}
button:hover,button:focus-visible{background:rgba(255,255,255,.2);outline:2px solid white;outline-offset:-2px}
button:disabled{opacity:.45;cursor:wait}button[aria-pressed="true"]{background:rgba(57,150,225,.5)}
button.waiting{border-style:dashed}.stop:hover{background:#9c3039}svg{width:24px;height:24px;fill:none;stroke:currentColor;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
#pairing{position:absolute;display:flex;flex-wrap:wrap;align-content:flex-start;gap:8px;padding:8px 12px;overflow-y:auto;border-radius:12px;background:rgba(20,22,27,.88);color:#fff;z-index:1}
#pairing[hidden]{display:none}.code-entry{flex:1 1 210px;min-width:0;height:52px;text-align:center;overflow:hidden}
.code-label{font-size:12px;line-height:18px;color:#bdc7d8;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.code-value{font:600 28px/34px Consolas,monospace;letter-spacing:4px;white-space:nowrap}
.code-status{font-size:14px;line-height:34px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
#window-toolbar{position:absolute;display:flex;align-items:center;justify-content:flex-end;gap:4px;padding:6px 8px;background:transparent;z-index:3;opacity:0;visibility:hidden;pointer-events:none;transition:opacity .18s,visibility .18s;touch-action:none;user-select:none}
#window-toolbar.visible{opacity:1;visibility:visible;pointer-events:auto}
#window-toolbar button{border:0;border-radius:8px;background:rgba(20,22,27,.36);width:48px;flex-basis:48px}
#window-toolbar button:hover,#window-toolbar button:focus-visible{background:rgba(255,255,255,.22)}
#window-toolbar .window-close:hover{background:#b32635}
#window-toolbar svg{width:20px;height:20px;stroke-width:1.5}
#waiting-share{position:absolute;display:grid;place-content:center;overflow:hidden;container-type:size;padding:20px;border-radius:16px;background:#0c1016;color:#fff;pointer-events:none}
#waiting-share[hidden]{display:none}
#waiting-share .waiting-copy{position:relative;z-index:1;max-width:1080px;text-align:center;font-family:'Segoe UI','Microsoft YaHei UI','Microsoft YaHei',sans-serif}
#waiting-share .waiting-label{font-size:clamp(16px,3.5cqw,36px);font-weight:500;color:#bdc7d8}
#waiting-share h1{font-size:clamp(20px,5.5cqw,56px);line-height:1.3;margin:clamp(10px,5cqh,40px) 0;font-weight:700;text-wrap:balance}
#waiting-share p{font-size:clamp(14px,3cqw,34px);line-height:1.4;margin:0;color:#bdc7d8}
#waiting-share svg{position:absolute;fill:none;stroke:none;pointer-events:none}
#waiting-share .waiting-rings{width:40%;height:65%;top:0;left:0}
#waiting-share .waiting-mark{width:12%;height:22%;right:4%;bottom:7%}
#waiting-share.compact{padding:18px;border:1px solid #ffffff26;background:rgba(12,16,22,.95)}
#waiting-share.compact .waiting-copy{max-width:340px}
#waiting-share.compact .waiting-label{font-size:14px}
#waiting-share.compact h1{font-size:22px;margin:12px 0}
#waiting-share.compact p{font-size:15px}
</style></head><body><header id="window-toolbar" aria-label="窗口控制" aria-hidden="true" inert>
<button type="button" id="window-minimize" aria-label="最小化" title="最小化"><svg viewBox="0 0 24 24"><path d="M5 16h14"/></svg></button>
<button type="button" id="window-maximize" aria-label="最大化" title="最大化"><svg viewBox="0 0 24 24"><path d="M5 5h14v14H5z"/></svg></button>
<button type="button" id="window-close" class="window-close" aria-label="关闭窗口，继续后台接收" title="关闭窗口，继续后台接收"><svg viewBox="0 0 24 24"><path d="m6 6 12 12M18 6 6 18"/></svg></button>
</header><section id="waiting-share" role="status" aria-live="polite" hidden>
<!-- Launcher WaitingShare.vue artwork, exact source and hashes in resources/webcast/README.md. -->
<svg class="waiting-rings" viewBox="0 0 516 532" aria-hidden="true" xmlns="http://www.w3.org/2000/svg">
<circle cx="93.5" cy="109.5" r="422.5" fill="#429BFC" fill-opacity="0.1"/>
<circle cx="93.501" cy="109.501" r="297.587" fill="#429BFC" fill-opacity="0.15"/>
<circle cx="93.4996" cy="109.5" r="150.63" fill="url(#paint0_radial_4733_825)" fill-opacity="0.4"/>
<defs><radialGradient id="paint0_radial_4733_825" cx="0" cy="0" r="1" gradientUnits="userSpaceOnUse" gradientTransform="translate(93.4996 109.5) rotate(90) scale(150.63)">
<stop stop-color="#429BFC"/><stop offset="1" stop-color="#275C96"/>
</radialGradient></defs></svg>
<svg class="waiting-mark" viewBox="0 0 392 392" aria-hidden="true" xmlns="http://www.w3.org/2000/svg">
<path d="M362 246.956C361.994 296.01 303.595 321.607 267.471 288.394L134.747 166.367L129.365 327.475C128.458 354.616 105.712 375.877 78.5542 374.972C51.3965 374.066 30.1226 351.333 31.0279 324.192L39.4498 71.5468C41.0103 24.9114 94.9374 0.884283 130.554 29.0784L133.943 31.9771L263.592 151.175V102.315C263.592 75.1574 285.622 53.1415 312.796 53.1415C339.971 53.1415 362 75.1574 362 102.315V246.956Z" fill="url(#paint0_linear_4745_874)"/>
<defs><linearGradient id="paint0_linear_4745_874" x1="196.5" y1="17" x2="196.5" y2="375" gradientUnits="userSpaceOnUse">
<stop stop-color="#429BFC"/><stop offset="1" stop-color="#A0CEFF"/>
</linearGradient></defs></svg>
<div class="waiting-copy"><div class="waiting-label">等待投屏</div>
<h1>请在你的设备上选择要分享的内容</h1><p>在设备窗口中选择并共享到此屏幕</p></div>
</section><section id="pairing" aria-label="投屏码" hidden></section><script>
(()=>{
  'use strict';
  const views=new Map();let request=0;
  const key=t=>JSON.stringify([t.sessionId,t.sessionGeneration,t.slotId,t.bindingGeneration,t.lifecycleGeneration]);
  const live=v=>v.node.isConnected&&views.get(key(v.row.target))===v;
  const send=m=>chrome.webview.postMessage(m);
  const windowBar=document.getElementById('window-toolbar'),maximize=document.getElementById('window-maximize');
  let maximizedIcon=null;
  const windowAction=action=>{if(windowBar.classList.contains('visible')&&!windowBar.inert)send({type:'window',action});};
  const windowHold=held=>{if(!held||windowBar.classList.contains('visible'))send({type:'window-hold',held});};
  document.getElementById('window-minimize').addEventListener('click',()=>windowAction('minimize'));
  maximize.addEventListener('click',()=>windowAction('toggle-maximize'));
  document.getElementById('window-close').addEventListener('click',()=>windowAction('close'));
  windowBar.addEventListener('pointerenter',()=>windowHold(true));
  windowBar.addEventListener('pointerleave',()=>windowHold(windowBar.contains(document.activeElement)));
  windowBar.addEventListener('pointerdown',e=>{windowHold(true);if(!e.target.closest('button')&&(e.pointerType!=='mouse'||e.button===0))windowAction('drag');});
  windowBar.addEventListener('pointerup',e=>{if(e.pointerType!=='mouse')windowHold(false);});
  windowBar.addEventListener('pointercancel',()=>windowHold(false));
  windowBar.addEventListener('focusin',()=>windowHold(true));
  windowBar.addEventListener('focusout',()=>queueMicrotask(()=>windowHold(windowBar.contains(document.activeElement))));
  windowBar.addEventListener('dblclick',e=>{if(!e.target.closest('button'))windowAction('toggle-maximize');});
  function updateWindow(value){
    const visible=!!value?.visible,r=value?.bounds;
    windowBar.classList.toggle('visible',visible);windowBar.inert=!visible;windowBar.setAttribute('aria-hidden',String(!visible));
    if(r&&['x','y','width','height'].every(k=>Number.isFinite(r[k])))Object.assign(windowBar.style,{left:r.x+'px',top:r.y+'px',width:r.width+'px',height:r.height+'px'});
    const restore=!!(value?.maximized||value?.fullscreen);maximize.title=restore?'还原':'最大化';maximize.setAttribute('aria-label',maximize.title);
    if(maximizedIcon!==restore){maximizedIcon=restore;maximize.innerHTML=restore?'<svg viewBox="0 0 24 24"><path d="M8 5V3h13v13h-2M3 8h13v13H3z"/></svg>':'<svg viewBox="0 0 24 24"><path d="M5 5h14v14H5z"/></svg>';}
  }
  const pairing=document.getElementById('pairing');let lastPairing='';
  const waiting=document.getElementById('waiting-share');let lastWaiting='';
  function updateWaiting(value){
    const signature=JSON.stringify(value||null);if(signature===lastWaiting)return;lastWaiting=signature;
    const r=value?.bounds,count=value?.count;
    waiting.hidden=!(Number.isInteger(count)&&count>0&&count<=17&&r&&
      ['x','y','width','height'].every(k=>Number.isFinite(r[k]))&&r.width>0&&r.height>0);
    if(waiting.hidden)return;
    Object.assign(waiting.style,{left:r.x+'px',top:r.y+'px',width:r.width+'px',height:r.height+'px'});
    waiting.classList.toggle('compact',!!value.compact);
    waiting.querySelector('.waiting-label').textContent=count>1?'等待投屏 · '+count+' 台设备':'等待投屏';
  }
  function updatePairing(value){
    const signature=JSON.stringify(value||null);if(signature===lastPairing)return;lastPairing=signature;
    pairing.replaceChildren();pairing.hidden=true;
    if(!value||!value.bounds||!Array.isArray(value.entries))return;
    const r=value.bounds;if(!['x','y','width','height'].every(k=>Number.isFinite(r[k]))||r.width<=0||r.height<=0)return;
    for(const entry of value.entries.slice(0,53)){
      if(!entry||typeof entry.label!=='string'||typeof entry.code!=='string'||typeof entry.status!=='string')continue;
      const node=document.createElement('div');node.className='code-entry';
      const label=document.createElement('div');label.className='code-label';label.textContent=entry.label.slice(0,96);
      const content=document.createElement('div');content.className=entry.code?'code-value':'code-status';
      content.textContent=(entry.code||entry.status).slice(0,entry.code?64:128);node.append(label,content);pairing.append(node);
    }
    Object.assign(pairing.style,{left:r.x+'px',top:r.y+'px',width:r.width+'px',height:r.height+'px'});
    pairing.hidden=!pairing.children.length;
  }
  const speaker='<svg viewBox="0 0 24 24"><path d="M3 9v6h4l5 4V5L7 9H3"/><path class="wave" d="M16 8c3 2 3 6 0 8m3-11c5 4 5 10 0 14"/><path class="cross" d="m16 9 6 6m0-6-6 6"/></svg>';
  const close='<svg viewBox="0 0 24 24"><path d="m6 6 12 12M18 6 6 18"/></svg>';
  document.addEventListener('pointerdown',e=>{if(!e.target.closest('button'))send({type:'reveal',x:e.clientX,y:e.clientY});});
  document.addEventListener('pointermove',e=>{if(e.pointerType==='mouse')send({type:'reveal',x:e.clientX,y:e.clientY});});
  function action(v,kind){
    if(!live(v)||v.pending||!v.row.visible)return;
    v.pending=String(++request);v.audio.disabled=v.stop.disabled=true;
    send({type:'control',requestId:v.pending,action:kind,target:v.row.target,...(kind==='audio'?{enabled:!v.row.enabled}:{})});
  }
  function hold(v,enabled){if(live(v))send({type:'hold',held:enabled,target:v.row.target});}
  function create(row){
    const node=document.createElement('nav');node.className='toolbar';node.setAttribute('aria-label','本路投屏控制');
    const audio=document.createElement('button'),stop=document.createElement('button');
    audio.type=stop.type='button';audio.innerHTML=speaker;stop.innerHTML=close;stop.className='stop';
    stop.title='结束本路投屏';stop.setAttribute('aria-label','结束本路投屏');node.append(audio,stop);document.body.append(node);
    const v={node,audio,stop,row,pending:null};
    // Activation uses click only: pointerdown/up never issue duplicate touch commands.
    audio.addEventListener('click',()=>action(v,'audio'));stop.addEventListener('click',()=>action(v,'stop'));
    node.addEventListener('pointerenter',()=>hold(v,true));node.addEventListener('pointerleave',()=>hold(v,node.contains(document.activeElement)));
    node.addEventListener('pointerdown',()=>hold(v,true));node.addEventListener('pointerup',e=>{if(e.pointerType!=='mouse')hold(v,false);});
    node.addEventListener('pointercancel',()=>hold(v,false));
    node.addEventListener('focusin',()=>hold(v,true));node.addEventListener('focusout',()=>queueMicrotask(()=>hold(v,node.contains(document.activeElement))));
    return v;
  }
  chrome.webview.addEventListener('message',e=>{
    const m=e.data;if(!m||typeof m!=='object')return;
    if(m.type==='ack'){
      for(const v of views.values())if(v.pending===m.requestId){v.pending=null;v.audio.disabled=v.stop.disabled=false;
        if(!m.accepted)v.node.title='操作未生效，请重试';}
      return;
    }
    if(m.type!=='frame'||!Array.isArray(m.rows))return;
    updateWindow(m.window);
    updatePairing(m.pairing);
    updateWaiting(m.waitingShare);
    const live=new Set();
    for(const row of m.rows){
      const k=key(row.target);live.add(k);let v=views.get(k);if(!v){v=create(row);views.set(k,v);}v.row=row;
      const r=row.toolbar;Object.assign(v.node.style,{left:r.x+'px',top:r.y+'px',width:r.width+'px',height:r.height+'px'});
      // Native host supplies physical-pixel bounds divided by rasterization DPI.
      const s=r.width/56;v.node.style.gap=8*s+'px';v.node.style.padding=4*s+'px '+6*s+'px';
      for(const b of [v.audio,v.stop])Object.assign(b.style,{width:44*s+'px',height:44*s+'px',flexBasis:44*s+'px',padding:9*s+'px'});
      v.node.classList.toggle('visible',row.visible);
      v.audio.setAttribute('aria-pressed',String(row.enabled));v.audio.classList.toggle('waiting',row.enabled&&!row.effective);
      v.audio.title=row.enabled?(row.effective?'静音本路':'本路已开启，等待音频；点击静音'):'开启本路声音';
      v.audio.setAttribute('aria-label',row.enabled?'静音本路':'开启本路声音');
      v.audio.querySelector('.wave').style.display=row.enabled?'':'none';v.audio.querySelector('.cross').style.display=row.enabled?'none':'';
    }
    for(const [k,v]of views)if(!live.has(k)){
      views.delete(k);v.audio.disabled=v.stop.disabled=true;v.node.remove();
    }
  });
  send({type:'ready'});
})();
</script></body></html>)html"; }
}
