# NearCast Multi-Session Presentation Verification Design

Status: P20 Current Verification Authority baseline for NR-M0 / NR0 / NR1
Last updated: 2026-09-15
Process profile: Aegis Standard
Repository baseline at P20 entry: `92a83ee2a6eaf12c0d5abd6a0c644e2fd7b704fe`

Consumes current design authority:

- `docs/architecture/MULTI_SESSION_PRESENTATION_ARCHITECTURE.md` (P14)
- `docs/architecture/MULTI_SESSION_PRESENTATION_MODULE_DESIGN.md` (P15)
- `docs/architecture/MULTI_SESSION_PRESENTATION_RUNTIME_DATA_FLOW.md` (P16)
- `docs/architecture/MULTI_SESSION_PRESENTATION_PLATFORM_CONTRACT.md` (P17)
- `docs/architecture/MULTI_SESSION_PRESENTATION_ENGINEERING_OPTIMIZATION.md` (P18)

Existing verification/evidence inputs retained where applicable:

- `.github/workflows/windows-build.yml`
- `docs/TEST_CASES_DETAILED.md`
- `docs/TEST_CASES_SMOKE.md`
- `docs/hardware/hid-gstreamer-split-validation-2026-08-04.md`
- current `tests/*` deterministic coverage, especially HID timing, MediaCore recovery, Axent device/media, GStreamer runtime/caps/recovery tests

---

## 1. Stage contract

### 1.1 Role

P20 is the Verification Authority for the NearCast multi-session presentation change. It defines what evidence is required before downstream work may claim that the architecture is correctly implemented or that a specific hardware profile supports a specific presentation capacity.

### 1.2 Authority

P20 consumes P14-P18. It does not redefine product behavior, ownership, timing semantics, platform topology, or performance budgets.

If verification discovers that an important invariant cannot be proven because P14-P18 are contradictory or incomplete, verification stops and routes the finding to Authority Review rather than silently changing the design.

### 1.3 Objective

Freeze a credible proof system for:

- preserving the current good HID single-session behavior;
- proving the new unified compositor/mixer path does not materially regress single-session latency or A/V coherence;
- proving multiple Axent/receiver sessions remain independently owned and fenced;
- proving shared video/audio pipelines preserve branch isolation;
- proving FIFO cutover and stable-slot behavior;
- proving recovery scope is no broader than the actual failure domain;
- qualifying 1/2/4/9/16 capacity rungs from evidence rather than the software hard limit;
- publishing hardware capability only from a validated profile.

### 1.4 Non-goals

P20 does not:

- choose a different media architecture;
- authorize one product GstPipeline per session;
- require equal numeric PTS between the video and audio pipelines;
- introduce a new generic audio PLL;
- require 16 physical devices merely to benchmark renderer capacity;
- make all hardware qualification run on every source PR;
- require an external camera/audio rig to prove every internal timing regression;
- create proof-of-proof chains when existing deterministic tests adequately validate a measurement mechanism.

### 1.5 Required analysis

Every important invariant is analyzed through:

```text
Requirement / invariant
  -> material failure mode
  -> existing independent coverage
  -> residual proof gap
  -> oracle/reference
  -> fixture/workload
  -> exact execution method
  -> evidence artifact
  -> blocking or corroborative classification
  -> Gate criterion
```

### 1.6 Required output

This document is the P20 output and freezes:

- verification domains V0-V8;
- existing coverage inventory;
- required new verification mechanisms;
- evidence bundle format;
- blocking versus corroborative evidence;
- W0/W1 regression oracle;
- multi-session isolation/recovery/cutover oracles;
- capacity promotion Gate;
- long-run resource stability Gate;
- capability publication Gate;
- exact canonical verification entry point expected by P30/P31.

### 1.7 Quality / evidence Gate

P20 is READY only if every high-impact failure mode introduced by the new presentation architecture has either:

1. credible existing independent coverage, or
2. a frozen downstream verification obligation with an explicit oracle and Gate criterion.

A test is not blocking merely because it is useful. It is blocking only when its failure means a material required property has not been demonstrated and no independent mechanism already covers that property adequately.

### 1.8 Handoff

After P20 acceptance, the next normal lifecycle owner is P30 Implementation Planning. P30 must turn the verification domains into staged implementation/evidence slices; P31 then freezes the exact execution closure contract before source mutation.

