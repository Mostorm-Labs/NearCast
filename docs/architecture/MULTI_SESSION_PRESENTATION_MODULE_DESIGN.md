# NearCast Multi-Session Presentation Module Design

Status: P15 module-design authority baseline for NR-M0 / NR0 / NR1
Last updated: 2026-09-14
Consumes: `docs/architecture/MULTI_SESSION_PRESENTATION_ARCHITECTURE.md`
Repository baseline at P15 entry: `6461fc12ac1230630b1f898f92bb3b4172a223f3`

## 1. Purpose and stage boundary

This document refines the P14 system architecture into stable module ownership, interfaces, state boundaries, and invariants. It does not redefine the frozen product behavior from P14.

P15 freezes:

- the Axent-to-NearCast ownership seam for multi-device HID;
- product session identity and presentation identity;
- receiver/media adapter contracts;
- presentation-clock and per-pipeline time-adapter contracts;
- video/audio presentation-pipeline module boundaries;
- per-session branch ownership;
- graph-control ownership;
- presentation admission, slot, cutover, retention, and audio-policy module contracts;
- scoped generation/fence composition;
- module-level recovery authority and backpressure ownership.

P15 deliberately leaves these for downstream stages:

- exact temporal ordering, retries, deadlines, and cancel paths: P16;
- Windows/GStreamer ABI, element/property, D3D11 context, and thread/platform realization details: P17;
- queue sizes, performance targets, 1/2/4/9/16-session cost budgets, compositor/mixer tuning, and optimization choices: P18;
- implementation package decomposition and source mutation: later implementation planning.

## 2. Binding clarification: Axent already owns physical multi-device isolation

The NearCast Axent dependency already defines multi-device isolation below the product layer. At the pinned Axent revision used by the P15-entry NearCast branch, each physical AXTP device has a private context with its own runtime client, transport, session pump, recovery worker, media stream table, video-parameter state, diagnostics, and Endpoint/provider binding. Different physical devices may execute concurrently.

Therefore P15 freezes this ownership rule:

> Axent owns physical-device runtime isolation. NearCast must not duplicate Axent's per-device transport, session pump, media stream table, recovery worker, or provider/Endpoint binding merely to support multi-session presentation.

NearCast owns the layer above it:

> NearCast projects independently owned receiver/device sessions into protocol-neutral product sessions, maps their recovered media timing into presentation-clock targets, and aggregates their media into shared product video/audio presentation pipelines.

The intended HID ownership shape is:

```text
Axent physical DeviceContext A               Axent physical DeviceContext B
  own runtime client                           own runtime client
  own transport                                own transport
  own Axent session/media tables               own Axent session/media tables
  own Axent recovery                            own Axent recovery
           |                                             |
           v                                             v
HidProtocolMediaAdapter A                    HidProtocolMediaAdapter B
           |                                             |
           v                                             v
ReceiverSession A                            ReceiverSession B
           |                                             |
           v                                             v
SessionTimeMapper A                          SessionTimeMapper B
           \                                             /
            \                                           /
             +----------- PresentationRuntime ---------+
                           |                    |
                           v                    v
                VideoPresentationPipeline  AudioPresentationPipeline
```

The current `EmbeddedAxentSource` still contains singular selected-device fields such as one `SessionLease`, one `MediaCore`, and one media subscription. Those fields are current implementation/migration reality, not target P15 ownership. P15 does not freeze that single-selected-device shape.

### 2.1 Clarification of the P14 fence wording

The current HID `sessionSerial + handoffEpoch` contract remains valid inside a device/session-local HID runtime. It does **not** need to be removed merely because NearCast now presents multiple devices.

The prohibited shape is only a process-global or presentation-global fence where advancing Device A invalidates Device B/C/D.

P15 therefore defines **composed fences**, not replacement fences:

```text
receiver/device-local fence
        +
NearCast logical session/track fence
        +
media-pipeline execution fence
        +
presentation-slot binding fence
```

For HID, the receiver-local component may continue to contain:

```text
sessionSerial
handoffEpoch
stream key / stream generation
```

NearCast adds only the scopes required above that boundary.

## 3. Module map

