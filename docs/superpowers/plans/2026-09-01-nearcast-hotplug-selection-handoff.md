# NearCast Hotplug Selection Handoff Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make NearCast automatically select the newest usable NA20 after hotplug while deferring selection changes until the confirmed HID casting terminal signal when a cast is active.

**Architecture:** Keep one NearCast-owned selected endpoint, one active Axent media lease, and one decoder/renderer pipeline. Extend the inventory with a monotonic online-transition sequence so hotplug reconciliation can identify genuinely newly online endpoints; keep a pending endpoint in `EmbeddedAxentSource` while media is active, then let the existing terminal/stop lifecycle wake the media loop to perform the normal selected-device handoff.

**Tech Stack:** C++17, CMake, nlohmann::json, Windows HID device notifications, existing `AxentDeviceInventory` and `EmbeddedAxentSource` tests.

**Spec:** `docs/superpowers/specs/2026-08-25-nearcast-multi-device-endpoint-relay-design.md`

## Global Constraints

- NearCast owns product selection, hotplug policy, media lifecycle and rendering; do not add policy to Axent Core.
- Preserve the existing single lease and single renderer path; do not change AXTP wire behavior or H.265/H.264 media semantics.
- Stable endpoint selections remain persisted; legacy composite identities remain non-persistent.
- Use the real product terminal boundary (`source_disconnected`, `cast.stopSession`, or terminal media lifecycle) and never a fixed timeout to release a deferred selection.
- Preserve the existing saved-selection startup behavior; newest-device policy applies to hotplug reconciliation after initialization.

### Task 1: Add inventory recency evidence and regression tests

**Files:**
- Modify: `src/sources/AxentDeviceInventory.h`
- Modify: `src/sources/AxentDeviceInventory.cpp`
- Modify: `tests/axent_device_inventory_test.cpp`

**Interfaces:**
- Add `std::uint64_t online_generation` to `DeviceContext` as NearCast diagnostic state.
- Add `std::uint64_t generation() const noexcept`, `std::uint64_t online_transition_generation() const noexcept`, `std::optional<std::string> NewestEligibleOnlineKey() const`, and `std::optional<std::string> NewestEligibleOnlineKeySince(std::uint64_t previousOnlineTransitionGeneration) const` to `AxentDeviceInventory`.
- `Reconcile` increments `generation()` once per refresh and assigns a strictly increasing `online_generation` only when a context transitions offline/missing to online; path/provider changes while already online do not advance it. The source captures `online_transition_generation()` before a refresh, so a refresh with no new arrival cannot accidentally select an old initial candidate.

- [x] **Step 1: Write failing tests**

Add tests that reconcile A online, reconcile B as a new online transition, and assert B is returned by `NewestEligibleOnlineKeySince` while A is not. Add a same-endpoint provider-path refresh assertion that returns no new candidate, and assert ineligible/ambiguous/offline contexts are excluded.

- [x] **Step 2: Run the focused test and verify it fails**

Run: `ctest --test-dir build --output-on-failure -R AxentDeviceInventoryTest`

Expected: compile failure because the new recency API and field do not yet exist.

- [x] **Step 3: Implement the minimal inventory recency tracking**

In `Reconcile`, maintain a private `online_sequence_` counter. On each `!wasOnline && context.online` transition, assign `context.online_generation = ++online_sequence_`. Expose both counters; `NewestEligibleOnlineKey` scans all current online/eligible/unambiguous contexts, and `NewestEligibleOnlineKeySince` applies the same filter plus `online_generation > previousOnlineTransitionGeneration`. Return `std::nullopt` when no candidate exists.

- [x] **Step 4: Run the focused test and verify it passes**

Run: `cmake --build build --config Release --target AxentDeviceInventoryTest; ctest --test-dir build -C Release --output-on-failure -R AxentDeviceInventoryTest`

Expected: the inventory target builds and all inventory tests pass.

### Task 2: Add deferred hotplug selection state and source tests