---

## 2. Verification principles

### 2.1 Evidence must follow the failure mode

NearCast does not require the same evidence type for every claim.

Examples:

- timestamp/base-time algebra is best proven by deterministic unit tests;
- shared-compositor session isolation needs a real or faithful integration graph;
- decoder/compositor capacity and DXGI headroom require target hardware evidence;
- physical HID device/session concurrency requires real independent devices/sessions;
- renderer scaling to 9/16 streams may use deterministic replay if it still creates independent decoder branches and the same D3D11/compositor path.

### 2.2 Internal timing and physical latency are different claims

The default implementation Gate uses internal deterministic/output timing to compare W0 and W1.

External camera/audio measurement is:

- corroborative by default;
- blocking when NearCast makes a release-significant numeric glass-to-glass/lip-sync claim, or
- blocking when internal measurements materially conflict with reproducible physical observation.

Internal measurements must never be labeled glass-to-glass unless source capture, display scanout, and speaker/device delay are actually included.

### 2.3 Anti-proof-recursion

The verification harness does not need an independent second harness merely to prove the first harness. Instead, the small calculation components that could create a false PASS must have deterministic synthetic-trace tests.

Required calculator tests include:

- known percentile vectors for p50/p95/p99;
- stale-generation event exclusion;
- explicit recovery-window exclusion;
- reconstruction of absolute A/V timing from pipeline-local timestamps/base-time or captured absolute targets;
- cutover interval calculation;
- early-versus-late A/V drift calculation;
- resource-headroom threshold evaluation.

### 2.4 Historical evidence is not a fresh comparative baseline

`docs/hardware/hid-gstreamer-split-validation-2026-08-04.md` remains useful corroborative evidence that the split HID path has run successfully on real hardware and that its diagnostics are useful.

It does not replace fresh W0 because the NearCast revision, Axent revision, source behavior, and measurement harness have changed. W0 and W1 qualification must be run on the same machine/source/content/OS/driver/configuration and with the same measurement method.

---

## 3. Existing independent coverage

The following current tests remain mandatory regression evidence for changes that touch their contracts.

### 3.1 HID timing and independent pipeline base-times

`HidGstSplitPolicyTest` already proves, among other behavior:

- one shared absolute presentation target may map into different audio/video pipeline-local PTS values;
- adding each pipeline's own base-time reconstructs the intended absolute target;
- the configured HID 300 ms lead is applied once;
- lifecycle fence matching is fail-closed;
- video and audio queue budgets are independent;
- AAC sample-count timing avoids packet-rounding drift;
- source-silence resume establishes a live branch-local target without inheriting stale phase debt.

This is blocking deterministic regression coverage for those semantics. It is not evidence that a new shared compositor or mixer works.

### 3.2 Audio continuity and recovery semantics

Existing coverage includes:

- `AudioTimelineTest` for sequence wrap, sample/time conversion, drift, cursor jump, arrival gap, sequence gap, and explicit discontinuity;
- `GStreamerAudioRecoveryPolicyTest` for bounded endpoint recovery and separation of ordinary timeline rephase from physical sink recovery;
- `GStreamerAudioCapsTest` for supported/rejected AAC input contracts.

These tests remain blocking for touched behavior.

### 3.3 Video recovery/codec contract

Existing coverage includes:

- `MediaCoreRecoveryTest` for current safe recovery/catch-up behavior;
- `GStreamerH264ContractTest` for random-access/B-slice/SPS/PPS interpretation.

They remain regression evidence for legacy behavior but do not prove branch isolation inside the final shared video pipeline.

### 3.4 Axent inventory/device/media projection

Existing tests include:

- `AxentDeviceInventoryTest`;
- `AxentDeviceInventoryHostTest`;
- `AxentMediaBridgeTest`;
- `EmbeddedAxentSourceTest`;
- `AxentBuildProofTest`.

They prove important pieces of stable device identity, inventory selection/generation behavior, media projection, per-device diagnostics, hotplug and current source behavior.

The residual proof gap is that the target `ReceiverRegistry`/`SessionRegistry` plus shared presentation runtime must show two or more simultaneously live independent sessions without reverting to the old single-selected-device renderer ownership.

### 3.5 Hosted Windows build

The current Windows workflow performs Release configure/build, CTest, dependency boundary checks, package validation and `git diff --check`.

