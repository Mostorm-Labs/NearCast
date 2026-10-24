import "./styles.css";
import { ControlConsole } from "./control-console";
import { rememberedEndpoint } from "./control-console-model";
import { getCurrentWindow } from "@tauri-apps/api/window";
import { UnifiedDebugState, WebCastBackendDebugState, settingsDefaults, unifiedStatusParams } from "./unified-control";
import {
  Activity,
  AppWindow,
  AudioLines,
  Bug,
  CircleStop,
  Copy,
  Eraser,
  Eye,
  Gauge,
  ListTree,
  Maximize2,
  MessageSquareText,
  Minus,
  Plug,
  Power,
  RefreshCw,
  Send,
  ShieldAlert,
  Square,
  SquareTerminal,
  Unplug,
  WandSparkles,
  Wifi,
  X
} from "lucide";

type SvgProps = Record<string, string | number | undefined>;
type IconNode = [tag: string, attrs: SvgProps][];

type JsonValue =
  | string
  | number
  | boolean
  | null
  | JsonValue[]
  | { [key: string]: JsonValue };

type JsonObject = { [key: string]: JsonValue };

type ConnectionStatus =
  | "disconnected"
  | "connecting"
  | "connected"
  | "identified"
  | "closing"
  | "error";

type Direction = "in" | "out" | "system";
type LogKind = "hello" | "identify" | "request" | "response" | "event" | "raw" | "error" | "system";
type LogFilter = "all" | "response" | "event" | "error" | "raw";

type AxtpEnvelope = {
  sid: string;
  op: number;
  d?: JsonObject;
};

type RequestTemplate = {
  method: string;
  title: string;
  group: string;
  description: string;
  icon: keyof typeof iconNodes;
  params: JsonObject;
  caution?: string;
};

type LogEntry = {
  id: number;
  at: Date;
  direction: Direction;
  kind: LogKind;
  title: string;
  subtitle?: string;
  payload?: unknown;
  ok?: boolean;
};

const iconNodes = {
  activity: Activity,
  appWindow: AppWindow,
  audio: AudioLines,
  bug: Bug,
  copy: Copy,
  erase: Eraser,
  eye: Eye,
  gauge: Gauge,
  list: ListTree,
  maximize: Maximize2,
  message: MessageSquareText,
  minimize: Minus,
  plug: Plug,
  power: Power,
  refresh: RefreshCw,
  send: Send,
  shield: ShieldAlert,
  square: Square,
  stop: CircleStop,
  terminal: SquareTerminal,
  unplug: Unplug,
  wand: WandSparkles,
  wifi: Wifi,
  x: X
};

const DEFAULT_URL = "ws://127.0.0.1:7020/";
const DEFAULT_EVENT_MASKS = "cast.*";
const MAX_LOGS = 600;
const unified = new UnifiedDebugState();
const webcastBackend = new WebCastBackendDebugState();
let backendAttempts = 0;

