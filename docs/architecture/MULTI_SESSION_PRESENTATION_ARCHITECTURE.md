# NearCast Multi-Session Presentation Architecture

Status: proposed authority baseline for NR-M0 / NR0 / NR1
Last updated: 2026-09-14

## 1. Purpose

NearCast is moving from a single-active-source receiver toward a parameterized multi-session casting runtime. This document freezes the product presentation behavior, timing authority, GStreamer execution boundaries, and compatibility rules that NR-M0 through NR2 must preserve.

The architecture separates:

- ingress capacity and connected-session lifecycle;
- presentation admission and stable slots;
- layout geometry;
- audio presentation and mixing policy;
- per-protocol source-time recovery;
- protocol-neutral mapping to an absolute presentation-clock target;
- pipeline-local conversion from that target to each GstPipeline's own running-time/base-time domain;
- video composition, audio mixing, and physical output;
- protocol-specific receiver behavior.

HID, AirPlay, and later WebCast consume the same product presentation semantics. Layout, admission, slot replacement, audio policy, and retention must not branch on protocol type.

A central compatibility rule is now explicit:

> NearCast unifies presentation-clock semantics and session phase. It does not unify GstPipeline base-time, does not require audio/video pipelines to use the same numeric PTS, and does not attempt to synchronize unrelated senders' content timelines.

## 2. Capacity model

NearCast software hard limits:

```text
maxIngressSessions = 16
systemMaxPresentationSessions = 16
systemMaxAudioMixInputs = 16
```

Product and platform layers may lower presentation capacity:

```text
effectivePresentationCapacity = min(
    systemMaxPresentationSessions,
    platformValidatedPresentationCapacity,
    productConfiguredPresentationCapacity
)
```

Typical product presets may be 1, 2, 4, 9, or 16, but the architecture accepts any value in the range 1..16.

Ingress capacity and presentation capacity are independent. Audio capacity is also independent from audio behavior. Platform capability reports the maximum number of concurrent audio inputs that can be mixed reliably; product policy decides which inputs are audible.

## 3. Core ownership model

```text
Receiver adapters
    -> SessionRegistry
    -> protocol clock / jitter / discontinuity recovery
    -> SessionTimeMapper
         -> absolute PresentationClockTarget
    -> PresentationAdmissionPolicy
    -> PresentationSlotManager
    -> GridLayoutEngine
    -> PresentationRuntime
         -> VideoPresentationPipeline (own GstPipeline/base-time)
              -> per-session video branches
              -> VideoCompositor
              -> VideoOutput
         -> AudioPresentationPipeline (own GstPipeline/base-time)
              -> per-session audio branches
              -> AudioMixNode
              -> AudioOutput

AudioPresentationRuntime
    -> AudioMixPolicy
    -> AudioInputRegistry
    -> AudioGainController

SessionRetentionPolicy owns what happens to a displaced session.
```

### SessionRegistry

Owns connected session identity and lifecycle. Session identity is independent from protocol identity.

### SessionTimeMapper

Owns the protocol-neutral boundary from recovered session-local media timing to an absolute NearCast presentation-clock target. It does not expose a GstPipeline base-time as product semantics.

### PresentationRuntime

Owns the product media-execution boundary and the shared presentation clock semantics. It coordinates two independently recoverable product media pipelines on Windows:

- `VideoPresentationPipeline`;
- `AudioPresentationPipeline`.

The two pipelines may use the same `GstSystemClock`, but each GstPipeline owns its own base-time and running-time domain.

### PresentationAdmissionPolicy / PresentationSlotManager / GridLayoutEngine

Admission chooses whether a session is presented and which FIFO victim is displaced. Slot management owns stable slot identity and binding generation. Layout owns geometry only.

### AudioPresentationRuntime

Owns product audio participation, `SingleFocus` / multi-input policy, gain/mute state, capability conflict handling, and physical audio-output behavior. It does not own protocol codec or transport semantics.

