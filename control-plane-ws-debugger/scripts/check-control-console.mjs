import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import ts from "typescript";
const source = readFileSync(new URL("../src/control-console-model.ts", import.meta.url), "utf8");
const compiled = ts.transpileModule(source, { compilerOptions: { module: ts.ModuleKind.ES2022, target: ts.ScriptTarget.ES2022 } }).outputText;
const { settingDefinitions, settingFacts, decodeSettingDraft, rememberedEndpoint, displayValue } = await import(`data:text/javascript;base64,${Buffer.from(compiled).toString("base64")}`);
assert.equal(settingDefinitions.length, 26);
assert.deepEqual(settingDefinitions.filter(d=>d.group === "Canvas").map(d=>d.key), ["canvasMode", "baseWidth", "baseHeight", "maxWidth", "maxHeight"]);
assert.deepEqual(settingDefinitions.filter(d=>d.group === "Window").map(d=>d.key), ["topBarTrigger", "topBarShowLayout", "topBarShowDebug", "topBarShowMinimize", "topBarShowMaximize", "topBarShowCastCode", "topBarShowBackground", "startupWindowMode"]);
assert.deepEqual(settingDefinitions.filter(d=>d.restart).map(d=>d.key), ["startupWindowMode", "capacity", "enabledProtocols", "profileHint"]);
for (const [field,value] of Object.entries({topBarTrigger:'"always"',topBarShowLayout:'true',topBarShowCastCode:'false',topBarShowDebug:'true',topBarShowMinimize:'false',topBarShowMaximize:'true',topBarShowBackground:'false',startupWindowMode:'"fullscreen"'}))
  assert.deepEqual(decodeSettingDraft(field,value),JSON.parse(value));
assert.throws(()=>decodeSettingDraft("topBarTrigger",'"hover"'));
assert.throws(()=>decodeSettingDraft("topBarShowDebug",'"true"'));
for (const [field,value] of Object.entries({layoutMode:'"grid"',contentAdaptation:'"fixed"',audioControlMode:'"manual"',audioMixMode:'"mix"',profileHint:'"unified"',presentationAutoEnter:'true',presentationMode:'"automatic"',presentationSidebar:'"left"',presentationAudioFollow:'false',presentationFocusOnDoubleClick:'false',presentationGridOnDoubleClick:'true'})) {
  assert.deepEqual(decodeSettingDraft(field,value),JSON.parse(value));
  assert.throws(()=>decodeSettingDraft(field,'"wrong"'));
}
for (const [field,value] of Object.entries({canvasMode:'"fixed"',baseWidth:'1920',baseHeight:'1080',maxWidth:'1920',maxHeight:'1080'})) {
  assert.deepEqual(decodeSettingDraft(field,value),JSON.parse(value));
}
for (const [field,value] of [["baseWidth","0"],["baseWidth","1921"],["baseHeight","1081"],["maxWidth","1921"],["maxHeight","1081"]]) {
  assert.throws(()=>decodeSettingDraft(field,value));
}
const legacyCanvas={presentationSettings:{canvasMaxWidth:16384,canvasMaxHeight:16384}};
assert.equal(decodeSettingDraft("maxWidth","3840",legacyCanvas),3840,"the debugger follows the connected receiver's advertised capability");
assert.equal(decodeSettingDraft("capacity","4"),4);
for(const value of ["0","3","8","17","4.5","4e0","04",""])assert.throws(()=>decodeSettingDraft("capacity",value));
assert.deepEqual(decodeSettingDraft("enabledProtocols",[]),[],"all receivers off is an explicit supported selection");
assert.deepEqual(decodeSettingDraft("enabledProtocols",["webcast","hid"]),["hid","webcast"]);
assert.deepEqual(decodeSettingDraft("enabledProtocols",["webcast","hid","airplay"]),["airplay","hid","webcast"],"same canonical set ordering as the receiver");
assert.throws(()=>decodeSettingDraft("enabledProtocols",["hid","hid"]));
assert.throws(()=>decodeSettingDraft("enabledProtocols",["unknown"]));
const facts=settingFacts({presentationSettings:{configured:{capacity:4},applied:{capacity:2},activeStartup:{capacity:2},persistedValues:{capacity:4},pendingRestart:["capacity"],unsavedFields:[],unappliedFields:["capacity"],lockedFields:["capacity"]}}, {presentationSettings:{fields:["capacity"]}},"capacity");
assert.deepEqual(facts,{supported:true,locked:true,configured:4,applied:2,saved:4,startup:2,pendingRestart:true,unsaved:false,unapplied:true});
assert.equal(settingFacts(undefined,undefined,"capacity").supported,false);
assert.equal(displayValue(undefined),"Unknown");assert.equal(displayValue(false),"Off");
assert.equal(rememberedEndpoint("ws://192.168.1.2:7020"),"ws://192.168.1.2:7020/");
for(const value of ["https://host/","ws://u:password@host/","ws://host/?token=secret","ws://host/#secret","not-url"])assert.equal(rememberedEndpoint(value),undefined);
console.log("Control console: twelve typed fields, restart/save distinctions, invalid edits and nonsecret connection preferences passed.");
