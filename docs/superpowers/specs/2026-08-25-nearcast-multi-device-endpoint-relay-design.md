# NearCast Multi-device Endpoint Relay Design

**Date:** 2026-08-25

## Goal

Make NearCast an Endpoint-aware multi-device product host while keeping the
dependency direction:

```text
NearCast product host -> Axent protocol bus -> axtp-cpp-runtime
```

The embedded integration is entirely in-process C++.  The only WebSocket in
this design is the external native AXTP ControlPlane.

## Non-goals and fixed boundaries

- Do not add an in-process loopback WebSocket.
- Do not add an RFC JSON-RPC 2.0 NearCast client or codec.
- Do not construct `{sid, op, m?, d}` in NearCast production code.
- Do not include runtime headers or expose `axtp::*` from NearCast.
- Do not add `endpoint.list`, change the AXTP registry, or advance the
  `spec/v0.15.0` lock for this feature.
- Do not move selection, rendering, privacy, retry, AirPlay arbitration, or
  multi-device media policy into Axent.
- Do not merge the NearCast feature branch into `main`.

## Dependency pins

The final NearCast gitlink must point to the reviewed Axent integration commit.
That Axent commit contains:

- the ordinary merge of the codec adaptation work containing `6e326b6`;
- `AxentHost::refresh_devices()`;
- `AxentHost::call_endpoint()`;
- Endpoint identities on `control::ControlRequest`;
- the deferred `AxtpControlEndpoint` Host bridge;
- a gitlink to the reviewed runtime deferred-completion commit.

The runtime continues to lock `spec/v0.15.0`.  Its implementation may carry an
opaque transport reply target, but that target is not wire Endpoint metadata
and is not visible through Axent or NearCast public interfaces.

## Process architecture

```text
external controller
    |
    | AXTP WebSocket JSON: {sid, op, m?, d}
    v
NearCast ControlPlane
    |
    +-- embedded Axent AxtpControlEndpoint
    |      +-- synchronous NearCast cast.* handlers
    |      `-- deferred device Endpoint routes
    |              `-- AxentHost::call_endpoint()
    |
    `-- EmbeddedAxentSource
           +-- AxentHost::refresh_devices()
           +-- session/media public contracts
           `-- AxentHost::call_endpoint() for active device control
```

`AxtpControlEndpoint` owns `sid`, `op`, request correlation, response emission,
and `m.src/m.dst` reversal.  NearCast handlers see only Axent public request
and result types.

## Installation identity and golden-image production

NearCast uses:

```text
persistentInstallationId = UUID
endpointKey = app:com.mostormlabs.nearcast:<UUID>
sourceEndpointId = axent::axtp_endpoint_id_from_key(endpointKey)
```

NearCast must not generate this identity while a golden image is being built.
The production lifecycle is therefore explicit:

```text
install NearCast into golden image
    -> leave machine-wide state unprovisioned (no UUID file)
seal/capture image
clone image to each machine
per-machine OOBE/deployment invokes identity provision
NearCast loads the provisioned identity and starts
```

The identity is stored machine-wide below
`%ProgramData%\Mostorm Labs\NearCast\identity`.  Normal application startup is
read-only with respect to identity creation:

- missing identity means `unprovisioned` and fails closed;
- malformed, truncated, or inconsistent identity means `corrupt` and fails
  closed;
- ordinary upgrade never deletes or rotates the identity;
- WebSocket reconnect, process restart, `sid`, selected device, USB path, and
  parent Agent do not affect it;
- an explicit per-machine provisioning command uses create-new/atomic publish;
  concurrent provisioners reload the winning file;
- explicit reprovisioning is a separately named administrative operation and
  is never an automatic recovery path.

The UUID is product persistence data.  Only Endpoint canonicalization is
delegated to the public Axent facade; NearCast does not implement the Endpoint
hash.

## Device inventory and stable keys

NearCast consumes `AxentHost::refresh_devices()` / `discover_devices()` and
uses this key function:

```text
if snapshot.endpoint_id is non-empty:
    key = snapshot.endpoint_id
else:
    key = legacy:<snapshot.adapter>:<snapshot.id>
```

A legacy key is process/provider-local.  It is shown as unstable and is not
persisted as a cross-restart selection.  NearCast never creates an Endpoint
from serial number, device ID, HID path, or random data.

For every key the product inventory retains a `DeviceContext` containing:

- the latest `DeviceSnapshot` and online state;
- stable/legacy identity classification;
- selection state and selection reason;
- session/lease summary;
- reconnect state and counters;
- media/lifecycle summary;
- last control request/result correlation visible to the product;
- per-device transport diagnostics;
- last error and diagnostic history.

The renderer remains a single selected-device product resource.  Resource
ownership for its active lease/subscriptions can remain in the selected media
path, but state is projected into the matching `DeviceContext`; switching or
disconnecting one key must not erase another key's context.

## Filtering and selection

Candidates are first filtered by the configured NearCast HID product selector
(VID/PID and any configured serial/path/usage constraints already passed to
Axent).  Selection order is:

1. a saved stable Endpoint that is still an eligible online candidate;
2. otherwise the first eligible candidate returned by the Axent inventory;
3. never `front()` from unrelated adapter/HID discovery results.

When multiple NA20 devices match the configured NA20 VID/PID and no saved
selection exists, selecting the first NA20 at startup is intentional.  After
initialization, hotplug policy is different: a genuinely newly-online
eligible Endpoint is the preferred candidate.  If the product is idle, NearCast
switches to that newest candidate immediately through the normal single-lease
handoff.  If HID media is active, NearCast keeps the current selected key,
lease and renderer, records the newest candidate as a pending selection, and
applies it only after the confirmed product terminal boundary
(`source_disconnected`, `cast.stopSession`, or media lifecycle terminal/closed).
No fixed timeout is used.  If the selected Endpoint goes offline while the
product is idle, the newest still-online eligible Endpoint is selected as a
fallback.  A selection API may still switch to another eligible key.  Only
stable Endpoint selections are persisted.

## Hotplug and media isolation

HID notifications are inventory refresh triggers, not permission to stop the
whole Host.  After `refresh_devices()`:

- an unrelated device departure only marks that context offline;
- selected-device departure tears down only its lease/subscriptions/render
  path, while AxentHost and other contexts remain intact;
- arrival/re-enumeration reconciles by Endpoint and may reacquire the selected
  device without replacing its product key;
- a newly-online device becomes the selected product key only while idle; an
  active HID cast defers the newest candidate until its terminal lifecycle
  signal, and selected-device offline falls back to the newest online key;
- legacy devices reconcile only by their explicit adapter/local composite key.

This phase intentionally keeps one active lease and one decoder/renderer
pipeline.  Selecting all devices concurrently and rendering multiple device
pipelines into one window are later phases, not part of this handoff policy.

### Future Phase 2/3 boundary

The next multi-device phase is intentionally stream-driven rather than
hotplug-driven. Every NA20 endpoint that NearCast discovers and manages is
treated as already paired and authorized. Hotplug events update endpoint
availability only; they do not directly change the visible render target.

Each endpoint may establish its own media session. A session becomes eligible
for rendering only after it is opened and has produced a first decodable key
frame. A NearCast-owned render arbiter can then make the most recently
admitted valid session the single visible render owner, while stale frames and
late lifecycle callbacks from older sessions are rejected by endpoint/session
identity and a local arbitration generation.

Phase 2 still has one visible window and one active audio output. Multi-device
simultaneous rendering and compositor layout are deferred to Phase 3. The
current Phase 1 selected-device/pending-selection hotplug policy must not run
in parallel with the Phase 2 render arbiter as competing sources of truth.

NearCast adds no global control queue.  It calls `AxentHost::call_endpoint()`;
Axent keeps aliases of one physical device FIFO and permits different physical
lanes to progress independently.

## ControlPlane routing

`cast.*` remains NearCast-owned product behavior.  A routed cast request is
accepted only when `m.dst` is empty (legacy compatibility) or equals the
installation source Endpoint.  Its response is emitted by Axent/runtime, which
reverses `m.src/m.dst`.

Standard device methods selected for product exposure are registered with
`AxtpControlEndpoint::register_endpoint_handler()`.  The handler converts the
public `control::ControlRequest` to `EndpointControlRequest` and returns the
`ControlOperationPtr` from `AxentHost::call_endpoint()` without waiting.

NearCast-originated device control uses the same public Host call with:

- `source_endpoint_id = installation source Endpoint`;
- `destination_endpoint_id = selected stable device Endpoint`.

For an eligible legacy device with no Endpoint, NearCast retains the existing
session/provider-local C++ call path.  It does not invent a destination
Endpoint.  Native AXTP messages without `m` remain valid and correlate by the
runtime request ID.

## Compatibility and failure behavior

- Existing single-device startup remains the default visible behavior.
- Existing native AXTP cast routes and metadata-free requests continue to
  work.
- Legacy devices remain controllable locally but are visibly unstable.
- Device ID and serial selectors remain distinct inside Axent; ambiguous
  namespace collisions fail closed.
- A corrupt installation identity cannot silently create a new Endpoint.
- A request with a non-empty destination not owned by the product/Host fails
  closed.

## Required evidence

Tests must prove:

- source Endpoint stability across store reload and process-style restart;
- provision concurrency and corrupt/unprovisioned fail-closed behavior;
- two devices have different stable Endpoints and independent contexts;
- default selection is the first matching NA20, not an unrelated HID device;
- destination A never reaches B;
- response ID and Endpoint reversal;
- same-physical-device FIFO and cross-device parallel completion;
- one device reconnect does not erase the other device state;
- path change preserves a stable device Endpoint;
- legacy devices receive no fabricated Endpoint;
- metadata-free request/response correlation remains valid;
- ambiguous deviceId/serialNumber selection fails closed in Axent coverage;
- NearCast boundary checks find no runtime header or `axtp::*` dependency;
- existing single-device media/control behavior does not regress.
