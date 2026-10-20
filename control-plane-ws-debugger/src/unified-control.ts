export type JsonValue = string | number | boolean | null | JsonValue[] | JsonObject;
export type JsonObject = { [key: string]: JsonValue };
export type TargetChoice = { key: string; label: string; target: JsonObject };

export const unifiedStatusParams: JsonObject = {
  controlVersion: 1, include: ["unifiedControl", "presentationSettings"]
};
export const settingsDefaults: JsonObject = {
  layoutMode: "auto-fit-content", audioControlMode: "automatic", audioMixMode: "exclusive",
  capacity: 2, enabledProtocols: ["hid", "airplay", "webcast"], profileHint: "unified"
};
const mutations = new Set(["cast.stopPresentation", "cast.setSessionAudioEnabled", "cast.setPresentationSettings"]);
const featureEvents = new Set(["cast.receiversChanged", "cast.sessionsChanged", "cast.presentationChanged",
  "cast.audioPolicyChanged", "cast.windowChanged", "cast.controlOperationChanged"]);
const uuidPattern = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;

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
  private observedControl = 0n;
  private observedSettings = 0n;
  private readonly newUuid: () => string;

  constructor(newUuid: () => string = () => crypto.randomUUID()) {
    this.newUuid = newUuid;
    this.clientInstanceId = identity(newUuid());
  }
  beginConnection(): void {
    this.capabilities = undefined; this.snapshot = undefined; this.stale = true;
    this.observedControl = 0n; this.observedSettings = 0n;
    // Retain only query identity across a reconnect. Never enqueue/replay writes.
  }
  acceptCapabilities(value: JsonObject): void {
    identity(value.runtimeInstanceId);
    if (!Array.isArray(value.supportedControlVersions) || !value.supportedControlVersions.includes(1))
      throw new Error("Server does not advertise control version 1");
    if (this.capabilities?.runtimeInstanceId !== value.runtimeInstanceId) {
      this.snapshot = undefined; this.observedControl = 0n; this.observedSettings = 0n;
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
      return [{ key, label: `Slot ${String(target.slotId)} · ${String(source?.protocol ?? "?")} · ${String(session.id)} / ${String(session.generation)}`, target: clone(target) }];
    });
  }
  prepare(method: string, base: JsonObject, targetKey = ""): JsonObject {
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
