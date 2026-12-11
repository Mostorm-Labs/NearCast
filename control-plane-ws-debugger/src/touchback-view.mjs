export const defaultGestureSettings=Object.freeze({rightClick:'both',rightHoldMs:2000,scrollDirection:'reverse',scrollSpeed:1,feedback:true});
export function parseGestureSettings(value){
  if(!value||typeof value!=='object'||Array.isArray(value)||Object.keys(value).length!==4+Number(Object.hasOwn(value,'scrollSpeed'))||!['two-finger-tap','long-press','both'].includes(value.rightClick)||!Number.isInteger(value.rightHoldMs)||value.rightHoldMs<600||value.rightHoldMs>2000||!['follow-finger','reverse'].includes(value.scrollDirection)||typeof value.feedback!=='boolean')return null;
  const scrollSpeed=Object.hasOwn(value,'scrollSpeed')?value.scrollSpeed:defaultGestureSettings.scrollSpeed;
  if(!Number.isFinite(scrollSpeed)||scrollSpeed<0.5||scrollSpeed>4)return null;
  return {rightClick:value.rightClick,rightHoldMs:value.rightHoldMs,scrollDirection:value.scrollDirection,scrollSpeed,feedback:value.feedback};
}
const selectionHint=holdMs=>holdMs?`Hold for ${holdMs/1000} s to press and hold the left button. Move to select or drag, and lift to release.`:'Hold for 500 ms, then move to hold the left button.';
const invalidGestureHint=holdMs=>holdMs?' Scroll speed: 0.5–4×':' Hold: 600–2000 ms; scroll speed: 0.5–4×';
const labels={inactive:'Off',opening:'Preparing',active:'On',closing:'Stopping',faulted:'Unavailable',cleanup_blocked:'Release pending'};
export function sourceSummary(source){
  const platforms={windows:'Windows',macos:'macOS',linux:'Linux',android:'Android',ios:'iOS',unknown:'未知平台'};
  const kinds={desktop:'桌面客户端',mobile:'移动客户端',web:'网页端',hardware:'NA20＋NT10',unknown:'未知客户端'};
  const surfaces={monitor:'整个屏幕',window:'窗口',browser:'标签页',unknown:'来源未知／未分享'};
  if(!source||typeof source!=='object')return '';
  return `${platforms[source.platform]??platforms.unknown} · ${kinds[source.clientKind]??kinds.unknown} · ${surfaces[source.displaySurface]??surfaces.unknown}`;
}
const reasons={
  RECEIVER_INPUT_DISABLED:'接收端反控总开关已关闭。',
  DESKTOP_INPUT_ONLY:'反控仅支持 NearHub Cast Windows／macOS／Android 原生客户端分享整个屏幕，或 NA20＋NT10 的桌面采集。网页、窗口、标签页及未知来源仅支持投屏。',
  INPUT_PERMISSION_PENDING:'正在等待发送端授权反控。',
  INPUT_PERMISSION_TIMEOUT:'反控授权超时，请重新发起请求。',
  INPUT_PERMISSION_DENIED:'发送端已拒绝本次反控请求。',
  INPUT_PREVIOUS_CONTEXT_CLEANUP_PENDING:'上一次反控上下文尚未释放，已停止发送。请先停止投屏并重新连接 NA20/NT10。',
  INPUT_MODE_UNSUPPORTED:'Gesture Control needs left/right buttons and scrolling on the sender. Choose Native Input or update the sender.',
  RECEIVER_OPT_IN_REQUIRED:'Allow control on the receiver screen first.',
  LOCAL_INPUT_DISABLED:'发送端已关闭反控权限。',
  NATIVE_INPUT_UNSUPPORTED:'The sender does not support a compatible input type.',
  NATIVE_TOUCH_UNSUPPORTED:'The sender does not support native Touch input.',
  NATIVE_GEOMETRY_UNAVAILABLE:'The sender capture geometry is not ready. Check the shared window and display settings.',
  CAPTURE_WINDOW_NOT_FOREGROUND:'Bring the shared window to the foreground on the sender. Control will resume automatically.',
  CAPTURE_WINDOW_MINIMIZED:'Restore the shared window on the sender. Control will resume automatically.',
  CAPTURE_GEOMETRY_CHANGED:'The shared window image is updating. Control will resume when its new geometry is ready.',
  NATIVE_PERMISSION_UNAVAILABLE:'Allow input permission in the sender system settings.',
  NATIVE_DOMAIN_BUSY:'Another share is using the sender input. Stop it before trying again.',
  NATIVE_PROBE_FAILED:'The sender input is unavailable. Check its permissions and try again.',
  CAPTURE_UNAVAILABLE:'Sharing has stopped. Share a screen on the sender; enabled control will resume automatically.',CAPTURE_MUTED:'The sender share is paused.',
  CAPTURE_CHANGED:'The sender share changed. Wait for its input settings to update.',
  SOURCE_PREPARING:'Waiting for the sender input to become ready.',APP_NOT_READY:'Connecting to the sender input.',
  INPUT_CONNECTION_LOST:'反控连接已断开，请重新开启反控。',
  INPUT_OPEN_REJECTED:'The input request could not start. Check the sender and try again.',
  REMOTE_INPUT_REJECTED:'The sender rejected the input request. Check its permissions and display sharing settings.',
  INPUT_SAMPLE_REJECTED:'Input stopped after an invalid sample. Enable control again to reconnect.',
  INPUT_TRANSPORT_UNAVAILABLE:'Waiting for the input connection.',INVALID_TYPED_INPUT_CONTEXT:'Input state is incomplete. Refresh receiver state.',
  INPUT_SOURCE_BINDING_UNAVAILABLE:'反控来源尚未就绪；若刚发生开流失败或更换投屏来源，请先停止投屏并检查 NA20/NT10 连接。',
  INPUT_CONTEXT_CHANGED:'The device input context changed. Release it before enabling control again.',
  INPUT_CLEANUP_PENDING:'Waiting for the device to confirm that existing touches have been released.',
  TYPED_INPUT_MIGRATION_PENDING:'Update both devices to a compatible input version.',TARGET_RETIRED:'This share has ended.',
};
const typeLabels=types=>Array.isArray(types)?types.filter(type=>type==='touch'||type==='mouse').map(type=>type==='touch'?'Touch':'Mouse').join(' + '):'';
const stream=state=>Number.isInteger(state?.streamId)&&state.streamId>0&&state.streamId<=0xffffffff;
export function touchbackView(state,context={}){
  const surface=context.surface??'controller',local=surface==='receiver',cap=context.capability;
  const typed=cap?.formats?.includes('input-sample-v1')&&cap?.protocols?.some(protocol=>protocol==='webcast'||protocol==='hid')&&Boolean(typeLabels(cap?.inputTypes));
  const synced=context.synchronized!==false,busy=context.busy===true,exists=state&&typeof state==='object';
  const permission=state?.receiverOptIn===true,requested=state?.controllerRequested===true;
  let phase=exists?String(state.lifecycleState??'inactive'):'waiting';
  const types=state?.acceptedInputTypes;
  const validTypes=Array.isArray(types)&&types.length>0&&types.length<=2&&new Set(types).size===types.length&&types.every(type=>['touch','mouse'].includes(type)&&cap?.inputTypes?.includes(type));
  const validActive=phase==='active'&&state.effectiveEnabled===true&&permission&&requested&&stream(state)&&state.format==='input-sample-v1'&&validTypes;
  const paused=phase==='active'&&state.effectiveEnabled===false&&permission&&requested&&stream(state)&&state.format==='input-sample-v1'&&validTypes&&state.diagnosticReason==='INPUT_WINDOW_INACTIVE';
  if(phase==='active'&&!validActive&&!paused)phase='faulted';
  const blocked=phase==='cleanup_blocked',wanted=requested||(local&&permission),canWrite=synced&&!busy&&exists&&context.canSetEnabled===true;
  let label=labels[phase]??'Waiting',tone=phase==='active'?'success':phase==='faulted'?'danger':blocked||phase==='opening'||phase==='closing'?'warning':'neutral';
  const reasonNotice=local&&typeof state?.reasonNotice==='string'?state.reasonNotice:undefined;
  let message=reasonNotice??reasons[state?.diagnosticReason]??(phase==='active'?(types?.includes('mouse')?'Use the mouse'+(types.includes('touch')?' or touch':'')+' on the shared picture to control the sender.':'Touch the shared picture to control the sender.'):phase==='opening'?'Waiting for the sender to confirm input is ready.':phase==='closing'?'Input is stopped here. Waiting for the sender to release it.':phase==='faulted'?'Input is unavailable. Check the sender and try again.':'Enable control for this share when you are ready.');
  const gestureSettings=parseGestureSettings(state?.gestureSettings)??{...defaultGestureSettings};
  const selectionHoldMs=Number.isSafeInteger(cap?.selectionHoldMs)&&cap.selectionHoldMs>0?cap.selectionHoldMs:0;
  if(selectionHoldMs){
    gestureSettings.rightClick='two-finger-tap';
    gestureSettings.rightHoldMs=1500;
  }
  if(validActive&&state?.inputMode==='touch-to-mouse')message='Tap: left click. '+selectionHint(selectionHoldMs)+' '+(gestureSettings.rightClick==='two-finger-tap'?'Two-finger tap: right click. ':gestureSettings.rightClick==='long-press'?'Hold still '+gestureSettings.rightHoldMs+' ms: right click. ':'Two-finger tap or hold still '+gestureSettings.rightHoldMs+' ms: right click. ')+'Swipe: grab and scroll. Pinch zoom is unavailable.';
  if(paused){label='Paused';tone='neutral';message='Return to the receiver window to resume control. Existing touches have been released.';}
  if(phase==='faulted'&&permission&&requested&&['CAPTURE_WINDOW_NOT_FOREGROUND','CAPTURE_WINDOW_MINIMIZED','CAPTURE_GEOMETRY_CHANGED','CAPTURE_UNAVAILABLE'].includes(state?.diagnosticReason)){label='Paused';tone='neutral';}
  let action={label:wanted?(phase==='opening'?'Cancel request':'Stop control'):'Enable control',enabled:canWrite&&(wanted||(typed&&(local||permission))),enable:!wanted};
  if(blocked){
    message=stream(state)?'Input is stopped here. Retry release before enabling it again.':'Release input on the sender, then rebuild the input connection.';
    action=wanted?{label:'Stop control',enabled:canWrite,enable:false}:{label:stream(state)?'Retry release':'Release on sender',enabled:canWrite&&stream(state),enable:false};
  }else if(phase==='closing'&&!wanted)action={label:'Stopping...',enabled:false,enable:false};
  if(!typed&&!wanted){message='This receiver does not advertise a compatible input version.';action.enabled=false;}
  if(state?.diagnosticReason==='INPUT_SOURCE_BINDING_UNAVAILABLE'&&!wanted)action.enabled=false;
  else if(!permission&&!local&&!wanted&&!blocked){message=reasons.RECEIVER_OPT_IN_REQUIRED;}
  if(!exists){label='Waiting';tone='neutral';message='Waiting for current input state.';action.enabled=false;}
  if(state?.supported===false&&(!local||action.enable)){
    const explainUnavailable=local&&context.masterEnabled===true&&canWrite;
    message=local&&typeof state.unavailableNotice==='string'?state.unavailableNotice:reasons.DESKTOP_INPUT_ONLY;
    action={label:'反控不可用',enabled:explainUnavailable,enable:explainUnavailable,unavailable:explainUnavailable};
  }
  if(context.inputModeKnown===false&&state?.supported!==false&&!wanted){
    message='输入策略尚未读到，暂不能启用反控。可点击“重新读取反控设置”。';
    action={label:'等待反控设置',enabled:false,enable:false};
  }
  if(!synced){label='Synchronizing';tone='neutral';message='Refreshing receiver state. No input request will be replayed.';action.enabled=false;}
  const qualityState=state?.resolutionState??'inherit',preference=state?.resolutionPreference??'inherit';
  const qualityLabels={inherit:'Follows the shared source',pending:'Pending sender confirmation',applied:'Applied by sender',degraded:'Sender applied a lower quality',unsupported:'Quality override unavailable',failed:'Quality request failed'};
  const qualityVisible=context.canSetResolution===true;
  return{phase,label,tone,message,permission:permission?'Allowed':'Off',request:requested?'Requested':'Off',
    input:validActive&&synced?typeLabels(state.acceptedInputTypes):'Not active',supported:typeLabels(cap?.inputTypes),
    mode:{value:context.inputModeKnown===false?'unknown':state?.inputMode==='touch-to-mouse'?'touch-to-mouse':'native',visible:context.canSetInputMode===true,enabled:synced&&!busy&&exists&&context.inputModeKnown!==false&&state?.supported!==false&&!['opening','closing','cleanup_blocked'].includes(phase),
      gestureSupported:state?.gestureControlSupported!==false,
      description:context.inputModeKnown===false?'':state?.gestureControlSupported===false?'当前来源仅支持原生 Touch，请使用“原生输入”；手势操控需要 Mouse 能力。':state?.inputMode==='touch-to-mouse'?'Gesture Control · 触摸手势转换为点击、右键、滚动和拖拽，真实鼠标仍可使用。':'Native Input · 触摸和鼠标保持各自类型，按发送端支持的类型传输。'},
    gestures:{visible:context.canSetInputMode===true&&state?.inputMode==='touch-to-mouse',enabled:synced&&!busy&&exists&&context.inputModeKnown!==false&&state?.supported!==false&&!['opening','closing','cleanup_blocked'].includes(phase),value:gestureSettings,selectionHoldMs},
    action,quality:{visible:qualityVisible,enabled:synced&&!busy&&exists&&!['opening','closing','cleanup_blocked'].includes(phase)&&qualityState!=='unsupported',
      preference,label:qualityVisible?(qualityLabels[qualityState]??'Waiting for quality state'):'Follows the shared source'},
    feedback:context.feedback??''};
}