```text
ReceiverRegistry
  |
  +-- HidReceiverProvider ---------> AxentHost / Axent device contexts
  +-- AirPlayReceiverProvider -----> AirPlay/UxPlay runtime(s)
  `-- WebCastReceiverProvider -----> WebRTC runtime(s)

SessionRegistry
  `-- ReceiverSession[sessionId, sessionGeneration]
       |
       +-- ProtocolMediaAdapter
       |    `-- emits RecoveredMediaUnit
       |
       `-- SessionTimeMapper
            `-- emits PresentationClockTarget

PresentationRuntime
  |
  +-- PresentationClockDomain
  |
  +-- PresentationAdmissionPolicy
  +-- PresentationSlotManager
  +-- GridLayoutEngine
  +-- PresentationCutoverCoordinator
  +-- SessionRetentionPolicy
  |
  +-- VideoPresentationPipeline
  |    +-- VideoPipelineTimeAdapter
  |    +-- VideoGraphControl
  |    +-- SessionVideoBin[session]
  |    +-- VideoCompositor
  |    +-- VideoOutput
  |    `-- VideoPipelineSupervisor
  |
  `-- AudioPresentationPipeline
       +-- AudioPipelineTimeAdapter
       +-- AudioGraphControl
       +-- SessionAudioBin[session]
       +-- AudioMixNode
       +-- AudioOutput
       `-- AudioPipelineSupervisor

AudioPresentationRuntime
  +-- AudioMixPolicy
  +-- AudioInputRegistry
  `-- AudioGainController
