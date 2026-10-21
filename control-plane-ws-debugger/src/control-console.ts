import { settingDefinitions, settingFacts, displayValue, decodeSettingDraft } from "./control-console-model";
import { object, type JsonObject, type JsonValue, type UnifiedDebugState, type WebCastBackendDebugState } from "./unified-control";

const escape = (v: unknown) => String(v).replace(/[&<>"']/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]!));
type ConsoleState = { unified: UnifiedDebugState; backend: WebCastBackendDebugState; connected: boolean;
  send: (method: string, params: JsonObject) => number | undefined; refresh: () => void; error: (message: string, error: unknown) => void };

export class ControlConsole {
  private state?: ConsoleState;
  private drafts = new Map<string, JsonValue>();
  private epoch?: JsonValue;
  private busyCommand?: string;
  private polling = 0;
  private pollTimer?: ReturnType<typeof setTimeout>;
  private resumeQueryAfterSync = false;
  private confirmStop?: string;
  constructor(private readonly root: HTMLElement) {
    root.innerHTML = `<div class="console-heading"><div><span class="eyebrow">RECEIVER WORKSPACE</span><h2>Connect. Configure. Present.</h2></div><button class="secondary-action" data-refresh>Refresh state</button></div>
      <div class="console-health" role="status"></div><div class="console-columns"><section class="source-workspace"><h3>Sharing sources <span class="source-count"></span></h3><div class="source-cards"></div><p class="source-note">Source state reflects receiver input. Check the screen and speakers for media quality.</p></section>
      <section class="settings-workspace"><div class="settings-heading"><h3>Receiver settings</h3><label><input type="checkbox" data-console-persist> Save each change</label></div><p class="settings-help">Apply changes one field at a time. Saving is explicit. Startup changes never restart the receiver.</p>
      <nav class="setting-tabs" aria-label="Settings groups">${["Layout & audio", "Meeting", "Next startup"].map((g, i) => `<button data-group="${escape(g)}" class="${i ? "" : "selected"}">${escape(g)}</button>`).join("")}</nav>
      <div class="setting-rows">${settingDefinitions.map(d => `<article class="console-setting" data-field="${d.key}" data-setting-group="${escape(d.group)}" ${d.group === "Layout & audio" ? "" : "hidden"}><div class="setting-title"><strong>${d.label}</strong><span>${d.restart ? "Next startup" : "Live"}</span></div><div class="setting-edit">${d.kind === "protocols" ? `<fieldset aria-label="${d.label}">${["hid", "airplay", "webcast"].map(p => `<label><input type="checkbox" value="${p}">${p === "hid" ? "HID" : p === "airplay" ? "AirPlay" : "WebCast"}</label>`).join("")}</fieldset>` : `<select aria-label="${d.label}">${d.choices!.map(v => `<option value="${escape(JSON.stringify(v))}">${escape(displayValue(v))}</option>`).join("")}</select>`}<button class="secondary-action" data-apply="${d.key}">Apply</button></div><div class="setting-values"></div><div class="setting-flags" role="status"></div></article>`).join("")}</div><div class="storage-status"></div></section></div>
      <p class="console-error" role="alert" hidden></p><div class="console-operation" role="status" aria-live="polite">No command sent.</div>`;
    root.addEventListener("change", e => {
      const element = e.target as HTMLInputElement | HTMLSelectElement, row = element.closest<HTMLElement>("[data-field]");
      if (!row) return;
      try { this.drafts.set(row.dataset.field!, this.readDraft(row)); this.update(this.state!); }
      catch (error) { this.state?.error("Invalid setting", error); }
    });
    root.addEventListener("click", e => {
      const button = (e.target as HTMLElement).closest<HTMLButtonElement>("button");
      if (!button || button.disabled || !this.state) return;
      if (button.dataset.group) {
        root.querySelectorAll<HTMLButtonElement>("[data-group]").forEach(b => b.classList.toggle("selected", b === button));
        root.querySelectorAll<HTMLElement>("[data-setting-group]").forEach(row => row.hidden = row.dataset.settingGroup !== button.dataset.group);
        root.querySelector(".setting-rows")!.scrollTop = 0; return;
      }
      if (button.hasAttribute("data-refresh")) { this.state.refresh(); return; }
      if (button.hasAttribute("data-query")) { this.query(); return; }
      if (button.hasAttribute("data-dismiss-command")) { this.busyCommand = undefined; if (this.pollTimer) clearTimeout(this.pollTimer); this.pollTimer = undefined; this.update(this.state); return; }
      if (button.hasAttribute("data-cancel-stop")) { this.confirmStop = undefined; this.update(this.state); return; }
      try {
        if (button.dataset.apply) {
          const key = button.dataset.apply, row = root.querySelector<HTMLElement>(`[data-field="${key}"]`)!;
          const value = this.readDraft(row), persist = root.querySelector<HTMLInputElement>("[data-console-persist]")!.checked;
          this.mutate("cast.setPresentationSettings", { patch: { [key]: value }, persist });
          return;
        }
        const key = button.dataset.target!, action = button.dataset.sourceAction;
        if (action === "stop" && this.confirmStop !== key) { this.confirmStop = key; this.update(this.state); return; }
        if (action === "stop") this.mutate("cast.stopPresentation", { reason: "operator" }, key);
        else if (action === "audio") this.mutate("cast.setSessionAudioEnabled", { enabled: button.dataset.enabled === "true" }, key);
        else if (action === "focus" || action === "split") this.mutate("cast.setPresentationFocus", { display: action === "focus" ? "primary" : "split" }, key);
      } catch (error) { this.state.error("Action was not sent", error); }
    });
  }
  showError(message: string) {
    const alert = this.root.querySelector<HTMLElement>(".console-error")!;
    alert.textContent = message; alert.hidden = false;
  }
  private readDraft(row: HTMLElement): JsonValue {
    const key = row.dataset.field!;
    return decodeSettingDraft(key, key === "enabledProtocols" ? Array.from(row.querySelectorAll<HTMLInputElement>("input:checked"), c => c.value) : row.querySelector<HTMLInputElement | HTMLSelectElement>("input,select")!.value);
  }
  private mutate(method: string, base: JsonObject, target = "") {
    if (!this.state || this.busyCommand) throw new Error("Query the pending command before starting another action");
    const params = this.state.unified.prepare(method, base, target);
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
    this.state = state;
    const { unified, backend, connected } = state, snapshot = unified.snapshot, caps = unified.capabilities;
    this.root.querySelector<HTMLButtonElement>("[data-refresh]")!.disabled = !connected;
    const epoch = caps?.runtimeInstanceId;
    if (epoch && epoch !== this.epoch) { this.drafts.clear(); this.confirmStop = undefined; this.busyCommand = undefined; this.resumeQueryAfterSync = false; this.epoch = epoch; }
    const operation = unified.lastOperation;
    if (this.busyCommand && unified.lastCommand?.commandId !== this.busyCommand) this.busyCommand = undefined;
    if (this.busyCommand && operation?.commandId === this.busyCommand && operation.state !== "queued") {
      this.busyCommand = undefined; if (this.pollTimer) clearTimeout(this.pollTimer); this.pollTimer = undefined;
    }
    if (!connected && this.pollTimer) { clearTimeout(this.pollTimer); this.pollTimer = undefined; }
    if (!connected && this.busyCommand) this.resumeQueryAfterSync = true;
    const fresh = connected && !unified.stale && !!snapshot, locked = !fresh || !!this.busyCommand;
    if (fresh && this.busyCommand && this.resumeQueryAfterSync) {
      this.resumeQueryAfterSync = false; this.polling = 0; this.scheduleQuery();
    }
    const receivers = Array.isArray(snapshot?.receivers) ? snapshot.receivers.map(object) : [];
    this.root.querySelector(".console-health")!.textContent = !connected ? "Connect to a receiver to read its capabilities and settings." : !fresh ? "Synchronizing state. Controls are unavailable until the complete snapshot is fresh." :
      receivers.map(r => `${r?.protocol}: ${r?.state}`).join("  ·  ") + `  ·  WebCast: ${!backend.supported ? "backend details unavailable" : backend.stale ? "syncing" : displayValue(object(backend.snapshot?.state)?.selectedBackend)}`;
    const settings = object(snapshot?.presentationSettings);
    for (const definition of settingDefinitions) {
      const row = this.root.querySelector<HTMLElement>(`[data-field="${definition.key}"]`)!, facts = settingFacts(snapshot, caps, definition.key);
      const value = this.drafts.get(definition.key) ?? facts.configured;
      row.querySelectorAll<HTMLInputElement | HTMLSelectElement>("input,select").forEach(input => {
        input.disabled = locked || !facts.supported || facts.locked;
        if (document.activeElement === input || value === undefined) return;
        if (input instanceof HTMLInputElement && input.type === "checkbox") input.checked = Array.isArray(value) && value.includes(input.value);
        else input.value = definition.kind === "capacity" ? String(value) : JSON.stringify(value);
      });
      row.querySelector<HTMLButtonElement>("[data-apply]")!.disabled = locked || !facts.supported || facts.locked;
      row.querySelector(".setting-values")!.textContent = `Configured: ${displayValue(facts.configured)}  ·  Applied: ${displayValue(facts.applied)}  ·  Saved: ${displayValue(facts.saved)}${definition.restart ? `  ·  Startup: ${displayValue(facts.startup)}` : ""}`;
      const draft = this.drafts.has(definition.key) && JSON.stringify(value) !== JSON.stringify(facts.configured);
      row.querySelector(".setting-flags")!.textContent = [!facts.supported ? "Not supported" : "", facts.locked ? "Locked by receiver" : "", facts.pendingRestart ? "Restart pending" : "", facts.unsaved ? "Not saved" : "", facts.unapplied ? "Not applied" : "", draft ? "Edited, not sent" : ""].filter(Boolean).join(" · ");
    }
    const persist = this.root.querySelector<HTMLInputElement>("[data-console-persist]")!;
    persist.disabled = locked || object(caps?.presentationSettings)?.supportsPersistence !== true;
    if (object(caps?.presentationSettings)?.supportsPersistence !== true) persist.checked = false;
    this.root.querySelector(".storage-status")!.textContent = `Storage: ${displayValue(settings?.storageState)}  ·  Revision: ${displayValue(settings?.storeRevision)}${Array.isArray(settings?.applicationIssues) && settings.applicationIssues.length ? `  ·  Issues: ${displayValue(settings.applicationIssues)}` : ""}`;
    const choices = unified.targets(), primary = object(object(object(snapshot?.presentation)?.meeting)?.primary);
    this.root.querySelector(".source-count")!.textContent = String(choices.length);
    const methods = Array.isArray(caps?.methods) ? caps.methods : [];
    this.root.querySelector(".source-cards")!.innerHTML = choices.length ? choices.map(choice => {
      const session = object(choice.target.session), same = (value: JsonValue) => { const s = object(value); return !!s && !!session && s.id === session.id && s.generation === session.generation; };
      const isPrimary = !!primary && same(primary);
      const enabled = object(snapshot?.audioPolicy)?.enabledSessions;
      const audioOn = Array.isArray(enabled) && enabled.some(same);
      const button = (action: string, text: string, method: string, extra = "") => `<button class="secondary-action ${action === "stop" ? "danger-action" : ""}" data-source-action="${action}" data-target="${escape(choice.key)}" ${locked || !methods.includes(method) ? "disabled" : ""} ${extra}>${text}</button>`;
      return `<article class="source-card"><strong>${escape(choice.label)}</strong><span>${isPrimary ? "Primary sharing" : "Connected source"}</span><div>${button(isPrimary ? "split" : "focus", isPrimary ? "Back to split" : "Make primary", "cast.setPresentationFocus")}${button("audio", audioOn ? "Mute" : "Enable audio", "cast.setSessionAudioEnabled", `data-enabled="${!audioOn}"`)}${button("stop", this.confirmStop === choice.key ? "Confirm stop" : "Stop…", "cast.stopPresentation")}${this.confirmStop === choice.key ? '<button data-cancel-stop>Cancel</button>' : ""}</div></article>`;
    }).join("") : `<div class="console-empty">${fresh ? "Waiting for a sharing source. The receiver stays ready in the background." : "Source state is not fresh yet."}</div>`;
    const details = object(operation?.settingsResult), previousRuntime = caps && unified.lastCommand && unified.lastCommand.runtimeInstanceId !== caps.runtimeInstanceId;
    const result = previousRuntime && (!operation || operation.state === "queued") ? "Original result belongs to a previous receiver runtime and is unknown. No write was replayed." : operation ? [displayValue(operation.state), details ? settingDefinitions.find(d => d.key === details.field)?.label : "", details ? `Save: ${displayValue(details.persistenceStatus)} · Apply: ${displayValue(details.applicationStatus)}` : ""].filter(Boolean).join(" · ") : this.busyCommand ? this.polling > 8 ? "Outcome is unknown. Query the original result; no write was replayed." : "Waiting for the original command result…" : "No command sent.";
    this.root.querySelector(".console-operation")!.innerHTML = `${escape(result)}${unified.lastCommand ? `<button class="secondary-action" data-query ${connected ? "" : "disabled"}>Query original result</button>` : ""}${this.busyCommand && (this.polling > 8 || !connected) ? '<button class="secondary-action" data-dismiss-command>Dismiss pending result</button>' : ""}`;
  }
}