export const requestTemplates: RequestTemplate[] = [
  { method: "cast.setPresentationFocus", title: "Make selected target primary", group: "Presentation", icon: "appWindow",
    description: "Exact current target and optimistic meeting revision. Does not reconnect sources.", params: { controlVersion: 1, display: "sidebar" } },
  { method: "cast.setPresentationFocus", title: "Return to Grid layout", group: "Presentation", icon: "appWindow",
    description: "Select the current primary. New arrivals stay in Grid until Presentation is selected.", params: { controlVersion: 1, display: "grid" } },
  { method: "cast.setPresentationFocus", title: "Enter Focus view", group: "Presentation", icon: "appWindow",
    description: "Requires advertised Focus support and the exact current primary. Keeps other sources admitted.", params: { controlVersion: 1, display: "focus" } },
  { method: "cast.setPresentationFocus", title: "Show sidebar previews", group: "Presentation", icon: "appWindow",
    description: "Select the current primary to restore Sidebar from Focus. Explicit view change, independent of gesture preferences.", params: { controlVersion: 1, display: "sidebar" } },
  { method: "cast.setPresentationSettings", title: "Double-click enters Focus", group: "Presentation", icon: "appWindow",
    description: "Independent runtime preference, default on. One field and explicit runtime-only application.", params: { controlVersion: 1, persist: false, patch: { presentationFocusOnDoubleClick: true } } },
  { method: "cast.setPresentationSettings", title: "Double-click cycle includes Grid", group: "Presentation", icon: "appWindow",
    description: "Independent runtime preference, default off. Both on cycle Grid to Sidebar to Focus to Grid.", params: { controlVersion: 1, persist: false, patch: { presentationGridOnDoubleClick: false } } },
  { method: "cast.setPresentationSettings", title: "Select Presentation layout", group: "Presentation", icon: "appWindow",
    description: "Independent layout selection; Grid or Presentation.", params: { controlVersion: 1, persist: false, patch: { layoutMode: "presentation" } } },
  { method: "cast.setPresentationSettings", title: "Set primary selection", group: "Presentation", icon: "appWindow",
    description: "Inside Presentation, Automatic selects new arrivals; Manual retains the selected primary.", params: { controlVersion: 1, persist: false, patch: { presentationMode: "manual" } } },
  { method: "cast.setPresentationSettings", title: "Set preview side", group: "Presentation", icon: "appWindow",
    description: "Left or right with fixed 84/16 geometry.", params: { controlVersion: 1, persist: false, patch: { presentationSidebar: "right" } } },
  { method: "cast.setPresentationSettings", title: "Follow main audio", group: "Presentation", icon: "audio",
    description: "Independent follow switch. Exclusive follows primary; mix uses primary 84% and peers together 16%.", params: { controlVersion: 1, persist: false, patch: { presentationAudioFollow: true } } },
  { method: "cast.getWebCastBackendState", title: "WebCast backend", group: "WebCast", icon: "wifi",
    description: "Atomic cloud/local backend selection, independent listener and peer state. Requires advertised support.", params: { controlVersion: 1 } },
  { method: "cast.getStatus", title: "Status with WebCast backend", group: "WebCast", icon: "wifi",
    description: "Combined state with independent backend barrier; no codes, credentials or media quality claim.",
    params: { controlVersion: 1, include: ["unifiedControl", "presentationSettings", "webcastBackend"] } },

  {
    method: "cast.getControlCapabilities", title: "Control capabilities", group: "Unified P0/P1",
    description: "Read supported control versions, operations, settings and limits.", icon: "shield", params: {}
  },
  {
    method: "cast.getStatus", title: "Combined P0/P1 snapshot", group: "Unified P0/P1",
    description: "One host boundary with control and settings barriers.", icon: "activity",
    params: { controlVersion: 1, include: ["unifiedControl", "presentationSettings"] }
  },
  {
    method: "cast.stopPresentation", title: "Stop selected target", group: "Unified P0/P1",
    description: "Prepare an exact session/slot/binding/lifecycle target.", icon: "stop",
    params: { controlVersion: 1, reason: "debugger" }, caution: "Prepared only; send explicitly."
  },
  {
    method: "cast.setSessionAudioEnabled", title: "Enable selected audio", group: "Unified P0/P1",
    description: "Prepare explicit enable for the selected presentation target.", icon: "audio",
    params: { controlVersion: 1, enabled: true }, caution: "Prepared only; follows receiver audio policy."
  },
  {
    method: "cast.setSessionAudioEnabled", title: "Disable selected audio", group: "Unified P0/P1",
    description: "Prepare explicit disable without stopping video.", icon: "audio",
    params: { controlVersion: 1, enabled: false }, caution: "Prepared only; send explicitly."
  },
  {
    method: "cast.getControlOperation", title: "Query last operation", group: "Unified P0/P1",
    description: "Query the original runtime/client/command identity; never replay it.", icon: "eye", params: { controlVersion: 1 }
  },
  {
    method: "cast.setPresentationSettings", title: "Set content adaptation", group: "Unified settings",
    description: "Independent content adaptation; preserves aspect ratio.", icon: "appWindow",
    params: { controlVersion: 1, persist: false, patch: { contentAdaptation: "auto-fit" } }
  },
  {
    method: "cast.setPresentationSettings", title: "Set audio control", group: "Unified settings",
    description: "One audio-control field; live apply.", icon: "audio",
    params: { controlVersion: 1, persist: false, patch: { audioControlMode: "manual" } }
  },
  {
    method: "cast.setPresentationSettings", title: "Set audio mix", group: "Unified settings",
    description: "One audio-mix field; live apply.", icon: "audio",
    params: { controlVersion: 1, persist: false, patch: { audioMixMode: "mix" } }
  },
  {
    method: "cast.setPresentationSettings", title: "Set capacity", group: "Unified settings",
    description: "Configure next-start capacity. Does not restart the receiver.", icon: "list",
    params: { controlVersion: 1, persist: false, patch: { capacity: 2 } }
  },
  {
    method: "cast.setPresentationSettings", title: "Set enabled protocols", group: "Unified settings",
    description: "Configure next-start AirPlay/WebCast/HID selection.", icon: "wifi",
    params: { controlVersion: 1, persist: false, patch: { enabledProtocols: ["airplay", "webcast"] } }
  },
  {
    method: "cast.setPresentationSettings", title: "Set startup profile", group: "Unified settings",
    description: "Configure the next-start profile. No automatic restart or exit.", icon: "appWindow",
    params: { controlVersion: 1, persist: false, patch: { profileHint: "unified" } }
  },
  {
    method: "cast.getStatus",
    title: "Status snapshot",
    group: "Snapshot",
    description: "Full ControlPlane snapshot for initial load or resync.",
    icon: "activity",
    params: {}
  },
  {
    method: "cast.getSession",
    title: "Session",
    group: "Session",
    description: "Read receiver state and current cast phase.",
    icon: "wifi",
    params: {}
  },
  {
    method: "cast.stopSession",
    title: "Stop session",
    group: "Session",
    description: "Ask NearCast to stop the active cast session.",
    icon: "stop",
    params: { reason: "debugger" },
    caution: "May interrupt an active cast session."
  },
  {
    method: "cast.getAirPlayName",
    title: "AirPlay name",
    group: "AirPlay",
    description: "Read AirPlay display name and publish state.",
    icon: "message",
    params: {}
  },
  {
    method: "cast.setAirPlayName",
    title: "Set AirPlay name",
    group: "AirPlay",
    description: "Rename the published AirPlay receiver.",
    icon: "wand",
    params: { displayName: "nearcast-debug" },
    caution: "May trigger AirPlay republish."
  },
  {
    method: "cast.getAudio",
    title: "Audio",
    group: "Audio",
    description: "Read audio enable, mute, and effective playback state.",
    icon: "audio",
    params: {}
  },
  {
    method: "cast.setAudio",
    title: "Enable audio",
    group: "Audio",
    description: "Probe the currently unsupported audio enable setter.",
    icon: "audio",
    params: { enabled: true },
    caution: "Expected to return NotSupported until runtime audio enable control is wired."
  },
  {
    method: "cast.setMuted",
    title: "Mute",
    group: "Audio",
    description: "Probe the currently unsupported mute setter.",
    icon: "audio",
    params: { muted: true },
    caution: "Expected to return NotSupported until runtime mute control is wired."
  },
  {
    method: "cast.setAudioDelay",
    title: "Set audio delay",
    group: "Audio",
    description: "Set HID receiver audio delay in milliseconds.",
    icon: "audio",
    params: { audioDelayMs: 250 },
    caution: "Changes audio timing for the current HID session."
  },
  {
    method: "cast.getPinCodeConfig",
    title: "PIN config",
    group: "PIN",
    description: "Read PIN policy; include sensitive fields when allowed.",
    icon: "shield",
    params: { includeSensitive: true }
  },
  {
    method: "cast.setPinCodeConfig",
    title: "Enable PIN",
    group: "PIN",
    description: "Probe the currently unsupported PIN policy setter.",
    icon: "shield",
    params: { enabled: true },
    caution: "Expected to return NotSupported until AirPlay PIN policy control is wired."
  },
  {
    method: "cast.setPinCode",
    title: "Set PIN",
    group: "PIN",
    description: "Probe the currently unsupported concrete PIN setter.",
    icon: "shield",
    params: { pinCode: "1234" },
    caution: "Expected to return NotSupported; contains sensitive debug input."
  },
  {
    method: "cast.getWindowState",
    title: "Window state",
    group: "Window",
    description: "Read receiver window visibility, mode, and flags.",
    icon: "maximize",
    params: {}
  },
  {
    method: "cast.setWindowState",
    title: "Raise current window",
    group: "Window",
    description: "Ask the active receiver window to raise once, regardless of source.",
    icon: "maximize",
    params: { alwaysOnTop: true },
    caution: "One-shot global raise request; it does not enable persistent always-on-top."
  },
  {
    method: "cast.getBackendStatus",
    title: "HID backend",
    group: "Backend",
    description: "Read HID backend state.",
    icon: "plug",
    params: { source: "hid" }
  },
  {
    method: "cast.getBackendStatus",
    title: "AirPlay backend",
    group: "Backend",
    description: "Read AirPlay backend state.",
    icon: "plug",
    params: { source: "airplay" }
  },
  {
    method: "cast.restartBackend",
    title: "Restart backend",
    group: "Backend",
    description: "Probe the currently unsupported backend restart setter.",
    icon: "refresh",
    params: { source: "airplay" },
    caution: "Expected to return NotSupported until backend restart control is wired."
  },
  {
    method: "cast.getFlowControlState",
    title: "HID flow",
    group: "Flow",
    description: "Read HID render cap, queue, and low-latency policy state.",
    icon: "gauge",
    params: { source: "hid" }
  },
  {
    method: "cast.getFlowControlState",
    title: "AirPlay flow",
    group: "Flow",
    description: "Read AirPlay flow snapshot.",
    icon: "gauge",
    params: { source: "airplay" },
    caution: "Snapshot only; AirPlay flow policy setters are not supported."
  },
  {
    method: "cast.setRenderFps",
    title: "Set FPS cap",
    group: "Flow",
    description: "Set HID present FPS cap; 0 means uncapped.",
    icon: "gauge",
    params: { source: "hid", fps: 10 }
  },
  {
    method: "cast.setVideoStreamParams",
    title: "Set encoder FPS",
    group: "Flow",
    description: "Reconfigure the HID encoder frame rate; audio and video streams are reopened together.",
    icon: "gauge",
    params: { frameRate: 10 },
    caution: "Closes and reopens the active HID audio/video streams; use only when a short media interruption is acceptable."
  },
  {
    method: "cast.setVideoStreamParams",
    title: "Reset encoder FPS",
    group: "Flow",
    description: "Restore the HID encoder frame rate to the source/profile default.",
    icon: "refresh",
    params: { resetFields: ["frameRate"] },
    caution: "Closes and reopens the active HID audio/video streams."
  },
  {
    method: "cast.setFlowPolicy",
    title: "Realtime policy",
    group: "Flow",
    description: "Apply HID realtime flow-control policy knobs.",
    icon: "gauge",
    params: {
      source: "hid",
      mode: "realtime",
      targetRenderFps: 0,
      videoQueueLimitFrames: 16,
      maxQueueLatencyMs: 500,
      catchUpRecoveryBufferMs: 20
    }
  }
];

