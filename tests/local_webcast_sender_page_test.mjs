import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
const pageHeader=process.argv[2] ?? new URL('../src/webcast/LocalWebCastSenderPage.h',import.meta.url);
const page=fs.readFileSync(pageHeader,'utf8');
const script=page.match(/<script>([\s\S]*?)<\/script>/)[1];
const elements=new Map();
const element=id=>{if(!elements.has(id))elements.set(id,{value:id==='code'?'TEST':'',checked:true,disabled:false,hidden:false});return elements.get(id);};
const sockets=[],peers=[],timers=new Map(),events=new Map();let serial=0,captures=0,cancelCapture=false;
class Socket{
 static OPEN=1;
 constructor(url){this.url=String(url);this.sent=[];this.readyState=1;sockets.push(this);}
 send(text){this.sent.push(JSON.parse(text));}
 close(){this.readyState=3;this.onclose?.();}
 message(value){this.onmessage?.({data:JSON.stringify(value)});}
}
class Peer{
 constructor(){this.transceivers=[];this.localDescription=null;peers.push(this);}
 createDataChannel(){return this.dc={readyState:'open',sent:[],send(text){this.sent.push(JSON.parse(text));},close(){this.readyState='closed';}};}
 createOffer(){return Promise.resolve({type:'offer',sdp:'fixture'});}
 setLocalDescription(value){this.localDescription={...value,toJSON(){return {...value};}};return Promise.resolve();}
 setRemoteDescription(value){this.remoteDescription=value;return Promise.resolve();}
 addIceCandidate(){return Promise.resolve();}
 addTrack(track){const t={sender:{track},setCodecPreferences(codecs){this.codecs=codecs;}};this.transceivers.push(t);return t.sender;}
 getTransceivers(){return this.transceivers;}
 removeTrack(sender){sender.track=null;}
 close(){this.closed=true;}
}
const tracks=[];
vm.runInNewContext(script,{document:{getElementById:element},window:{addEventListener:(type,fn)=>events.set(type,fn)},location:{href:'https://127.0.0.1:9999/#/sender'},URL,
 WebSocket:Socket,RTCPeerConnection:Peer,RTCRtpSender:{getCapabilities:kind=>({codecs:[{mimeType:kind==='video'?'video/H264':'audio/opus'},{mimeType:kind==='video'?'video/VP8':'audio/PCMU'}]})},
 navigator:{platform:'Win32',mediaDevices:{async getDisplayMedia(){captures++;if(cancelCapture)throw {name:'NotAllowedError'};const current=['video','audio'].map(kind=>({kind,stopped:false,getSettings:()=>({displaySurface:'monitor'}),stop(){this.stopped=true;}}));tracks.push(...current);return {getTracks:()=>current,getVideoTracks:()=>current.filter(t=>t.kind==='video')};}}},
 setTimeout:fn=>{timers.set(++serial,fn);return serial;},clearTimeout:id=>timers.delete(id)});
const settle=()=>new Promise(resolve=>setImmediate(resolve));
function connect(user='sender'){
 element('connect-form').onsubmit({preventDefault(){}});const ws=sockets.at(-1);
 assert.equal(new URL(ws.url).searchParams.get('role'),'sender');
 ws.message({type:'connected',userId:user});ws.message({type:'reconnection_token',token:'fixture-local-token'});
 assert.equal(ws.sent.at(-1).type,'join');ws.message({type:'joined',userId:user,roomId:'room',hostUserId:'host'});return ws;
}
let ws=connect();await settle();const pc=peers.at(-1);pc.dc.onopen();
assert.equal(pc.dc.sent.find(m=>m.action==='nearcast-source').data.source.clientKind,'web');
assert.equal(captures,0,'connecting the data-first peer never requests screen capture');
assert.ok(ws.sent.some(m=>m.type==='offer')||pc.dc.sent.some(m=>m.data?.type==='offer'));
await element('share').onclick();await settle();assert.equal(captures,1);
assert.deepEqual(JSON.parse(JSON.stringify(pc.dc.sent.filter(m=>m.action==='nearcast-source').at(-1).data.source)),{platform:'windows',clientKind:'web',product:'webcast',displaySurface:'monitor'});
assert.equal(element('stop').disabled,false);assert.equal(element('preview').srcObject.getTracks().length,2);
for(const t of pc.transceivers)assert.equal(t.codecs.length,1,'only native-supported H264/Opus codecs are offered');
assert.ok(pc.dc.sent.some(m=>m.action==='webrtc-signal'&&m.data.type==='offer'),'media renegotiates over established control channel');
ws.onclose();assert.equal(timers.size,1);[...timers.values()][0]();timers.clear();const reconnect=sockets.at(-1);
assert.equal(new URL(reconnect.url).searchParams.get('token'),'fixture-local-token');
reconnect.message({type:'connected',userId:'sender'});reconnect.message({type:'reconnection_token',token:'fixture-local-token'});reconnect.message({type:'restored',userId:'sender',roomId:'room',hostUserId:'host'});
assert.equal(captures,1,'signaling reconnect cannot replay display-capture consent');assert.equal(peers.at(-1),pc);
ws.message({type:'room_closed'});assert.equal(pc.closed,undefined,'old websocket epoch cannot close restored media');
cancelCapture=true;await element('share').onclick();assert.equal(captures,2);assert.ok(tracks.every(t=>!t.stopped),'canceling a replacement chooser preserves current media');assert.match(element('status').textContent,/当前共享继续/);cancelCapture=false;
reconnect.message({type:'connected',userId:'different-after-server-restart'});assert.equal(pc.closed,true);assert.ok(tracks.every(t=>t.stopped));
assert.match(element('status').textContent,/会话已过期/);assert.equal(captures,2,'unknown restarted session requires fresh user action');
ws=connect('sender2');await settle();peers.at(-1).dc.onopen();cancelCapture=true;await element('share').onclick();assert.equal(captures,3);assert.match(element('status').textContent,/已取消/);
cancelCapture=false;await element('share').onclick();await settle();const current=element('preview').srcObject;
pc.dc.onclose();pc.dc.onmessage({data:JSON.stringify({action:'leave'})});assert.equal(element('preview').srcObject,current,'late retired data channel cannot stop new capture or disconnect new session');
assert.ok(current.getTracks().every(t=>!t.stopped));element('stop').onclick();await settle();assert.ok(tracks.every(t=>t.stopped));
events.get('pagehide')();assert.equal(sockets.at(-1).readyState,3);assert.equal(peers.at(-1).closed,true);
console.log('Offline sender data-first flow, codec selection, consent, reconnect fencing, cancellation and stop passed.');
