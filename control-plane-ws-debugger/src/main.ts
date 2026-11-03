import "./styles.css";
import "./workspace.css";
import { ControlConsole } from "./control-console";
import { CastCodes, redactCredentials } from "./cast-codes";
import { rememberedEndpoint } from "./control-console-model";
import { workspaceMarkup, selectTab } from "./workspace-shell";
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
type LogFilter = "all" | "request" | "response" | "event" | "error" | "raw";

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
  wireText?: string;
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
const castCodes = new CastCodes();
let manualCodeProtocol: "airplay"|"webcast"|undefined;
let backendAttempts = 0;

export const requestTemplates: RequestTemplate[] = [
  { method: "cast.setPresentationFocus", title: "Make selected target primary", group: "Presentation", icon: "appWindow",
    description: "Exact current target and optimistic meeting revision. Does not reconnect sources.", params: { controlVersion: 1, display: "sidebar" } },
  { method: "cast.setPresentationFocus", title: "Return to Grid layout", group: "Presentation", icon: "appWindow",
    description: "Select the current primary. New arrivals stay in Grid for this source round; full withdrawal rearms automatic entry.", params: { controlVersion: 1, display: "grid" } },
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
  { method: "cast.setPresentationSettings", title: "Auto-enter Presentation", group: "Presentation", icon: "appWindow",
    description: "Independent layout-entry preference, default on. Enabling with two presented sources enters Sidebar; explicit Grid suspends it until all sources leave.", params: { controlVersion: 1, persist: false, patch: { presentationAutoEnter: true } } },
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
    method: "cast.getPresentationSettings", title: "Presentation canvas", group: "Presentation",
    description: "Read the presentation canvas settings and applied revision.", icon: "appWindow", params: {}
  },
  {
    method: "cast.setPresentationSettings", title: "Set presentation canvas", group: "Presentation",
    description: "Apply canvas sizing policy and geometry limits with revision fencing.", icon: "appWindow",
    params: { expectedSettingsRevision: "", canvasMode: "adaptive", baseWidth: 1280, baseHeight: 720, maxWidth: 1920, maxHeight: 1080, commandId: "debugger-presentation-settings" },
    caution: "Rebuilding the canvas can temporarily fence touchback input."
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
    description: "Read current AirPlay challenges; optionally select an exact attemptId.",
    icon: "shield",
    params: { protocol: "airplay", includeSecret: true }
  },
  { method: "cast.getPinCodeConfig", title: "WebCast code", group: "PIN", icon: "shield",
    description: "Read the current usable code of the selected cloud/local backend.", params: { protocol:"webcast", includeSecret:true } },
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

app.innerHTML = workspaceMarkup({ endpoint: DEFAULT_URL, eventMasks: DEFAULT_EVENT_MASKS, icon: iconMarkup,
  filters: [filterButtonMarkup("all", "All", true), filterButtonMarkup("request", "Requests"),
    filterButtonMarkup("response", "Responses"), filterButtonMarkup("event", "Events"),
    filterButtonMarkup("error", "Errors"), filterButtonMarkup("raw", "Raw")].join("") });

const endpointInput = requireElement<HTMLInputElement>("endpointInput");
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
const presentationModeInput = requireElement<HTMLSelectElement>("presentationModeInput");
const presentationBaseWidthInput = requireElement<HTMLInputElement>("presentationBaseWidthInput");
const presentationBaseHeightInput = requireElement<HTMLInputElement>("presentationBaseHeightInput");
const presentationMaxWidthInput = requireElement<HTMLInputElement>("presentationMaxWidthInput");
const presentationMaxHeightInput = requireElement<HTMLInputElement>("presentationMaxHeightInput");
const presentationSettingsStatus = requireElement<HTMLDivElement>("presentationSettingsStatus");
const presentationRefreshButton = requireElement<HTMLButtonElement>("presentationRefreshButton");
const presentationApplyButton = requireElement<HTMLButtonElement>("presentationApplyButton");
try {
  const saved = rememberedEndpoint(localStorage.getItem("nearcast.receiverEndpoint") ?? "");
  if (saved) { endpointInput.value = saved; requireElement<HTMLDataListElement>("recentEndpoints").append(new Option(saved, saved)); }
} catch { /* Storage can be unavailable; connection remains usable. */ }