const app = document.querySelector<HTMLDivElement>("#app");

if (!app) {
  throw new Error("App mount element not found");
}

app.innerHTML = `
  <main class="app-shell">
    <section class="debug-window">
      <header class="window-titlebar" id="windowTitlebar">
        <div class="window-brand">
          ${iconMarkup("appWindow")}
          <span>NearCast ControlPlane WS Debugger</span>
        </div>
        <div class="window-controls" aria-label="Window controls">
          <button class="window-control" id="minimizeWindowButton" title="Minimize" aria-label="Minimize">
            ${iconMarkup("minimize")}
          </button>
          <button class="window-control" id="maximizeWindowButton" title="Maximize" aria-label="Maximize">
            ${iconMarkup("square")}
          </button>
          <button class="window-control close" id="closeWindowButton" title="Close" aria-label="Close">
            ${iconMarkup("x")}
          </button>
        </div>
      </header>
      <section class="topbar">
        <div>
          <div class="eyebrow">NearCast ControlPlane</div>
          <h1>WebSocket Debugger</h1>
        </div>
        <div class="connection-summary">
          <span class="status-dot" id="statusDot"></span>
          <div>
            <strong id="statusText">Disconnected</strong>
            <span id="statusDetail">AXTP JSON profile, not JSON-RPC</span>
          </div>
        </div>
      </section>

      <section class="connect-strip" aria-label="Connection controls">
        <label class="field url-field">
          <span>Endpoint</span>
          <input id="endpointInput" list="recentEndpoints" spellcheck="false" value="${DEFAULT_URL}" placeholder="ws://receiver-ip:7020/" />
          <datalist id="recentEndpoints"></datalist>
        </label>
        <label class="field event-mask-field">
          <span>Event masks</span>
          <input id="eventMasksInput" spellcheck="false" value="${DEFAULT_EVENT_MASKS}" />
        </label>
        <label class="field seed-field">
          <span>Seed</span>
          <input id="seedInput" type="number" min="0" step="1" value="1" />
        </label>
        <button class="primary-action" id="connectButton" title="Open WebSocket connection">
          ${iconMarkup("plug")}
          <span>Connect</span>
        </button>
        <button class="icon-button" id="disconnectButton" title="Close WebSocket connection" disabled>
          ${iconMarkup("unplug")}
        </button>
      </section>

      <section id="operatorConsole" class="operator-console" aria-label="Receiver control console"></section>
      <details class="advanced-workspace"><summary>Advanced protocol inspector · templates, JSON &amp; event logs</summary>
      <section class="dashboard">
        <aside class="panel command-panel">
          <div class="panel-header">
            <div>
              <h2>Requests</h2>
              <p>AXTP op 7 templates from the ControlPlane protocol.</p>
            </div>
            <button class="icon-button" id="sendEditedButton" title="Send edited request" disabled>
              ${iconMarkup("send")}
            </button>
          </div>
          <div class="command-scroll">
          <section class="unified-controls" aria-label="Unified control">
            <div class="unified-toolbar">
              <strong>P0 / P1</strong>
              <button class="icon-button" id="refreshUnifiedButton" title="Refresh capabilities and atomic state" disabled>${iconMarkup("refresh")}</button>
              <button class="icon-button" id="queryOperationButton" title="Query original command outcome" disabled>${iconMarkup("eye")}</button>
            </div>
            <p id="webcastBackendStatus">WebCast backend: awaiting capabilities.</p>
            <p id="unifiedStatus">Connect to read Unified capabilities.</p>
            <label class="field"><span>Exact presentation target</span><select id="targetSelect" disabled><option value="">No fresh target</option></select></label>
            <label class="field"><span>Setting field</span><select id="settingFieldSelect">
              <option>layoutMode</option><option>audioControlMode</option><option>audioMixMode</option>
              <option>capacity</option><option>enabledProtocols</option><option>profileHint</option>
              <option>contentAdaptation</option><option>presentationMode</option><option>presentationSidebar</option><option>presentationAudioFollow</option><option>presentationFocusOnDoubleClick</option><option>presentationGridOnDoubleClick</option>
            </select></label>
            <label class="field"><span>Setting value (JSON)</span><input id="settingValueInput" spellcheck="false" value='"auto-fit"' /></label>
            <label class="persist-field"><input id="persistSettingInput" type="checkbox" /> Persist this field</label>
            <button class="secondary-action" id="prepareSettingButton" disabled>Prepare setting request</button>
            <small>Mutations require Send. Capacity / protocols / profile apply after an explicit restart.</small>
          </section>
          <div class="request-editor">
            <label class="field">
              <span>Method</span>
              <input id="methodInput" spellcheck="false" value="cast.getStatus" />
            </label>
            <label class="field json-field">
              <span>Params</span>
              <textarea id="paramsInput" spellcheck="false">{}</textarea>
            </label>
          </div>
          <div class="template-groups" id="templateGroups"></div>
          </div>
        </aside>

        <section class="panel telemetry-panel">
          <div class="panel-header">
            <div>
              <h2>Telemetry</h2>
              <p>Hello, identified, responses, and feature-specific events.</p>
            </div>
            <div class="toolbar">
              <button class="icon-button" id="copyLogsButton" title="Copy visible logs">
                ${iconMarkup("copy")}
              </button>
              <button class="icon-button" id="clearLogsButton" title="Clear logs">
                ${iconMarkup("erase")}
              </button>
            </div>
          </div>
          <div class="metrics">
            <div class="metric">
              <span>Requests</span>
              <strong id="requestMetric">0</strong>
            </div>
            <div class="metric">
              <span>Events</span>
              <strong id="eventMetric">0</strong>
            </div>
            <div class="metric">
              <span>Failures</span>
              <strong id="failureMetric">0</strong>
            </div>
          </div>
          <div class="filter-row" role="tablist" aria-label="Log filters">
            ${filterButtonMarkup("all", "All", true)}
            ${filterButtonMarkup("response", "Responses")}
            ${filterButtonMarkup("event", "Events")}
            ${filterButtonMarkup("error", "Errors")}
            ${filterButtonMarkup("raw", "Raw")}
          </div>
          <div class="log-list" id="logList" aria-live="polite"></div>
        </section>

        <aside class="panel inspector-panel">
          <div class="panel-header">
            <div>
              <h2>Inspector</h2>
              <p>Last selected message and raw AXTP sender.</p>
            </div>
            <button class="icon-button" id="copySelectedButton" title="Copy selected payload" disabled>
              ${iconMarkup("copy")}
            </button>
          </div>
          <details class="unified-state"><summary>Atomic state, settings &amp; operation</summary><pre id="unifiedStateView">No snapshot.</pre></details>
          <div class="selected-view" id="selectedView">
            <div class="empty-state">
              ${iconMarkup("eye")}
              <span>Select a log row to inspect JSON.</span>
            </div>
          </div>
          <div class="raw-sender">
            <div class="section-label">Raw frame</div>
            <textarea id="rawInput" spellcheck="false"></textarea>
            <button class="secondary-action" id="sendRawButton" disabled>
              ${iconMarkup("terminal")}
              <span>Send Raw JSON</span>
            </button>
          </div>
        </aside>
      </section></details>
    </section>
  </main>
`;