Hosted CI is blocking for deterministic/build/package regressions. It is not an authoritative hardware-performance environment: its GPU, physical HID sources, display/audio endpoints and sustained workload are not the target qualification profile.

### 3.6 Existing manual regression inventory

`docs/TEST_CASES_DETAILED.md` and `docs/TEST_CASES_SMOKE.md` remain useful regression inventories for HID, AirPlay, ControlPlane, stop/reconnect, packaging and basic stability.

They are supporting material, not the Current Verification Authority for the new multi-session presentation architecture.

---

## 4. Verification domains

P20 freezes nine proof domains.

```text
V0  Deterministic contract/build baseline
V1  Fresh Legacy W0 baseline
V2  Unified W1 single-session regression
V3  Concurrent sessions with presentationCapacity=1
V4  W2 shared composition / first true multi-view
V5  W4/W9/W16 capacity qualification
V6  Failure-domain and recovery isolation
V7  Cutover / FIFO / dynamic graph / stale-fence correctness
V8  Long-run resources and capability publication
```

The domains are not implementation phases by themselves; P30 may group them into vertical slices as long as the Gate dependency order is preserved.

---

## 5. Canonical verification harness and evidence bundle

P30/P31 must provide one canonical executable entry point with equivalent behavior to:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass `
  -File .\scripts\verification\Invoke-NearCastPresentationVerification.ps1 `
  -Scenario W0 `
  -ExePath .\build\Release\nearcast.exe `
  -OutputRoot .\artifacts\presentation-verification
```

The same entry point must support the applicable scenarios:

```text
W0
W1
Capacity1Concurrent
W2
W4
W9
W16
Recovery
Cutover
Churn
```

Exact parameter spelling may be refined by P30, but P31 must freeze one stable invocation surface. Verification must not require a reviewer to manually reconstruct pass/fail from ad-hoc logs.

Each run produces:

```text
artifacts/presentation-verification/<runId>/
  manifest.json
  metrics.json
  events.jsonl
  gate.json
  nearcast.log
  [gpu-or-etw.csv]
  [external-physical-evidence.*]
  [summary.md]
