# NearCast Multi-Session Presentation Implementation Plan

Status: P30 Implementation Planning authority baseline for NR-M0 / NR0 / NR1
Last updated: 2026-09-15
Process profile: Aegis Standard
Repository baseline at P30 entry: `0430503e93b2ab9dce65b4c9f2c04fadd9c72d63`

Consumes Current Authority:

- `docs/architecture/MULTI_SESSION_PRESENTATION_ARCHITECTURE.md` (P14)
- `docs/architecture/MULTI_SESSION_PRESENTATION_MODULE_DESIGN.md` (P15)
- `docs/architecture/MULTI_SESSION_PRESENTATION_RUNTIME_DATA_FLOW.md` (P16)
- `docs/architecture/MULTI_SESSION_PRESENTATION_PLATFORM_CONTRACT.md` (P17)
- `docs/architecture/MULTI_SESSION_PRESENTATION_ENGINEERING_OPTIMIZATION.md` (P18)
- `docs/verification/MULTI_SESSION_PRESENTATION_VERIFICATION_DESIGN.md` (P20)

Implementation reality consulted at P30 entry includes the current singular `EmbeddedAxentSource` / selected-device / `MediaCore` path, the current `GStreamerSplitBackend`, established HID timing/audio-discipline components, Axent inventory/media bridges, and the existing Windows build/test workflow.

---

## 1. P30 purpose and boundary

P30 decomposes trusted P14-P20 authority into dependency-aware, evidence-gated vertical implementation slices. It does not authorize source mutation by itself. Each executable slice must later receive its own P31 package with an exact task anchor and frozen `EXECUTION_CLOSURE_CONTRACT` before P32 begins.

P30 must achieve four things simultaneously:

1. preserve the known-good Legacy split HID path as the W0 oracle until Unified capacity-one is qualified;
2. avoid a big-bang rewrite of `EmbeddedAxentSource.cpp` or `GStreamerSplitBackend.cpp`;
3. build the final architecture once, so capacity 1 -> 2 -> 4 -> 9 -> 16 is a capability progression rather than repeated architecture replacement;
4. keep implementation progress separate from product capability promotion, so hardware-environment blockers do not redefine Authority or cause unverified features to become product defaults.

P30 does **not**:

- implement code;
- create P31 authorization automatically;
- issue P34 Gate verdicts;
- redefine P20 verification thresholds;
- make W16 a mandatory release target;
- bring AirPlay/WebRTC into the first HID implementation closure unless a later package explicitly scopes them.

---

## 2. Two dependency graphs: implementation versus qualification

The implementation graph and the product-promotion graph are deliberately different.

### 2.1 Implementation dependency graph

```text
NC-MSP-00 Verification Foundation
        |
        +----------------------+
        |                      |
        v                      v
NC-MSP-01 Semantic Kernel   fresh W0 capture capability
        |
        v
NC-MSP-02 Unified Windows Execution Foundation
        |
        v
NC-MSP-03 Unified HID Capacity-One Implementation
        |
        v
NC-MSP-04 Concurrent HID Sessions / Capacity-One Cutover
        |
        v
NC-MSP-05 Two-View Shared Presentation
        |
        v
NC-MSP-06 Failure-Domain Completion / Operational Resilience
        |
        +-----------> NC-MSP-07 W4 Enablement
                         |
                         v
                    NC-MSP-08 W9 Enablement
                         |
                         v
                    NC-MSP-09 W16 Characterization/Optional Promotion
```

### 2.2 Qualification / promotion dependency graph

```text
Q0 Fresh W0
   |
   v
Q1 W1 Unified Capacity-One qualification
   |
   v
Q2 Capacity1Concurrent two-physical-device qualification
   |
   v
Q3 W2 two-view feature qualification
   |
   +--> Q4 W4 capacity promotion
   |       |
   |       v
   |      Q9 W9 capacity promotion
   |       |
   |       v
   |      Q16 W16 characterization / optional promotion
   |
   +--> lower validated rung remains publishable if higher rung fails
```

Source implementation may continue behind non-default feature/profile gates when a physical qualification run is temporarily `BLOCKED_ENVIRONMENT`. Product defaults and published capabilities may not advance beyond the last passed qualification Gate.

### 2.3 Fresh W0 invalidation rule