let socket: WebSocket | null = null;
let status: ConnectionStatus = "disconnected";
let currentEditor = "request";
let currentInspector = "payload";
let sid = "";
let requestId = 1000;
let logId = 0;
let selectedLogId: number | null = null;
let activeFilter: LogFilter = "all";
let logs: LogEntry[] = [];
const pendingRequests = new Map<number, { method: string; params: JsonObject; timeout: ReturnType<typeof setTimeout> }>();
let snapshotRequestId: number | undefined;
let lastManualRequestId: number | undefined;
let activeTemplateMethod: string | undefined;
let syncAttempts = 0;
let unifiedMessage = "Connect to read Unified capabilities.";
let presentationSettings: JsonObject | null = null;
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
refreshIdentifyPreview();
wireWorkspaceNavigation();
wireEvents();
renderUnified();

function showWorkspace(value: string): void {
  selectTab(document, "[data-workspace]", "[data-workspace-panel]", "workspace", value);
}
function showEditor(value: string): void {
  currentEditor = value;
  selectTab(document, "[data-editor]", "[data-editor-panel]", "editor", value);
  refreshRequestPreview();
}
function showInspector(value: string): void {
  currentInspector = value;
  document.querySelectorAll<HTMLButtonElement>("[data-inspector]").forEach(button => button.setAttribute("aria-pressed", String(button.dataset.inspector === value)));
  document.querySelectorAll<HTMLElement>("[data-inspector-panel]").forEach(panel => panel.hidden = panel.dataset.inspectorPanel !== value);
  copySelectedButton.disabled = value === "state" ? !unified.capabilities && !unified.snapshot : selectedLogId === null;
}
function wireWorkspaceNavigation(): void {
  for (const [selector, key, action] of [["[data-workspace]", "workspace", showWorkspace], ["[data-editor]", "editor", showEditor]] as const) {
    const buttons = [...document.querySelectorAll<HTMLButtonElement>(selector)];
    buttons.forEach((button, index) => {
      button.addEventListener("click", () => action(button.dataset[key]!));
      button.addEventListener("keydown", event => {
        if (!["ArrowLeft", "ArrowRight", "Home", "End"].includes(event.key)) return;
        event.preventDefault();
        const next = event.key === "Home" ? 0 : event.key === "End" ? buttons.length - 1 : (index + (event.key === "ArrowRight" ? 1 : -1) + buttons.length) % buttons.length;
        action(buttons[next].dataset[key]!); buttons[next].focus();
      });
    });
  }
  document.querySelectorAll<HTMLButtonElement>("[data-inspector]").forEach(button => button.addEventListener("click", () => showInspector(button.dataset.inspector!)));
  document.addEventListener("keydown", event => {
    if (event.ctrlKey && ["1", "2"].includes(event.key)) { event.preventDefault(); showWorkspace(event.key === "1" ? "receiver" : "protocol"); }
    if (event.key === "Escape") requireElement<HTMLDetailsElement>("connectionOptions").open = false;
  });
}

