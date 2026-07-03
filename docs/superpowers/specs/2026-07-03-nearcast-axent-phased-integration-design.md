# NearCast Axent Phased Integration Design

Date: 2026-07-03

Project: NearCast

## 1. Goal

NearCast should integrate Axent as a third-party library and migrate toward
Axent-owned AXTP endpoint management without breaking the current production
HID/AXTP receiver path.

The migration is phased. Axent is ready to be consumed as `libaxent` for build,
session, lease, control-model, and encoded media relay integration. Axent is
not yet ready to replace NearCast's real HID/AXTP runtime path because its
current `AxtpAdapter` is still a skeleton for real device sessions.

## 2. Current Baseline

This design starts from the current NearCast branch
`codex/nearcast-clean-axtp-runtime-deps`. The branch already contains
dependency-boundary work for `IXWebSocket`, `hidapi`, and
`axtp-cpp-runtime`. That work is treated as a prerequisite for Axent
integration because Axent and NearCast both need clean ownership of concrete
AXTP transport dependencies.

NearCast currently owns the real HID/AXTP receiver path in
`src/hid/HidAxtpRuntimeHost.*`. That component opens HID transports, creates
AXTP runtime sessions, handles media stream open/close, requests keyframes,
applies HID flow policy, reports diagnostics, and feeds `MediaCore`.

NearCast `MediaCore` remains the product media layer. It owns H.264/AAC
assembly, queueing, render clock mapping, late drop, catch-up, decoder reset,
D3D11, WASAPI, overlay, and UI behavior.

Axent currently provides a usable library boundary through `AxentHost`,
per-device media leases, `MediaStreamRelay`, device/control models, and
`axentd`. Real AXTP/HID adapter ownership is deferred until Axent implements
real device discovery, session opening, stream control, and transport
diagnostics.

## 3. Architecture

NearCast should introduce a source-provider boundary before replacing any
production HID behavior.

```text
App / ControlPlane / UI
        |
        v
NearCast source contract
        |
        +-- Legacy HID source
        |     wraps existing HidAxtpRuntimeHost
        |
        +-- Embedded Axent source
        |     uses axent::AxentHost and in-process media relay
        |
        +-- Future daemon Axent source
              connects to axentd control and media data plane
```

The source contract expresses NearCast business operations, not AXTP runtime
implementation details. The first contract should cover:

- initialize and shutdown
- run loop ownership
- privacy stop
- status snapshot
- flow-control snapshot
- render FPS updates
- flow policy updates
- keyframe request
- stop session
- source coordinator callbacks
- status changed callbacks

The existing HID implementation remains production fallback until Axent's real
AXTP/HID adapter passes hardware validation.

## 4. Media Flow

The first Axent-backed path is embedded and in-process.

`EmbeddedAxentSource` owns an `axent::AxentHost`, acquires a media session, and
creates an Axent media consumer. It reads `axent::MediaFrame` values from
`AxentHost::create_media_consumer()` and converts them to NearCast media input.

Mapping rules:

- `axent::MediaKind::Video` maps to `axtp::mediahost::MediaKind::Video`.
- `axent::MediaKind::Audio` maps to `axtp::mediahost::MediaKind::Audio`.
- `stream_id`, `sequence_id`, `cursor`, and `payload` map to
  `axtp::StreamPayload`.
- `H264`, `Aac`, and `Pcm` are accepted codecs when the destination stream
  supports them.
- Unknown codecs are dropped and counted in source diagnostics.
- Axent frame flags such as keyframe, config, discontinuity, and end-of-frame
  are preserved in source diagnostics first. NearCast `MediaCore` continues to
  use its existing parser and render policy for H.264/AAC behavior.

Axent relays encoded media frames. It does not take over NearCast rendering.

## 5. Control Flow

NearCast keeps its existing `cast.*` ControlPlane in the first integration
stage.

The reason is that NearCast `cast.*` combines product state from HID, AirPlay,
PIN, audio, window state, UI behavior, and flow policy. Axent's current control
plane is a device-governance surface, not a complete replacement for NearCast
product control.