A captured W0 remains a valid W1 comparator only while changes after that capture do not materially alter `LegacySplitSingleSession` timing, renderer topology, queue/lead behavior, output path, or the measurement method in a way that breaks comparability.

If a later implementation slice must change those Legacy semantics, the W0 evidence is invalidated and must be recaptured before Q1.

Instrumentation-only changes that preserve the measured path may remain comparable when their non-perturbation is independently demonstrated.

---

## 3. Repository-shape strategy

P30 prefers additive seams before invasive migration.

### 3.1 Generic product/presentation layer

Target home:

```text
src/presentation/
```

This layer contains no raw GStreamer, Win32, COM, D3D11, or Axent implementation types.

Expected responsibilities include:

- shared presentation/session value types;
- `SessionRegistry` / `ReceiverSession` product projection;
- `SessionTimeMapper`;
- admission policy;
- slot manager;
- grid layout;
- cutover transaction state;
- audio product policy;
- scoped fence/generation helpers;
- capability/profile clamping values that remain framework-neutral.

Exact filenames are frozen by the owning P31 package, not by this P30 document.

### 3.2 Windows/GStreamer execution layer

Preferred target home:

```text
src/media/gstreamer/presentation/
```

This keeps the new implementation near the established GStreamer runtime while separating it from the monolithic legacy split backend.

Expected responsibilities include:

- Windows presentation clock binding;
- pipeline-local base-time snapshots/time adaptation;
- video/audio graph-control workers;
- `VideoPresentationPipeline` / `AudioPresentationPipeline`;
- per-session video/audio bins;
- D3D11 compositor/output execution;
- audiomixer/output execution;
- pipeline/branch supervisors;
- execution diagnostics.

The legacy `GStreamerSplitBackend.cpp` remains the Legacy profile oracle during migration. New Unified behavior must not simply accumulate as another large mode inside that file unless P31 can prove the resulting ownership remains compliant and independently testable.

### 3.3 Receiver/source migration seam

The existing source implementation remains migration reality. New session projection is introduced around it rather than by immediately rewriting the entire `EmbeddedAxentSource.cpp`.

Expected direction:

```text
AxentHost / device contexts
        -> HID receiver/provider seam
        -> ReceiverSession / SessionRegistry
        -> ProtocolMediaAdapter
        -> presentation runtime
```

`AxentDeviceInventory` and `AxentMediaBridge` remain reusable inputs. Physical-device runtime/session isolation stays in Axent.

### 3.4 Verification layer

Canonical orchestration target:

```text
scripts/verification/Invoke-NearCastPresentationVerification.ps1
```

Supporting deterministic calculation code must be small and independently unit-testable. Structured evidence must be produced without requiring a reviewer to infer Gate results manually from free-form logs.

---

## 4. Slice NC-MSP-00 — Verification Foundation

### Purpose

Materialize the P20 proof surface before renderer ownership changes make the legacy comparison harder to establish.

### Required implementation scope

- create the canonical verification entry point;
- define versioned `manifest.json`, `metrics.json`, `events.jsonl`, and `gate.json` schema/serialization contracts;
- add deterministic Gate-calculation helpers for percentiles, A/V absolute-time reconstruction, early/late drift, cutover intervals, stale-generation filtering, recovery-window exclusion, and resource-threshold evaluation;
- add synthetic-trace tests that contain both known-PASS and known-FAIL cases;
- add the minimum structured runtime evidence hooks needed to capture the current Legacy split path without changing its timing ownership;
- record exact NearCast/Axent/GStreamer/environment identity in the run manifest;
- provide a W0 invocation path using the current `LegacySplitSingleSession` profile.

### Must not do

- create Unified compositor/mixer product pipelines;
- change HID 300 ms lead semantics;
- move audio PLL ownership;
- change selected-device/product renderer ownership;
- treat historical August hardware evidence as fresh W0.

### Verification binding

Primary P20 domains: V0, V1 support.

Blocking code evidence for this slice:

- deterministic calculator tests;
- schema/serialization tests;
- Windows Release build and applicable CTest;
- existing HID timing/recovery tests continue to pass;
- harness can produce a complete synthetic/local evidence bundle.

