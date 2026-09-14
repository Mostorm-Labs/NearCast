# NearCast Roadmap

Last updated: 2026-09-14

This document is the current forward-looking roadmap for NearCast. The previous single-active-source roadmap has been preserved as `docs/ROADMAP_LEGACY_2026-07.md` for historical implementation context, but its single-active-source assumptions are superseded by the multi-session direction defined here and in `docs/architecture/MULTI_SESSION_PRESENTATION_ARCHITECTURE.md`.

## Scope

The current productization cycle ends at NR2.

```text
NR-M0  Parameterized Multi-Session Presentation Foundation
  -> NR0  Unified Cast Runtime
  -> NR1  Unified Presentation & Rendering
  -> NR2  WebCast
```

Miracast, Google Cast, DLNA, AirPlay P2P, Linux/Android convergence, and other receiver families are intentionally outside this cycle.

## Product baseline

```text
Ingress hard limit:                 16 sessions
Presentation software hard limit:   16 sessions
Product presentation limit:         configurable 1..16
Typical presets:                    1 / 2 / 4 / 9 / 16
Default audio policy:               single-focus
Audio mixing architecture:          multi-input capable
Default overflow policy:            disconnect-oldest
Full-capacity replacement:          FIFO victim, in-place slot replacement
Below-capacity layout:              adaptive grid, incomplete final row centered
```

The presentation limit is a product/platform policy, not a separate code path. The same runtime must support, for example, a 4-view SKU and a 9-view SKU by changing capacity/profile configuration rather than changing layout or session architecture.

Audio follows the same principle: the default product policy is `single-focus`, which intrinsically permits at most one audible session, while the runtime architecture remains capable of multi-input mixing. Multi-audio behavior is selected by audio policy rather than by replacing the underlying audio pipeline.

---

# NR-M0 — Parameterized Multi-Session Presentation Foundation

## Goal

Replace the current single-active-source assumption with a generic multi-session model before unifying protocol rendering.

NR-M0 must establish the invariants that every later receiver family consumes.

## NR-M0.1 — Session identity and registry

Introduce protocol-neutral session identity and lifecycle:

```text
ReceiverId
SessionId
Protocol
SenderIdentity
SessionState
AdmissionSequence
```

Create `SessionRegistry` with a 16-session hard ingress limit.

Exit criteria:

- independent session identity;
- no HID/AirPlay identity collision;
- one session connect/disconnect does not disturb another;
- capacity-full behavior is deterministic and observable.

## NR-M0.2 — HID multi-ingress reference implementation

Use HID as the first multi-session receiver implementation.

Targets:

- 2 concurrent HID sessions;
- then 4;
- then scale characterization toward 16 ingress sessions;
- independent stream generation, timing, teardown, and error isolation.

This phase proves session concurrency before AirPlay and before renderer convergence.

## NR-M0.3 — Presentation slot model

Introduce stable `PresentationSlot` identity separate from session identity.

A session may bind to a slot, but a slot is not the session and does not derive its identity from protocol type.

Required behavior:

- below capacity, joins/leaves may cause layout recomputation;
- once full, slot geometry is stable;
- an incoming session replaces the FIFO victim in that victim's exact slot;
- unaffected slots never move during full-capacity replacement.

## NR-M0.4 — Parameterized grid layout

Implement one protocol-neutral `GridLayoutEngine` for presentation capacities from 1 through 16.

For current presented count `N`:

```text
columns = ceil(sqrt(N))
rows = ceil(N / columns)
```

Rows fill in row-major order. An incomplete final row is always horizontally centered while preserving uniform tile size.

Important transition examples:

```text
1 -> 1x1
2 -> 2x1
3-4 -> 2x2
5-6 -> 3x2
7-9 -> 3x3
10-12 -> 4x3
13-16 -> 4x4
```

The same algorithm is used regardless of whether the content is HID, AirPlay, or later WebCast.

## NR-M0.5 — FIFO admission and retention

Introduce separate policies for admission and retention.

Default:

```text
newest-wins
victim-selection = FIFO oldest presented session
replacement = in-place
retention = disconnect-oldest
```

When presentation is already full, the incoming session replaces only the selected victim's slot. All unaffected slots retain both their identity and physical geometry.

Optional retention:

```text
keep-standby
```

A displaced session is therefore normally terminated after replacement and its receiver/media resources released.

## NR-M0.6 — Audio presentation and mixing foundation

Introduce a protocol-neutral `AudioPresentationRuntime` rather than a single-purpose audio-focus abstraction.

Target modules:

```text
AudioPresentationRuntime
AudioMixPolicy
AudioInputRegistry
AudioMixer
AudioGainController
AudioOutput
```

The audio pipeline must be structurally multi-input capable even when the default product mode activates only one input.

Default product policy:

```text
mode = single-focus
```

`single-focus` intrinsically means:

```text
|audibleSet| <= 1
```

It must not carry redundant fields such as `maxMixInputs=1` or `followPresentation=true`.

The policy model must support:

```text
SingleFocus
MixPresented { optional limit, selection }
MixSelected  { limit }
```

Platform capability separately reports the validated maximum concurrent mix inputs; product policy must not reuse that capability value as behavior semantics.

Required behavior:

- mixer input eligibility is policy-driven, never inferred from protocol type or fixed slot index;
- per-session mute and gain are independent;
- master gain and basic clipping protection exist at the product output boundary;
- each session keeps source-local audio timing/discipline;
- the final mixed stream follows the product audio-output/device timeline;
- enabling multi-input mixing later must not require replacing the product audio pipeline shape.

## NR-M0.7 — Session/media failure isolation

Prove that lifecycle and recovery are session-local:

- disconnect one session without resetting others;
- decoder/backend failure for one session does not stop unrelated sessions;
- audio-path failure or recovery for one session does not reset unrelated audio inputs;
- replacement teardown cannot accidentally stop another slot;
- flow-control and timing state are per session where required.

## NR-M0.8 — AirPlay concurrency feasibility and multi-session integration

After HID multi-session semantics are stable, characterize UxPlay/AirPlay concurrency.

Do not assume one UxPlay runtime natively supports arbitrary simultaneous mirror sessions. The architecture must allow an AirPlay receiver manager to own multiple runtime/receiver instances if necessary.

Targets:

- prove at least two concurrent AirPlay sessions where platform/runtime permits;
- prove mixed HID + AirPlay presentation;
- adapt AirPlay decoded audio into the common audio-presentation boundary;
- keep AirPlay-specific limitations below the generic session/presentation/audio layers.

## NR-M0 exit criteria

At minimum:

- 16-session ingress architecture exists and is enforced;
- product presentation capacity is configurable without code-path forks;
- HID supports real multi-session operation;
- stable presentation slots exist;
- centered-final-row layout is deterministic;
- full-capacity FIFO replacement is in-place;
- displaced sessions default to disconnect;
- audio presentation is policy-driven and the runtime is multi-input capable;
- default `single-focus` behavior works without redundant capacity fields;
- session and audio-path failures are isolated;
- AirPlay concurrency behavior is characterized and integrated without changing generic presentation or audio semantics.

---

# NR0 — Unified Cast Runtime

## Goal

Generalize receiver/session lifecycle after NR-M0 has proven the semantics.

Replace the long-term role of the current single-active `CastSourceCoordinator` with protocol-neutral runtime ownership.

Target modules:

```text
CastRuntime
ReceiverRegistry
SessionRegistry
PresentationAdmissionPolicy
PresentationSlotManager
SessionRetentionPolicy
AudioPresentationRuntime
AudioMixPolicy
```

Receiver implementations become adapters/providers of sessions rather than owners of product presentation or audio behavior.

## Key work

- define common receiver contract;
- normalize connect/start/media-ready/stop/error lifecycle;
- normalize session status and capability reporting;
- make ControlPlane session-oriented rather than HID-vs-AirPlay-oriented;
- make audio policy and per-session audio state observable/configurable without protocol-specific branches;
- preserve privacy and stop semantics without preserving the single-active-source architecture;
- make capacity/profile configuration first-class and observable.