// The receiver WebView and the control console use the same cards and action
// rules. Entries retain their DOM identity across asynchronous state updates.
export class TouchbackPanel{
  constructor(container,{onToggle,onResolution,onInputMode,onGestureSettings}={}){this.container=container;this.rows=new Map();this.onToggle=onToggle;this.onResolution=onResolution;this.onInputMode=onInputMode;this.onGestureSettings=onGestureSettings;}
  create(key){
    const d=this.container.ownerDocument,make=(tag,className,parent)=>{const node=d.createElement(tag);node.className=className;parent?.append(node);return node;};
    const node=make('article','touchback-target');node.dataset.touchbackTarget='';
    const heading=make('header','touchback-target-heading',node),title=make('strong','touchback-title',heading),badge=make('span','touchback-badge',heading);badge.dataset.touchbackPhase='';
    const source=make('p','touchback-source',node),message=make('p','touchback-guidance',node);message.setAttribute('role','status');message.setAttribute('aria-live','polite');
    const gates=make('dl','touchback-gates',node),values={};
    for(const [name,label]of [['permission','Receiver permission'],['request','Control request'],['input','Input']]){const group=make('div','',gates);make('dt','',group).textContent=label;values[name]=make('dd','',group);}
    const actions=make('div','touchback-target-actions',node),button=make('button','secondary-action touchback-toggle',actions);button.type='button';button.dataset.touchbackToggle='';
    const modeField=make('label','touchback-field',actions);modeField.textContent='Input mode';const modeSelect=make('select','',modeField);modeSelect.dataset.touchbackInputMode='';modeSelect.setAttribute('aria-label','Input mode');
    for(const [value,label]of [['unknown','Mode unavailable'],['native','原生输入'],['touch-to-mouse','手势操控']]){const option=make('option','',modeSelect);option.value=value;option.textContent=label;option.disabled=value==='unknown';}
    const quality=make('p','touchback-quality',node),field=make('label','touchback-field',actions);field.textContent='Video quality';
    const select=make('select','',field);select.dataset.touchbackResolution='';select.setAttribute('aria-label','Video quality preference');
    for(const [value,label]of [['inherit','Follow shared source'],['prefer1080p','Prefer 1080p']]){const option=make('option','',select);option.value=value;option.textContent=label;}
    const modeDescription=make('p','touchback-mode-description',node);
    const gestures=make('details','touchback-gestures',node);make('summary','',gestures).textContent='手势操控设置 · Gesture Control settings';
    const gestureFields=make('div','touchback-gesture-fields',gestures);
    const choice=(label,key,options)=>{const field=make('label','touchback-field',gestureFields);field.textContent=label;const select=make('select','',field);select.dataset.gestureField=key;select.setAttribute('aria-label',label);for(const [value,text]of options){const option=make('option','',select);option.value=value;option.textContent=text;}return select;};
    const rightClick=choice('Right click','rightClick',[['both','Two-finger tap or long press'],['two-finger-tap','Two-finger tap'],['long-press','Long press']]);
    const holdField=make('label','touchback-field',gestureFields);holdField.textContent='Right-click hold (ms)';const rightHoldMs=make('input','',holdField);Object.assign(rightHoldMs,{type:'number',min:'600',max:'2000',step:'50'});rightHoldMs.dataset.gestureField='rightHoldMs';rightHoldMs.setAttribute('aria-label','Right-click hold (ms)');
    const scrollDirection=choice('Scroll direction','scrollDirection',[['reverse','Reversed (default)'],['follow-finger','Standard']]);
    const speedField=make('label','touchback-field',gestureFields);speedField.textContent='滚动速度 · Scroll speed';const scrollSpeed=make('input','',speedField);Object.assign(scrollSpeed,{type:'number',min:'0.5',max:'4',step:'0.5'});scrollSpeed.dataset.gestureField='scrollSpeed';scrollSpeed.setAttribute('aria-label','Scroll speed (0.5–4×)');
    const feedbackField=make('label','touchback-halo-toggle',gestureFields),halo=make('input','',feedbackField);halo.type='checkbox';halo.dataset.gestureField='feedback';feedbackField.append(d.createTextNode(' Show gesture feedback'));
    const legend=make('p','touchback-gesture-legend',gestures);
    const apply=make('button','secondary-action',gestures);apply.type='button';apply.dataset.touchbackGestures='';apply.textContent='Apply gestures';const gestureHint=make('span','touchback-gesture-hint',gestures);gestureHint.setAttribute('role','status');
    const feedback=make('p','touchback-feedback',node);feedback.setAttribute('role','status');
    const details=make('details','touchback-details',node);make('summary','',details).textContent='Connection details';const technical=make('pre','',details);
    const row={node,title,badge,source,message,values,button,quality,field,select,feedback,details,technical,modeField,modeSelect,modeDescription,gestures,legend,rightClick,rightHoldMs,scrollDirection,scrollSpeed,halo,apply,gestureHint,dirty:false,entry:null,view:null};
    if(this.onToggle)button.addEventListener('click',()=>{if(!button.disabled)this.onToggle(row.entry,row.view.action.enable);});
    if(this.onResolution)select.addEventListener('change',()=>{if(!select.disabled)this.onResolution(row.entry,select.value);});
    if(this.onInputMode)modeSelect.addEventListener('change',()=>{if(!modeSelect.disabled)this.onInputMode(row.entry,modeSelect.value);});
    row.readGestures=()=>{
      const fixed=row.view?.gestures.selectionHoldMs?row.view.gestures.value:null;
      return parseGestureSettings({rightClick:fixed?.rightClick??rightClick.value,
        rightHoldMs:fixed?.rightHoldMs??(rightHoldMs.value===''?null:Number(rightHoldMs.value)),
        scrollDirection:scrollDirection.value,scrollSpeed:scrollSpeed.value===''?null:Number(scrollSpeed.value),feedback:halo.checked});
    };
    row.updateGestureDraft=()=>{
      const {enabled,selectionHoldMs}=row.view.gestures,value=row.readGestures();
      rightHoldMs.disabled=!enabled||!!selectionHoldMs||rightClick.value==='two-finger-tap';
      row.dirty=true;
      apply.disabled=!enabled||!value;
      gestureHint.textContent=value?' Unsaved changes':invalidGestureHint(selectionHoldMs);
    };
    gestureFields.addEventListener('input',row.updateGestureDraft);gestureFields.addEventListener('change',row.updateGestureDraft);
    apply.addEventListener('click',()=>{const value=row.readGestures();if(!apply.disabled&&value&&this.onGestureSettings)this.onGestureSettings(row.entry,value);});
    this.rows.set(key,row);return row;
  }
  update(entries,context={}){
    if(context.synchronized===false&&!entries.length)entries=[...this.rows.values()].map(row=>row.entry);
    const keys=new Set(entries.map(entry=>entry.key));for(const [key,row]of this.rows)if(!keys.has(key)){row.node.remove();this.rows.delete(key);}
    let previous=null;
    for(const entry of entries){
      const row=this.rows.get(entry.key)??this.create(entry.key),settings={...context,...entry.context},view=touchbackView(entry.state,settings);row.entry=entry;row.view=view;
      const expected=previous?previous.nextSibling:this.container.firstChild;if(expected!==row.node)this.container.insertBefore(row.node,expected);previous=row.node;
      row.title.textContent=entry.title;row.badge.textContent=view.label;row.badge.dataset.tone=view.tone;row.message.textContent=view.message;
      row.source.textContent=sourceSummary(entry.state?.source);row.source.hidden=!row.source.textContent;
      for(const name of ['permission','request','input'])row.values[name].textContent=view[name];
      row.button.textContent=settings.busy?'Applying...':view.action.label;row.button.disabled=!view.action.enabled;
      if(view.action.unavailable)row.button.setAttribute('aria-disabled','true');
      else row.button.removeAttribute('aria-disabled');
      row.button.dataset.target=entry.key;row.button.dataset.enabled=String(view.action.enable);row.button.setAttribute('aria-pressed',String(entry.state?.controllerRequested===true));
      row.modeField.hidden=!view.mode.visible;row.modeSelect.disabled=!view.mode.enabled;row.modeSelect.dataset.target=entry.key;if(row.modeSelect.value!==view.mode.value)row.modeSelect.value=view.mode.value;
      row.modeSelect.querySelector('option[value="touch-to-mouse"]').disabled=!view.mode.gestureSupported;
      row.modeDescription.hidden=!view.mode.visible||!view.mode.description;row.modeDescription.textContent=view.mode.description;
      const {selectionHoldMs}=view.gestures;
      row.gestures.hidden=!view.gestures.visible;
      row.rightClick.closest('label').hidden=row.rightHoldMs.closest('label').hidden=!!selectionHoldMs;
      const legend=selectionHoldMs
        ? 'A dot flashes on tap. '+selectionHint(selectionHoldMs)+' The mouse icon shows a black left button while held. An arrow marks one- or two-finger scrolling. A mouse icon marks a two-finger right click.'
        : 'Blue: holding · Green at 500 ms: ready to drag · Bright green: dragging · Amber: scrolling · Purple: two fingers · Pink: right click';
      if(row.legend.textContent!==legend)row.legend.textContent=legend;
      if(row.dirty&&JSON.stringify(row.readGestures())===JSON.stringify(view.gestures.value))row.dirty=false;
      if(!row.dirty){const g=view.gestures.value;row.rightClick.value=g.rightClick;row.rightHoldMs.value=String(g.rightHoldMs);row.scrollDirection.value=g.scrollDirection;row.scrollSpeed.value=String(g.scrollSpeed);row.halo.checked=g.feedback;}
      for(const field of [row.rightClick,row.rightHoldMs,row.scrollDirection,row.scrollSpeed,row.halo])field.disabled=!view.gestures.enabled;
      row.rightClick.disabled||=!!selectionHoldMs;
      row.rightHoldMs.disabled||=!!selectionHoldMs||row.rightClick.value==='two-finger-tap';
      row.apply.dataset.target=entry.key;row.apply.disabled=!view.gestures.enabled||!row.dirty||!row.readGestures();
      row.gestureHint.textContent=row.dirty?(row.readGestures()?' Unsaved changes':invalidGestureHint(selectionHoldMs)):'';
      row.field.hidden=!view.quality.visible;row.select.disabled=!view.quality.enabled;row.select.dataset.target=entry.key;
      if(row.select.value!==view.quality.preference)row.select.value=view.quality.preference;
      row.quality.textContent='Video quality: '+view.quality.label;row.feedback.textContent=view.feedback;row.feedback.hidden=!view.feedback;
      row.details.hidden=settings.surface==='receiver';
      const target=entry.state?.target??entry.target;row.technical.textContent=JSON.stringify({target,revision:entry.state?.revision,streamId:entry.state?.streamId,format:entry.state?.format,reason:entry.state?.diagnosticReason},null,2);
    }
  }
}
