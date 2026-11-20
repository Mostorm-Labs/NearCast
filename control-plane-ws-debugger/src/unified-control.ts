import { parseGestureSettings } from "./touchback-view.mjs";
export type JsonValue = string | number | boolean | null | JsonValue[] | JsonObject;
export type JsonObject = { [key: string]: JsonValue };
export type PresentationEventObservation = { name: string; sequence: string; revision: string; stream: "control" | "settings" };
export type TargetChoice = { key: string; label: string; target: JsonObject };

export const unifiedStatusParams: JsonObject = {
  controlVersion: 1, include: ["unifiedControl", "presentationSettings"]
};
export const settingsDefaults: JsonObject = {
  layoutMode: "presentation", contentAdaptation: "auto-fit", audioControlMode: "manual", audioMixMode: "exclusive",
  capacity: 1, enabledProtocols: ["hid", "airplay"], profileHint: "unified",
  presentationAutoEnter: true, presentationMode: "automatic", presentationSidebar: "right", presentationAudioFollow: true, presentationFocusOnDoubleClick: true, presentationGridOnDoubleClick: false,
  canvasMode: "adaptive", baseWidth: 1280, baseHeight: 720, maxWidth: 1920, maxHeight: 1080,
  topBarTrigger: "canvas-click", topBarShowLayout: true, topBarShowDebug: false, topBarShowMinimize: false,
  topBarShowMaximize: false, topBarShowCastCode: false, topBarShowBackground: false, startupWindowMode: "fullscreen"
};
const mutations = new Set(["cast.stopPresentation", "cast.setSessionAudioEnabled", "cast.setPresentationSettings", "cast.setPresentationFocus"]);
const featureEvents = new Set(["cast.receiversChanged", "cast.sessionsChanged", "cast.presentationChanged",
  "cast.audioPolicyChanged", "cast.windowChanged", "cast.controlOperationChanged", "cast.airplayChanged"]);
const uuidPattern = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;

export function touchbackMethod(capabilities: JsonObject | undefined, name: string): string | undefined {
  const methods=capabilities?.methods;
  if(!Array.isArray(methods))return undefined;
  if(methods.includes(name))return name;
  const legacy=name.replace(/^cast\./,"nearcast.");
  return methods.includes(legacy)?legacy:undefined;
}
export function object(value: unknown): JsonObject | undefined {
  return value !== null && typeof value === "object" && !Array.isArray(value) ? value as JsonObject : undefined;
}
export function decimal(value: JsonValue | undefined): bigint {
  if (typeof value !== "string" || !/^(0|[1-9][0-9]*)$/.test(value)) throw new Error("Invalid decimal uint64 cursor");
  const result = BigInt(value);
  if (result > 18446744073709551615n) throw new Error("uint64 cursor exceeds contract range");
  return result;
}
function identity(value: JsonValue | undefined): string {
  if (typeof value !== "string" || !uuidPattern.test(value)) throw new Error("Invalid runtime/client/command UUID");
  return value;
}
function clone<T>(value: T): T { return structuredClone(value); }

/** The debugger installs whole atomic snapshots. Events invalidate them; no partial
 * feature group is painted as committed state. The two observed stream barriers
 * fence snapshots that raced events while the RPC was in flight. */
export class UnifiedDebugState {
  readonly clientInstanceId: string;
  capabilities?: JsonObject;
  snapshot?: JsonObject;
  stale = true;
  lastCommand?: JsonObject;
  lastOperation?: JsonObject;
  readonly presentationEvents: PresentationEventObservation[] = [];
  private observedControl = 0n;
  private observedSettings = 0n;
  private readonly newUuid: () => string;

