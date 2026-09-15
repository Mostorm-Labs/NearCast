# NearCast Multi-Session Presentation Engineering / Optimization

Status: P18 engineering / optimization authority baseline for NR-M0 / NR0 / NR1
Last updated: 2026-09-15
Consumes:
- `docs/architecture/MULTI_SESSION_PRESENTATION_ARCHITECTURE.md`
- `docs/architecture/MULTI_SESSION_PRESENTATION_MODULE_DESIGN.md`
- `docs/architecture/MULTI_SESSION_PRESENTATION_RUNTIME_DATA_FLOW.md`
- `docs/architecture/MULTI_SESSION_PRESENTATION_PLATFORM_CONTRACT.md`
Repository baseline at P18 entry: `f84be4567524120b9af4d806b0b6c521536ee91c`

## 1. Purpose and P18 boundary

P18 converts the P14-P17 architecture into measurable engineering budgets and evidence gates. It does not redesign ownership.

P18 owns:

- benchmark workloads and hardware/environment fingerprints;
- baseline/reference-path selection;
- single-session regression gates;
- 1/2/4/9/16 presentation-capacity qualification;
- end-to-end latency and same-session A/V synchronization evidence;
- compositor/mixer cost measurement;
- D3D11 decode/composition/GPU-memory budgets;
- CPU/RAM/thread scheduling headroom;
- branch queue/backpressure budgets;
- feeder fairness requirements;
- attach/detach/cutover/recovery timing evidence;
- long-run resource-stability evidence;
- capability-tier publication rules;
- optimization experiments, rollback criteria, and evidence artifacts.

P18 does **not** authorize:

- one product GstPipeline per session;
- shared audio/video GstPipeline base-time;
- protocol-owned final product windows;
- cross-session content synchronization;
- replacement of HID timing discipline with a new generic PLL;
- silent fallback from multi-view to multiple independent windows;
- claiming 16-view support merely because the software hard limit is 16.

The guiding rule is:

> Optimize only after workload, metric, baseline, target, resource budget, observability, and rollback path are explicit.

## 2. Engineering truth model

P18 distinguishes three kinds of statement.

### 2.1 Architecture invariant

A behavior that may not be traded away for performance, for example:

- same-session A/V timing remains coherent;
- one session cannot stall another session's ingress;
- branch failure stays branch-local when the shared execution domain is healthy;
- video/audio product pipelines keep independent base-times;
- `SingleFocus` audio from Session A does not wait for Session B/C/D;
- multi-view is one product output surface, not N windows.

### 2.2 Regression gate

A quantitative comparison against the current known-good HID path on the **same hardware, source, content, OS/driver, and measurement method**.

The principal oracle is:

```text
LegacySplitSingleSession
```

The target under comparison is:

```text
UnifiedPresentation with exactly one presented HID session
```

### 2.3 Hardware-capacity evidence

A platform/SKU may advertise only the largest capacity rung actually validated on that hardware/software profile.

```text
software hard limit = 16
validatedVideoPresentationCapacity = evidence-based 1 / 2 / 4 / 9 / 16
validatedAudioMixCapacity = evidence-based count
```

The hard limit is not a performance claim.

## 3. Existing measurement assets to preserve

The current HID implementation already exposes useful measurements and they become the baseline vocabulary rather than being discarded.

Existing video observations include:

- source timestamp;
- input/submitted/decoded/sink/presented counters;
- source-to-submit latency;
- submit-to-decode latency;
- decode-to-present latency;
- input/decode/sink/present rates;
- appsrc level / backpressure;
- sink/present PTS;
- pipeline running time;
- PTS-ahead observations;
- D3D11 adapter identity;
- GPU memory budget and current usage.

Existing audio observations include:

- input/submitted/decoded/sink counters;
- appsrc/queue levels and queue age;
- sample-count segment identity;
- source phase debt;
- playout queue age;
- sink-stall observation;
- rate estimate/correction ppm;
- rephase/catch-up counters;
- sink rendered/dropped counters;
- sink buffer/latency settings;
- source/device/PCM/sink timestamp observations;
- active recovery action and gap reason.

Current queue/recovery values are reference evidence, not automatically the final multi-session optimum:

