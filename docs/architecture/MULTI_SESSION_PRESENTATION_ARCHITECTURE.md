# NearCast Multi-Session Presentation Architecture

Status: proposed authority baseline for NR-M0 / NR0 / NR1
Last updated: 2026-09-14

## 1. Purpose

NearCast is moving from a single-active-source receiver toward a parameterized multi-session casting runtime. This document freezes the presentation behavior and media-time boundaries that NR-M0 and later NR0-NR2 must preserve.

The architecture separates:

- ingress capacity;
- connected session lifecycle;
- presentation admission;
- stable presentation slots;
- layout geometry;
- audio presentation and mixing policy;
- per-protocol source-time recovery;
- protocol-neutral session-to-presentation time mapping;
- shared media execution / composition / mixing;
- protocol-specific receiver behavior.

HID, AirPlay, and later WebCast must consume the same presentation semantics. Layout, audio-presentation, and product-level media scheduling code must not branch on protocol type.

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

Typical product presentation presets may be 1, 2, 4, 9, or 16, but the architecture should accept any value in the range 1..16.

Ingress capacity and presentation capacity are independent. A product may therefore be configured for 16 ingress sessions but only 4 or 9 displayed sessions.

Audio capacity is modeled separately from audio behavior. Platform capability exposes the maximum number of concurrent audio inputs that the implementation can mix reliably:

```text
AudioPlatformCapability.maxConcurrentMixInputs
```

This platform capability is not itself a product audio policy. For example, `single-focus` has an intrinsic active-audio cardinality of at most one regardless of platform mixing capacity.

## 3. Core ownership model

```text
Receiver adapters
    -> SessionRegistry
    -> protocol clock / jitter recovery
    -> SessionTimeMapper
    -> PresentationAdmissionPolicy
    -> PresentationSlotManager
    -> GridLayoutEngine
    -> PresentationPipeline
         -> per-session video branches
         -> VideoCompositor
         -> per-session audio branches
         -> AudioMixer
         -> VideoOutput / AudioOutput

AudioPresentationRuntime
    -> AudioMixPolicy
    -> AudioInputRegistry
    -> AudioGainController

SessionRetentionPolicy owns what happens to a displaced session.
```

### SessionRegistry

Owns connected session identity and lifecycle. Session identity is independent from protocol identity.

### SessionTimeMapper

Owns the protocol-neutral boundary between a recovered session-local media timeline and NearCast presentation running time.

It does not decode media, recover RTP packet order, implement protocol jitter buffering, or own product layout. Those responsibilities remain below or above this boundary respectively.

### PresentationAdmissionPolicy

Decides whether an incoming session is admitted to presentation and, when full, which currently presented session is the victim.

### PresentationSlotManager

Owns stable slot identity and session-to-slot bindings. Replacing a session must not implicitly reorder unaffected slots.

### GridLayoutEngine

Owns geometry only. It consumes the number of active presentation slots and produces deterministic tile rectangles. It must not know whether a slot contains HID, AirPlay, or WebCast.

### PresentationPipeline

Owns the shared media-execution graph used to schedule presented sessions against one product presentation clock and to feed the final video compositor and audio mixer. On Windows, GStreamer is the preferred realization of this execution layer; GStreamer is not the owner of product session, admission, slot, layout, or audio-policy semantics.

### SessionRetentionPolicy

Controls whether a session displaced from presentation is disconnected or retained as standby.

### AudioPresentationRuntime

Owns product-level audio participation, mixing policy, gain/mute state, and the final audio-output behavior. It must not depend on protocol-specific codec or transport semantics.

Protocol receivers and decoders produce per-session decoded audio. Before entering the product mixer, audio is represented as a normalized PCM-oriented stream contract carrying at least session identity, timing, sample rate, channel layout, sample format, and audio data. Exact canonical PCM realization is a later module/platform contract decision; the mixer must not decode AAC, ALAC, Opus, or other protocol codecs itself.

## 4. Frozen presentation behavior

### Principle A: adaptive layout while below capacity

While the number of presented sessions is below `effectivePresentationCapacity`, layout may be recomputed when a session joins or leaves.

Grid dimensions are derived from the current presented count `N`:

```text
columns = ceil(sqrt(N))
rows = ceil(N / columns)
```

Rows are filled in row-major order. If the final row is incomplete, the complete group of tiles in the final row must be horizontally centered. Tile size remains uniform within the layout; an incomplete final-row tile must not expand merely to fill empty space.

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

N=8
[A] [B] [C]
[D] [E] [F]
   [G] [H]
```

This rule applies uniformly up to 16 presentations.

### Principle B: stable slots once capacity is full

When the presentation count has reached `effectivePresentationCapacity`, the grid geometry is considered full and stable. A newly admitted session must not cause unaffected sessions to move.

The default admission policy is newest-wins with FIFO victim selection:

1. choose the currently presented session with the oldest presentation admission sequence;
2. identify its current presentation slot;
3. replace only that slot binding with the incoming session;
4. preserve all other slot bindings and geometry.

Example with capacity 4:

```text
Before:
[A] [B]
[C] [D]

E joins, A is oldest:
[E] [B]
[C] [D]

