import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import ts from "typescript";

const source = readFileSync(new URL("../src/unified-control.ts", import.meta.url), "utf8");
const compiled = ts.transpileModule(source, { compilerOptions: { module: ts.ModuleKind.ES2022, target: ts.ScriptTarget.ES2022 } }).outputText.replaceAll('"./touchback-view.mjs"',JSON.stringify(new URL("../src/touchback-view.mjs",import.meta.url).href));
const { UnifiedDebugState, WebCastBackendDebugState, decimal, unifiedStatusParams, touchbackMethod } = await import(`data:text/javascript;base64,${Buffer.from(compiled).toString("base64")}`);
let uuid = 0;
const id = () => `00000000-0000-4000-8000-${String(++uuid).padStart(12, "0")}`;
const epoch = id(), nextEpoch = id();
const caps = { runtimeInstanceId: epoch, supportedControlVersions: [1],
  methods: ["cast.stopPresentation", "cast.setSessionAudioEnabled", "cast.setPresentationSettings"],
  audioPolicy: { supportsPerSessionEnable: true }, presentationSettings: { fields: ["layoutMode","contentAdaptation","audioControlMode","audioMixMode","capacity","enabledProtocols","profileHint"], supportsPersistence: true } };
const target = { session: { id: "source-a", generation: "18446744073709551614" }, slotId: 0,
  bindingGeneration: "9007199254740993", lifecycleGeneration: "12" };
const snapshot = { controlSync: { controlVersion: 1, runtimeInstanceId: epoch, revision: "9007199254740993", eventSequence: "10" },
  receivers: [{ receiverId: "airplay", protocol: "airplay", state: "ready" }],
  sessions: [{ receiverId: "airplay", protocol: "airplay", session: target.session }],
  presentation: { lifecycleGeneration: "12", slots: [{ occupied: true, slotId: 0, bindingGeneration: target.bindingGeneration, target }] },
  audioPolicy: {}, window: {}, presentationSettings: { settingsRevision: "9007199254740993", settingsEventSequence: "20", lockedFields: [],
    configured: { capacity: 2 }, appliedControlRevision: "9007199254740993" } };
