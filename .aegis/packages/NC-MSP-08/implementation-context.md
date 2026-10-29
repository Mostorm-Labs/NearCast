# NC-MSP-08 Implementation Context

Task: W9 Enablement and Capacity Promotion Support
Trusted predecessor: NC-MSP-07 P34 PASS_WITH_FINDINGS at `851431a9b7740b5f447e7703f580e0240133db0a`.

## Current repository reality

The semantic/product layer is already generic beyond W4:
- PresentationCapability has a software hard limit of 16.
- GridLayoutEngine deterministically lays out counts 1 through 16.
- admission/slot/FIFO logic is capacity-parameterized.
- ProductPresentationPipeline uses a round-robin eligible-branch feeder and exposes per-branch serviceCount, lastServiceSequence, skipped-full and maximumEligibleServiceGap diagnostics.
- NC-MSP-06/07 shared-pipeline recovery can reattach the current branch set.
- NC-MSP-07 fixed an appsrc ALLOCATION-query / queue/shared-mixer branch-teardown liveness race. That fix is trusted predecessor behavior.

The first W9 blockers are explicit execution/evidence ceilings:
- HidConcurrentPresentationRuntime::Start rejects presentationCapacity > 4.
- ParseUnifiedPresentationCapacity accepts only 1/2/4, so NEARCAST_HID_PRESENTATION_CAPACITY cannot select 9.
- Invoke-NearCastPresentationVerification.ps1 lists W9 in ValidateSet but immediately returns scenario-not-implemented because W9 is not in the implemented scenario set.
- W4 synthetic/gate logic is hard-coded to capacity 4 / five inputs / fairness gap 3.
- Churn is hard-coded to configured capacity 4 and five inputs.
- the hosted workflow generates W4 and capacity-four Churn but no W9/capacity-nine Churn artifact.
- shipped UnifiedPresentationCapabilities still reports validatedVideoPresentationCapacity=1. NC-MSP-08 must not raise it.

## W9 semantic target

W9 is a rung increase, not a topology change:
- one shared VideoPresentationPipeline;
- one shared AudioPresentationPipeline;
- one PresentationClock;
- one product surface;
- nine stable slots in deterministic 3x3 geometry;
- tenth media-ready candidate replaces the FIFO victim in the exact victim slot;
- SingleFocus remains at most one audible;
- branch/shared/common-clock recovery semantics remain unchanged.

## Fairness/control target

The current feeder scans eligible branches in round-robin opaque-id order. With nine continuously queued eligible branches, the frozen service-order bound is <=8 successful services of other eligible branches between successful service opportunities for any one branch.

A full/WouldBlock branch is skipped. W9 must also prove that sustained media arrival does not starve graph-control work: tenth-session cutover and recovery/control transactions must complete while unrelated branches continue.

## Verification surface

P32 must:
- make `-Scenario W9` executable with synthetic KnownPass/KnownFail and exact-run artifact generation;
- add a stable optional `-TargetCapacity` parameter to Churn, supporting 4 and 9 and defaulting to 4;
- make `-Scenario Churn -TargetCapacity 9` produce capacity-nine resource/churn evidence;
- preserve all predecessor W4/W2/Recovery/capacity-four Churn semantics and `promotional=false`.

Synthetic evidence proves the implementation/calculator surface only.

## Qualification boundary

Q4 is not required for NC-MSP-08 implementation closure, but Q4 is a prerequisite for Q9 product promotion.

Q9 remains a later Gate D decision. It requires target-profile W9 using the real/faithful decoder+D3D11+compositor path, visible/session isolation and sampled same-session A/V, bounded queues/fairness, cutover/recovery, no decoder/device instability, DXGI <=80%, approximately >=20% bottleneck CPU/GPU headroom, >=60 minutes long-run/churn, >=100 attach/detach transactions and durable capability-profile binding. P32 must not fabricate these observations or publish validated capacity nine.

## First P32 action

Resolve repository/package identity and confirm `851431a9b7740b5f447e7703f580e0240133db0a` is an ancestor of the execution ref. Validate every local package hash.

Run the frozen RED precondition before production mutation:
1. W9 parser/rung is unavailable on the predecessor.
2. presentationCapacity=9 is rejected by the runtime.
3. the canonical W9 verification scenario exits as not implemented.

Then run ImplementationDesignPreflight. It must map the W4 ceilings, nine-slot/tenth-session flow, <=8 fairness/control-under-load oracle, nine-input SingleFocus, W9 recovery reattachment, W9/TargetCapacity=9 Churn evidence schemas, predecessor liveness protection and configured-versus-validated/Q4-versus-Q9 boundary. If W9 requires ownership redesign, Legacy timing/PLL changes, Axent ownership changes, W16 enablement or Verification threshold changes, fail closed instead of redesigning Authority.