Physical W0 capture is a qualification milestone enabled by this slice. If target hardware is unavailable, the implementation slice may still complete, but Q0 remains `BLOCKED_ENVIRONMENT` and Q1 cannot pass.

### Exit state

The repository has one stable verification invocation and evidence format; Legacy runtime behavior remains the comparison oracle.

---

## 5. Slice NC-MSP-01 — Presentation Semantic Kernel

### Purpose

Implement the framework-neutral contracts whose correctness can be proven without GPU/GStreamer integration.

### Required implementation scope

At minimum, independently testable forms of:

- `SessionKey`, `TrackKey`, presentation/fence value types;
- `PresentationClockTarget` and pipeline time input/output value contracts;
- `SessionTimeMapper` compatible with the existing HID absolute-target semantics;
- framework-neutral `PipelineTimeAdapter` algebra or common mapping helper where appropriate;
- `PresentationAdmissionPolicy`;
- `PresentationSlotManager`;
- `GridLayoutEngine`;
- `PresentationCutoverCoordinator` state machine/token validation;
- `AudioMixPolicy` product decision logic;
- stale generation/fence acceptance rules;
- capability/profile clamp logic that cannot raise runtime capacity above validated evidence.

### Required deterministic behaviors

Tests must cover at least:

- common absolute target -> different pipeline-local PTS under different base-times;
- no duplicated generic 300 ms lead;
- stale session/track/pipeline/slot generations fail closed;
- FIFO victim selection uses committed presentation admission order;
- replacement reserves the victim's exact slot;
- unaffected slots preserve identity;
- incomplete final grid row is centered;
- pre-commit candidate failure rolls back reservation without replacing victim;
- `SingleFocus` returns at most one audible session;
- configured capacity above validated capability clamps/fails explicitly rather than silently expanding.

### Must not do

- create Gst elements;
- call Axent;
- mutate the current renderer;
- create a temporary `RenderArbiter` authority.

### Verification binding

Primary P20 domain: V0.

### Exit state

The target product semantics exist as pure/testable modules and can be consumed by both synthetic platform tests and later receiver/runtime integration.

---

## 6. Slice NC-MSP-02 — Unified Windows Execution Foundation

### Purpose

Create the final Windows/GStreamer execution topology behind a non-default profile before routing real HID product ownership through it.

### Required implementation scope

- `PresentationClockDomainWinGst` using the approved shared Gst clock semantics;
- independent `VideoPresentationPipeline` and `AudioPresentationPipeline`, each with its own `GstPipeline`, base-time and pipeline epoch;
- `VideoPipelineTimeAdapter` and `AudioPipelineTimeAdapter` using each pipeline's current base-time;
- dedicated serialized graph-control execution context per media pipeline;
- branch handle/fence model that hides raw Gst objects from generic modules;
- one test/synthetic `SessionVideoBin` and one `SessionAudioBin` path;
- video final topology includes `d3d11compositor` even at capacity one;
- audio final topology includes `audiomixer` even at capacity one;
- inactive/unready branch isolation according to P17 capability requirements;
- D3D11 execution-domain selection/capability probing;
- audio sink remains clock-following, not source clock master;
- bounded non-blocking ingress/feeder seam;
- structured execution events/metrics required by P20.

### Required integration evidence

- GStreamer runtime smoke for required factories/capability profile;
- one synthetic video branch can prime, become Ready, activate, and detach without whole-pipeline EOS;
- one synthetic audio branch can prime, become Ready, activate, and detach;
- audio/video pipelines expose independent base-times and reconstruct intended absolute targets;
- restarting one test pipeline advances only its own pipeline epoch;
- inactive requested pads do not stall an already-active synthetic branch;
- existing Legacy profile remains unchanged/default.

### Must not do

- route normal HID sessions into Unified by default;
- remove Legacy split backend;
- enable multi-view product capacity;
- duplicate a complete product pipeline per session.

### Verification binding

Primary P20 domains: V0, platform foundations for V2/V4/V6.

### Exit state

Final compositor/mixer product topology exists and is independently testable, but is not yet the product HID owner.

---

## 7. Slice NC-MSP-03 — Unified HID Capacity-One Implementation

### Purpose

Route one real HID product session through the final session/presentation seams while keeping Legacy as the default/fallback until Q1 passes.

### Required implementation scope