assert.deepEqual(unifiedStatusParams, { controlVersion: 1, include: ["unifiedControl","presentationSettings"] });
assert.equal(decimal("18446744073709551615"), 18446744073709551615n);
for (const bad of [1, "01", "-1", "18446744073709551616"]) assert.throws(() => decimal(bad));
const state = new UnifiedDebugState(id);
assert.throws(() => state.prepare("cast.stopPresentation", {}), /Refresh/);
state.acceptCapabilities(caps); assert.equal(state.acceptSnapshot(snapshot), true);
const choice = state.targets()[0];
assert.match(choice.label, /airplay/);
const stop = state.prepare("cast.stopPresentation", { reason: "debugger" }, choice.key);
assert.deepEqual(stop.target, target); assert.equal(stop.target.bindingGeneration, "9007199254740993");
const again = state.prepare("cast.stopPresentation", {}, choice.key);
assert.notEqual(stop.commandId, again.commandId); assert.equal(stop.clientInstanceId, again.clientInstanceId);
for (const [field, value] of Object.entries({ layoutMode:"grid",contentAdaptation:"auto-fit",audioControlMode:"manual",audioMixMode:"mix",capacity:4,enabledProtocols:["airplay","webcast"],profileHint:"unified" })) {
  const params = state.prepare("cast.setPresentationSettings", { patch:{[field]:value},persist:false });
  assert.equal(params.expectedSettingsRevision, "9007199254740993"); assert.equal(params.persist, false);
}
assert.throws(() => state.prepare("cast.setPresentationSettings", { patch:{capacity:4} }), /explicit persist/);
assert.throws(() => state.prepare("cast.setPresentationSettings", { patch:{capacity:4,layoutMode:"grid",contentAdaptation:"auto-fit"},persist:false }), /One setting/);
const locked = structuredClone(snapshot);locked.presentationSettings.lockedFields=["capacity"];state.acceptSnapshot(locked);
assert.throws(() => state.prepare("cast.setPresentationSettings", { patch:{capacity:4},persist:true }), /locked/);
state.acceptSnapshot(snapshot);
state.recordSent("cast.stopPresentation", stop);
const query = state.prepare("cast.getControlOperation", {});
assert.equal(query.commandId, stop.commandId); assert.equal(query.runtimeInstanceId, epoch);
state.acceptOperation({ ...query, state:"applied" });state.acceptOperation({ ...query, state:"queued" });
assert.equal(state.lastOperation.state, "applied", "late queued messages cannot undo immutable terminal results");
const event = { context: { controlVersion:1,runtimeInstanceId:epoch,eventSequence:"12",revision:"9007199254740994",partIndex:0,partCount:2,batchId:"12" }, sessions:[] };
assert.equal(state.observeEvent("cast.sessionsChanged",event), true);
assert.equal(state.stale, true); assert.deepEqual(state.targets(), [], "partial feature groups are not installed");
assert.equal(state.acceptSnapshot(snapshot), false, "P0 barrier rejects in-flight stale snapshots");
const newer = structuredClone(snapshot);newer.controlSync.eventSequence="13";newer.controlSync.revision="9007199254740994";
assert.equal(state.acceptSnapshot(newer), true);
assert.equal(state.observeEvent("cast.sessionsChanged", event), false, "old events below the snapshot barrier are ignored");
state.observeEvent("cast.presentationSettingsChanged", { settingsContext:{controlVersion:1,runtimeInstanceId:epoch,settingsEventSequence:"21",settingsRevision:"9007199254740994"} });
assert.equal(state.acceptSnapshot(newer), false, "independent P1 barrier is also required");
newer.presentationSettings.settingsEventSequence="21";assert.equal(state.acceptSnapshot(newer), true);
state.beginConnection(); assert.equal(state.stale,true); assert.equal(state.capabilities,undefined);
assert.deepEqual(state.prepare("cast.getControlOperation", {}), query, "reconnect queries original identity, never a replacement command");
state.acceptCapabilities({...caps,runtimeInstanceId:nextEpoch});
assert.throws(() => state.acceptSnapshot(snapshot), /another runtime/);
assert.throws(() => state.prepare("cast.stopPresentation", {},choice.key), /Refresh/);
const replacement = structuredClone(newer);replacement.controlSync.runtimeInstanceId=nextEpoch;
replacement.presentation.slots[0].target.session={id:"source-b",generation:"1"};replacement.presentation.slots[0].target.bindingGeneration="9007199254740994";
replacement.presentation.slots[0].bindingGeneration="9007199254740994";
replacement.sessions[0].session=replacement.presentation.slots[0].target.session;
state.acceptSnapshot(replacement);
assert.throws(() => state.prepare("cast.stopPresentation", {},choice.key), /current occupied/);
assert.deepEqual(state.prepare("cast.getControlOperation", {}), query, "runtime restart does not rewrite unknown query identity");
const invalid = structuredClone(replacement); invalid.presentation.slots[0].target.bindingGeneration="3";
assert.throws(() => state.acceptSnapshot(invalid), /fence/);
console.log("Unified debugger: exact fences, uint64, six fields, lock/persist, dual snapshot barriers, reconnect/epoch and immutable results passed.");

const meetingState = new UnifiedDebugState(id);
const meetingCaps = structuredClone(caps);meetingCaps.methods.push("cast.setPresentationFocus");meetingCaps.meetingPresentation={supportsAudioFollow:true};
meetingCaps.presentationSettings.fields.push("presentationMode","presentationSidebar","presentationAudioFollow");
const meetingSnapshot=structuredClone(snapshot);meetingSnapshot.presentation.meeting={revision:"9007199254740995",primary:target.session,sidebarPageCount:2};
meetingState.acceptCapabilities(meetingCaps);meetingState.acceptSnapshot(meetingSnapshot);
const meetingChoice=meetingState.targets()[0];
const focus=meetingState.prepare("cast.setPresentationFocus",{display:"sidebar",sidebarPage:1},meetingChoice.key);
assert.equal(focus.expectedMeetingRevision,"9007199254740995");assert.deepEqual(focus.target,target);
assert.throws(()=>meetingState.prepare("cast.setPresentationFocus",{display:"grid",sidebarPage:0},meetingChoice.key),/page/);
assert.throws(()=>meetingState.prepare("cast.setPresentationFocus",{display:"sidebar",sidebarPage:2},meetingChoice.key),/page/);
const follow=meetingState.prepare("cast.setPresentationSettings",{patch:{presentationAudioFollow:false},persist:true});
assert.equal(follow.persist,true);assert.equal(follow.patch.presentationAudioFollow,false);
const baseSplit=structuredClone(meetingSnapshot);delete baseSplit.presentation.meeting.primary;meetingState.acceptSnapshot(baseSplit);
assert.throws(()=>meetingState.prepare("cast.setPresentationFocus",{display:"grid"},meetingChoice.key),/current primary/);
console.log("Meeting debugger: advertised methods, exact revision, explicit focus/split, page bounds and saved false passed.");