const endpointInput = requireElement<HTMLInputElement>("endpointInput");
const windowTitlebar = requireElement<HTMLElement>("windowTitlebar");
const minimizeWindowButton = requireElement<HTMLButtonElement>("minimizeWindowButton");
const maximizeWindowButton = requireElement<HTMLButtonElement>("maximizeWindowButton");
const closeWindowButton = requireElement<HTMLButtonElement>("closeWindowButton");
const eventMasksInput = requireElement<HTMLInputElement>("eventMasksInput");
const seedInput = requireElement<HTMLInputElement>("seedInput");
const connectButton = requireElement<HTMLButtonElement>("connectButton");
const disconnectButton = requireElement<HTMLButtonElement>("disconnectButton");
const statusDot = requireElement<HTMLSpanElement>("statusDot");
const statusText = requireElement<HTMLElement>("statusText");
const statusDetail = requireElement<HTMLElement>("statusDetail");
const methodInput = requireElement<HTMLInputElement>("methodInput");
const paramsInput = requireElement<HTMLTextAreaElement>("paramsInput");
const sendEditedButton = requireElement<HTMLButtonElement>("sendEditedButton");
const templateGroups = requireElement<HTMLDivElement>("templateGroups");
const logList = requireElement<HTMLDivElement>("logList");
const requestMetric = requireElement<HTMLElement>("requestMetric");
const eventMetric = requireElement<HTMLElement>("eventMetric");
const failureMetric = requireElement<HTMLElement>("failureMetric");
const clearLogsButton = requireElement<HTMLButtonElement>("clearLogsButton");
const copyLogsButton = requireElement<HTMLButtonElement>("copyLogsButton");
const copySelectedButton = requireElement<HTMLButtonElement>("copySelectedButton");
const selectedView = requireElement<HTMLDivElement>("selectedView");
const rawInput = requireElement<HTMLTextAreaElement>("rawInput");
const sendRawButton = requireElement<HTMLButtonElement>("sendRawButton");
const targetSelect = requireElement<HTMLSelectElement>("targetSelect");
const settingFieldSelect = requireElement<HTMLSelectElement>("settingFieldSelect");
const settingValueInput = requireElement<HTMLInputElement>("settingValueInput");
const persistSettingInput = requireElement<HTMLInputElement>("persistSettingInput");
const prepareSettingButton = requireElement<HTMLButtonElement>("prepareSettingButton");
const refreshUnifiedButton = requireElement<HTMLButtonElement>("refreshUnifiedButton");
const queryOperationButton = requireElement<HTMLButtonElement>("queryOperationButton");
const unifiedStatus = requireElement<HTMLElement>("unifiedStatus");
const unifiedStateView = requireElement<HTMLElement>("unifiedStateView");
const operatorConsole = new ControlConsole(requireElement<HTMLElement>("operatorConsole"));
try {
  const saved = rememberedEndpoint(localStorage.getItem("nearcast.receiverEndpoint") ?? "");
  if (saved) { endpointInput.value = saved; requireElement<HTMLDataListElement>("recentEndpoints").append(new Option(saved, saved)); }
} catch { /* Storage can be unavailable; connection remains usable. */ }

let socket: WebSocket | null = null;
let status: ConnectionStatus = "disconnected";
let sid = "";
let requestId = 1000;
let logId = 0;
let selectedLogId: number | null = null;
let activeFilter: LogFilter = "all";
let logs: LogEntry[] = [];
const pendingRequests = new Map<number, { method: string; params: JsonObject; timeout: ReturnType<typeof setTimeout> }>();
let snapshotRequestId: number | undefined;
let syncAttempts = 0;
let unifiedMessage = "Connect to read Unified capabilities.";
let counts = {
  requests: 0,
  events: 0,
  failures: 0
};

renderTemplates();
setEditor(requestTemplates.find(template => template.method === "cast.getControlCapabilities")!);
rawInput.value = prettyJson({
  sid: "",
  op: 2,
  d: {
    randomSeed: 1,
    eventMasks: DEFAULT_EVENT_MASKS
  }
});
setStatus("disconnected", "Ready to connect");
wireWindowControls();
wireEvents();
renderUnified();

function wireWindowControls(): void {
  if (!isTauriRuntime()) {
    document.documentElement.classList.add("browser-preview");
    return;
  }

  const currentWindow = getCurrentWindow();

  windowTitlebar.addEventListener("pointerdown", (event) => {
    if (event.button !== 0 || (event.target as HTMLElement).closest("button")) {
      return;
    }

    void currentWindow.startDragging();
  });

  windowTitlebar.addEventListener("dblclick", (event) => {
    if ((event.target as HTMLElement).closest("button")) {
      return;
    }

    void currentWindow.toggleMaximize();
  });

  minimizeWindowButton.addEventListener("click", () => {
    void currentWindow.minimize();
  });

  maximizeWindowButton.addEventListener("click", () => {
    void currentWindow.toggleMaximize();
  });

  closeWindowButton.addEventListener("click", () => {
    void currentWindow.close();
  });
}

function isTauriRuntime(): boolean {
  return "__TAURI_INTERNALS__" in window;
}

function wireEvents(): void {
  connectButton.addEventListener("click", connect);
  disconnectButton.addEventListener("click", disconnect);
  sendEditedButton.addEventListener("click", () => sendEditedRequest());
  sendRawButton.addEventListener("click", sendRawFrame);
  clearLogsButton.addEventListener("click", clearLogs);
  copyLogsButton.addEventListener("click", copyVisibleLogs);
  copySelectedButton.addEventListener("click", copySelectedPayload);
  refreshUnifiedButton.addEventListener("click", () => { syncAttempts = 0; backendAttempts = 0; requestCapabilities(); });
  queryOperationButton.addEventListener("click", () => {
    try { sendRequest("cast.getControlOperation", unified.prepare("cast.getControlOperation", {})); }
    catch (error) { addErrorLog("Cannot query operation", error); }
  });
  settingFieldSelect.addEventListener("change", () => {
    const field = settingFieldSelect.value;
    const configured = objectField(objectField(unified.snapshot, "presentationSettings"), "configured");
    settingValueInput.value = prettyJson(configured?.[field] ?? settingsDefaults[field]);
  });
  prepareSettingButton.addEventListener("click", () => {
    try {
      const params = unified.prepare("cast.setPresentationSettings", { persist: persistSettingInput.checked,
        patch: { [settingFieldSelect.value]: parseJson(settingValueInput.value) } });
      methodInput.value = "cast.setPresentationSettings"; paramsInput.value = prettyJson(params); refreshRequestPreview();
    } catch (error) { addErrorLog("Cannot prepare setting", error); }
  });

  document.querySelectorAll<HTMLButtonElement>("[data-filter]").forEach((button) => {
    button.addEventListener("click", () => {
      activeFilter = button.dataset.filter as LogFilter;
      document.querySelectorAll<HTMLButtonElement>("[data-filter]").forEach((item) => {
        item.classList.toggle("is-active", item === button);
      });
      renderLogs();
    });
  });

  methodInput.addEventListener("input", refreshRequestPreview);
  paramsInput.addEventListener("input", refreshRequestPreview);
  eventMasksInput.addEventListener("input", refreshIdentifyPreview);
  seedInput.addEventListener("input", refreshIdentifyPreview);
}