  constructor(newUuid: () => string = () => crypto.randomUUID()) {
    this.newUuid = newUuid;
    this.clientInstanceId = identity(newUuid());
  }
  beginConnection(): void {
    this.capabilities = undefined; this.snapshot = undefined; this.stale = true;
    this.observedControl = 0n; this.observedSettings = 0n; this.presentationEvents.length = 0;
    // Retain only query identity across a reconnect. Never enqueue/replay writes.
  }
  acceptCapabilities(value: JsonObject): void {
    identity(value.runtimeInstanceId);
    if (!Array.isArray(value.supportedControlVersions) || !value.supportedControlVersions.includes(1))
      throw new Error("Server does not advertise control version 1");
    if (this.capabilities?.runtimeInstanceId !== value.runtimeInstanceId) {
      this.snapshot = undefined; this.observedControl = 0n; this.observedSettings = 0n; this.presentationEvents.length = 0;
    }
    this.capabilities = clone(value); this.stale = true;
  }
  acceptSnapshot(value: JsonObject): boolean {
    const sync = object(value.controlSync), settings = object(value.presentationSettings);
    if (!this.capabilities || !sync || !settings || sync.controlVersion !== 1 ||
        sync.runtimeInstanceId !== this.capabilities.runtimeInstanceId ||
        !Array.isArray(value.receivers) || !Array.isArray(value.sessions) ||
        !object(value.presentation) || !object(value.audioPolicy) || !object(value.window))
      throw new Error("Combined P0/P1 snapshot is incomplete or belongs to another runtime");
    const sequence = decimal(sync.eventSequence), revision = decimal(sync.revision);
    const settingsSequence = decimal(settings.settingsEventSequence);
    decimal(settings.settingsRevision);
    const presentation = object(value.presentation)!;
    decimal(presentation.lifecycleGeneration);
    if (!Array.isArray(presentation.slots)) throw new Error("Missing presentation slots");
    for (const item of presentation.slots) {
      const slot = object(item);
      if (!slot || typeof slot.slotId !== "number" || !Number.isInteger(slot.slotId) || slot.slotId < 0 || slot.slotId > 0xffffffff)
        throw new Error("Invalid slot identity");
      decimal(slot.bindingGeneration);
      if (slot.occupied === true) {
        const target = object(slot.target), session = object(target?.session);
        if (!target || !session || typeof session.id !== "string" || target.slotId !== slot.slotId ||
            target.bindingGeneration !== slot.bindingGeneration || target.lifecycleGeneration !== presentation.lifecycleGeneration)
          throw new Error("Inconsistent presentation target fence");
        decimal(session.generation);
        if (!(value.sessions as JsonValue[]).some((candidate) => {
          const ref = object(object(candidate)?.session);
          return ref?.id === session.id && ref?.generation === session.generation;
        })) throw new Error("Presentation target is missing from the session snapshot");
      } else if (slot.occupied !== false || slot.target !== undefined) throw new Error("Invalid empty presentation slot");
    }
    if (sequence < this.observedControl || settingsSequence < this.observedSettings ||
        (settings.appliedControlRevision !== undefined && decimal(settings.appliedControlRevision) > revision)) {
      this.stale = true; return false;
    }
    // Never regress after a delayed snapshot response.
    const previous = object(this.snapshot?.controlSync), previousSettings = object(this.snapshot?.presentationSettings);
    if (previous && (sequence < decimal(previous.eventSequence) || revision < decimal(previous.revision))) return false;
    if (previousSettings && settingsSequence < decimal(previousSettings.settingsEventSequence)) return false;
    this.snapshot = clone(value); this.observedControl = sequence; this.observedSettings = settingsSequence;
    this.stale = false; return true;
  }
  observeEvent(name: string, data: JsonObject): boolean {
    const settings = name === "cast.presentationSettingsChanged";
    if (!settings && !featureEvents.has(name)) return false;
    const context = object(data[settings ? "settingsContext" : name === "cast.windowChanged" ? "controlContext" : "context"]);
    if (!context) return false; // Legacy window event; not part of the versioned stream.
    if (!this.capabilities) return true;
    if (context.runtimeInstanceId !== this.capabilities.runtimeInstanceId) {
      this.beginConnection(); return true;
    }
    if (context.controlVersion !== 1) throw new Error("Unsupported event control version");
    const sequence = decimal(context[settings ? "settingsEventSequence" : "eventSequence"]);
    const previous = settings ? this.observedSettings : this.observedControl;
    if (sequence <= previous) return false;
    const revision = context[settings ? "settingsRevision" : "revision"];
    decimal(revision);
    if (["cast.presentationChanged", "cast.presentationSettingsChanged", "cast.audioPolicyChanged", "cast.controlOperationChanged"].includes(name)) {
      this.presentationEvents.push({ name, sequence: String(sequence), revision: String(revision), stream: settings ? "settings" : "control" });
      if (this.presentationEvents.length > 32) this.presentationEvents.shift();
    }
    if (settings) this.observedSettings = sequence; else this.observedControl = sequence;
    if (name === "cast.controlOperationChanged" && object(data.operation)) this.acceptOperation(object(data.operation)!);
    this.stale = true; return true;
  }
  targets(): TargetChoice[] {
    if (this.stale || !this.snapshot) return [];
    const presentation = object(this.snapshot.presentation);
    if (!Array.isArray(presentation?.slots)) return [];
    return presentation.slots.flatMap((item) => {
      const slot = object(item), target = object(slot?.target), session = object(target?.session);
      if (slot?.occupied !== true || !target || !session) return [];
      decimal(target.bindingGeneration); decimal(target.lifecycleGeneration); decimal(session.generation);
      const sources = this.snapshot!.sessions as JsonValue[];
      const source = sources.map(object).find((candidate) => {
        const ref = object(candidate?.session);
        return ref?.id === session.id && ref?.generation === session.generation;
      });
      const key = JSON.stringify(target);
      return [{ key, label: `Slot ${String(target.slotId)} 路 ${String(source?.protocol ?? "?")} 路 ${String(session.id)} / ${String(session.generation)}`, target: clone(target) }];
    });
  }
  prepare(method: string, base: JsonObject, targetKey = ""): JsonObject {
    const privateTouchback=method.startsWith("nearcast.");
    const touchbackName=privateTouchback?method.replace(/^nearcast\./,"cast."):method;
    if(touchbackName==="cast.getTouchbackMaster"||touchbackName==="cast.setTouchbackMaster"){
      if(this.stale||!this.snapshot||!this.capabilities)throw new Error("Refresh a consistent Unified snapshot first");
      if(!Array.isArray(this.capabilities.methods)||!this.capabilities.methods.includes(method))throw new Error("Receiver master control is unavailable");
      if(touchbackName==="cast.getTouchbackMaster")return {};
      if(typeof base.enabled!=="boolean")throw new Error("Touchback enabled must be boolean");
      return {enabled:base.enabled,commandId:identity(this.newUuid()),...(privateTouchback?{}:{controlVersion:1,runtimeInstanceId:this.capabilities.runtimeInstanceId})};
    }
    if(method==="cast.setTouchbackMode")throw new Error("Per-stream input modes are retired");
    if(touchbackName==="cast.getInputMode"||touchbackName==="cast.setInputMode"||method==="cast.getTouchbackState"||method==="cast.setTouchbackEnabled"||method==="cast.setTouchbackResolutionPreference"){
      if(this.stale||!this.snapshot||!this.capabilities)throw new Error("Refresh a consistent Unified snapshot first");
      if(!Array.isArray(this.capabilities.methods)||!this.capabilities.methods.includes(method))throw new Error("Touchback is unavailable");
      const choice=this.targets().find(t=>t.key===targetKey),session=object(choice?.target.session);
      if(!choice||!session)throw new Error("Select a current target");
      const source=(this.snapshot.sessions as JsonValue[]).map(object).find(s=>object(s?.session)?.id===session.id&&object(s?.session)?.generation===session.generation);
      if(source?.protocol!=="webcast"&&source?.protocol!=="hid")throw new Error("Touchback requires WebCast or NA20 / NT10");
      const target={sessionId:session.id,sessionGeneration:session.generation,slotId:String(choice.target.slotId),bindingGeneration:choice.target.bindingGeneration,lifecycleGeneration:choice.target.lifecycleGeneration};
      if(method==="cast.getTouchbackState"||touchbackName==="cast.getInputMode")return {target};
      if(touchbackName==="cast.setInputMode"){
        if(base.inputMode!==undefined&&base.inputMode!=="native"&&base.inputMode!=="touch-to-mouse")throw new Error("Invalid input mode");
        if(base.gestureSettings!==undefined&&!parseGestureSettings(base.gestureSettings))throw new Error("Invalid gesture settings");
        if(base.inputMode===undefined&&base.gestureSettings===undefined)throw new Error("Choose input mode or gesture settings");
        return {target,...(privateTouchback?{}:{controlVersion:1,runtimeInstanceId:this.capabilities.runtimeInstanceId}),...(base.inputMode===undefined?{}:{inputMode:base.inputMode}),...(base.gestureSettings===undefined?{}:{gestureSettings:base.gestureSettings}),commandId:identity(this.newUuid())};
      }
      if(method==="cast.setTouchbackEnabled") {
        if(typeof base.enabled!=="boolean")throw new Error("Touchback enabled must be boolean");
        return {target,enabled:base.enabled,commandId:identity(this.newUuid())};
      }
      if(base.resolutionPreference!=="inherit"&&base.resolutionPreference!=="prefer1080p")throw new Error("Invalid Touchback resolution preference");
      return {target,resolutionPreference:base.resolutionPreference,commandId:identity(this.newUuid())};
    }
    if (method === "cast.getControlCapabilities" || method === "cast.getStatus") return clone(base);
    if (method === "cast.getControlOperation") {
      if (!this.lastCommand) throw new Error("No command to query yet");
      return clone(this.lastCommand);
    }
    if (!mutations.has(method)) return clone(base);
    if (this.stale || !this.snapshot || !this.capabilities) throw new Error("Refresh a consistent Unified snapshot first");
    if (!Array.isArray(this.capabilities.methods) || !this.capabilities.methods.includes(method))
      throw new Error("Method is not advertised by this receiver");
    const params: JsonObject = { ...clone(base), controlVersion: 1,
      runtimeInstanceId: this.capabilities.runtimeInstanceId,
      clientInstanceId: this.clientInstanceId, commandId: identity(this.newUuid()) };
    if (method === "cast.setPresentationSettings") {
      const patch = object(params.patch), keys = Object.keys(patch ?? {});
      if (!patch || keys.length !== 1 || typeof params.persist !== "boolean") throw new Error("One setting field and explicit persist are required");
      const settings = object(this.snapshot.presentationSettings)!, capability = object(this.capabilities.presentationSettings);
      if (!Array.isArray(capability?.fields) || !capability.fields.includes(keys[0])) throw new Error("Setting is not advertised");
      if (Array.isArray(settings.lockedFields) && settings.lockedFields.includes(keys[0])) throw new Error("Setting is locked");
      if (params.persist && capability.supportsPersistence !== true) throw new Error("Persistence is unavailable");
      params.expectedSettingsRevision = settings.settingsRevision;
    } else {
      const target = this.targets().find((choice) => choice.key === targetKey);
      if (!target) throw new Error("Select a current occupied presentation target");
      if (method === "cast.setSessionAudioEnabled" && object(this.capabilities.audioPolicy)?.supportsPerSessionEnable !== true)
        throw new Error("Per-session audio control is unavailable");
      params.target = clone(target.target);
      if (method === "cast.setPresentationFocus") {
        if (!object(this.capabilities.meetingPresentation)) throw new Error("Meeting presentation is unavailable");
        const meeting = object(object(this.snapshot.presentation)?.meeting);
        if (!meeting) throw new Error("Meeting state is missing");
        decimal(meeting.revision); params.expectedMeetingRevision = meeting.revision;
        if (params.display !== "sidebar" && params.display !== "grid" && params.display !== "focus") throw new Error("Explicit sidebar, grid or focus is required");
        if (params.display === "focus" && object(this.capabilities.meetingPresentation)?.supportsFocusView !== true) throw new Error("Focus view is unavailable");
        const primary = object(meeting.primary), selected = object(target.target.session);
        if ((params.display === "grid" || params.display === "focus") && (!primary || !selected || primary.id !== selected.id || primary.generation !== selected.generation))
          throw new Error("View change must target the current primary");
        if (params.sidebarPage !== undefined && (params.display !== "sidebar" || typeof params.sidebarPage !== "number" ||
          !Number.isInteger(params.sidebarPage) || params.sidebarPage < 0 || typeof meeting.sidebarPageCount !== "number" || params.sidebarPage >= meeting.sidebarPageCount))
          throw new Error("Sidebar page is out of range");
      }
    }
    return params;
  }
  recordSent(method: string, params: JsonObject): void {
    if (!mutations.has(method)) return;
    const command = { controlVersion: 1, runtimeInstanceId: identity(params.runtimeInstanceId),
      clientInstanceId: identity(params.clientInstanceId), commandId: identity(params.commandId) };
    if (JSON.stringify(this.lastCommand) !== JSON.stringify(command)) this.lastOperation = undefined;
    this.lastCommand = command;
  }
  acceptOperation(value: JsonObject): void {
    if (!this.lastCommand || ["runtimeInstanceId", "clientInstanceId", "commandId"].some((key) => value[key] !== this.lastCommand![key])) return;
    if (this.lastOperation && this.lastOperation.state !== "queued") return;
    this.lastOperation = clone(value);
  }
}
/** An independent full-state stream. It never consumes P0 batch membership or
 * P1 settings cursors. The caller fences callbacks by WebSocket generation. */
