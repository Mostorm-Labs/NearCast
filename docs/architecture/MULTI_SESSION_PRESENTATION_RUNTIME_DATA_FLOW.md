# NearCast Multi-Session Presentation Runtime Data Flow

Status: P16 runtime-data-flow authority baseline for NR-M0 / NR0 / NR1
Last updated: 2026-09-14
Consumes:
- `docs/architecture/MULTI_SESSION_PRESENTATION_ARCHITECTURE.md`
- `docs/architecture/MULTI_SESSION_PRESENTATION_MODULE_DESIGN.md`
Repository baseline at P16 entry: `f44b9671643667e02f7d399c3cab380ec537e6d9`
Historical comparison source: legacy roadmap blob `62f8a716cc10da7d1bab9b7791a2c796069a09a0`

## 1. Purpose and P16 boundary

P16 freezes temporal behavior for the ownership already defined by P14/P15. It does not move Axent physical-device ownership into NearCast, does not collapse video/audio into one GstPipeline, and does not select exact Windows/GStreamer element properties or performance thresholds.

P16 defines:

- startup and shutdown ordering;
- Axent multi-device session projection into NearCast logical sessions;
- first-media, mapper-anchor, branch-build and media-ready ordering;
- below-capacity admission;
- capacity-one replacement semantics used as the migration bridge from the historical Phase 2 plan;
- full-capacity FIFO cutover;
- audio-policy participation changes;
- normal stop/cancel/disconnect;
- HID audio/video recovery flows;
- branch failure and shared-pipeline recovery;
- presentation-clock replacement;
- stale-callback rejection;
- backpressure/catch-up;
- persistence/restart behavior;
- the staged implementation path from the current Phase 1 code to the final shared presentation runtime.

Exact ABI/thread primitives, concrete GStreamer properties, D3D11 context sharing, queue sizes, timeouts and performance budgets remain P17/P18 work.

## 2. Reconciliation with the historical NA20 three-phase plan

The historical roadmap correctly separated three ideas:

```text
Phase 1
  hotplug-driven single selected device
  one lease / one decode-render path

Phase 2
  all devices stay connected
  each device may own an independent media session
  only one session is visible
  media-session validity, not hotplug order, decides replacement

Phase 3
  multiple devices decode/render simultaneously
  one product window composes the visible result
```

The product intent remains valid, but the old Phase 3 execution shape needs one correction.

### 2.1 What is retained

The following historical ideas remain part of the target architecture:

- each Axent physical device has independent runtime/session/media ownership;
- each NearCast logical session has independent timing state, queues, generation fences, parser/decoder state and recovery state;
- a later session must become presentation-eligible because of meaningful media readiness, not merely because a USB device arrived;
- one session failure must not reset another;
- multi-session rendering must end in one product-owned presentation surface and one product audio output domain.

### 2.2 What is changed

The historical Phase 3 concept of giving every session a complete product renderer/pipeline/output is not frozen as the target.

Rejected target shape:

```text
Session A -> own complete video GstPipeline -> own sink/output
Session B -> own complete video GstPipeline -> own sink/output
Session C -> own complete video GstPipeline -> own sink/output
                         |
                         +-> later somehow combine outputs into one window
```

Final target shape:

```text
Session A -> own SessionVideoBin --\
Session B -> own SessionVideoBin ----+-> one VideoPresentationPipeline
Session C -> own SessionVideoBin --/      -> compositor -> one VideoOutput

Session A -> own SessionAudioBin --\
Session B -> own SessionAudioBin ----+-> one AudioPresentationPipeline
Session C -> own SessionAudioBin --/      -> mix/output -> one AudioOutput
```

Per-session isolation is preserved at the branch level. Product output ownership is shared by media type.

Reasons:

1. one complete video pipeline/sink per session would require an additional cross-pipeline frame-transfer/composition layer before the final window;
2. one audio sink per session is incompatible with the product requirement for one policy-driven physical output/mix domain;
3. N independent product pipelines would multiply windows, swap chains, output state and recovery surfaces without adding useful session ownership;
4. the valuable isolation properties of the old plan are already available through independent `SessionVideoBin` / `SessionAudioBin`, per-session queues, decoders, timing and scoped generations;
5. the current successful HID rule is still preserved at the correct level: product video and product audio are separate GstPipelines with independent base-times.

### 2.3 Phase 2 is not skipped