function connect(): void {
  if (socket && (socket.readyState === WebSocket.OPEN || socket.readyState === WebSocket.CONNECTING)) {
    return;
  }

  const endpoint = endpointInput.value.trim();
  if (!endpoint.startsWith("ws://") && !endpoint.startsWith("wss://")) {
    addLog({
      direction: "system",
      kind: "error",
      title: "Invalid endpoint",
      subtitle: "Use ws:// or wss://",
      payload: { endpoint },
      ok: false
    });
    setStatus("error", "Endpoint must use ws:// or wss://");
    return;
  }

  sid = "";
  resetUnifiedConnection();
  setStatus("connecting", endpoint);
  updateControls();

  try {
    socket = new WebSocket(endpoint);
  } catch (error) {
    setStatus("error", "WebSocket construction failed");
    addErrorLog("WebSocket construction failed", error);
    updateControls();
    return;
  }

  const activeSocket = socket;
  socket.addEventListener("open", () => {
    if (socket !== activeSocket) return;
    const remembered = rememberedEndpoint(endpoint);
    if (remembered) try { localStorage.setItem("nearcast.receiverEndpoint", remembered); } catch { /* optional preference */ }
    setStatus("connected", "Waiting for server hello");
    addLog({
      direction: "system",
      kind: "system",
      title: "Socket opened",
      subtitle: endpoint,
      payload: { endpoint }
    });
    updateControls();
  });

  socket.addEventListener("message", (event) => {
    if (socket !== activeSocket) return;
    handleIncoming(event.data);
  });

  socket.addEventListener("error", (event) => {
    if (socket !== activeSocket) return;
    setStatus("error", "Socket error");
    addLog({
      direction: "system",
      kind: "error",
      title: "Socket error",
      payload: event.type,
      ok: false
    });
    updateControls();
  });

  socket.addEventListener("close", (event) => {
    if (socket !== activeSocket) return;
    const reason = event.reason ? `${event.code}: ${event.reason}` : `code ${event.code}`;
    addLog({
      direction: "system",
      kind: "system",
      title: "Socket closed",
      subtitle: reason,
      payload: { code: event.code, reason: event.reason, wasClean: event.wasClean }
    });
    socket = null;
    sid = "";
    resetUnifiedConnection();
    setStatus("disconnected", reason);
    updateControls();
    renderMetrics();
  });
}

function disconnect(): void {
  if (!socket) {
    return;
  }

  setStatus("closing", "Closing WebSocket");
  socket.close(1000, "debugger disconnect");
  updateControls();
}

function handleIncoming(data: unknown): void {
  const parsed = parseIncomingData(data);
  if (!parsed.ok) {
    addLog({
      direction: "in",
      kind: "error",
      title: "Invalid incoming JSON",
      subtitle: parsed.raw,
      payload: parsed.raw,
      ok: false
    });
    counts.failures += 1;
    renderMetrics();
    return;
  }

  const envelope = parsed.value as Partial<AxtpEnvelope>;
  if (!isJsonObject(parsed.value)) { addErrorLog("Invalid AXTP envelope", new Error("Expected an object")); return; }
  const op = envelope.op;

  if (op === 0) {
    addLog({
      direction: "in",
      kind: "hello",
      title: "Hello",
      subtitle: getAxtpVersion(envelope),
      payload: envelope
    });
    sendIdentify();
    return;
  }

  if (op === 3) {
    sid = typeof envelope.sid === "string" ? envelope.sid : "";
    setStatus("identified", sid ? `sid ${sid}` : "identified without sid");
    addLog({
      direction: "in",
      kind: "identify",
      title: "Identified",
      subtitle: sid ? `sid ${sid}` : undefined,
      payload: envelope,
      ok: true
    });
    updateControls();
    renderMetrics();
    refreshRequestPreview();
    requestCapabilities();
    return;
  }

  if (op === 6) {
    counts.events += 1;
    const eventName = stringField(envelope.d, "event") ?? "Event";
    addLog({
      direction: "in",
      kind: "event",
      title: eventName,
      subtitle: summarizeEvent(envelope.d),
      payload: envelope
    });
    renderMetrics();
    try {
      const eventData = objectField(envelope.d, "data");
      if (eventData && eventName === "cast.webcastBackendChanged") {
        try { if (webcastBackend.observeEvent(eventName, eventData)) requestBackendSnapshot(); }
        catch (error) { addErrorLog("Invalid WebCast backend event", error); requestCapabilities(); }
      }
      if (eventData && unified.observeEvent(eventName, eventData)) {
        if (unified.capabilities) requestUnifiedSnapshot(); else requestCapabilities();
      }
      renderUnified();
    } catch (error) { unified.stale = true; addErrorLog("Invalid Unified event", error); renderUnified(); }
    return;
  }

  if (op === 8) {
    const statusObject = objectField(envelope.d, "status");
    const ok = typeof statusObject?.ok === "boolean" ? statusObject.ok : undefined;
    if (ok === false) {
      counts.failures += 1;
    }
    addLog({
      direction: "in",
      kind: ok === false ? "error" : "response",
      title: responseTitle(envelope.d),
      subtitle: responseSubtitle(envelope.d),
      payload: envelope,
      ok
    });
    renderMetrics();
    handleControlResponse(envelope.d);
    return;
  }

  addLog({
    direction: "in",
    kind: "raw",
    title: `op ${String(op ?? "?")}`,
    subtitle: "Unclassified inbound frame",
    payload: envelope
  });
}

function sendIdentify(): void {
  const randomSeed = normalizeSeed(seedInput.value);
  const frame: AxtpEnvelope = {
    sid: "",
    op: 2,
    d: {
      randomSeed,
      eventMasks: eventMasksInput.value.trim() || DEFAULT_EVENT_MASKS
    }
  };

  sendFrame(frame, {
    kind: "identify",
    title: "Identify",
    subtitle: `eventMasks ${String(frame.d?.eventMasks ?? "")}`
  });
}

function sendEditedRequest(): void {
  let params: JsonObject;
  try {
    const parsed = parseJson(paramsInput.value);
    if (!isJsonObject(parsed)) {
      throw new Error("Params must be a JSON object");
    }
    params = parsed;
  } catch (error) {
    addErrorLog("Cannot send request", error);
    return;
  }

  const method = methodInput.value.trim();
  if (!method) {
    addLog({
      direction: "system",
      kind: "error",
      title: "Cannot send request",
      subtitle: "Method is required",
      ok: false
    });
    return;
  }

  sendRequest(method, params);
}

