# NearCast Touchback and Canvas AXTP Registration Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Register the approved NearCast presentation, Touchback control-plane, and canonical Touch stream contracts in AXTP, generate the locked runtime artifacts, and provide the Axent/NearCast bindings needed for WebCast first and HID relay later.

**Architecture:** AXTP owns the normative registry, schema facts, stream payload contract, and conformance vectors. cpp-runtime consumes a released AXTP spec and owns generated wire/schema facts; Axent exposes product-neutral public contracts and adapters; NearCast owns cast policy, per-target fencing, WebCast DataChannel adaptation, UI, and the later NA20/NT10 product integration. WebCast and HID use the same `input.stream` semantics, while only the transport adapter changes.

**Tech Stack:** YAML AXTP registry, TypeScript AXTP generator, generated JSON/Markdown/MCP/test vectors, C++ cpp-runtime and Axent contracts, NearCast C++/WebCast implementation, Windows tests.

**Spec:** `docs/superpowers/specs/2026-11-02-nearcast-touchback-unified-protocol-design.md`

## Global Constraints

- Use AXTP `input` domain (`0x0A`) for the stream contract; do not create a `touch` domain.
- Register exactly `input.openStream` and `input.closeStream`; select the business stream with `streamKind=touchback`.
- Register capability `input.stream`; its format list includes `touch-batch-v1` and its input mode list includes `touch` and `mouse`.
- Keep the AXTP v1 STREAM header at 16 bytes, big-endian: `streamId:uint32`, `seqId:uint32`, `cursor:uint64`.
- Put TouchBatch payload after that standard header; never create a private replacement STREAM header or a second WebRTC-only Touch header.
- Use ordered/reliable transport and sequence/epoch/generation fencing; do not add per-frame application ACKs.
- Preserve `down`, `up`, and `cancel` ordering; moves may be coalesced, and queue overflow must force reset/release and a new epoch.
- AirPlay does not advertise or send Touchback data.
- Do not introduce `STALE_TARGET` or `STALE_GEOMETRY` error codes in this change; use registered common errors with diagnostic details unless governance separately approves new codes.
- Do not hand-edit `contract/protocol/axtp.protocol.yaml`, `contract/generated/**`, `contract/mcp/**`, or `contract/test-vectors/**`.
- NearCast production code must use Axent contracts/adapters and must not include cpp-runtime generated IDs or headers.
- Do not overwrite unrelated NearCast working-tree changes.

## Review Focus

- **Global uniqueness and stable allocation:** new IDs and domain-local bit offsets must not collide with existing facts; source validation must prove this.
- **Input stream fencing:** a batch with an old stream, epoch, canvas token, geometry token, target generation, or sequence gap is dropped and causes fail-safe reset behavior.
- **Binary wire compatibility:** the golden TouchBatch vector must show the 16-byte AXTP header followed by big-endian `touch-batch-v1` bytes, including CRC coverage.
- **Control-plane separation:** `accepted=true` must not imply `effectiveEnabled=true` or `modeState=active`; local and launcher gates remain independently observable.
- **Transport/profile boundaries:** WebCast DataChannel carries the same binary stream semantics; AirPlay has no Touchback capability; WebSocket JSON remains RPC-only.

---

### Task 1: Freeze the approved AXTP proposal and adoption record

**Files:**
- Modify: `third_party/axent/third_party/axtp/workspace/protocol/input/input.stream.md` (create)
- Modify: `third_party/axent/third_party/axtp/workspace/protocol/cast/cast.presentation.md` (create)
- Modify: `third_party/axent/third_party/axtp/workspace/protocol/cast/cast.touchback.md` (create)
- Modify: `third_party/axent/third_party/axtp/specs/30-registry.md` only if the existing input-domain allocation rule needs an explicit adoption note
- Modify: `third_party/axent/third_party/axtp/specs/40-codec.md` only if the standard STREAM-payload and binary schema rule needs clarification

**Interfaces:**
- Consumes: the approved NearCast unified design document.
- Produces: reviewed AXTP domain-feature drafts with no unresolved naming, domain, byte-order, or stream-header blockers.