The final implementation path must **not** jump from current Phase 1 directly to multi-view output.

Historical Phase 2 is retained as a validation gate, but implemented as a capacity profile of the final architecture:

```text
multiple live ReceiverSessions
multiple independent Axent device sessions
presentationCapacity = 1
one PresentationSlot
same final SessionRegistry / AdmissionPolicy / CutoverCoordinator
```

At capacity one, the only presented session is the FIFO victim when a new media-ready candidate is admitted. This reproduces the useful historical behavior of "latest valid media session can replace the current render owner" without creating a temporary `RenderArbiter` architecture that later has to be deleted.

The same modules then move to capacity 2/4/9/16 without changing ownership.

## 3. Runtime state model

P16 uses these state projections.

### 3.1 ReceiverSession

```text
Opening
  -> Open
  -> MediaStarting
  -> MediaActive
  -> Stopping
  -> Closed

Opening/MediaStarting/MediaActive
  -> Failed
```

Owner: `SessionRegistry` + `ReceiverSession` lifecycle projection.

The lower receiver/provider owns the real protocol/device lifecycle. NearCast only projects it.

### 3.2 Presentation eligibility

```text
NotEligible
  -> Priming
  -> MediaReady
  -> Presented
  -> Withdrawing
  -> NotPresented
```

Owner: branch readiness + `PresentationCutoverCoordinator` + `PresentationSlotManager`.

A video-capable session is not visually eligible merely because its receiver session opened. It must produce a branch-ready video point such as the first safe/decodable keyframe. Audio-only sessions use their relevant media-ready rule.

### 3.3 SessionVideoBin / SessionAudioBin

P15 states remain authoritative:

```text
Detached -> Building -> AttachedBlocked -> Priming -> Ready -> Active
         -> Quiescing -> Detached

Priming/Ready/Active -> Recovering -> Priming/Ready/Active or Failed
```

Owner: relevant media pipeline + graph-control module.

### 3.4 Cutover transaction

```text
Reserved
  -> Preparing
  -> Ready
  -> Armed
  -> Committed
  -> VictimDetaching
  -> Complete

Reserved/Preparing/Ready/Armed
  -> Cancelled / FailedPreCommit
```

Owner: `PresentationCutoverCoordinator`.

The victim remains logically presented until `Committed`.

## 4. Product startup flow

Startup order:

```text
App
  -> start product configuration/control services
  -> start AxentHost / receiver providers
  -> initialize SessionRegistry
  -> initialize PresentationClockDomain
  -> initialize PresentationRuntime control objects
  -> initialize PresentationSlotManager / policies
  -> enter Ready
```

Media pipelines may be lazily materialized by their supervisors when the first relevant branch is prepared. P16 requires `ensureStarted()`-style behavior to be idempotent but does not require pipelines to stay PLAYING while no sessions exist.

Owner transitions:

1. `ReceiverRegistry` starts protocol/provider runtimes.
2. Axent creates/maintains its own physical device contexts.
3. `SessionRegistry` is empty at process start; old session occupants are never restored from disk.
4. `PresentationClockDomain` establishes the current monotonic presentation clock and `presentationClockEpoch`.
5. product video/audio pipelines, when started, bind to the presentation clock but each establishes its own base-time and pipeline epoch.

Failure during one optional provider startup does not authorize corruption of other already-started providers unless product policy declares startup all-or-nothing.

## 5. Axent multi-device discovery and session projection

Axent is already the owner of physical multi-device isolation.

For physical devices A and B:

```text
Axent DeviceContext A                     Axent DeviceContext B
  transport A                               transport B
  session/media tables A                    session/media tables B
  recovery A                                recovery B
        |                                         |
        v                                         v
HidReceiverProvider session adapter A    HidReceiverProvider session adapter B
        |                                         |
        +---------------> SessionRegistry <-------+
```

Temporal flow for one device:

1. Axent reports/reconciles an eligible physical device.
2. `HidReceiverProvider` may acquire or bind the media session allowed by ingress policy.
3. Axent returns its device/session resource identity.
4. provider creates a `ReceiverBinding`.
5. `SessionRegistry` allocates a `SessionKey` / `sessionGeneration` and enters `Opening`.
6. protocol adapter binds callbacks to that generation.
7. receiver/session open confirmation moves the NearCast projection to `Open` / `MediaStarting`.
8. stream lifecycle events create/advance track generations.