NearCast `ControlPlaneServices` should call the source contract instead of
calling `HidAxtpRuntimeHost` directly. This lets the existing HID source and
the embedded Axent source answer the same NearCast control operations while
keeping the public `cast.*` protocol stable.

Later, once Axent has a real AXTP/HID adapter, selected HID operations can be
implemented by forwarding through `AxentHost::call()` or an equivalent Axent
device/session API.

## 6. Phases

### Phase 0: Axent Third-Party Build Proof

Add Axent under `third_party/axent` and make NearCast CMake able to consume
`axent::libaxent`. This phase does not change the default HID receiver path.

Acceptance:

- `third_party/axent` is tracked as a third-party dependency.
- NearCast configure/build/test continues to work.
- Existing `nearcast` target still links and runs with the legacy HID path.
- Axent dependency options do not re-enable runtime tool dependency fetching.

### Phase 1: NearCast Source Contract

Introduce the source-provider contract and route the current HID source through
it. The concrete behavior stays the same.

Acceptance:

- `--source hid` and `--source all` preserve current behavior.
- Current ControlPlane HID methods keep their response shape.
- Existing HID diagnostics and log lines remain available.
- Tests cover that ControlPlane can talk through the source contract.

### Phase 2: Embedded Axent Mock Path

Add an optional Axent-backed source mode, such as `--source axent` or
`--hid-provider axent-embedded`. This mode uses `AxentHost` and Axent media
relay in-process. It is a development and validation path, not the production
HID default.

Acceptance:

- Tests cover Axent media frame to NearCast media payload conversion.
- Tests cover per-device media lease behavior.
- Tests cover unsupported codec/drop diagnostics.
- Default production source selection is unchanged.
- The path can run without real HID hardware by using Axent's mock device path.

### Phase 3: Axent Real HID/AXTP Adapter Replacement

After Axent implements real HID discovery, AXTP session opening, stream
open/close, keyframe request, flow policy, and transport diagnostics, NearCast
can switch production HID provider to Axent.

Acceptance:

- HID hardware smoke passes with the Axent provider.
- Long-running HID streaming is stable.
- Hotplug, sender disconnect, stop session, reconnect, and privacy stop pass.
- `cast.getFlowControlState`, `cast.setFlowPolicy`, `cast.setRenderFps`, and
  keyframe request remain behaviorally compatible.
- Legacy `HidAxtpRuntimeHost` remains available as fallback until the Axent
  provider has passed regression cycles.

### Phase 4: Axent Daemon Mode

Add a daemon provider after `axentd` exposes a stable local media data plane,
preferably shared memory or another low-latency local IPC mechanism for encoded
media frames.

Acceptance:

- NearCast does not open HID directly in daemon mode.
- NearCast acquires media leases from `axentd`.
- Encoded frames reach `MediaCore` with equivalent metadata to embedded mode.
- Slow consumers do not destabilize the physical device session.

## 7. Replacement Rule

Do not remove or downgrade `HidAxtpRuntimeHost` until Phase 3 is complete and
validated on real hardware.

Before that point, Axent integration is additive:

- Phase 0 proves build integration.
- Phase 1 creates the replacement boundary.
- Phase 2 proves embedded Axent semantics and media conversion.
- Phase 3 performs the real HID replacement.

This keeps NearCast shippable while moving AXTP endpoint ownership into Axent.

## 8. Testing Strategy

Testing should progress with the phases:

- Build-boundary tests for CMake and submodule configuration.
- Contract tests for source abstraction behavior.
- Unit tests for Axent frame conversion and unsupported codec handling.
- ControlPlane broker tests that verify source contract dispatch.
- MediaCore smoke tests using synthetic Axent frames.
- Hardware smoke only when Axent real HID support exists.

The default HID production path must remain covered during every phase.

## 9. Out Of Scope

This design does not implement:

- Immediate replacement of real HID/AXTP streaming.
- Axent daemon media IPC.
- Removal of NearCast `MediaCore`.
- Migration of AirPlay/UVC into the new source contract.
- Authentication or authorization changes to NearCast ControlPlane.