```

`PresentationClockSupervisor` is separate from both pipeline supervisors and is invoked only when the common presentation-clock authority itself is lost or replaced.

## 4. ReceiverRegistry

### Owns

- registration and lookup of receiver-family providers;
- provider capability advertisement;
- provider start/stop as a receiver family;
- conversion from provider-local discovered sessions into `ReceiverSession` creation requests.

### Does not own

- physical Axent device internals;
- product presentation slots;
- GStreamer graph state;
- session-to-presentation time mapping;
- FIFO victim selection.

### Conceptual contract

```text
ReceiverRegistry.registerProvider(protocol, provider)
ReceiverRegistry.startProviders()
ReceiverRegistry.stopProviders()
ReceiverRegistry.onReceiverSessionOpened(binding)
ReceiverRegistry.onReceiverSessionClosed(binding, reason)
```

A provider may expose many simultaneous sessions. `ReceiverRegistry` must never assume one active session per protocol.

## 5. ReceiverSession and SessionRegistry

### 5.1 ReceiverSession

`ReceiverSession` is the NearCast product-level facade for one logical casting session. It is not a duplicate physical-device context.

Conceptual identity:

```text
SessionKey {
    sessionId
    sessionGeneration
}
```

Conceptual receiver binding:

```text
ReceiverBinding {
    protocol
    providerInstanceId
    receiverLocalSessionId
    receiverGeneration
    optional stableEndpointId
    optional deviceId
}
```

The generic NearCast contract treats provider-local identifiers as opaque. Axent types do not leak into generic presentation modules.

### Owns

- NearCast logical `SessionKey`;
- receiver/protocol binding reference;
- media capabilities advertised to product policy;
- one `ProtocolMediaAdapter`;
- one `SessionTimeMapper` for the active logical generation;
- product-visible lifecycle projection and diagnostics aggregation.

### Does not own

- Axent transport/runtime client/session pump/media stream table;
- AirPlay/WebRTC network runtime internals;
- presentation slot identity;
- compositor/mixer pads;
- GstPipeline base-time.

A receiver reconnect does not automatically imply a new `sessionGeneration`. The protocol/provider adapter decides whether the reconnect continues the same logical product session or represents a new casting session. Device-local reconnect fencing remains below this boundary.

### 5.2 SessionRegistry

`SessionRegistry` is an indexed catalog of active NearCast logical sessions.

It owns:

- `SessionKey -> ReceiverSession` lookup;
- ingress-count enforcement at the product boundary;
- monotonically advancing `sessionGeneration` when a logical session identity is reused;
- publication of session-added/session-closed events to product policy.

It does not own receiver transports, media queues, presentation slots, or Gst objects.

Registry locks must protect only registry state. No Axent call, receiver teardown, Gst state transition, or blocking wait may execute while a registry lock is held.

## 6. ProtocolMediaAdapter

`ProtocolMediaAdapter` is one logical-session adapter between protocol/runtime-specific media recovery and NearCast's protocol-neutral presentation contract.

### Owns

- protocol-specific media-unit conversion;
- protocol-specific source-time extraction;
- protocol-local continuity/discontinuity interpretation not already owned by the underlying receiver runtime;
- binding receiver-local callbacks to the active `SessionKey`;
- emission of `RecoveredMediaUnit`;
- protocol-local opaque fence validation before publishing media upward.

### Does not own

- presentation slot selection;
- product audio policy;
- shared GstPipeline mutation;
- cross-session clocks;
- a second copy of Axent's physical device runtime.

### 6.1 HID specialization

`HidProtocolMediaAdapter` binds to exactly one active Axent device/session resource set at a time. Axent may host many such device contexts concurrently.

The adapter may reuse current HID implementation components such as:

- `AxentMediaBridge`;
- existing stream lifecycle descriptors;
- current H.264/H.265/AAC encoded ingress shape;
- `HidGstSessionClock` semantics;
- `HidGstAudioClockDiscipline` semantics;
- current device/session-local `sessionSerial + handoffEpoch` fences.

It must not recreate Axent's transport or session pump.

### 6.2 AirPlay and WebRTC specialization

AirPlay and WebRTC adapters follow the same upper contract while retaining their protocol timing machinery below it. A WebRTC adapter may own a helper `webrtcbin`/`rtpbin` graph below the NearCast presentation boundary.

## 7. RecoveredMediaUnit

P15 freezes a common media envelope. Exact C++ spelling may vary, but all implementations must preserve these semantics.

```text
RecoveredMediaUnit {
    SessionKey session
    TrackKey track
    SyncDomainId syncDomainId

    MediaKind kind              # video / audio
    MediaFormat format          # codec/caps/decoded representation
    MediaPayloadRef payload

    RecoveredMediaTime time

    flags:
      keyFrame
      config
      discontinuity
      endOfFrame

    ReceiverFenceEvidence receiverFence
}
```

```text
TrackKey {
    trackId
    trackGeneration
    streamGeneration
}
```

`ReceiverFenceEvidence` is opaque to generic presentation code. It proves that the protocol adapter validated the media unit against its own lower-level lifecycle. For HID it may correspond to `sessionSerial + handoffEpoch + stream key/generation`; another protocol may use a different representation.

The payload may be encoded or decoded. The timing contract does not require pre-decoding.

## 8. PresentationClockDomain

`PresentationClockDomain` owns the common absolute presentation-clock abstraction.

Conceptual snapshot:

```text
PresentationClockSnapshot {
    presentationClockEpoch
    nowClockTimeNs
}
```

### Owns

- current clock object/reference;
- `presentationClockEpoch`;
- monotonic `now()` access;
- clock-replacement publication.

### Does not own

- source clock recovery;
- session phase mapping;
- GstPipeline base-time;
- video/audio pipeline lifecycle;
- playout-delay policy by itself.

On Windows the preferred clock remains `GstSystemClock`. Both product media pipelines may use it, while retaining independent base-times.

A restart of only video or only audio does not increment `presentationClockEpoch`.

## 9. SessionTimeMapper

A `SessionTimeMapper` instance belongs to one `SessionKey` generation.

### Input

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

### Output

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

### Conceptual operations

```text
open(sessionKey, clockSnapshot, mappingPolicy)
map(recoveredMediaTime, clockSnapshot) -> MapResult
reanchor(track, recoveryObservation, clockSnapshot) -> MapResult
close(sessionGeneration)
```

`MapResult` must distinguish at least:

```text
Mapped
Stale
NeedsNewSegment
Rejected
```

### Invariants

1. The mapper never reads either GstPipeline's base-time.
2. It never reorders RTP packets or implements WebRTC jitter buffering.
3. It never decodes media.
4. It never uses one unrelated session as the clock/phase master of another.
5. Tracks in one meaningful recovered sync domain preserve their content A/V relationship during continuous operation.
6. Track-local recovery remains legal and does not make audio depend on video or video depend on audio.
7. HID's existing configured playout lead is not duplicated by a second generic NearCast delay.
8. A stale `sessionGeneration` or `trackGeneration` fails closed.
9. Discontinuity/re-anchor creates a new mapper/track segment where required instead of inventing fake continuity.

For HID, this module generalizes the existing absolute-target behavior rather than replacing the validated timing algorithm.

## 10. PipelineTimeAdapter

Each product media pipeline owns one pipeline-local time adapter.

Conceptual pipeline snapshot:

```text
PipelineTimeSnapshot {
    mediaKind
    pipelineEpoch
    pipelineBaseTimeNs
    activeSegmentRevision
}
```

Conceptual output:

```text
PipelineTimestamp {
    pipelineEpoch
    ptsNs
    dtsNs
    durationNs
    segmentRevision
    discontinuity
}
```

Conceptual mapping:

```text
map(PresentationClockTarget target,
    PipelineTimeSnapshot pipeline) -> PipelineTimestamp