F joins, B is now oldest:
[E] [F]
[C] [D]
```

The implementation must not turn the presentation set into `[B,C,D,E]` and then reflow all tiles. FIFO decides the victim, not the new physical ordering of unaffected slots.

## 5. Session retention policy

NearCast default product behavior is:

```text
presentationOverflowPolicy = disconnect-oldest
```

After an incoming session has replaced the FIFO victim in its existing slot, the displaced session should be terminated and its transport/media resources released.

This reflects the primary product semantics: a connection that is no longer displayed normally provides no product value and should not continue consuming receiver resources.

The architecture must nevertheless preserve optional policies:

```text
disconnect-oldest   # default
keep-standby        # retain displaced ingress session but stop presentation
a reject-new policy may be added where a product requires a fixed occupied wall
```

Retention policy is separate from admission and slot replacement so products can change it without changing layout logic.

## 6. Replacement handoff

Where the protocol and resource budget permit, replacement should avoid unnecessary visible gaps:

```text
incoming session accepted
    -> protocol/session media initialization
    -> session time mapping ready
    -> first viable presentation media ready
    -> select FIFO victim
    -> bind incoming session to victim slot
    -> terminate victim according to retention policy
```

The architecture must not depend on temporarily exceeding the 16-session ingress hard limit. If all 16 ingress slots are occupied and another session must be accepted, the implementation may need to terminate the selected victim before completing acceptance of the new session.

At full presentation capacity, replacement changes only the selected session branch / slot binding. It must not rebuild the entire presentation graph or interrupt unrelated sessions.

## 7. Audio presentation and mixing

### 7.1 Design principle

The product audio path must be structurally capable of multiple simultaneous audio inputs even when the default product behavior is single-audio playback.

The target shape is:

```text
Session A decoded audio --\
Session B decoded audio ---\
Session C decoded audio ----> AudioPresentationRuntime -> AudioMixer -> AudioOutput
...                         /
Session N decoded audio ---/
```

V1 may activate only one mixer input by policy, but the runtime shape must not require a later pipeline redesign to support multi-input mixing.

### 7.2 Audio policy is a tagged behavior model

Audio behavior must not be modeled as a collection of independent flags that can contradict each other. In particular, a configuration such as:

```text
mode = single-focus
maxMixInputs = 4
```

is semantically invalid because `single-focus` already defines the maximum active-audio cardinality.

The product policy is therefore modeled as one of the following tagged variants:

```text
AudioPolicy =
    SingleFocus
  | MixPresented { optional limit, selection }
  | MixSelected  { limit }
```

#### `SingleFocus`

```text
mode = single-focus
```

Semantics:

```text
audibleSet = focused presented session
|audibleSet| <= 1
```

`SingleFocus` has no `limit`, `maxMixInputs`, or `followPresentation` parameter. Its cardinality constraint is intrinsic to the mode.

This is the default NearCast product policy.

#### `MixPresented`

```text
mode = mix-presented
```

Semantics without an explicit product limit:

```text
audibleSet = presentedSet
```

A product may optionally constrain the number of simultaneously mixed presented sessions:

```text
mode = mix-presented
limit = 4
selection = newest
```

When `limit` is lower than the number of presented sessions, the policy must define a deterministic selection rule rather than silently choosing inputs. Initial supported selection policies may include `newest`, `oldest`, or another explicitly frozen rule.

#### `MixSelected`

```text
mode = mix-selected
limit = 4
```

Semantics:

```text
audibleSet is a subset of presentedSet
|audibleSet| <= limit
```

The selected set is controlled by product UI or ControlPlane policy.

### 7.3 Platform capability is separate from product policy

Platform capability reports how many concurrent audio inputs can be mixed reliably:

```text
AudioPlatformCapability {
    maxConcurrentMixInputs
}
```

This is an implementation/performance boundary, not a product-behavior field.

Examples:

```text
Product policy: single-focus
Platform maxConcurrentMixInputs: 16
Effective active inputs: <= 1
```

```text
Product policy: mix-presented
Presented sessions: 9
Platform maxConcurrentMixInputs: 16
Effective requested mix inputs: 9
```

If product policy requests more simultaneous inputs than the validated platform capability, the runtime must expose an explicit policy/capability conflict or deterministic degradation path. It must not silently reinterpret the audio mode.

### 7.4 Audio input and mixer responsibilities

Each participating session owns its decode and source-local timing state. The product audio runtime consumes decoded PCM-oriented audio inputs.

Each `AudioInput` should expose at least:

```text
sessionId
enabled
muted
gain
timing metadata
PCM frame data
```

`AudioMixer` owns combining active inputs into one product audio stream. `AudioGainController` owns per-session gain/mute and master gain. The output path must include basic clipping protection; more advanced DSP is optional and not required by the architecture baseline.

The mixer must not infer input eligibility from protocol type or slot index. Eligibility comes from `AudioMixPolicy`.

### 7.5 Audio clock authority

Multiple session audio timelines must not be treated as one shared source clock.

Each session keeps its own source-local audio timing/discipline. When multiple inputs feed one physical audio output, the final product presentation/audio-output clock is authoritative for scheduling the mixed stream.

Conceptually:

```text
Session A timeline -> source-local discipline/resampling --\
Session B timeline -> source-local discipline/resampling ---> presentation running time -> AudioMixer -> AudioOutput
Session C timeline -> source-local discipline/resampling --/
```

The architecture must not reuse one session's PTS/PLL as the global clock for unrelated sessions.

### 7.6 Interaction with presentation replacement

Audio participation follows the selected `AudioPolicy` rather than being hard-coded into FIFO replacement logic.

Example with capacity 4 and `mix-presented`:

```text
Before video:
[A] [B]
[C] [D]