```text
legacy HID video appsrc/queue ceiling:
  4 buffers
  8 MiB encoded bytes

legacy HID audio appsrc/queue ceiling:
  16 buffers
  2 MiB encoded bytes
  350 ms Gst queue cap

legacy audio policy:
  target queue age = 300 ms
  recovery threshold = 500 ms
  minimum recovery interval = 1000 ms
  recent-backpressure window = 750 ms

legacy HID presentation lead default:
  300 ms
```

Unified presentation must not independently add another 300 ms mapper/compositor/mixer safety delay on top of the existing HID presentation lead.

## 4. Evidence artifact and environment fingerprint

Every performance result used to raise a validated capacity must carry a reproducible environment fingerprint.

Minimum record:

```text
PerformanceEvidenceHeader {
    nearcastRevision
    axentRevision
    gstreamerVersion
    windowsBuild

    cpuModel
    physicalCoreCount
    logicalCoreCount
    systemMemoryBytes

    gpuVendorId
    gpuDeviceId
    adapterIndex
    adapterLuid
    gpuDriverVersion
    dedicatedVideoBytes
    dxgiBudgetBytes

    displayResolution
    displayRefreshHz
    powerMode

    executionProfile
    configuredPresentationCapacity
    configuredAudioPolicy

    inputSessionCount
    presentedSessionCount
    codecMix
    inputResolutionFps[]
    outputCaps

    warmupDuration
    measurementDuration
    runId
}
```

Results without the environment fingerprint may be useful for debugging but cannot promote product capacity.

## 5. Workload classes

P18 defines a ladder rather than one synthetic maximum-load test.

### 5.1 W0 — legacy/reference single-session

Purpose: establish the known-good baseline.

Primary HID workload:

```text
1 physical HID session
1080p25 or 1080p30, matching the current product/source mode
H.265 product path and H.264 compatibility path both exercised
AAC audio
single-focus audio
LegacySplitSingleSession
```

Measurement must capture current latency, A/V relation, queue behavior, CPU/GPU memory and long-run stability before changing the renderer architecture.

### 5.2 W1 — unified single-session

Same source/content/hardware as W0, but:

```text
UnifiedPresentation
1 SessionVideoBin
1 SessionAudioBin
compositor and mixer present in final topology
```

W1 is the most important release gate. Multi-view work does not justify a material single-session regression.

### 5.3 W2/W4/W9/W16 — video capacity ladder

```text
W2  = 2 presented video sessions
W4  = 4 presented video sessions
W9  = 9 presented video sessions
W16 = 16 presented video sessions
```

Default engineering stress input is one independent 1080p25/30 encoded stream per branch unless a specific product SKU defines a different source contract.

Each rung must include:

- homogeneous H.264;
- homogeneous H.265 where target hardware supports it;
- mixed H.264/H.265;
- motion-heavy content;
- low-motion/static content;
- staggered and simultaneous session start;
- one branch disconnect/reconnect while others continue;
- one branch recovery while others continue.

W16 is initially a **characterization** target. It becomes a validated product capacity only after passing all gates on a specific hardware profile.

### 5.4 Audio ladder

Audio readiness and audibility are measured separately.

```text
ready inputs:    1 / 2 / 4 / 8 / 16
audible inputs:  1 / 2 / 4 / 8 / 16 where policy/capability allows
```

The default `SingleFocus` path must be tested with many ready/muted/excluded sessions and one audible session, because non-focused inputs must not increase the focused session's latency.

### 5.5 Real-device versus deterministic replay evidence

Two source classes are allowed:

1. **Physical-source evidence** — real NA20/NT10/AirPlay/WebRTC devices/protocol paths. This is authoritative for product behavior and end-to-end timing.
2. **Deterministic media replay** — repeated encoded streams with preserved source timing, useful for repeatable decoder/compositor scale tests.

Replay may qualify renderer capacity only when it still creates independent decoders/branches and exercises the same D3D11/compositor path. It does not replace physical-device lifecycle/transport evidence.

## 6. Measurement phases

Every capacity run follows the same phases.

```text
Bootstrap
  -> Warmup
  -> SteadyState
  -> Mutation/Recovery
  -> Cooldown/Detach
```

Recommended evidence durations:

- smoke/debug run: >= 2 minutes after warmup;
- capacity qualification: >= 10 minutes steady state;
- long-run resource stability: >= 60 minutes;
- long-run A/V drift evidence for single session: >= 30 minutes;
- attach/detach churn: repeated cycles sufficient to expose resource growth; minimum target 100 branch attach/detach transactions for engineering qualification.

These durations are evidence minimums, not queue/latency settings.

