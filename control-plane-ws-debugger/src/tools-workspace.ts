import { Channel, invoke, isTauri } from "@tauri-apps/api/core";
import { ReleaseCatalog, releaseCatalogMarkup } from "./release-catalog";
import "./tools-workspace.css";

const actions = {
  inspect: "Checking local receiver",
  pickReceiver: "Choosing receiver",
  pickDownload: "Choosing download folder",
  openReceiver: "Opening receiver folder",
  openDownload: "Opening download folder",
  queryVersions: "Querying Mosapi",
  downloadTools: "Downloading script tools",
  downloadNearCastTools: "Downloading NearCast Tools",
  downloadMsi: "Downloading installer",
  install: "Installing receiver",
  installAndRun: "Installing and starting receiver",
  saveOptions: "Saving tool options",
  planLaunch: "Checking launch options",
  run: "Starting receiver",
  stop: "Stopping receiver",
  feedbackArchive: "Creating diagnostic ZIP",
  feedbackUpload: "Uploading diagnostics to Mosapi",
  gstRegistry: "Checking GStreamer plugin registration",
  gstCodecs: "Testing codec pipelines",
  gstD3d11: "Checking D3D11",
  gstRepair: "Backing up GStreamer registry cache",
} as const;

type Action = keyof typeof actions;
type Data = Record<string, unknown>;
type Reply = { ok: boolean; data?: Data; output?: string; error?: string };
type Progress = { type: string; message?: string; receivedBytes?: number; totalBytes?: number; percent?: number };
type Request = { action: Action; target: string; directory: string; version: string; channel: string; updateId: string; listLimit: number;
  force: boolean; useSystemProxy: boolean; email: string; message: string; keepArchive: boolean; extra: string;
  overrideControlEndpoint: boolean; options: Data };
type View = "tools" | "diagnostics";
type ToolPanel = {
  root: HTMLElement;
  fields: HTMLFieldSetElement;
  confirm: HTMLElement;
  result: HTMLElement;
  status: HTMLElement;
  progress: HTMLProgressElement;
  output: HTMLElement;
};
const msiActions = ["downloadMsi", "install", "installAndRun"] as const;
const downloadStages: Record<string, string> = {
  "download-start": "Downloading MSI…",
  "download-progress": "Downloading MSI…",
  "download-complete": "Checking MSI SHA256…",
  "download-reused": "Checking cached MSI SHA256…",
};

const confirmation: Partial<Record<Action, string>> = {
  stop: "Stop all local NearHub Cast processes? Active casts will end.",
  gstRepair: "Back up and clear the GStreamer registry cache? Stop the receiver before repairing the cache.",
  feedbackUpload: "Send diagnostic logs, saved receiver settings when available, and this feedback to Mosapi?",
};

const text = (value: unknown): string => typeof value === "string" ? value : "";
const record = (value: unknown): Data => value && typeof value === "object" && !Array.isArray(value) ? value as Data : {};
const receiverProtocolNames: Record<string, string> = { hid: "HID", airplay: "AirPlay", webcast: "WebCast" };
const startupWindowNames: Record<string, string> = { fullscreen: "Fullscreen", windowed: "Windowed" };
const startupStorageMessages: Record<string, string> = {
  absent: "The receiver will use its defaults.",
  invalid: "The saved configuration could not be loaded. The receiver will use its defaults.",
  unavailable: "The saved configuration could not be read. The receiver will use its defaults.",
};
const button = (action: Action, label: string, primary = false) =>
  `<button type="button" class="${primary ? "primary-action" : "secondary-action"}" data-tool-action="${action}">${label}</button>`;

function pathField(view: View, field: "target" | "directory", label: string): string {
  const id = `${view}-${field}`;
  const action = field === "target" ? "pickReceiver" : "pickDownload";
  return `<div class="tools-path">
    <label for="${id}">${label}</label>
    <div class="tools-input-row"><input id="${id}" data-tool-input="${field}" spellcheck="false">
    ${button(action, "Browse")}</div>
  </div>`;
}