```

The default TIME-segment relation is derived from:

```text
pipeline running-time target
    = target.targetClockTimeNs - pipeline.pipelineBaseTimeNs
```

The raw PTS may additionally reflect active segment transformation.

### Invariants

- video and audio adapters never assume equal base-times;
- equal absolute target does not require equal numeric PTS;
- a pipeline restart invalidates old `pipelineEpoch` mappings but not the other media pipeline;
- no protocol adapter receives a Gst base-time as part of its public contract.

## 11. VideoPresentationPipeline

`VideoPresentationPipeline` owns the shared product video execution graph.

### Owns

- one video `GstPipeline` on the preferred Windows implementation;
- current video base-time and `videoPipelineEpoch`;
- `VideoPipelineTimeAdapter`;
- `VideoGraphControl`;
- `SessionVideoBin` collection indexed by `SessionKey`;
- `VideoCompositor` and request-pad ownership;
- `VideoOutput`;
- shared-video diagnostics;
- `VideoPipelineSupervisor`.

### Does not own

- Axent device sessions;
- FIFO victim choice;
- layout algorithm;
- session source-time recovery;
- audio pipeline state.

Conceptual operations:

```text
start(clockDomain)
stop()
prepareSessionVideo(sessionKey, mediaDescriptor)
setSessionVideoGeometry(sessionKey, slotBinding, rect)
setSessionVideoBlocked(sessionKey, blocked)
removeSessionVideo(sessionKey, expectedGeneration)
rebuildSessionVideo(sessionKey, reason)
videoPipelineSnapshot()
```

All graph mutations are delegated to `VideoGraphControl`.

## 12. SessionVideoBin

One `SessionVideoBin` represents one presented session's video execution branch inside the shared video product pipeline.

Target contents may include:

```text
appsrc/ingress
  -> bounded queue
  -> parser
  -> D3D11 decoder
  -> conversion/caps if needed
  -> branch valve/blocking point
  -> compositor request pad
```

Its lifecycle is independent from the Axent physical device lifecycle.

P15 freezes these legal module states:

```text
Detached
  -> Building
  -> AttachedBlocked
  -> Priming
  -> Ready
  -> Active
  -> Quiescing
  -> Detached
```

Local recovery may transition:

```text
Priming/Ready/Active
  -> Recovering
  -> Priming / Ready / Active
  -> Failed
```

### Owns

- one session's video Gst elements and request-pad attachment metadata;
- local queue state;
- local decoder/parser state;
- current branch generation;
- media-ready observation;
- branch-local flush/rebuild.

### Does not own

- session admission;
- slot identity;
- whole video pipeline restart authority;
- audio recovery;
- Axent device teardown.

The current HID safe-IDR re-anchor remains a valid branch-local recovery behavior.

## 13. AudioPresentationPipeline

`AudioPresentationPipeline` owns the shared product audio execution graph.

### Owns

- one audio `GstPipeline` on the preferred Windows implementation;
- current audio base-time and `audioPipelineEpoch`;
- `AudioPipelineTimeAdapter`;
- `AudioGraphControl`;
- `SessionAudioBin` collection;
- physical `AudioOutput` lifecycle;
- logical/physical `AudioMixNode` execution;
- shared-audio diagnostics;
- `AudioPipelineSupervisor`.

It uses the same presentation-clock semantics as video while keeping its own base-time and lifecycle.

The physical audio sink must not become the source/session clock master. The current HID `provide-clock=false` and resample-slave principle remains compatible.

## 14. SessionAudioBin

One `SessionAudioBin` represents one session's audio execution branch.

Target contents may include:

```text
appsrc/ingress
  -> bounded queue
  -> parser / decoder
  -> audioconvert
  -> audioresample
  -> normalized PCM
  -> per-input gain/mute
  -> AudioMixNode input