No GStreamer graph lock is held during Axent session acquisition. No `SessionRegistry` lock is held while waiting on Axent.

Device A and B follow this flow independently and may overlap in time.

## 6. First media -> timing map -> branch readiness

For a HID video-capable session A:

```text
Axent media callback
  -> HidProtocolMediaAdapter
  -> validate receiver-local fence
  -> parse/assemble meaningful media unit
  -> recovered source/session timing
  -> RecoveredMediaUnit
  -> SessionTimeMapper
  -> PresentationClockTarget
  -> SessionVideoBin ingress
  -> VideoPipelineTimeAdapter
  -> pipeline-local PTS
  -> decode/prime
  -> first safe decoded/composable frame
  -> VideoReady(A)
```

Audio follows the same upper ordering but retains its own sample-count discipline and branch-local segment behavior.

### 6.1 Mapper opening

`SessionTimeMapper` opens on the first timing evidence sufficient for the protocol/session sync domain. It must not wait for another unrelated session.

For HID, the existing device-cursor/session-phase concept remains the reference:

```text
source/session phase
  -> absolute PresentationClockTarget
  -> video pipeline base-time subtraction
  -> audio pipeline base-time subtraction
```

The first arriving video or audio track may establish the shared session phase where the HID timing contract allows it; the later track reads the same session phase relationship rather than creating a competing session clock.

### 6.2 Branch construction

`VideoGraphControl` / `AudioGraphControl` construct branches blocked from visible/audible product output.

A branch may accept bounded priming data while `AttachedBlocked`/`Priming`.

Receiver callback threads never wait for branch construction. If a branch is not ready to accept data, submission returns a bounded status such as `WouldBlock`, `Stopped`, `Stale` or `Rejected` and the session-local flow policy handles it.

### 6.3 MediaReady

Video readiness requires a safe decodable/composable point. For HID this normally means the applicable keyframe/IDR boundary has crossed the local decode path.

Audio readiness means decoded/normalized audio has reached the branch's mixer-ready boundary when audio participation is required.

Muted or policy-excluded audio does not block visual admission.

A video-only session waits only for video. An audio-only session waits only for audio.

## 7. Below-capacity admission flow

When a media-ready candidate arrives and presentation has a free slot:

```text
Candidate media ready
  -> PresentationAdmissionPolicy: Admit
  -> PresentationSlotManager: reserve free slot
  -> PresentationCutoverCoordinator: Reserved
  -> verify required branch readiness
  -> compute current layout
  -> arm absolute cutover target
  -> graph controls stage geometry/audio participation
  -> commit slot binding
  -> increment slotBindingGeneration
  -> branch becomes Active at/for committed binding
  -> assign presentation admission sequence
  -> publish Presented
```

Owner details:

- admission decision: `PresentationAdmissionPolicy`;
- slot identity/generation: `PresentationSlotManager`;
- temporal coordination: `PresentationCutoverCoordinator`;
- geometry: `GridLayoutEngine`;
- video mutation: `VideoGraphControl`;
- audio eligibility/gain: `AudioPresentationRuntime` + `AudioGraphControl`.

The admission sequence used for FIFO victim selection is the sequence of **committed presentation admission**, not USB hotplug order and not mere receiver-session creation order.

## 8. Capacity-one flow: retained historical Phase 2 gate

With:

```text
productPresentationCapacity = 1
```

multiple Axent/ReceiverSessions may be alive, but only one slot exists.

Example:

```text
A presented
B receiver session opens
B starts media
B becomes MediaReady
```

Flow:

1. B does not disturb A while B is merely connected or priming.
2. only when B becomes media-ready does admission evaluate B.
3. the one occupied slot makes A the only possible FIFO victim.
4. cutover transaction prepares B while A remains active.
5. if B fails before commit, transaction cancels and A remains presented.
6. if B reaches `Armed`, the slot binding commits from A to B.
7. only after commit does A enter `VictimDetaching`.
8. default retention then requests disconnect of A's receiver session.

This is the replacement for the old dedicated `RenderArbiter` concept.

Hotplug alone never replaces A. A duplicate lifecycle event or non-decodable media never replaces A.

This capacity-one gate must be proven before multi-view is enabled.

## 9. Full-capacity FIFO replacement

For capacity N where all N slots are occupied:

```text
candidate E media-ready
  -> AdmissionPolicy selects oldest presented victim A
  -> SlotManager reserves A.slot for E using expected slotBindingGeneration
  -> CutoverCoordinator Reserved/Preparing
  -> E branches remain isolated while readiness is confirmed
  -> choose absolute cutover target T
  -> stage E video geometry = A slot geometry
  -> stage audio-policy result for post-commit presented set
  -> Armed
  -> commit slot binding at logical cutover
  -> slotBindingGeneration++
  -> E becomes current occupant
  -> A's late callbacks become stale for slot mutation
  -> E branch activation / visibility follows committed binding
  -> A branches quiesce/detach
  -> retention action executes for A
  -> Complete
```

### 9.1 Pre-commit failure

If E fails, disconnects, loses required media, or cannot finish branch preparation before commit:

```text
Reserved/Preparing/Ready/Armed
  -> FailedPreCommit / Cancelled
  -> release reservation
  -> discard E staged graph state
  -> A remains occupant
```

No victim teardown occurs before logical commit unless the separate hard-ingress exception in section 22 is invoked.

### 9.2 Commit serialization

Branch preparation for independent sessions may proceed concurrently, but slot-binding commits are serialized by presentation control so two candidates cannot both commit against the same expected slot generation.

A transaction whose expected generation no longer matches fails stale and must be re-evaluated rather than force-mutating the slot.

## 10. Two-device simultaneous ingress

Device A and B can produce media concurrently:

```text
Axent A callback -> Adapter A -> Mapper A -> A branch queue
Axent B callback -> Adapter B -> Mapper B -> B branch queue
```

Required temporal independence:

- A callback never waits for B queue capacity;
- B decoder stall never blocks A Axent device lane;
- graph mutation is serialized only at the relevant shared media pipeline, not at receiver ingress;
- A's `sessionSerial/handoffEpoch` advancement invalidates only A receiver-local work;
- A's session/track generation change does not invalidate B;
- A branch recovery does not advance B branch generation;
- shared video/audio pipeline epoch changes only for genuine shared-pipeline recovery.

When both sessions become ready at nearly the same time, product admission order is deterministic through the presentation/admission sequence owner. It must not depend on unordered callback race or map iteration order.

## 11. Same-session A/V timing flow

For one session A with both tracks:

```text
recovered A video time ----\
                            +-> SessionTimeMapper A -> absolute target(s)
recovered A audio time ----/

video target -> VideoPipelineTimeAdapter -> video PTS using video base-time
audio target -> AudioPipelineTimeAdapter -> audio PTS using audio base-time
```

The numeric PTS values may differ.

The same-session content relationship is preserved by recovered sync-domain semantics and session phase mapping, not by forcing raw PTS equality.

Track-local video re-anchor or audio PLL/re-segmentation may correct one branch without making the other branch its clock master.

No A/V relationship is required between Session A audio and Session B video.

## 12. Audio-policy change flow

Audio policy changes do not rebuild receiver sessions.

Flow:

```text
policy/focus/selected-set change
  -> AudioMixPolicy.evaluate(...)
  -> EffectiveAudioSet
  -> AudioPresentationRuntime compares current participation
  -> AudioGraphControl applies gain/mute/input participation
  -> publish effective audio state
```

For `SingleFocus`, at most one session is audible.

A non-audible session may keep its audio branch warm/decoded if the chosen platform realization and resource budget allow it, but its timing/backpressure must not delay the audible session or video presentation.

Changing audibility does not re-anchor unrelated session clocks.

## 13. Normal session leave / sender stop

When the receiver reports terminal session closure:

1. provider validates receiver-local generation.
2. `ReceiverSession` enters `Stopping` and stops accepting new upper-layer media for the retiring generation.
3. `SessionRegistry` publishes closing state without holding its lock across external work.
4. if the session owns a presentation slot, `PresentationSlotManager` invalidates/release-plans its binding and advances the binding generation at commit.
5. `AudioPresentationRuntime` removes the session from the effective audio set.
6. graph controls quiesce/detach only that session's branches.
7. mapper closes the retiring generation.
8. provider/Axent resources are released by the receiver owner.
9. `SessionRegistry` removes the logical session and publishes `Closed`.

If presentation count falls below capacity, `GridLayoutEngine` may recompute geometry for remaining slots according to the frozen adaptive layout rule.