const backendCaps = {...caps, webcastBackend:{supportsSnapshot:true,supportsEvents:true,sequenceModel:"independent-full-state"},
  methods:[...caps.methods,"cast.getWebCastBackendState"], events:["cast.webcastBackendChanged"]};
const backendValue = (sequence, revision=sequence) => ({ backendContext:{controlVersion:1,runtimeInstanceId:epoch,
  backendRevision:String(revision),backendEventSequence:String(sequence)},state:{enabled:true,state:"ready",selectedBackend:"cloud",
  cloud:{state:"ready",transportConnected:true,retainedPeerCount:1,connectedPeerCount:1},local:{fallbackEnabled:true,
  serviceState:"dormant",startAttempts:"0",signaling:{state:"offline",transportConnected:false,retainedPeerCount:0,connectedPeerCount:0}}}});
const backend = new WebCastBackendDebugState();backend.acceptCapabilities(caps);
assert.equal(backend.supported,false,"older receiver does not implicitly support backend query");
backend.acceptCapabilities(backendCaps);
assert.equal(backend.observeEvent("cast.webcastBackendChanged",backendValue(2)),true,"buffer event before snapshot");
assert.equal(backend.acceptSnapshot(backendValue(1)),true);
assert.equal(backend.snapshot.backendContext.backendEventSequence,"2","query/event race replays only contiguous buffered full states");
assert.equal(backend.observeEvent("cast.webcastBackendChanged",backendValue(1)),false,"old events discarded");
assert.equal(backend.observeEvent("cast.sessionsChanged",{}),false,"P0 stream remains independent");
assert.equal(backend.observeEvent("cast.webcastBackendChanged",backendValue(4)),true,"gap invalidates state");
assert.equal(backend.stale,true);assert.equal(backend.acceptSnapshot(backendValue(2)),false);
assert.equal(backend.acceptSnapshot(backendValue(4)),true,"current snapshot recovers gap without command replay");
assert.equal(backend.acceptSnapshot(backendValue(3)),false,"late response cannot regress state");
assert.equal(backend.acceptSnapshot(backendValue(4)),true);
const big=backendValue("9007199254740993");assert.equal(backend.acceptSnapshot(big),true,"uint64 beyond JS safe number stays exact");
for(const invalid of [1,"01","-1","18446744073709551616"]){const bad=structuredClone(big);bad.backendContext.backendRevision=invalid;assert.throws(()=>backend.acceptSnapshot(bad));}
const invalidPort=backendValue(8);invalidPort.state.local.servicePort=70000;assert.throws(()=>backend.acceptSnapshot(invalidPort));
const future=backendValue("9007199254740994");future.futureOptional={enabled:true};assert.equal(backend.acceptSnapshot(future),true);
const tinyBackend=new WebCastBackendDebugState(1);tinyBackend.acceptCapabilities(backendCaps);
tinyBackend.observeEvent("cast.webcastBackendChanged",backendValue(1));assert.throws(()=>tinyBackend.observeEvent("cast.webcastBackendChanged",backendValue(2)),/overflow/);
tinyBackend.observeEvent("cast.webcastBackendChanged",backendValue(1));assert.throws(()=>tinyBackend.observeEvent("cast.webcastBackendChanged",backendValue(1)),/overflow/);
assert.equal(tinyBackend.stale,true);assert.equal(tinyBackend.acceptSnapshot(backendValue(1)),false,"overflow requires snapshot at or beyond discarded event barrier");assert.equal(tinyBackend.acceptSnapshot(backendValue(2)),true);
backend.acceptCapabilities({...backendCaps,runtimeInstanceId:nextEpoch});assert.equal(backend.snapshot,undefined);
assert.throws(()=>backend.acceptSnapshot(future),/epoch/);backend.beginConnection();assert.equal(backend.supported,false);
console.log("WebCast backend independent mirror, snapshot race, gaps, bounds, epochs and compatibility passed");