`AudioMixNode` is a logical mixing capability. The architecture does not require a specific GStreamer element to remain permanently in the single-input fast path; exact always-on-mixer versus optimized single-input realization is a downstream engineering choice as long as the product contract and transition behavior remain unchanged.

## 4. Frozen presentation behavior

### 4.1 Adaptive layout below capacity

For current presented count `N`:

```text
columns = ceil(sqrt(N))
rows = ceil(N / columns)
```

Rows fill in row-major order. If the final row is incomplete, the complete group of tiles in that row is horizontally centered. Tile size remains uniform.

Examples:

```text
N=3
[A] [B]
   [C]

N=5
[A] [B] [C]
   [D] [E]

N=7
[A] [B] [C]
[D] [E] [F]
   [G]
```

### 4.2 Stable slots at full capacity

When presentation is full, a newly admitted session replaces the oldest presented session in that victim's exact slot. Unaffected slots retain identity and geometry.

```text
Before:
[A] [B]
[C] [D]

E joins, A is oldest:
[E] [B]
[C] [D]
```

FIFO decides the victim; it does not reflow unaffected slots.

## 5. Retention and replacement

Default behavior:

```text
presentationOverflowPolicy = disconnect-oldest
```

Optional future behavior may keep a displaced session as standby or reject a newcomer where a product explicitly requires that model.

Where resource headroom permits, replacement is prepared before victim teardown:

```text
incoming accepted
    -> receiver/session media initialization
    -> timing mapping ready
    -> relevant media ready
    -> choose FIFO victim
    -> arm cutover
    -> atomically replace slot binding
    -> detach victim media branches
    -> apply retention policy
```

The design must not depend on temporarily exceeding the 16-session ingress hard limit. If all ingress resources are occupied, an explicit observable preemption path may terminate the selected victim before candidate preparation completes.

## 6. Audio presentation and mixing

### 6.1 Tagged product policy

```text
AudioPolicy =
    SingleFocus
  | MixPresented { optional limit, selection }
  | MixSelected  { limit }
```

`SingleFocus` is the default and intrinsically permits at most one audible session. It must not carry a redundant mix-input limit.

`MixPresented` makes presented sessions eligible for mixing, optionally constrained by a deterministic selection rule. `MixSelected` mixes an explicitly selected subset.

Platform capability is separate:

```text
AudioPlatformCapability.maxConcurrentMixInputs
```

The runtime must not silently reinterpret product policy when requested mix cardinality exceeds validated platform capability.

### 6.2 Decode and normalization boundary

A `ProtocolMediaAdapter` may emit encoded or decoded recovered media. HID is explicitly allowed to retain its current encoded AAC/H.264/H.265 ingress shape.

Before audio reaches the logical `AudioMixNode`, each session's audio branch must normalize it to the agreed PCM contract. Therefore:

- protocol adapters do not have to decode AAC/ALAC/Opus solely to cross the common timing boundary;
- `AudioMixNode` never decodes protocol codecs;
- Windows GStreamer session branches may continue to own parser/decoder/convert/resample elements.

This preserves the current HID implementation seam while allowing protocols such as WebRTC to use helper GStreamer graphs where appropriate.

### 6.3 Audio clock authority

Each session retains source-local audio timing/discipline. No session's PTS/PLL becomes the clock authority for unrelated sessions.

The final physical audio path schedules buffers against the audio presentation pipeline's own running-time, derived from the common absolute presentation clock target and the audio pipeline's current base-time.

## 7. Media-time model

### 7.1 Time domains

NearCast uses these layers:

```text
1. Source Time
   HID device cursor / AirPlay media clock / WebRTC RTP+RTCP

        -> protocol/session recovery

2. Recovered Session Media Time
   source-local continuity, jitter/reorder recovery where applicable,
   discontinuity classification, audio sample discipline/PLL,
   meaningful intra-session A/V relationship

        -> SessionTimeMapper

3. Presentation Clock Target
   absolute monotonic target in NearCast's presentation-clock domain

        -> pipeline-local adapter

4. Pipeline-local running time / PTS
   targetClockTime - that GstPipeline's current base-time
```

