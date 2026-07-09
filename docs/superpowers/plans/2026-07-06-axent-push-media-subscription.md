# Axent Push Media Subscription Roadmap

Date: 2026-07-06

Spec: `docs/superpowers/specs/2026-07-06-axent-push-media-subscription-design.md`

## Goal

Redesign the NearCast embedded Axent media path from pull relay polling to
registered push subscriptions, then use the same semantics as the future
`axentd` media data plane.

## Current Baseline

- NA20 device enumeration works on Windows.
- Embedded Axent can open the AXTP/HID transport after media lease acquisition.
- `cast.getFlowControlState` reports `transportOpen=true`, `hidReadReports=3`,
  `hidWriteReports=2`, and zero read/write errors during connection smoke.
- No sender stream was active during the latest smoke, so relay, bridge, and
  MediaCore frame counters remained zero.

## Task 1: Keep The Current Connection Fix

- [x] Pass NearCast `--hid-*` selector options into embedded Axent host options.
- [x] Open the AXTP adapter session when Axent grants a media lease.
- [x] Verify NA20 connection smoke reaches `transportOpen=true`.
- [x] Record the smoke result in `docs/hardware/windows-verification-2026-07-04.md`.
- [ ] Add or update automated coverage for selector propagation and media lease
  transport-open behavior.
- [ ] Commit and push the NearCast and Axent submodule changes.

Acceptance:

- No Windows-only code is added to Axent.
- Existing CTest and dependency boundary checks pass.
- Smoke leaves no stale `nearcast.exe` process.

## Task 2: Define Axent Subscription Primitives

- [x] Add `IMediaFrameSink`.
- [x] Add `MediaSubscriptionOptions`.
- [x] Add `MediaSubscription` handle.
- [x] Add `MediaDeliveryStats`.
- [x] Add `MediaDeliveryMode` with `LatestDecodable`, `Realtime`, and
  `LosslessBounded`.

Acceptance:

- API is platform neutral.
- Slow sinks cannot block the AXTP pump by contract.
- Subscription lifecycle is explicit and cancelable.

## Task 3: Implement In-Process Fanout

- [x] Add in-process media subscriptions owned by `AxentHost`.
- [x] Publish adapter media frames into subscriptions.
- [x] Keep current `MediaStreamRelay` as transition fallback.
- [x] Track per-subscriber queued frames, queued bytes, drops, and delivery
  count.
- [x] Ensure stop/release/session close cancels subscriptions.

Acceptance:

- One or more subscribers can receive frames.
- A slow subscriber drops frames within bounded limits.
- Another subscriber remains unaffected.

## Task 4: Make Delivery Keyframe-Aware

- [ ] Preserve codec/config frames needed to restart decode.
- [ ] Drop stale delta frames under pressure.
- [ ] Mark discontinuity after drops.
- [ ] Request or wait for a keyframe when the stream becomes undecodable.
- [ ] Add audio continuity/drop notices.

Acceptance:

- Latest delivery means latest decodable video, not arbitrary newest packet.
- Audio drops do not force unbounded video delay.

## Task 5: Convert NearCast Embedded Source To Push

- [x] Implement a NearCast media sink.
- [x] Convert `axent::MediaFrame` through `AxentMediaBridge`.
- [x] Push accepted frames to `MediaCore`.
- [x] Remove the normal `MediaConsumer::read` polling loop from the product
  path.
- [x] Keep a fallback for the old relay path during migration.

Acceptance:

- Healthy streams do not rely on 2ms polling.
- `relayQueuedFrames` or replacement fanout queues stay near zero.
- `cast.getFlowControlState`, overlay, and logs expose subscription counters.

## Task 6: Hardware Stream Verification

- [ ] Start a real sender stream to NA20.
- [ ] Confirm subscription delivery counters increase.
- [ ] Confirm `bridgeVideoFrames`, `consumedFrames`, and
  `mediaCoreVideoReceived` increase.
- [ ] Confirm overlay identifies whether stalls are in transport, fanout,
  bridge, MediaCore, decode, or present.
- [ ] Run product mode long enough to prove no log storm.

Acceptance:

- Real media reaches MediaCore.
- There is no persistent queue growth in healthy stream.
- Stalls can be attributed from logs or ControlPlane.

## Implementation Status: 2026-07-06

Implemented phases:

- Phase 1: Axent now exposes platform-neutral in-process media subscriptions.
- Phase 2: NearCast embedded Axent now prefers push delivery and keeps relay as
  fallback.
- Phase 3: daemon subscription remains a design-gated explicit provider; no
  hidden `axentd` auto-switch was added.

Verified:

```powershell
cmake --build build-win-verify --config Release --parallel
ctest --test-dir build-win-verify -C Release --output-on-failure
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Test-AxtpDependencyBoundary.ps1
cmake -DNEARCAST_REPO_ROOT="C:\Users\Chado\.codex\worktrees\6cb6\NearCast-Axent" -P tests\cmake\verify_axent_hid_boundary.cmake
git diff --check
git -C third_party\axent diff --check
```

Result:

- Release build passed.
- 9/9 NearCast CTest tests passed.
- AXTP dependency boundary checks passed.
- Diff whitespace checks passed.
- Axent `axent_host_test.exe` passed in an MSVC `/MT` aligned temporary test
  build.
- NearCast now accepts `--hid-media-delivery push|push-async|relay|auto` at
  startup. `push` forces the embedded Axent direct subscription path,
  `push-async` keeps the queued subscription worker path, `relay` forces the
  old relay polling path, and `auto` tries direct subscription first then falls
  back to relay.

Remaining gate:

- Run a real sender stream against NA20 and confirm
  `deliveryMode="push"`, `subscriptionReceivedFrames`,
  `subscriptionDeliveredFrames`, `bridgeVideoFrames`, `consumedFrames`, and
  `mediaCoreVideoReceived` increase.

## Task 7: Design Daemon Subscription Protocol

- [ ] Define `acquireMediaLease`.
- [ ] Define `subscribeMedia`.
- [ ] Define `media.frame`, `media.dropNotice`, `media.streamOpened`, and
  `media.streamClosed` events.
- [ ] Decide control-plane transport versus media data-plane transport.
- [ ] Define same-device multi-client behavior for NearCast and NearSync.

Acceptance:

- `embedded` and `daemon` are explicit providers.
- No hidden automatic switch happens before daemon behavior is tested.
- Shared-device ownership belongs to `axentd`, not to competing embedded hosts.

## Task 8: Implement Daemon Provider Later

- [ ] Add NearCast `DaemonAxentSource` or `RemoteAxentSource`.
- [ ] Map daemon snapshots to the same NearCast source contract.
- [ ] Add contract tests proving embedded and daemon providers expose compatible
  status and flow fields.
- [ ] Validate NearCast and NearSync together against one `axentd`.

Acceptance:

- NearCast and NearSync can consume one device through `axentd`.
- Device ownership, backpressure, errors, and cleanup are explicit.