function sendRequest(method: string, params: JsonObject): number | undefined {
  if (!isIdentified()) {
    addLog({
      direction: "system",
      kind: "error",
      title: "Identify required",
      subtitle: "Wait for op 3 before sending requests",
      payload: { method, params },
      ok: false
    });
    return;
  }

  const id = ++requestId;
  if (pendingRequests.size >= 128) { addErrorLog("Request queue full", new Error("Wait for pending requests or reconnect")); return; }
  try { unified.recordSent(method, params); }
  catch (error) { addErrorLog("Invalid command identity; use Raw JSON for invalid-input probes", error); return; }
  const timeout = setTimeout(() => {
    operatorConsole.requestTimedOut(id);
    pendingRequests.delete(id);
    if (snapshotRequestId === id) snapshotRequestId = undefined;
    if (method === "cast.getWebCastBackendState") webcastBackend.stale = true;
    addErrorLog("Request timed out", new Error(`${method}: outcome unknown; query the original command identity, do not replay automatically`));
    unifiedMessage = "Request timed out. Outcome is unknown; no write was replayed."; renderUnified();
  }, 20000);
  pendingRequests.set(id, { method, params: structuredClone(params), timeout });
  const frame: AxtpEnvelope = {
    sid,
    op: 7,
    d: {
      id,
      method,
      params
    }
  };

  counts.requests += 1;
  renderMetrics();
  sendFrame(frame, {
    kind: "request",
    title: method,
    subtitle: `id ${id}`
  });
  renderUnified();
  return id;
}

function resetUnifiedConnection(): void {
  for (const request of pendingRequests.values()) clearTimeout(request.timeout);
  pendingRequests.clear(); snapshotRequestId = undefined; syncAttempts = 0;
  webcastBackend.beginConnection(); backendAttempts = 0;
  unified.beginConnection(); unifiedMessage = "Connect to read Unified capabilities."; renderUnified();
}

function requestCapabilities(): void {
  if (!isIdentified() || [...pendingRequests.values()].some((item) => item.method === "cast.getControlCapabilities")) return;
  if (snapshotRequestId !== undefined) {
    const obsolete = pendingRequests.get(snapshotRequestId);
    if (obsolete) clearTimeout(obsolete.timeout);
    pendingRequests.delete(snapshotRequestId); snapshotRequestId = undefined;
  }
  // Invalidate in-flight backend reads before a resync; late responses are ignored.
  for (const [id, request] of pendingRequests) if (request.method === "cast.getWebCastBackendState") {
    clearTimeout(request.timeout); pendingRequests.delete(id);
  }
  unified.stale = true; unifiedMessage = "Reading receiver capabilities…";
  sendRequest("cast.getControlCapabilities", {});
}

function requestBackendSnapshot(): void {
  if (!webcastBackend.supported || !isIdentified() || [...pendingRequests.values()].some((item) => item.method === "cast.getWebCastBackendState")) return;
  if (++backendAttempts > 3) { webcastBackend.stale = true; return; }
  sendRequest("cast.getWebCastBackendState", { controlVersion: 1 });
}

function requestUnifiedSnapshot(): void {
  if (!unified.capabilities || !isIdentified() || snapshotRequestId !== undefined) return;
  if (++syncAttempts > 3) { unifiedMessage = "Snapshot raced newer events. Use Refresh to retry."; renderUnified(); return; }
  unifiedMessage = "Reading an atomic P0/P1 snapshot…";
  snapshotRequestId = sendRequest("cast.getStatus", structuredClone(unifiedStatusParams));
}

function handleControlResponse(data: JsonObject | undefined): void {
  if (typeof data?.id !== "number") return;
  const request = pendingRequests.get(data.id);
  if (!request) return;
  pendingRequests.delete(data.id); clearTimeout(request.timeout);
  if (snapshotRequestId === data.id) snapshotRequestId = undefined;
  const result = objectField(data, "result"), responseStatus = objectField(data, "status");
  operatorConsole.acceptLegacyResponse(data.id,responseStatus?.ok===true,result,Number(responseStatus?.code));
  if (responseStatus?.ok !== true || !result) {
    if (request.method.startsWith("cast.set") || request.method === "cast.stopPresentation")
      operatorConsole.showError(`${request.method} returned an error (status ${String(responseStatus?.code ?? "unknown")}). ${["cast.setPresentationSettings","cast.setPresentationFocus","cast.setSessionAudioEnabled","cast.stopPresentation"].includes(request.method)?"Query the original operation if previously accepted.":"Refresh observed state before another action."} No automatic retry.`);
    if (request.method === "cast.getControlCapabilities") {
      webcastBackend.beginConnection();
      unified.beginConnection(); unifiedMessage = "Unified capability probe rejected. Legacy templates and Raw JSON remain available.";
    } else if (request.method === "cast.getControlOperation") {
      unifiedMessage = "Operation query failed / outcome unknown. No automatic replay.";
    }
    if (request.method === "cast.getWebCastBackendState") webcastBackend.stale = true;
    renderUnified(); return;
  }
  try {
    if (request.method === "cast.getControlCapabilities") {
      unified.acceptCapabilities(result); webcastBackend.acceptCapabilities(result);
      requestUnifiedSnapshot(); requestBackendSnapshot();
    } else if (request.method === "cast.getWebCastBackendState") {
      if (webcastBackend.acceptSnapshot(result)) backendAttempts = 0; else requestBackendSnapshot();
    } else if (request.method === "cast.getStatus" && request.params.controlVersion === 1 &&
      Array.isArray(request.params.include) && request.params.include.includes("unifiedControl") && request.params.include.includes("presentationSettings")) {
      if (objectField(result, "webcastBackend") && webcastBackend.supported) {
        if (!webcastBackend.acceptSnapshot(objectField(result, "webcastBackend")!)) requestBackendSnapshot();
      }
      if (unified.acceptSnapshot(result)) { syncAttempts = 0; unifiedMessage = "Atomic state is current. Prepare writes, then send explicitly."; }
      else requestUnifiedSnapshot();
    } else if (["cast.stopPresentation", "cast.setSessionAudioEnabled", "cast.setPresentationSettings", "cast.setPresentationFocus", "cast.getControlOperation"].includes(request.method)) {
      unified.acceptOperation(result);
      // P1 progress is queried, not inferred from P0 operation events.
      unified.stale = true; requestUnifiedSnapshot();
    } else if (["cast.setMuted","cast.setAudio","cast.setAirPlayName","cast.stopSession","cast.setWindowState"].includes(request.method)) {
      unified.stale=true;requestUnifiedSnapshot();
    }
  } catch (error) {
    unified.stale = true; unifiedMessage = "Unified response could not be synchronized. Refresh before preparing writes.";
    addErrorLog("Invalid Unified response", error);
  }
  renderUnified();
}