Layer 3 is intentionally not a universal media PTS timeline. It answers one question: **at what absolute presentation-clock instant should this recovered media unit be presented?**

### 7.2 No cross-session content synchronization

Within one session, NearCast preserves the sender/content A/V relationship, subject to explicit track-local recovery segments.

Across unrelated sessions, no content synchronization is required. Session A audio does not need to align with Session B/C/D video. All sessions merely schedule their own live media against the same monotonic presentation-clock semantics.

### 7.3 Pipeline-local base-time is authoritative for Gst PTS conversion

For pipeline `P`:

```text
pipelineRunningTimeTarget(P)
    = PresentationClockTarget.targetClockTimeNs
      - gst_element_get_base_time(P)
```

The exact raw `GST_BUFFER_PTS` may additionally reflect the active TIME segment, but it must represent that pipeline-local target.

Therefore it is correct and expected that:

```text
VideoPipeline PTS != AudioPipeline PTS
```

while both represent the same desired absolute presentation instant.

A pipeline restart may create a new base-time without forcing the other media pipeline to restart. The restarted branch/pipeline simply remaps subsequent absolute targets through the new base-time.

## 8. PresentationClockDomain and SessionTimeMapper

### 8.1 PresentationClockDomain

`PresentationClockDomain` is a logical NearCast abstraction around the monotonic clock used for presentation scheduling. On Windows the preferred realization is the shared `GstSystemClock` used by the product video and audio pipelines.

It owns neither source clock recovery nor either GstPipeline's base-time.

It exposes an absolute `nowClockTimeNs` and a `presentationClockEpoch` only when the clock authority itself is replaced or invalidated. Restarting only audio or only video does **not** advance the shared presentation-clock epoch.

### 8.2 SessionTimeMapper input

```text
RecoveredMediaTime {
    sessionId
    sessionGeneration
    trackId
    trackGeneration
    syncDomainId
    mediaSegmentId
    mediaTimeNs
    durationNs
    discontinuity
}
```

Protocol-specific packet ordering, jitter handling, timestamp extension, and clock recovery needed to make `mediaTimeNs` meaningful must already have completed.

### 8.3 Mapper context

```text
PresentationMappingContext {
    presentationClockEpoch
    presentationClockNowNs
    sessionGeneration
    targetLeadHintNs
    recoveryMode
}
```

`targetLeadHintNs` is not permission to add a second buffering budget. For HID, the existing configured GStreamer playout lead remains the reference timing input until a later policy layer explicitly supersedes it. WebRTC jitter-buffer residence and NearCast post-recovery scheduling lead are likewise separate budgets and must not be counted twice.

### 8.4 Mapper output

```text
PresentationClockTarget {
    presentationClockEpoch
    sessionGeneration
    trackGeneration
    mapperSegmentId
    mappingRevision
    targetClockTimeNs
    durationNs
    discontinuity
}
```

Required invariants:

1. Mapper state is scoped to one logical session generation.
2. It never performs RTP packet reordering/jitter buffering or codec decode.
3. Continuous tracks in the same recovered `syncDomainId` preserve their content A/V relationship.
4. Audio and video may maintain independent branch-local discipline and recovery segments. Neither track becomes the other's clock master.
5. A source/track discontinuity starts a new mapper/branch segment rather than faking continuity.
6. Stale session/track generations fail closed.
7. `SessionTimeMapper` owns no Gst elements and does not read a pipeline base-time as part of its public contract.
8. Pipeline-local adapters convert `targetClockTimeNs` into their own PTS only after the mapper has produced the absolute target.

## 9. Protocol timing-authority boundaries

### 9.1 HID

```text
device cursor / encoded AU cadence
    -> HID cursor continuity and current branch-local discipline
    -> recovered HID media timing / absolute target semantics
    -> SessionTimeMapper-compatible PresentationClockTarget
    -> video/audio pipeline-local base-time conversion
```