```

### 5.1 `manifest.json`

Must record at least:

```text
runId
scenario
nearcastRevision
axentRevision
gstreamerVersion
windowsBuild
cpuModel / core counts / memory
gpu vendor/device/adapter LUID/driver
dedicated video memory / DXGI budget
display resolution / refresh
power mode
execution profile
presentation capacity
audio policy
input session count
presented session count
codec/resolution/fps per input
output mode
warmup duration
measurement duration
fixture/content identity or physical device identities
```

Without the environment fingerprint a run is diagnostic only and cannot promote a hardware capacity.

### 5.2 `metrics.json`

Contains the derived metrics used by Gate calculation, including percentile inputs/counts and per-session plus shared metrics.

### 5.3 `events.jsonl`

Contains the time-ordered, generation-fenced event stream needed to independently reconstruct session/branch/cutover/recovery behavior.

### 5.4 `gate.json`

`gate.json` is machine-derived from the run evidence. It must identify:

```text
gateName
result = PASS | FAIL | BLOCKED_ENVIRONMENT
blockingChecks[]
corroborativeFindings[]
failedChecks[]
evidenceFiles[]
```

A required blocking check may not be silently represented as SKIP in a qualification claim.

---

## 6. V0 — deterministic contract/build baseline

### 6.1 Material failure modes

- timestamp logic no longer reconstructs the correct absolute target;
- one pipeline base-time is accidentally reused for the other pipeline;
- HID lead is double-applied in deterministic mapping logic;
- stale lifecycle events are accepted;
- audio silence/recovery semantics regress;
- Axent media identity/session/generation fields are lost;
- capability/profile calculation can publish invalid state;
- Gate calculator falsely passes known bad traces;
- ordinary code changes no longer build/test/package on Windows.

### 6.2 Oracle

Exact deterministic expected outputs and current established test contracts.

### 6.3 Required blocking evidence

For implementation changes in scope:

- Release Windows build;
- applicable CTest suite;
- `git diff --check`;
- existing relevant HID/Axent/MediaCore/GStreamer contract tests;
- new deterministic tests for new presentation modules;
- verification-calculator synthetic trace tests.

### 6.4 Required new deterministic coverage

P30 should create independently testable logic for at least:

- `SessionTimeMapper` and `PipelineTimeAdapter` target/base-time mapping;
- `PresentationAdmissionPolicy`;
- `PresentationSlotManager` including FIFO victim selection and stable slot reuse;
- `GridLayoutEngine` including centered incomplete final row;
- `PresentationCutoverCoordinator` transaction state/rollback;
- stale generation/fence rejection;
- feeder fairness policy/scheduler decisions;
- platform capability/profile clamping;
- evidence percentile/drift/cutover/resource Gate calculator.

Where logic can be tested without a GPU/Gst graph, GPU integration must not be used as a substitute for a deterministic unit oracle.

### 6.5 Gate

Any failing required V0 deterministic test is blocking for the source change that owns the behavior.

---

## 7. V1 — fresh W0 Legacy baseline

### 7.1 Objective

Create the comparison oracle for W1 from the current branch generation, not from historical documentation.

### 7.2 Fixture

On the qualification host:

```text
LegacySplitSingleSession
1 physical HID source
current product H.265 path and H.264 compatibility path where supported
1080p25/30 matching the source contract
AAC audio
SingleFocus
same display/audio endpoint used for W1
300 ms configured HID presentation lead unless the product configuration explicitly differs
```

### 7.3 Required measurements

At minimum:

- source -> submit -> decode -> sink/present timing;
- source-to-present p50/p95/p99;
- present interval p50/p95/p99;
- same-session absolute A/V error distribution;
- early/late A/V drift windows;
- video/audio queue residence and high-water marks;
- backpressure/drop/recovery counters;
- audio phase debt/rate correction/rephase/catch-up state;
- CPU, RAM, DXGI budget/usage and available GPU engine telemetry;
- negotiated video memory type and adapter identity.

### 7.4 Duration

- >=10 min steady state for basic baseline;
- >=30 min for A/V drift baseline;
- >=60 min when the run is also used as long-run release qualification.

### 7.5 Classification

Fresh W0 is blocking for a W1 comparative qualification, but not for unrelated source PRs.

The historical August split validation is corroborative context only.

---

## 8. V2 — W1 Unified single-session regression

### 8.1 Failure modes

- compositor/mixer adds material single-session delay;
- another full 300 ms lead is accidentally stacked;
- audio/video are incorrectly forced to equal numeric PTS despite independent base-times;
- same-session A/V phase drifts;
- compositor/mixer creates periodic stalls;
- audio mixer changes source-silence semantics or persistent phase debt;
- single-session GPU/CPU/memory cost makes the target execution path unsuitable.

### 8.2 Reference and fixture

W1 must use the same host, source, content mode, OS/driver, display/audio endpoint, power mode and measurement method as its fresh W0 reference.

```text
UnifiedPresentation
1 SessionVideoBin
1 SessionAudioBin
d3d11compositor present
audiomixer present
```

### 8.3 Blocking Gate calculations

Let:

```text
Tframe = measured/declared source frame period
TaudioBlock = 1024 / sampleRate
```

Video latency:

```text
W1 source-to-present p95 <= W0 p95 + 1*Tframe
W1 source-to-present p99 <= W0 p99 + 2*Tframe
```

Same-session A/V:

```text
W1 p95 absolute A/V error <= W0 p95 absolute A/V error + TaudioBlock
W1 p99 absolute A/V error <= W0 p99 absolute A/V error + Tframe
```

Long-run drift:

```text
abs(late steady-state A/V offset - early steady-state A/V offset)
  <= TaudioBlock
