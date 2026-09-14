# NearCast Roadmap

Last updated: 2026-09-14

This document is the current forward-looking roadmap for NearCast. The previous single-active-source roadmap has been preserved as `docs/ROADMAP_LEGACY_2026-07.md` for historical implementation context, but its single-active-source assumptions are superseded by the multi-session direction defined here and in `docs/architecture/MULTI_SESSION_PRESENTATION_ARCHITECTURE.md`.

## Scope

The current productization cycle ends at NR2.

```text
NR-M0  Parameterized Multi-Session Presentation Foundation
  -> NR0  Unified Cast Runtime
  -> NR1  Unified Presentation, Timing & Rendering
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
Presentation timing:                protocol-local recovery -> SessionTimeMapper -> shared running time
```

The presentation limit is a product/platform policy, not a separate code path. The same runtime must support, for example, a 4-view SKU and a 9-view SKU by changing capacity/profile configuration rather than changing layout or session architecture.

Audio follows the same principle: the default product policy is `single-focus`, which intrinsically permits at most one audible session, while the runtime architecture remains capable of multi-input mixing. Multi-audio behavior is selected by audio policy rather than by replacing the underlying audio pipeline.

Media timing follows a similar separation: each receiver retains its own source-clock/jitter/discontinuity recovery, then maps recovered session media time through a protocol-neutral `SessionTimeMapper` into one NearCast Presentation Running Time used by the shared presentation execution layer.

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
- the final mixed stream follows the product presentation/audio-output clock;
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
- characterize AirPlay source/session timing so NR0 can bind it to the common timing contract;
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
- AirPlay concurrency/timing behavior is characterized without changing generic presentation or audio semantics.

---

# NR0 — Unified Cast Runtime

## Goal

Generalize receiver/session lifecycle and the common media-time boundary after NR-M0 has proven the semantics.

Replace the long-term role of the current single-active `CastSourceCoordinator` with protocol-neutral runtime ownership.

Target modules:

```text
CastRuntime
ReceiverRegistry
SessionRegistry
SessionTimeMapper
PresentationAdmissionPolicy
PresentationSlotManager
SessionRetentionPolicy
AudioPresentationRuntime
AudioMixPolicy
```

Receiver implementations become adapters/providers of sessions and recovered session-local media timing rather than owners of product presentation, audio, or final scheduling behavior.

## Key work

- define common receiver contract;
- normalize connect/start/media-ready/stop/error lifecycle;
- define the `SessionTimeMapper` contract from recovered session media time to NearCast Presentation Running Time;
- keep protocol clock/jitter/discontinuity recovery below that mapping boundary;
- normalize session status and capability reporting;
- make ControlPlane session-oriented rather than HID-vs-AirPlay-oriented;
- make audio policy and per-session audio state observable/configurable without protocol-specific branches;
- preserve privacy and stop semantics without preserving the single-active-source architecture;
- make capacity/profile configuration first-class and observable.

## NR0 exit criteria

Adding a new receiver family must not require adding protocol-specific branches to layout, slot replacement, retention, audio-mixing policy, or product-level presentation-time semantics. A receiver may have a protocol-specific source clock, but it must expose recovered media timing through the common session-time boundary.

---

# NR1 — Unified Presentation, Timing & Rendering

## Goal

Converge HID and AirPlay onto one NearCast-owned presentation model and one logical shared presentation-time domain, with GStreamer as the preferred Windows media execution layer.

Today HID already flows through `MediaCore` / `MediaRenderHost`, while AirPlay still owns a UxPlay/GStreamer native window/audio path. NR1 removes protocol-owned product windows/output ownership and evolves the renderer into a shared `PresentationPipeline`.

Target direction:

```text
HID source time --------> HID timing recovery --------\
                                                   -> SessionTimeMapper -> Presentation Running Time
AirPlay source time ----> AirPlay timing recovery ---/
                                                        |
                                                        v
                                                PresentationPipeline
                                                (preferred: GStreamer)
                                                   /             \
                                                  /               \
                                     per-session video         per-session audio
                                             |                        |
                                             v                        v
                                      d3d11compositor             audiomixer
                                             |                        |
                                             v                        v
                                      VideoOutput                AudioOutput
```

The preferred shared GStreamer realization should use independently recoverable session branches (`SessionBin`s) inside one logical presentation graph rather than one complete product window/audio sink per protocol/session.

## Key work