```

Legal execution states mirror the video branch:

```text
Detached -> Building -> AttachedBlocked -> Priming -> Ready -> Active
         -> Quiescing -> Detached

Active/Priming/Ready -> Recovering -> Priming/Ready/Active or Failed
```

Audio product participation is **not** encoded into this Gst lifecycle state. It is separate policy state:

```text
AudioParticipationState =
    Excluded
  | Muted
  | Audible
```

### Owns

- one session's decode/normalize execution branch;
- local queue state;
- current audio branch generation;
- branch-local segment/discontinuity execution;
- HID audio discipline state where the HID implementation places it at this seam;
- mixer input attachment metadata.

### Does not own

- which session should be audible;
- product focus;
- whole audio-pipeline restart authority;
- video recovery.

`HidGstAudioClockDiscipline`, source-silence rephase, sequence-loss/cursor-jump classification, and sample-count PLL remain session-local behavior and may survive behind this module contract.

## 15. AudioPresentationRuntime

`AudioPresentationRuntime` is the product-policy owner above `SessionAudioBin`.

### Owns

- current `AudioPolicy`;
- focused session where applicable;
- effective audible set;
- per-session requested gain/mute;
- master gain;
- platform capability conflict detection;
- publication of audio participation commands to the audio pipeline.

### AudioMixPolicy

Pure policy function:

```text
evaluate(policy, presentedSet, focus, selectedSet, platformCapability)
    -> EffectiveAudioSet
```

It owns no Gst objects and does not inspect protocol type.

### AudioInputRegistry

Maps logical `SessionKey` to available normalized audio inputs and current readiness. It does not own receiver sessions.

### AudioGainController

Converts product gain/mute semantics into effective per-input/master gain commands. It does not decide eligibility.

`SingleFocus` remains the default and activates at most one audible session. A later multi-input policy must not require redesigning the module boundaries.

## 16. Graph-control modules

There are two independent serialized graph mutation authorities:

```text
VideoGraphControl
AudioGraphControl
```

Each owns a command queue and executes all add/remove/link/unlink/request-pad/state-change operations for its own product GstPipeline.

Conceptual commands include:

```text
AttachSessionBranch
BlockSessionBranch
UnblockSessionBranch
ApplySlotGeometry          # video only
ApplyAudioParticipation    # audio only
FlushSessionBranch
RebuildSessionBranch
DetachSessionBranch
RebuildSharedOutput
```

### Invariants

1. Receiver/Axent callbacks never directly mutate shared Gst graphs.
2. A graph command always carries the applicable session/track/pipeline/binding fence.
3. A stale command is discarded before mutation.
4. A graph worker does not call back synchronously into Axent while holding a graph lock.
5. Video graph control never takes ownership of audio lifecycle and vice versa.
6. Product/session locks are not held while waiting for a Gst state transition.

## 17. Scoped fence model

P15 freezes four independent fence layers.

### 17.1 Receiver-local fence

Owned by the protocol/provider implementation.

HID may use:

```text
sessionSerial
handoffEpoch
streamId / streamGeneration
```

Axent already isolates physical devices, so Device A's receiver-local fence belongs only to Device A's active session path.

### 17.2 NearCast logical-session fence

```text
sessionGeneration
trackGeneration
streamGeneration
```

Owned by `ReceiverSession` / adapter-facing product media state.

### 17.3 Pipeline-execution fence

```text
videoPipelineEpoch
or
audioPipelineEpoch
```

Owned by the relevant product media pipeline.

A video-pipeline rebuild invalidates old video callbacks without invalidating audio.

### 17.4 Presentation-binding fence

```text
slotId
slotBindingGeneration
```

Owned by `PresentationSlotManager`.

### 17.5 Acceptance rule

Any asynchronous event that can mutate presentation state must validate all fence layers applicable to that event.

Conceptually:

```text
accept(event) only if:
    receiverLocalFence is current        # where protocol-owned
    AND session/track generation current
    AND relevant pipelineEpoch current   # where execution-owned
    AND slotBindingGeneration current    # where slot mutation is involved