- [ ] **Step 1: Write the formal proposal drafts**

  Record the exact accepted names, scope, stream direction, target/generation fencing, canvas tokens, touch/mouse negotiation, reset semantics, AirPlay exclusion, and the standard 16-byte STREAM header boundary. Keep long-press gesture policy in the NearCast product layer and keep NA20/NT10 relay behavior as adapter responsibilities.

- [ ] **Step 2: Add the adoption record**

  Mark the approved sections as ready for adoption and record that the following numeric allocations are reserved for this change: `input` methods `0x0A01`/`0x0A02`, capability `0x0A01`; `cast` methods `0x1615`–`0x161B`, events `0x160D`–`0x160E`, capabilities `0x1608`–`0x1609`. These values are not changed after generation.

- [ ] **Step 3: Validate draft readiness**

  Run the AXTP draft/status checks and confirm there are no `[REVIEW-BLOCKER]`, `[REVIEW-FIX]`, or unresolved `[REVIEW-ASK]` facts in the adopted sections.

- [ ] **Step 4: Commit the proposal-only boundary**

  Commit only the AXTP proposal/spec changes with a message such as `docs(axtp): adopt nearcast touchback and canvas proposal`.

### Task 2: Register the canonical `input.stream` Touchback contract

**Files:**
- Create: `third_party/axent/third_party/axtp/contract/registry/domains/input/domain.yaml`
- Modify: `third_party/axent/third_party/axtp/contract/registry/core/domain_registry.yaml` only to preserve/document the existing `0x0A -> input` allocation if the adoption validator requires it
- Modify: `third_party/axent/third_party/axtp/contract/registry/error/error_code.yaml` only if source validation proves a required existing error is missing; do not add stale-target codes in this task

**Interfaces:**
- Consumes: `input.stream` proposal and AXTP registry/codec rules.
- Produces: generated-ready `input.openStream`, `input.closeStream`, `input.stream`, and all named control schemas.

- [ ] **Step 1: Define `input.openStream` at `0x0A01`, `bitOffset: 0`**

  Bind request schema `InputOpenStreamParams` and response schema `InputOpenStreamResult`. The request fields, in stable field-ID order, are: `controlVersion` `0x01` uint32 required; `runtimeInstanceId` `0x02` string required; `target` `0x03` object required; `streamKind` `0x04` enum required and restricted to `touchback`; `format` `0x05` enum required and restricted to `touch-batch-v1`; `preferredMode` `0x06` enum optional (`touch` default, `mouse`); `supportedModes` `0x07` array<string> required; `canvasRevision` `0x08` string required; `geometryRevision` `0x09` string required; `canvasToken` `0x0A` uint32 required; `geometryToken` `0x0B` uint32 required; `maxBatchEvents` `0x0C` uint16 optional; `maxFrameBytes` `0x0D` uint32 optional; `maxContacts` `0x0E` uint16 optional; `modeRequirement` `0x0F` enum optional (`preferred`/`required`); `commandId` `0x10` string required. The response fields are `streamId` `0x01` uint32 required, `epoch` `0x02` uint32 required, `acceptedMode` `0x03` enum required, `format` `0x04` enum required, `canvasToken` `0x05` uint32 required, `geometryToken` `0x06` uint32 required, `maxBatchEvents` `0x07` uint16 optional, `maxFrameBytes` `0x08` uint32 optional, `maxContacts` `0x09` uint16 optional, `revision` `0x0A` string required, and `accepted` `0x0B` bool required.

- [ ] **Step 2: Define `input.closeStream` at `0x0A02`, `bitOffset: 1`**

  Bind request schema `InputCloseStreamParams` and response schema `InputCloseStreamResult`. Request fields: `controlVersion` `0x01` uint32 required, `runtimeInstanceId` `0x02` string required, `target` `0x03` object required, `streamKind` `0x04` enum required (`touchback`), `streamId` `0x05` uint32 required, `epoch` `0x06` uint32 required, `reason` `0x07` enum optional, `finalSeqId` `0x08` uint32 optional, `commandId` `0x09` string required. Result fields: `streamId` `0x01` uint32 required, `epoch` `0x02` uint32 required, `closed` `0x03` bool required, `alreadyClosed` `0x04` bool optional default false, and `revision` `0x05` string required.