- freeze three media-time domains: Source Time -> Session Media Time -> Presentation Running Time;
- define and implement `SessionTimeMapper` against the shared presentation clock;
- preserve HID `DevicePhaseMapper` / sample-count discipline as source/session-local timing machinery rather than global clock authority;
- adapt AirPlay recovered media timing into the same mapper contract;
- define one logical `PresentationPipeline` with one product scheduling clock/running-time domain;
- define independently addable/removable/recoverable `SessionBin` boundaries;
- ensure a single session decoder/timing failure does not require restarting the full presentation pipeline;
- define `PresentationSurface` / compositor input contract;
- separate decode/render surface from product window ownership;
- support multiple session surfaces;
- use a shared GPU compositor path on Windows, preferably retaining D3D11 surfaces through `d3d11compositor` where feasible;
- adapt HID/AirPlay decoded audio into the same `AudioPresentationRuntime` / mixer path;
- use a shared audio mixer/output path rather than per-protocol product audio sinks;
- make `GridLayoutEngine` geometry drive compositor slot/pad geometry without giving GStreamer layout-policy authority;
- implement FIFO in-place replacement as dynamic session-branch replacement without restarting unaffected branches;
- unify overlay, fullscreen/focus, mute, volume, audio policy, status, and stop behavior;
- retire AirPlay-owned product window/audio-output ownership as the normal path, retaining fallback only where explicitly necessary.

NR1 must preserve every NR-M0 invariant, including centered incomplete rows, FIFO in-place replacement, policy-driven audio mixing, and session-local recovery isolation.

## Timing invariants

```text
HID device cursor != global presentation clock
AirPlay/RTP clock != global presentation clock
future WebRTC RTP timestamp != global presentation clock
```

Each receiver recovers its own source/session timeline first. Only then does `SessionTimeMapper` map it into NearCast Presentation Running Time.

Within one session, audio and video preserve that sender's/content's A/V timing relationship. Across unrelated sessions, NearCast requires scheduling alignment to one presentation clock, not shared capture timestamps.

## NR1 exit criteria

HID and AirPlay can coexist in the same multi-view layout, shared presentation clock, compositor, and audio runtime without protocol-specific product-window ownership, layout behavior, product-level audio-output ownership, or competing product-level timing authorities.

A session may be added, replaced, removed, flushed, or recovered without restarting unaffected session branches or the full presentation graph.

---

# NR2 — WebCast

## Goal

Use WebCast as the first truly new receiver family to validate the extensibility of NR-M0/NR0/NR1, including the common media-time architecture.

Suggested path:

```text
Browser
  -> pairing/signaling
  -> WebRTC
  -> WebCastReceiver
  -> WebRTC/RTP jitter + reorder + clock recovery
  -> recovered WebRTC session media time
  -> SessionTimeMapper
  -> shared PresentationPipeline
       -> video compositor
       -> audio mixer
```

If GStreamer `webrtcbin` / RTP components are used, their RTP/RTCP/jitter recovery stays below the `SessionTimeMapper` boundary. NearCast must not rewrite raw RTP packet timestamps into product PTS before protocol timing recovery is complete.

## Initial product scope

- Chrome/Edge class browser support;
- screen share first;
- LAN-first signaling/pairing;
- video required;
- audio supported after the base video path is stable;
- multiple simultaneous WebCast sessions up to configured capacity;
- mixed HID/AirPlay/WebCast layouts;
- WebCast decoded audio enters the same `AudioPresentationRuntime` and obeys the same audio policy;
- WebCast video/audio participate in the same Presentation Running Time after WebRTC timing recovery;
- same FIFO replacement and retention policy as every other protocol.

## Architecture success criterion

WebCast integration must not require new protocol-specific layout algorithms, slot-replacement rules, product-window ownership, product-level audio-mixing rules, or a third product-level timing/rendering authority.

WebRTC may have protocol-specific RTP/RTCP clock recovery, but after that recovery it must enter the same `SessionTimeMapper`, shared compositor/mixer, and presentation clock used by HID and AirPlay.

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
NR-M0.8  AirPlay concurrency + mixed presentation/audio/timing characterization

NR0      Unified Cast Runtime + SessionTimeMapper contract
NR1      Shared Presentation Time + GStreamer PresentationPipeline
NR2      WebCast / WebRTC on the same timing and presentation runtime
```

The design rule for this cycle is simple: session concurrency and product presentation/audio semantics are frozen first; protocol timing is normalized at one explicit boundary; composition, mixing, and output then converge onto one shared presentation execution model rather than multiplying protocol-specific pipelines.