const focusState = new UnifiedDebugState(id);
const focusCaps = {...caps,methods:[...caps.methods,"cast.setPresentationFocus"],meetingPresentation:{supportsFocusView:true}};
const focusSnapshot = structuredClone(snapshot);
focusSnapshot.presentation.meeting={primary:target.session,revision:"9007199254740995",view:"focus",sidebarPageCount:1};
focusState.acceptCapabilities(focusCaps);assert.equal(focusState.acceptSnapshot(focusSnapshot),true);
const focusChoice=focusState.targets()[0];
assert.equal(focusState.prepare("cast.setPresentationFocus",{display:"focus"},focusChoice.key).expectedMeetingRevision,"9007199254740995");
assert.equal(focusState.prepare("cast.setPresentationFocus",{display:"sidebar"},focusChoice.key).display,"sidebar");
focusState.acceptCapabilities({...focusCaps,meetingPresentation:{}});focusState.acceptSnapshot(focusSnapshot);
assert.throws(()=>focusState.prepare("cast.setPresentationFocus",{display:"focus"},focusChoice.key),/unavailable/);
console.log("Focus/Sidebar explicit views preserve exact revision and require advertised capability");

const eventMirror = new UnifiedDebugState(id);
eventMirror.acceptCapabilities(caps);eventMirror.acceptSnapshot(snapshot);
for(let sequence=11;sequence<51;sequence++)eventMirror.observeEvent("cast.presentationChanged",{context:{controlVersion:1,runtimeInstanceId:epoch,eventSequence:String(sequence),revision:"9007199254740994"},presentation:{meeting:{view:"focus"}}});
assert.equal(eventMirror.presentationEvents.length,32,"Presentation history is bounded");
assert.equal(eventMirror.presentationEvents.at(-1).sequence,"50");
assert.equal(eventMirror.presentationEvents.at(-1).revision,"9007199254740994","revision remains exact decimal text");
assert.equal(eventMirror.stale,true);
assert.equal(eventMirror.snapshot.presentation.meeting,undefined,"observed event payload is never installed as a partial snapshot");
eventMirror.observeEvent("cast.presentationChanged",{context:{controlVersion:1,runtimeInstanceId:epoch,eventSequence:"50",revision:"9007199254740994"}});
assert.equal(eventMirror.presentationEvents.length,32,"duplicate event does not add history");
eventMirror.observeEvent("cast.presentationSettingsChanged",{settingsContext:{controlVersion:1,runtimeInstanceId:epoch,settingsEventSequence:"21",settingsRevision:"9007199254740995"}});
assert.equal(eventMirror.presentationEvents.at(-1).stream,"settings","settings cursor is independent");
eventMirror.beginConnection();assert.equal(eventMirror.presentationEvents.length,0,"reconnect resets connection-scoped history");
console.log("Presentation control event observations: bounded history, exact dual cursors, duplicate filtering and complete-snapshot barrier passed.");