function wireEvents(): void {
  connectButton.addEventListener("click", connect);
  disconnectButton.addEventListener("click", disconnect);
  sendEditedButton.addEventListener("click", () => sendEditedRequest());
  sendRawButton.addEventListener("click", sendRawFrame);
  clearLogsButton.addEventListener("click", clearLogs);
  copyLogsButton.addEventListener("click", copyVisibleLogs);
  copySelectedButton.addEventListener("click", copySelectedPayload);
  requireElement<HTMLInputElement>("templateSearch").addEventListener("input", renderTemplates);
  requireElement<HTMLInputElement>("logSearch").addEventListener("input", renderLogs);
  requireElement<HTMLInputElement>("followLatestInput").addEventListener("change", event => {
    if ((event.target as HTMLInputElement).checked) { selectedLogId = logs[0]?.id ?? null; renderLogs(); renderSelected(); }
  });
  requireElement<HTMLButtonElement>("newRequestButton").addEventListener("click", () => {
    showEditor("request"); methodInput.value = ""; paramsInput.value = "{}";
    requireElement<HTMLElement>("editorHint").textContent = "Custom request. Enter any method and JSON object; Send is explicit.";
    refreshRequestPreview(); methodInput.focus();
  });
  requireElement<HTMLButtonElement>("formatRequestButton").addEventListener("click", () => formatEditor(paramsInput));
  requireElement<HTMLButtonElement>("formatRawButton").addEventListener("click", () => formatEditor(rawInput));
  requireElement<HTMLButtonElement>("loadRawButton").addEventListener("click", () => {
    rawInput.value = requireElement<HTMLElement>("requestPreview").textContent ?? ""; showEditor("raw"); rawInput.focus();
  });
  endpointInput.addEventListener("keydown", event => { if (event.key === "Enter") { event.preventDefault(); connect(); } });
  for (const editor of [methodInput, paramsInput, rawInput]) editor.addEventListener("keydown", event => {
    const key = event as KeyboardEvent;
    if (key.key === "Enter" && key.ctrlKey && !key.repeat) { key.preventDefault(); currentEditor === "raw" ? sendRawFrame() : sendEditedRequest(); }
  });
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
    } catch (error) { editorFeedback(error instanceof Error ? error.message : "Cannot prepare setting", true); addErrorLog("Cannot prepare setting", error); }
  });
  presentationRefreshButton.addEventListener("click", () => sendRequest("cast.getPresentationSettings", {}));
  presentationApplyButton.addEventListener("click", applyPresentationSettings);

  document.querySelectorAll<HTMLButtonElement>("[data-filter]").forEach((button) => {
    button.addEventListener("click", () => {
      activeFilter = button.dataset.filter as LogFilter;
      document.querySelectorAll<HTMLButtonElement>("[data-filter]").forEach((item) => {
        item.classList.toggle("is-active", item === button);
      });
      renderLogs();
    });
  });

  methodInput.addEventListener("input", () => {
    if (methodInput.value.trim() !== activeTemplateMethod) requireElement<HTMLElement>("editorHint").textContent = "Custom method. Enter a JSON object; the frame is sent only when you choose Send.";
    refreshRequestPreview();
  });
  paramsInput.addEventListener("input", refreshRequestPreview);
  rawInput.addEventListener("input", refreshRequestPreview);
  eventMasksInput.addEventListener("input", refreshIdentifyPreview);
  seedInput.addEventListener("input", refreshIdentifyPreview);
}