## 7. Single-session regression gates

`UnifiedPresentation` cannot replace the legacy path as default capacity-one execution until W1 passes these gates against W0 on the same machine.

Let:

```text
Tframe = source frame period for the measured stream
TaudioBlock = 1024 / sampleRate seconds for the existing HID AAC raw-block contract
```

At 48 kHz, `TaudioBlock` is approximately 21.33 ms.

### 7.1 Video latency regression

For source-to-present latency after warmup:

```text
Unified p95 <= Legacy p95 + 1 * Tframe
Unified p99 <= Legacy p99 + 2 * Tframe
```

This is a regression ceiling, not permission to add latency intentionally. The optimization target remains parity with the legacy path.

### 7.2 Same-session A/V regression

A/V comparison uses reconstructed absolute presentation time / measured output behavior, never raw audio PTS equality against raw video PTS.

Required:

```text
Unified p95 absolute A/V error
    <= Legacy p95 absolute A/V error + TaudioBlock

Unified p99 absolute A/V error
    <= Legacy p99 absolute A/V error + Tframe
```

Additionally, over a >=30 minute continuous run, net A/V drift between early and late steady-state windows must remain within one `TaudioBlock` unless an explicit recovery/discontinuity occurred.

A run with visible monotonic drift fails even if its short-window percentiles pass.

### 7.3 Frame continuity

After excluding intentional FPS caps and explicit recovery windows:

- presented-frame ratio for a healthy visible session should remain >=99% of its expected presentation cadence;
- p99 inter-present interval should not exceed two normal frame periods during steady state;
- compositor presence must not create periodic stalls synchronized to another inactive session.

If source cadence itself is irregular, source-cadence-normalized metrics are used rather than assuming fixed 30 fps.

### 7.4 Audio continuity

`UnifiedPresentation` must preserve the current successful HID semantics:

- no fabricated samples during source silence;
- `SourceSilenceResume` creates a new local segment;
- no duplicate 300 ms delay budget;
- no new persistent phase debt caused by `audiomixer`;
- sink remains clock-following (`provide-clock=false`, resample slave);
- source silence/video recovery remains independent.

Any need to rewrite `HidGstAudioClockDiscipline` to pass W1 is an architecture regression signal, not an optimization success.

## 8. Multi-session visible-quality gate

For every validated capacity rung `N`:

- each healthy visible session is measured independently;
- one slow/stalled/inactive session cannot increase another session's queue age or presentation latency outside normal shared-output jitter;
- adding/removing a branch cannot create a global frame pause larger than two output frame periods for unaffected sessions;
- unaffected sessions keep their slot identity and geometry across full-capacity replacement;
- a branch recovery must not change another session's mapper revision or timing phase;
- no branch may accumulate unbounded encoded/decoded backlog.

A capacity rung fails if one branch can make the compositor behave as if all branches share that branch's latency budget.

## 9. Cutover and dynamic-graph targets

Once a candidate already reached `MediaReady`, the remaining presentation transaction should be bounded.

Engineering target:

```text
slot commit -> candidate first presented frame <= 2 * output frame period
```

For unaffected sessions during attach/detach/replacement:

```text
largest extra present gap caused by the transaction <= 2 * output frame period
```

Evidence records separately:

- branch build time;
- request-pad acquisition/link time;
- decoder first-frame time;
- `MediaReady` time;
- cutover arm time;
- slot commit time;
- candidate first-present time;
- victim last-present/detach completion time.

A slow decoder/keyframe acquisition is not charged to `commit -> first present`; it is part of candidate preparation and must remain pre-commit where possible.

## 10. Recovery-time targets

Recovery evidence is scoped by failure domain.

### 10.1 Session branch recovery

Measure from recovery authorization to first healthy post-recovery media at the branch/output boundary.

Target is baseline-relative:

```text
Unified branch recovery time
    <= equivalent current HID recovery time + 250 ms
```

where an equivalent legacy event exists.

More importantly, unrelated branches must show no lifecycle restart and no global presentation gap beyond the shared-output jitter gate.

### 10.2 Shared video pipeline recovery

Measure:

- fault detection;
- `videoPipelineEpoch` advance;
- old graph quarantine;
- new base-time establishment;
- branch reattach;
- first recovered present for every current session.

Audio must continue throughout except for a truly common presentation-clock failure.

### 10.3 Shared audio pipeline/endpoint recovery

