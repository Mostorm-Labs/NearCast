# NearCast Roadmap

Last updated: 2026-11-05

This document is the current forward-looking roadmap for NearCast. The previous single-active-source roadmap is preserved as `docs/ROADMAP_LEGACY_2026-07.md` for historical implementation context, but its single-active-source assumptions are superseded by the multi-session direction defined here and in `docs/architecture/MULTI_SESSION_PRESENTATION_ARCHITECTURE.md`.

## Typed input / Touchback direction — 2026-11-05

The [Typed Input roadmap](implementation/TYPED_INPUT_ROADMAP.md) separates the
receiver's input event types from the sender's system output policy. Its first
delivery is typed Touch capture plus native, semantics-preserving injection.
It supersedes the old per-stream Touch/Mouse selection direction; mixed input
capture and explicit forced conversions follow in later milestones. This is
the approved product direction. R2 is now adopted as an unpublished development
contract; production capture/injection migration remains scheduled in TI-2/TI-3.

The [R2 protocol review](architecture/TYPED_INPUT_PROTOCOL_R2_REVIEW.md) covers
Touch samples of 7 bytes per contact, Mouse event records, control context and
complete AXTP framing. Protocol design includes both types; initial RX capture
remains Touch-only. Generated contracts and Runtime/Axent input codecs now use
R2; exact binding and evidence are in [TI-1 implementation](implementation/TI1_TYPED_INPUT_IMPLEMENTATION.md).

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
Presentation timing:                protocol-local recovery -> SessionTimeMapper -> absolute presentation-clock target
Windows media execution:            separate video/audio GstPipelines, each with its own base-time
```

The presentation limit is a product/platform policy, not a separate code path. The same runtime must support, for example, a 4-view SKU and a 9-view SKU by changing capacity/profile configuration rather than changing layout or session architecture.

Audio follows the same principle: the default product policy is `single-focus`, which intrinsically permits at most one audible session, while the runtime architecture remains capable of multi-input mixing. Multi-audio behavior is selected by audio policy rather than by replacing product-level audio semantics.

Media timing preserves protocol and pipeline boundaries. Each receiver retains its own source-clock/jitter/discontinuity recovery. `SessionTimeMapper` converts recovered session timing to an absolute presentation-clock target. Each product media pipeline then independently converts that target through its own current GstPipeline base-time. NearCast does not require audio and video pipelines to share a numeric PTS or base-time.

---

# NR-M0 — Parameterized Multi-Session Presentation Foundation

## Goal

Replace the current single-active-source assumption with a generic multi-session model before unifying protocol rendering.

NR-M0 establishes the invariants every later receiver family consumes.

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

The current HID timing pattern is a compatibility constraint, not temporary scaffolding:

```text
shared monotonic/GstSystemClock semantics
    -> per-session absolute target
    -> video GstPipeline own base-time -> video PTS
    -> audio GstPipeline own base-time -> audio PTS