function renderUnified(): void {
  operatorConsole.update({ unified, backend: webcastBackend, connected: isIdentified(), endpoint:endpointInput.value, send: sendRequest,
    refresh: () => { syncAttempts = 0; backendAttempts = 0; requestCapabilities(); }, error: (message, error) => { operatorConsole.showError(message); addErrorLog(message, error); } });
  const selected = targetSelect.value;
  const targets = unified.targets();
  targetSelect.innerHTML = `<option value="">Select an occupied target</option>` + targets.map((choice) =>
    `<option value="${escapeHtml(choice.key)}">${escapeHtml(choice.label)}</option>`).join("");
  // A retired slot must never silently select its replacement occupant.
  if (targets.some((choice) => choice.key === selected)) targetSelect.value = selected;
  targetSelect.disabled = !isIdentified() || unified.stale || targets.length === 0;
  prepareSettingButton.disabled = !isIdentified() || unified.stale || !unified.snapshot;
  refreshUnifiedButton.disabled = !isIdentified();
  queryOperationButton.disabled = !isIdentified() || !unified.lastCommand;
  const backend = objectField(webcastBackend.snapshot, "state");
  const cloud = objectField(backend, "cloud"), local = objectField(backend, "local");
  requireElement<HTMLElement>("webcastBackendStatus").textContent = !isIdentified() ? "WebCast backend: disconnected / unknown." :
    !webcastBackend.supported ? "WebCast backend: not advertised by this receiver." :
    webcastBackend.stale ? "WebCast backend: stale / resynchronization required. Use Refresh if needed." :
    `WebCast new joins: ${String(backend?.selectedBackend)} (${String(backend?.state)}). Cloud: ${String(cloud?.state)}; local: ${String(local?.serviceState)}. Connectivity does not prove media quality.`;
  unifiedStatus.textContent = unifiedMessage;
  unifiedStateView.textContent = prettyJson({ fresh: !unified.stale, capabilities: unified.capabilities ?? null,
    snapshot: unified.snapshot ?? null, lastCommand: unified.lastCommand ?? null,
    lastOperation: unified.lastOperation ?? null, webcastBackend: { supported: webcastBackend.supported, fresh: !webcastBackend.stale, snapshot: webcastBackend.snapshot ?? null } });
}

function sendRawFrame(): void {
  let payload: unknown;
  try {
    payload = parseJson(rawInput.value);
  } catch (error) {
    addErrorLog("Cannot send raw frame", error);
    return;
  }

  sendFrame(payload, {
    kind: "raw",
    title: "Raw frame"
  });
}

function sendFrame(payload: unknown, meta: Pick<LogEntry, "kind" | "title" | "subtitle">): void {
  if (!socket || socket.readyState !== WebSocket.OPEN) {
    addLog({
      direction: "system",
      kind: "error",
      title: "Socket is not open",
      payload,
      ok: false
    });
    return;
  }

  const json = JSON.stringify(payload);
  socket.send(json);
  addLog({
    direction: "out",
    ...meta,
    payload
  });
}

function renderTemplates(): void {
  const grouped = new Map<string, RequestTemplate[]>();
  requestTemplates.forEach((template) => {
    const items = grouped.get(template.group) ?? [];
    items.push(template);
    grouped.set(template.group, items);
  });

  templateGroups.innerHTML = Array.from(grouped)
    .map(([group, templates]) => {
      return `
        <section class="template-group">
          <div class="section-label">${escapeHtml(group)}</div>
          <div class="template-grid">
            ${templates.map((template) => templateButtonMarkup(template, requestTemplates.indexOf(template))).join("")}
          </div>
        </section>
      `;
    })
    .join("");

  templateGroups.querySelectorAll<HTMLButtonElement>("[data-template]").forEach((button) => {
    button.addEventListener("click", () => {
      const template = requestTemplates[Number(button.dataset.template)];
      if (!template) {
        return;
      }
      try {
        setEditor(template);
        if (isIdentified() && shouldAutoSendTemplate(template)) sendEditedRequest();
      } catch (error) { addErrorLog("Cannot prepare request", error); }
    });
  });
}

function templateButtonMarkup(template: RequestTemplate, index: number): string {
  const caution = template.caution ? `<span class="template-warning">${escapeHtml(template.caution)}</span>` : "";
  return `
    <button class="template-button" data-template="${index}" title="${escapeHtml(template.description)}">
      <span class="template-icon">${iconMarkup(template.icon)}</span>
      <span class="template-copy">
        <strong>${escapeHtml(template.title)}</strong>
        <small>${escapeHtml(template.method)}</small>
        ${caution}
      </span>
    </button>
  `;
}

function setEditor(template: RequestTemplate): void {
  const params = unified.prepare(template.method, template.params, targetSelect.value);
  methodInput.value = template.method;
  paramsInput.value = prettyJson(params);
  refreshRequestPreview();
}

function shouldAutoSendTemplate(template: RequestTemplate): boolean {
  const methodName = template.method.split(".").at(-1) ?? template.method;
  return methodName.startsWith("get");
}

function refreshRequestPreview(): void {
  let params: unknown = {};
  try {
    params = parseJson(paramsInput.value);
  } catch {
    params = { invalidJson: true };
  }

  rawInput.value = prettyJson({
    sid,
    op: 7,
    d: {
      id: requestId + 1,
      method: methodInput.value.trim(),
      params
    }
  });
}

function refreshIdentifyPreview(): void {
  if (status === "disconnected" || status === "connecting" || !sid) {
    rawInput.value = prettyJson({
      sid: "",
      op: 2,
      d: {
        randomSeed: normalizeSeed(seedInput.value),
        eventMasks: eventMasksInput.value.trim() || DEFAULT_EVENT_MASKS
      }
    });
  }
}

function addErrorLog(title: string, error: unknown): void {
  counts.failures += 1;
  addLog({
    direction: "system",
    kind: "error",
    title,
    subtitle: error instanceof Error ? error.message : String(error),
    payload: serializeError(error),
    ok: false
  });
  renderMetrics();
}

function addLog(entry: Omit<LogEntry, "id" | "at">): void {
  const fullEntry: LogEntry = {
    id: ++logId,
    at: new Date(),
    ...entry
  };
  logs = [fullEntry, ...logs].slice(0, MAX_LOGS);
  selectedLogId = fullEntry.id;
  renderLogs();
  renderSelected();
}

function renderLogs(): void {
  const visibleLogs = filteredLogs();
  if (visibleLogs.length === 0) {
    logList.innerHTML = `
      <div class="empty-state compact">
        ${iconMarkup("list")}
        <span>No messages in this filter.</span>
      </div>
    `;
    return;
  }

  logList.innerHTML = visibleLogs.map(logEntryMarkup).join("");
  logList.querySelectorAll<HTMLButtonElement>("[data-log-id]").forEach((button) => {
    button.addEventListener("click", () => {
      selectedLogId = Number(button.dataset.logId);
      renderLogs();
      renderSelected();
    });
  });
}

function logEntryMarkup(entry: LogEntry): string {
  const isSelected = entry.id === selectedLogId;
  const statusClass = entry.ok === false ? "is-error" : entry.ok === true ? "is-ok" : "";
  return `
    <button class="log-entry ${entry.direction} ${statusClass} ${isSelected ? "is-selected" : ""}" data-log-id="${entry.id}">
      <span class="log-direction">${directionLabel(entry.direction)}</span>
      <span class="log-main">
        <strong>${escapeHtml(entry.title)}</strong>
        ${entry.subtitle ? `<small>${escapeHtml(entry.subtitle)}</small>` : ""}
      </span>
      <span class="log-meta">
        <span>${escapeHtml(entry.kind)}</span>
        <time>${formatTime(entry.at)}</time>
      </span>
    </button>
  `;
}

function renderSelected(): void {
  const entry = logs.find((item) => item.id === selectedLogId);
  if (!entry) {
    selectedView.innerHTML = `
      <div class="empty-state">
        ${iconMarkup("eye")}
        <span>Select a log row to inspect JSON.</span>
      </div>
    `;
    copySelectedButton.disabled = true;
    return;
  }

  copySelectedButton.disabled = false;
  selectedView.innerHTML = `
    <div class="selected-meta">
      <span class="pill ${entry.direction}">${directionLabel(entry.direction)}</span>
      <strong>${escapeHtml(entry.title)}</strong>
      <time>${entry.at.toLocaleString()}</time>
    </div>
    <pre>${escapeHtml(prettyJson(entry.payload ?? null))}</pre>
  `;
}