export class WebCastBackendDebugState {
  supported = false;
  epoch?: string;
  snapshot?: JsonObject;
  stale = true;
  private buffered: JsonObject[] = [];
  private bytes = 0;
  private snapshotFloor = 0n;
  constructor(private readonly maxEvents = 64, private readonly maxBytes = 131072) {}
  beginConnection(): void {
    this.supported = false; this.epoch = undefined; this.snapshot = undefined;
    this.stale = true; this.buffered = []; this.bytes = 0; this.snapshotFloor = 0n;
  }
  acceptCapabilities(caps: JsonObject): void {
    const feature = object(caps.webcastBackend);
    const supported = feature?.supportsSnapshot === true && feature.supportsEvents === true &&
      feature.sequenceModel === "independent-full-state" && Array.isArray(caps.methods) &&
      caps.methods.includes("cast.getWebCastBackendState") && Array.isArray(caps.events) &&
      caps.events.includes("cast.webcastBackendChanged");
    const epoch = identity(caps.runtimeInstanceId);
    if (this.epoch !== epoch || supported !== this.supported) this.beginConnection();
    this.epoch = epoch; this.supported = supported;
  }
  private check(value: JsonObject): { sequence: bigint; revision: bigint } {
    const c = object(value.backendContext), s = object(value.state);
    if (!c || c.controlVersion !== 1 || identity(c.runtimeInstanceId) !== this.epoch || !s ||
        typeof s.enabled !== "boolean" || !["disabled","starting","ready","failed","stopped"].includes(String(s.state)) ||
        !["none","cloud","local"].includes(String(s.selectedBackend))) throw new Error("Invalid backend snapshot or runtime epoch");
    const cloud = object(s.cloud), local = object(s.local), lan = object(local?.signaling);
    if (!cloud || !local || !lan || typeof local.fallbackEnabled !== "boolean" ||
        !["disabled","dormant","running","failed","stopped"].includes(String(local.serviceState))) throw new Error("Invalid backend nodes");
    for (const node of [cloud, lan]) {
      if (!["disabled","offline","creatingRoom","awaitingRestore","ready","failed","stopped"].includes(String(node.state)) ||
          typeof node.transportConnected !== "boolean") throw new Error("Invalid signaling state");
      for (const key of ["retainedPeerCount","connectedPeerCount","lastNetworkError"]) {
        const count = node[key];
        if (key === "lastNetworkError" && count === undefined) continue;
        if (typeof count !== "number" || !Number.isInteger(count) || count < 0 || count > 0xffffffff) throw new Error("Invalid backend count/error");
      }
      if (Number(node.connectedPeerCount) > Number(node.retainedPeerCount) || (node.state === "ready" && !node.transportConnected)) throw new Error("Inconsistent signaling state");
    }
    decimal(local.startAttempts);
    if (local.lastStartError !== undefined && (typeof local.lastStartError !== "number" || !Number.isInteger(local.lastStartError) || local.lastStartError < 0 || local.lastStartError > 0xffffffff)) throw new Error("Invalid local error");
    const running = local.serviceState === "running";
    if (running !== (local.servicePort !== undefined) || (running && (local.fallbackEnabled !== true ||
        typeof local.servicePort !== "number" || !Number.isInteger(local.servicePort) || local.servicePort < 1 || local.servicePort > 65535))) throw new Error("Invalid owned listener");
    if ((s.state === "ready") !== (s.selectedBackend !== "none") ||
        (s.selectedBackend === "cloud" && cloud.state !== "ready") ||
        (s.selectedBackend === "local" && (!running || lan.state !== "ready"))) throw new Error("Invalid backend selection");
    if ((!s.enabled && (s.state !== "disabled" || cloud.state !== "disabled" || local.serviceState !== "disabled" || lan.state !== "disabled" || cloud.retainedPeerCount !== 0 || lan.retainedPeerCount !== 0)) ||
        (s.enabled && s.state === "disabled") || (s.state === "stopped" && (cloud.transportConnected || lan.transportConnected || running))) throw new Error("Invalid disabled/stopped state");
    return { sequence: decimal(c.backendEventSequence), revision: decimal(c.backendRevision) };
  }
  private queue(value: JsonObject): void {
    const size = new TextEncoder().encode(JSON.stringify(value)).length;
    if (this.buffered.length >= this.maxEvents || this.bytes + size > this.maxBytes) {
      const discarded = this.check(value).sequence;
      if (discarded > this.snapshotFloor) this.snapshotFloor = discarded;
      this.buffered = []; this.bytes = 0; throw new Error("Backend event buffer overflow; resnapshot required");
    }
    this.buffered.push(clone(value)); this.bytes += size;
  }
  observeEvent(name: string, value: JsonObject): boolean {
    if (!this.supported || name !== "cast.webcastBackendChanged") return false;
    try {
      const next = this.check(value);
      if (!this.snapshot || this.stale) { this.stale = true; this.queue(value); return true; }
      const current = this.check(this.snapshot);
      if (next.sequence <= current.sequence) return false;
      if (next.sequence !== current.sequence + 1n || next.revision <= current.revision) {
        this.stale = true; this.queue(value); return true;
      }
      this.snapshot = clone(value); return false;
    } catch (error) { this.stale = true; throw error; }
  }
  acceptSnapshot(value: JsonObject): boolean {
    if (!this.supported) return false;
    try {
      let cursor = this.check(value);
      if (cursor.sequence < this.snapshotFloor) { this.stale = true; return false; }
      if (this.snapshot) {
        const old = this.check(this.snapshot);
        if (cursor.sequence < old.sequence || cursor.revision < old.revision) { this.stale = true; return false; }
      }
      let result = clone(value);
      for (const event of this.buffered) {
        const next = this.check(event);
        if (next.sequence <= cursor.sequence) continue;
        if (next.sequence !== cursor.sequence + 1n || next.revision <= cursor.revision) { this.stale = true; return false; }
        result = event; cursor = next;
      }
      this.snapshot = clone(result); this.buffered = []; this.bytes = 0; this.snapshotFloor = 0n; this.stale = false; return true;
    } catch (error) { this.stale = true; throw error; }
  }
}