## 14. User stop / cancel / privacy withdrawal

A product stop request must make the retiring session non-presentable before waiting for slow receiver teardown.

Flow:

```text
cast.stopSession / UI stop / product withdrawal
  -> ReceiverSession marks Stopping / intake fence closes
  -> presentation branch is muted/blocked from future committed output
  -> slot/audio participation withdrawal is committed
  -> asynchronous provider stop request
  -> lower callbacks after fence are stale
  -> provider terminal confirmation
  -> final branch/resource detach
  -> SessionRegistry Closed
```

No product/session lock is held while waiting for Axent, UxPlay, GStreamer state change, socket closure or device teardown.

In multi-session product mode, the historical protocol-global `CastSourceCoordinator activeSource` must not remain a competing presentation authority. Capacity-one behavior is expressed by the generic admission/slot/retention flow instead.

During migration, old single-active policy and new multi-session admission must be feature-gated so only one is authoritative at a time.

## 15. Axent device disconnect and reconnect

### 15.1 Physical disconnect

Axent owns physical disconnect detection/recovery.

NearCast flow after provider notification:

```text
Device A offline
  -> receiver-local A fence advances / callbacks stop being current
  -> ReceiverSession A enters Stopping or provider-specific reconnecting projection
  -> presentation contribution A is quiesced if continuity cannot be guaranteed
  -> other devices continue
```

An unrelated Device B context, session and slot are unchanged.

### 15.2 Reconnect

A physical reconnect does not automatically require a new NearCast logical session.

The provider decides:

```text
same logical casting session with lower-level reconnect
    -> keep SessionKey
    -> advance receiver-local fence
    -> re-establish affected track/stream generations

new casting session
    -> close old SessionKey
    -> allocate new sessionGeneration
```

In both cases old callbacks fail their applicable fences.

Path migration or provider re-enumeration that preserves Axent's stable physical identity must not by itself create a new product presentation candidate.

## 16. HID audio source-silence recovery

The existing HID audio discipline remains authoritative.

Flow:

```text
continuous audio
  -> source stops emitting AAC
  -> no fabricated samples are inserted
  -> later AU arrives
  -> classify SourceSilenceResume
  -> end old audio branch segment
  -> discard obsolete queued audio as required
  -> reset branch-local phase debt / PLL observation window
  -> create fresh live audio segment from current valid timing evidence
  -> first AU DISCONT
  -> resume sample-count accumulation and bounded PLL only after continuity returns
```

Owners:

- classification / sample discipline: HID session-local audio timing owner / `HidGstAudioClockDiscipline`;
- mapper relation to the session absolute target: `SessionTimeMapper` compatibility seam;
- audio segment execution and local queue flush: `SessionAudioBin` / `AudioGraphControl`.

Video continues throughout. No video pipeline reset, session-wide clock replacement or unrelated-session change is allowed.

## 17. HID video gap / safe-IDR recovery

Flow:

```text
video discontinuity requiring re-anchor
  -> SessionVideoBin enters Recovering
  -> reject/drop unsafe delta frames for the affected generation
  -> request/wait for safe keyframe according to existing HID behavior
  -> create new video branch-local segment/anchor against current session target
  -> resume decode/present
  -> SessionVideoBin returns Active
```

Audio continues with its existing discipline.

A video recovery callback carrying an old receiver/session/branch generation is discarded before graph mutation.

## 18. Per-session decoder/parser failure

For Session A only:

```text
A parser/decoder error
  -> branch error classified session-local
  -> relevant SessionBin Active/Priming -> Recovering
  -> advance A branch generation
  -> block/quarantine A branch
  -> flush/recreate smallest affected parser/decoder subgraph
  -> reacquire safe media boundary
  -> re-map current absolute targets through unchanged product pipeline base-time
  -> Ready/Active
```

Sessions B/C/D continue.

If local rebuild fails, the branch enters `Failed`. Product policy then decides whether the session remains connected/standby or loses presentation. The branch may not directly set the whole product pipeline to NULL.

## 19. Shared video-pipeline failure

Examples include an unrecoverable shared compositor/output/D3D11 device failure that cannot be isolated to one branch.

Flow:

```text
VideoPipelineSupervisor classifies shared failure
  -> stop accepting old video pipeline execution callbacks
  -> videoPipelineEpoch++
  -> quarantine old VideoPresentationPipeline
  -> rebuild shared video pipeline/output
  -> bind current PresentationClockDomain
  -> new video base-time established
  -> rebuild/re-attach current presented SessionVideoBins
  -> each current target remaps through new video base-time
  -> unblock only generation-current branches
```

AudioPresentationPipeline remains active.

`SessionTimeMapper` instances do not reset merely because video base-time changed.

## 20. Shared audio-pipeline / endpoint failure

Flow mirrors video:

```text
AudioPipelineSupervisor classifies shared audio failure
  -> audioPipelineEpoch++
  -> quarantine old audio execution callbacks
  -> rebuild AudioOutput / shared mix execution as needed
  -> establish new audio pipeline base-time
  -> re-attach current session audio branches
  -> branch-local audio discipline starts the required new execution segment
  -> restore current EffectiveAudioSet
```

Video remains active.

A physical audio endpoint loss is not a reason to replace the common presentation clock unless the presentation-clock authority itself is actually lost.

## 21. Presentation-clock replacement

This is the broadest timing recovery and must be rare.

```text
PresentationClockSupervisor detects/requires clock replacement
  -> freeze admission/cutover commits
  -> presentationClockEpoch++
  -> invalidate old absolute targets
  -> pipelines bind/rebuild against new clock as platform requires
  -> each active SessionTimeMapper starts a new mapping revision/segment
  -> branches resume only with new-epoch targets
  -> re-enable admission/cutover
```

No attempt is made to preserve equal numeric PTS or base-time values across the old and new clock epoch.

Old-epoch callbacks fail closed.

## 22. Hard ingress limit exception

The software ingress hard limit remains 16.

Ordinary presentation replacement should prepare a candidate before victim teardown. At hard ingress saturation, that may be impossible because the newcomer cannot own receiver/session resources yet.

P16 therefore preserves the P14 exception:

```text
ingress full
  -> product ingress policy returns Reject
     OR explicit preemption authorization
  -> if preemption authorized:
       choose policy-approved existing victim
       publish preemption reason
       retire victim receiver session enough to free ingress resource
       then open candidate
       candidate still must become MediaReady before presentation commit
```

This path is observably different from normal prepare-before-detach replacement. It must never masquerade as an atomic cutover.

The exact product policy choosing reject versus preempt is not invented by P16 if not already configured.

## 23. Backpressure and catch-up

Submission is bounded per session/track.

Normal flow:

```text
RecoveredMediaUnit
  -> session branch bounded queue
  -> Submitted
```

Pressure flow:

```text
queue/budget unavailable
  -> WouldBlock / local drop classification
  -> receiver callback returns without waiting for other sessions
  -> session-local pressure metrics advance
  -> if pressure remains within continuous budget: continue
  -> if media is obsolete: drop old media / request safe recovery boundary
  -> propagate discontinuity to next valid media unit
  -> branch-local catch-up/re-anchor
```

Rules:

- one old AU/frame must not be retried indefinitely;
- Device A pressure cannot block Device B Axent lane;
- backpressure counters are observations, not permanent fault latches;
- one session's catch-up does not change another session's mapper phase;
- exact queue age, frame counts and thresholds are P18.

## 24. Stale asynchronous callback flow

Every async event validates the fence scopes it can mutate.

Example A video-present callback:

```text
receiver-local fence current?
  no -> drop
sessionGeneration / trackGeneration current?
  no -> drop
videoPipelineEpoch current?
  no -> drop
if mutating slot/geometry: slotBindingGeneration current?
  no -> drop
otherwise accept
```

Fence failure is terminal for that callback; it must not retry against a newer generation using guessed state.

Stale callback drops are counted by owning layer for diagnostics.

## 25. AirPlay flow through the same runtime

AirPlay protocol-specific recovery remains below the common session adapter.

```text
UxPlay/AirPlay protocol/media timing
  -> AirPlayProtocolMediaAdapter
  -> RecoveredMediaUnit
  -> SessionTimeMapper
  -> PresentationClockTarget
  -> SessionVideoBin / SessionAudioBin
  -> product video/audio pipelines
```

During migration, current UxPlay native window/output may remain an explicit fallback. It must not remain a second product presentation authority once a session is routed into the shared presentation runtime.

A single product session uses either the legacy/fallback output ownership or the new presentation path for a generation, not both.