function toolsMarkup(): string {
  const localReceiver = `
      <section class="panel tools-card local-receiver-card" aria-labelledby="toolsReceiverHeading">
        <header><h2 id="toolsReceiverHeading">Local receiver</h2>${button("inspect", "Refresh status")}</header>
        <dl class="tools-receiver-facts">
          <div><dt>Installed</dt><dd data-tools-installed>Checking…</dd></div>
          <div><dt>Running</dt><dd data-tools-running>Checking…</dd></div>
        </dl>
        ${pathField("tools", "target", "Receiver executable or installation folder")}
        <div class="tools-actions local-receiver-actions">
          ${button("run", "Start receiver", true)}${button("stop", "Stop receiver")}${button("openReceiver", "Open folder")}
          <button type="button" class="secondary-action" data-tools-receiver-settings>Receiver settings</button>
        </div>
        <details class="tools-launch">
          <summary>Launch options</summary>
          <section class="tools-saved-startup" data-launch-configuration hidden aria-label="Saved startup preferences">
            <h3>Saved startup preferences</h3>
            <p class="source-note" data-launch-configuration-status role="status"></p>
            <dl class="tools-receiver-facts" data-launch-configuration-values>
              <div><dt>Source capacity</dt><dd data-saved-startup="capacity"></dd></div>
              <div><dt>Enabled receivers</dt><dd data-saved-startup="protocols"></dd></div>
              <div><dt>WS endpoint</dt><dd data-saved-startup="endpoint"></dd></div>
              <div><dt>Window on startup</dt><dd data-saved-startup="window"></dd></div>
              <div><dt>AirPlay name</dt><dd data-saved-startup="airplayName"></dd></div>
              <div><dt>AirPlay authentication</dt><dd data-saved-startup="airplayAuth"></dd></div>
            </dl>
            <p class="source-note tools-settings-path" data-launch-settings-file></p>
          </section>
          <div class="tools-form">
            <label>Profile<select data-option="Profile"><option value="unified">Unified</option><option value="legacy">Legacy</option></select></label>
            <label class="tools-wide">Extra arguments for this run<input data-tool-input="extra" maxlength="3072" spellcheck="false" placeholder="--internal-debug"></label>
          </div>
          <div class="tools-saved-endpoint" data-launch-saved-endpoint hidden>
            <p class="source-note">Uses the WS endpoint saved under Receiver settings.</p>
            <label class="tools-check"><input type="checkbox" data-tool-input="overrideControlEndpoint"> Override WS settings for this launch</label>
          </div>
          <div class="tools-form tools-launch-endpoint" data-launch-endpoint-fields>
            <label>WS debugger port<input type="number" min="1" max="65535" data-option="ControlPort" value="7020"></label>
            <label class="tools-check"><input type="checkbox" data-option="LanControl"> Listen on local network</label>
          </div>
          <details data-launch-presets>
            <summary>Presets for older receivers</summary>
            <p class="source-note">For current receivers, save capacity, protocols, and other preferences under Receiver settings.</p>
            <div class="tools-form">
              <label>Protocols<select data-option="Protocols">
                <option value="hid,airplay">HID + AirPlay</option><option value="hid,airplay,webcast">HID + AirPlay + WebCast</option>
                <option value="airplay,webcast">AirPlay + WebCast</option><option value="hid,webcast">HID + WebCast</option>
                <option value="webcast">WebCast</option><option value="airplay">AirPlay</option><option value="hid">HID</option><option value="none">None</option>
              </select></label>
              <label>Capacity<select data-option="Capacity" data-number><option>1</option><option>2</option><option>4</option><option>9</option><option>16</option></select></label>
              <label>Content adaptation<select data-option="Layout"><option value="auto-fit-content">Auto-fit</option><option value="fixed-ratio">Fixed ratio</option></select></label>
              <label>Audio selection<select data-option="AudioControl"><option value="manual">Manual</option><option value="automatic">Automatic</option></select></label>
              <label>Audio mix<select data-option="AudioMix"><option value="exclusive">Exclusive</option><option value="mix">Mix</option></select></label>
              <label>Primary selection<select data-option="PresentationMode"><option value="automatic">Automatic</option><option value="manual">Manual</option></select></label>
              <label>Preview position<select data-option="PresentationSidebar"><option value="right">Right</option><option value="left">Left</option></select></label>
              <label>AirPlay name<input data-option="AirPlayName" maxlength="63" placeholder="Automatic name"></label>
              <label class="tools-check"><input type="checkbox" data-option="RandomAirPlayPassword" checked> Random AirPlay password</label>
              <label class="tools-check"><input type="checkbox" data-option="PresentationAudioFollow" checked> Follow primary audio</label>
              <label class="tools-check"><input type="checkbox" data-option="PresentationFocusOnDoubleClick" checked> Double-click for Focus</label>
              <label class="tools-check"><input type="checkbox" data-option="PresentationSplitOnDoubleClick"> Double-click cycle includes Grid</label>
            </div>
          </details>
          <div class="tools-actions">${button("planLaunch", "Preview arguments")}${button("saveOptions", "Save tool options")}</div>
        </details>
      </section>`;
  return `
    <fieldset class="tools-grid" data-tools-fields aria-label="Local Windows tools">
      <section class="panel tools-card release-card" aria-labelledby="toolsVersionsHeading">
        <header><h2 id="toolsVersionsHeading">Versions &amp; installation</h2>${button("queryVersions", "Query versions", true)}</header>
        ${releaseCatalogMarkup}
        <div class="release-detail-grid">
          <section aria-labelledby="selectedReleaseHeading">
            <h3 id="selectedReleaseHeading">Selected version</h3>
            <label for="tools-version">Version to use</label>
            <div class="tools-input-row">
              <input id="tools-version" data-tool-input="version" spellcheck="false" placeholder="Latest in channel" maxlength="36">
              <button type="button" class="secondary-action" data-release-latest>Use latest</button>
            </div>
            <div class="release-details" data-release-details></div>
          </section>
          <section aria-labelledby="packageActionsHeading">
            <h3 id="packageActionsHeading">Download &amp; install</h3>
            ${pathField("tools", "directory", "Download folder")}
            <div class="tools-actions">
              <label class="tools-check"><input type="checkbox" data-tool-input="force"> Replace mismatched downloads</label>
            </div>
            <div class="tools-actions">${button("downloadTools", "Download script tools")}${button("downloadNearCastTools", "Download NearCast Tools")}${button("downloadMsi", "Download MSI")}${button("openDownload", "Open download folder")}</div>
            <div class="tools-actions">${button("install", "Install MSI")}${button("installAndRun", "Install and start", true)}</div>
          </section>
        </div>
      </section>
      ${localReceiver}
    </fieldset>`;
}