function applyPresentationSettings(): void {
  const values = [presentationBaseWidthInput, presentationBaseHeightInput, presentationMaxWidthInput, presentationMaxHeightInput]
    .map(input => Number.parseInt(input.value, 10));
  if (values.some(value => !Number.isInteger(value) || value < 1)) {
    addErrorLog("Invalid presentation settings", new Error("Canvas dimensions must be positive integers"));
    return;
  }
  const [baseWidth, baseHeight, maxWidth, maxHeight] = values;
  sendRequest("cast.setPresentationSettings", {
    ...(presentationSettings?.settingsRevision ? { expectedSettingsRevision: presentationSettings.settingsRevision } : {}),
    canvasMode: presentationModeInput.value, baseWidth, baseHeight, maxWidth, maxHeight,
    commandId: `debugger-presentation-${Date.now()}`
  });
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
    castCodes.query(sendRequest);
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
      if(eventData){const protocol=castCodes.changed(eventName,eventData);if(protocol)castCodes.query(sendRequest,protocol);}
      if (eventData && eventName === "cast.webcastBackendChanged") {
        try { if (webcastBackend.observeEvent(eventName, eventData)) requestBackendSnapshot(); }
        catch (error) { addErrorLog("Invalid WebCast backend event", error); requestCapabilities(); }
      }
      if (eventData && unified.observeEvent(eventName, eventData)) {
        if (unified.capabilities) requestUnifiedSnapshot(); else requestCapabilities();
      }
      if (eventData && eventName === "cast.presentationSettingsChanged") {
        updatePresentationSettings(objectField(eventData, "settings"));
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
    const respondingTo = typeof envelope.d?.id === "number" ? pendingRequests.get(envelope.d.id) : undefined;
    addLog({
      direction: "in",
      kind: ok === false ? "error" : "response",
      title: respondingTo?.method ?? responseTitle(envelope.d),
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
    editorFeedback(error instanceof Error ? error.message : "Invalid JSON", true);
    addErrorLog("Cannot send request", error);
    return;
  }

  const method = methodInput.value.trim();
  if (!method) {
    editorFeedback("Method is required.", true);
    addLog({
      direction: "system",
      kind: "error",
      title: "Cannot send request",
      subtitle: "Method is required",
      ok: false
    });
    return;
  }

  const id = sendRequest(method, params);
  if (id !== undefined) {
    lastManualRequestId = id;
    manualCodeProtocol=method==="cast.getPinCodeConfig"&&(params.includeSecret===true||params.includeSensitive===true)?
      params.protocol==="webcast"?"webcast":params.protocol===undefined||params.protocol==="airplay"?"airplay":undefined:undefined;
    renderCodeQuery();refreshRequestPreview(); editorFeedback(`Request ${id} sent. Inspect the response; no automatic retry.`);
  }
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
    castCodes.accept(id,false);
    pendingRequests.delete(id);
    if (snapshotRequestId === id) snapshotRequestId = undefined;
    if (method === "cast.getWebCastBackendState") webcastBackend.stale = true;
    addErrorLog("Request timed out", new Error(`${method}: outcome unknown; query the original command identity, do not replay automatically`));
    unifiedMessage = "Request timed out. Outcome is unknown; no write was replayed."; renderUnified();
    if (id === lastManualRequestId) editorFeedback(`${method}: response timed out; outcome unknown. Query the original operation, never replay automatically.`, true);
  }, 20000);
  pendingRequests.set(id, { method, params: structuredClone(params), timeout });
  if(method==="cast.getPinCodeConfig")castCodes.track(id,params);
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
  refreshRequestPreview();
  renderUnified();
  return id;
}