```

Replacing Session A advances only A's relevant product/binding generations. Session B/C/D remain valid.

A receiver-local HID handoff may advance A's `sessionSerial/handoffEpoch` without changing any unrelated session.

## 18. PresentationAdmissionPolicy

Pure product policy. It owns:

- admit/reject decision;
- FIFO victim selection when presentation capacity is full;
- admission sequence ordering.

It does not own:

- slot mutation;
- receiver disconnect;
- Gst branch mutation;
- layout geometry.

Conceptual result:

```text
AdmissionDecision {
    admitted
    candidateSession
    optional victimSession
    reason
}
```

## 19. PresentationSlotManager

Owns stable product presentation slots.

Conceptual slot record:

```text
PresentationSlot {
    slotId
    slotBindingGeneration
    optional SessionKey occupant
    admissionSequence
}
```

Conceptual operations:

```text
reserveFreeSlot(candidate)
reserveReplacement(candidate, victim)
commitBinding(transactionToken)
cancelReservation(transactionToken)
releaseSlot(sessionKey)
lookup(sessionKey / slotId)
```

A replacement commit increments only the victim slot's `slotBindingGeneration`.

`PresentationSlotManager` does not call Axent, GStreamer, or receiver teardown directly.

## 20. GridLayoutEngine

Pure deterministic geometry function.

```text
layout(activeSlotCount, surfaceExtent) -> SlotGeometry[]
```

It implements the frozen centered-incomplete-final-row rule and has no protocol/session/media knowledge.

At full capacity, FIFO replacement does not ask the layout engine to reorder unaffected slots.

## 21. PresentationCutoverCoordinator

`PresentationCutoverCoordinator` coordinates one candidate and at most one victim across independently controlled video/audio pipelines and the slot manager.

It owns a transaction object, not the receiver or Gst branches themselves.

P15 transaction states:

```text
Reserved
  -> Preparing
  -> Ready
  -> Armed
  -> Committed
  -> VictimDetaching
  -> Complete

Reserved/Preparing/Ready/Armed
  -> Cancelled
  -> FailedPreCommit
```

Conceptual transaction identity:

```text
CutoverToken {
    transactionId
    candidateSession
    optional victimSession
    slotId
    expectedSlotBindingGeneration
    absoluteCutoverClockTargetNs
}
```

### Owns

- collecting readiness from required candidate branches;
- selecting/holding the absolute cutover clock target after admission/slot reservation;
- requesting the slot-binding commit;
- publishing committed binding to video/audio execution modules;
- authorizing victim presentation-branch detach only after logical commit.

### Does not own

- FIFO victim policy;
- Axent session destruction;
- Gst graph mutation;
- audio eligibility policy.

The exact temporal ordering and retry/rollback details are P16 work.

## 22. SessionRetentionPolicy

Pure policy deciding what happens to a session after it loses presentation ownership.

```text
RetentionAction =
    Disconnect
  | KeepStandby
  | RejectNew          # where product configuration explicitly supports it