## 26. WebRTC flow through the same runtime

```text
RTP/RTCP/network arrival
  -> webrtcbin/rtpbin reorder/jitter/clock recovery
  -> recovered WebRTC media time
  -> ProtocolMediaAdapter
  -> SessionTimeMapper
  -> PresentationClockTarget
  -> product session branches
```

WebRTC helper GstPipelines may have independent clocks/base-times below the adapter boundary. Their running time is not product presentation time.

Network jitter-buffer delay and NearCast post-recovery presentation lead are separately observable and cannot both charge the same latency budget.

## 27. Persistence and process restart

Runtime presentation state is ephemeral.

Do not persist and restore as if still current:

- `ReceiverSession` instances;
- `sessionGeneration` occupancy;
- active mapper anchors/segments;
- branch generations;
- pipeline epochs/base-times;
- cutover transactions;
- slot occupants/binding generations;
- active audio participation.

Process restart reconstructs sessions from fresh provider/device events.

Persistent installation identity, stable Endpoint identity and product configuration remain in their existing owning layers. A historical persisted `selectedKey` may remain as management/compatibility data during migration, but it must not become a filter that prevents other eligible Axent devices from creating sessions once multi-session mode is authoritative.

## 28. Product shutdown flow

Controlled process shutdown:

```text
App marks shutting down
  -> stop new admission / cutover creation
  -> SessionRegistry marks sessions stopping
  -> invalidate upper intake generations
  -> AudioPresentationRuntime mutes/withdraws product output
  -> graph controls quiesce/detach session branches
  -> stop product media pipelines
  -> stop receiver providers / AxentHost
  -> drain diagnostics/logging
  -> destroy registries/control objects
```

No callback arriving after its shutdown fence may resurrect a branch, window or session.

## 29. Recommended implementation path

The implementation should remain staged. The target architecture is final, but capacity and ownership migration are introduced incrementally.

### Slice A — current Phase 1 baseline freeze

Keep the current shipped/working baseline as a regression oracle:

```text
Axent multi-device inventory
selected/pending device policy
one SessionLease
one MediaCore
one video/audio render path
```

Do not add more behavior to this policy except bug fixes needed to keep the baseline verifiable.

Exit evidence:

- existing single-device HID timing/latency remains known-good;
- hotplug selection behavior and current tests remain reproducible;
- current source/branch diagnostics provide a reference for later A/B tests.

### Slice B — single-session structural migration to final modules

Still allow only one product HID media session, but move its ownership through the P15/P16 target seams:

```text
AxentHidReceiverProvider
  -> ReceiverSession
  -> ProtocolMediaAdapter
  -> SessionTimeMapper
  -> one SessionVideoBin
  -> one SessionAudioBin
  -> VideoPresentationPipeline
  -> AudioPresentationPipeline
```

Presentation capacity stays 1.

This slice is where existing `GStreamerSplitBackend`, `HidGstSessionClock` and `HidGstAudioClockDiscipline` are adapted rather than rewritten.

No multi-view compositor requirement is needed to claim Slice B success. A single-input physical fast path may be used if the final logical contracts remain intact; exact GStreamer realization is P17/P18.

Exit gate:

- one HID session has no measurable functional A/V regression versus current baseline;
- audio/video still have separate pipeline base-times;
- stop/reconnect/audio-silence/video-IDR recovery preserve current behavior;
- old `EmbeddedAxentSource` selected-device fields no longer directly own final product renderer state.

### Slice C — concurrent Axent sessions with presentation capacity 1

Enable at least two independent Axent media sessions simultaneously.

```text
A session live ----\
                    +-> SessionRegistry -> final admission/cutover path -> one slot
B session live ----/
```

This is the modern equivalent of historical Phase 2.

Exit gate:

- A and B have independent Axent sessions/subscriptions and NearCast generations;
- both can receive/prime media concurrently without blocking each other;
- hotplug does not cause presentation switch;
- only media-ready candidate can replace the current slot occupant;
- pre-commit candidate failure leaves current presentation intact;
- replacing A with B does not require process restart;
- no dedicated temporary `RenderArbiter` becomes a new permanent authority.

### Slice D — two presented sessions

Raise validated presentation capacity to 2 and enable simultaneous branches in the shared product media pipelines.

This is the first point where multi-input `VideoCompositor` behavior is mandatory and multi-input audio execution must be capable of supporting the configured audio policy.