function resetUnifiedConnection(): void {
  manualCodeProtocol=undefined;
  castCodes.reset();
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
  if ((request.method === "cast.getPresentationSettings" || request.method === "cast.setPresentationSettings") && result) {
    updatePresentationSettings(objectField(result, "settings") ?? result);
  }
  castCodes.accept(data.id,responseStatus?.ok===true,result);
  if (data.id === lastManualRequestId) editorFeedback(`${request.method} · response ${data.id}: ${responseStatus?.ok === true ? "OK" : `error ${String(responseStatus?.code ?? "unknown")}`}. ${manualCodeProtocol?"Current code is displayed below. Traffic shows a redacted diagnostic copy.":result?.state === "queued" ? "Accepted; query the original operation for completion." : "Inspect the response in Traffic."}`, responseStatus?.ok !== true);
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
  renderCodeQuery();
  operatorConsole.update({ unified, backend: webcastBackend, codes:castCodes, refreshCodes:()=>{castCodes.query(sendRequest);renderUnified();}, connected: isIdentified(), syncMessage:unifiedMessage, endpoint:endpointInput.value, send: sendRequest,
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
  requireElement<HTMLElement>("pendingSummary").textContent = `${pendingRequests.size} pending`;
  if (currentInspector === "state") copySelectedButton.disabled = !unified.capabilities && !unified.snapshot;
}

function renderCodeQuery():void {
  const panel=requireElement<HTMLElement>("credentialQueryResult");panel.hidden=!manualCodeProtocol||!isIdentified();
  const output=requireElement<HTMLElement>("credentialQueryJson");
  if(panel.hidden){output.textContent="";return;}
  requireElement<HTMLElement>("credentialQueryTitle").textContent=`${manualCodeProtocol==="webcast"?"WebCast":"AirPlay"} · current credential query`;
  const value=castCodes.current(manualCodeProtocol!);
  output.textContent=value?prettyJson(value):castCodes.display(manualCodeProtocol!);
}

function sendRawFrame(): void {
  const wireText = rawInput.value;
  let payload: unknown;
  try {
    payload = parseJson(wireText);
  } catch (error) {
    editorFeedback(error instanceof Error ? error.message : "Invalid JSON", true);
    addErrorLog("Cannot send raw frame", error);
    return;
  }

  if (!socket || socket.readyState !== WebSocket.OPEN) { editorFeedback("Connect before sending a raw frame.", true); return; }
  socket.send(wireText);
  addLog({
    direction: "out",
    kind: "raw",
    title: "Raw frame",
    wireText,
    payload
  });
  editorFeedback("Raw frame sent exactly as entered. No automatic retry.");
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
  const search = requireElement<HTMLInputElement>("templateSearch").value.trim().toLowerCase();
  requestTemplates.forEach((template) => {
    if (search && !`${template.method} ${template.title} ${template.group} ${template.description}`.toLowerCase().includes(search)) return;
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
    .join("") || '<div class="empty-state compact">No matching template. You can still enter any method manually.</div>';

  templateGroups.querySelectorAll<HTMLButtonElement>("[data-template]").forEach((button) => {
    button.addEventListener("click", () => {
      const template = requestTemplates[Number(button.dataset.template)];
      if (!template) {
        return;
      }
      try {
        setEditor(template);
      } catch (error) { editorFeedback(error instanceof Error ? error.message : "Cannot prepare request", true); addErrorLog("Cannot prepare request", error); }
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
  activeTemplateMethod = template.method;
  requireElement<HTMLElement>("editorHint").textContent = [template.description, template.caution].filter(Boolean).join(" ");
  showEditor("request");
  refreshRequestPreview();
}

function editorFeedback(message: string, error = false): void {
  const feedback = requireElement<HTMLElement>("editorFeedback");
  feedback.textContent = message; feedback.dataset.error = String(error);
}

function formatEditor(editor: HTMLTextAreaElement): void {
  try { editor.value = prettyJson(parseJson(editor.value)); refreshRequestPreview(); }
  catch (error) { editorFeedback(`Invalid JSON: ${error instanceof Error ? error.message : "Cannot format"}`, true); }
}

function refreshRequestPreview(): void {
  let params: unknown = {};
  let requestError = "";
  try {
    params = parseJson(paramsInput.value);
    if (!isJsonObject(params)) requestError = "Params must be a JSON object.";
    else if (!methodInput.value.trim()) requestError = "Enter a method name.";
  } catch (error) {
    requestError = `Invalid JSON: ${error instanceof Error ? error.message : "Cannot parse Params"}`;
  }
  requireElement<HTMLElement>("requestPreview").textContent = requestError || prettyJson({
    sid,
    op: 7,
    d: {
      id: requestId + 1,
      method: methodInput.value.trim(),
      params
    }
  });
  sendEditedButton.disabled = !isIdentified() || !!requestError;
  requireElement<HTMLButtonElement>("loadRawButton").disabled = !!requestError;
  let rawError = "";
  try { parseJson(rawInput.value); } catch (error) { rawError = `Invalid JSON: ${error instanceof Error ? error.message : "Cannot parse frame"}`; }
  sendRawButton.disabled = !socket || socket.readyState !== WebSocket.OPEN || !!rawError;
  const error = currentEditor === "raw" ? rawError : requestError;
  editorFeedback(error || (isIdentified() ? "Ready. Send is explicit; drafts are kept when switching workspaces." : "Connect to send. You can prepare and edit requests offline."), !!error);
}

function refreshIdentifyPreview(): void {
    requireElement<HTMLElement>("identifyPreview").textContent = prettyJson({
      sid: "",
      op: 2,
      d: {
        randomSeed: normalizeSeed(seedInput.value),
        eventMasks: eventMasksInput.value.trim() || DEFAULT_EVENT_MASKS
      }
    });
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
  const safe=redactCredentials(entry.payload);
  const changed=JSON.stringify(safe)!==JSON.stringify(entry.payload);
  entry={...entry,payload:safe,...(changed&&entry.wireText?{wireText:JSON.stringify(safe)}:{})};
  const fullEntry: LogEntry = {
    id: ++logId,
    at: new Date(),
    ...entry
  };
  logs = [fullEntry, ...logs].slice(0, MAX_LOGS);
  const follow = requireElement<HTMLInputElement>("followLatestInput").checked;
  if (follow) selectedLogId = fullEntry.id;
  else if (selectedLogId !== null && !logs.some(item => item.id === selectedLogId)) selectedLogId = null;
  renderLogs();
  if (follow || selectedLogId === null) renderSelected();
}

function renderLogs(): void {
  const visibleLogs = filteredLogs();
  const position = logList.scrollTop;
  requireElement<HTMLElement>("trafficCount").textContent = String(logs.length);
  requireElement<HTMLElement>("trafficSummary").textContent = `${visibleLogs.length} of ${logs.length} messages · limit ${MAX_LOGS}`;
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
      requireElement<HTMLInputElement>("followLatestInput").checked = false;
      showInspector("payload");
      renderLogs();
      renderSelected();
    });
  });
  logList.scrollTop = requireElement<HTMLInputElement>("followLatestInput").checked ? 0 : position;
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
    copySelectedButton.disabled = currentInspector !== "state" || !unified.capabilities && !unified.snapshot;
    return;
  }

  copySelectedButton.disabled = false;
  selectedView.innerHTML = `
    <div class="selected-meta">
      <span class="pill ${entry.direction}">${directionLabel(entry.direction)}</span>
      <strong>${escapeHtml(entry.title)}</strong>
      <time>${entry.at.toLocaleString()}</time>
    </div>
    <pre>${escapeHtml(entry.wireText ?? prettyJson(entry.payload ?? null))}</pre>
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
  statusDetail.title = detail;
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
  presentationRefreshButton.disabled = !identified;
  presentationApplyButton.disabled = !identified;
  refreshRequestPreview();
  renderUnified();
}

function updatePresentationSettings(settings: JsonObject | undefined): void {
  if (!settings) return;
  presentationSettings = settings;
  const mode = stringField(settings, "canvasMode");
  if (mode === "adaptive" || mode === "fixed") presentationModeInput.value = mode;
  setNumberInput(presentationBaseWidthInput, settings.baseWidth);
  setNumberInput(presentationBaseHeightInput, settings.baseHeight);
  setNumberInput(presentationMaxWidthInput, settings.maxWidth);
  setNumberInput(presentationMaxHeightInput, settings.maxHeight);
  const revision = stringField(settings, "settingsRevision") ?? "-";
  const canvasRevision = stringField(settings, "canvasRevision") ?? "-";
  const transition = stringField(settings, "transition") ?? "unknown";
  presentationSettingsStatus.textContent = `revision ${revision} · canvas ${canvasRevision} · ${transition}`;
}

function setNumberInput(input: HTMLInputElement, value: JsonValue | undefined): void {
  if (typeof value === "number" && Number.isFinite(value)) input.value = String(value);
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
      return `[${entry.at.toISOString()}] ${entry.direction.toUpperCase()} ${entry.kind} ${entry.title}\n${entry.wireText ?? prettyJson(entry.payload ?? null)}`;
    })
    .join("\n\n");
  await copyText(text);
}

async function copySelectedPayload(): Promise<void> {
  if (currentInspector === "state") { await copyText(unifiedStateView.textContent ?? ""); return; }
  const entry = logs.find((item) => item.id === selectedLogId);
  if (!entry) {
    return;
  }
  await copyText(entry.wireText ?? prettyJson(entry.payload ?? null));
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
  const search = requireElement<HTMLInputElement>("logSearch").value.trim().toLowerCase();
  const matching = logs.filter(entry => !search || `${entry.title} ${entry.subtitle ?? ""} ${entry.kind} ${entry.direction}`.toLowerCase().includes(search));
  if (activeFilter === "all") {
    return matching;
  }

  if (activeFilter === "error") {
    return matching.filter((entry) => entry.kind === "error" || entry.ok === false);
  }
  if (activeFilter === "response") return matching.filter(entry => entry.kind === "response" || entry.kind === "error" && isJsonObject(entry.payload) && entry.payload.op === 8);

  if (activeFilter === "raw") {
    return matching.filter((entry) => entry.kind === "raw" || entry.kind === "hello" || entry.kind === "identify");
  }

  return matching.filter((entry) => entry.kind === activeFilter);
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