The inverse applies: video continues while audio output is rebuilt.

### 10.4 Presentation-clock recovery

This is intentionally the broadest and rarest recovery. It is not optimized by making ordinary branch errors escalate to it.

## 11. Latency budget accounting

P18 freezes one accounting rule:

> A millisecond may be charged to the end-to-end live latency budget only once.

The measured latency decomposition is:

```text
source/protocol recovery residence
+ NearCast receiver/adaptation residence
+ session ingress/feeder residence
+ decoder residence
+ mapper target lead not already owned below
+ compositor/mixer residence
+ sink/output residence
= observed end-to-end presentation latency
```

For HID, the existing 300 ms presentation lead is the reference lead at P18 entry. Unified presentation may redistribute residence inside that budget but must not stack another independent generic 300 ms delay.

For WebRTC later:

```text
RTP jitter-buffer residence
```

is measured separately from NearCast post-recovery lead.

## 12. Queue and backpressure budget

### 12.1 One logical branch budget, not one full budget per element

A branch may physically contain:

```text
NearCast feeder queue
appsrc internal queue
GStreamer queue
aggregator/output queues
```

but P18 measures their **combined age/residence**. Each layer is not allowed to independently consume the entire legacy latency budget.

### 12.2 Initial migration ceilings

For the first unified implementation, the legacy per-session ceilings are safe starting references so behavior changes can be isolated:

```text
video encoded branch ceiling:
  4 buffers / 8 MiB

audio encoded branch ceiling:
  16 buffers / 2 MiB
  Gst queue time ceiling 350 ms
```

These are compatibility ceilings, not performance targets.

P18 expects tuning to reduce unnecessary residence after W1 correctness is established.

### 12.3 Queue health rules

- steady-state queue age should remain near the existing live target rather than the maximum recovery threshold;
- `WouldBlock` is branch-local and returns promptly;
- an old cumulative backpressure counter is never a permanent health verdict;
- queue trimming creates an explicit discontinuity/recovery boundary;
- no retry loop may hold one old AU indefinitely;
- queue high-water marks are recorded per session.

## 13. Feeder fairness contract

The multi-session feeder must be work-conserving and bounded-fair.

Required observable behavior:

- Session A cannot monopolize the feeder because it has a deeper queue;
- a newly ready Session B receives service within a bounded number of other branch submissions;
- video and audio use separate scheduling domains;
- a blocked `appsrc` branch is skipped rather than making the feeder wait;
- control/graph mutation cannot be starved by high media arrival rate.

Initial implementation may use simple round-robin/active-list scheduling. More complex deficit/priority scheduling is justified only by evidence.

The scheduler must expose at least:

```text
per-branch service count
last-service age
skipped-full count
max service gap
active branch count
```

P18 does not authorize source/protocol-specific priority unless product policy defines it.

## 14. Video GPU/resource budget

### 14.1 Decoder/compositor capacity is empirical

Hardware decoder concurrency and D3D11 compositor throughput are not inferred from core count or vendor marketing. They are measured on the target adapter/driver.

The validated capacity rung is the largest rung passing quality, latency, recovery and resource-headroom gates.

### 14.2 GPU-memory headroom

The current runtime already observes DXGI local-memory `Budget` and `CurrentUsage`.

A capacity rung is not considered production-safe if NearCast steady-state usage drives the adapter above 80% of the current DXGI budget for the qualification workload.

This leaves a nominal >=20% budget headroom for desktop composition, driver allocations, transient decoder/compositor surfaces and neighboring processes.

Transient spikes are recorded separately; repeated budget pressure, eviction/thrashing, device removal or sharp latency spikes are a failure even if average usage is below 80%.

### 14.3 GPU-engine headroom

Qualification should collect Video Decode and 3D/Compute utilization through Windows telemetry/ETW/Performance Counters when available.

A rung should preserve approximately 20% sustained headroom on the bottleneck GPU engine during representative steady state. A platform may still be characterized above that point, but it should not advertise that rung as validated production capacity without additional thermal/long-run evidence.

### 14.4 D3D11Memory residency

Evidence records negotiated memory type per branch and compositor/output.

A session that unexpectedly falls to system-memory copy/upload is reported as a separate path and cannot be mixed into a "zero-copy" capacity result.

## 15. CPU and host-memory budget

### 15.1 CPU

Per-run evidence records:

- process CPU utilization;
- total system CPU utilization;
- graph-control thread CPU;
- feeder thread CPU;
- protocol/receiver CPU where relevant;
- sustained hottest logical-core pressure when measurable.

Production validation should retain approximately 20% headroom on the first host resource that saturates. CPU saturation that causes queue growth or presentation jitter fails the rung even if average process CPU appears acceptable.

### 15.2 Host memory

Record:

- process private bytes / working set;
- per-session encoded queue high-water bytes;
- GStreamer allocator/pool observations where practical;
- system commit pressure.

After warmup, repeated branch attach/detach must not cause monotonic host-memory or GPU-memory growth. A 60-minute churn/steady-state run that grows >5% of its post-warmup process/GPU footprint without returning after sessions detach is a leak/regression signal requiring investigation before capacity promotion.

## 16. Compositor engineering experiments

The architecture fixes `d3d11compositor`; P18 may tune its realization.

Required experiments include:

- one input versus 2/4/9/16 inputs;
- `ignore-inactive-pads=true` behavior with requested-but-not-producing candidate pads;
- geometry updates during below-capacity layout change;
- in-place full-capacity replacement without unaffected-pad movement;
- output caps/resolution/framerate choices;
- scale/filter cost for heterogeneous source resolutions;
- hidden/alpha-zero branch behavior;
- branch detach/request-pad release cost;
- D3D11 adapter/device-context propagation behavior.

Optimization priority:

```text
correct timing/isolation
  > avoid GPU<->CPU copies
  > stable latency
  > GPU memory headroom
  > throughput/max capacity
```

A higher session count that materially regresses single-session latency is not automatically the better configuration.

## 17. Audio mixer engineering experiments

The architecture fixes one product audio output domain; P18 may tune how inactive inputs are kept ready.

Compare at least two execution strategies under `SingleFocus`:

```text
WarmMuted:
  non-focused ready branches continue decode/normalize
  remain mix-attached at gain 0
  fastest focus switch, higher CPU/mixer work

ColdExcluded:
  non-focused branches retain session/timing state
  decode/mix execution may be reduced/detached
  lower resource use, higher focus-switch prime cost
```

Evidence must compare:

- focused-session latency;
- focus-switch time;
- CPU use;
- queue growth while excluded;
- source-silence behavior;
- mixer latency with 1/2/4/8/16 ready inputs;
- audible-set changes under multi-input modes.

The selected optimization may vary by validated hardware profile, but product `AudioPolicy` semantics remain unchanged.

## 18. Single-input compositor/mixer decision

P17 froze the target topology: unified mode keeps compositor/mixer present with one session, avoiding a live topology swap when a second session joins.

P18 therefore does **not** optimize by dynamically bypassing the compositor/mixer inside an active `UnifiedPresentation` generation.

Instead the evidence decision is:

```text
if W1 passes single-session regression gates:
    UnifiedPresentation becomes eligible as normal capacity-one execution
else:
    keep LegacySplitSingleSession as product default/fallback
    optimize unified compositor/mixer implementation
    do not hide the regression by hot-swapping topologies
```

This preserves one final architecture while keeping a known-good rollback path during migration.

## 19. Capacity promotion rules

Video capacity is promoted rung by rung.

```text
1 -> 2 -> 4 -> 9 -> 16
```

To promote from `Nprev` to `Nnext`, the target hardware profile must pass:

1. steady-state visible-quality gate;
2. same-session A/V gate for sampled sessions;
3. per-session backpressure/isolation gate;
4. attach/detach and FIFO replacement gate;
5. branch recovery isolation gate;
6. GPU memory headroom gate;
7. GPU/CPU saturation headroom gate;
8. long-run memory/resource stability gate;
9. no D3D11 device-loss/decoder-capacity instability under representative load.

A failed 9-session rung does not invalidate a passed 4-session capability. The platform publishes 4 until evidence changes.

## 20. Capability profile binding

Capacity evidence belongs to a hardware/software profile, not merely the NearCast binary.

Conceptually:

```text
ValidatedPresentationProfile {
    profileId
    nearcastVersionRange
    gstreamerVersionRange
    gpuVendorId
    gpuDeviceId
    optionalDriverConstraints

    validatedVideoPresentationCapacity
    validatedAudioReadyCapacity
    validatedAudioMixCapacity

    sourceModeConstraints
    outputModeConstraints
    evidenceRefs[]
}
```

