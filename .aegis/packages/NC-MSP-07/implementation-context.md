# NC-MSP-07 Implementation Context

Task: W4 Enablement and Capacity Promotion Support
Trusted predecessor: NC-MSP-06 P34 PASS_WITH_FINDINGS at `66ff7dbfeda9277bc5c03df2c26a7c265087e16d`.

## Current repository reality

The predecessor already has a generic multi-slot semantic layer, GridLayoutEngine support up to the software hard limit (16), PresentationCapability fail-closed clamp semantics, one shared video pipeline, one shared audio pipeline, stable FIFO slot reuse, SingleFocus, branch/shared-media recovery supervision and stale-fence shutdown protection.

The first W4 blockers are implementation/evidence gates rather than architecture:
- HidConcurrentPresentationRuntime::Start currently rejects presentationCapacity > 2.
- EmbeddedAxentSource's NEARCAST_HID_PRESENTATION_CAPACITY parser accepts only 1 or 2.
- the canonical verification harness implements Capacity1Concurrent, W2 and Recovery but not W4/Churn qualification surfaces.
- ProductPresentationPipeline already schedules eligible branches in round-robin opaque-id order, but BranchSnapshot/evidence does not yet expose a complete last-service/max-service-gap diagnostic needed to make the P20 W4 fairness bound independently reconstructable.
- the NC-MSP-06 Recovery evidence manifest defaulted configured/input/presented counts to one even though its event stream described two sessions; P34 classified this as non-blocking hardening. W4 requires this metadata derivation to become exact.
- UnifiedPresentationCapabilities still reports a lower shipped validated capacity. That must not be raised to four by this implementation package.

## W4 semantic target

Capacity four is a rung increase, not a topology change:
- one shared VideoPresentationPipeline;
- one shared AudioPresentationPipeline;
- one PresentationClock;
- one product surface;
- four stable presentation slots;
- deterministic 2x2 geometry at exactly four occupied slots;
- fifth media-ready candidate uses FIFO and the exact victim slot;
- SingleFocus stays at most one audible;
- branch/shared recovery semantics from NC-MSP-06 are unchanged.

## Fairness oracle

The existing feeder is round-robin over eligible queued branch IDs. At four continuously queued eligible branches, a branch must receive service after at most three successful services of other eligible branches. W4 evidence must expose enough per-branch service ordering to reconstruct this bound. A branch that is empty, inactive or rejected with WouldBlock cannot stall unrelated feeder progress.

## Evidence boundary

P32 must add W4 and Churn to the canonical harness and test both with deterministic KnownPass/KnownFail fixtures. These implementation artifacts remain promotional=false.

Actual Gate D Q4 is later and target-profile specific. It requires real/deterministic-replay W4 on the same decoder/D3D11/compositor path, >=10 minute capacity evidence, >=60 minute long-run/churn, >=100 attach/detach transactions, DXGI CurrentUsage <=80% of Budget, approximately >=20% sustained bottleneck-resource headroom, and durable capability-profile binding. P32 must not fabricate these values or publish validatedVideoPresentationCapacity=4.

## First P32 action

Resolve repository/package identity and confirm `66ff7dbfeda9277bc5c03df2c26a7c265087e16d` is an ancestor of the execution ref. Run ImplementationDesignPreflight before source mutation. It must enumerate hard-coded capacity-two gates, W4 admission/layout/replacement flow, scheduler instrumentation and <=3 service-gap oracle, four-input SingleFocus, W4 recovery scaling, W4/Churn evidence schema/calculators and configured-versus-validated capacity boundary. If satisfying W4 requires a new presentation ownership model, Legacy timing/PLL changes, Axent ownership changes, or a Verification threshold change, fail closed instead of redesigning Authority.