- introduce the HID receiver/provider -> `ReceiverSession` projection for one active product session;
- use the existing Axent media bridge/lifecycle data without duplicating Axent device runtime ownership;
- create one `ProtocolMediaAdapter` / session mapping path;
- adapt, not rewrite, validated `HidGstSessionClock` semantics into `SessionTimeMapper` compatibility;
- preserve `HidGstAudioClockDiscipline` and branch-local audio recovery semantics;
- route encoded HID video/audio into one `SessionVideoBin` and one `SessionAudioBin` in Unified pipelines;
- preserve independent video/audio pipeline base-times;
- preserve safe-IDR video recovery and source-silence audio recovery boundaries;
- add an explicit execution-profile switch so Legacy and Unified are mutually exclusive owners for a session generation;
- expose W1 structured evidence through the canonical harness.

### Required code Gate

Before qualification:

- all V0 tests pass;
- existing HID timing/audio/recovery tests remain passing;
- Unified one-session start/stop/reconnect paths work in deterministic/integration fixtures;
- Legacy remains selectable and behaviorally unchanged.

### Qualification dependency

Q1 requires a fresh matched Q0 W0 and W1 hardware evidence using the P20 oracle.

Q1 PASS is required before Unified becomes the normal capacity-one product path.

Q1 FAIL keeps Legacy as normal/default; it does not authorize a one-session direct-sink shortcut inside Unified.

### Exit state

Unified capacity-one is implemented and reviewable behind explicit profile control; product-default promotion is separately controlled by Q1.

---

## 8. Slice NC-MSP-04 — Concurrent HID Sessions / Capacity-One Cutover

### Purpose

Implement the final architecture's multi-session ownership while still presenting only one slot: the retained historical Phase-2 gate without a temporary renderer authority.

### Required implementation scope

- `ReceiverRegistry` / `SessionRegistry` support multiple simultaneous HID receiver sessions;
- remove singular selected-device renderer ownership as the authoritative multi-session product model while retaining management compatibility data where needed;
- each HID receiver/device session owns an independent adapter, logical generation, track generations, mapper state, bounded ingress and branch preparation state;
- presentation capacity remains 1;
- media readiness, not hotplug order, drives candidate admission;
- `PresentationAdmissionPolicy` + `PresentationSlotManager` + `PresentationCutoverCoordinator` own replacement;
- pre-commit candidate failure leaves current occupant active;
- commit advances only the target slot binding generation;
- default retention executes after commit;
- stale old-session/track/slot callbacks are rejected;
- one session's receiver-local `sessionSerial/handoffEpoch` change cannot invalidate another session;
- receiver callback lanes remain non-blocking with respect to unrelated session queues.

### Required deterministic/integration evidence

- two synthetic sessions can be alive/priming concurrently while one slot remains presented;
- deterministic simultaneous-ready ordering;
- hotplug/presence alone does not replace presentation;
- candidate failure before commit preserves victim;
- stale callback after replacement cannot mutate new occupant;
- per-session pressure/recovery state is isolated.

### Qualification dependency

Q2 requires at least two real independent physical HID device/session sources and the P20 Capacity1Concurrent observations.

Physical-environment absence may block Q2 without invalidating the implemented code slice. Product-visible multi-device support is not claimed until Q2 passes.

### Exit state

NearCast can represent and process multiple simultaneous HID sessions through the final ownership model while presentation capacity remains one.

---

## 9. Slice NC-MSP-05 — Two-View Shared Presentation

### Purpose

Raise implementation capacity from one to two presented video sessions using the already-created shared product pipelines.

### Required implementation scope

- allow two current `SessionVideoBin` branches in `VideoPresentationPipeline`;
- apply stable slot geometry through the compositor;
- preserve centered/adaptive grid semantics;
- use per-session branch generations and fair feeder scheduling;
- support two ready audio branches while `SingleFocus` keeps at most one audible by default;
- focus change affects audio policy, not video slot identity;
- branch-local video/audio failure or backpressure does not restart/unnecessarily delay the other session;
- full-capacity candidate replacement uses FIFO victim selection and exact victim-slot reuse;
- implement the observable cutover events/timestamps required by P20;
- no branch EOS may terminate the shared product pipeline.

### Required code evidence