```

Default remains `Disconnect` for a displaced session.

Execution of a disconnect is delegated to the `ReceiverSession` / provider boundary. `SessionRetentionPolicy` never calls Axent directly.

## 23. Pipeline supervisors and failure authority

### VideoPipelineSupervisor

May authorize:

- rebuild of a failed `SessionVideoBin`;
- recreation of shared video output/compositor components;
- full `VideoPresentationPipeline` rebuild when the failure is genuinely pipeline-shared.

It may not reset audio merely because video failed.

### AudioPipelineSupervisor

May authorize:

- rebuild of a failed `SessionAudioBin`;
- recreation of `AudioOutput` / shared mixing execution;
- full `AudioPresentationPipeline` rebuild when failure is genuinely audio-pipeline shared.

It may not reset video merely because audio failed.

### PresentationClockSupervisor

May replace/recreate the common presentation clock and advance `presentationClockEpoch` only when the clock authority itself is invalid, replaced, or the whole product media runtime is intentionally restarted.

A device-local Axent error, HID decoder error, WebRTC jitter episode, or single-session discontinuity cannot directly invoke this global recovery.

## 24. Backpressure contract

Backpressure is session/track scoped.

Each `SessionVideoBin` and `SessionAudioBin` has an independently bounded ingress/feeder queue. Conceptual submit result remains compatible with current NearCast semantics:

```text
Submitted
WouldBlock
Stopped
Stale
Rejected
```

### Invariants

- Device A `WouldBlock` cannot block Device B's Axent callback lane or NearCast ingress.
- No protocol callback waits for another session's decoder, queue, or Gst graph mutation.
- A cumulative old backpressure counter does not permanently classify a session as unhealthy.
- Recovery based on queue age/phase debt remains local to that session/track.
- Dropping/catch-up behavior must propagate a discontinuity/recovery boundary rather than silently corrupt timing.

Exact queue budgets and drop thresholds are P18 authority.

## 25. HID migration seam

P15 intentionally preserves the valuable current HID machinery while changing only ownership that is genuinely single-selected-session specific.

### Preserve

- Axent per-device private runtime/session/media ownership;
- `AxentMediaBridge`-style media conversion;
- encoded H.264/H.265 and AAC ingress capability;
- device cursor as session A/V phase evidence;
- `HidGstSessionClock` absolute-target principle;
- separate video/audio pipeline base-times;
- `HidGstAudioClockDiscipline`;
- audio sample-count PLL;
- source-silence branch-local rephase;
- safe video-only IDR re-anchor;
- nonblocking/bounded queues;
- device/session-local `sessionSerial + handoffEpoch` stale-callback fences.

### Refactor at the NearCast integration seam

The current one-selected-device `EmbeddedAxentSource` shape should evolve toward a provider/session collection such as:

```text
AxentHidReceiverProvider
  `-- AxentHidSessionAdapter[device/session A]
  `-- AxentHidSessionAdapter[device/session B]
  `-- AxentHidSessionAdapter[device/session C]
```

The names are conceptual; the frozen requirement is the ownership split, not the exact class spelling.

Each adapter references Axent-owned device/session resources and owns only NearCast-specific projection/adaptation state.

Current `MediaCore` responsibilities must be split by ownership during migration:

- device/stream parsing, recovered timing, continuity classification, and session-local ingress state may remain per logical HID session;
- final product video/audio sink ownership moves into the shared presentation pipelines;
- product slot/layout/audio-policy state must not live in per-device MediaCore instances.

### Do not duplicate Axent

NearCast must not build another structure whose purpose is to own, for each HID device:

```text
runtime client
transport
session pump
Axent media stream table
Axent recovery worker
Endpoint/provider binding
```

Those already belong to Axent.

## 26. AirPlay/WebRTC adaptation constraints

AirPlay and WebRTC need not mimic Axent's physical-device implementation. They only need to satisfy the same upper session/adapter contract.

Each protocol provider may internally choose one runtime per session or multiplexed runtime as appropriate, but it must expose independent `ReceiverSession` instances and cannot make one session's failure or latency state the implicit authority for others.

WebRTC-specific jitter/reorder/RTCP clock recovery stays below `ProtocolMediaAdapter`. The adapter publishes recovered media only after that protocol timing work is meaningful.

Protocol helper GstPipelines are allowed below the adapter boundary and own their own base-times. They are not product `VideoPresentationPipeline` or `AudioPresentationPipeline` instances.

## 27. Threading and lock ownership

P15 freezes these concurrency rules:

1. Axent owns its device/session/control concurrency below the adapter boundary.
2. Different physical Axent devices remain independently schedulable.
3. Protocol callbacks perform bounded conversion/enqueue work only; they do not mutate shared product Gst graphs.
4. `SessionRegistry` locks cover only registry state.
5. `PresentationSlotManager` locks cover only slot/reservation state.
6. `VideoGraphControl` is the sole shared-video graph mutation context.
7. `AudioGraphControl` is the sole shared-audio graph mutation context.
8. `PresentationCutoverCoordinator` coordinates by asynchronous commands/events; it does not hold Axent/provider locks while waiting for Gst work.
9. No AirPlay->HID, HID->AirPlay, FIFO replacement, or session teardown path waits for a blocking media state transition while holding a shared media-distribution/provider lock.
10. Diagnostics snapshots must not take a lock that can back-pressure receiver ingress.

