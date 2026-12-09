import assert from 'node:assert/strict';
import {touchbackView,parseGestureSettings,sourceSummary} from '../src/touchback-view.mjs';
assert.equal(sourceSummary({platform:'windows',clientKind:'desktop',displaySurface:'monitor'}),'Windows · 桌面客户端 · 整个屏幕');
assert.equal(sourceSummary({platform:'macos',clientKind:'web',displaySurface:'browser'}),'macOS · 网页端 · 标签页');
assert.equal(sourceSummary({platform:'android',clientKind:'mobile',displaySurface:'monitor'}),'Android · 移动客户端 · 整个屏幕');
assert.equal(sourceSummary({platform:'unknown',clientKind:'hardware',displaySurface:'monitor',displayRole:'unknown'}),'未知平台 · NA20＋NT10 · 整个屏幕');
const capability={protocols:['webcast'],formats:['input-sample-v1'],inputTypes:['touch'],supportsPerTarget:true,supportsControlPlane:true};
const context={surface:'controller',capability,canSetEnabled:true,synchronized:true};
const idle={receiverOptIn:true,controllerRequested:false,effectiveEnabled:false,lifecycleState:'inactive',acceptedInputTypes:[],resolutionPreference:'inherit',resolutionState:'inherit'};
let view=touchbackView(idle,context);
assert.equal(view.label,'Off');assert.equal(view.action.enabled,true);assert.equal(view.action.enable,true);
assert.equal(view.quality.visible,false,'unimplemented quality controls remain read-only');
view=touchbackView({...idle,receiverOptIn:false},context);
assert.equal(view.action.enabled,false);assert.match(view.message,/receiver/i);
view=touchbackView({...idle,receiverOptIn:false,controllerRequested:true,lifecycleState:'opening'},context);
assert.equal(view.action.enabled,true);assert.equal(view.action.enable,false,'permission revocation cannot disable cancellation');
assert.equal(view.action.label,'Cancel request');
view=touchbackView({...idle,receiverOptIn:false,lifecycleState:'cleanup_blocked',streamId:9},context);
assert.equal(view.action.enabled,true);assert.equal(view.action.enable,false);assert.equal(view.action.label,'Retry release');
view=touchbackView({...idle,receiverOptIn:false,lifecycleState:'cleanup_blocked'},context);
assert.equal(view.action.enabled,false);assert.match(view.message,/sender/i);
view=touchbackView({...idle,lifecycleState:'cleanup_blocked'}, {...context,surface:'receiver'});
assert.equal(view.action.enabled,true);assert.equal(view.action.enable,false,'local consent can still be revoked without a stream ID');
view=touchbackView({...idle,controllerRequested:true,lifecycleState:'opening'},context);
assert.equal(view.label,'Preparing');assert.notEqual(view.input,'Touch');
const active={...idle,controllerRequested:true,effectiveEnabled:true,lifecycleState:'active',streamId:1,format:'input-sample-v1',acceptedInputTypes:['touch']};
view=touchbackView(active,context);assert.equal(view.label,'On');assert.equal(view.input,'Touch');
const hidContext={...context,capability:{...capability,protocols:['hid']}};
view=touchbackView(active,hidContext);assert.equal(view.label,'On');assert.equal(view.action.enabled,true,'HID-only receivers use the shared typed input controls');
view=touchbackView({...idle,receiverOptIn:false,diagnosticReason:'INPUT_SOURCE_BINDING_UNAVAILABLE'},{...hidContext,surface:'receiver'});
assert.equal(view.action.enabled,false);assert.match(view.message,/来源尚未就绪/);
view=touchbackView({...active,effectiveEnabled:false,diagnosticReason:'INPUT_WINDOW_INACTIVE'},context);
assert.equal(view.label,'Paused');assert.equal(view.action.label,'Stop control');assert.equal(view.action.enable,false);assert.equal(view.permission,'Allowed');assert.equal(view.request,'Requested');
assert.match(view.message,/return|foreground/i);assert.notEqual(view.input,'Touch','paused capture cannot claim current injection');
view=touchbackView({...active,streamId:0},context);assert.equal(view.label,'Unavailable','unproven state cannot claim native input');
for(const acceptedInputTypes of [['touch','touch'],['touch','pen'],['mouse']])assert.equal(touchbackView({...active,acceptedInputTypes},context).label,'Unavailable','only the actual declared type set can claim native input');
assert.equal(touchbackView(active,{...context,synchronized:false}).input,'Not active','stale observations cannot claim current injection');
view=touchbackView({...idle,lifecycleState:'faulted',diagnosticReason:'NATIVE_GEOMETRY_UNAVAILABLE'},context);
assert.match(view.message,/display|resolution/i);assert.doesNotMatch(view.message,/NATIVE_|mode/i);
assert.doesNotMatch(view.message,/original resolution/i,'window capture must not receive the obsolete full-monitor-only instruction');
for(const reason of ['CAPTURE_WINDOW_NOT_FOREGROUND','CAPTURE_WINDOW_MINIMIZED','CAPTURE_GEOMETRY_CHANGED']){
  view=touchbackView({...idle,controllerRequested:true,lifecycleState:'faulted',diagnosticReason:reason},context);
  assert.equal(view.label,'Paused');assert.equal(view.input,'Not active');assert.equal(view.action.enable,false);assert.equal(view.action.enabled,true);
  assert.match(view.message,/window|frame|image/i);
}
view=touchbackView(idle,{...context,synchronized:false});assert.equal(view.action.enabled,false);assert.equal(view.label,'Synchronizing');
view=touchbackView({...idle,controllerRequested:true,lifecycleState:'faulted',diagnosticReason:'CAPTURE_UNAVAILABLE'},context);
assert.equal(view.label,'Paused');assert.equal(view.input,'Not active');assert.equal(view.action.enable,false);assert.equal(view.action.enabled,true);
assert.match(view.message,/sharing|screen/i);assert.match(view.message,/automatically/i);
view=touchbackView(idle,{...context,capability:{...capability,formats:['touch-batch-v1']}});assert.equal(view.action.enabled,false);
view=touchbackView(idle,{...context,busy:true});assert.equal(view.action.enabled,false);
view=touchbackView(undefined,context);assert.equal(view.action.enabled,false);assert.equal(view.label,'Waiting');
view=touchbackView({...idle,resolutionPreference:'prefer1080p',resolutionState:'pending'},{...context,canSetResolution:true});
assert.equal(view.quality.visible,true);assert.match(view.quality.label,/Pending/i);
console.log('Shared Touchback view: real context, independent gates, cancellation, cleanup and truthful quality passed.');