Active audio inputs:
A B C D
```

When E replaces A in Slot 0:

```text
After video:
[E] [B]
[C] [D]

Active audio inputs:
E B C D
```

If retention policy is `disconnect-oldest`, A's audio input is removed as part of session teardown.

With `single-focus`, the same video replacement does not imply multi-input playback; only the focused presented session participates in audio.

## 8. Media time domains and shared GStreamer presentation execution

### 8.1 Three distinct time domains

NearCast must not collapse all receiver timestamps into one concept. Every media path is modeled through three layers:

```text
1. Source Time
   - HID device cursor
   - AirPlay/RTP/media clock
   - WebRTC RTP timestamps / RTCP-derived timing

        -> protocol/session timing recovery

2. Session Media Time
   - packet reordering / jitter recovery where applicable
   - discontinuity classification
   - source-local audio sample discipline / PLL where applicable
   - source-local A/V timing relationship

        -> SessionTimeMapper

3. Presentation Running Time
   - protocol-neutral NearCast presentation timeline
   - shared GStreamer pipeline running-time domain in the preferred Windows realization
```

Source clocks remain independent. NearCast does not require two unrelated senders to share capture time or media phase.

### 8.2 Protocol timing recovery precedes presentation mapping

`SessionTimeMapper` consumes a usable, recovered session-local media timeline. It must not replace receiver-specific timing recovery.

For HID:

```text
device cursor
    -> existing HID phase mapping / branch-local discipline
    -> SessionTimeMapper contract
    -> Presentation Running Time
```

The current HID `DevicePhaseMapper`, audio sample-count discipline, discontinuity handling, and branch-local recovery remain valid source/session-local machinery. Their role is generalized, not discarded.

For WebRTC:

```text
RTP / RTCP packets
    -> WebRTC/RTP jitter, reorder, clock recovery
    -> recovered WebRTC session media time
    -> SessionTimeMapper
    -> Presentation Running Time
```

When GStreamer `webrtcbin` / RTP machinery is used, NearCast must not rewrite raw RTP packet timestamps before that machinery has completed the protocol timing work it owns. NearCast takes authority at the recovered-session-time to presentation-time boundary.

AirPlay follows the same rule: protocol/runtime-specific timing recovery stays below `SessionTimeMapper`; product-level presentation scheduling stays above it.

### 8.3 Intra-session A/V sync is not inter-session synchronization

The architecture distinguishes two separate requirements.

Within one session:

```text
Session A video + Session A audio
    -> preserve the sender/content A/V relationship
```

This is **intra-session A/V synchronization**.

Across unrelated sessions:

```text
Session A
Session B
Session C
    -> all scheduled against one Presentation Running Time
```

This is **inter-session presentation scheduling alignment**. NearCast does not try to make unrelated sources share capture timestamps; it only requires them to participate stably in the same output clock domain.

### 8.4 Shared PresentationPipeline

NR1 should converge presented media onto one logical `PresentationPipeline` with one product presentation clock.

Preferred Windows realization:

```text
PresentationPipeline (GStreamer)
|
|-- SessionBin A
|    |-- video ingress / decode / queue / timing adapter
|    `-- audio ingress / decode / queue / timing adapter
|
|-- SessionBin B
|-- SessionBin C
|-- ...
|
|-- VideoCompositorBin
|    `-- d3d11compositor -> final video sink / NearCast-owned window target
|
`-- AudioMixerBin
     `-- audiomixer -> final audio sink
```

The logical pipeline has one scheduling clock / running-time domain for final presentation. Per-session timing adapters map recovered session media time into that domain.

GStreamer owns execution mechanics such as buffer scheduling, decode elements, queues, compositor/mixer execution, and final sink timing. NearCast owns session identity, admission, slot binding, layout geometry, audio policy, retention policy, and the source-to-presentation timing contract.

### 8.5 Session bins are independent failure/recovery domains

A shared presentation clock does not mean a monolithic failure domain.

Each `SessionBin` must support independent:

```text
add
media-ready
flush
re-anchor / remap
recover
remove
```

A decoder error, RTP discontinuity, HID audio recovery, or sender disconnect in one session must not require setting the entire `PresentationPipeline` to NULL/READY or rebuilding unrelated session branches.

Generation / session / handoff fencing remains mandatory so stale callbacks from a removed or recovered branch cannot mutate a new binding.

### 8.6 FIFO replacement in the shared pipeline

At full presentation capacity, in-place replacement should map naturally onto dynamic session branches:

```text
create / prepare incoming SessionBin E
    -> recover/map E timing
    -> wait for first viable presentation media
    -> bind E to victim Slot A geometry
    -> update audio participation according to AudioPolicy
    -> detach SessionBin A
    -> terminate A according to SessionRetentionPolicy
