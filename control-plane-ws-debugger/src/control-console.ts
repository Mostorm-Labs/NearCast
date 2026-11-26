import { TouchbackPanel, parseGestureSettings } from "./touchback-view.mjs";
import "./touchback-view.css";
import "./control-console.css";
import { settingDefinitions, settingFacts, displayValue, decodeSettingDraft, canvasDimensionLimit } from "./control-console-model";
import type { CastCodes } from "./cast-codes";
import { ReceiverRestartControls } from "./receiver-restart";
import { selectTab, wireTabNavigation } from "./workspace-shell";
import { decimal, object, touchbackMethod, type JsonObject, type JsonValue, type UnifiedDebugState, type WebCastBackendDebugState } from "./unified-control";

const escape = (v: unknown) => String(v).replace(/[&<>"']/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]!));
const saveChangesPreference = "nearcast.saveReceiverChanges";
const receiverControlFields = [
  ["controlPort", "WS debugger port", 7020],
  ["controlListenOnLan", "Listen on local network", false],
] as const;
type ConsoleState = { unified: UnifiedDebugState; backend: WebCastBackendDebugState; connected: boolean;
  codes: CastCodes; refreshCodes: () => void;
  syncMessage?: string;
  endpoint?: string;
  connectionError?: string;
  reconnectAfterRestart: (endpoint: string, nextEndpoint: string) => void;
  send: (method: string, params: JsonObject) => number | undefined; refresh: () => void; error: (message: string, error: unknown) => void };

const receiverModules = {
  overview: { label: "Overview", icon: "gauge" },
  layout: { label: "Layout & view", icon: "appWindow" },
  input: { label: "Remote control", icon: "activity" },
  airplay: { label: "AirPlay", icon: "wifi" },
  webcast: { label: "WebCast backend", icon: "plug" },
  codes: { label: "Pairing codes", icon: "shield" },
  settings: { label: "Receiver settings", icon: "list" },
} as const;
type ReceiverModule = keyof typeof receiverModules;
type ReceiverModuleIcon = typeof receiverModules[ReceiverModule]["icon"];

export class ControlConsole {
  private state?: ConsoleState;
  private drafts = new Map<string, JsonValue>();
  private epoch?: JsonValue;
  private busyCommand?: string;
  private polling = 0;
  private pollTimer?: ReturnType<typeof setTimeout>;
  private resumeQueryAfterSync = false;
  private confirmStop?: string;
  private legacyPending?: number;
  private legacyMessage = "";
  private legacyMethod = "";
  private nameDirty = false;
  private passwordDirty = false;
  private receiverSettings?: JsonObject;
  private receiverSettingsRead?: number;
  private receiverSettingsVersion?: JsonValue;
  private receiverSettingsError = "";
  private inputModes=new Map<string,{inputMode:string;revision:string;gestureSettings?:JsonObject;gestureControlSupported?:boolean;supported?:boolean;source?:JsonObject;error?:string}>();
  private modeQueries=new Map<number,{key:string;revision:string}>();
  private nextModeQuery=0;
  private master?:JsonObject;
  private masterQuery?:number;
  private masterFailed=false;
  private masterError="";
  private touchbackPanel: TouchbackPanel;
  private receiverRestart: ReceiverRestartControls;
  private readonly persistEdits: HTMLInputElement;
  constructor(private readonly root: HTMLElement, icon: (name: ReceiverModuleIcon | "refresh") => string) {
    const panel = (id: ReceiverModule, css: string, content: string, actions = "", navigation = "") => `
      <section id="receiver-${id}-panel" class="receiver-module ${css}" data-console-module-panel="${id}"
          role="tabpanel" aria-labelledby="receiver-${id}-tab" tabindex="0" ${id === "overview" ? "" : "hidden"}>
        <header class="receiver-module-header">
          <h2>${receiverModules[id].label}</h2>
          ${actions}
        </header>
        ${navigation}
        <div class="receiver-module-content">${content}</div>
      </section>`;
    const settingTabs = `<nav class="setting-tabs" aria-label="Settings groups">
      ${[...new Set(settingDefinitions.map(d => d.group))].map((group, i) =>
        `<button data-group="${escape(group)}" aria-pressed="${i === 0}">${escape(group)}</button>`).join("")}
    </nav>`;

    root.innerHTML = `
      <div class="receiver-sidebar">
        <nav class="receiver-module-nav" role="tablist" aria-label="Receiver modules" aria-orientation="vertical">
          ${Object.entries(receiverModules).map(([id, module]) => `
            <button type="button" id="receiver-${id}-tab" data-console-module="${id}" role="tab"
                aria-controls="receiver-${id}-panel" aria-selected="${id === "overview"}" tabindex="${id === "overview" ? 0 : -1}">
              ${icon(module.icon)}<span>${module.label}</span>
            </button>`).join("")}
        </nav>
        <div class="receiver-status">
          <p class="console-health" role="status"></p>
          <button type="button" class="secondary-action" data-refresh aria-label="Refresh state" title="Refresh state">${icon("refresh")}</button>
        </div>
      </div>
      <div class="receiver-main">
        <div class="console-columns">
          ${panel("overview", "overview-workspace", `
            <div class="receiver-overview"></div>
            <div class="receiver-actions" role="group" aria-label="Receiver actions">
              <button class="secondary-action" data-global-action="raise">Show receiver</button>
              <button class="secondary-action" data-global-action="mute">Mute all</button>
              <button class="secondary-action danger-action" data-global-action="stop-all">Stop all…</button>
              <span class="global-confirm" role="status"></span>
            </div>
            <section class="source-workspace" aria-labelledby="sourceHeading">
              <header class="source-heading"><h3 id="sourceHeading">Sharing sources</h3><span class="source-count"></span></header>
              <div class="source-cards"></div>
              <p class="source-note">Audio selection and output readiness are shown separately.</p>
            </section>`)}
          ${panel("layout", "presentation-workspace", `
            <p class="presentation-state" role="status"></p>
            <div class="presentation-actions"></div>
            <details class="presentation-events">
              <summary>State events <span class="presentation-event-count">0</span></summary>
              <p>Inspect full frames in Protocol Lab.</p>
              <ol class="presentation-event-list"></ol>
            </details>`)}
          ${panel("input", "touchback-workspace", `
            <div class="receiver-actions">
              <button class="secondary-action" data-touchback-master disabled>Receiver input: unknown</button>
              <button class="secondary-action" data-touchback-refresh>重新读取反控设置</button>
            </div>
            <p class="touchback-master-status" role="status"></p>
            <p class="touchback-state" role="status"></p>
            <div class="touchback-controls"></div>`)}
          ${panel("airplay", "airplay-workspace", `
            <p class="airplay-state" role="status"></p>
            <div class="receiver-service-fields">
              <label class="airplay-name-label">Receiver name
                <div class="setting-edit">
                  <input data-airplay-name maxlength="63" autocomplete="off">
                  <button class="secondary-action" data-airplay-rename>Rename</button>
                </div>
              </label>
              <div class="setting-edit airplay-password-edit" hidden>
                <select data-airplay-password-policy aria-label="AirPlay random password at next launch">
                  <option value="true">Random password on</option>
                  <option value="false">Random password off</option>
                </select>
                <button class="secondary-action" data-airplay-save-password>Save password policy</button>
              </div>
              <p class="password-policy"></p>
            </div>
            <details><summary>Authentication activity</summary><ol class="authentication-events"></ol></details>`)}
          ${panel("webcast", "backend-workspace", '<div class="backend-state"></div>')}
          ${panel("codes", "codes-workspace", `
            <dl class="pairing-codes">
              <div><dt>AirPlay</dt><dd data-code="airplay"></dd></div>
              <div><dt>WebCast Cloud</dt><dd data-code="webcast-cloud"></dd></div>
              <div><dt>WebCast Local</dt><dd data-code="webcast-local"></dd></div>
            </dl>
            <p class="source-note">Codes are redacted in Traffic and exports.</p>`,
            '<button class="secondary-action" data-refresh-codes>Refresh codes</button>')}
          ${panel("settings", "settings-workspace", `
            <p class="settings-help"></p>
            <div data-setting-group="Next startup" hidden>
              <section class="receiver-control-settings" aria-label="Control endpoint">
                <h3>Control endpoint</h3>
                <p class="source-note" data-control-endpoint-status role="status" hidden></p>
                <div class="setting-rows">
                  ${receiverControlFields.map(([key,label])=>`
                    <article class="console-setting" data-receiver-control="${key}">
                      <div class="setting-title"><strong>${label}</strong><span>Startup only</span></div>
                      <div class="setting-edit">
                        ${key==="controlPort" ?
                          `<input type="number" min="1" max="65535" step="1" required aria-label="${label}">` :
                          `<select aria-label="${label}"><option value="" disabled>—</option><option value="false">Off · This computer</option><option value="true">On · Local network</option></select>`}
                        <button type="button" class="secondary-action" data-save-receiver-control="${key}">Save for next launch</button>
                      </div>
                      <div class="setting-values"></div>
                      <div class="setting-flags" role="status"></div>
                    </article>`).join("")}
                </div>
              </section>
            </div>
            <div class="setting-rows">
              ${settingDefinitions.map(d => `
                <article class="console-setting" data-field="${d.key}" data-setting-group="${escape(d.group)}"
                    ${d.group === "Layout & audio" ? "" : "hidden"}>
                  <div class="setting-title"><strong>${d.label}</strong><span>${d.restart ? "Startup only" : "Live"}</span></div>
                  <div class="setting-edit">
                    ${d.kind === "protocols" ? `
                      <fieldset aria-label="${d.label}">
                        ${["hid", "airplay", "webcast"].map(protocol => `<label><input type="checkbox" value="${protocol}">
                            ${protocol === "hid" ? "NearHub Cast (HID)" : protocol === "airplay" ? "AirPlay" : "WebCast"}</label>`).join("")}
                      </fieldset>` : d.kind === "dimension" ?
                        `<input type="number" min="1" max="${canvasDimensionLimit(d.key)}" step="1" aria-label="${d.label}">` :
                        `<select aria-label="${d.label}"><option value="" disabled>—</option>${(d.choices ?? []).map(value =>
                          `<option value="${escape(JSON.stringify(value))}">${escape(d.choiceLabels?.[String(value)] ?? displayValue(value))}</option>`).join("")}</select>`}
                    <button class="secondary-action" data-apply="${d.key}">${d.restart ? "Save for next launch" : "Apply"}</button>
                  </div>
                  <div class="setting-values"></div>
                  <div class="setting-flags" role="status"></div>
                </article>`).join("")}
            </div>
            <pre class="startup-command" tabindex="0" hidden></pre>
            <section class="settings-storage" aria-labelledby="storageHeading">
              <h3 id="storageHeading">Configuration storage</h3>
              <p class="storage-status" role="status"></p>
              <div class="receiver-restore-actions" hidden>
                <button class="secondary-action" data-rx-restore="backup">Restore backup</button>
                <button class="secondary-action" data-rx-restore="defaults">Restore defaults</button>
                <small>Restored settings take effect at the next launch.</small>
              </div>
            </section>`,
            `<div class="settings-header-actions">
              <label class="persist-setting"><input type="checkbox" data-console-persist> Save each change</label>
              <div class="receiver-restart" hidden>
                <button type="button" class="secondary-action" data-plan-restart aria-haspopup="dialog">Restart receiver…</button>
                <button type="button" class="secondary-action" data-plan-local-restart aria-haspopup="dialog" hidden>Restart with local control…</button>
                <dialog class="restart-dialog" aria-labelledby="receiverRestartHeading">
                  <h3 id="receiverRestartHeading">Restart receiver</h3>
                  <p class="source-note" data-restart-notice hidden></p>
                  <pre class="restart-command" data-restart-command tabindex="0" aria-label="Restart command" hidden></pre>
                  <p class="source-note" data-restart-status role="status" hidden></p>
                  <div class="restart-dialog-actions">
                    <button type="button" class="secondary-action" data-cancel-restart autofocus>Cancel</button>
                    <button type="button" class="secondary-action" data-confirm-restart hidden>Confirm restart</button>
                  </div>
                </dialog>
              </div>
            </div>`, settingTabs)}
        </div>
        <p class="console-error" role="alert" hidden></p>
        <div class="console-operation" role="status" aria-live="polite" hidden></div>
      </div>`;

    this.persistEdits = root.querySelector<HTMLInputElement>("[data-console-persist]")!;
    try { this.persistEdits.checked = localStorage.getItem(saveChangesPreference) === "true"; }
    catch { /* The checkbox is still usable when the browser blocks preferences. */ }
    this.persistEdits.addEventListener("change", () => {
      try { localStorage.setItem(saveChangesPreference, String(this.persistEdits.checked)); }
      catch { /* Keep the choice for the current debugger window. */ }
      if (this.state) this.update(this.state);
    });

    wireTabNavigation(root, "[data-console-module]", "consoleModule", id => {
      selectTab(root, "[data-console-module]", "[data-console-module-panel]", "consoleModule", id);
      root.querySelector(".receiver-module:not([hidden]) .receiver-module-content")!.scrollTop = 0;
    }, true);
    this.touchbackPanel=new TouchbackPanel(root.querySelector<HTMLElement>(".touchback-controls")!,{onGestureSettings:(entry,settings)=>{
      if(!this.state)return;
      try{const params=this.state.unified.prepare(this.inputMethod("cast.setInputMode"),{gestureSettings:{...settings}},entry.key);this.sendLegacy(this.inputMethod("cast.setInputMode"),params);}
      catch(error){this.state.error("Gesture settings were not sent",error);}
    }});
    root.addEventListener("input", e => {
      const editor = e.target as HTMLInputElement | HTMLSelectElement;
      const field = editor.closest<HTMLElement>("[data-receiver-control]")?.dataset.receiverControl;
      if (field) this.drafts.set(field,editor.value);
    });
    root.addEventListener("change", e => {
      const element = e.target as HTMLInputElement | HTMLSelectElement;
      if(element.matches("[data-touchback-input-mode]")&&this.state){
        try{const params=this.state.unified.prepare(this.inputMethod("cast.setInputMode"),{inputMode:element.value},element.dataset.target!);this.sendLegacy(this.inputMethod("cast.setInputMode"),params);}
        catch(error){this.state.error("Input mode request was not sent",error);}return;
      }
      if(element.matches("[data-touchback-resolution]")&&this.state){
        try{const params=this.state.unified.prepare("cast.setTouchbackResolutionPreference",{resolutionPreference:element.value},element.dataset.target!);this.sendLegacy("cast.setTouchbackResolutionPreference",params);}
        catch(error){this.state.error("Quality preference was not sent",error);}return;
      }
      const row = element.closest<HTMLElement>("[data-field]");
      if (!row) return;
      try { this.drafts.set(row.dataset.field!, this.readDraft(row)); this.update(this.state!); }
      catch (error) { this.state?.error("Invalid setting", error); }
    });
    this.receiverRestart = new ReceiverRestartControls(root.querySelector<HTMLElement>(".receiver-restart")!,
      () => { if (this.state) this.update(this.state); });
    root.querySelector<HTMLInputElement>("[data-airplay-name]")!.addEventListener("input",()=>this.nameDirty=true);
    root.querySelector<HTMLSelectElement>("[data-airplay-password-policy]")!.addEventListener("change", () => this.passwordDirty = true);
    root.addEventListener("click", e => {
      const button = (e.target as HTMLElement).closest<HTMLButtonElement>("button");
      if (!button || button.disabled || !this.state) return;
      if (button.dataset.group) {
        root.querySelectorAll<HTMLButtonElement>("[data-group]").forEach(b => b.setAttribute("aria-pressed", String(b === button)));
        root.querySelectorAll<HTMLElement>("[data-setting-group]").forEach(row => row.hidden = row.dataset.settingGroup !== button.dataset.group);
        root.querySelector(".settings-workspace .receiver-module-content")!.scrollTop = 0;
        return;
      }
      if(button.hasAttribute("data-touchback-refresh")){this.invalidateMaster();this.modeQueries.clear();this.inputModes.clear();this.state.refresh();return;}
      if (button.hasAttribute("data-refresh")) {this.invalidateMaster(); this.invalidateReceiverSettings(); for(const [key,mode]of this.inputModes)if(mode.inputMode==="unknown")this.inputModes.delete(key);this.state.refresh(); return; }
      if (button.hasAttribute("data-refresh-codes")) { this.state.refreshCodes(); return; }
      if (button.hasAttribute("data-query")) { this.query(); return; }
      if (button.hasAttribute("data-dismiss-command")) { this.busyCommand = undefined; if (this.pollTimer) clearTimeout(this.pollTimer); this.pollTimer = undefined; this.update(this.state); return; }
      if (button.hasAttribute("data-cancel-stop")) { this.confirmStop = undefined; this.update(this.state); return; }
      try {
        if(button.hasAttribute("data-touchback-master")){
          if(typeof this.master?.enabled!=="boolean")throw new Error("Refresh receiver master state first");
          this.sendLegacy(this.inputMethod("cast.setTouchbackMaster"),this.state.unified.prepare(this.inputMethod("cast.setTouchbackMaster"),{enabled:!this.master.enabled}));return;
        }
        if(button.hasAttribute("data-touchback-toggle")){
          const params=this.state.unified.prepare("cast.setTouchbackEnabled",{enabled:button.dataset.enabled==="true"},button.dataset.target!);
          this.sendLegacy("cast.setTouchbackEnabled",params);return;
        }
        if(button.dataset.sourceAction==="touchback"){
          const params=this.state.unified.prepare("cast.setTouchbackEnabled",{enabled:button.dataset.enabled==="true"},button.dataset.target!);
          this.sendLegacy("cast.setTouchbackEnabled",params);return;
        }
        if(button.hasAttribute("data-airplay-rename")){
          const name=root.querySelector<HTMLInputElement>("[data-airplay-name]")!.value.trim();
          if(new TextEncoder().encode(name).length>63 || /[\x00-\x1f\x7f]/.test(name))
            throw new Error("Use at most 63 UTF-8 bytes for the receiver name");
          if(button.dataset.airplayPersistName==="true"){
            this.writeReceiverSettings("cast.setReceiverSettings",{persist:true,patch:{airplayName:name}});
          }else{
            if(!name)throw new Error("Enter a receiver name");
            this.sendLegacy("cast.setAirPlayName",{displayName:name,apply:"immediate"});
          }
          return;
        }
        if(button.hasAttribute("data-airplay-save-password")){
          const policy=root.querySelector<HTMLSelectElement>("[data-airplay-password-policy]")!.value;
          this.writeReceiverSettings("cast.setReceiverSettings",{persist:true,patch:{airplayRandomPassword:policy==="true"}});
          return;
        }
        if(button.dataset.rxRestore){
          this.writeReceiverSettings("cast.restoreReceiverSettings",{source:button.dataset.rxRestore});
          return;
        }
        const controlField = button.dataset.saveReceiverControl;
        if(controlField){
          const editor = button.parentElement!.querySelector<HTMLInputElement | HTMLSelectElement>("input,select")!;
          if(!editor.reportValidity() || !editor.value)return;
          const value = controlField==="controlPort" ? Number(editor.value) : editor.value==="true";
          this.writeReceiverSettings("cast.setReceiverSettings",{persist:true,patch:{[controlField]:value}});
          return;
        }
        const global=button.dataset.globalAction;
        if(global){
          if(global==="stop-all"&&this.confirmStop!=="@all"){this.confirmStop="@all";this.update(this.state);return;}
          if(global==="raise")this.sendLegacy("cast.setWindowState",{alwaysOnTop:true});
          if(global==="mute")this.sendLegacy("cast.setMuted",{muted:object(this.state.unified.snapshot?.audioPolicy)?.masterMuted!==true});
          if(global==="stop-all")this.sendLegacy("cast.stopSession",{reason:"externalRequest",force:true});
          return;
        }
        if (button.dataset.apply) {
          const key = button.dataset.apply, row = root.querySelector<HTMLElement>(`[data-field="${key}"]`)!;
          const restart=settingDefinitions.find(d=>d.key===key)?.restart===true;
          if(restart&&key!=="startupWindowMode"&&!this.supportsReceiverSettings()){this.previewStartup();return;}
          const value = this.readDraft(row);
          const persist = restart || (!this.persistEdits.disabled && this.persistEdits.checked);
          this.mutate("cast.setPresentationSettings", { patch: { [key]: value }, persist });
          return;
        }
        const presentationAction = button.dataset.presentationView, page = button.dataset.presentationPage;
        if (presentationAction || page) {
          if(presentationAction==="sidebar"&&!button.dataset.target){this.mutate("cast.setPresentationSettings",{patch:{layoutMode:"presentation"},persist:false});return;}
          this.mutate("cast.setPresentationFocus", { display: presentationAction ?? "sidebar", ...(page === undefined ? {} : { sidebarPage: Number(page) }) }, button.dataset.target!);
          return;
        }
        const key = button.dataset.target!, action = button.dataset.sourceAction;
        if (action === "stop" && this.confirmStop !== key) { this.confirmStop = key; this.update(this.state); return; }
        if (action === "stop") this.mutate("cast.stopPresentation", { reason: "operator" }, key);
        else if (action === "audio") this.mutate("cast.setSessionAudioEnabled", { enabled: button.dataset.enabled === "true" }, key);
        else if (action === "focus" || action === "grid" || action === "expand" || action === "sidebar") this.mutate("cast.setPresentationFocus", { display: action === "focus" || action === "sidebar" ? "sidebar" : action === "expand" ? "focus" : "grid" }, key);
      } catch (error) { this.state.error("Action was not sent", error); }
    });
  }
  showError(message: string) {
    const alert = this.root.querySelector<HTMLElement>(".console-error")!;
    alert.textContent = message; alert.hidden = false;
  }
  private inputMethod(name:string):string {
    const method=touchbackMethod(this.state?.unified.capabilities,name);
    if(!method)throw new Error("接收端未宣告该反控设置接口，请更新 RX 或检查连接地址。");
    return method;
  }
  private inputReadError(result?:JsonObject,statusCode?:number):string {
    return `读取反控设置失败${result?.reason?`: ${String(result.reason)}`:Number.isFinite(statusCode)?`（status ${statusCode}）`:""}。点击“重新读取反控设置”重试。`;
  }
  private supportsReceiverSettings(): boolean {
    const methods=this.state?.unified.capabilities?.methods;
    return Array.isArray(methods) && methods.includes("cast.getReceiverSettings");
  }
  invalidateReceiverSettings(resetDrafts = false) {
    this.receiverSettings=undefined;
    this.receiverSettingsRead=undefined;
    this.receiverSettingsVersion=undefined;
    this.receiverSettingsError="";
    if(resetDrafts){
      this.nameDirty=false;
      this.passwordDirty=false;
      for (const [key] of receiverControlFields) this.drafts.delete(key);
    }
  }
  prepareReceiverSettingsWrite(method: string, params: JsonObject): JsonObject {
    const state=this.state;
    const settings=this.receiverSettings;
    const methods=state?.unified.capabilities?.methods;
    if(!state?.connected || state.unified.stale || !settings || settings.supportsPersistence!==true ||
       settings.runtimeInstanceId!==this.epoch || !Array.isArray(methods) || !methods.includes(method))
      throw new Error("Refresh writable receiver settings before saving");
    const patch=object(params.patch), fields=settings.restartOnlyFields;
    if(patch && receiverControlFields.some(([key])=>Object.hasOwn(patch,key) &&
       (!Array.isArray(fields) || !fields.includes(key))))
      throw new Error("This receiver does not support saving this control endpoint setting.");
    decimal(settings.storeRevision);
    return {...params,runtimeInstanceId:settings.runtimeInstanceId,expectedStoreRevision:settings.storeRevision};
  }
  private writeReceiverSettings(method: string, params: JsonObject) {
    this.sendLegacy(method,this.prepareReceiverSettingsWrite(method,params));
  }
  invalidateMaster(){this.master=undefined;this.masterQuery=undefined;this.masterFailed=false;this.masterError="";}
  acceptLegacyResponse(id:number,ok:boolean,result?:JsonObject,statusCode?:number){
    if(this.receiverSettingsRead===id){
      this.receiverSettingsRead=undefined;
      if(ok && result?.runtimeInstanceId===this.epoch && typeof result?.storeRevision==="string"){
        this.receiverSettings=result;
        this.receiverSettingsError="";
      }else{
        this.receiverSettingsError="Unable to read saved receiver settings. Use Refresh state to retry.";
      }
      return;
    }
    if(this.masterQuery===id){this.masterQuery=undefined;const legacy=touchbackMethod(this.state?.unified.capabilities,"cast.getTouchbackMaster")?.startsWith("nearcast.");this.master=ok&&typeof result?.enabled==="boolean"&&(result.runtimeInstanceId===this.epoch||(legacy&&result.runtimeInstanceId===undefined))?result:undefined;this.masterFailed=!this.master;this.masterError=this.masterFailed?this.inputReadError(result,statusCode):"";if(this.state)this.update(this.state);return;}
    if(this.legacyPending===id&&["cast.setTouchbackMaster","nearcast.setTouchbackMaster"].includes(this.legacyMethod))this.invalidateMaster();
    const query=this.modeQueries.get(id);
    if(query){this.modeQueries.delete(id);const mode=ok&&(result?.inputMode==="native"||result?.inputMode==="touch-to-mouse")?String(result.inputMode):"unknown";this.inputModes.set(query.key,{inputMode:mode,revision:query.revision,gestureSettings:parseGestureSettings(result?.gestureSettings)?result?.gestureSettings as JsonObject:undefined,gestureControlSupported:result?.gestureControlSupported!==false,supported:typeof result?.supported==="boolean"?result.supported:undefined,source:object(result?.source)??undefined,error:mode==="unknown"?this.inputReadError(result,statusCode):undefined});if(this.state)this.update(this.state);return;}
    if(this.legacyPending!==id)return;
    if(["cast.setInputMode","nearcast.setInputMode"].includes(this.legacyMethod))this.inputModes.clear();
    if(result?.reason==="UNKNOWN_OUTCOME"||statusCode===0x0006||statusCode===0x003e){this.requestTimedOut(id);return;}
    this.legacyPending=undefined;
    if(ok&&this.state)this.state.unified.stale=true;
    if(ok && (this.legacyMethod==="cast.setReceiverSettings" || this.legacyMethod==="cast.restoreReceiverSettings")){
      if(this.legacyMethod==="cast.restoreReceiverSettings")
        for (const [key] of receiverControlFields) this.drafts.delete(key);
      const apply=result?.applicationStatus==="pendingRestart"?"Restart pending":displayValue(result?.applicationStatus);
      this.legacyMessage=`Save: ${displayValue(result?.persistenceStatus)} · Apply: ${apply}`;
      return;
    }
    this.legacyMessage=ok?`${this.legacyMethod}: request accepted${result?.publishState?` · Discovery: ${result.publishState}`:""}. Refreshing observed state; acceptance is not cleanup or publication proof.`:`${this.legacyMethod}: request failed${result?.reason?`: ${result.reason}`:""}. No retry was sent.`;
  }
  requestTimedOut(id:number){
    if(this.receiverSettingsRead===id){
      this.receiverSettingsRead=undefined;
      this.receiverSettingsError="Reading saved receiver settings timed out. Use Refresh state to retry.";
      return;
    }
    if(this.masterQuery===id){this.masterQuery=undefined;this.master=undefined;this.masterFailed=true;this.masterError="读取反控总开关超时。点击“重新读取反控设置”重试。";return;}
    const query=this.modeQueries.get(id);if(query){this.modeQueries.delete(id);this.inputModes.set(query.key,{inputMode:"unknown",revision:query.revision,error:"读取输入模式超时。点击“重新读取反控设置”重试。"});if(this.state)this.update(this.state);return;}
    if(this.legacyPending!==id)return;this.legacyPending=undefined;
    if(this.state)this.state.unified.stale=true;
    this.legacyMessage="Result unknown. Refresh state before another action. No request was replayed.";
  }
  private sendLegacy(method:string,params:JsonObject){
    if(!this.state||this.legacyPending||this.busyCommand)throw new Error("Wait for the pending action");
    const id=this.state.send(method,params);if(id===undefined)return;
    this.legacyPending=id;this.legacyMethod=method;this.legacyMessage="Waiting for receiver acknowledgement…";this.confirmStop=undefined;this.update(this.state);
  }
  private previewStartup(){
    const value=(key:string)=>this.readDraft(this.root.querySelector<HTMLElement>(`[data-field="${key}"]`)!);
    const protocols=value("enabledProtocols") as string[];
    let command=`.\\Run-NearCast.bat -r --profile ${value("profileHint")} --capacity ${value("capacity")} --protocols '${protocols.length?protocols.join(","):"none"}'`;
    const air=object(this.state?.unified.snapshot?.airplay);
    if(air?.randomPasswordEnabled===true)command+=" --airplay-password";
    if(typeof air?.displayName==="string"&&air.displayName)command+=` --airplay-name '${air.displayName.replace(/'/g,"''")}'`;
    const preview=this.root.querySelector<HTMLElement>(".startup-command")!;preview.hidden=false;
    preview.textContent=`PowerShell · next launch only\n${command}\n\nPreview only: no setting was sent, saved or restarted.`;
  }
  private readDraft(row: HTMLElement): JsonValue {
    const key = row.dataset.field!;
    const value = key === "enabledProtocols"
      ? Array.from(row.querySelectorAll<HTMLInputElement>("input:checked"), input => input.value)
      : row.querySelector<HTMLInputElement | HTMLSelectElement>("input,select")!.value;
    return decodeSettingDraft(key, value, this.state?.unified.capabilities);
  }
  private mutate(method: string, base: JsonObject, target = "") {
    if (!this.state || this.busyCommand || this.legacyPending) throw new Error("Query the pending command before starting another action");
    const params = this.state.unified.prepare(method, base, target);
    this.legacyMessage="";
    this.root.querySelector<HTMLElement>(".console-error")!.hidden = true;
    if (this.state.send(method, params) === undefined) return;
    this.busyCommand = String(params.commandId); this.polling = 0; this.confirmStop = undefined;
    this.update(this.state); this.scheduleQuery();
  }
  private query() {
    if (!this.state?.connected || !this.state.unified.lastCommand) return;
    try { this.state.send("cast.getControlOperation", this.state.unified.prepare("cast.getControlOperation", {})); }
    catch (error) { this.state.error("Original result is unknown", error); }
  }
  private scheduleQuery() {
    if (this.pollTimer) clearTimeout(this.pollTimer);
    if (++this.polling > 8) { if (this.state) this.update(this.state); return; }
    this.pollTimer = setTimeout(() => { this.pollTimer = undefined; if (this.busyCommand && this.state?.connected) { this.query(); this.scheduleQuery(); } }, 1200);
  }
  update(state: ConsoleState) {
    for (const [key, protocol, codeBackend] of [
      ["airplay", "airplay", undefined],
      ["webcast-cloud", "webcast", "cloud"],
      ["webcast-local", "webcast", "local"],
    ] as const) {
      this.root.querySelector(`[data-code="${key}"]`)!.textContent =
        state.connected ? state.codes.display(protocol, codeBackend) : "Disconnected";
    }
    this.root.querySelector<HTMLButtonElement>("[data-refresh-codes]")!.disabled=!state.connected;
    this.state = state;
    const { unified, backend, connected } = state, snapshot = unified.snapshot, caps = unified.capabilities;
    this.root.querySelector<HTMLButtonElement>("[data-refresh]")!.disabled = !connected;
    const epoch = caps?.runtimeInstanceId;
    if (epoch && epoch !== this.epoch) { this.invalidateMaster(); this.invalidateReceiverSettings(true); this.inputModes.clear();this.modeQueries.clear();this.drafts.clear(); this.confirmStop = undefined; this.busyCommand = undefined; this.resumeQueryAfterSync = false; if(this.legacyPending)this.requestTimedOut(this.legacyPending);this.epoch = epoch; }
    const operation = unified.lastOperation;
    if (this.busyCommand && unified.lastCommand?.commandId !== this.busyCommand) this.busyCommand = undefined;
    if (this.busyCommand && operation?.commandId === this.busyCommand && operation.state !== "queued") {
      this.busyCommand = undefined; if (this.pollTimer) clearTimeout(this.pollTimer); this.pollTimer = undefined;
    }
    if (!connected && this.pollTimer) { clearTimeout(this.pollTimer); this.pollTimer = undefined; }
    if (!connected && this.busyCommand) this.resumeQueryAfterSync = true;
    if(!connected){this.invalidateMaster();this.invalidateReceiverSettings(true);this.modeQueries.clear();this.inputModes.clear();}
    if(!connected&&this.legacyPending)this.requestTimedOut(this.legacyPending);
    const fresh = connected && !unified.stale && !!snapshot;
    const locked = !fresh || this.receiverRestart.busy || !!this.busyCommand || this.legacyPending!==undefined;
    if (fresh && this.busyCommand && this.resumeQueryAfterSync) {
      this.resumeQueryAfterSync = false; this.polling = 0; this.scheduleQuery();
    }
    const receivers = Array.isArray(snapshot?.receivers) ? snapshot.receivers.map(object) : [];
    const health = this.root.querySelector<HTMLElement>(".console-health")!;
    health.dataset.state = fresh ? "live" : connected ? "syncing" : "offline";
    health.textContent = !connected ? "Connect to a receiver to read its state." :
      !fresh ? state.syncMessage ?? "Synchronizing receiver state…" :
      receivers.map(r => `${displayValue(r?.protocol)}: ${displayValue(r?.state)}`).join("  ·  ") || "Receiver state synchronized.";
    const presentation=object(snapshot?.presentation),audio=object(snapshot?.audioPolicy),air=object(snapshot?.airplay);
    const choices = unified.targets();
    this.root.querySelector(".receiver-overview")!.innerHTML=[
      ["Sources",`${choices.length} / ${displayValue(presentation?.appliedCapacity)}`],
      ["Layout",displayValue(presentation?.layoutMode)],
      ["Content adaptation",displayValue(presentation?.contentAdaptation)],
      ["Audio",audio?.masterMuted===true?"Master muted":`${displayValue(audio?.mixMode)} · ${displayValue(audio?.controlMode)}`]
    ].map(([title,value])=>`<div><span>${escape(title)}</span><strong>${fresh?escape(value):"—"}</strong></div>`).join("");
    const supported=Array.isArray(caps?.methods)?caps.methods:[];
    const managed=this.supportsReceiverSettings(), settings=object(snapshot?.presentationSettings);
    const storeVersion=settings?.storeRevision ?? "0";
    const canPersist=object(caps?.presentationSettings)?.supportsPersistence===true;
    if(fresh && managed && this.receiverSettingsRead===undefined && this.receiverSettingsVersion!==storeVersion){
      this.receiverSettings=undefined;
      this.receiverSettingsVersion=storeVersion;
      this.receiverSettingsError="";
      this.receiverSettingsRead=state.send("cast.getReceiverSettings",{});
      if(this.receiverSettingsRead===undefined)
        this.receiverSettingsError="Unable to request saved receiver settings. Use Refresh state to retry.";
    }
    const receiverSettings=managed && this.receiverSettingsVersion===storeVersion?this.receiverSettings:undefined;
    const canWriteReceiverSettings=!locked && receiverSettings?.supportsPersistence===true;
    const controlFields = Array.isArray(receiverSettings?.restartOnlyFields) ? receiverSettings.restartOnlyFields : [];
    const hasControlSettings = receiverControlFields.some(([key])=>controlFields.includes(key));
    const configuredControl = object(receiverSettings?.configured);
    const activeControl = object(receiverSettings?.applied);
    this.receiverRestart.update({endpoint: state.endpoint?.trim() ?? "", runtime: String(caps?.runtimeInstanceId ?? ""),
      storeRevision: storeVersion, enabled: managed && !locked, connectionError: state.connectionError,
      canEditLocally: hasControlSettings && activeControl?.controlListenOnLan===true, reconnect: state.reconnectAfterRestart});
    const endpointStatus=this.root.querySelector<HTMLElement>("[data-control-endpoint-status]")!;
    endpointStatus.textContent=!connected ? "Connect to a receiver to read its WS endpoint settings." :
      this.receiverSettingsError || ((caps && !managed) || (receiverSettings && !hasControlSettings)
        ? "This receiver does not support saved WS endpoint settings. Connect to an updated RX."
        : !hasControlSettings ? "Reading receiver settings…" : "");
    endpointStatus.hidden=!endpointStatus.textContent;
    for(const [key,,defaultValue] of receiverControlFields){
      const row = this.root.querySelector<HTMLElement>(`[data-receiver-control="${key}"]`)!;
      const available = controlFields.includes(key);
      const canSave = available && canWriteReceiverSettings && supported.includes("cast.setReceiverSettings");
      const editor = row.querySelector<HTMLInputElement | HTMLSelectElement>("input,select")!;
      const nextValue = configuredControl?.[key];
      if(this.drafts.get(key)===String(nextValue))this.drafts.delete(key);
      if(document.activeElement!==editor || !canSave)
        editor.value = String(this.drafts.get(key) ?? nextValue ?? "");
      editor.disabled = !canSave;
      row.querySelector<HTMLButtonElement>("[data-save-receiver-control]")!.disabled = !canSave;
      row.querySelector(".setting-values")!.textContent = available
        ? `Active: ${displayValue(activeControl?.[key])} · Next launch: ${displayValue(nextValue)}`
        : `Default: ${displayValue(defaultValue)}`;
      const pending = receiverSettings?.pendingRestart;
      row.querySelector(".setting-flags")!.textContent = Array.isArray(pending) && pending.includes(key) ? "Restart pending" : "";
    }
    if(fresh&&touchbackMethod(caps,"cast.getTouchbackMaster")&&!this.master&&!this.masterQuery&&!this.masterFailed){
      this.masterQuery=-1;
      this.masterQuery=state.send(this.inputMethod("cast.getTouchbackMaster"),{});
    }
    const masterButton=this.root.querySelector<HTMLButtonElement>("[data-touchback-master]")!;
    masterButton.disabled=locked||!this.master||!touchbackMethod(caps,"cast.setTouchbackMaster");
    masterButton.textContent=`Receiver input: ${typeof this.master?.enabled==="boolean"?(this.master.enabled?"On":"Off"):"unknown"}`;
    masterButton.setAttribute("aria-pressed",String(this.master?.enabled===true));
    this.root.querySelector<HTMLButtonElement>("[data-touchback-refresh]")!.disabled=!connected;
    this.root.querySelector(".touchback-master-status")!.textContent=!connected?"连接接收端后读取反控设置。":!touchbackMethod(caps,"cast.getTouchbackMaster")?"接收端未宣告反控总开关接口，请确认 RX 版本和连接地址。":this.masterError||(!this.master?"正在读取反控总开关…":"");
    for(const [action,method] of [["raise","cast.setWindowState"],["mute","cast.setMuted"],["stop-all","cast.stopSession"]]){
      const button=this.root.querySelector<HTMLButtonElement>(`[data-global-action="${action}"]`)!;
      button.disabled=locked||!supported.includes(method);
      if(action==="mute"){button.textContent=audio?.masterMuted===true?"Unmute all":"Mute all";button.setAttribute("aria-pressed",String(audio?.masterMuted===true));}
      if(action==="stop-all")button.textContent=this.confirmStop==="@all"?"Confirm stop all":"Stop all…";
    }
    this.root.querySelector(".global-confirm")!.innerHTML=this.confirmStop==="@all"?`Ends current sharing, waiting-for-password and waiting-for-share connections. <button data-cancel-stop>Cancel</button>`:"";
    this.root.querySelector(".airplay-state")!.textContent=!fresh?"Synchronizing…":!air?"AirPlay details are not advertised.":`${air.enabled?"Enabled":"Disabled"} · Discovery: ${displayValue(air.publishState)} · Current name: ${displayValue(air.displayName)}`;
    const nameInput=this.root.querySelector<HTMLInputElement>("[data-airplay-name]")!;
    const saved=object(receiverSettings?.persistedOverrides);
    const saveAirPlay=receiverSettings?.supportsPersistence===true && supported.includes("cast.setReceiverSettings");
    const name=saveAirPlay?saved?.airplayName:air?.displayName;
    if(!this.nameDirty && (saveAirPlay || document.activeElement!==nameInput))
      nameInput.value=typeof name==="string"?name:"";
    if(name===nameInput.value)this.nameDirty=false;
    nameInput.placeholder=saveAirPlay?"Automatic (nearcast-xxxx)":"";
    const canRenameNow=air?.enabled===true && supported.includes("cast.setAirPlayName") && (!managed || !!receiverSettings);
    nameInput.disabled=locked || !(saveAirPlay || canRenameNow);
    const rename=this.root.querySelector<HTMLButtonElement>("[data-airplay-rename]")!;
    rename.disabled=nameInput.disabled;
    rename.dataset.airplayPersistName=String(saveAirPlay);
    rename.textContent=saveAirPlay?"Save name":managed?"Rename for this run":"Rename";
    this.root.querySelector<HTMLElement>(".airplay-password-edit")!.hidden=!managed;
    const passwordPolicy=this.root.querySelector<HTMLSelectElement>("[data-airplay-password-policy]")!;
    const savedPassword=receiverSettings ? saved?.airplayRandomPassword===true : undefined;
    if(!this.passwordDirty && savedPassword!==undefined)passwordPolicy.value=String(savedPassword);
    if(passwordPolicy.value===String(savedPassword))this.passwordDirty=false;
    passwordPolicy.disabled=locked || !saveAirPlay;
    this.root.querySelector<HTMLButtonElement>("[data-airplay-save-password]")!.disabled=passwordPolicy.disabled;
    const currentPassword=air?.randomPasswordEnabled;
    this.root.querySelector(".password-policy")!.textContent=managed
      ? `Random password · Current: ${displayValue(currentPassword)} · Saved: ${displayValue(savedPassword)} · Next launch`
      : air?`Random password: ${displayValue(currentPassword)} · Startup only`:"";
    const attempts=Array.isArray(air?.attempts)?air.attempts.map(object).filter(Boolean):[];
    this.root.querySelector(".authentication-events")!.innerHTML=attempts.length?attempts.slice(-8).reverse().map(a=>`<li><strong>${escape(displayValue(a?.state))}</strong><span>Attempt ${escape(a?.attemptId)} · Challenge ${escape(a?.challengeId)} · ${escape(a?.reason??"")}</span></li>`).join(""):"<li>No authentication activity.</li>";
    const backendState=object(backend.snapshot?.state),cloud=object(backendState?.cloud),local=object(backendState?.local),localSignal=object(local?.signaling);
    let localLink="";
    if(fresh&&!backend.stale&&local?.serviceState==="running"&&typeof local.servicePort==="number")try{
      const url=new URL(state.endpoint??"");const sender=`https://${url.hostname}:${local.servicePort}/#/sender`;
      localLink=`<a href="${escape(sender)}" target="_blank" rel="noopener noreferrer">Open local sender · ${escape(sender)}</a>`;
    }catch{/* No endpoint means no guessed sender address. */}
    this.root.querySelector(".backend-state")!.innerHTML=!backend.supported?"Backend details unavailable.":backend.stale?"Synchronizing backend state…":
      `<p>New joins: <strong>${escape(displayValue(backendState?.selectedBackend))}</strong></p><div class="backend-nodes"><div>Cloud<strong>${escape(displayValue(cloud?.state))}</strong><span>${escape(displayValue(cloud?.connectedPeerCount))} connected peers</span></div><div>Local<strong>${escape(displayValue(local?.serviceState))}</strong><span>${escape(displayValue(localSignal?.connectedPeerCount))} connected peers</span></div></div>${localLink}<p class="source-note">Existing cloud and local sessions may coexist.</p>`;
    this.persistEdits.disabled = locked || !canPersist;
    const saveLiveEdits = canPersist && this.persistEdits.checked;
    for (const definition of settingDefinitions) {
      const row = this.root.querySelector<HTMLElement>(`[data-field="${definition.key}"]`)!;
      const facts = settingFacts(connected ? snapshot : undefined, caps, definition.key);
      const value = connected ? this.drafts.get(definition.key) ?? facts.configured : undefined;
      const disabled=locked || !facts.supported || facts.locked ||
        (definition.restart===true&&(managed||definition.key==="startupWindowMode")&&!canPersist);
      row.querySelectorAll<HTMLInputElement | HTMLSelectElement>("input,select").forEach(input => {
        input.disabled = disabled;
        if (definition.kind === "dimension" && input instanceof HTMLInputElement)
          input.max = String(canvasDimensionLimit(definition.key, caps));
        if (document.activeElement === input && !disabled) return;
        if (input instanceof HTMLInputElement && input.type === "checkbox") input.checked = Array.isArray(value) && value.includes(input.value);
        else input.value = value === undefined ? "" : definition.kind === "capacity" ? String(value) : JSON.stringify(value);
      });
      const apply=row.querySelector<HTMLButtonElement>("[data-apply]")!;
      apply.disabled=disabled;
      if(definition.restart)apply.textContent=managed||definition.key==="startupWindowMode"?"Save for next launch":"Preview command";
      else apply.textContent = saveLiveEdits ? "Apply & save" : "Apply";
      if(definition.key==="layoutMode")row.querySelector<HTMLOptionElement>('option[value=\'"presentation"\']')!.disabled=unified.targets().length===0;
      if(definition.key==="topBarTrigger")
        row.querySelector<HTMLOptionElement>('option[value=\'"always"\']')!.disabled=!settingFacts(snapshot,caps,"topBarShowBackground").supported;
      row.querySelector(".setting-values")!.textContent = `Configured: ${displayValue(facts.configured)}  ·  Applied: ${displayValue(facts.applied)}  ·  Saved: ${displayValue(facts.saved)}${definition.restart ? `  ·  Startup: ${displayValue(facts.startup)}` : ""}`;
      const draft = this.drafts.has(definition.key) && JSON.stringify(value) !== JSON.stringify(facts.configured);
      row.querySelector(".setting-flags")!.textContent = [fresh && !facts.supported ? "Not supported" : "", facts.locked ? "Locked by receiver" : "", facts.pendingRestart ? "Restart pending" : "", facts.unsaved ? "Not saved" : "", facts.unapplied ? "Not applied" : "", draft ? "Edited, not sent" : ""].filter(Boolean).join(" · ");
    }
    let settingsHelp = "Use the startup command preview for capacity and receiver protocols.";
    if (!connected) settingsHelp = "Connect to the receiver to read and save its settings.";
    else if (!fresh) settingsHelp = state.syncMessage || "Reading receiver settings…";
    else if (canPersist) settingsHelp = "Enable Save each change to keep live edits on the receiver. Startup settings take effect at the next launch.";
    else if (managed) settingsHelp = "Saved settings are read-only on this connection. Use local control with a writable settings store.";
    this.root.querySelector(".settings-help")!.textContent = settingsHelp;
    if(managed)this.root.querySelector<HTMLElement>(".startup-command")!.hidden=true;
    const storage=receiverSettings?.storageState ?? settings?.storageState;
    const revision=receiverSettings?.storeRevision ?? settings?.storeRevision;
    this.root.querySelector(".storage-status")!.textContent=
      `Storage: ${displayValue(storage)} · Revision: ${displayValue(revision)}`+
      (managed && receiverSettings ? ` · Backup: ${receiverSettings.backupAvailable===true?"available":"unavailable"}` : "")+
      (receiverSettings?.recoveredFromBackup===true ? " · Loaded from backup" : "")+
      (this.receiverSettingsError ? ` · ${this.receiverSettingsError}` : "")+
      (Array.isArray(settings?.applicationIssues) && settings.applicationIssues.length ? ` · Issues: ${displayValue(settings.applicationIssues)}` : "");
    const restore=this.root.querySelector<HTMLElement>(".receiver-restore-actions")!;
    restore.hidden=!managed || !supported.includes("cast.restoreReceiverSettings");
    for(const button of restore.querySelectorAll<HTMLButtonElement>("[data-rx-restore]"))
      button.disabled=!canWriteReceiverSettings || (button.dataset.rxRestore==="backup" && receiverSettings?.backupAvailable!==true);
    const meeting = object(object(snapshot?.presentation)?.meeting);
    const primary = object(meeting?.primary);
    const main = choices.find(choice => { const session = object(choice.target.session); return primary && session?.id === primary.id && session?.generation === primary.generation; });
    const view = meeting?.view ?? "grid";
    this.root.querySelector(".presentation-state")!.textContent = !fresh ? "Synchronizing Presentation state…" : !object(caps?.meetingPresentation) ? "Presentation control is unavailable on this receiver." :
      `Layout: ${displayValue(presentation?.layoutMode)}${view!=="grid"?` · View: ${displayValue(view)}`:""} · Primary selection: ${displayValue(meeting?.mode)} · Preview: ${displayValue(meeting?.sidebar)} · Follow audio: ${displayValue(meeting?.audioFollow)} · Page: ${Number(meeting?.sidebarPage ?? 0) + 1}/${displayValue(meeting?.sidebarPageCount)}`;
    const canFocus = !locked && choices.length>0 && Array.isArray(caps?.methods) && caps.methods.includes("cast.setPresentationFocus");
    const viewButton = (display: string, label: string, unavailable = false) => `<button class="secondary-action" data-presentation-view="${display}" data-target="${escape(main?.key ?? "")}" ${!canFocus || unavailable ? "disabled" : ""} aria-pressed="${view === display}">${label}</button>`;
    const pageButton = (page: number, label: string) => `<button class="secondary-action" data-presentation-page="${page}" data-target="${escape(main?.key ?? "")}" ${!canFocus || view !== "sidebar" || page < 0 || page >= Number(meeting?.sidebarPageCount ?? 0) ? "disabled" : ""}>${label}</button>`;
    this.root.querySelector(".presentation-actions")!.innerHTML = viewButton("grid", "Grid layout", view === "grid") + viewButton("sidebar", "Sidebar view", view === "sidebar") + viewButton("focus", "Focus view", !main || view === "focus" || object(caps?.meetingPresentation)?.supportsFocusView !== true) + pageButton(Number(meeting?.sidebarPage ?? 0) - 1, "Previous previews") + pageButton(Number(meeting?.sidebarPage ?? 0) + 1, "Next previews");
    this.root.querySelector(".presentation-event-count")!.textContent = String(unified.presentationEvents.length);
    this.root.querySelector(".presentation-event-list")!.innerHTML = unified.presentationEvents.length ? [...unified.presentationEvents].reverse().map(event => `<li><strong>${escape(event.name)}</strong><span>${escape(event.stream)} sequence ${escape(event.sequence)} · revision ${escape(event.revision)} · ${fresh ? "State synchronized" : "Waiting for complete state"}</span></li>`).join("") : "<li>No Presentation events observed on this connection.</li>";
    const methods = Array.isArray(caps?.methods) ? caps.methods : [];
    const webcastChoices=choices.filter(choice=>{const session=object(choice.target.session);const source=Array.isArray(snapshot?.sessions)?snapshot.sessions.map(object).find(s=>object(s?.session)?.id===session?.id&&object(s?.session)?.generation===session?.generation):undefined;return source?.protocol==="webcast"||source?.protocol==="hid";});
    const liveInputKeys=new Set(webcastChoices.map(choice=>choice.key));
    for(const key of this.inputModes.keys())if(!liveInputKeys.has(key))this.inputModes.delete(key);
    for(const [id,query]of this.modeQueries)if(!liveInputKeys.has(query.key))this.modeQueries.delete(id);
    const touchCapability=object(caps?.touchback);
    this.root.querySelector(".touchback-state")!.textContent=!fresh?"Refreshing remote control state...":!touchCapability?"Remote control is unavailable on this receiver.":webcastChoices.length?"Allow control on the receiver screen first. Input starts after the sender confirms readiness.":"Share a display with WebCast or NA20 / NT10 to use remote control.";
    const entries=touchCapability?webcastChoices.map(choice=>{
      const session=object(choice.target.session);
      const state=Array.isArray(snapshot?.touchback)?snapshot.touchback.map(object).find(item=>{
        const target=object(item?.target);
        return target?.sessionId===session?.id&&target?.sessionGeneration===session?.generation&&target?.slotId===String(choice.target.slotId)&&target?.bindingGeneration===choice.target.bindingGeneration&&target?.lifecycleGeneration===choice.target.lifecycleGeneration;
      }):undefined;
      const revision=String(state?.revision??""),cached=this.inputModes.get(choice.key);
      if(fresh&&state&&touchbackMethod(caps,"cast.getInputMode")&&cached?.revision!==revision&&![...this.modeQueries.values()].some(query=>query.key===choice.key)){
        // send() synchronously renders the console. Reserve this query first
        // so nested renders cannot enqueue the same read again.
        const marker=--this.nextModeQuery,query={key:choice.key,revision};this.modeQueries.set(marker,query);
        try{const params=unified.prepare(this.inputMethod("cast.getInputMode"),{},choice.key),id=this.state!.send(this.inputMethod("cast.getInputMode"),params);
          if(id!==undefined)this.modeQueries.set(id,query);
        }finally{this.modeQueries.delete(marker);}
      }
      const mode=cached?.revision===revision?cached.inputMode:undefined;
      const source=Array.isArray(snapshot?.sessions)?snapshot.sessions.map(object).find(s=>object(s?.session)?.id===session?.id&&object(s?.session)?.generation===session?.generation):undefined;
      return {key:choice.key,title:`Slot ${Number(choice.target.slotId)+1} · ${source?.protocol==="hid"?"NearCast":"WebCast"}`,target:choice.target,state:state?{...state,inputMode:mode,gestureSettings:cached?.gestureSettings,gestureControlSupported:cached?.gestureControlSupported,supported:cached?.supported,source:cached?.source}:state,
        context:{inputModeKnown:mode==="native"||mode==="touch-to-mouse",feedback:cached?.error??(!touchbackMethod(caps,"cast.getInputMode")?"接收端未宣告输入模式／手势设置接口，请更新 RX 或检查连接地址。":!mode?"正在读取输入模式和手势设置…":"")}};
    }):[];
    this.touchbackPanel.update(entries,{surface:"controller",capability:touchCapability,synchronized:fresh,busy:!!this.busyCommand||!!this.legacyPending,
      canSetEnabled:methods.includes("cast.setTouchbackEnabled")&&touchCapability?.supportsControlPlane===true,
      canSetInputMode:!!touchbackMethod(caps,"cast.setInputMode"),canSetResolution:methods.includes("cast.setTouchbackResolutionPreference")});
    this.root.querySelector(".source-count")!.textContent = String(choices.length);
    this.root.querySelector(".source-cards")!.innerHTML = choices.length ? choices.map(choice => {
      const session = object(choice.target.session), same = (value: JsonValue) => { const s = object(value); return !!s && !!session && s.id === session.id && s.generation === session.generation; };
      const isPrimary = !!primary && same(primary);
      const enabled = object(snapshot?.audioPolicy)?.enabledSessions;
      const audioOn = Array.isArray(enabled) && enabled.some(same);
      const button = (action: string, text: string, method: string, extra = "") => `<button class="secondary-action ${action === "stop" ? "danger-action" : ""}" data-source-action="${action}" data-target="${escape(choice.key)}" ${locked || !methods.includes(method) ? "disabled" : ""} ${extra}>${text}</button>`;
      const source=Array.isArray(snapshot?.sessions)?snapshot.sessions.map(object).find(s=>{const ref=object(s?.session);return ref&&session&&ref.id===session.id&&ref.generation===session.generation;}):undefined;
      const effective=audio?.effectiveAudioSessions,playing=Array.isArray(effective)&&effective.some(same);
      const protocol=source?.protocol==="hid"?"NearHub Cast":displayValue(source?.protocol);
      return `<article class="source-card"><strong>${escape(protocol)} <span class="source-slot">Slot ${Number(choice.target.slotId)+1}</span></strong><span>${isPrimary ? (meeting?.view === "focus" ? "Focus view" : "Primary sharing") : "Connected source"} · ${escape(displayValue(source?.receiverState))}</span><span class="source-audio">Audio: ${audioOn?"selected":"off"} · ${audio?.masterMuted===true?"master muted":playing?"output ready":displayValue(source?.audioReadiness)}</span><details><summary>Session identity</summary><code>${escape(choice.label)}</code></details><div>${button(isPrimary ? "grid" : "focus", isPrimary ? "Grid layout" : "Make primary", "cast.setPresentationFocus")}${isPrimary && object(caps?.meetingPresentation)?.supportsFocusView === true ? button(meeting?.view === "focus" ? "sidebar" : "expand", meeting?.view === "focus" ? "Show sidebar" : "Focus view", "cast.setPresentationFocus") : ""}${button("audio", audioOn ? "Mute source" : "Enable audio", "cast.setSessionAudioEnabled", `data-enabled="${!audioOn}"`)}${button("stop", this.confirmStop === choice.key ? "Confirm stop" : "Stop…", "cast.stopPresentation")}${this.confirmStop === choice.key ? '<button data-cancel-stop>Cancel</button>' : ""}</div></article>`;
    }).join("") : `<div class="console-empty">${fresh ? "Waiting for a sharing source. The receiver stays ready in the background." : "Source state is not fresh yet."}</div>`;
    this.root.querySelector<HTMLElement>(".source-workspace .source-note")!.hidden = choices.length === 0;
    const details = object(operation?.settingsResult), previousRuntime = caps && unified.lastCommand && unified.lastCommand.runtimeInstanceId !== caps.runtimeInstanceId;
    const result = previousRuntime && (!operation || operation.state === "queued") ? "Original result belongs to a previous receiver runtime and is unknown. No write was replayed." : operation ? [displayValue(operation.state), details ? settingDefinitions.find(d => d.key === details.field)?.label : "", details ? `Save: ${displayValue(details.persistenceStatus)} · Apply: ${displayValue(details.applicationStatus)}` : ""].filter(Boolean).join(" · ") : this.busyCommand ? this.polling > 8 ? "Outcome is unknown. Query the original result; no write was replayed." : "Waiting for the original command result…" : "No command sent.";
    const operationBar = this.root.querySelector<HTMLElement>(".console-operation")!;
    operationBar.hidden = !(this.legacyMessage || unified.lastCommand || operation || this.busyCommand);
    operationBar.innerHTML = `${escape(this.legacyMessage||result)}${unified.lastCommand&&!this.legacyMessage ? `<button class="secondary-action" data-query ${connected ? "" : "disabled"}>Query original result</button>` : ""}${this.busyCommand && (this.polling > 8 || !connected) ? '<button class="secondary-action" data-dismiss-command>Dismiss pending result</button>' : ""}`;
  }
}