function diagnosticsMarkup(): string {
  return `
    <fieldset class="tools-grid diagnostics-grid" data-tools-fields aria-label="Local Windows diagnostics">
      <div class="panel tools-card diagnostic-paths tools-wide">
        ${pathField("diagnostics", "target", "Receiver executable or installation folder")}
        ${pathField("diagnostics", "directory", "Diagnostic ZIP folder")}
      </div>
      <section class="panel tools-card" aria-labelledby="gstreamerHeading">
        <h2 id="gstreamerHeading">GStreamer</h2>
        <div class="diagnostic-checks">
          ${button("gstRegistry", "Check plugin registration")}${button("gstCodecs", "Test H.264 / H.265")}
          ${button("gstD3d11", "Inspect D3D11")}
        </div>
        <div class="diagnostic-maintenance">
          <h3>Plugin cache</h3>
          ${button("gstRepair", "Repair plugin cache")}
        </div>
      </section>
      <section class="panel tools-card" aria-labelledby="logBundleHeading">
        <h2 id="logBundleHeading">Log bundle</h2>
        <p class="source-note">Includes receiver logs and saved settings when available.</p>
        <label>Email<input type="email" data-tool-input="email" value="developer@auditoryworks.tech" maxlength="254"></label>
        <label>Message<textarea data-tool-input="message" rows="3" maxlength="4000">NearHub Cast diagnostic log upload.</textarea></label>
        <label class="tools-check"><input type="checkbox" data-tool-input="keepArchive"> Keep ZIP after upload</label>
        <div class="tools-actions feedback-actions">${button("feedbackArchive", "Save diagnostic ZIP")}${button("feedbackUpload", "Upload feedback", true)}</div>
      </section>
    </fieldset>`;
}

function markup(view: View): string {
  return `<div class="tools-content">
    <p data-tools-desktop-note class="source-note" hidden>Open the Windows desktop app to manage this computer.</p>
    <div class="tools-feedback" data-tools-confirm hidden role="group" aria-label="Confirm tool action">
      <span data-tools-confirm-text></span>
      <button type="button" class="secondary-action" data-tools-cancel>Cancel</button>
      <button type="button" class="primary-action" data-tools-accept>Confirm</button>
    </div>
    <section class="panel tools-card tools-results" aria-label="Tool result" data-tools-result hidden>
      <p data-tools-status role="status"></p>
      <progress data-tools-progress aria-label="Operation progress" hidden></progress>
      <details data-tools-output hidden><summary>Operation details</summary><pre tabindex="0"></pre></details>
    </section>
    ${view === "tools" ? toolsMarkup() : diagnosticsMarkup()}
  </div>`;
}