**Files:**
- Modify: `src/sources/EmbeddedAxentSource.h`
- Modify: `src/sources/EmbeddedAxentSource.cpp`
- Modify: `tests/embedded_axent_source_test.cpp`

**Interfaces:**
- Add a private `std::optional<std::string> pendingHotplugSelectionKey_` and a private `bool HidCastActiveLocked() const`.
- `HandleHotplugRequests` validates and drains the pending key only after the current media path is idle, so the existing selection API remains the sole handoff entry point.
- Extend `StatusSnapshot` device-inventory JSON with `pendingSelectionKey` for diagnostics; no existing field is removed or renamed.

- [x] **Step 1: Write failing source tests**

Extend the existing deterministic hotplug adapter coverage with these cases: an idle B arrival selects B and starts its lease; an active media session receiving B arrival keeps A selected and reports `pendingSelectionKey=B`; after `StopSessionFromControl` (the confirmed terminal signal), the pending B selection is applied and B becomes the lease owner; when selected A is removed while idle and B remains online, B is selected as fallback.

- [x] **Step 2: Run the source test and verify the new assertions fail**

Run: `ctest --test-dir build -C Release --output-on-failure -R EmbeddedAxentSourceTest`

Expected: the existing implementation keeps A selected after B arrival and has no pending-selection diagnostic, so the new assertions fail.

- [x] **Step 3: Implement the minimal hotplug policy**

During `HandleHotplugMessage`, capture the inventory online-transition generation before refresh. After authoritative `Reconcile`, obtain `NewestEligibleOnlineKeySince` and, when the selected context is offline, use the newest eligible online context as the fallback candidate. If a candidate differs from the selected key, call `HidCastActiveLocked`: while active, replace `pendingHotplugSelectionKey_` with that candidate and do not mutate inventory selection; while idle, schedule the existing `SelectDeviceByInventoryKey` handoff. Keep physical disconnect cleanup unchanged so the selected device’s lease is still released safely.

At the beginning of `HandleHotplugRequests`, process a pending selection only after disconnect work has drained and `HidCastActiveLocked()` is false. Apply it through the existing selection API so the normal lease/reconnect and persistence paths are reused. Clear a pending key that is no longer eligible. Notify the media loop from terminal/stop paths through the existing condition variable; do not add a timer.

Use `cachedVideoDescriptor_`, delivered stream keys, opened/coordinated stream IDs, and the product stop latch to define `HidCastActiveLocked`; a mere idle media subscription or physical lease is not an active cast.

- [x] **Step 4: Run the source test and verify it passes**

Run: `cmake --build build --config Release --target EmbeddedAxentSourceTest; ctest --test-dir build -C Release --output-on-failure -R EmbeddedAxentSourceTest`

Expected: all hotplug, selection-race, lifecycle and legacy compatibility tests pass.

### Task 3: Update roadmap and verify the change

**Files:**
- Modify: `docs/ROADMAP.MD`
- Modify: `docs/superpowers/specs/2026-08-25-nearcast-multi-device-endpoint-relay-design.md`

- [x] **Step 1: Document the phase boundary**

Record Phase 1 as “newest-online idle takeover + active-cast deferred handoff + selected-offline fallback”, explicitly state that it is NearCast-only and keeps one lease/renderer, and list parallel per-device pipelines as a later phase.

- [x] **Step 2: Run affected Windows targets and boundary checks**

Run the Release inventory/source targets, the existing H.265 contract target when configured, `scripts/Test-AxtpDependencyBoundary.ps1`, and `git diff --check`.

- [x] **Step 3: Validate a clean recursive checkout**

Run the repository’s documented clean recursive checkout/build validation without changing dependency pins; confirm the new production code includes only NearCast/Axent public contracts and no cpp-runtime headers.

- [x] **Step 4: Review the final diff**

Run `git status --short`, inspect the complete diff for unrelated changes, and retain the pre-existing `src/App.cpp` modification.
