# NC-MSP-05 Implementation Context

Task: Two-View Shared Presentation
Trusted predecessor: NC-MSP-04 P34 PASS at `ef2b0736568adc05d73f3ead78037624edf74ace`.

## Current repository reality

NC-MSP-04 already provides multiple independent Axent-backed HID receiver/session projections feeding one shared `HidConcurrentPresentationRuntime`. The runtime owns one `VideoPresentationPipeline`, one `AudioPresentationPipeline`, and one presentation clock domain. `HidReceiverProvider` keeps per-session bounded ingress, and HID-vs-AirPlay product arbitration can quiesce all Unified HID projections without disconnecting their Axent sessions.

The semantic layer is already partly capacity-generic: `PresentationAdmissionPolicy`, `PresentationSlotManager`, `PresentationCutoverCoordinator`, and `GridLayoutEngine` support stable slots and generic capacity values. The current runtime still constructs its coordinator with capacity 1, exposes a singular presented session, and activation logic assumes one committed occupant.

`ProductPresentationPipeline` already owns one shared `d3d11compositor` for video or `audiomixer` for audio, supports multiple branch objects, and enables `ignore-inactive-pads` when available. It does not yet expose the product controls needed to bind committed video slots to compositor-pad geometry or apply `AudioMixPolicy::SingleFocus` across two ready audio branches.

## First incomplete boundary

Multiple receiver sessions can stay alive, but presentation control still collapses them to capacity one. There is no final path from two committed `PresentationSlot` occupants to two simultaneously active compositor branches with stable geometry, and no shared-audio binding from `AudioMixPolicy::SingleFocus` to two ready/presented audio branches.

## Implementation target

Raise only the non-default Unified implementation path to configured capacity two while preserving capacity one as the default Unified configuration. Reuse the NC-MSP-04 provider/session collection and the single shared video/audio product pipelines.

For video, two sessions may be Presented concurrently. One-to-two attach uses `GridLayoutEngine`; full-capacity replacement uses FIFO and exact victim-slot reuse; geometry updates are serialized through graph control; unaffected slot identity/geometry stays stable. A stalled/inactive/full branch cannot make the healthy branch wait or trigger an ordinary whole-pipeline rebuild.

For audio, two ready/presented branches may coexist but default `SingleFocus` keeps at most one audible. Focus changes recompute audio participation only and never change video slots. Multi-audible modes are out of scope.

For lifecycle, branch detach/EOS/recovery remains branch-local; shared product EOS/rebuild is not an ordinary session operation. Per-media service is bounded-fair and skips blocked branches. Preserve NC-MSP-04 AirPlay takeover quiesce semantics and scoped receiver/session/track/pipeline/slot fences.

## Qualification boundary

Q1, Q2, and Q3 do not block P31/P32/P34 implementation closure. The canonical W2 synthetic/integration bundle is non-promotional. Product-visible two-view and `validatedVideoPresentationCapacity=2` remain forbidden until P20 Gate C / Q3 passes, including prerequisite physical multi-device evidence and target-profile W2 resource/isolation evidence.

## First P32 action

Resolve repository/package identity and anchor ancestry, then run `ImplementationDesignPreflight`. Before mutation it must map capacity-one assumptions to two committed slots; slot commit to `GridLayoutEngine` and compositor geometry; SingleFocus to audio branch participation; inactive/stalled/WouldBlock handling and bounded-fair service; branch-local EOS/recovery; NC-MSP-04 provider/AirPlay quiesce preservation; and the exact W2 evidence surface. `unresolved_semantic_decisions` must be empty. If a required choice is not frozen by P14-P20/P30, fail closed rather than inventing product semantics.