The following existing HID behaviors are preserved as architecture constraints:

- shared session/device phase mapping expressed as an absolute clock target;
- audio and video pipelines use their own base-times;
- `HidGstAudioClockDiscipline` remains the audio timing discipline;
- audio sample-count timing/PLL remains independent from video;
- `SourceSilenceResume` starts a fresh branch-local audio segment near the live target and does not inherit old phase debt;
- safe video re-anchor remains video-local and does not reset audio;
- audio sink follows the selected/shared clock through resampling and must not become the session/master clock;
- source-local recovery is reason-classified rather than a single generic reset.

`HidGstSessionClock` is therefore reference implementation reality for the generic architecture pattern: compute an absolute target first, then subtract the active pipeline's own base-time.

### 9.2 AirPlay

AirPlay/UxPlay keeps protocol/media-clock recovery below the common mapper boundary. Once a stable session-local media timeline and discontinuity semantics exist, final product window/output/timing authority belongs to NearCast.

### 9.3 WebRTC

```text
RTP / RTCP / arrival
    -> webrtcbin / rtpbin reorder + jitter + clock recovery
    -> recovered WebRTC media timing
    -> SessionTimeMapper
    -> PresentationClockTarget
```

NearCast must not rewrite raw RTP timestamps before WebRTC/RTP timing recovery completes.

A protocol adapter may own a helper GstPipeline below this boundary. The architecture rule is not "only two GstPipelines process-wide"; it is that product video and audio presentation ownership is centralized above protocol helpers and that protocol helper latency cannot become global HID/AirPlay latency authority.

## 10. Windows NR1 execution topology

Preferred Windows topology:

```text
PresentationRuntime
|
|-- PresentationClockDomain
|    `-- preferred clock: GstSystemClock
|
|-- VideoPresentationPipeline : GstPipeline
|    |-- own base-time / videoPipelineEpoch
|    |-- SessionVideoBin[A]
|    |    `-- appsrc/ingress -> queue -> parser -> D3D11 decoder -> compositor pad
|    |-- SessionVideoBin[B..N]
|    `-- VideoCompositor -> VideoOutput
|
`-- AudioPresentationPipeline : GstPipeline
     |-- own base-time / audioPipelineEpoch
     |-- SessionAudioBin[A]
     |    `-- appsrc/ingress -> queue -> parser/decoder -> convert/resample -> gain -> mix input
     |-- SessionAudioBin[B..N]
     `-- AudioMixNode -> AudioOutput
```

The two product pipelines use the same presentation-clock semantics but are independent lifecycle/failure domains.

This is a deliberate preservation of the successful HID split-pipeline timing model. NR1 generalizes **what is inside each media pipeline** from one session to many sessions; it does not collapse video and audio into one GstPipeline.

## 11. Dynamic graph control and recovery domains

### 11.1 Graph-control ownership

GStreamer mutation is serialized per media pipeline:

```text
VideoGraphControl -> VideoPresentationPipeline
AudioGraphControl -> AudioPresentationPipeline
```

Receiver callback threads enqueue work; they do not perform blocking shared graph transitions while holding receiver/media-distribution locks.

A product-level `PresentationCutoverCoordinator` may coordinate slot/audio-policy commit across both media pipelines, but it does not turn them into one Gst lifecycle domain.

### 11.2 Session attach

Video and audio branches are created independently according to session capability and policy. They are kept isolated/blocked until their relevant readiness condition is satisfied.

```text
AdmissionAccepted
    -> allocate sessionGeneration and branch generations
    -> build required SessionVideoBin / SessionAudioBin
    -> attach blocked/isolated to the corresponding media pipeline
    -> establish absolute presentation-clock mapping
    -> feed media
    -> relevant MediaReady
    -> arm cutover
```

Muted or policy-excluded audio must not block a visual cutover.

### 11.3 Session detach