- [ ] **Step 3: Define target and capability schemas**

  Add `InputStreamTarget` with `sessionId`, `sessionGeneration`, `slotId`, `bindingGeneration`, and `lifecycleGeneration` fields; add `InputStreamCapability` with fixed capability name `input.stream`, direction `receiver_to_source`, formats, input modes, reliability, and numeric limits. Keep generation values as decimal strings where the control-plane contract already requires decimal-string revisions.

- [ ] **Step 4: Document `touch-batch-v1` as an opaque STREAM business payload**

  Add the exact payload contract to the proposal and registry descriptions: payload header is 28 bytes, every multibyte field is big-endian, event records are 16 bytes, CRC excludes the outer 16-byte AXTP STREAM header, and `reset` is an ordered/idempotent control frame. The registry must describe the format and references without changing AXTP `payloadTypes.STREAM` or its header.

- [ ] **Step 5: Bind errors and capability**

  Use `SUCCESS`, `NOT_SUPPORTED`, `PERMISSION_DENIED`, `INVALID_ARGUMENT`, `INVALID_STATE`, `BUSY`, `STREAM_NOT_FOUND`, `STREAM_CLOSED`, and `UNAVAILABLE` as applicable. Put stale target/geometry details in the response/event diagnostic fields rather than adding new error IDs.

- [ ] **Step 6: Run source validation and inspect the allocation diff**

  Run `pnpm --dir tooling/generators build`, `pnpm --dir tooling/generators test`, and `pnpm --dir tooling/generators validate:sources`. Confirm the input domain high byte, method IDs, bit offsets, schema field IDs, and references are all accepted before moving on.

- [ ] **Step 7: Commit the input registry**

  Commit only the input-domain adoption with a message such as `feat(axtp): register input touchback stream`.

### Task 3: Register cast Canvas and Touchback ControlPlane contracts

**Files:**
- Modify: `third_party/axent/third_party/axtp/contract/registry/domains/cast/domain.yaml`
- Create or modify: `third_party/axent/third_party/axtp/workspace/protocol/cast/cast.presentation.md`
- Create or modify: `third_party/axent/third_party/axtp/workspace/protocol/cast/cast.touchback.md`

**Interfaces:**
- Consumes: `input.stream` target, revision, and mode semantics from Task 2.
- Produces: cast control-plane methods/events/capabilities that Launcher and NearCast can use without product-private IDs.

- [ ] **Step 1: Append methods with stable IDs and bit offsets**

  Add `cast.getPresentationSettings` `0x1615`/20, `cast.setPresentationSettings` `0x1616`/21, `cast.getTouchbackState` `0x1617`/22, `cast.setTouchbackEnabled` `0x1618`/23, `cast.setTouchbackMode` `0x1619`/24, `cast.setTouchbackResolutionPreference` `0x161A`/25, and `cast.getControlCapabilities` `0x161B`/26. `cast.getStatus` remains the shared snapshot method and gains only schema support for `presentationSettings`/`touchback` sections.

- [ ] **Step 2: Append events and capabilities**

  Add `cast.presentationSettingsChanged` `0x160D`/12 and `cast.touchbackChanged` `0x160E`/13. Add `cast.presentation` capability `0x1608` and `cast.touchback` capability `0x1609`, each with a named capability schema. `cast.touchback` must explicitly list supported protocols and exclude AirPlay from Touchback support.

- [ ] **Step 3: Define canvas schemas**

  Add schemas for `CastPresentationSettings`, `CastPresentationSettingsPatch`, `CastPresentationSettingsResult`, and `CastPresentationSettingsChangedEvent` with stable field IDs for `canvasMode`, base/max width and height, `settingsRevision`, `canvasRevision`, transition, configured/applied canvas, and diagnostic reason. Validation must encode adaptive/fixed defaults and maximums from the approved spec.

- [ ] **Step 4: Define per-target Touchback schemas**

  Add schemas for target identity, state, viewport/geometry, capability result, enable/mode/resolution requests and results, `CastTouchbackState`, and `CastTouchbackChangedEvent`. Preserve the three independent states (`receiverOptIn`, `controllerRequested`, `effectiveEnabled`), negotiated/requested mode, resolution state, revision, canvas revision, and geometry revision. The `accepted` result flag means owner-lane acceptance only.

- [ ] **Step 5: Define capability discovery response**

  `cast.getControlCapabilities` returns the registered `cast.presentation` and `cast.touchback` sections, while `cast.getStatus(include=...)` remains the reconnect/event-loss snapshot path. Do not add a second unregistered capability-discovery mechanism.