function renderMetrics(): void {
  requestMetric.textContent = String(counts.requests);
  eventMetric.textContent = String(counts.events);
  failureMetric.textContent = String(counts.failures);
}

function setStatus(nextStatus: ConnectionStatus, detail: string): void {
  status = nextStatus;
  statusDot.dataset.status = nextStatus;
  statusText.textContent = statusLabel(nextStatus);
  statusDetail.textContent = detail;
}

function updateControls(): void {
  const open = Boolean(socket && socket.readyState === WebSocket.OPEN);
  const connecting = status === "connecting";
  const identified = isIdentified();

  connectButton.disabled = open || connecting;
  disconnectButton.disabled = !socket || status === "closing";
  endpointInput.disabled = open || connecting;
  eventMasksInput.disabled = open || connecting;
  seedInput.disabled = open || connecting;
  sendRawButton.disabled = !open;
  sendEditedButton.disabled = !identified;
  renderUnified();
}

function isIdentified(): boolean {
  return Boolean(socket && socket.readyState === WebSocket.OPEN && sid);
}

function clearLogs(): void {
  logs = [];
  selectedLogId = null;
  counts = {
    requests: 0,
    events: 0,
    failures: 0
  };
  renderLogs();
  renderSelected();
  renderMetrics();
}

async function copyVisibleLogs(): Promise<void> {
  const text = filteredLogs()
    .map((entry) => {
      return `[${entry.at.toISOString()}] ${entry.direction.toUpperCase()} ${entry.kind} ${entry.title}\n${prettyJson(entry.payload ?? null)}`;
    })
    .join("\n\n");
  await copyText(text);
}

async function copySelectedPayload(): Promise<void> {
  const entry = logs.find((item) => item.id === selectedLogId);
  if (!entry) {
    return;
  }
  await copyText(prettyJson(entry.payload ?? null));
}

async function copyText(text: string): Promise<void> {
  try {
    await navigator.clipboard.writeText(text);
    addLog({
      direction: "system",
      kind: "system",
      title: "Copied to clipboard",
      subtitle: `${text.length} characters`
    });
  } catch (error) {
    addErrorLog("Clipboard write failed", error);
  }
}

function filteredLogs(): LogEntry[] {
  if (activeFilter === "all") {
    return logs;
  }

  if (activeFilter === "error") {
    return logs.filter((entry) => entry.kind === "error" || entry.ok === false);
  }

  if (activeFilter === "raw") {
    return logs.filter((entry) => entry.kind === "raw" || entry.kind === "hello" || entry.kind === "identify");
  }

  return logs.filter((entry) => entry.kind === activeFilter);
}

function parseIncomingData(data: unknown): { ok: true; value: JsonValue } | { ok: false; raw: string } {
  if (typeof data === "string") {
    try {
      return { ok: true, value: parseJson(data) };
    } catch {
      return { ok: false, raw: data };
    }
  }

  return { ok: false, raw: String(data) };
}

function parseJson(value: string): JsonValue {
  return JSON.parse(value) as JsonValue;
}

function prettyJson(value: unknown): string {
  return JSON.stringify(value, null, 2);
}

function requireElement<T extends HTMLElement>(id: string): T {
  const element = document.getElementById(id);
  if (!element) {
    throw new Error(`Missing element #${id}`);
  }
  return element as T;
}

function iconMarkup(name: keyof typeof iconNodes): string {
  const icon = iconNodes[name] as IconNode;
  const children = icon.map(([tag, attrs]) => {
    return `<${tag} ${attrsToString(attrs)} />`;
  });

  return `<svg xmlns="http://www.w3.org/2000/svg" width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">${children.join("")}</svg>`;
}

function filterButtonMarkup(filter: LogFilter, label: string, active = false): string {
  return `<button class="filter-button ${active ? "is-active" : ""}" data-filter="${filter}" role="tab">${label}</button>`;
}

function statusLabel(value: ConnectionStatus): string {
  const labels: Record<ConnectionStatus, string> = {
    disconnected: "Disconnected",
    connecting: "Connecting",
    connected: "Connected",
    identified: "Identified",
    closing: "Closing",
    error: "Error"
  };
  return labels[value];
}

function directionLabel(direction: Direction): string {
  const labels: Record<Direction, string> = {
    in: "IN",
    out: "OUT",
    system: "SYS"
  };
  return labels[direction];
}

function formatTime(date: Date): string {
  return date.toLocaleTimeString([], {
    hour: "2-digit",
    minute: "2-digit",
    second: "2-digit"
  });
}

function responseTitle(data: JsonObject | undefined): string {
  const id = data?.id;
  const statusObject = objectField(data, "status");
  const ok = statusObject?.ok;
  const msg = statusObject?.msg;
  if (ok === false) {
    return typeof msg === "string" ? msg : "Request failed";
  }
  return typeof id === "number" || typeof id === "string" ? `Response ${String(id)}` : "Response";
}

function responseSubtitle(data: JsonObject | undefined): string | undefined {
  const id = data?.id;
  const statusObject = objectField(data, "status");
  const code = statusObject?.code;
  const ok = statusObject?.ok;
  const chunks: string[] = [];

  if (typeof id === "number" || typeof id === "string") {
    chunks.push(`id ${String(id)}`);
  }
  if (typeof code === "number" || typeof code === "string") {
    chunks.push(`code ${String(code)}`);
  }
  if (typeof ok === "boolean") {
    chunks.push(ok ? "ok" : "failed");
  }

  return chunks.join(" · ") || undefined;
}

function summarizeEvent(data: JsonObject | undefined): string | undefined {
  const eventData = objectField(data, "data");
  const changedFields = eventData?.changedFields;
  if (Array.isArray(changedFields)) {
    return `changed ${changedFields.map(String).join(", ")}`;
  }
  return undefined;
}

function getAxtpVersion(envelope: Partial<AxtpEnvelope>): string | undefined {
  const version = objectField(envelope.d, "d")?.axtpVersion ?? envelope.d?.axtpVersion;
  return typeof version === "string" ? `AXTP ${version}` : undefined;
}

function objectField(source: JsonObject | undefined, key: string): JsonObject | undefined {
  const value = source?.[key];
  return isJsonObject(value) ? value : undefined;
}

function stringField(source: JsonObject | undefined, key: string): string | undefined {
  const value = source?.[key];
  return typeof value === "string" ? value : undefined;
}

function isJsonObject(value: unknown): value is JsonObject {
  return Boolean(value && typeof value === "object" && !Array.isArray(value));
}

function normalizeSeed(value: string): number {
  const parsed = Number.parseInt(value, 10);
  return Number.isFinite(parsed) && parsed >= 0 ? parsed : 1;
}

function serializeError(error: unknown): JsonObject {
  if (error instanceof Error) {
    return {
      name: error.name,
      message: error.message,
      stack: error.stack ?? null
    };
  }

  return {
    message: String(error)
  };
}

function escapeHtml(value: string): string {
  return value
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll('"', "&quot;")
    .replaceAll("'", "&#039;");
}

function attrsToString(attrs: SvgProps): string {
  return Object.entries(attrs)
    .filter(([, value]) => value !== undefined)
    .map(([key, value]) => `${key}="${escapeHtml(String(value))}"`)
    .join(" ");
}