- deterministic W2/replay integration with two independent branches/decoders;
- inactive/stalled branch does not become latency authority for healthy branch;
- fair feeder service and skipped-full branch behavior;
- stable slots through replacement;
- cutover state/fence tests;
- SingleFocus behavior with both audio inputs ready;
- resource/latency evidence emitted in canonical format.

### Qualification dependency

Q3 requires the P20 W2 shared-composition/isolation evidence, branch recovery/cutover proof, and target-profile resource headroom.

Q3 PASS authorizes product-visible two-view capability for the qualified profile. Q3 failure does not invalidate Q1 capacity-one qualification.

### Exit state

The final architecture demonstrates actual multi-view product value with two simultaneous presented sessions.

---

## 10. Slice NC-MSP-06 — Failure-Domain Completion / Operational Resilience

### Purpose

Complete recovery ownership so the shared topology is safe under real failures rather than only happy-path multi-view.

### Required implementation scope

- smallest-branch parser/decoder recovery for session-local failures;
- shared video-pipeline supervisor/rebuild with video epoch advance only;
- shared audio-pipeline/default-endpoint recovery with audio epoch advance only;
- presentation-clock replacement path as the rare cross-media timing reset;
- old-epoch callback quarantine;
- current presented branch reattachment after shared-pipeline rebuild;
- audio/video recovery independence;
- bounded recovery attempts/storm prevention consistent with current HID policy;
- recovery diagnostics/events sufficient for P20 V6;
- shutdown/startup fences prevent callback resurrection.

### Required evidence

- injected branch error recovers/quarantines only the affected branch while unrelated sessions continue;
- video shared failure does not reset audio;
- audio endpoint/shared failure does not reset video;
- only presentation-clock replacement invalidates targets across both pipelines;
- unrelated session mapper/session generations remain unchanged during branch-local recovery;
- no graph-control/product lock waits while holding receiver/Axent locks.

### Promotion role

This slice is required before higher-capacity production promotion and is part of the full multi-session feature reliability contract.

---

## 11. Slice NC-MSP-07 — W4 Enablement and Capacity Promotion Support

### Purpose

Make capacity four a configuration/profile increase over the proven two-view architecture, not a new ownership design.

### Required implementation scope

Only changes proven necessary by W4 evidence, for example:

- feeder/scheduler scalability;
- bounded queue tuning;
- compositor/mixer execution tuning;
- diagnostics scaling;
- capability profile entry/binding;
- deterministic replay fixture generation.

No ownership redesign is authorized merely because W4 exposes a performance bottleneck.

### Qualification

Q4 must satisfy P20 W4 capacity, long-run/churn, resource-headroom, and capability-profile binding evidence.

If Q4 fails, validated capacity remains at the last passed lower rung.

---

## 12. Slice NC-MSP-08 — W9 Enablement and Capacity Promotion Support

Same architectural rule as W4.

Permitted work is evidence-driven scaling/tuning required to satisfy W9 without violating P14-P20 invariants.

Q9 requires the full W9 evidence bundle and may publish capacity nine only for the exact validated hardware/software profile.

A W9 failure does not roll back a valid W4 product profile.

---

## 13. Slice NC-MSP-09 — W16 Characterization / Optional Promotion

W16 begins as characterization, not a promised product requirement.

The slice may implement evidence-driven optimizations that preserve architecture and lower-rung behavior. It may promote capacity sixteen only when Q16 passes all P20 capacity, resource, churn and profile-binding Gates.

If W16 does not satisfy headroom or quality on a target hardware profile, the correct result is a lower published validated capacity, not a hidden alternative multi-window/multi-pipeline architecture.

---

## 14. Cross-slice invariants

Every P31 package derived from this plan must preserve these invariants:

1. Axent keeps physical-device runtime/session/media isolation.
2. NearCast logical sessions do not duplicate Axent transport/session pumps.
3. Video and audio product execution remain separate GstPipelines with independent base-times.
4. Same-session A/V coherence uses common absolute presentation-target semantics, never raw PTS equality.
5. Existing `HidGstAudioClockDiscipline` is reused/adapted, not replaced by a second PLL/timeline system.
6. HID presentation lead is charged once.
7. No unrelated session becomes another session's content/timing master.
8. Receiver callbacks never directly perform structural Gst graph mutation.
9. One session's backpressure cannot block another Axent device lane.
10. One branch failure is not whole-pipeline failure; one media-pipeline failure is not automatically the other media-pipeline failure.
11. No branch EOS may drain/terminate the shared product pipeline.
12. Candidate preparation precedes victim detach in normal replacement; pre-commit candidate failure preserves victim.
13. Stable slot identity survives replacement; unaffected slots do not move at full-capacity FIFO replacement.
14. `SingleFocus` remains default and one audible session must not wait for unrelated non-focused sessions.
15. Runtime probing may lower but never raise capacity above durable validated profile evidence.
16. Legacy remains one capacity-one fallback/oracle during migration; it may not be instantiated once per session to emulate multi-view.
17. No temporary long-lived `RenderArbiter` becomes a second presentation authority.
18. AirPlay/WebRTC protocol timing recovery remains below the common presentation seam when those protocols are migrated later.

---

## 15. Legacy-profile retirement rule

`LegacySplitSingleSession` may be removed only after:

- Q1 has passed on the intended production profile(s);
- Unified capacity-one has an independently reviewable stable period;
- rollback/recovery ownership in Unified is adequate for production use;
- no release process still depends on Legacy as the required emergency path.

Removing Legacy before those conditions would destroy the principal regression oracle and fallback too early.

---

## 16. AirPlay / WebRTC follow-on boundary

The common architecture is intentionally protocol-neutral, but the first implementation program is HID-first.

After the HID path proves the common seams:

```text
ReceiverRegistry
  -> ProtocolMediaAdapter
  -> SessionTimeMapper
  -> SessionVideoBin / SessionAudioBin
```

AirPlay can be migrated without retaining a protocol-owned final product window. WebRTC can later feed recovered media after `webrtcbin/rtpbin` jitter/reorder/clock recovery.

Those migrations require their own P30/P31 scope or a later extension of this plan. They must not be silently bundled into NC-MSP-00 through NC-MSP-06.

---

## 17. P31 packaging strategy

Each `NC-MSP-*` execution task receives a separate P31 package. A package must be narrow enough that its required changes, forbidden changes, tests, evidence and terminal success can be frozen before P32.

P31 must include:

- repository identity `github / Mostorm-Labs/NearCast`;
- exact same-repository package materialization ref;
- non-null `task_anchor` with `relation: ancestor`;
- exact P14-P20 authority refs/revisions needed by the slice;
- exact source/file scope after repository preflight;
- required and forbidden changes;
- required deterministic/integration tests;
- required versus optional hosted verification;
- blocking versus corroborative evidence;
- slice-specific performance/behavior constraints;
- durable reviewer-accessible materialization requirement;
- explicit terminal success criteria;
- explicit terminal blocker classes;
- `continue_until_terminal_state: true`.

P31 must not make future Q1/Q2/Q3/Q4/Q9/Q16 Gate verdicts into values that P32 is expected to synthesize. When a hardware qualification is outside the coding surface, the package may require the instrumentation/evidence-producing capability while leaving the later review-owned qualification pending.

---

## 18. First package recommendation

The first P31 task should be:

```text
Task ID: NC-MSP-00
Name: Presentation Verification Foundation
Primary P20 binding: V0 + V1 capture capability
```

Reason:

- P20 explicitly requires a canonical evidence path;
- the fresh W0 comparison should be available before legacy renderer semantics are materially touched;
- verification schema/calculator work is low-risk and independently testable;
- it creates the durable evidence vocabulary every later slice needs;
- it avoids beginning the architectural migration inside the two current monolithic files before closure contracts exist.

After NC-MSP-00 reaches its own review closure, P31 may package NC-MSP-01.

---

## 19. P30 status

P30 status: `READY`

Rationale:

- Current Authority is continuous through P20;
- no material P14-P20 contradiction was found;
- current repository reality matches the migration problem described by P15/P16;
- implementation slices preserve the final target architecture and avoid a throwaway Phase-2 renderer;
- proof obligations are assigned to the slice where their failure mode first becomes meaningful;
- hardware qualification blockers are separated from code implementation progress without allowing unqualified product promotion;
- the first executable task is unambiguous and suitable for P31 packaging.

Recommended next lifecycle step:

```text
P30 Implementation Planning
  READY
    -> P31 Task Packaging for NC-MSP-00
```