```

Unaffected SessionBins and compositor/mixer inputs continue running. A replacement must not force B/C/D to move or restart.

### 8.7 GStreamer is an execution layer, not the product authority

The architecture intentionally permits GStreamer to be the common media engine without coupling NearCast product semantics to a specific GStreamer graph shape.

The following remain NearCast-owned even when implemented by changing GStreamer pads/properties/elements:

- which sessions are admitted;
- which victim FIFO selects;
- which slot a session occupies;
- centered-row layout geometry;
- which audio policy is active;
- which sessions participate in mixing;
- when a session is disconnected versus retained;
- the contract that maps session media time to presentation running time.

This separation preserves future platform portability while still allowing the Windows implementation to use GStreamer as the unified media execution engine.

## 9. Required invariants

1. Maximum ingress session count is 16.
2. Presentation capacity is parameterized and independent from ingress capacity.
3. Layout logic is protocol-neutral.
4. The incomplete final row is always horizontally centered.
5. Below capacity, a join/leave may recompute layout geometry.
6. At full capacity, a new session replaces the FIFO victim in-place.
7. Unaffected full-capacity slots never move because another session joined.
8. Displaced sessions default to disconnect, but retention is configurable.
9. One session failure, teardown, decoder recovery, RTP recovery, or audio-path recovery must not reset unrelated sessions.
10. Audio presentation is policy-driven and protocol-neutral.
11. `single-focus` intrinsically permits at most one audible session and must not carry a redundant mix-input limit.
12. `mix-presented` and `mix-selected` may activate multiple mixer inputs without changing the product audio pipeline shape.
13. Platform audio-mixing capability is modeled independently from product audio policy.
14. Per-session source timing remains session-local; no session's PTS/PLL is the clock authority for unrelated sessions.
15. Protocol-specific jitter/clock recovery happens before `SessionTimeMapper` presentation mapping.
16. All presented sessions ultimately map to one protocol-neutral Presentation Running Time / product presentation clock domain.
17. Intra-session A/V sync and inter-session presentation scheduling are distinct contracts.
18. The preferred Windows shared GStreamer pipeline may own execution/scheduling mechanics but never product session, slot, layout, retention, or audio-policy authority.
19. Per-session mute/gain and master gain are independent from protocol type.
20. Dynamic session add/remove/recovery must not rebuild or restart unrelated presentation branches.

## 10. Relationship to current code

The current `CastSourceCoordinator` encodes a single active HID-or-AirPlay source and therefore cannot remain the long-term authority for NR-M0. Its privacy/preemption intent should be preserved where relevant, but multi-session ownership must move toward generic session, admission, slot, retention, audio-policy, timing-map, and audio-runtime modules.

The current HID `MediaCore` / `MediaRenderHost` path remains valuable implementation infrastructure. `MediaRenderHost` already distinguishes caller-scheduled rendering from backend-clock scheduling; NR1 should evolve the GStreamer backend toward the shared `PresentationPipeline` model instead of creating another independent render stack.

Existing HID session phase mapping and audio clock discipline remain source/session-local. The HID device cursor is not itself the global presentation clock; HID timing should be adapted into the protocol-neutral `SessionTimeMapper` contract and then scheduled in the shared Presentation Running Time domain.

The current HID design in which audio and video maintain independent branch anchors while mapping to a common session phase remains compatible with this architecture. The multi-session evolution adds a product presentation-time boundary above each recovered session; it does not make audio depend on video or make one HID branch the global master.

AirPlay currently owns a separate UxPlay runtime/window/audio path. NR1 will converge its decoded media and recovered timing onto the same `SessionTimeMapper` + `PresentationPipeline` model.

WebCast/WebRTC is the key extensibility proof. WebRTC RTP/RTCP/jitter recovery remains receiver/media-runtime responsibility; once usable session-local media timing exists, WebCast must enter the same `SessionTimeMapper`, shared compositor, shared audio mixer, and product presentation clock as HID and AirPlay. WebCast must not introduce a third product-level timing or rendering authority.

## 11. P14 runtime ownership and timing contract refinement

This section freezes the NR-M0 / NR0 / NR1 system-architecture decisions that were previously described only at a conceptual level. It is intentionally specific about authority and lifecycle while leaving exact C++ API spelling, queue sizes, timeout constants, and validated platform limits to P15-P18.

### 11.1 Module ownership matrix

| Module | Owns | Must not own |
| --- | --- | --- |
| `SessionRegistry` | logical connected-session identity, lookup, lifecycle registration, session generation | Gst elements, layout, victim selection, protocol clocks |
| `ReceiverSession` | one logical receiver session FSM, protocol-adapter coordination, advertised/observed media capabilities | product slot geometry, global presentation clock, whole-graph Gst lifecycle |
| `ProtocolMediaAdapter` | protocol-specific ingress, packet/order/jitter recovery where required, protocol clock recovery, discontinuity classification, recovered media-unit emission | product layout, FIFO policy, presentation slots, global mixer/compositor policy |
| `PresentationTimeDomain` | current `presentationEpoch`, protocol-neutral presentation running-time origin, access to presentation `now()`, mapping to the active Gst pipeline running-time domain | source clock recovery, audio PLL, admission policy |
| `SessionTimeMapper` | per-session recovered-media-time to Presentation Running Time phase mapping, mapper segment/revision state, session/track mapping fences | RTP reorder/jitter buffering, decoding, Gst graph ownership, product slot selection |
| `PresentationAdmissionPolicy` | admit/reject decision and FIFO victim selection when capacity is full | slot geometry, Gst lifecycle, retention teardown |
| `PresentationSlotManager` | stable `slotId`, slot occupant, admission sequence, binding generation, atomic occupant replacement | grid geometry algorithm, decoder state |
| `GridLayoutEngine` | deterministic slot rectangles from active slot count/capacity | session lifecycle, protocol knowledge, Gst ownership |
| `SessionRetentionPolicy` | post-displacement action: disconnect, standby, or future explicit policy | victim selection, layout geometry |
| `PresentationPipeline` | one product presentation graph, active Gst pipeline/clock/base-time bridge, global graph-control context, shared compositor/mixer/output bins | product admission and layout policy decisions |
| `SessionMediaBin` | Gst lifecycle for one presented session, per-track queues/valves/decoders, request-pad attachment, local flush/rebuild/recovery | global pipeline reset, FIFO decisions, unrelated session state |
| `VideoCompositor` | compositor request pads and execution of NearCast-provided geometry/z-order | choosing which session owns a slot |
| `AudioPresentationRuntime` | product audio policy evaluation, effective audible set, gain/mute state, capability conflict handling | protocol decode/jitter behavior |
| `AudioMixPolicy` | pure `SingleFocus` / `MixPresented` / `MixSelected` selection semantics | Gst elements, platform probing |
| `AudioMixer` | mixer request pads and execution of effective per-session gain/mute | deciding product policy |
| `AudioOutput` | one physical audio output path and output-device lifecycle | becoming the master source clock for sessions |
| `PresentationPipelineSupervisor` | classification of shared-vs-local Gst failures and authority for whole presentation-graph rebuild | protocol-specific recovery decisions that can remain session-local |

Authority must flow downward. A low-level Gst error or protocol callback can request recovery, but it cannot directly reinterpret product policy or reset unrelated sessions.

### 11.2 PresentationTimeDomain is logical NearCast time with a 1:1 execution mapping

NearCast retains a protocol-neutral `PresentationTime` abstraction rather than exposing `GstClockTime`, pipeline base-time, or absolute `GstSystemClock` values to protocol adapters.

The reason for retaining the logical layer is not to create a fourth independent clock. It provides:

- a Gst-independent module contract;
- explicit presentation-epoch fencing;
- deterministic unit testing without constructing a Gst pipeline;
- a stable boundary for future non-GStreamer execution backends;
- a place to express graph rebuild / discontinuity semantics without leaking pipeline base-time into session code.

Within one active `presentationEpoch`, the Windows GStreamer realization maps it 1:1 to the shared presentation pipeline running-time:

```text
PresentationTimeDomain.now()
    == gst_clock_get_time(presentationClock) - gst_element_get_base_time(PresentationPipeline)