Detach invalidates the relevant binding/generation first, then flushes/unlinks only that session's media branch. EOS or flush from one removed session must not drain a shared product media pipeline.

### 11.4 Failure domains

**Track/session-local** failures include one parser/decoder error, one sender discontinuity, one session queue/backpressure episode, HID audio silence/rephase, or a stale callback. Recover the smallest session branch possible.

**Video-pipeline shared** failures include compositor/video-output/D3D11 failures that cannot be isolated to one session. Rebuild only the video presentation pipeline if required; audio continues.

**Audio-pipeline shared** failures include physical endpoint/output or shared mixer failures. Rebuild only the audio presentation pipeline if required; video continues.

**Presentation-clock/global** recovery is reserved for corruption or replacement of the common presentation-clock authority, unrecoverable control-plane invariant loss, or controlled product shutdown/restart.

No session-local failure may directly force both product pipelines to NULL.

### 11.5 Compatibility correction for current HID resets

Current single-session HID video recovery may reset its entire video GstPipeline `NULL -> READY -> PLAYING` because that pipeline contains only that session. In NR1 this exact operation cannot be reused for an ordinary session boundary: a single HID session must instead reset/rebuild its own `SessionVideoBin`/decoder branch so unrelated video sessions remain alive.

Likewise, the current HID audio branch can rebuild its entire audio pipeline because it is the only audio session. NR1 distinguishes:

- one session audio decode/timing failure -> rebuild that `SessionAudioBin` only;
- default render endpoint / shared AudioOutput failure -> rebuild the audio presentation pipeline/output domain;
- neither case resets video unless the presentation clock itself is invalid.

## 12. FIFO media-ready, cutover, and teardown

Full-capacity replacement is a transaction involving the candidate and one victim slot only:

```text
CandidateAccepted
    -> CandidateBranchesBuilding
    -> CandidateTimingReady
    -> CandidateMediaReady
    -> choose absolute cutoverClockTargetNs
    -> CutoverArmed
    -> SlotBindingCommit
    -> audio policy recompute
    -> VictimQuiescing
    -> VictimBranchesRemoved
    -> VictimRetentionAction
```

Rules:

1. FIFO selects the victim; the slot manager supplies the exact slot and geometry.
2. Candidate preparation precedes victim teardown where headroom permits.
3. `cutoverClockTargetNs` is an absolute presentation-clock target, not a shared pipeline running-time.
4. Video and audio independently convert that target through their own current base-times.
5. Slot-binding generation advances atomically at logical commit.
6. Unaffected slots do not move or restart.
7. Audio participation is recalculated from `AudioMixPolicy`, not inferred from FIFO.
8. Candidate failure before commit leaves the victim active.
9. The 16-ingress hard-limit preemption exception remains explicit and observable.

## 13. Latency and A/V-sync invariants

### 13.1 Intra-session A/V is hard; cross-session A/V is not

For one session with audio+video:

```text
Session A audio <-> Session A video
```

must preserve the content relationship in continuous operation and re-establish a bounded live relationship after explicit track recovery.

There is no requirement that:

```text
Session A audio <-> Session B/C/D video
```

be synchronized.

### 13.2 Branch-local recovery remains legal

A hard intra-session sync requirement does not mean audio and video share one mutable recovery anchor. Current HID behavior is intentionally preserved:

- audio source-silence resume may create a new audio segment around `clockNow + configured lead` without flushing video;
- a safe video IDR re-anchor may reset only video timing without touching audio;
- the two branches converge on live absolute presentation-clock semantics while retaining independent recovery machinery.

### 13.3 One latency budget; no duplicate playout delay

NearCast must not stack independent safety delays at every layer.

```text
protocol recovery/jitter
+ target presentation lead
+ branch queues
+ compositor/mix/output latency
= end-to-end latency budget
```

For HID, the existing `gstreamerPlayoutDelayMs`/session-phase lead must not be followed by a second generic `SessionTimeMapper +300ms` delay.

For WebRTC, protocol jitter-buffer residence is not automatically repeated as NearCast presentation lead.