export class ToolsWorkspace {
  private readonly desktop = isTauri();
  private busy = false;
  private initialized = false;
  private optionsLoaded = false;
  private local: Data = {};
  private pending?: { request: Request; view: View; trigger: HTMLButtonElement };
  private readonly panels: Record<View, ToolPanel>;
  private readonly catalog: ReleaseCatalog;

  constructor(tools: HTMLElement, diagnostics: HTMLElement, showReceiverSettings: () => void) {
    this.panels = { tools: this.createPanel(tools, "tools"), diagnostics: this.createPanel(diagnostics, "diagnostics") };
    this.catalog = new ReleaseCatalog(tools, () => this.updateFields());
    tools.querySelector<HTMLButtonElement>("[data-tools-receiver-settings]")!.addEventListener("click", showReceiverSettings);
    tools.querySelector("[data-option='Profile']")!.addEventListener("change", () => this.updateLaunchEndpoint());
    this.input("overrideControlEndpoint").addEventListener("change", () => this.updateLaunchEndpoint());
    for (const view of ["tools", "diagnostics"] as const) {
      this.input("target", view).addEventListener("input", event => {
        this.setPath("target", (event.currentTarget as HTMLInputElement).value);
        tools.querySelector("[data-tools-installed]")!.textContent = "Refresh to check";
        this.local = {};
        this.input("overrideControlEndpoint").checked = false;
        this.updateLaunchEndpoint();
        this.catalog.clearInstalled();
      });
      this.input("directory", view).addEventListener("input", event => {
        this.setPath("directory", (event.currentTarget as HTMLInputElement).value);
        this.catalog.refreshFiles();
      });
    }
    this.updateFields();
  }

  activate(view: string): void {
    if (this.pending && view !== this.pending.view) this.clearConfirmation();
    if (view !== "tools" && view !== "diagnostics") return;
    if (this.desktop && !this.busy && (view === "tools" || !this.initialized)) {
      this.initialized = true;
      this.start("inspect", view);
    }
  }

  private createPanel(root: HTMLElement, view: View): ToolPanel {
    root.innerHTML = markup(view);
    root.querySelector<HTMLElement>("[data-tools-desktop-note]")!.hidden = this.desktop;
    root.querySelectorAll<HTMLButtonElement>("[data-tool-action]").forEach(element =>
      element.addEventListener("click", () => this.start(element.dataset.toolAction as Action, view, element)));
    root.querySelector<HTMLButtonElement>("[data-tools-cancel]")!.addEventListener("click", () => this.clearConfirmation()?.trigger.focus());
    root.querySelector<HTMLButtonElement>("[data-tools-accept]")!.addEventListener("click", () => {
      const pending = this.clearConfirmation();
      if (pending) void this.run(pending.request, pending.view);
    });
    return {
      root, fields: root.querySelector("[data-tools-fields]")!, confirm: root.querySelector("[data-tools-confirm]")!,
      result: root.querySelector("[data-tools-result]")!, status: root.querySelector("[data-tools-status]")!,
      progress: root.querySelector("[data-tools-progress]")!, output: root.querySelector("[data-tools-output]")!,
    };
  }

  private input(name: string, view: View = "tools"): HTMLInputElement {
    return this.panels[view].root.querySelector<HTMLInputElement>(`[data-tool-input="${name}"]`)!;
  }

  private setPath(field: "target" | "directory", value: string): void {
    for (const view of ["tools", "diagnostics"] as const) {
      const input = this.input(field, view);
      if (input.value !== value) input.value = value;
    }
  }

  private updateFields(): void {
    for (const panel of Object.values(this.panels)) panel.fields.disabled = !this.desktop || this.busy || !!this.pending;
    this.input("target").disabled = !this.desktop || this.busy || !!this.pending;
    for (const action of [...msiActions, "downloadTools"] as const) {
      const button = this.panels.tools.root.querySelector<HTMLButtonElement>(`[data-tool-action="${action}"]`)!;
      const kind = action === "downloadTools" ? "zip" : "msi";
      button.disabled = this.catalog.ambiguous || this.catalog.missingArtifact(kind);
      button.title = this.catalog.ambiguous ? "Select an exact release from the list." :
        button.disabled ? "This release is missing the package or its SHA256 file." : "";
    }
    const deviceTools = this.panels.tools.root.querySelector<HTMLButtonElement>('[data-tool-action="downloadNearCastTools"]')!;
    deviceTools.disabled = !/^v?\d{1,6}(?:\.\d{1,6}){3}$/i.test(this.catalog.target.version);
    deviceTools.title = deviceTools.disabled ? "Select or enter an exact four-part release version." : "Download and verify the tools from GitHub.";

  }