```

For a media buffer admitted to the shared graph:

```text
gst_segment_to_running_time(buffer PTS)
    == MappedPresentationTime.runningTimeNs
```

The execution adapter should normally configure TIME segments so this relation is identity-like. The architectural contract is the running-time equality above, not a requirement that every raw `GST_BUFFER_PTS` numerically equal running time under every segment operation.

A full presentation-graph rebuild or base-time discontinuity increments `presentationEpoch`. Monotonicity is required inside one epoch; cross-epoch numeric continuity is not required. Stale work carrying an older epoch must be rejected.

The presentation clock is never supplied by one receiver session. On Windows NR1 the default clock authority is the clock selected/owned for the shared `PresentationPipeline`; audio sinks must not replace it with one session's source clock.

### 11.3 Formal SessionTimeMapper contract

`SessionTimeMapper` accepts **recovered session media time**, not raw protocol packet time.

Conceptual input:

```text
RecoveredMediaTime {
    sessionId
    sessionGeneration
    trackId                 # video or audio track identity
    trackGeneration
    syncDomainId            # identifies tracks whose recovered timing relationship is meaningful
    mediaSegmentId          # protocol/session-local continuity segment
    mediaTimeNs             # recovered session-local media time
    durationNs              # when known
    discontinuity           # explicit new timing segment / re-anchor fence
}
```

The corresponding media payload may still be encoded or may already be decoded. Timing authority does not depend on codec representation. The required condition is that protocol-specific packet ordering, jitter handling, and clock recovery needed to make `mediaTimeNs` meaningful have already completed.

Mapper context:

```text
PresentationMappingContext {
    presentationEpoch
    presentationNowNs
    targetPresentationLeadNs
    sessionGeneration
}
```

Conceptual output:

```text
MappedPresentationTime {
    presentationEpoch
    sessionGeneration
    trackGeneration
    mapperSegmentId
    mappingRevision
    runningTimeNs
    durationNs
    discontinuity
}
```

Required invariants:

1. `SessionTimeMapper` never performs RTP packet reordering or protocol jitter buffering.
2. A mapper instance is scoped to one logical session generation; it never shares source phase state between unrelated sessions.
3. Tracks that share a protocol-recovered `syncDomainId` preserve their content-level A/V relationship when mapped into presentation time.
4. Track-local discipline remains permitted. In particular, HID audio sample-count PLL/rate correction and video branch re-anchor remain independent; neither track becomes the other's master.
5. `runningTimeNs` is monotonic within one `(presentationEpoch, sessionGeneration, trackGeneration, mapperSegmentId)` continuity segment.
6. A discontinuity creates a new mapper segment/revision rather than forcing fake monotonic continuity across a source restart.
7. Mapper output is fenced by presentation/session/track generations. A late callback from an old generation must fail closed.
8. The mapper does not decide product latency policy. It receives the current presentation lead/re-anchor target from the presentation-time authority and applies the phase mapping.
9. The mapper does not own Gst element state. A mapping decision may request a local re-anchor/flush, but `SessionMediaBin` executes the Gst lifecycle action.

This contract generalizes the current HID model without invalidating it. The existing HID clock discipline may remain an implementation component, but protocol code must no longer depend on a private pipeline base-time as its public contract.

### 11.4 Protocol timing-authority boundaries

The point at which protocol timing authority ends is frozen as follows.

#### HID

```text
device cursor / encoded AU cadence
    -> HID cursor continuity + existing branch-local timing discipline
    -> recovered HID session media time
    -> SessionTimeMapper