### 13.4 Shared aggregators may not make one session global latency authority

A not-yet-ready, silent, stalled, or recovering session must not force healthy sessions to wait indefinitely in `VideoCompositor` or `AudioMixNode`. Dynamic-input readiness, inactive-pad handling, bounded queues, and late/drop behavior must be designed so one session cannot inflate all other sessions' latency.

The exact GStreamer element/property realization is P17/P18 work, but this latency-isolation requirement is P14 authority.

## 14. Concurrency, fencing, and backpressure

### 14.1 Generation model

The multi-session architecture generalizes current HID fencing to scoped generations:

```text
presentationClockEpoch
videoPipelineEpoch
audioPipelineEpoch
sessionGeneration
trackGeneration
streamGeneration
slotBindingGeneration
```

A pipeline restart increments only that pipeline's epoch. Replacing Session A does not invalidate Session B/C/D.

The current single-session global `sessionSerial` / `handoffEpoch` implementation is useful evidence but must not become one process-global multi-session fence.

### 14.2 Stale callbacks

Decoded, presented, media-ready, error, recovery-complete, and graph-control callbacks carry enough scoped identity to prove they still belong to the active branch and slot. Stale work is dropped and cannot bootstrap a replacement session or escalate an old failure.

### 14.3 Per-session flow control

Current HID non-blocking submission and bounded branch queues remain an architectural pattern. One session returning `WouldBlock`, accumulating queue debt, or entering recovery must not block receiver callbacks or ingestion for unrelated sessions.

No AirPlay->HID or other protocol handoff path may wait on blocking media/GStreamer work while holding a shared media-distribution lock.

## 15. WebRTC jitter versus NearCast latency authority

WebRTC/RTP owns:

- packet reorder window;
- jitter-buffer occupancy;
- late/lost packet handling;
- RTP timestamp extension;
- RTCP clock recovery;
- NACK/retransmission interaction where enabled;
- protocol-level recovered playout timing.

NearCast owns after that boundary:

- conversion to absolute presentation-clock targets;
- per-session post-recovery queue budgets;
- candidate media-ready deadline;
- post-recovery late/drop policy;
- compositor/mix/output scheduling.

A high-level product latency profile may configure both layers, but neither layer silently re-adds the other's budget.

## 16. Mixed-protocol diagnostics

Every presented session should expose at least:

```text
identity:
  sessionId, protocol, sessionGeneration
  slotId, slotBindingGeneration

clock/mapping:
  presentationClockEpoch
  sourceClockKind
  recoveredMediaTimeNs
  mediaSegmentId
  mapperSegmentId
  mappingRevision
  targetClockTimeNs

video execution:
  videoPipelineEpoch
  videoPipelineBaseTimeNs
  videoPtsNs
  videoPtsAheadNs
  queue/decode/present/drop counters
  compositor pad / D3D11 memory and adapter state

audio execution:
  audioPipelineEpoch
  audioPipelineBaseTimeNs
  audioPtsNs
  audio segment/sample discipline
  phase error, rate estimate/correction
  audible/mute/gain
  mixer/output queue and render/drop counters

recovery:
  protocol jitter/reorder metrics where applicable
  last recovery reason/action
  branch recovery count
  stale event drop count
```

Diagnostics must never compare raw audio PTS and raw video PTS as if equality were required across different GstPipeline base-times. A/V diagnostics compare their reconstructed absolute presentation targets and observed physical presentation behavior.

## 17. HID compatibility review before P15

The P14 architecture has been checked against the current split HID GStreamer implementation. The result is **compatible after the corrections in this revision**.

