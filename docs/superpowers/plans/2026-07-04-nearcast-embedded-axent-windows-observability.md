# NearCast Embedded Axent Windows Verification And Observability Roadmap

Date: 2026-07-04

## Goal

Complete the Windows validation of the NearCast embedded Axent HID path, then restore stream-chain monitoring, logs, and the stats overlay to the diagnostic level that the previous NearCast HID runtime exposed.

This roadmap intentionally keeps `axentd` out of the automatic runtime selection path for now. The current product path should remain embedded Axent until the in-process flow is observable, hardware-verified, and stable.

## Current Decision

- NearCast should continue using `EmbeddedAxentSource` as the HID provider.
- NearCast should not silently switch to `axentd` when another product such as NearSync also uses Axent.
- NearCast and NearSync can validate their embedded Axent integrations first.
- A future daemon mode should be explicit, for example `embedded`, `daemon`, and later `auto`, after Axent exposes a stable daemon media data plane.
- Only one owner should open the same HID/AXTP device at a time. Shared-device ownership belongs in a designed `axentd` mode, not in hidden fallback logic.
- The post-validation media architecture should move from relay polling to Axent push subscriptions. See `docs/superpowers/specs/2026-07-06-axent-push-media-subscription-design.md`.
- As of 2026-07-06, the embedded product path prefers Axent push subscriptions
  and keeps relay polling as a fallback/transition diagnostic path.

## Architecture Boundary

Axent owns:

- HID/AXTP concrete transport ownership.
- Device discovery and selector diagnostics.
- Device/session lease management.
- AXTP adapter diagnostics.
- Media relay queueing, drops, and frame publication.

NearCast owns:

- App lifecycle and source selection.
- Source privacy arbitration.
- `cast.*` ControlPlane.
- `MediaCore`, rendering, audio, window behavior, and overlay UI.
- Product/debug log policy and release diagnostics.

Narrow adapters:

- `EmbeddedAxentSource` maps Axent host/session/media relay into the NearCast source contract.
- `AxentMediaBridge` maps `axent::MediaFrame` into `MediaCore` payloads and keeps bridge-level counters.

## Roadmap

### Task 1: Lock The Windows Baseline

- [x] Configure on Windows with Visual Studio 18 2026 x64.
- [x] Build `nearcast.exe` Release.
- [x] Run CTest.
- [x] Run AXTP dependency boundary checks.
- [x] Record the current result in `docs/hardware/windows-verification-2026-07-04.md`.
- [x] Add embedded Axent relay, bridge, MediaCore, and transport observability to status snapshots.
- [x] Restore embedded Axent stats overlay extra text.
- [x] Add product-throttled and anomaly-triggered embedded Axent runtime stats logs.
- [x] Extend automated tests for embedded Axent observability fields.
- [ ] Close stale `nearcast.exe` instances before runtime smoke.
- [ ] Attach a real AXTP HID device.
- [ ] Run `nearcast.exe --source hid --hid-provider axent-embedded --log`.
- [ ] Confirm Axent media frames reach `MediaCore`.
- [ ] Save logs, command line, device VID/PID, Windows build, GPU/display info, NearCast commit, and Axent submodule commit.

Acceptance:

- Windows build and tests are repeatable from a clean build directory.
- Hardware smoke proves the embedded Axent path can create a media lease, consume frames, and render or at least deliver frames into `MediaCore`.

### Task 2: Restore Stream-Chain Metrics

Populate `EmbeddedAxentSource::FlowControlState()` and status snapshots with real values instead of placeholders.

Required metric groups:

- Axent host/session: provider, device id, session id, lease state, selected adapter, connected state.
- HID/AXTP adapter: read reports per second, read bytes per second, accepted reports per second, queued reports, dropped report ids, read/write errors, timeouts.
- AXTP stream: video chunks, audio chunks, video bytes, audio bytes, seq gaps, duplicate seq, unknown chunks.
- Media relay: queued frames, queued bytes, dropped frames, dropped bytes, max observed queue.
- Bridge: video frames, audio frames, unsupported kind drops, unsupported codec drops.
- MediaCore: received and delivered video/audio, current queue frames/bytes, max queue frames/bytes, queue drops, late drops, resyncs, keyframes, last video/audio age, A/V cursor delta.

Acceptance:

- `cast.getFlowControlState` reports the embedded Axent path with non-placeholder queue/drop/latency counters.
- `cast.getStatus` can explain whether HID is stopped, ready, leased, rendering, or failed.
- Counters are independent of whether the visual overlay is currently shown.

### Task 3: Restore Overlay Diagnostics

Keep the existing NearCast stats overlay path, but feed it embedded Axent diagnostics through `MediaCore::setStatsOverlayExtraText()`.

Overlay should show:

- Provider: `axent-embedded`.
- Session id and device id when available.
- Active stream count or equivalent media activity indicator.
- Video/audio chunk or frame counters.
- Relay queue and drop counters.
- MediaCore queue, queue/late drops, resyncs, keyframes, and last video/audio age.
- A/V cursor delta when available.
- AXTP/HID backlog and error counters when available.

Acceptance:

- Debug UI mode shows enough information to diagnose whether backlog is in HID/AXTP, Axent relay, bridge conversion, MediaCore queueing, decode, or present.
- Product mode keeps the lightweight product overlay behavior while diagnostics remain available through logs and ControlPlane.
- `--no-overlay` remains a valid performance A/B switch.

### Task 4: Restore Runtime Stats Logs

Add a periodic embedded Axent runtime stats summary comparable to the old HID runtime summary.

Log policy:

- Debug mode may log periodic stats at higher frequency.
- Product mode should log periodic summaries at a lower frequency and anomaly-triggered summaries when drops, errors, seq gaps, or resyncs change.
- Hot paths must use existing log-level/category guards before formatting expensive messages.

Stats summary should include:

- State, active media/lease state, provider, device id.
- HID/AXTP read and error rates where Axent exposes them.
- AXTP stream rates and anomaly deltas.
- Relay queue/drop state.
- Bridge frame/drop counters.
- MediaCore queue/drop/resync/keyframe/age counters.

Acceptance:

- Long runs do not create log storms.
- Product logs can explain performance failures without requiring the visual overlay.
- Debug logs can still be expanded for hardware bring-up.

### Task 5: Add Contract And Regression Coverage

Automated coverage should protect the monitoring contract without requiring real hardware.

Tests to add or extend:

- `EmbeddedAxentSourceTest`: status and flow snapshot include provider, lease, relay, bridge, and MediaCore fields.
- `AxentMediaBridgeTest`: bridge counters and metadata remain stable.
- ControlPlane broker tests: `cast.getFlowControlState` keeps required fields for the embedded provider.
- Optional scripted Axent adapter test: synthetic stream frames update relay and adapter diagnostics.

Acceptance:

- CTest catches missing required fields.
- Placeholder regressions in `FlowControlState()` fail tests.
- `git diff --check` remains clean.

### Task 6: Defer Daemon Mode To A Designed Provider

Do not implement automatic fallback to `axentd` as part of the embedded verification work.

Future daemon mode prerequisites:

- Axent exposes a stable daemon protocol or SDK for device discovery.
- Axent exposes media lease acquire/release over the daemon boundary.
- Axent exposes media frame subscription or an equivalent local data plane.
- The daemon protocol defines status events, backpressure, errors, shutdown, and ownership semantics.
- NearCast adds a first-class `RemoteAxentSource` or `DaemonAxentSource`.
- NearCast has contract tests proving embedded and daemon providers produce compatible source snapshots.

Acceptance before enabling `auto`:

- `embedded` and `daemon` can be selected explicitly.
- Same-device multi-client behavior is defined and tested.
- No hidden provider switch occurs after a device is already owned.

## Verification Matrix

Minimum Windows matrix:

- Build: Visual Studio 18 2026 x64 Release.
- Tests: full CTest plus AXTP dependency boundary checks.
- Runtime: `--source hid --hid-provider axent-embedded --log`.
- UI: debug overlay, product overlay, and `--no-overlay`.
- Flow modes: conservative, realtime, and off where applicable.
- Render caps: default, uncapped, and at least one constrained cap.
- Hardware events: startup with device present, startup without device, sender stop, app stop, and unplug/replug.

Success criteria:

- No single-instance leftovers after shutdown.
- No unbounded logs.
- No persistent queue growth during healthy streams.
- Drops, stalls, or missing frames can be attributed to a specific stage from logs, overlay, or ControlPlane.