```

`HidGstAudioClockDiscipline`, sample-count timing, source-silence classification, audio rephase, safe video re-anchor, and independent audio/video anchors remain source/session-local mechanisms. The migration changes where their result is expressed: the target architecture emits Presentation Running Time instead of treating branch-specific Gst pipeline base-time as a public scheduling model.

#### AirPlay

```text
AirPlay transport/media clock
    -> AirPlay/UxPlay protocol timing recovery
    -> packet/order/jitter handling required by that protocol path
    -> recovered AirPlay session media time
    -> SessionTimeMapper
```

AirPlay loses timing authority once it has produced a stable session-local media timeline and discontinuity semantics. It does not own the product presentation clock or final window/audio sink.

#### WebRTC

```text
RTP / RTCP / network arrival
    -> webrtcbin / rtpbin jitter and reorder handling
    -> RTP/RTCP clock recovery / timestamp extension
    -> recovered WebRTC session media time
    -> SessionTimeMapper
```

NearCast must not pre-rewrite raw RTP timestamps before `webrtcbin` / `rtpbin` has completed the timing work it owns.

A protocol adapter is allowed to use its own helper Gst graph below this boundary. For example, WebRTC may use a protocol-owned `webrtcbin`/`rtpbin` graph for networking, jitter, depayloading, and timing recovery. That graph is **not** a product `PresentationPipeline`. Recovered media units then cross the `ProtocolMediaAdapter` contract into the one shared presentation graph. This keeps one high-jitter WebRTC source from implicitly becoming global pipeline-latency authority for HID or AirPlay sessions.

### 11.5 Windows NR1 topology: one product GstPipeline

The preferred Windows NR1 realization is now frozen as:

```text
PresentationPipeline : GstPipeline
|
|-- SessionMediaBin[A] : GstBin
|    |-- VideoTrackBin
|    |    `-- appsrc/ingress -> queue -> parser -> D3D11 decoder -> valve/queue -> compositor pad
|    `-- AudioTrackBin
|         `-- appsrc/ingress -> queue -> parser/decoder -> convert/resample -> volume/valve -> mixer pad
|
|-- SessionMediaBin[B]
|-- SessionMediaBin[C]
|-- ... up to effective presentation capacity
|
|-- VideoCompositorBin
|    `-- d3d11compositor -> final video output
|
`-- AudioMixerBin
     `-- audiomixer -> master processing -> AudioOutput
```

Both `VideoCompositorBin` and `AudioMixerBin` live in the same product `GstPipeline` and therefore share one presentation clock and one pipeline base-time/running-time domain.

This is preferred over multiple product pipelines sharing only a clock because separate pipelines still have separate base-times, independent state transitions, and awkward cross-pipeline composition. The current HID split audio/video pipelines are therefore a migration source, not the final NR1 topology.

Protocol-owned helper pipelines below `ProtocolMediaAdapter` are still permitted. The architectural rule is **one product presentation pipeline**, not "only one GstPipeline process-wide."

### 11.6 Dynamic SessionMediaBin attach/detach contract

All Gst graph mutation is serialized by a dedicated `PresentationGraphControl` context owned by `PresentationPipeline`. Receiver callback threads may enqueue commands but must not directly perform global Gst state transitions.

Attach sequence:

```text
AdmissionAccepted
    -> allocate sessionGeneration / SessionMediaBin
    -> construct bin while output is isolated (locked state and/or closed valves)
    -> request compositor/mixer pads
    -> add bin to PresentationPipeline
    -> sync bin state with parent while downstream remains blocked
    -> establish SessionTimeMapper segment against current presentationEpoch
    -> feed media
    -> MediaReady
    -> arm cutover
```

`MediaReady` is capability- and policy-aware:

- video session: a valid mapped keyframe / first composable decoded frame has crossed the local decode boundary;
- audible audio track: a valid mapped PCM buffer has reached the mixer-ready boundary;
- audio that is muted or excluded by the current `AudioPolicy` must not unnecessarily block a visual replacement;
- audio-only or video-only sessions use only the readiness criteria for tracks they actually present.

Attach must not pause or NULL the whole `PresentationPipeline`.

Detach sequence:

```text
quiesce victim outputs
    -> block/close victim compositor and mixer paths
    -> invalidate victim slotBindingGeneration
    -> flush only victim track/bin queues as needed
    -> unlink and release victim request pads
    -> set victim SessionMediaBin to NULL
    -> remove victim bin
    -> apply SessionRetentionPolicy to ReceiverSession