Runtime probing still verifies required factories/properties/adapter state. A shipped validated profile is the upper evidence bound; runtime failure may reduce availability, but runtime probing alone cannot raise a capacity above unvalidated evidence.

## 21. Diagnostics additions required before optimization claims

Current diagnostics are strong for one HID session but P18 requires new multi-session dimensions.

Add/retain conceptually:

### Per-session video

```text
sessionId/generation
branchGeneration
codec / resolution / fps
queue age/high-water
submit/decode/compositor-input/present counters
source->submit
submit->decode
decode->compositor-input
compositor-input->present
absolute target error
present interval percentiles
memory type
recovery count/reason
```

### Per-session audio

```text
branch generation
participation state
input/decode/mix counters
queue age/high-water
source phase debt
rate estimate/correction
rephase/catch-up
mix input level/gain
sink-relative absolute timing error where measurable
```

### Shared video

```text
compositor input count
active/inactive pad count
compositor latency
output present cadence
videoPipelineEpoch
base-time
gpu adapter/budget/usage
shared recovery count/reason
```

### Shared audio

```text
ready input count
audible input count
mixer latency
endpoint latency/buffer time
audioPipelineEpoch
base-time
endpoint recovery count
```

### Cutover

```text
transactionId
candidate/victim/slot
prepare start
MediaReady
commit
first-present
victim detach complete
cancel/failure reason
```

## 22. Measurement method hierarchy

P18 distinguishes internal timing from physical/user-observed latency.

### Level A — internal deterministic timing

Use shared monotonic/Gst clock, source timestamps, pad/sink callbacks and correlation rings. Best for regression automation and per-stage decomposition.

### Level B — renderer/output observation

Use sink/base-sink render statistics, present callbacks and audio endpoint statistics to distinguish "reached sink" from "actually rendered" as far as platform APIs allow.

### Level C — external physical measurement

For release-significant single-session latency/lip-sync claims, use an external camera/audio or equivalent synchronized measurement rig where practical. This captures display scanout and speaker/device latency not visible to internal Gst timestamps.

Internal metrics may qualify implementation regressions; they must not be mislabeled as glass-to-glass latency if source/display physical delay was not measured.

## 23. Stress and adversarial scenarios

Each validated capacity needs more than a clean steady-state run.

Required scenarios include:

- all sessions begin simultaneously;
- sessions begin one-by-one;
- one session stops while others continue;
- repeated FIFO replacement at full capacity;
- one session stops producing video while keeping the connection alive;
- one session stops audio and later resumes;
- one video decoder enters safe-IDR recovery;
- one branch generates repeated `WouldBlock`;
- one candidate fails before cutover commit;
- one branch repeatedly attaches/detaches;
- audio focus changes while video layout remains stable;
- default audio endpoint changes;
- video shared-output rebuild while audio continues;
- audio shared-output rebuild while video continues;
- power/display/window resize/fullscreen changes where relevant;
- process long-run with periodic session churn.

The purpose is to expose shared-resource coupling, not merely peak throughput.

## 24. Optimization order

Optimization must follow this order unless evidence shows a different bottleneck:

1. eliminate duplicated latency budgets;
2. keep D3D11 video GPU-resident;
3. remove accidental blocking between sessions;
4. preserve feeder fairness;
5. tune branch queue residence/high-water marks;
6. tune compositor/mixer latency properties;
7. reduce unnecessary inactive-session decode/mix work;
8. reduce allocations/copies/pool churn;
9. tune worker count/thread affinity only when scheduling evidence justifies it;
10. consider codec/output-mode-specific capacity profiles.

Do not start with thread proliferation or custom schedulers if the measured problem is duplicate queue residence or GPU memory pressure.

## 25. Rollback/reference path

Until W1 passes and the first multi-session rung is accepted:

```text
LegacySplitSingleSession
```

remains the reference path for one-session HID behavior.

Rollback rules:

- execution profile is selected at an appropriate session/product boundary;
- no live session is half-owned by legacy and unified outputs;
- a unified playback-time branch failure uses unified recovery, not an opportunistic hot switch to an independent legacy window;
- fallback reason/profile selection is observable in diagnostics;
- disabling unified presentation must not remove the ability to reproduce the baseline measurements.

The legacy path is temporary evidence infrastructure, not a second multi-session architecture.

## 26. Recommended implementation/evidence slices

P18 aligns with the P16 migration path.

### E0 — instrumentation baseline

Before changing the final renderer topology:

- capture W0 on representative hardware;
- freeze benchmark content/source configuration;
- record legacy latency/A/V/resource percentiles;
- add missing evidence fields needed for W1 comparison.

### E1 — unified capacity one

Implement enough final modules to run one HID session through compositor/mixer topology.

Do not proceed to product-default multi-view until W1 regression gates pass.

### E2 — concurrent sessions, capacity one

Exercise multiple independent Axent/ReceiverSessions while presentation remains one slot.

Measure candidate preparation cost, non-presented branch resource cost and replacement isolation.

### E3 — two-view qualification

First mandatory multi-input compositor case.

Validate resource headroom, branch recovery isolation and single-session regression while a second branch exists.

### E4 — 4/9/16 ladder

Promote only passed rungs. Treat 16 as characterization until target hardware evidence supports it.

### E5 — mixed protocol cost

After HID establishes the shared renderer baseline, repeat relevant rungs with AirPlay and WebRTC ingress, recording protocol-recovery/jitter cost separately from presentation cost.

## 27. P18 frozen decisions

1. The current stable HID `LegacySplitSingleSession` path is the quantitative W0 oracle during migration.
2. `UnifiedPresentation` must first pass a one-session regression gate before multi-session throughput is treated as success.
3. The software hard limit of 16 is not an automatic validated hardware capacity.
4. Video capacity is evidence-promoted through 1/2/4/9/16 rungs.
5. Capacity evidence is bound to a hardware/software/output/source profile.
6. A validated rung keeps nominal resource headroom rather than running at known saturation; initial production guard is roughly 20% headroom on bottleneck CPU/GPU resources and DXGI memory budget.
7. Steady-state DXGI usage above 80% of the active budget fails the default production headroom gate until stronger hardware-specific evidence justifies otherwise.
8. Single-session Unified p95 source-to-present regression is limited to one source frame period over Legacy; p99 is limited to two frame periods.
9. Same-session A/V p95 regression is limited to one current audio raw-block duration over Legacy; p99 regression is limited to one source frame period, with no sustained long-run drift.
10. A healthy visible branch should retain >=99% expected cadence after excluding intentional caps/recovery windows; irregular sources use source-normalized cadence.
11. Candidate `commit -> first present` target is <= two output frame periods after MediaReady.
12. Unaffected sessions should not see transaction-induced presentation gaps larger than two output frame periods.
13. Existing HID 300 ms presentation lead is counted once. Compositor/mixer/mapper do not each add independent full safety delays.
14. Physical feeder/appsrc/Gst queues share one logical branch-residence budget; queue ceilings are not additive latency allowances.
15. Existing 4-buffer/8-MiB video and 16-buffer/2-MiB/350-ms audio limits are initial migration ceilings, not final tuning targets.
16. Multi-session feeding must be bounded-fair; one full branch is skipped rather than blocking others.
17. Normal video execution remains D3D11Memory-resident; system-memory fallback is separately measured and labeled.
18. Unified mode is not optimized by live direct-sink/compositor topology swapping. If one-session overhead is unacceptable, fix it or retain the legacy profile until it is fixed.
19. `SingleFocus` optimization may choose warm-muted or cold-excluded inactive audio execution only from measured resource/focus-switch tradeoffs; product policy semantics do not change.
20. Internal clock/pad measurements and external glass-to-glass measurements are reported as different evidence levels.
21. Long-run attach/detach and steady-state tests are required to detect GPU/RAM resource growth before capacity promotion.
22. Optimization order starts with duplicated latency/copies/blocking/queue residence before custom schedulers or thread proliferation.
23. A higher session count does not justify regressions in timing isolation, A/V coherence, recovery scope or final-output ownership.

## 28. Architecture-family completion and next lifecycle boundary

With P18, the P14-P18 architecture family has defined:

```text
P14  System Architecture
P15  Module Design
P16  Runtime Data Flow
P17  Windows Platform Contract
P18  Engineering / Optimization and Evidence Budgets
```

The next lifecycle work should consume these artifacts rather than redesign them.

Before implementation mutation, the control plane should next establish verification authority and implementation packaging for the staged evidence slices. In particular, downstream verification must materialize:

- W0/W1 single-session regression oracle and pass/fail calculation;
- capacity-rung evidence schema;
- branch-isolation/recovery tests;
- cutover timing oracle;
- long-run resource-stability oracle;
- hardware-profile/capability publication evidence.

P18 itself does not execute implementation or verification work.