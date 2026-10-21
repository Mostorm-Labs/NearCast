#pragma once
#include "ui/NearHubGlass.h"
#include <string>
namespace nearcast::ui {
// Keep each wide literal below the VS 2022 limit; runtime concatenation
// preserves the page bytes without a single oversized compiler literal.
inline const wchar_t* PresentationControlsPage() { static const auto page=std::wstring(LR"html(<!doctype html>
<html><head><meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'">
<style>)html")+NearHubGlassStyles()+LR"html(
*{box-sizing:border-box}html,body{margin:0;width:100%;height:100%;overflow:hidden;background:transparent;font-family:'Segoe UI',sans-serif;touch-action:none}
.toolbar{position:absolute;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:8px;padding:4px 6px;border-radius:var(--ds-panel-radius);opacity:0;visibility:hidden;transition:opacity .18s,visibility .18s;pointer-events:none}
.toolbar.visible{opacity:1;visibility:visible;pointer-events:auto}
button{width:44px;height:44px;flex:0 0 44px;display:grid;place-items:center;border:1.5px solid var(--ds-glass);border-radius:16px;background:var(--ds-surface-2);backdrop-filter:blur(20px);color:var(--ds-content-primary);cursor:pointer;touch-action:manipulation;padding:9px}
button:hover,button:focus-visible{background:#ffffff26;outline:2px solid var(--ds-primary);outline-offset:-2px}
button:disabled{opacity:.45;cursor:wait}button[aria-pressed="true"]{background:var(--ds-primary-glass);color:var(--ds-primary)}
button.waiting{border-style:dashed}.stop:hover{background:#f4433626;border-color:var(--ds-status-error)}svg{width:24px;height:24px;fill:none;stroke:currentColor;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
#pairing{position:absolute;display:flex;align-items:center;gap:12px;padding:0 8px;overflow-x:auto;overflow-y:hidden;scrollbar-width:thin;background:transparent;color:#fff;cursor:default;touch-action:none}
#pairing[hidden]{display:none}
#pairing .code-entry:only-child{flex:1 1 0;min-width:0;max-width:100%}
#window-toolbar{position:absolute;display:flex;align-items:center;justify-content:flex-end;gap:4px;padding:4px 6px;border:0;border-bottom:1px solid var(--ds-glass);border-radius:0;z-index:3;opacity:0;visibility:hidden;pointer-events:none;transition:opacity .18s,visibility .18s;touch-action:none;user-select:none}
#window-toolbar.visible{opacity:1;visibility:visible;pointer-events:auto}
#window-toolbar button{border:1.5px solid var(--ds-glass);border-radius:16px;background:var(--ds-surface-2);width:48px;flex-basis:48px}
#window-toolbar button:hover,#window-toolbar button:focus-visible{background:rgba(255,255,255,.22)}
#window-toolbar svg{width:20px;height:20px;stroke-width:1.5}
#meeting-toggle{position:absolute;left:8px;top:6px;width:44px!important;flex-basis:44px!important}
#meeting-menu{position:absolute;left:8px;top:60px;width:280px;max-width:calc(100% - 16px);height:302px;max-height:calc(100% - 68px);overflow:auto;z-index:5;padding:12px;color:#fff;border-radius:12px}
#meeting-menu[hidden],#meeting-toggle[hidden]{display:none}
#meeting-menu button{display:flex;align-items:center;justify-content:space-between;width:100%;height:36px;flex-basis:36px;border-radius:8px;padding:6px 10px;margin:4px 0;font-size:13px}
#meeting-menu .pages{display:flex;gap:8px}#meeting-menu .pages button{width:50%}
#meeting-result{display:block;font-size:12px;min-height:16px;color:var(--ds-content-secondary)}
.sidebar-shortcut{position:absolute;z-index:4;border-radius:12px;padding:8px;color:#fff;opacity:0;visibility:hidden;pointer-events:none;transition:opacity .18s,visibility .18s}
.sidebar-shortcut.visible{opacity:1;visibility:visible;pointer-events:auto}.sidebar-shortcut[hidden]{display:none}
#waiting-share{position:absolute;display:grid;place-content:center;overflow:hidden;container-type:size;padding:20px;border-radius:0;color:var(--ds-content-primary);pointer-events:none}
#waiting-share[hidden]{display:none}
#waiting-share .waiting-copy{position:relative;z-index:1;max-width:1080px;text-align:center;font-family:'Segoe UI',sans-serif}
#waiting-share .waiting-label{font-size:clamp(16px,3.5cqw,36px);font-weight:500;color:var(--ds-content-secondary)}
#waiting-share h1{font-size:clamp(20px,5.5cqw,56px);line-height:1.3;margin:clamp(10px,5cqh,40px) 0;font-weight:700;text-wrap:balance}
#waiting-share p{font-size:clamp(14px,3cqw,34px);line-height:1.4;margin:0;color:var(--ds-content-secondary)}
#waiting-share svg{position:absolute;fill:none;stroke:none;pointer-events:none}
#waiting-share .waiting-rings{width:40%;height:65%;top:0;left:0}
#waiting-share .waiting-mark{width:12%;height:22%;right:4%;bottom:7%}
#waiting-share.compact{padding:18px;border-radius:0}
#waiting-share.compact .waiting-copy{max-width:340px}
#waiting-share.compact .waiting-label{font-size:14px}
#waiting-share.compact h1{font-size:22px;margin:12px 0}
#waiting-share.compact p{font-size:15px;max-width:min(264px,calc(100% - 44px));margin:0 auto}
)html"+LR"html(</style></head><body><header id="window-toolbar" class="glass-panel" aria-label="Pairing and window controls" aria-hidden="true" inert>
<button type="button" id="meeting-toggle" aria-label="Presentation settings" title="Presentation settings" hidden><svg viewBox="0 0 24 24"><path d="M3 4h18v16H3zM17 4v16M17 10h4m-4 5h4"/></svg></button>
<section id="pairing" aria-label="Pairing code" hidden></section>
<button type="button" id="window-minimize" aria-label="Minimize" title="Minimize"><svg viewBox="0 0 24 24"><path d="M5 16h14"/></svg></button>
<button type="button" id="window-maximize" aria-label="Fullscreen" title="Fullscreen"><svg viewBox="0 0 24 24"><path d="M8 3H3v5m13-5h5v5M3 16v5h5m13-5v5h-5"/></svg></button>
</header><section id="meeting-menu" class="glass-panel" aria-label="Presentation settings" hidden>
<button type="button" id="meeting-enabled" aria-pressed="true">Presentation: On</button>
<button type="button" id="meeting-mode">Entry: Manual</button>
<button type="button" id="meeting-side">List on right · 84/16</button>
<button type="button" id="meeting-follow" aria-pressed="true">Follow main audio: On</button>
<button type="button" id="meeting-split">Back to split</button>
<div class="pages"><button type="button" id="meeting-prev">Previous</button><button type="button" id="meeting-next">Next</button></div>
<span id="meeting-result" role="status" aria-live="polite"></span>
</section>
<button type="button" id="sidebar-left" class="sidebar-shortcut glass-panel" aria-label="Move preview list to the left" title="Move preview list to the left" hidden><svg viewBox="0 0 24 24"><path d="m15 5-7 7 7 7"/></svg></button>
<button type="button" id="sidebar-right" class="sidebar-shortcut glass-panel" aria-label="Move preview list to the right" title="Move preview list to the right" hidden><svg viewBox="0 0 24 24"><path d="m9 5 7 7-7 7"/></svg></button>
<section id="waiting-share" class="glass-panel" role="status" aria-live="polite" hidden>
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
<div class="waiting-copy"><div class="waiting-label">Waiting for sharing</div>
<h1>Choose what to share on your device</h1><p>Select a screen or window, then share it here.</p></div>
</section><script>
(()=>{
)html"+LR"html(  'use strict';
  const views=new Map();let request=0;
  const key=t=>JSON.stringify([t.sessionId,t.sessionGeneration,t.slotId,t.bindingGeneration,t.lifecycleGeneration]);
  const live=v=>v.node.isConnected&&views.get(key(v.row.target))===v;
  const send=m=>chrome.webview.postMessage(m);
  const windowBar=document.getElementById('window-toolbar'),maximize=document.getElementById('window-maximize');
  let maximizedIcon=null;
  const windowAction=action=>{if(windowBar.classList.contains('visible')&&!windowBar.inert)send({type:'window',action});};
  const windowHold=held=>{if(!held||windowBar.classList.contains('visible'))send({type:'window-hold',held});};
  document.getElementById('window-minimize').addEventListener('click',()=>windowAction('minimize'));
  maximize.addEventListener('click',()=>windowAction('toggle-fullscreen'));
  let meeting=null,meetingPending=null;
  const meetingMenu=document.getElementById('meeting-menu'),meetingToggle=document.getElementById('meeting-toggle');
  const meetingButton=id=>document.getElementById('meeting-'+id);
  meetingToggle.addEventListener('click',()=>{if(windowBar.classList.contains('visible')&&meeting?.supported)send({type:'meeting-menu',open:meetingMenu.hidden});});
  function setting(field,value,shortcut=false){
    if(!meeting?.supported||meetingPending)return;
    if(shortcut){if(!meeting.enabled||!meeting.primaryTarget||!windowBar.classList.contains('visible')||meeting.sidebar===value)return;}
    else if(meetingMenu.hidden)return;
    meetingPending='meeting-'+String(++request);meetingButton('result').textContent='Applying…';
    send({type:'meeting-setting',requestId:meetingPending,field,value,expectedSettingsRevision:meeting.settingsRevision});updateMeeting(meeting);
  }
  function meetingFocus(display,page){
    if(!meeting?.primaryTarget||meetingMenu.hidden||meetingPending)return;
    meetingPending='meeting-'+String(++request);
    send({type:'control',requestId:meetingPending,action:display,target:meeting.primaryTarget,expectedMeetingRevision:meeting.revision,...(page===undefined?{}:{sidebarPage:page})});updateMeeting(meeting);
  }
  meetingButton('enabled').addEventListener('click',()=>setting('presentationEnabled',!meeting.enabled));
  meetingButton('mode').addEventListener('click',()=>setting('presentationMode',meeting.mode==='manual'?'automatic':'manual'));
  meetingButton('side').addEventListener('click',()=>setting('presentationSidebar',meeting.sidebar==='right'?'left':'right'));
  meetingButton('follow').addEventListener('click',()=>setting('presentationAudioFollow',!meeting.audioFollow));
  meetingButton('split').addEventListener('click',()=>meetingFocus('split'));
  meetingButton('prev').addEventListener('click',()=>meetingFocus('primary',meeting.page-1));
  meetingButton('next').addEventListener('click',()=>meetingFocus('primary',meeting.page+1));
  for(const side of ['left','right'])document.getElementById('sidebar-'+side).addEventListener('click',e=>{
    e.stopPropagation();if(!e.currentTarget.hidden)setting('presentationSidebar',side,true);
  });
)html"+LR"html(  function updateMeeting(value){
    meeting=value||null;const supported=!!meeting?.supported;
    meetingToggle.hidden=!supported;meetingMenu.hidden=!(supported&&meeting.menuOpen&&windowBar.classList.contains('visible'));
    for(const id of ['enabled','mode','side','follow','split','prev','next'])meetingButton(id).disabled=!!meetingPending;
    for(const side of ['left','right']){
      const button=document.getElementById('sidebar-'+side),shortcut=meeting?.sideShortcuts?.find(s=>s.side===side),r=shortcut?.bounds;
      const visible=!!(supported&&meeting.enabled&&meeting.primaryTarget&&meeting.sidebar!==side&&windowBar.classList.contains('visible')&&r&&
        ['x','y','width','height'].every(k=>Number.isFinite(r[k]))&&r.width>0&&r.height>0);
      button.hidden=!shortcut;button.classList.toggle('visible',visible);button.inert=!visible;button.setAttribute('aria-hidden',String(!visible));button.disabled=!!meetingPending||!visible;
      if(visible)Object.assign(button.style,{left:r.x+'px',top:r.y+'px',width:r.width+'px',height:r.height+'px'});
    }
    if(!supported)return;
    meetingButton('enabled').textContent='Presentation: '+(meeting.enabled?'On':'Off');meetingButton('enabled').setAttribute('aria-pressed',String(!!meeting.enabled));
    meetingButton('mode').textContent='Entry: '+(meeting.mode==='automatic'?'Automatic':'Manual');
    meetingButton('side').textContent='List on '+meeting.sidebar+' · 84/16';
    meetingButton('follow').textContent='Follow main audio: '+(meeting.audioFollow?'On':'Off');meetingButton('follow').setAttribute('aria-pressed',String(!!meeting.audioFollow));
    meetingButton('split').disabled=!!meetingPending||!meeting.primaryTarget;
    meetingButton('prev').disabled=!!meetingPending||!meeting.primaryTarget||meeting.page===0;
    meetingButton('next').disabled=!!meetingPending||!meeting.primaryTarget||meeting.page+1>=meeting.pageCount;
  }
  // Hover/focus are activity pulses, never permanent visibility holds.
  windowBar.addEventListener('pointerenter',()=>windowHold(true));
  windowBar.addEventListener('pointerleave',()=>windowHold(false));
  windowBar.addEventListener('focusin',()=>windowHold(true));
  windowBar.addEventListener('focusout',()=>windowHold(false));
  windowBar.addEventListener('keydown',()=>windowHold(true));
  windowBar.addEventListener('dblclick',e=>{if(!e.target.closest('button,#pairing'))windowAction('toggle-fullscreen');});
  function updateWindow(value){
    const visible=!!value?.visible,r=value?.bounds;
    windowBar.classList.toggle('visible',visible);windowBar.inert=!visible;windowBar.setAttribute('aria-hidden',String(!visible));
    if(r&&['x','y','width','height'].every(k=>Number.isFinite(r[k])))Object.assign(windowBar.style,{left:r.x+'px',top:r.y+'px',width:r.width+'px',height:r.height+'px'});
    const restore=!!value?.fullscreen;maximize.title=restore?'Restore':'Fullscreen';maximize.setAttribute('aria-label',maximize.title);
    if(maximizedIcon!==restore){maximizedIcon=restore;maximize.innerHTML=restore?'<svg viewBox="0 0 24 24"><path d="M8 5V3h13v13h-2M3 8h13v13H3z"/></svg>':'<svg viewBox="0 0 24 24"><path d="M8 3H3v5m13-5h5v5M3 16v5h5m13-5v5h-5"/></svg>';}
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
    waiting.querySelector('.waiting-label').textContent=count>1?'Waiting for sharing · '+count+' devices':'Waiting for sharing';
  }
)html"+LR"html(  function updatePairing(value){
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
  let lastMove=null;
  document.addEventListener('pointermove',e=>{if(e.pointerType!=='mouse')return;if(lastMove&&lastMove.x===e.clientX&&lastMove.y===e.clientY)return;lastMove={x:e.clientX,y:e.clientY};send({type:'reveal',motion:true,...lastMove});});
  function action(v,kind){
    if(!live(v)||v.pending||!v.row.visible)return;
    v.pending=String(++request);v.audio.disabled=v.stop.disabled=true;
    send({type:'control',requestId:v.pending,action:kind,target:v.row.target,...(kind==='audio'?{enabled:!v.row.enabled}:{})});
  }
  function hold(v,enabled){if(live(v))send({type:'hold',held:enabled,target:v.row.target});}
  function create(row){
    const node=document.createElement('nav');node.className='toolbar glass-panel';node.setAttribute('aria-label','Source controls');
    const audio=document.createElement('button'),stop=document.createElement('button');
    audio.type=stop.type='button';audio.innerHTML=speaker;stop.innerHTML=close;stop.className='stop';
    stop.title='Stop this source';stop.setAttribute('aria-label','Stop this source');node.append(audio,stop);document.body.append(node);
    const v={node,audio,stop,row,pending:null};
    // Activation uses click only: pointerdown/up never issue duplicate touch commands.
    audio.addEventListener('click',()=>action(v,'audio'));stop.addEventListener('click',()=>action(v,'stop'));
    node.addEventListener('pointerenter',()=>hold(v,true));node.addEventListener('pointerleave',()=>hold(v,false));
    node.addEventListener('pointerdown',()=>hold(v,true));node.addEventListener('pointerup',e=>{if(e.pointerType!=='mouse')hold(v,false);});
    node.addEventListener('pointercancel',()=>hold(v,false));
    node.addEventListener('focusin',()=>hold(v,true));node.addEventListener('focusout',()=>hold(v,false));
    node.addEventListener('keydown',()=>hold(v,true));
    return v;
  }
)html"+LR"html(  chrome.webview.addEventListener('message',e=>{
    const m=e.data;if(!m||typeof m!=='object')return;
    if(m.type==='ack'){
      if(meetingPending===m.requestId){meetingPending=null;meetingButton('result').textContent=m.accepted?(meeting?.canPersist?'Applied':'Applied for this run'):'Not applied. Check current state and try again.';updateMeeting(meeting);}
      for(const v of views.values())if(v.pending===m.requestId){v.pending=null;v.audio.disabled=!!v.row.audioLocked||v.row.interactive===false;v.stop.disabled=v.row.interactive===false;
        if(!m.accepted)v.node.title='Action was not applied. Try again.';}
      return;
    }
    if(m.type!=='frame'||!Array.isArray(m.rows))return;
    updateWindow(m.window);
    updateMeeting(m.meeting);
    updatePairing(m.pairing);
    updateWaiting(m.waitingShare);
    const live=new Set();
    for(const row of m.rows){
      const k=key(row.target);live.add(k);let v=views.get(k);if(!v){v=create(row);views.set(k,v);}v.row=row;
      const r=row.toolbar;Object.assign(v.node.style,{left:r.x+'px',top:r.y+'px',width:r.width+'px',height:r.height+'px'});
      // Native host supplies physical-pixel bounds divided by rasterization DPI.
      const s=r.width/56;v.node.style.gap=8*s+'px';v.node.style.padding=2*s+'px '+4*s+'px';
      for(const b of [v.audio,v.stop])Object.assign(b.style,{width:44*s+'px',height:44*s+'px',flexBasis:44*s+'px',padding:9*s+'px'});
      v.node.classList.toggle('visible',row.visible);
      v.audio.setAttribute('aria-pressed',String(row.enabled));v.audio.classList.toggle('waiting',row.enabled&&!row.effective);
      v.audio.title=row.enabled?(row.effective?'Mute this source':'Audio enabled, waiting for audio. Click to mute.'):'Enable audio';
      v.audio.disabled=!!v.pending||!!row.audioLocked||row.interactive===false;v.stop.disabled=!!v.pending||row.interactive===false;
      if(row.audioLocked)v.audio.title='Turn off Follow main audio to select another audio source';
      v.audio.setAttribute('aria-label',row.enabled?'Mute this source':'Enable audio');
      v.audio.querySelector('.wave').style.display=row.enabled?'':'none';v.audio.querySelector('.cross').style.display=row.enabled?'none':'';
    }
    for(const [k,v]of views)if(!live.has(k)){
      views.delete(k);v.audio.disabled=v.stop.disabled=true;v.node.remove();
    }
  });
  send({type:'ready'});
})();
</script></body></html>)html"; return page.c_str(); }
}