| Current HID behavior | NR1 decision | Assessment |
| --- | --- | --- |
| Video and audio are separate GstPipelines | Keep two product media pipelines | Preserved intentionally |
| Both use the shared GstSystemClock | Use common PresentationClockDomain / preferred GstSystemClock | Preserved |
| Each pipeline subtracts its own base-time from an absolute target | Generic pipeline-local time adapter does the same | Preserved; this is the reference timing pattern |
| `HidGstSessionClock` owns session absolute phase mapping | Generalize to per-session mapper/clock-target state | Preserved semantically, made multi-session scoped |
| Audio sample-count PLL is independent | Keep `HidGstAudioClockDiscipline` | Preserved |
| Source-silence resume starts fresh audio segment and avoids old phase debt | Keep branch-local recovery segment | Preserved |
| Safe video IDR re-anchor leaves audio untouched | Keep video-local recovery | Preserved |
| Audio sink `provide-clock=false`, resample-slaved | Audio output must not become session/master clock | Preserved |
| Current backend-wide session/handoff fence covers one session | Replace with per-session/per-pipeline scoped generations | Required change for multi-session correctness |
| Current video stream boundary may reset the whole video pipeline | Reset only the affected SessionVideoBin in multi-session operation | Required change because the pipeline becomes shared by video sessions |
| Current audio recovery may rebuild the whole only-session audio pipeline | Session audio failure becomes branch-local; endpoint/shared output failure may rebuild audio pipeline only | Required failure-domain refinement |
| HID enters GStreamer encoded | Common contract permits encoded or decoded media | Preserved; no forced predecode migration |
| Direct video sink / direct audio sink | Add compositor/mix execution for multi-session | New execution cost; must meet latency isolation/performance evidence before release |
| `gstreamerPlayoutDelayMs` establishes HID live lead | Mapper must not add another generic lead | Preserved; prevents latency regression |
| Bounded non-blocking branch queues | Generalize per session | Preserved and strengthened |

The only intentional behavior changes are those required by multi-session sharing: branch-scoped lifecycle instead of whole shared-media-pipeline resets, and session-scoped generations instead of a single backend-global handoff fence. Neither change alters HID's validated clock discipline.

## 18. P14 decisions answering the architecture questions

1. **SessionTimeMapper input/output:** input is recovered session-local timing; output is an absolute `PresentationClockTarget`, not a shared Gst running-time/PTS.
2. **Protocol timing authority:** HID keeps cursor/sample/discontinuity discipline; AirPlay keeps protocol/media-clock recovery; WebRTC keeps RTP/RTCP/jitter recovery. NearCast takes over at the recovered-media-to-absolute-target boundary.
3. **Presentation time abstraction:** logical NearCast time is an absolute presentation-clock domain. It is not a fourth source clock and not one shared GstPipeline base-time.
4. **GStreamer topology:** product video and audio are separate GstPipelines with independent base-times and lifecycle epochs. Protocol-owned helper pipelines remain allowed.
5. **Audio/video execution:** `VideoCompositor` lives in the video pipeline; `AudioMixNode` lives in the audio pipeline. They share clock semantics, not base-time.
6. **Dynamic session add/remove:** mutations are serialized per media pipeline; receiver threads enqueue work and never pause both pipelines for one session.
7. **Recovery:** track/session-local first, then video-pipeline or audio-pipeline shared output; only clock/control corruption is presentation-global.
8. **FIFO cutover:** candidate readiness -> absolute cutover clock target -> atomic slot commit -> victim branch teardown -> retention. Each media pipeline independently maps the cutover target through its own base-time.
9. **WebRTC latency:** WebRTC owns network jitter/recovery; NearCast owns post-recovery scheduling. Budgets are not double-counted.
10. **Diagnostics:** compare reconstructed absolute targets/observed presentation, not raw PTS equality across pipelines.
11. **Single-session A/V:** audio and video from the same sender must preserve content A/V relationship in continuous operation; explicit branch recovery may create a new local segment without making the other track its clock master.
12. **Cross-session timing:** no A/V sync is required between unrelated sessions.

These decisions are the P14 baseline for P15. P15 may refine class/API/state-machine boundaries, but it must not silently reintroduce one audio+video GstPipeline, one shared base-time, one process-global session fence, duplicate presentation delay, or whole-pipeline reset for a session-local failure.