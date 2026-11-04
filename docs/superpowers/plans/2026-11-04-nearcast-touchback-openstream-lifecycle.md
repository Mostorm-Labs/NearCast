# NearCast Touchback OpenStream Lifecycle Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task.

**Goal:** Make WebCast Touchback receiver-owned: BIND only fences a target, the receiver requests `input.openStream`, and binary input is accepted only after a validated open result.

**Architecture:** NearCast owns the per-target Touchback owner lane and sends an `axtp-control` JSON request over the authenticated WebRTC control DataChannel. The Tauri sender validates the BIND and responds to `input.openStream`/`input.closeStream`; only the receiver-side router may transition a target to active and emit `touch-batch-v1` frames. Mode switches fence/reset, close the old stream, then open a new epoch.

**Tech Stack:** C++17 NearCast WebCast host, nlohmann JSON, GStreamer WebRTC DataChannel, TypeScript/JavaScript Tauri sender, Node test runner.

**Spec:** `docs/superpowers/specs/2026-11-02-nearcast-touchback-unified-protocol-design.md` and `third_party/axent/third_party/axtp/workspace/flows/nearcast-touchback-na20-nt10.md`.

## Global Constraints

- BIND is target fencing only and never means Touchback is active.
- `input.openStream` is receiver-owned for WebCast; `input.closeStream` releases contacts/buttons before close.
- A sender-originated `cast.setTouchbackEnabled` request only asks the receiver to
  change its controller gate. The receiver validates the BIND target, performs the
  same owner-lane open/close transition, and replies after the stream result.
- AirPlay never advertises or transports Touchback.
- No per-frame application ACK; ordered/reliable DataChannel plus sequence/epoch and reset is the reliability model.
- Preserve all unrelated uncommitted work in `codex/touchback-webcast`.

## Review Focus

- A BIND followed by a batch before open-result must be rejected or reset, never injected.
- A malformed or stale open-result must not replace the current stream binding.
- Disable and mode switch must release active input before close and must not restart media.
- A second WebCast target must have an independent stream/epoch and control state.
- A closed DataChannel or stale target must fence the stream and expose a diagnostic state.

### Task 1: Receiver router state machine

**Files:**
- Modify: `src/webcast/WebCastTouchbackRouter.h/.cpp`
- Test: `tests/webcast_touchback_router_test.cpp`

**Interfaces:** Add explicit `TouchbackStreamState` (`fenced`, `bound`, `opening`, `active`, `closing`, `unavailable`), pending open/close metadata, and owner-lane methods to prepare/accept `input.openStream` and `input.closeStream` responses. `PrepareOutgoing` must return no batch unless state is active.

- [ ] Write failing tests for BIND-not-active, valid open-result activation, stale-result rejection, and close fencing.
- [ ] Run `WebCastTouchbackRouterTest` and observe the expected failures.
- [ ] Implement the minimal state transitions and target/epoch/token validation.
- [ ] Run the router test until green.
- [ ] Commit the isolated router change.

### Task 2: Receiver DataChannel control exchange

**Files:**
- Modify: `src/webcast/WebCastSignaling.h/.cpp`, `src/webcast/WebCastUnifiedHost.cpp`, `src/control/TouchbackControl.cpp`, `src/casting/UnifiedCastHost.cpp`
- Test: `tests/webcast_native_media_test.cpp`, `tests/touchback_control_test.cpp`

**Interfaces:** Accept authenticated sender `action=axtp-control` read/status requests and the
controller-gate request `cast.setTouchbackEnabled`; add an owner-generated request effect
for `input.openStream` and `input.closeStream`. Responses carry the original request id,
method, and result/error. `EnableTouchback` starts `opening`, sends the full
target/fence/mode/canvas request, and publishes `negotiating`; the matching response
activates the target and publishes `cast.touchbackChanged`.

- [ ] Add failing native/control tests proving both control-plane and authenticated sender
  gate requests route through receiver-owned `input.openStream` and do not emit a batch
  before the response.
- [ ] Run the focused native/control tests and observe failure.
- [ ] Implement request/response routing and connect it to the owner lane.
- [ ] Run focused tests and verify open, close, stale, and disconnect behavior.
- [ ] Commit the receiver lifecycle change.

### Task 3: Sender response behavior

**Files:**
- Modify in `NearCast-Desktop-TX`: `src/webcast/launcher-compatible-sender.mjs`, `src/webcast/touchback/session.mjs`, `src/webcast/touchback-sender.mjs` and mirrored `dist/` assets.
- Test in `NearCast-Desktop-TX`: `tests/axtp-touchback-codec.test.mjs`.

**Interfaces:** Handle receiver-originated `axtp-control` requests. Validate the current BIND and requested mode, return a complete `input.openStream` result, and return a closed result for `input.closeStream`. Keep BIND state separate from active stream state; accept batches only after open-result activation.

- [ ] Add failing tests for receiver request handling and BIND-only non-activation.
- [ ] Run `node --test tests/axtp-touchback-codec.test.mjs` and observe failure.
- [ ] Implement request handling and strict open-result validation.
- [ ] Run the sender test and full sender test suite.
- [ ] Commit sender changes in its own repository/branch.

### Task 4: Control-plane presentation cleanup and verification

**Files:**
- Modify: `control-plane-ws-debugger/src/control-console.ts`, `src/styles.css`, relevant browser/native checks.
- Test: `scripts/check-control-console-browser.mjs`, `scripts/check-control-console-native.mjs`.

**Interfaces:** Render one compact Touchback card per active WebCast target with a clear phase label and disable mode/resolution controls while opening/closing. Keep the empty state informative and avoid showing a global switch that has no target fence.

- [ ] Add a browser assertion for the phase labels and target-scoped controls.
- [ ] Run the browser check and observe the missing/old behavior.
- [ ] Implement the compact target card and phase rendering.
- [ ] Run browser/native checks and the Vite build.

### Task 5: End-to-end verification

- [ ] Run the affected Windows target/test, `git diff --check`, boundary checks, and clean recursive checkout validation.
- [ ] Build the receiver and Tauri sender with custom protocol assets.
- [ ] Start the latest receiver/control-plane binaries and record the exact WebSocket endpoint.
- [ ] Manually verify: connect WebCast, BIND only, enable from control plane, open request/result, one touch batch, disable/reset/close, and mode switch.
- [ ] Report any missing remote sender build or physical second-machine limitation explicitly.