```

Multi-session work must preserve `HidGstAudioClockDiscipline`, independent audio/video recovery anchors, safe video re-anchor, and branch-local queue/backpressure behavior.

## NR-M0.3 — Presentation slot model

Introduce stable `PresentationSlot` identity separate from session identity.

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

## NR-M0.5 — FIFO admission and retention

Introduce separate policies for admission and retention.

Default:

```text
newest-wins
victim-selection = FIFO oldest presented session
replacement = in-place
retention = disconnect-oldest
```

Optional retention:

```text
keep-standby
```

When presentation is full, only the selected victim's slot changes. Unaffected slots retain both identity and physical geometry.

## NR-M0.6 — Audio presentation and mixing foundation

Introduce a protocol-neutral `AudioPresentationRuntime`.

Target logical modules:

```text
AudioPresentationRuntime
AudioMixPolicy
AudioInputRegistry
AudioMixNode
AudioGainController
AudioOutput
```

The runtime must be multi-input capable even when the default product mode activates only one input.

Policy model:

```text
SingleFocus
MixPresented { optional limit, selection }
MixSelected  { limit }
```

`SingleFocus` intrinsically means `|audibleSet| <= 1` and carries no redundant mix-input limit.

Platform capability separately reports validated mix capacity.

Required behavior:

- mixer eligibility is policy-driven, never inferred from protocol type or fixed slot index;
- per-session mute/gain and master gain are supported;
- each session keeps source-local audio timing/discipline;
- encoded protocol media may remain encoded until its session audio branch decodes/normalizes it;
- the logical mixer consumes normalized PCM, not AAC/ALAC/Opus;
- enabling multi-input behavior later must not require changing product audio-policy semantics.

## NR-M0.7 — Session/media failure isolation

Prove that lifecycle and recovery are scoped correctly:

- disconnect one session without resetting others;
- one session decoder/backend failure does not stop unrelated sessions;
- one session audio timing/decode recovery does not reset unrelated audio inputs;
- one session video recovery does not restart the shared multi-session video pipeline;
- audio shared-output recovery does not restart video;
- video shared-output recovery does not restart audio;
- replacement teardown cannot stop another slot;
- flow-control and timing state are per session where required.

The current single-session HID implementation may reset its whole video or audio pipeline for a stream boundary because no unrelated session is present. NR-M0/NR1 must narrow those operations to the affected branch once the corresponding pipeline becomes multi-session shared.

## NR-M0.8 — AirPlay concurrency feasibility and multi-session integration

After HID multi-session semantics are stable, characterize UxPlay/AirPlay concurrency.

Do not assume one UxPlay runtime natively supports arbitrary simultaneous mirror sessions. The architecture may use multiple protocol runtime/receiver instances below the common session layer.

Targets:

- prove at least two concurrent AirPlay sessions where platform/runtime permits;
- prove mixed HID + AirPlay presentation;
- adapt AirPlay media into common presentation/audio boundaries;
- characterize AirPlay timing for the common absolute-clock-target contract;
- keep AirPlay-specific limitations below generic presentation/audio policy.

## NR-M0 exit criteria

At minimum:

- 16-session ingress architecture exists and is enforced;
- product presentation capacity is configurable without code-path forks;
- HID supports real multi-session operation;
- current HID A/V timing discipline has not regressed;
- stable presentation slots and centered-final-row layout are deterministic;
- full-capacity FIFO replacement is in-place;
- displaced sessions default to disconnect;
- audio presentation is policy-driven and multi-input capable;
- session and media-path failures are isolated;
- AirPlay concurrency/timing is characterized without changing generic semantics.

---

# NR0 — Unified Cast Runtime

## Goal

Generalize receiver/session lifecycle and the common media-time boundary after NR-M0 proves the semantics.

Replace the long-term role of the current single-active `CastSourceCoordinator` with protocol-neutral runtime ownership.

Target modules:

```text
CastRuntime
ReceiverRegistry
SessionRegistry
SessionTimeMapper
PresentationClockDomain
PresentationAdmissionPolicy
PresentationSlotManager
SessionRetentionPolicy
AudioPresentationRuntime
AudioMixPolicy
```

Receiver implementations become adapters/providers of sessions and recovered session-local media timing rather than owners of product presentation, audio policy, or final output behavior.

## Key work

- define common receiver contract;
- normalize connect/start/media-ready/stop/error lifecycle;
- define `SessionTimeMapper` from recovered session timing to an absolute `PresentationClockTarget`;
- keep protocol clock/jitter/discontinuity recovery below that boundary;
- keep GstPipeline base-time below the product timing boundary;
- normalize session status and capability reporting;
- make ControlPlane session-oriented instead of HID-vs-AirPlay-oriented;
- make audio policy/per-session audio state observable without protocol branches;
- preserve privacy and stop semantics without preserving the single-active-source architecture;
- make capacity/profile configuration first-class and observable.

## NR0 exit criteria

Adding a receiver family must not require protocol-specific branches in layout, slot replacement, retention, audio policy, or product timing authority. A receiver may have a protocol-specific source clock, but it exposes recovered timing through the common mapper boundary.

---

# NR1 — Unified Presentation, Timing & Rendering

## Goal

Converge HID and AirPlay onto one NearCast-owned presentation model while preserving separate video/audio product pipelines and their independent base-times. GStreamer remains the preferred Windows media execution layer.

Today HID already flows through `MediaCore` / `MediaRenderHost`, while AirPlay still owns a UxPlay/GStreamer native window/audio path. NR1 removes protocol-owned product window/output ownership and generalizes the proven HID split-pipeline clock model for multi-session composition and mixing.

Target direction:

```text
HID source time --------> HID timing recovery --------\
AirPlay source time ----> AirPlay timing recovery -----+-> SessionTimeMapper
future WebRTC ----------> protocol timing recovery ----/          |
                                                                 v
                                                   absolute PresentationClockTarget
                                                                 |
                                       +-------------------------+-------------------------+
                                       |                                                   |
                                       v                                                   v
                            VideoPresentationPipeline                         AudioPresentationPipeline
                            own GstPipeline/base-time                         own GstPipeline/base-time
                                       |                                                   |
                              per-session video                                       per-session audio
                                       |                                                   |
                              d3d11compositor                                          AudioMixNode
                                       |                                                   |
                                  VideoOutput                                           AudioOutput
