#pragma once
namespace nearcast::webcast {
inline const char* LocalWebCastSenderPage(){return u8R"html(<!doctype html>
<html lang="zh-CN"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>NearHub Cast 本地投屏</title><style>
*{box-sizing:border-box}body{margin:0;min-height:100vh;display:grid;place-items:center;background:#0c1016;color:#fff;font-family:'Segoe UI','Microsoft YaHei',sans-serif}main{width:min(92vw,540px);padding:32px;background:#ffffff08;border:1px solid #ffffff26;border-radius:24px}h1{margin-top:0}p{line-height:1.6;color:#bdc7d8}input,button{font:inherit;padding:12px;border-radius:8px;border:1px solid #ffffff33}input{background:#162437;color:white;width:100%;letter-spacing:5px}button{background:#429bfc;color:#071525;cursor:pointer;margin:12px 8px 0 0}button:disabled{opacity:.4;cursor:default}label{display:block;margin-top:20px}label input{width:auto}#status{min-height:52px}video{width:100%;max-height:220px;background:black;border-radius:10px}video[hidden]{display:none}.secondary{background:transparent;color:white}
</style></head><body><main><h1>NearHub Cast 本地投屏</h1><p>与接收端连接到同一局域网，输入屏幕上的本地投屏码。</p>
<form id="connect-form"><input id="code" maxlength="8" autocomplete="off" aria-label="本地投屏码" placeholder="输入本地投屏码" required><button id="connect">连接接收端</button></form>
<p id="status" role="status">尚未连接</p><label><input type="checkbox" id="audio" checked> 同时共享声音（如浏览器支持）</label>
<button id="share" disabled>选择屏幕或窗口</button><button id="stop" class="secondary" disabled>停止共享</button><button id="disconnect" class="secondary" disabled>断开连接</button>
<video id="preview" autoplay muted playsinline hidden></video><p>画面由本机浏览器直接发送到接收端。本页不录制、不上传画面。</p></main><script>
(()=>{'use strict';
const $=id=>document.getElementById(id),status=text=>{$('status').textContent=text;};
let ws,pc,dc,stream,room,user,host,token='',closed=true,epoch=0,retry,chain=Promise.resolve(),ice=[];
let sourceRevision=0n,sourceKey='';
const platform=()=>{const p=navigator.userAgentData?.platform??navigator.platform??'',a=navigator.userAgent??'';return /Android/i.test(a)?'android':/iPhone|iPad|iPod/i.test(a)||(/Mac/i.test(p)&&navigator.maxTouchPoints>1)?'ios':/Win/i.test(p)?'windows':/Mac/i.test(p)?'macos':/Linux/i.test(p)?'linux':'unknown';};
function publishSource(){
 if(dc?.readyState!=='open'||!room||!user||!host)return;
 const surface=stream?.getVideoTracks()[0]?.getSettings?.().displaySurface;
 const source={platform:platform(),clientKind:'web',product:'webcast',displaySurface:['monitor','window','browser'].includes(surface)?surface:'unknown'},key=JSON.stringify(source);
 if(key!==sourceKey){sourceKey=key;sourceRevision++;}
 dc.send(JSON.stringify({action:'nearcast-source',data:{version:1,roomId:room,senderUserId:user,receiverUserId:host,revision:String(sourceRevision),source}}));
}
const send=m=>{if(ws?.readyState===WebSocket.OPEN)ws.send(JSON.stringify(m));};
const context=()=>({roomId:room,userId:user,hostUserId:host,targetId:host});
const signal=(type,payload)=>{if(dc?.readyState==='open')dc.send(JSON.stringify({action:'webrtc-signal',data:{type,payload}}));else send({type,...context(),[type==='ice-candidate'?'candidate':type]:payload});};
const ordered=fn=>{const tag=epoch;chain=chain.then(()=>{if(!closed&&tag===epoch)return fn();}).catch(()=>{if(!closed&&tag===epoch)status('协商失败，请断开后重新连接');});};
async function offer(){const active=pc,tag=epoch;if(!active)return;const description=await active.createOffer();if(closed||tag!==epoch||pc!==active)return;await active.setLocalDescription(description);if(!closed&&tag===epoch&&pc===active)signal('offer',active.localDescription.toJSON());}
async function apply(type,payload){
 const active=pc,tag=epoch;if(!active)return;
 if(type==='answer'){await active.setRemoteDescription(payload);if(closed||tag!==epoch||pc!==active)return;for(const c of ice.splice(0))await active.addIceCandidate(c);}
 else if(type==='ice-candidate'){if(active.remoteDescription)await active.addIceCandidate(payload);else if(ice.length<128)ice.push(payload);}
}
function stopShare(){const active=stream;stream=null;if(!closed)publishSource();if(active)for(const t of active.getTracks())t.stop();if(pc)for(const t of pc.getTransceivers())if(t.sender.track)pc.removeTrack(t.sender);$('preview').srcObject=null;$('preview').hidden=true;$('stop').disabled=true;}
function disconnect(){closed=true;epoch++;clearTimeout(retry);send({type:'leave',...context()});stopShare();if(dc)dc.close();if(pc)pc.close();if(ws)ws.close();ws=pc=dc=null;room=user=host=undefined;token='';ice=[];chain=Promise.resolve();$('share').disabled=$('disconnect').disabled=true;$('connect').disabled=false;status('已断开连接');}
function peer(){
 const active=pc=new RTCPeerConnection({iceServers:[]});dc=pc.createDataChannel('control');
 pc.onicecandidate=e=>{if(!closed&&pc===active&&e.candidate)signal('ice-candidate',e.candidate.toJSON());};
 sourceRevision=0n;sourceKey='';
 dc.onopen=()=>{if(closed||pc!==active)return;publishSource();$('share').disabled=false;status('已连接，请选择要分享的屏幕或窗口');};
 dc.onclose=()=>{if(!closed&&pc===active){stopShare();$('share').disabled=true;status('投屏连接已关闭，请重新连接');}};
 dc.onmessage=e=>{if(closed||pc!==active)return;try{const m=JSON.parse(e.data);if(m.action==='leave'){disconnect();status('接收端已结束本路投屏');}else if(m.action==='webrtc-signal')ordered(()=>apply(m.data.type,m.data.payload));}catch{status('收到无效控制消息');}};
 pc.onconnectionstatechange=()=>{if(pc===active&&pc.connectionState==='failed'){stopShare();$('share').disabled=true;status('投屏连接失败，请重新连接');}};
 ordered(offer);
}
function open(tag){
 const url=new URL(location.href);url.protocol='wss:';url.pathname='/';url.search='';url.hash='';url.searchParams.set('role','sender');url.searchParams.set('name','Browser');if(token)url.searchParams.set('token',token);
 const socket=ws=new WebSocket(url);
 socket.onmessage=e=>{if(closed||tag!==epoch||socket!==ws)return;let m;try{m=JSON.parse(e.data);}catch{return;}
  if(m.type==='ping'){send({type:'pong',ts:m.ts});return;}
  if(m.type==='reconnection_token'){token=m.token;if(!room)send({type:'join',pairCode:$('code').value.trim().toUpperCase(),name:'Browser'});return;}
  if(m.type==='connected'){if(room&&user&&user!==m.userId){disconnect();status('会话已过期，请输入新的本地投屏码重新连接');return;}user=m.userId;return;}
  if(m.type==='joined'&&m.userId===user){room=m.roomId;host=m.hostUserId;if(!pc)peer();$('disconnect').disabled=false;return;}
  if(m.type==='restored'){room=m.roomId;host=m.hostUserId;status(stream?'投屏中，信令已恢复':'连接已恢复，可选择分享内容');return;}
  if(m.type==='answer')ordered(()=>apply('answer',m.answer));
  else if(m.type==='ice-candidate')ordered(()=>apply('ice-candidate',m.candidate));
  else if(['room_closed','peer_leave'].includes(m.type)){disconnect();status('接收端已结束连接');}
  else if(m.type==='join_failed'){disconnect();status('无法加入，请确认本地投屏码是否仍有效');}
  else if(m.type==='error'){status('信令请求未生效，请重新连接');}
 };
 socket.onclose=()=>{if(closed||tag!==epoch||socket!==ws)return;status(stream?'信令中断，现有投屏继续；正在重连':'正在重新连接接收端');retry=setTimeout(()=>open(tag),2000);};
 socket.onerror=()=>{if(!closed&&tag===epoch)status('无法连接本地服务，请确认地址和本机证书');};
}
$('connect-form').onsubmit=e=>{e.preventDefault();disconnect();closed=false;const tag=++epoch;$('connect').disabled=true;$('disconnect').disabled=false;status('正在连接接收端…');open(tag);};
$('disconnect').onclick=disconnect;
$('share').onclick=async()=>{
 const tag=epoch;let captured,replaced=false;$('share').disabled=true;
 try{
  if(!navigator.mediaDevices?.getDisplayMedia)throw new Error('capture');
  // Capture starts only from this user gesture. Reconnect never replays consent.
  captured=await navigator.mediaDevices.getDisplayMedia({video:true,audio:$('audio').checked});
  if(closed||tag!==epoch||!pc){for(const t of captured.getTracks())t.stop();return;}
  stopShare();stream=captured;replaced=true;publishSource();
  for(const track of stream.getTracks())pc.addTrack(track,stream);
  for(const t of pc.getTransceivers())if(t.sender.track){const kind=t.sender.track.kind;const codecs=RTCRtpSender.getCapabilities(kind)?.codecs.filter(c=>c.mimeType.toLowerCase()===(kind==='video'?'video/h264':'audio/opus'))||[];if(!codecs.length||!t.setCodecPreferences)throw new Error('codec');t.setCodecPreferences(codecs);}
  $('preview').srcObject=stream;$('preview').hidden=false;$('stop').disabled=false;
  stream.getVideoTracks()[0].onended=()=>{if(stream===captured){stopShare();ordered(offer);status('已停止共享，可重新选择内容');}};
  ordered(async()=>{await offer();if(!closed&&tag===epoch)status('正在共享到接收端');});
 }catch(e){if(captured)for(const t of captured.getTracks())t.stop();if(replaced)stopShare();status(e?.name==='NotAllowedError'?(stream?'已取消选屏，当前共享继续':'已取消选屏，可重新选择'):'无法共享：请使用支持 H.264 屏幕共享的桌面浏览器');}
 finally{if(tag===epoch&&!closed)$('share').disabled=dc?.readyState!=='open';}
};
$('stop').onclick=()=>{stopShare();ordered(offer);status('已停止共享，可重新选择内容');};
window.addEventListener('pagehide',disconnect);
})();
</script></body></html>)html";}
}