- [ ] **Step 6: Validate cross-domain references and errors**

  Run source validation and verify all event, capability, schema, and error references resolve to registered facts. Check that no method/event/capability ID or bit offset is reused.

- [ ] **Step 7: Commit cast registry changes**

  Commit with a message such as `feat(axtp): register cast presentation and touchback control`.

### Task 4: Generate AXTP Protocol IR, artifacts, vectors, and conformance cases

**Files:**
- Modify by generator: `third_party/axent/third_party/axtp/contract/protocol/axtp.protocol.yaml`
- Modify by generator: `third_party/axent/third_party/axtp/contract/generated/**`
- Modify by generator: `third_party/axent/third_party/axtp/contract/mcp/**`
- Modify by generator: `third_party/axent/third_party/axtp/contract/test-vectors/**`
- Modify by generator: `third_party/axent/third_party/axtp/tooling/generators/src/__snapshots__/**`
- Create: `third_party/axent/third_party/axtp/conformance/cases/input/touchback_stream_open.yaml`
- Create: `third_party/axent/third_party/axtp/conformance/cases/input/touchback_stream_close.yaml`
- Create: `third_party/axent/third_party/axtp/conformance/cases/input/touchback_stream_data.yaml`
- Create: `third_party/axent/third_party/axtp/conformance/cases/cast/touchback_control_plane.yaml`
- Create: `third_party/axent/third_party/axtp/conformance/cases/cast/touchback_geometry_fence.yaml`
- Create: `third_party/axent/third_party/axtp/conformance/cases/cast/presentation_canvas_transition.yaml`
- Modify: `third_party/axent/third_party/axtp/conformance/manifest.yaml`

**Interfaces:**
- Consumes: registry YAML from Tasks 2–3.
- Produces: generated protocol facts and machine-checkable cases consumed by cpp-runtime, Axent, and NearCast.

- [ ] **Step 1: Build and test the generator**

  Run `pnpm --dir tooling/generators build` and `pnpm --dir tooling/generators test`; failures must be fixed in source YAML or generator code, never in generated output.

- [ ] **Step 2: Generate and validate all artifacts**

  Run `pnpm --dir tooling/generators validate:sources`, `pnpm --dir tooling/generators generate`, and `pnpm --dir tooling/generators validate:protocol`. Confirm the generated method/event/capability/schema registries contain the exact `input.*` and `cast.*` names and IDs.

- [ ] **Step 3: Add binary golden vectors**

  Add vectors for a TouchBatch containing down/move/up, a reset frame, CRC failure, an old geometry token, and a sequence gap. Assert the outer header prefix is `streamId:uint32 BE + seqId:uint32 BE + cursor:uint64 BE`, and that the TouchBatch fields are also BE.

- [ ] **Step 4: Add conformance cases**

  Cover open negotiation (touch preferred, mouse fallback, required mouse rejection), close/reset idempotence, no per-frame ACK, ordered down/up/cancel, move coalescing, stale target/geometry diagnostics, dual gate state reporting, canvas transition fencing, and AirPlay capability exclusion. Register the cases under the stream/capability/event profiles that actually execute them.

- [ ] **Step 5: Check generated drift and commit**

  Run the AXTP generated-drift check, `git diff --check`, and targeted JSON/Markdown assertions. Commit the generated and conformance changes with `feat(axtp): generate touchback protocol artifacts`.

### Task 5: Bind the released AXTP facts into cpp-runtime and Axent

**Files:**
- Modify: `third_party/axent/third_party/axtp-cpp-runtime/AXTP_SPEC.lock.yaml` through the repository's release/lock workflow
- Generated by runtime generator: `third_party/axent/third_party/axtp-cpp-runtime/include/core/protocol/generated/**`
- Generated by runtime generator: `third_party/axent/third_party/axtp-cpp-runtime/generated/axtp_generated_manifest.json`
- Modify: `third_party/axent/include/axent/control/control_contract.hpp` and corresponding implementation only for product-neutral contract types
- Modify: `third_party/axent/include/axent/media/**` and corresponding implementation only where the existing media/session abstraction needs a generic input-stream contract
- Modify: `third_party/axent/tests/**` for contract and generated-registry coverage