```

The two product pipelines may use the same `GstSystemClock`, but each independently converts the absolute target through its own base-time. Raw audio/video PTS equality across the pipelines is neither expected nor required.

## Key work

- freeze Source Time -> Recovered Session Media Time -> absolute PresentationClockTarget -> pipeline-local running-time/PTS;
- preserve HID `HidGstSessionClock` semantics as the reference absolute-target/base-time pattern;
- preserve `HidGstAudioClockDiscipline`, sample-count PLL, source-silence rephase, and safe video re-anchor;
- adapt AirPlay recovered timing into the same absolute-target contract;
- define separate `VideoPresentationPipeline` and `AudioPresentationPipeline` lifecycle/failure domains;
- define independently addable/removable/recoverable per-session video and audio bins;
- make session-local recovery branch-scoped once a media pipeline contains multiple sessions;
- define `PresentationSurface` / compositor input contract;
- separate decode/render surfaces from product window ownership;
- use a shared GPU compositor path on Windows, preferably retaining D3D11 surfaces where feasible;
- adapt all audible sessions into the same audio presentation runtime and physical output;
- make `GridLayoutEngine` geometry drive video compositor geometry without giving GStreamer policy authority;
- implement FIFO in-place replacement using an absolute cutover clock target independently mapped by both media pipelines;
- keep video-pipeline, audio-pipeline, and common-clock recovery scopes distinct;
- unify overlay, fullscreen/focus, mute, volume, audio policy, status, and stop behavior;
- retire AirPlay-owned product window/audio-output ownership as the normal path, retaining fallback only where explicitly necessary.

NR1 must preserve every NR-M0 invariant, including HID single-session A/V behavior, centered incomplete rows, FIFO in-place replacement, policy-driven audio mixing, and failure isolation.

## Timing invariants

```text
HID device cursor != global presentation clock
AirPlay/RTP clock != global presentation clock
future WebRTC RTP timestamp != global presentation clock
video GstPipeline base-time != audio GstPipeline base-time
video raw PTS need not equal audio raw PTS
```

Each receiver recovers its own source/session timeline first. `SessionTimeMapper` then chooses an absolute presentation-clock target. Each GstPipeline maps that target through its own base-time.

Within one session, audio and video preserve that sender's/content's A/V relationship during continuous operation and re-establish a bounded live relationship after explicit branch recovery. Across unrelated sessions, NearCast imposes no content A/V synchronization requirement.

## NR1 exit criteria

HID and AirPlay can coexist in the same multi-view product presentation model, video compositor, and audio runtime without protocol-specific product-window ownership, layout behavior, audio-output ownership, or competing timing authorities.

A session may be added, replaced, removed, flushed, or recovered without restarting unrelated session branches. An audio shared-output failure may recover without restarting video, and a video shared-output failure may recover without restarting audio.

Single-session HID must not regress because of duplicate latency budgets, cross-pipeline PTS unification, loss of `HidGstAudioClockDiscipline`, or replacement of branch-local recovery with a global reset.

---

# NR2 — WebCast

## Goal

Use WebCast as the first new receiver family to validate NR-M0/NR0/NR1 extensibility and the common timing architecture.

Suggested path:

```text
Browser
  -> pairing/signaling
  -> WebRTC
  -> WebCastReceiver
  -> WebRTC/RTP jitter + reorder + clock recovery
  -> recovered WebRTC session timing
  -> SessionTimeMapper
  -> absolute PresentationClockTarget
  -> VideoPresentationPipeline / AudioPresentationPipeline
```

If GStreamer `webrtcbin` / RTP components are used, their RTP/RTCP/jitter recovery stays below the `SessionTimeMapper` boundary. NearCast must not rewrite raw RTP packet timestamps into product PTS before protocol timing recovery completes.

Protocol helper GstPipelines are allowed below the adapter boundary; they are not product presentation pipelines and may not make their latency/base-time the timing authority for HID or AirPlay.

## Initial product scope

- Chrome/Edge class browser support;
- screen share first;
- LAN-first signaling/pairing;
- video required;
- audio supported after the base video path is stable;
- multiple simultaneous WebCast sessions up to configured capacity;
- mixed HID/AirPlay/WebCast layouts;
- WebCast audio obeys the same `AudioPresentationRuntime` policy;
- same FIFO replacement and retention policy as every other protocol;
- WebRTC network jitter and NearCast post-recovery presentation lead are separately observable and never double-counted.

## Architecture success criterion

WebCast integration must not require new protocol-specific layout algorithms, slot-replacement rules, product-window ownership, product audio-policy rules, or another product timing authority.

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

NR0      Unified Cast Runtime + SessionTimeMapper absolute-target contract
NR1      Split video/audio Presentation Pipelines + common presentation clock semantics
NR2      WebCast / WebRTC on the same product presentation runtime
```

The design rule for this cycle is simple: freeze session concurrency and product presentation/audio semantics first; normalize protocol timing at one explicit recovered-media boundary; schedule live media by absolute presentation-clock targets; then let each independently recoverable media pipeline translate those targets through its own base-time. Composition and mixing converge at the product media-type level without recreating protocol-specific output stacks.