```

EOS from one removed branch must not be allowed to terminate or drain the shared product graph. Branch-local flush/blocking is preferred to broadcasting global pipeline events.

### 11.7 Failure containment and recovery authority

The shared pipeline is divided into explicit recovery domains.

#### Track-local / session-local failures

Examples:

- one parser or decoder error;
- one appsrc flow failure;
- HID audio source-silence resume or cursor discontinuity;
- WebRTC discontinuity after protocol recovery;
- one session queue/backpressure episode;
- one sender disconnect.

Required action:

```text
quarantine affected track/session output
    -> advance track/session generation fence
    -> flush/re-anchor/rebuild only affected TrackBin or SessionMediaBin
    -> reattach to existing compositor/mixer pads or replacement pads
    -> resume
```

Unrelated SessionMediaBins remain PLAYING.

#### Shared-output failures

Examples:

- default audio endpoint changes or audio sink failure;
- final video sink failure where compositor input branches remain healthy.

Prefer rebuilding the smallest shared output subgraph (`AudioOutputBin`, `VideoOutputBin`) while keeping SessionMediaBins alive. An audio endpoint migration must not by itself reset video sessions.

#### Presentation-global failures

Whole `PresentationPipeline` rebuild is permitted only when the failure genuinely belongs to shared presentation authority, for example:

- presentation clock/base-time becomes unusable;
- shared GstPipeline state machine is corrupted or cannot return to PLAYING;
- compositor/mixer shared core fails in a way that cannot be isolated/recreated in place;
- D3D11 device loss invalidates the shared video graph and local output recovery is impossible;
- graph-control invariant violation makes pad ownership/bindings untrustworthy;
- controlled product shutdown/restart.

Only `PresentationPipelineSupervisor` may authorize a whole-graph rebuild. `ReceiverSession`, `ProtocolMediaAdapter`, `SessionTimeMapper`, or one `SessionMediaBin` may report a fatal local condition but may not directly set the product pipeline to NULL.

### 11.8 Generation and stale-callback fencing

The current HID backend already demonstrates why asynchronous callbacks must be fenced. NR1 generalizes that model to the following logical tuple:

```text
presentationEpoch
sessionGeneration
trackGeneration
streamGeneration
slotBindingGeneration
```

Every asynchronous media-ready, decoded, presented, error, recovery-complete, and graph-control callback that can mutate state must carry enough of this tuple to prove it still belongs to the active object graph.

A stale event is dropped; it must never bootstrap a replacement session, publish readiness for a new slot occupant, or escalate an old branch error into a global pipeline reset.

### 11.9 FIFO replacement media-ready / cutover / teardown sequence

Full-capacity replacement is a two-party transaction between the incoming candidate and one victim slot. Other slots are not participants.

```text
CandidateAccepted
    -> CandidateBinBuilding
    -> CandidateTimingMapped
    -> CandidateMediaReady
    -> CutoverArmed
    -> SlotBindingCommit
    -> VictimQuiescing
    -> VictimBinRemoved
    -> VictimRetentionAction
```

Rules:

1. FIFO selects the victim session only; `PresentationSlotManager` supplies the victim's existing `slotId` and geometry.
2. The incoming session is prepared before victim teardown whenever ingress/resource headroom permits.
3. A `cutoverRunningTimeNs` is chosen in the active `presentationEpoch`; the candidate's first committed presentation timestamp must not be earlier than that fence.
4. At commit, `slotBindingGeneration` advances atomically and the slot occupant changes from victim to candidate. B/C/D-style unaffected slots keep both identity and geometry.
5. Video compositor geometry for the slot is unchanged during an in-place full-capacity replacement.
6. Audio participation is recalculated from `AudioMixPolicy`; it is not inferred from FIFO replacement itself.
7. Only after the slot-binding commit succeeds may the victim's presentation branch be destroyed and `SessionRetentionPolicy` applied.
8. If candidate preparation fails before commit, the victim remains the active occupant.
9. If the system is already at the 16-ingress hard limit and cannot create a candidate before releasing resources, the runtime may use an explicit preemption path that terminates the selected victim first. This is a capacity exception, not the normal seamless-cutover path, and must be observable.

### 11.10 WebRTC jitter buffer versus NearCast latency policy

Latency authority is split deliberately.

WebRTC/RTP layer owns:

```text
packet reorder window
jitter-buffer occupancy
late/lost packet handling
RTP timestamp extension
RTCP-based clock recovery
NACK/retransmission interaction where enabled
protocol-level recovered playout timestamps
```

NearCast presentation layer owns:

```text
post-recovery target presentation lead
SessionTimeMapper phase placement
per-session presentation queue budgets
candidate media-ready deadline
late presentation/drop policy after protocol recovery
shared compositor/mixer scheduling
```

A product may expose a high-level latency class that configures both layers, but the two authorities remain separate. NearCast must not classify legitimate WebRTC jitter-buffer residence as a presentation queue backlog, and WebRTC must not unilaterally change the timing of HID/AirPlay sessions.

In the preferred architecture, `webrtcbin`/`rtpbin` lives below the shared product presentation graph and emits recovered media through `ProtocolMediaAdapter`. This prevents WebRTC's protocol latency negotiation from forcing a global maximum-latency decision across all presentation sessions.

### 11.11 Unified mixed-protocol timing diagnostics

Diagnostics become per-session and protocol-neutral above the adapter boundary while retaining protocol-specific detail below it.

Every presented session should expose at least:

```text
identity:
  sessionId
  protocol
  sessionGeneration
  slotId
  slotBindingGeneration
  presentationEpoch