**Interfaces:**
- Consumes: released AXTP spec tag/commit and generated registry from Task 4.
- Produces: public Axent contracts with no `axtp::*` or cpp-runtime types in public headers, plus private adapter/provider bindings for `input.openStream`/`input.closeStream`.

- [ ] **Step 1: Publish or select a released AXTP spec revision**

  Do not bind cpp-runtime to a detached AXTP checkout or `main`; create/select the released spec tag containing Tasks 2–4 and record its exact commit.

- [ ] **Step 2: Upgrade and verify the runtime lock**

  Run the runtime lock upgrade script with the released tag, regenerate runtime outputs through the runtime generator, and run lock/version/generated checks. Do not hand-edit generated C++ headers.

- [ ] **Step 3: Add product-neutral Axent stream contracts**

  Represent target identity, stream open/close negotiation, accepted mode, epoch, canvas/geometry tokens, and reset diagnostics using Axent-owned types. Keep Touchback naming out of Axent Core where a generic input-stream type is sufficient; product policy stays in NearCast.

- [ ] **Step 4: Add conformance and boundary tests**

  Test generated method lookup, schema validation, big-endian STREAM header handling, public-header dependency boundaries, and no direct NearCast/cpp-runtime exposure.

- [ ] **Step 5: Commit runtime/Axent binding separately**

  Keep the spec-lock update, generated runtime output, and Axent contract changes reviewable as separate commits or a clearly scoped integration commit.

### Task 6: Implement NearCast ControlPlane, WebCast adapter, and per-route fencing

**Files:**
- Modify: existing NearCast cast ControlPlane/handler files identified by the generated contract lookup
- Create or modify: WebCast receiver DataChannel stream adapter and TouchBatch codec files
- Create or modify: presentation canvas/revision and per-target Touchback owner files
- Modify: NearCast tests for dual gates, mode switching, geometry fencing, reset, and AirPlay exclusion
- Do not modify: unrelated logging/audio-analysis worktree files

**Interfaces:**
- Consumes: Axent generic input-stream contract and generated AXTP facts from Task 5.
- Produces: receiver-side `cast.*` methods/events, per-target `input.openStream`/`input.closeStream`, WebCast binary DataChannel mapping, and local UI gate behavior.

- [ ] **Step 1: Add the owner lane and state model**

  Implement `receiverOptIn` and `controllerRequested` as independent state, compute `effectiveEnabled`, fence by complete target identity/generation, and publish `accepted` versus effective/negotiated state separately.

- [ ] **Step 2: Add canvas settings and geometry revisions**

  Implement fixed/adaptive validation, settings CAS, canvas rebuild/keyframe transition state, atomic applied revision, per-target geometry revision, and old-canvas preservation on failure.

- [ ] **Step 3: Implement TouchBatch codec and DataChannel mapping**

  Encode/decode the standard 16-byte AXTP STREAM header plus `touch-batch-v1` payload in big-endian order, validate length/magic/version/CRC/tokens, coalesce only moves, and reset on gap/overflow/timeout.

- [ ] **Step 4: Implement mode negotiation and switching**

  Prefer touch by default; allow explicit required mouse through ControlPlane; switch only by fence → reset → close → open → new epoch. AirPlay never opens the stream.

- [ ] **Step 5: Implement the left-corner receiver UI gate**

  Make the UI toggle only `receiverOptIn`; keep top bar/overlay local UI behavior independent and ensure focus loss, hide/minimize, disconnect, and shutdown release contacts/buttons.

- [ ] **Step 6: Run NearCast Windows tests and boundary checks**

  Run the affected Windows target/tests, the NearCast/Axent boundary checks, `git diff --check`, and a clean recursive checkout validation. Add a diagnostic that makes failed mode negotiation or injection distinguishable from a disabled gate.

### Task 7: Implement NA20 relay and NT10 Touch-to-HID endpoint

**Files:**
- Modify: NA20 transport relay implementation and tests
- Modify: NT10 input/HID endpoint implementation and tests
- Create or modify: device-chain conformance fixture for `receiver -> NA20 -> NT10`

**Interfaces:**
- Consumes: canonical `input.stream` envelope and TouchBatch payload from Task 5.
- Produces: ordered transparent relay and Windows HID injection with release-on-failure semantics.