for(const acceptedInputTypes of [['mouse'],['touch','mouse']]){
  view=touchbackView({...active,acceptedInputTypes},{...context,capability:{...capability,inputTypes:['touch','mouse']}});
  assert.equal(view.label,'On');assert.equal(view.input,acceptedInputTypes.length===1?'Mouse':'Touch + Mouse');
  assert.match(view.message,/mouse/i);
}

const convertible={...capability,inputTypes:['touch','mouse'],inputModes:['native','touch-to-mouse']};
view=touchbackView({...active,inputMode:'touch-to-mouse',acceptedInputTypes:['mouse']},{...context,capability:convertible,canSetInputMode:true});
assert.equal(view.mode.value,'touch-to-mouse');assert.equal(view.mode.enabled,true);assert.match(view.message,/tap|swipe|drag/i);
assert.equal(touchbackView({...active,lifecycleState:'closing'},{...context,capability:convertible,canSetInputMode:true}).mode.enabled,false,'mode cannot bypass cleanup');

assert.equal(view.gestures.visible,true);assert.equal(view.gestures.value.rightHoldMs,2000);assert.equal(view.gestures.value.rightClick,'both');assert.equal(view.gestures.value.scrollDirection,'reverse');assert.match(view.message,/2000 ms/);
assert.match(view.message,/Hold for 500 ms, then move to hold the left button/);
assert.equal(touchbackView({...active,inputMode:'native'},{...context,canSetInputMode:true}).gestures.visible,false);
for(const value of [{rightClick:'both',rightHoldMs:500,scrollDirection:'follow-finger',feedback:true},{rightClick:'bad',rightHoldMs:900,scrollDirection:'follow-finger',feedback:true},{rightClick:'both',rightHoldMs:900,scrollDirection:'reverse',feedback:'yes'}])assert.equal(parseGestureSettings(value),null);
assert.equal(parseGestureSettings({rightClick:'long-press',rightHoldMs:1000,scrollDirection:'reverse',feedback:false}).feedback,false);
assert.equal(view.gestures.value.scrollSpeed,1,'default gesture scroll speed is 1x');
const legacyGestures={rightClick:'both',rightHoldMs:2000,scrollDirection:'reverse',feedback:true};
assert.equal(parseGestureSettings(legacyGestures).scrollSpeed,1,'old settings get the default 1x speed on readback');
const fixedSelection=touchbackView({...active,inputMode:'touch-to-mouse',acceptedInputTypes:['mouse'],gestureSettings:legacyGestures},
  {...context,capability:{...convertible,selectionHoldMs:1000},canSetInputMode:true});
assert.equal(fixedSelection.gestures.value.rightClick,'two-finger-tap');
assert.equal(fixedSelection.gestures.value.rightHoldMs,1500);
assert.match(fixedSelection.message,/Hold for 1 s to press and hold the left button/);
assert.match(fixedSelection.message,/Two-finger tap: right click/);
assert.doesNotMatch(fixedSelection.message,/hold still|2000 ms/i);
for(const scrollSpeed of [0.5,1,2,2.5,4])assert.equal(parseGestureSettings({...legacyGestures,scrollSpeed}).scrollSpeed,scrollSpeed);
for(const scrollSpeed of [0.49,4.01,NaN,Infinity,'2',true,null])assert.equal(parseGestureSettings({...legacyGestures,scrollSpeed}),null);
assert.equal(parseGestureSettings({...legacyGestures,extra:true}),null,'unknown settings remain rejected');

view=touchbackView({...idle,receiverOptIn:false},{...context,canSetInputMode:true,inputModeKnown:false});
assert.equal(view.action.enabled,false);assert.equal(view.mode.visible,true);assert.equal(view.mode.enabled,false);
assert.doesNotMatch(view.message,/仅支持.*原生客户端/,'unread policy must remain unknown');
view=touchbackView({...idle,supported:false,inputMode:'touch-to-mouse'},{...context,canSetInputMode:true,inputModeKnown:true});
assert.equal(view.mode.enabled,false);assert.equal(view.gestures.enabled,false,'confirmed unsupported source cannot edit policy');