  private updateLaunchEndpoint(): void {
    const root = this.panels.tools.root;
    const unified = root.querySelector<HTMLSelectElement>('[data-option="Profile"]')!.value === "unified";
    const managed = unified && this.local.receiverOwnsSettings === true;
    const usesSavedEndpoint = managed && this.local.receiverOwnsControlEndpoint === true;
    root.querySelector<HTMLElement>("[data-launch-saved-endpoint]")!.hidden = !usesSavedEndpoint;
    root.querySelector<HTMLElement>("[data-launch-endpoint-fields]")!.hidden =
      usesSavedEndpoint && !this.input("overrideControlEndpoint").checked;
    root.querySelector<HTMLElement>("[data-launch-presets]")!.hidden = managed;
    const saved = root.querySelector<HTMLElement>("[data-launch-configuration]")!;
    saved.hidden = !managed;
    if (!managed) return;

    const launch = record(this.local.launchConfiguration);
    const available = typeof launch.controlPort === "number";
    const storage = text(launch.storageState);
    const status = saved.querySelector<HTMLElement>("[data-launch-configuration-status]")!;
    status.textContent = available
      ? startupStorageMessages[storage] ?? ""
      : text(this.local.launchConfigurationError) || "Connect to read this receiver's settings.";
    status.hidden = !status.textContent;
    saved.querySelector<HTMLElement>("[data-launch-configuration-values]")!.hidden = !available;
    const file = saved.querySelector<HTMLElement>("[data-launch-settings-file]")!;
    file.textContent = text(launch.settingsFile);
    file.hidden = !file.textContent;
    const protocols = Array.isArray(launch.enabledProtocols)
      ? launch.enabledProtocols.map(protocol => receiverProtocolNames[text(protocol)] ?? text(protocol)) : [];
    const values: Record<string, string> = {
      capacity: typeof launch.capacity === "number" ? String(launch.capacity) : "",
      protocols: protocols.join(", ") || "None",
      endpoint: available ? `TCP ${launch.controlPort} · ${launch.controlBindAddress === "0.0.0.0" ? "Local network" : "Local only"}` : "",
      window: startupWindowNames[text(launch.startupWindowMode)] ?? "",
      airplayName: text(launch.airplayName) || "Automatic",
      airplayAuth: launch.airplayAuthentication === "randomPerConnection" ? "Random password" :
        launch.airplayAuthentication === "none" ? "Off" : "",
    };
    saved.querySelectorAll<HTMLElement>("[data-saved-startup]").forEach(item => {
      item.textContent = values[item.dataset.savedStartup!] || "Unavailable";
    });
  }

  private clearConfirmation(): typeof this.pending {
    const pending = this.pending;
    if (!pending) return;
    this.pending = undefined;
    this.panels[pending.view].confirm.hidden = true;
    this.updateFields();
    return pending;
  }

  private start(action: Action, view: View, trigger?: HTMLButtonElement): void {
    if (!this.desktop || this.busy || this.pending) return;
    const options: Data = {};
    this.panels.tools.root.querySelectorAll<HTMLInputElement>("[data-option]").forEach(input => {
      options[input.dataset.option!] = input.type === "checkbox" ? input.checked :
        input.type === "number" || input.hasAttribute("data-number") ? Number(input.value) : input.value;
    });
    const versionTarget = this.catalog.target;
    const request: Request = { action, target: this.input("target").value.trim(), directory: this.input("directory").value.trim(),
      ...versionTarget, channel: action === "queryVersions" ? this.input("channel").value : versionTarget.channel,
      listLimit: Number(this.input("listLimit").value), force: this.input("force").checked, useSystemProxy: this.input("useSystemProxy").checked,
      email: this.input("email", "diagnostics").value.trim(), message: this.input("message", "diagnostics").value,
      keepArchive: this.input("keepArchive", "diagnostics").checked, extra: this.input("extra").value,
      overrideControlEndpoint: this.input("overrideControlEndpoint").checked, options };
    if (action === "queryVersions" && !this.input("listLimit").reportValidity()) return;

    let question = confirmation[action];
    if (action === "install" || action === "installAndRun") {
      const channel = request.channel === "all" ? "all channels" : request.channel;
      const release = request.version ? `${request.version} (${channel})` : `the latest version in ${channel}`;
      const start = action === "installAndRun" ? " and start the receiver" : "";
      question = `Install ${release}${start}? Installation may end active casts. Destination is ${request.target || "the default installation folder"}.`;
    }
    if (question && trigger) {
      this.pending = { request, view, trigger };
      const confirm = this.panels[view].confirm;
      confirm.querySelector("[data-tools-confirm-text]")!.textContent = question;
      confirm.hidden = false;
      this.updateFields();
      confirm.querySelector<HTMLButtonElement>("[data-tools-cancel]")!.focus({ preventScroll: true });
    } else {
      void this.run(request, view);
    }
  }

