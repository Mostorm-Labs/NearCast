# NearCast Multi-device Endpoint Relay Implementation Plan

> **For Codex:** Execute with subagent-driven development, independent review,
> and strict red/green TDD for each behavior change.

**Goal:** Add machine-safe NearCast Endpoint identity, Endpoint-aware device
selection/state, and native AXTP Endpoint relay while retaining the current
single-device product path.

**Spec:**
`docs/superpowers/specs/2026-08-25-nearcast-multi-device-endpoint-relay-design.md`

### Task 1: Publish and pin the reviewed protocol dependencies

**Repositories:**
- `third_party/axent/third_party/axtp-cpp-runtime`
- `third_party/axent`
- NearCast gitlink `third_party/axent`

- [ ] Resolve all independent runtime/Axent review findings.
- [ ] Run runtime focused and full tests, spec-lock/generated checks, format
  checks available in the repository, and `git diff --check`.
- [ ] Push `codex/endpoint-relay-async-completion` without force.
- [ ] Update/verify Axent's exact runtime gitlink and run full Axent CTest,
  boundary checks, and `git diff --check`.
- [ ] Push `codex/axent-multi-device-management` without force.
- [ ] Prove both pins from clean recursive clones.
- [ ] Update the NearCast Axent gitlink to the reviewed integration SHA.

### Task 2: Add clone-safe installation identity

**Files:**
- Create: `src/identity/InstallationIdentity.h`
- Create: `src/identity/InstallationIdentity.cpp`
- Create: `tests/installation_identity_test.cpp`
- Modify: `src/main.cpp`
- Modify: `src/App.h`
- Modify: installer/deployment scripts and documentation selected by the
  implementation
- Modify: `CMakeLists.txt`

- [ ] Write failing tests for unprovisioned, first provision, reload stability,
  concurrent provision, corrupt/truncated files, and explicit reprovision.
- [ ] Store the UUID machine-wide under ProgramData and atomically publish it.
- [ ] Add explicit deployment provisioning; normal startup never silently
  creates or replaces identity.
- [ ] Build the Endpoint key and call the public Axent canonical identity API.
- [ ] Surface identity state in diagnostics without exposing sensitive local
  paths unless requested.
- [ ] Run the new target and the dependency boundary check, then commit.

### Task 3: Introduce Endpoint-aware inventory and selection

**Files:**
- Create: `src/sources/AxentDeviceInventory.h`
- Create: `src/sources/AxentDeviceInventory.cpp`
- Create: `tests/axent_device_inventory_test.cpp`
- Modify: `src/sources/EmbeddedAxentSource.h`
- Modify: `src/sources/EmbeddedAxentSource.cpp`
- Modify: `src/App.h`
- Modify: `CMakeLists.txt`

- [ ] Write failing two-device tests for stable keys, explicit legacy composite
  keys, online/offline reconcile, path change, and per-device diagnostics.
- [ ] Filter candidates by the configured HID selector before defaulting to
  the first eligible NA20.
- [ ] Load/save only a stable selected Endpoint; expose an explicit select API.
- [ ] Reconcile `refresh_devices()` snapshots without deleting offline
  contexts.
- [ ] Run focused inventory/source tests and boundary checks, then commit.

### Task 4: Isolate selected media lifecycle from inventory lifecycle

**Files:**
- Modify: `src/sources/EmbeddedAxentSource.h`
- Modify: `src/sources/EmbeddedAxentSource.cpp`
- Modify: `tests/embedded_axent_source_test.cpp`

- [ ] Write failing tests where B disconnects while selected A remains active,
  and where selected A reconnects without clearing B.
- [ ] Replace Host stop/start hotplug handling with `refresh_devices()` and
  selected-context teardown/reacquisition.
- [ ] Project lease, reconnect, media, transport, and error state into the
  selected device context.
- [ ] Preserve existing media/renderer/AirPlay arbitration semantics.
- [ ] Migrate active stable-device control calls to `call_endpoint()`; retain
  session/provider-local fallback only for legacy devices.
- [ ] Run the complete EmbeddedAxentSource target after each green step, then
  commit.

### Task 5: Wire native AXTP product and device Endpoint routing

**Files:**
- Modify: `src/control/ControlPlane.h`
- Modify: `src/control/ControlPlane.cpp`
- Modify: `src/App.cpp`
- Modify: `tests/control_plane_broker_test.cpp`
- Modify: `tests/control_plane_websocket_characterization_test.cpp`
- Modify: source tests as needed

- [ ] Write failing tests for local cast destination validation, device A/B
  routing, response reversal, no-m compatibility, and no cross-client reply.
- [ ] Pass the persistent source Endpoint and embedded AxentHost into the
  ControlPlane through product-owned interfaces.
- [ ] Keep cast routes synchronous and NearCast-owned.
- [ ] Register selected standard device routes through
  `register_endpoint_handler()` and return `call_endpoint()` operations without
  waiting.
- [ ] Add product inventory/selection status and commands without modifying
  the AXTP standard registry.
- [ ] Run both control-plane targets and boundary checks, then commit.

### Task 6: Cross-feature verification and branch handoff

- [ ] Run every affected Windows target and full CTest.
- [ ] Run `scripts/Test-AxtpDependencyBoundary.ps1` and CMake boundary tests.
- [ ] Run `git diff --check` in runtime, Axent, and NearCast.
- [ ] Run clean builds from a clean recursive NearCast checkout using the
  published dependency pins.
- [ ] Confirm `rg` finds no runtime headers or `axtp::*` in NearCast production
  code.
- [ ] Record real integration limitations separately from automated evidence.
- [ ] Commit and push `codex/nearcast-multi-device-endpoint-relay`; do not merge
  `main`.