- [ ] **Step 1: Relay the envelope unchanged**

  Preserve stream ID, sequence, cursor, epoch, tokens, phase, buttons, modifiers, wheel, and reset/close ordering; never remap coordinates in NA20.

- [ ] **Step 2: Validate and map at NT10**

  Validate generation/epoch/sequence/CRC, map normalized coordinates through the negotiated canvas, synthesize release reports on reset/timeout/disconnect/gap, and expose bounded diagnostics.

- [ ] **Step 3: Verify no application ACK path exists**

  Test that control open/close/reset are acknowledged through their RPC/control results while ordinary TouchBatch packets do not create per-frame ACK traffic.

### Task 8: Tauri sender integration and end-to-end verification

**Files:**
- Modify: `nearcast desktop tx` / Tauri sender WebCast control path in the adjacent sender worktree
- Modify: sender tests for capability discovery, first-trust binding, per-route selection, mode negotiation, and WebCast DataChannel binary framing
- Create: end-to-end test/runbook under NearCast docs for WebCast and HID relay bring-up

**Interfaces:**
- Consumes: NearCast receiver ControlPlane and WebCast adapter from Task 6.
- Produces: authenticated sender-side control, explicit target selection, and end-to-end verification evidence.

- [ ] **Step 1: Discover and bind a receiver**

  Use the unified NearCast mDNS service and capability metadata; require first-use fingerprint confirmation and persist the approved fingerprint for later control. Discovery never grants permission by itself.

- [ ] **Step 2: Drive the dual gate and mode controls**

  Send `cast.setTouchbackEnabled`, `cast.setTouchbackMode`, and resolution preference per selected target, render `cast.touchbackChanged`, and distinguish accepted/active/unavailable states.

- [ ] **Step 3: Send the canonical WebCast stream**

  Open the control DataChannel with the negotiated `input.openStream`, send binary TouchBatch packets with the standard header, and close/reset safely on route changes.

- [ ] **Step 4: Execute the full acceptance matrix**

  Run single-route and dual-route WebCast, local/remote gate combinations, touch/mouse fallback and required-mode failure, canvas resize/rotation/mirror/fitting, stale target/geometry, disconnect/reconnect, queue overflow, AirPlay exclusion, and the NA20/NT10 relay path. Capture generated registry version, vector results, Windows test output, and clean-checkout validation.

---

## Self-review

- **Spec coverage:** Canvas settings and transitions are covered by Tasks 3, 4, and 6; dual-gate and per-target Touchback state by Tasks 3, 4, and 6; canonical stream/header/payload semantics by Tasks 2, 4, 6, and 7; NA20/NT10 relay by Task 7; Tauri/WebCast discovery and control by Task 8; AirPlay exclusion and no application ACKs by Tasks 2, 4, 6, 7, and 8.
- **Step scan:** Each task starts with exact files and interfaces, then separates source edits, generation, conformance, runtime binding, and product implementation into independently reviewable checks.
- **Type consistency:** `InputOpenStreamParams`/`Result`, `InputCloseStreamParams`/`Result`, `InputStreamTarget`, `input.stream`, `cast.*` state/event names, `streamId`, `epoch`, `canvasToken`, and `geometryToken` are reused consistently across tasks.
- **Review focus coverage:** Global allocation is checked in Tasks 2–4; fencing in Tasks 4, 6, and 7; binary vectors in Task 4; control-plane acceptance semantics in Tasks 3, 4, and 6; transport boundaries in Tasks 4, 6, and 8.
- **Proportion:** The plan fixes IDs, schema names, field IDs, byte order, test cases, and ownership boundaries while leaving implementation bodies to the executor.

## Verification commands

At the AXTP stage:

```text
pnpm --dir tooling/generators build
pnpm --dir tooling/generators test
pnpm --dir tooling/generators validate:sources
pnpm --dir tooling/generators generate
pnpm --dir tooling/generators validate:protocol
tooling/scripts/check-generated-drift.sh
git diff --check
```

At the runtime/Axent/NearCast stages, also run the affected Windows target/test, the AXTP/Axent/NearCast boundary checks, runtime spec-lock/generated-version checks, conformance runner, and clean recursive checkout validation required by the repository instructions.
