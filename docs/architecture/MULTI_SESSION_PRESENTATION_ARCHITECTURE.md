# NearCast Multi-Session Presentation Architecture

Status: proposed authority baseline for NR-M0
Last updated: 2026-09-14

## 1. Purpose

NearCast is moving from a single-active-source receiver toward a parameterized multi-session casting runtime. This document freezes the presentation behavior that NR-M0 and later NR0-NR2 must preserve.

The architecture separates:

- ingress capacity;
- connected session lifecycle;
- presentation admission;
- stable presentation slots;
- layout geometry;
- audio presentation and mixing policy;
- protocol-specific receiver behavior.

HID, AirPlay, and later WebCast must consume the same presentation semantics. Layout and audio-presentation code must not branch on protocol type.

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
    -> PresentationAdmissionPolicy
    -> PresentationSlotManager
    -> GridLayoutEngine
    -> VideoCompositor / Presentation target

Per-session decoded audio
    -> AudioPresentationRuntime
        -> AudioMixPolicy
        -> AudioInputRegistry
        -> AudioMixer
        -> AudioGainController
        -> AudioOutput

SessionRetentionPolicy owns what happens to a displaced session.
```

### SessionRegistry

Owns connected session identity and lifecycle. Session identity is independent from protocol identity.

### PresentationAdmissionPolicy

Decides whether an incoming session is admitted to presentation and, when full, which currently presented session is the victim.

### PresentationSlotManager

Owns stable slot identity and session-to-slot bindings. Replacing a session must not implicitly reorder unaffected slots.

### GridLayoutEngine

Owns geometry only. It consumes the number of active presentation slots and produces deterministic tile rectangles. It must not know whether a slot contains HID, AirPlay, or WebCast.

### SessionRetentionPolicy

Controls whether a session displaced from presentation is disconnected or retained as standby.

### AudioPresentationRuntime

Owns product-level audio participation, mixing, gain/mute state, and the final audio-output timeline. It must not depend on protocol-specific codec or transport semantics.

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
    -> minimal session/media initialization
    -> select FIFO victim
    -> bind incoming session to victim slot
    -> terminate victim according to retention policy
```

The architecture must not depend on temporarily exceeding the 16-session ingress hard limit. If all 16 ingress slots are occupied and another session must be accepted, the implementation may need to terminate the selected victim before completing acceptance of the new session.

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

Each session keeps its own source-local audio timing/discipline. When multiple inputs feed one physical audio output, the final output-device timeline is authoritative for the mixed stream.

Conceptually:

```text
Session A timeline -> source-local discipline/resampling --\
Session B timeline -> source-local discipline/resampling ---> mixer timeline -> AudioOutput/device clock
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

## 8. Required invariants

1. Maximum ingress session count is 16.
2. Presentation capacity is parameterized and independent from ingress capacity.
3. Layout logic is protocol-neutral.
4. The incomplete final row is always horizontally centered.
5. Below capacity, a join/leave may recompute layout geometry.
6. At full capacity, a new session replaces the FIFO victim in-place.
7. Unaffected full-capacity slots never move because another session joined.
8. Displaced sessions default to disconnect, but retention is configurable.
9. One session failure, teardown, decoder recovery, or audio-path recovery must not reset unrelated sessions.
10. Audio presentation is policy-driven and protocol-neutral.
11. `single-focus` intrinsically permits at most one audible session and must not carry a redundant mix-input limit.
12. `mix-presented` and `mix-selected` may activate multiple mixer inputs without changing the product audio pipeline shape.
13. Platform audio-mixing capability is modeled independently from product audio policy.
14. Per-session audio timing remains session-local; the final mixed stream follows the product audio-output/device timeline.
15. Per-session mute/gain and master gain are independent from protocol type.

## 9. Relationship to current code

The current `CastSourceCoordinator` encodes a single active HID-or-AirPlay source and therefore cannot remain the long-term authority for NR-M0. Its privacy/preemption intent should be preserved where relevant, but multi-session ownership must move toward generic session, admission, slot, retention, audio-policy, and audio-runtime modules.

The current HID `MediaCore` / `MediaRenderHost` path remains valuable implementation infrastructure, but per-session lifecycle and shared presentation/composition ownership must be designed explicitly before expanding concurrency.

Existing HID audio clock discipline should remain source/session-local rather than becoming a shared cross-session PTS authority. NR-M0 should introduce the product-level audio mixing boundary above decoded per-session audio, not a second protocol-specific timing model.

AirPlay currently owns a separate UxPlay runtime/window/audio path. NR1 will converge this onto the same presentation and audio-runtime model after NR-M0 and NR0 establish the multi-session semantics.