## 28. Diagnostics ownership

Diagnostics are layered rather than flattened into one global status object.

### Receiver/provider layer

- protocol and receiver binding identity;
- Axent Endpoint/device identity where applicable;
- receiver-local session/fence state;
- transport/jitter/reorder/reconnect diagnostics.

### Session layer

- `sessionId/sessionGeneration`;
- track/stream generations;
- recovered media timing;
- mapper segment/revision;
- absolute target clock time.

### Video execution

- `videoPipelineEpoch`;
- current video base-time;
- session video branch generation/state;
- pipeline-local PTS;
- decoder/compositor queues;
- D3D11 memory/adapter state;
- decode/present/drop counters.

### Audio execution

- `audioPipelineEpoch`;
- current audio base-time;
- session audio branch/segment state;
- sample discipline / PLL metrics;
- audio gap/recovery action;
- mixer participation/gain;
- sink render/drop/latency metrics.

### Presentation layer

- slot identity / binding generation;
- admission sequence;
- cutover transaction state;
- current audio policy/effective audible set.

Cross-pipeline A/V diagnostics compare reconstructed absolute presentation targets and observed output behavior, never raw audio PTS equality against raw video PTS.

## 29. P15 frozen decisions

1. **Axent remains physical multi-device owner.** NearCast does not duplicate per-device transport/session-pump/media-table/recovery ownership.
2. **Current HID `sessionSerial + handoffEpoch` may remain device/session-local.** They are not replaced simply because the product supports multiple devices.
3. **NearCast adds presentation-scoped generations on top of receiver-local fences.** Local and product fences compose.
4. **`ReceiverSession` is a product facade, not a physical device runtime.** Generic modules do not expose Axent types.
5. **One protocol adapter exists per logical session generation.** It publishes `RecoveredMediaUnit` after lower-level timing/recovery authority has done its work.
6. **`SessionTimeMapper` outputs absolute `PresentationClockTarget`.** It owns no Gst base-time.
7. **Each product media pipeline owns a `PipelineTimeAdapter`.** Video/audio independently convert absolute target to their own running-time/PTS.
8. **Product video/audio remain separate GstPipelines.** They may share `GstSystemClock` but never assume equal base-time or PTS.
9. **Session video/audio execution is branch-scoped.** One session branch may rebuild without resetting unrelated sessions.
10. **Graph mutation has one serialized owner per media pipeline.** Receiver callbacks never directly mutate shared graphs.
11. **Admission, stable slots, layout, cutover, retention, and audio policy stay outside protocol adapters and Gst bins.**
12. **FIFO replacement is represented by `PresentationCutoverCoordinator` plus `PresentationSlotManager`, not by receiver teardown order.**
13. **Backpressure is per session/track.** One Axent device or protocol session cannot stall unrelated ingress.
14. **HID timing algorithms are preserved behind the new module seams.** P15 does not authorize a rewrite of `HidGstAudioClockDiscipline` or the split-base-time timing principle.
15. **The current singular `EmbeddedAxentSource` media ownership is migration reality, not target authority.** Its product role must converge to a multi-session provider/adapter collection without recreating Axent internals.

## 30. Handoff to P16

P15 is complete when downstream work can trace every runtime transition to one of the owners above without inventing new ownership.

P16 should next trace, in temporal order:

- Axent Device A and Device B simultaneous media ingress;
- logical ReceiverSession open/close/reconnect projection;
- first media -> mapper anchor -> video/audio branch readiness;
- below-capacity join/leave;
- full-capacity FIFO candidate/victim replacement;
- `SingleFocus` and multi-input audio participation changes;
- HID audio source-silence recovery while video continues;
- HID video safe-IDR re-anchor while audio continues;
- per-session decoder failure and branch rebuild;
- video-pipeline-only restart;
- audio-endpoint/audio-pipeline-only restart;
- presentation-clock replacement;
- stale callback rejection at each composed fence;
- per-session backpressure/catch-up;
- AirPlay and WebRTC adapter ingress through the same module seams.

P16 must preserve this P15 ownership. It may define temporal behavior, retry/cancel/recovery order, but must not move Axent physical-device ownership into NearCast or collapse video/audio into one GstPipeline.