## NR0 exit criteria

Adding a new receiver family must not require adding protocol-specific branches to layout, slot replacement, retention, or audio-mixing policy logic.

---

# NR1 — Unified Presentation & Rendering

## Goal

Converge HID and AirPlay onto one NearCast-owned presentation/runtime model.

Today HID already flows through `MediaCore` / `MediaRenderHost`, while AirPlay still owns a UxPlay/GStreamer native window/audio path. NR1 removes protocol-owned product windows and converges decoded audio into the common product audio runtime.

Target direction:

```text
HID -------> media adapter --\
                             -> per-session media pipeline -> presentation surface --\
AirPlay ---> media adapter --/                                                -> compositor/window

HID decoded audio ------\
                         -> AudioPresentationRuntime -> AudioMixer -> AudioOutput
AirPlay decoded audio --/
```

## Key work

- define `PresentationSurface` contract;
- separate decode/render surface from product window ownership;
- support multiple session surfaces;
- introduce shared compositor/presentation target where needed for higher view counts;
- adapt AirPlay media output into the NearCast presentation path;
- adapt HID/AirPlay decoded audio into the same `AudioPresentationRuntime`;
- unify overlay, fullscreen/focus, mute, volume, audio policy, status, and stop behavior;
- retire AirPlay-owned product window/audio-output ownership as the normal path, retaining fallback only where explicitly necessary.

NR1 must preserve every NR-M0 invariant, including centered incomplete rows, FIFO in-place replacement, and policy-driven audio mixing.

## NR1 exit criteria

HID and AirPlay can coexist in the same multi-view layout and audio runtime without protocol-specific window ownership, layout behavior, or product-level audio-output ownership.

---

# NR2 — WebCast

## Goal

Use WebCast as the first truly new receiver family to validate the extensibility of NR-M0/NR0/NR1.

Suggested path:

```text
Browser
  -> pairing/signaling
  -> WebRTC
  -> WebCastReceiver
  -> media adapter
  -> common session/media/presentation/audio runtime
```

## Initial product scope

- Chrome/Edge class browser support;
- screen share first;
- LAN-first signaling/pairing;
- video required;
- audio supported after the base video path is stable;
- multiple simultaneous WebCast sessions up to configured capacity;
- mixed HID/AirPlay/WebCast layouts;
- WebCast decoded audio enters the same `AudioPresentationRuntime` and obeys the same audio policy;
- same FIFO replacement and retention policy as every other protocol.

## Architecture success criterion

WebCast integration must not require new protocol-specific layout algorithms, slot-replacement rules, product-window ownership, or product-level audio-mixing rules.

---

# Deferred after NR2

The following are intentionally not scheduled in this roadmap cycle:

- Miracast;
- Google Cast / Chromecast receiver work;
- DLNA/UPnP casting;
- AirPlay P2P;
- Linux/Android product convergence;
- advanced freeform layouts;
- advanced DSP beyond basic gain/mute/mixing/clipping protection;
- remote/internet WebCast relay beyond the initial product requirement.

They may be reconsidered only after NR2 is stable and product demand justifies a successor roadmap.

# Recommended execution order

```text
NR-M0.1  Session identity / registry
NR-M0.2  HID multi-ingress
NR-M0.3  Stable presentation slots
NR-M0.4  Parameterized centered grid
NR-M0.5  FIFO in-place replacement + retention policy
NR-M0.6  Audio presentation + mixing foundation
NR-M0.7  Failure isolation
NR-M0.8  AirPlay concurrency + mixed presentation/audio

NR0      Unified Cast Runtime
NR1      Unified Presentation & Rendering
NR2      WebCast
```

The design rule for this cycle is simple: session concurrency and product presentation/audio semantics are frozen first; protocol and renderer convergence happen on top of that foundation, not the other way around.