  private async run(request: Request, view: View): Promise<void> {
    const panel = this.panels[view];
    this.busy = true;
    this.updateFields();
    panel.result.hidden = false;
    panel.status.textContent = `${actions[request.action]}…`;
    panel.status.classList.remove("tools-error");
    panel.output.hidden = true;
    panel.output.removeAttribute("open");
    panel.progress.hidden = false;
    panel.progress.removeAttribute("value");
    try {
      const channel = new Channel<Progress>();
      channel.onmessage = event => {
        const stage = event.type === "download-ready" ?
          (request.action === "downloadMsi" ? "MSI SHA256 verified" : "MSI SHA256 verified. Installing…") : downloadStages[event.type];
        if (event.message || stage) panel.status.textContent = event.message || stage;
        if (typeof event.percent === "number" && event.percent >= 0 && event.percent <= 100) {
          panel.progress.max = 100;
          panel.progress.value = event.percent;
        } else if (event.totalBytes && typeof event.receivedBytes === "number") {
          panel.progress.max = event.totalBytes;
          panel.progress.value = event.receivedBytes;
        } else if (event.type === "download-ready") {
          panel.progress.removeAttribute("value");
        }
      };
      const reply = await invoke<Reply>("run_debugger_tool", { request, progress: channel });
      this.applyResult(reply, request, panel);
    } catch (error) {
      panel.status.textContent = String(error);
      panel.status.classList.add("tools-error");
    } finally {
      this.busy = false;
      panel.progress.hidden = true;
      this.updateFields();
    }
  }

  private applyResult(reply: Reply, request: Request, panel: ToolPanel): void {
    const data = record(reply.data);
    if (text(data.target)) this.setPath("target", text(data.target));
    if (text(data.directory)) {
      this.setPath("directory", text(data.directory));
      this.catalog.refreshFiles();
    }
    if (data.local) this.applyLocal(record(data.local));
    if (Array.isArray(data.versions)) {
      this.catalog.update(data.versions, text(data.catalogDirectory) || this.input("directory").value);
    }
    const result = record(data.result);
    if (request.action === "downloadTools") this.catalog.noteDownload("zip", result, request.directory);
    if (msiActions.some(action => action === request.action)) this.catalog.noteDownload("msi", record(result.installation ?? result), request.directory);
    const details = reply.output || (data.result !== undefined ? JSON.stringify(data.result, null, 2) : "");
    panel.output.querySelector("pre")!.textContent = details;
    panel.output.hidden = !details;
    panel.output.toggleAttribute("open", !!reply.output || request.action === "downloadNearCastTools" || request.action === "feedbackArchive" || request.action.startsWith("gst"));
    panel.status.classList.toggle("tools-error", !reply.ok);
    panel.status.textContent = reply.error || text(data.message) || (reply.ok ? "Operation completed." : "Operation failed.");
    if (request.action === "inspect" && reply.ok) panel.result.hidden = true;
  }

  private applyLocal(local: Data): void {
    const root = this.panels.tools.root;
    this.local = local;
    root.querySelector("[data-tools-installed]")!.textContent = text(local.version) || "Receiver not found";
    const running = Array.isArray(local.running) ? local.running.map(item => {
      const entry = record(item);
      return [text(entry.version) || "Version unavailable", `PID ${entry.pid}`, text(entry.path) || "Path unavailable"].join(" · ");
    }) : [];
    root.querySelector("[data-tools-running]")!.textContent = running.join("\n") || "Stopped";
    this.catalog.updateReceiver(local);
    const options = record(local.options);
    if (!this.optionsLoaded && Object.keys(options).length) {
      this.optionsLoaded = true;
      root.querySelectorAll<HTMLInputElement>("[data-option]").forEach(input => {
        const value = options[input.dataset.option!];
        if (typeof value === "boolean" && input.type === "checkbox") input.checked = value;
        else if (typeof value === "string" || typeof value === "number") input.value = String(value);
      });
    }
    this.updateLaunchEndpoint();
  }
}