```

when no explicit recovery/discontinuity occurred between the compared windows.

Continuity:

- healthy visible presented cadence >=99% of source-normalized expected cadence after excluding intentional FPS caps and explicit recovery windows;
- p99 inter-present interval <=2 normal source frame periods during healthy steady state;
- no periodic stall attributable to an inactive compositor/mixer input.

Audio semantics:

- no fabricated samples during source silence;
- `SourceSilenceResume` remains a new local segment without inheriting old phase debt;
- sink remains clock-following (`provide-clock=false`, resample slave behavior);
- ordinary audio rephase does not reset video;
- safe video reanchor does not reset audio;
- current HID timing tests remain passing.

Latency accounting:

- diagnostics show one product presentation-lead owner for HID;
- no mapper/compositor/mixer layer independently adds a second full 300 ms safety delay;
- the W0/W1 end-to-end regression calculation remains the release decision, not a hand-inspected PTS comparison.

### 8.4 Gate meaning

W1 PASS permits `UnifiedPresentation` to become eligible as the normal capacity-one execution path.

W1 FAIL does not authorize a hot direct-sink/compositor topology switch. The product remains on `LegacySplitSingleSession` while unified implementation is optimized/fixed.

---

## 9. V3 — concurrent sessions with `presentationCapacity=1`

### 9.1 Objective

Prove the old Phase-2 product value using the final architecture: multiple independent device/session/media contexts may exist concurrently while only one presentation slot is visible.

### 9.2 Material failure modes

- creating/opening Device B destroys Device A resources;
- one global `sessionSerial/handoffEpoch` fences unrelated sessions;
- receiver/session presence itself triggers display replacement;
- candidate failure before MediaReady removes the current victim;
- stale asynchronous callbacks mutate the replacement session/slot;
- non-presented session resource activity stalls the presented session.

### 9.3 Blocking physical-device proof

For the first multi-device product qualification, use at least two independent physical HID device/session sources.

Required observations:

- both device contexts are concurrently online and independently identified;
- both logical sessions can own their own session/media lifecycle;
- opening/streaming B does not teardown A merely because B exists;
- only an admission-ready/MediaReady candidate may commit replacement;
- candidate failure before commit leaves A active;
- after commit, old-generation callbacks from A cannot mutate B's slot/branch;
- device-local recovery for A does not alter B's device-local generation, and vice versa.

### 9.4 Deterministic/replay supplementation

Mock/replay tests should independently exercise the admission/cutover/fence state machine, but they do not replace the two-physical-device proof of actual Axent/session concurrency.

---

## 10. V4 — W2 first true multi-view qualification

### 10.1 Objective

W2 is the first Gate that proves the target shared video/audio presentation topology rather than capacity-one migration behavior.

### 10.2 Failure modes

- one branch blocks/stalls the other at appsrc/feeder/compositor/mixer;
- an inactive compositor/mixer pad becomes latency authority;
- branch attach/detach causes global pipeline pause;
- one branch recovery changes another session's timing phase;
- unrelated slot identity/geometry moves during full-capacity replacement;
- SingleFocus audio from A is delayed by B's muted/excluded audio;
- D3D11 path falls silently to system-memory copies;
- GPU/CPU resources are already too close to saturation.

### 10.3 Required blocking evidence

W2 must include:

- two simultaneously visible independent branches;
- independent per-session source/queue/decode/present metrics;
- at least one branch stall/inactive-input scenario;
- at least one branch disconnect/reconnect;
- at least one branch video recovery while the other remains healthy;
- default `SingleFocus` with a non-focused ready audio source;
- below-capacity attach and full-capacity replacement behavior where applicable;
- D3D11 memory/adapter evidence;
- CPU/GPU/DXGI resource evidence.

### 10.4 Shared-isolation Gate

For each unaffected healthy session:

- another session must not create unbounded queue growth;
- another inactive/stalled input must not become its presentation-latency authority;
- attach/detach/replacement-induced extra present gap <=2 output frame periods;
- branch recovery may not advance the unaffected session's mapper/session generation or restart its branch;
- no whole video/audio pipeline rebuild is accepted as ordinary branch recovery.

W2 PASS is required before the product advertises a two-view capability.

---

## 11. V5 — W4/W9/W16 capacity qualification

### 11.1 Renderer capacity evidence

Renderer capacity may use deterministic replay when every stream still creates:

- an independent session branch;
- an independent decoder where the product path requires one;
- the same D3D11 memory domain;
- the same shared compositor/output path;
- independent timing/queue state.

This avoids requiring 9 or 16 physical senders simply to measure decode/composition scaling.

### 11.2 Physical source qualification remains separate

Replay cannot prove:

- physical multi-device transport concurrency;
- real sender lifecycle quirks;
- actual protocol recovery behavior;
- AirPlay/WebRTC adapter timing.

Those claims require their own physical/protocol evidence.

### 11.3 Capacity rung Gate

For a target rung N (`4`, `9`, or `16`), the hardware/software profile must pass:

- visible-quality/session-isolation Gate;
- sampled same-session A/V Gate;
- bounded per-session queue/backpressure behavior;
- attach/detach/FIFO replacement Gate;
- branch recovery isolation Gate;
- no D3D11 device-loss/decoder-capacity instability;
- steady-state DXGI current usage <=80% of the active budget under the qualification workload;
- approximately >=20% sustained headroom on the first bottleneck CPU/GPU engine, unless a stronger SKU-specific authority explicitly replaces this guard;
- long-run resource stability Gate.

### 11.4 Promotion semantics

Capacity promotes only rung-by-rung:

```text
1 -> 2 -> 4 -> 9 -> 16
```

A failed higher rung does not invalidate the highest lower rung already proven.

Example:

```text
W4 PASS
W9 FAIL
=> validatedVideoPresentationCapacity = 4
```

W16 remains characterization until a target hardware profile has passed all blocking criteria.

---

## 12. V6 — failure-domain and recovery isolation

P20 requires explicit fault injection/controlled failure evidence for each recovery domain.

### 12.1 Session video branch

Inject or deterministically trigger a branch decoder/parser/timing recovery.

PASS requires:

- only affected `SessionVideoBin` enters recovery when the shared video execution domain remains healthy;
- unaffected video branches continue;
- audio continues;
- unaffected session mapper/session generation does not change;
- affected branch reaches healthy post-recovery output;
- where a comparable W0 event exists, unified recovery time <= legacy equivalent +250 ms.

### 12.2 HID source gap / safe IDR

PASS requires:

- unsafe P frames are not presented through the recovery fence;
- reanchor occurs only on a safe random-access boundary;
- video branch recovery does not reset the audio sample-count/PLL timeline.

### 12.3 Audio source silence/rephase

PASS requires:

- no fabricated samples;
- resume creates the expected local segment/live target;
- old phase debt is not inherited;
- video remains unaffected.

### 12.4 Physical audio endpoint/default-device recovery

PASS requires:

- audio output/shared audio domain recovers;
- video remains running;
- ordinary branch source events are not misclassified as endpoint failure;
- recovery attempts remain bounded.

### 12.5 Shared video pipeline failure

PASS requires:

- `videoPipelineEpoch` advances;
- stale callbacks from the old graph cannot mutate the new graph;
- video graph is rebuilt/rebound using a fresh base-time snapshot;
- current sessions are reattached/recovered as designed;
- audio continues unless the common presentation clock itself is invalid.

### 12.6 Shared audio pipeline failure

Inverse requirement: video continues while shared audio output is rebuilt.

### 12.7 Common presentation-clock failure

This is the broadest recovery. Verification must show ordinary branch failures do not escalate to it. A true common-clock replacement may rebuild/rebind both media domains according to P14-P17.

---

## 13. V7 — cutover, FIFO, dynamic graph and stale-event proof

### 13.1 Required event sequence evidence

A full-capacity replacement must expose enough events to reconstruct:

```text
CandidateAccepted
CandidateBinBuilding
CandidateTimingMapped
CandidateMediaReady
CutoverArmed
SlotBindingCommit
VictimQuiescing
VictimBinRemoved
VictimRetentionAction
```

Equivalent naming is allowed; semantic ordering is not.

### 13.2 Blocking oracles

PASS requires:

- candidate is prepared before victim teardown where headroom permits;
- candidate failure before `SlotBindingCommit` leaves victim presented;
- `SlotBindingCommit` advances the binding generation atomically for the replacement;
- FIFO selects the oldest eligible presented victim at full capacity;
- replacement uses the victim's exact slot;
- unaffected slots retain identity and geometry;
- `commit -> candidate first-present <= 2 * output frame period`;
- unaffected sessions see transaction-induced extra present gap <=2 output frame periods;
- old session/track/stream/pipeline/slot-generation callbacks are rejected after commit;
- branch detach releases request pads/resources without propagating whole-product EOS.

### 13.3 Feeder fairness proof

At multi-session capacity, deterministic scheduler/integration evidence must show:

- a full branch is skipped rather than blocking feeder progress;
- Session A cannot monopolize service because its queue is deeper;
- newly ready Session B receives service within a bounded scheduler/service-gap policy;
- video and audio scheduling domains do not block one another;
- graph-control commands are not starved by continuous media arrival.

The exact numeric service-gap bound is frozen by P30/P31 once the scheduler shape is selected; it must be observable through per-branch service count, last-service age, skipped-full count and max service gap.

---

## 14. V8 — long-run resource stability and capability publication

### 14.1 Long-run/churn evidence

A production capacity qualification requires:

- >=60 min steady-state/churn evidence;
- >=100 branch attach/detach transactions for engineering qualification;
- no monotonic handle/thread/resource leak;
- no unrecovered post-warmup process/GPU footprint growth >5% without a documented benign allocator/pool explanation and independent evidence of bounded reuse;
- no sustained queue growth;
- no device removal or decoder instability caused by resource pressure.

### 14.2 Capability profile oracle

The published runtime/product capability must be bounded by durable evidence, conceptually:

```text
ValidatedPresentationProfile {
    profileId
    nearcastVersionRange
    gstreamerVersionRange
    gpuVendorId
    gpuDeviceId
    optionalDriverConstraints
    sourceModeConstraints
    outputModeConstraints
    validatedVideoPresentationCapacity
    validatedAudioReadyCapacity
    validatedAudioMixCapacity
    evidenceRefs[]
}
```

PASS requires:

- runtime probing may reduce availability when factories/device state are unavailable;
- runtime probing cannot raise capacity above the shipped validated profile;
- configured product capacity above validated platform capacity produces an explicit conflict/degraded-capability state;
- no fallback creates N native windows or N complete product pipelines to simulate a higher capacity;
- the effective profile/capacity and reason for reduction are diagnosable.

---

## 15. Audio-policy verification

Audio policy is verified independently from video capacity.

### 15.1 `SingleFocus`

Required proof:

- exactly the focused/selected session is audible under the default policy;
- non-focused ready/muted/excluded inputs do not increase focused-session latency beyond normal shared-output jitter;
- changing focus does not change video slot layout/identity;
- timing of non-focused sessions is not required to synchronize with the focused audio;
- focused Session A audio remains coherent with Session A video.

### 15.2 Warm-muted versus cold-excluded optimization

P18 permits either execution optimization. Verification compares:

- focus switch time;
- focused audio latency;
- CPU/mixer work;
- excluded/muted queue behavior;
- source silence/resume;
- mixer latency with ready input counts 1/2/4/8/16.

The implementation strategy may vary by hardware profile, but the product AudioPolicy result is the oracle.

### 15.3 Multi-input audio modes

`MixPresented` / `MixSelected` require separate capability qualification before product enablement. Multi-view video PASS alone does not claim multi-audible-input capacity.

---

## 16. Evidence/Gate hierarchy

P20 intentionally separates four Gate layers.

### Gate A — Implementation Change Gate

Purpose: source correctness for ordinary PR/package work.

Blocking evidence:

- Windows Release build;
- CTest/deterministic presentation tests;
- relevant existing regression tests;
- verification calculator synthetic tests;
- formatting/package checks where touched.

Hardware W0/W1/WN runs are not mandatory for every unrelated PR.

### Gate B — Unified Capacity-One Qualification

Purpose: authorize unified compositor/mixer path as normal single-session execution.

Blocking evidence:

- fresh W0 bundle;
- matching W1 bundle;
- W1 latency/A-V/cadence/audio-continuity Gates;
- required deterministic timing/recovery tests;
- no unresolved architecture-level failure discovered by the comparison.

### Gate C — Multi-Session Feature Qualification

Purpose: authorize product-visible two-session/multi-view behavior.

Blocking evidence:

- V3 two-physical-device/session concurrency at capacity one;
- W2 shared composition/isolation;
- branch recovery isolation;
- cutover/FIFO/stale-fence proof;
- resource headroom for the target hardware profile.

### Gate D — Capacity Promotion N

Purpose: publish a higher capacity for a specific hardware/software profile.

Blocking evidence:

- the relevant WN bundle;
- long-run/churn evidence;
- resource headroom;
- capability profile binding.

Failure of W9/W16 limits that capacity claim; it does not automatically block shipping a previously qualified lower rung.

---

## 17. Blocking versus corroborative evidence table

| Evidence | Classification | What it uniquely proves |
| --- | --- | --- |
| Windows Release build + CTest | Blocking for implementation changes | compile/link/deterministic contract regressions |
| HID timing/recovery unit tests | Blocking when timing/recovery touched | absolute-target/base-time/audio discipline invariants |
| Fresh W0/W1 pair | Blocking for unified-default qualification | real comparative single-session regression |
| Two physical HID sessions | Blocking for first real multi-device feature qualification | physical device/session concurrency through Axent/NearCast |
| Deterministic replay W4/W9/W16 | Blocking for renderer capacity if same decoder/D3D11/compositor path | scalable renderer resource/latency behavior |
| Historical Aug split validation | Corroborative | prior successful split HID hardware behavior |
| Old detailed/smoke docs | Corroborative/regression inventory | general product regressions outside new proof gaps |
| External camera/audio measurement | Corroborative by default; blocking for numeric physical latency claims/conflicts | physical end-to-end user-observed latency/lip-sync |
| ETW/GPU performance capture | Blocking when needed for capacity resource gate; otherwise corroborative | GPU/CPU engine saturation/headroom |

---

## 18. P20 frozen Verification obligations

1. W1 may not use the August historical run as its comparison baseline; W0 must be fresh and matched to W1.
2. Raw audio/video PTS equality is never a verification oracle; reconstructed absolute presentation relationship is.
3. Current HID deterministic timing/audio tests remain required regression evidence during migration.
4. One 300 ms HID presentation lead is counted once; a duplicated generic lead is a failure.
5. Unified capacity-one must pass W1 before becoming the default single-session path.
6. At least two physical independent HID device/session sources are required to qualify the first real multi-device session-concurrency feature.
7. Higher renderer capacity may be qualified with deterministic replay only when it exercises independent branches/decoders and the same D3D11/compositor path.
8. Replay does not prove physical transport/protocol concurrency.
9. W2 is the first blocking proof of shared compositor/mixer branch isolation.
10. A full/inactive/stalled branch may not make unrelated sessions wait on its latency budget.
11. `SingleFocus` non-focused inputs may not delay the focused session merely because they are ready/attached.
12. Branch recovery is blocking-fail if unrelated sessions restart or their timing/session generation changes without a shared-domain failure.
13. Safe HID video reanchor remains video-only; source-silence audio rephase remains audio-only.
14. Candidate pre-commit failure leaves the current victim presented.
15. Full-capacity FIFO replacement reuses the victim slot; unaffected slot identity/geometry remains stable.
16. `commit -> first present` and unaffected-session cutover gaps are bounded by the P18 two-output-frame target.
17. Stale callback rejection must cover device-local, session/track, pipeline and slot-binding execution generations as applicable.
18. A capacity rung may be published only from a profile with reproducible environment/evidence identity.
19. Default production qualification fails when steady DXGI usage exceeds 80% of active budget or the bottleneck resource lacks the nominal P18 headroom without stronger profile-specific evidence.
20. Long-run/churn evidence is required before capacity promotion, not before every source PR.
21. A failed higher capacity rung does not invalidate a previously passed lower rung.
22. Runtime probing may reduce but never increase capacity beyond validated evidence.
23. Required Gate checks use PASS/FAIL/BLOCKED_ENVIRONMENT; they cannot be silently SKIPped while still claiming qualification.
24. The verification calculator itself receives deterministic synthetic-trace tests; no recursive second proof system is required.
25. P20 does not authorize implementation. P30/P31 must consume this authority and freeze slice-specific closure contracts before P32.

---

## 19. P20 status and next lifecycle boundary

P20 status: `READY`

Rationale:

- P14-P18 provide trusted current design/engineering inputs for this scope;
- current repository tests provide meaningful independent coverage for established HID/Axent contracts;
- the new shared-presentation proof gaps are explicitly enumerated;
- every material new failure domain has a frozen downstream oracle/evidence obligation;
- blocking evidence is scoped to the Gate where it uniquely matters rather than making all hardware evidence globally blocking.

Recommended handoff:

```text
P20 Verification Design
  READY
    -> P30 Implementation Planning
```

P30 should plan the work as evidence-gated vertical slices, normally:

```text
E0  verification harness + missing instrumentation + fresh W0
E1  unified capacity-one implementation + W1 Gate
E2  concurrent sessions, presentation capacity one + V3 Gate
E3  W2 shared composition + recovery/cutover Gate
E4  W4/W9/W16 qualification ladder
E5  AirPlay/WebRTC mixed-protocol qualification after HID renderer baseline
```

P31 must then freeze the exact authority refs, required/forbidden source changes, test/oracle commands, blocking versus corroborative evidence, terminal success conditions and explicit blockers for each executable task package.