const touchState=new UnifiedDebugState(id);
const touchCaps={...caps,methods:[...caps.methods,"cast.getTouchbackState","cast.setTouchbackEnabled","cast.getInputMode","cast.setInputMode","cast.getTouchbackMaster","cast.setTouchbackMaster"],touchback:{inputTypes:["touch"],formats:["input-sample-v1"]}};
const touchSnapshot=structuredClone(snapshot);touchSnapshot.sessions[0].protocol="webcast";
touchState.acceptCapabilities(touchCaps);touchState.acceptSnapshot(touchSnapshot);
const tk=touchState.targets()[0].key,enableTouch=touchState.prepare("cast.setTouchbackEnabled",{enabled:true},tk);
assert.deepEqual(enableTouch.target,{sessionId:target.session.id,sessionGeneration:target.session.generation,slotId:"0",bindingGeneration:target.bindingGeneration,lifecycleGeneration:target.lifecycleGeneration});
assert.equal(enableTouch.enabled,true);assert.match(enableTouch.commandId,/^[0-9a-f-]{36}$/);
assert.deepEqual(touchState.prepare("cast.getTouchbackState",{},tk),{target:enableTouch.target});
assert.notEqual(touchState.prepare("cast.setTouchbackEnabled",{enabled:false},tk).commandId,enableTouch.commandId);
assert.throws(()=>touchState.prepare("cast.setTouchbackEnabled",{enabled:"yes"},tk),/boolean/);
assert.throws(()=>touchState.prepare("cast.setTouchbackMode",{mode:"mouse",requirement:"preferred"},tk),/retired/i,"retired mode cannot be sent even through generic prepare");
const hidSnapshot=structuredClone(touchSnapshot);hidSnapshot.sessions[0].protocol="hid";touchState.acceptSnapshot(hidSnapshot);
assert.deepEqual(touchState.prepare("cast.getInputMode",{},tk),{target:enableTouch.target});
assert.equal(touchState.prepare("cast.setInputMode",{inputMode:"touch-to-mouse"},tk).inputMode,"touch-to-mouse");
assert.equal(touchState.prepare("cast.setTouchbackEnabled",{enabled:true},tk).enabled,true,"NA20 control console uses same exact input target");
assert.throws(()=>touchState.prepare("cast.setInputMode",{inputMode:"force-touch"},tk),/Invalid input mode/);
const masterRequest=touchState.prepare("cast.setTouchbackMaster",{enabled:false});
assert.equal(masterRequest.controlVersion,1);assert.equal(masterRequest.runtimeInstanceId,epoch);
assert.deepEqual(touchState.prepare("cast.getTouchbackMaster",{}),{});
assert.throws(()=>touchState.prepare("cast.setTouchbackMaster",{enabled:"false"}),/boolean/);
touchState.acceptSnapshot(snapshot);assert.throws(()=>touchState.prepare("cast.setTouchbackEnabled",{enabled:true},tk),/WebCast/);
touchState.stale=true;assert.throws(()=>touchState.prepare("cast.setTouchbackEnabled",{enabled:true},tk),/Refresh/);
console.log("Touchback debugger: exact AXTP target, fresh state, unique commands and AirPlay exclusion passed.");

touchState.acceptSnapshot(hidSnapshot);
const gestures={rightClick:'both',rightHoldMs:900,scrollDirection:'follow-finger',feedback:true};
assert.deepEqual(touchState.prepare('cast.setInputMode',{gestureSettings:gestures},tk).gestureSettings,gestures);
assert.throws(()=>touchState.prepare('cast.setInputMode',{gestureSettings:{...gestures,rightHoldMs:500}},tk),/Invalid gesture/);
assert.throws(()=>touchState.prepare('cast.setInputMode',{},tk),/Choose input mode/);

const legacyCaps={...touchCaps,methods:touchCaps.methods.map(name=>/cast\.(getInputMode|setInputMode|getTouchbackMaster|setTouchbackMaster)$/.test(name)?name.replace('cast.','nearcast.'):name)};
const legacyState=new UnifiedDebugState(id);legacyState.acceptCapabilities(legacyCaps);legacyState.acceptSnapshot(touchSnapshot);
assert.equal(touchbackMethod(legacyCaps,'cast.getInputMode'),'nearcast.getInputMode');
assert.equal(touchbackMethod({...legacyCaps,methods:[...legacyCaps.methods,'cast.getInputMode']},'cast.getInputMode'),'cast.getInputMode','standard takes precedence');
assert.equal(touchbackMethod({methods:[]},'cast.getInputMode'),undefined);
const legacyWrite=legacyState.prepare('nearcast.setInputMode',{inputMode:'native'},legacyState.targets()[0].key);
assert.equal(legacyWrite.inputMode,'native');assert.equal('runtimeInstanceId' in legacyWrite,false);assert.equal('controlVersion' in legacyWrite,false);
assert.throws(()=>legacyState.prepare('cast.setInputMode',{inputMode:'native'},legacyState.targets()[0].key),/unavailable/,'never guess an unadvertised route');
assert.equal(legacyState.prepare('nearcast.setTouchbackMaster',{enabled:false}).enabled,false);
assert.equal('runtimeInstanceId' in legacyState.prepare('nearcast.setTouchbackMaster',{enabled:false}),false);
