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