Exit gate:

- A and B render simultaneously in one product surface;
- each has independent decoder/timing/recovery state;
- one branch recovery does not restart the other;
- one audio/video session failure is isolated;
- single-session latency/A/V behavior remains within the baseline gate;
- GPU memory and compositor/mixer cost are measured for P18.

### Slice E — 4 / 9 / 16 and mixed protocols

Scale only after two-view is stable:

```text
2 -> 4 -> 9 -> characterize 16
```

Then route AirPlay and later WebRTC through the same common session/presentation seams.

No ownership redesign should be required as capacity increases.

## 30. Why this path is preferred over implementing old Phase 3 literally

The staged path retains the risk reduction of the old roadmap while avoiding throwaway architecture:

```text
old Phase 1
    -> keep as regression oracle

old Phase 2
    -> keep as capacity=1 multi-session validation

old Phase 3 idea of independent session resources
    -> keep at SessionBin / mapper / decoder / queue level

old Phase 3 idea of one complete renderer/pipeline/output per session
    -> replace with shared product pipelines per media type
```

The most important consequence is that enabling a second visible session becomes a capacity/configuration and graph-population change, not a second architecture migration.

## 31. P16 frozen decisions

1. Historical Phase 2 is retained as a required capacity-one multi-session validation gate; it is not skipped.
2. A dedicated long-lived `RenderArbiter` is unnecessary; final `PresentationAdmissionPolicy` + `PresentationSlotManager` + `PresentationCutoverCoordinator` express capacity-one and multi-view behavior.
3. Axent continues to own physical device runtime/session/media isolation.
4. NearCast `ReceiverSession` is created from receiver session reality, not from USB hotplug alone.
5. Presentation eligibility is media-driven; a video session must reach a safe composable media point before presentation commit.
6. Per-session queues, parsers/decoders, timing discipline, generations and recovery remain independent.
7. Complete product renderer/pipeline/output ownership is **not** duplicated per session.
8. All presented video sessions converge in one product `VideoPresentationPipeline`; all product audio sessions converge in one `AudioPresentationPipeline`.
9. Video and audio product pipelines remain separate, with independent base-times and pipeline epochs.
10. Same-session A/V relationship is preserved through recovered session timing and absolute presentation targets, not raw PTS equality.
11. Full-capacity replacement keeps the victim active until candidate commit; candidate pre-commit failure leaves the victim intact.
12. Slot-binding commits are generation-fenced and serialized; branch preparation may proceed concurrently.
13. Normal session stop first closes upper intake/presentation authority, then waits asynchronously for receiver teardown.
14. HID audio-silence and video-IDR recovery remain branch-local and do not reset unrelated sessions or the other media pipeline.
15. Session-local decoder failure rebuilds the smallest branch; shared pipeline reset is reserved for genuine shared failure.
16. A video-pipeline rebuild does not reset audio; an audio-pipeline rebuild does not reset video.
17. Presentation-clock replacement is the only timing event broad enough to invalidate absolute targets across both product pipelines.
18. Backpressure is per session/track and cannot block another Axent device lane.
19. Runtime sessions, mapper anchors, pipeline base-times, cutovers and slot occupancy are not persisted across process restart.
20. Implementation proceeds through single-session structural migration -> multi-session/capacity-one -> two-view -> scale, rather than jumping directly from current Phase 1 to a 16-view renderer.

## 32. Handoff to P17

P16 is complete when every important happy/error/retry/recovery/cancel/backpressure transition has an explicit owner and no flow requires a second hidden presentation authority.

P17 should next freeze the Windows/platform realization of these flows, including:

- concrete C++ ABI/seams between receiver adapters, mapper, graph-control and media branches;
- GStreamer bin/pad/state-transition realization;
- shared `GstSystemClock` binding with independent video/audio base-times;
- whether the single-input video/audio path physically keeps or bypasses compositor/mixer elements;
- D3D11 device/context sharing and memory-type contracts;
- thread/main-context ownership for graph mutation;
- `appsrc` push ownership and callback threading;
- dynamic request-pad attach/detach behavior;
- inactive-pad/live-aggregator behavior;
- window/surface lifecycle;
- exact fallback boundaries for current HID and AirPlay paths.

P17 must preserve P16 temporal semantics and may not reintroduce one complete product output stack per session.