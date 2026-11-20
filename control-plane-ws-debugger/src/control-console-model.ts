import type { JsonObject, JsonValue } from "./unified-control";

export type SettingDefinition = { key: string; label: string; group: string; choices?: JsonValue[]; choiceLabels?: Record<string, string>; restart?: boolean; kind?: "protocols" | "capacity" | "dimension" };
export const settingDefinitions: SettingDefinition[] = [
  { key: "layoutMode", label: "Layout", group: "Layout & audio", choices: ["grid", "presentation"] },
  { key: "contentAdaptation", label: "Content adaptation", group: "Layout & audio", choices: ["auto-fit", "fixed"] },
  { key: "audioControlMode", label: "Audio selection", group: "Layout & audio", choices: ["manual", "automatic"] },
  { key: "audioMixMode", label: "Audio output", group: "Layout & audio", choices: ["exclusive", "mix"] },
  { key: "presentationAutoEnter", label: "Auto-enter Presentation", group: "Layout & audio", choices: [true, false] },
  { key: "presentationMode", label: "Primary selection", group: "Meeting", choices: ["automatic", "manual"] },
  { key: "presentationSidebar", label: "Preview list", group: "Meeting", choices: ["left", "right"] },
  { key: "presentationGridOnDoubleClick", label: "Double-click cycle includes Grid", group: "Meeting", choices: [true, false] },
  { key: "presentationFocusOnDoubleClick", label: "Double-click for Focus", group: "Meeting", choices: [true, false] },
  { key: "presentationAudioFollow", label: "Follow main audio", group: "Meeting", choices: [true, false] },
  { key: "canvasMode", label: "Canvas mode", group: "Canvas", choices: ["adaptive", "fixed"] },
  { key: "baseWidth", label: "Base width", group: "Canvas", kind: "dimension" },
  { key: "baseHeight", label: "Base height", group: "Canvas", kind: "dimension" },
  { key: "maxWidth", label: "Maximum width", group: "Canvas", kind: "dimension" },
  { key: "maxHeight", label: "Maximum height", group: "Canvas", kind: "dimension" },
  { key: "topBarTrigger", label: "When to show enabled elements", group: "Window", choices: ["always", "none", "top-click", "canvas-click"],
    choiceLabels: { always: "Always", none: "Never", "top-click": "Click the top · Auto-hide after 4 s idle", "canvas-click": "Click anywhere · Auto-hide after 4 s idle" } },
  { key: "topBarShowLayout", label: "Layout selector", group: "Window", choices: [true, false] },
  { key: "topBarShowDebug", label: "Debug settings button", group: "Window", choices: [true, false] },
  { key: "topBarShowMinimize", label: "Minimize button", group: "Window", choices: [true, false] },
  { key: "topBarShowMaximize", label: "Maximize button", group: "Window", choices: [true, false] },
  { key: "topBarShowCastCode", label: "Cast Code in top bar", group: "Window", choices: [true, false] },
  { key: "topBarShowBackground", label: "Top bar background", group: "Window", choices: [true, false] },
  { key: "startupWindowMode", label: "Window on startup", group: "Window", choices: ["fullscreen", "windowed"],
    choiceLabels: { fullscreen: "Fullscreen", windowed: "Windowed" }, restart: true },
  { key: "capacity", label: "Source capacity", group: "Next startup", kind: "capacity", choices: [1, 2, 4, 9, 16], restart: true },
  { key: "enabledProtocols", label: "Enabled receivers", group: "Next startup", kind: "protocols", restart: true },
  { key: "profileHint", label: "Receiver profile", group: "Next startup", choices: ["unified", "legacy"], restart: true }
];
const obj = (v: unknown): JsonObject | undefined => v !== null && typeof v === "object" && !Array.isArray(v) ? v as JsonObject : undefined;
export function displayValue(value: JsonValue | undefined): string {
  if (value === undefined) return "Unknown";
  if (typeof value === "boolean") return value ? "On" : "Off";
  return Array.isArray(value) ? value.length ? value.map(String).join(", ") : "None" : typeof value === "object" ? JSON.stringify(value) : String(value);
}
export function settingFacts(snapshot: JsonObject | undefined, capabilities: JsonObject | undefined, key: string) {
  const settings = obj(snapshot?.presentationSettings), capability = obj(capabilities?.presentationSettings);
  const listed = (name: string) => Array.isArray(settings?.[name]) && (settings![name] as JsonValue[]).includes(key);
  return { supported: Array.isArray(capability?.fields) && capability.fields.includes(key), locked: listed("lockedFields"),
    configured: obj(settings?.configured)?.[key], applied: obj(settings?.applied)?.[key], saved: obj(settings?.persistedValues)?.[key],
    startup: obj(settings?.activeStartup)?.[key], pendingRestart: listed("pendingRestart"), unsaved: listed("unsavedFields"), unapplied: listed("unappliedFields") };
}
export function canvasDimensionLimit(key: string, capabilities?: JsonObject): number {
  const width = key.endsWith("Width");
  const dimensions = obj(capabilities?.presentationSettings);
  const limit = dimensions?.[width ? "canvasMaxWidth" : "canvasMaxHeight"];
  return typeof limit === "number" && Number.isSafeInteger(limit) && limit > 0
    ? limit
    : width ? 1920 : 1080;
}

export function decodeSettingDraft(key: string, value: string | string[], capabilities?: JsonObject): JsonValue {
  const definition = settingDefinitions.find(d => d.key === key);
  if (!definition) throw new Error("Unknown setting");
  if (definition.kind === "capacity") {
    if (typeof value !== "string" || !/^(?:1|2|4|9|16)$/.test(value)) throw new Error("Capacity must be 1, 2, 4, 9 or 16");
    return Number(value);
  }
  if (definition.kind === "dimension") {
    const limit = canvasDimensionLimit(key, capabilities);
    if (typeof value !== "string" || !/^[1-9][0-9]*$/.test(value) || Number(value) > limit)
      throw new Error(`Canvas dimension must be an integer from 1 to ${limit}`);
    return Number(value);
  }
  if (definition.kind === "protocols") {
    if (!Array.isArray(value) || new Set(value).size !== value.length || value.some(v => !["hid", "airplay", "webcast"].includes(v))) throw new Error("Invalid receivers");
    return ["hid", "airplay", "webcast"].filter(v => value.includes(v)).sort();
  }
  const decoded = JSON.parse(String(value)) as JsonValue;
  if (!definition.choices?.some(v => v === decoded)) throw new Error("Choose an advertised setting value");
  return decoded;
}
export function rememberedEndpoint(value: string): string | undefined {
  try { const url = new URL(value); return ["ws:", "wss:"].includes(url.protocol) && !url.username && !url.password && !url.search && !url.hash ? url.href : undefined; }
  catch { return undefined; }
}
