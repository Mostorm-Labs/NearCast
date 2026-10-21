# NearCast ControlPlane WS Debugger

Tauri-based debugger for the NearCast ControlPlane WebSocket endpoint.

Protocol references:

- `../docs/CONTROL_PLANE_PROTOCOL.md`
- `../docs/RELEASE_OPT_IN_OPTIONS.md`

## What It Does

- Connects to `ws://127.0.0.1:7020/` by default.
- Waits for AXTP `op=0` hello, then automatically sends `op=2` identify.
- Uses the returned `sid` for AXTP `op=7` method requests.
- Shows `op=8` responses and `op=6` feature-specific events in a filterable log.
- Provides a primary control console with live source cards and ten typed settings.
- Separates configured, applied, saved and active-startup values, locks and restart/unsaved/unapplied status.
- Sends one explicit field per Apply; Save each change is opt-in. Source stop requires confirmation.
- Keeps templates, frames and raw experiments in a collapsed advanced inspector.
- Remembers only a plain WebSocket endpoint (no credentials/query/fragment).
- Provides a raw JSON sender for protocol experiments.
- Detects Unified P0/P1 capabilities and loads a combined atomic snapshot.
- Prepares exact per-presentation stop/audio/focus requests and single-field settings patches.
- Queries asynchronous results by their original runtime/client/command identity.

This is an AXTP WebSocket JSON profile client, not a JSON-RPC 2.0 client.

## Run NearCast

For the shared multi-source host, explicitly select Unified and the receivers to start:

```powershell
.\nearcast.exe --profile unified --protocols airplay,webcast --airplay-password
.\nearcast.exe --profile unified --protocols hid
.\nearcast.exe --profile unified --protocols hid,airplay,webcast --airplay-password
.\nearcast.exe --profile unified --protocols none
```

Omitted protocols do not start. `none` keeps the UI/control host available with all
casting receivers disabled. Startup overrides are temporary until an explicit
field save; direct EXE startup still uses saved profile, then legacy. Control defaults to loopback in both profiles.
Do not combine Unified with legacy `--source`, capture/backend or HID diagnostics options.

The script-tools launcher also supports:

```bat
Run-NearCast.bat -r -path C:\path\to\build -protocols "airplay,webcast" --airplay-password
Run-NearCast.bat -r -path C:\path\to\build -protocols hid
Run-NearCast.bat -r -path C:\path\to\build -protocols none
Run-NearCast.bat -r -lan -path C:\path\to\build -protocols "hid,airplay,webcast" --airplay-password
```

`-protocols` selects Unified and omits incompatible legacy defaults. `-unified`
selects the profile and honors saved protocol choices/build defaults. Unspecified
capacity/layout/audio overrides stay empty, so selecting protocols does not undo
other persisted P1 fields. The BAT selects Unified even without arguments;
`-legacy` explicitly selects the old host and `-legacy -d` enables its HID diagnostics.
Direct EXE startup can still use a saved profile. Unified also enables
the launcher's native dependency-path setup for HID-only/WebCast-only/none.

Fresh Unified defaults are `--capacity 1 --layout auto-fit-content --audio-control
manual --audio-mix exclusive`. Protocols default to all three. The settings store
is selected by `--settings-file`; explicit options win over saved fields, which win
over these defaults. Old `--presentation-*` option names remain aliases. Manual
audio requires an explicit per-route enable through the UI or control plane.

Legacy local ControlPlane:

```powershell
.\build\Release\nearcast.exe --log --source all
```

LAN control for Unified (explicit opt-in; legacy supports the same bind options):

```powershell
.\build\Release\nearcast.exe --profile unified --control-lan
.\build\Release\nearcast.exe --profile unified --control-bind 0.0.0.0 --control-port 7020
```

When using LAN mode, connect to the real LAN IP printed by NearCast, such as
`ws://192.168.1.20:7020/`. Do not use `ws://0.0.0.0:7020/`.

## Run The Debugger

Install dependencies:

```powershell
npm install
```

Run as a web app for quick frontend debugging:

```powershell
npm run dev
```

Run as a Tauri desktop app:

```powershell
npm run tauri:dev
```

Build frontend assets:

```powershell
npm run build
```

Build a desktop bundle:

```powershell
npm run tauri:build
```

## Current Templates

Unified additions:

- `cast.getControlCapabilities`
- `cast.getStatus` with `controlVersion: 1` and `include: ["unifiedControl", "presentationSettings"]`
- `cast.stopPresentation`
- `cast.setSessionAudioEnabled` (explicit enable / disable)
- `cast.getControlOperation`
- `cast.setPresentationSettings`: layoutMode, audioControlMode, audioMixMode,
  capacity, enabledProtocols, profileHint, each with exactly one patch field

Legacy templates remain available:

- `cast.getStatus`
- `cast.getSession`
- `cast.stopSession`
- `cast.getAirPlayName`
- `cast.setAirPlayName`
- `cast.getAudio`
- `cast.setAudio`
- `cast.setMuted`
- `cast.setAudioDelay`
- `cast.getPinCodeConfig`
- `cast.setPinCodeConfig`
- `cast.setPinCode`
- `cast.getWindowState`
- `cast.setWindowState`
- `cast.getBackendStatus`
- `cast.restartBackend`
- `cast.getFlowControlState`
- `cast.setRenderFps`
- `cast.setVideoStreamParams`
- `cast.setFlowPolicy`

`cast.setVideoStreamParams` accepts `{ "frameRate": 10 }` for the HID
encoder. On an active stream, NearCast closes and reopens the audio and video
streams together; expect a short media interruption and observe
`cast.flowControlChanged` for `closing`, `opening`, and the final state. The
separate reset template sends `{ "resetFields": ["frameRate"] }`; use reset
before setting the same value again when a forced test cycle is required.

## Unified workflow

1. Connect to the chosen test receiver. The debugger reads capabilities and one
   combined P0/P1 snapshot. It shows the receiver's actual protocol version; the
   local P0/P1 input is an unpublished development snapshot, not a released v0.18.0.
2. Select an occupied **Exact presentation target**, then select stop/enable/disable.
   The editor receives the complete session/slot/binding/lifecycle fence and a fresh
   command UUID. A removed target never silently selects a replacement occupant.
3. Every mutation is prepared only. Press **Send edited request** explicitly.
   Sending the unchanged editor again retains its command ID for a deliberate
   dedup probe; preparing a new request creates a new command ID. Merely selecting
   a stop/restart template does not send a mutation.
4. For settings, choose one field and a JSON value, explicitly choose **Persist
   this field**, then prepare/send. Templates default to `persist: false`; the
   setting form checkbox controls form-prepared requests. The expected settings
   revision is copied as a decimal string, without Number conversion.
5. Use the eye button to query the last operation. P1 operation progress is RPC-only.
   Inspect `settingsResult` as well as top-level state: `applied` is an operation
   terminal state, while `applicationStatus: pendingRestart` remains a next-start
   configuration. The debugger never restarts or exits the receiver.
6. Expand **Atomic state, settings & operation** to compare configured, applied,
   activeStartup, persistedValues, pendingRestart, unsaved/unapplied fields,
   storage/storeRevision, lockedFields and applicationIssues.

Feature events are logged, invalidate the cached state, and trigger a bounded
re-read of the combined snapshot. The debugger does not paint partial event groups
as committed state. Both control and settings sequence barriers must cover events
observed while the request was in flight. After reconnect it probes capabilities
and reloads state; it never replays writes. Unknown/expired/cross-runtime outcomes
remain unknown, with the original query identity retained in memory.

An old receiver may reject the capability probe; legacy templates and Raw JSON
still work. Raw JSON intentionally permits protocol-negative probes. Actual audio
output still follows receiver policy; an enabled intent or growing counters do
not establish normal sound or video.

Validation: `npm test`, `npm run build`, `npm run tauri:build -- --no-bundle -- --locked`.
The local integration uses an isolated all-disabled receiver, not a user's active casting process.
`NEARCAST_ISOLATED_EXE` selects that independent App. For hosted machines without
an audio output device, set `NEARCAST_SYNTHETIC_HOST_FIXTURE` to the built
`UnifiedControlHostIntegrationTest.exe`: this exercises the real shared host,
store and AXTP endpoint with synthetic media sinks. `NEARCAST_PACKAGED_RUNTIME=1`
copies only the package's public runtime into a fresh fixture directory and
removes SDK paths. Synthetic-host results and actual product-output App results
are printed separately; neither asserts physical audio/video quality.

## Environment notes

- The ControlPlane currently has no authentication; keep LAN mode on trusted networks.
- This machine must have Rust and Cargo installed and available on `PATH` before
  `npm run tauri:dev` or `npm run tauri:build` can run.

### WebCast backend state

The debugger discovers `webcastBackend` using `cast.getControlCapabilities`, then
queries `cast.getWebCastBackendState` and consumes `cast.webcastBackendChanged`.
The new-join backend, cloud room, local listener and existing peer counts are
shown separately. Freshness is explicit; an older receiver is displayed as
unsupported. Snapshot/event races, sequence gaps, overflow and runtime changes
require independent resynchronization and never replay mutations. Use Refresh
if bounded automatic resync attempts were exhausted.

The WebCast request templates also include an explicit combined status section.
See [the product contract](../docs/WEBCAST_BACKEND_CONTROL.md). This observation
surface contains no pair codes, URLs, credentials or SDP/ICE and is not a media
quality diagnosis.