source/recovery:
  sourceClockKind
  recoveredMediaTimeNs
  mediaSegmentId
  protocolJitterMs            # where applicable
  protocolReorderDepth        # where applicable
  protocolDiscontinuities

mapper:
  mapperSegmentId
  mappingRevision
  presentationPtsNs
  presentationNowNs
  ptsAheadNs
  phaseErrorNs
  rateEstimatePpm             # where meaningful
  rateCorrectionPpm           # where meaningful
  mapperReanchorCount

execution:
  ingressQueueMs
  appsrcQueueMs
  decodeQueueMs
  compositorOrMixerQueueMs
  decodedFramesOrBuffers
  presentedFramesOrBuffers
  droppedFramesOrBuffers
  negotiatedCaps
  memoryType

recovery:
  localRecoveryState
  lastRecoveryReason
  localRecoveryCount
  staleEventDropCount
  lastTrackGeneration
```

Audio diagnostics additionally retain segment ID, sample-rate discipline, audible/mute/gain, sink queue, sink render/drop, and phase-debt data. Video diagnostics retain keyframe, decode/present cadence, compositor pad identity, and D3D11 memory/adapter state.

Existing HID diagnostics such as pipeline/session/handoff epochs, queue levels, audio gap/recovery action, phase error, rate estimate/correction, timestamp clamps, and running-time deltas should be promoted into this per-session schema rather than discarded.

### 11.12 Migration from the current split HID GStreamer backend

The current implementation provides a useful starting point but not the final topology:

```text
current:
  HidGstVideoRenderer -> its own GstPipeline/base-time
  HidGstAudioRenderer -> its own GstPipeline/base-time
  both share GstSystemClock and HidGstSessionClock

target NR1:
  one PresentationPipeline/base-time
  SessionMediaBin[HID]
      -> VideoTrackBin
      -> AudioTrackBin
  both tracks map into PresentationTimeDomain
```

The following current behaviors are preserved:

- shared monotonic presentation clock concept;
- `HidGstAudioClockDiscipline` and source-silence/rephase semantics;
- independent audio and video recovery/anchors;
- safe video keyframe re-anchor;
- audio sink resampling rather than using the sink as the session/master clock;
- lifecycle epochs/fences that drop stale callbacks;
- branch-local queues and recovery control contexts.

The following current assumptions are intentionally retired by NR1:

- one backend instance representing only one product session;
- `currentSession` as global presentation authority;
- separate product video/audio Gst pipelines with separate base-times;
- a branch-local fatal error automatically implying the entire product media backend is fatal;
- one private HID phase mapper being the public product-level presentation-time contract.

P15 should therefore package migration around seams, not rewrite timing algorithms from scratch: first introduce the protocol-neutral time/identity contracts and per-session controller boundaries, then move Gst execution into `SessionMediaBin`, then converge compositor/mixer/output into the shared `PresentationPipeline`.

## 12. P14 decisions answering the open architecture questions

1. **`SessionTimeMapper` input/output:** input is recovered, session-local media time plus continuity/generation metadata; output is a fenced `MappedPresentationTime` in the current NearCast `PresentationTimeDomain`. Raw RTP/device packet time is not valid mapper input until protocol recovery has made it meaningful.
2. **Protocol timing authority end:** HID ends after cursor/sample/discontinuity discipline; AirPlay ends after its protocol/media-clock recovery; WebRTC ends after `webrtcbin`/`rtpbin` jitter/reorder/RTP-RTCP recovery. All then cross the same mapper boundary.
3. **Presentation Running Time:** NearCast keeps a logical `PresentationTime` abstraction, but within one presentation epoch it maps 1:1 to shared Gst pipeline running-time. It is not a second independent clock.
4. **Shared pipeline topology:** the product presentation layer is one `GstPipeline` plus N independently controlled `SessionMediaBin` `GstBin`s. Protocol-owned helper pipelines below the adapter boundary are allowed.
5. **AudioMixer and VideoCompositor:** both live in the same product `GstPipeline`; track-local discipline stays independent before their inputs.
6. **Dynamic attach/detach:** graph mutations run on one presentation graph-control context; candidate bins join isolated/blocked, reach policy-aware `MediaReady`, cut over by generation-fenced pad/valve operations, and detach without globally pausing the pipeline.
7. **Session-local recovery:** errors are attributed to track/session ancestry and recover the smallest TrackBin/SessionMediaBin possible. Only shared-core failures may escalate to `PresentationPipelineSupervisor`.
8. **FIFO sequencing:** prepare -> timing map -> media-ready -> arm cutover -> atomic slot-binding commit -> quiesce/remove victim -> retention action. Unaffected slots never participate.
9. **WebRTC latency boundary:** WebRTC owns network jitter/reorder/clock recovery; NearCast owns post-recovery presentation lead and shared-output scheduling. One WebRTC jitter buffer may not become global latency authority.
10. **Mixed-protocol observability:** all sessions export one protocol-neutral identity/timing/mapper/execution/recovery schema with protocol-specific recovery metrics nested below the adapter boundary.

These decisions are the P14 architecture baseline for subsequent P15 module-contract refinement. Exact class signatures, queue capacities, timeout values, D3D11/GStreamer element property choices, and validated 4/9/16-session performance thresholds remain downstream design/verification work and must not silently change the authority boundaries above.