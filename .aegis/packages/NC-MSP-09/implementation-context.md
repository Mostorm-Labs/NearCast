# NC-MSP-09 Implementation Context

Task: W16 Characterization / Optional Promotion
Trusted predecessor: NC-MSP-08 P34 PASS at `6411b524639b9db0ee91f114855618914d7184ac`.

## Current repository reality

The generic semantic layer already reaches the architecture hard limit:
- PresentationCapability::kSoftwareHardLimit is 16.
- GridLayoutEngine deterministically supports active counts 1..16 and fails above 16.
- admission/FIFO/slot behavior is capacity-parameterized.
- ProductPresentationPipeline uses round-robin eligible-branch service and exposes serviceCount, lastServiceSequence, skipped-full and maximumEligibleServiceGap.
- NC-MSP-06/07/08 recovery/liveness/control-under-load semantics are already present.

The first W16 blockers are explicit execution/evidence ceilings:
- HidConcurrentPresentationRuntime::Start rejects presentationCapacity > 9.
- ParseUnifiedPresentationCapacity recognizes 1/2/4/9 but not 16.
- Invoke-NearCastPresentationVerification.ps1 includes W16 in ValidateSet but excludes it from the implemented scenario set and therefore returns scenario-not-implemented.
- W4/W9 synthetic/gate logic selects only 4 or 9.
- Churn TargetCapacity accepts only 4 or 9.
- the hosted workflow emits W4/W9 and Churn4/Churn9 but no W16/Churn16 artifact.
- the native feeder regression invokes capacity 4 and 9, not 16.
- shipped UnifiedPresentationCapabilities remains a lower validated capacity and must not be raised by this package.

## Characterization target

W16 is the final software-hard-limit rung and remains non-default characterization:
- one shared VideoPresentationPipeline;
- one shared AudioPresentationPipeline;
- one PresentationClock;
- one product surface;
- sixteen stable slots in deterministic 4x4 geometry;
- seventeenth candidate uses FIFO and exact victim-slot reuse;
- SingleFocus remains at most one audible;
- failure-domain and common-clock semantics remain unchanged.

A real target profile does not need to pass Q16 for NC-MSP-09 implementation closure. If later W16 qualification lacks quality/headroom/resource stability, the correct product result is to keep the highest passed lower rung.

## Fairness/control target

At sixteen continuously queued eligible branches, the frozen service-order bound is <=15 successful services of other eligible branches between successful service opportunities for any branch. A full/WouldBlock branch is skipped.

Continuous sixteen-branch media load must not starve seventeenth-session cutover, branch recovery, shared-media recovery or their graph-control transactions.

## Verification surface

P32 must:
- make `-Scenario W16` executable with synthetic KnownPass/KnownFail and no-input fail-closed behavior;
- extend Churn `-TargetCapacity` to 4/9/16 while keeping default 4;
- make `-Scenario Churn -TargetCapacity 16` produce capacity-sixteen characterization/resource evidence;
- add exact hosted W16 and Churn16 bundles;
- preserve W9/Churn9/W4/Churn4/W2/Recovery and `promotional=false`.

Synthetic evidence proves implementation/calculator behavior only.

## Qualification boundary

Q16 is later Gate D review work and requires applicable lower-rung promotion prerequisites plus a target-profile W16 run using the real/faithful decoder+D3D11+compositor path, visible/session isolation and sampled same-session A/V, bounded queues/fairness, cutover/recovery, no decoder/device instability, DXGI <=80%, approximately >=20% bottleneck CPU/GPU headroom, >=60 minutes long-run/churn, >=100 attach/detach transactions and durable capability-profile binding.

Q16 FAIL/BLOCKED_ENVIRONMENT is an acceptable later characterization outcome and must not cause a hidden alternate architecture.

## First P32 action

Resolve repository/package identity and confirm `6411b524639b9db0ee91f114855618914d7184ac` is an ancestor of the execution ref. Validate every package-local hash.

Run the frozen RED precondition before production mutation:
1. parser does not recognize 16;
2. runtime rejects presentationCapacity=16;
3. canonical W16 exits scenario-not-implemented;
4. Churn TargetCapacity=16 is rejected.

Then run ImplementationDesignPreflight. It must map W9 ceilings, existing generic 16-capacity semantic support, 4x4/seventeenth-session flow, <=15 fairness/control-under-load oracle, sixteen-input SingleFocus, W16 recovery, W16/Churn16 evidence schemas, predecessor liveness protections and characterization-vs-Q16 boundary. If W16 requires ownership redesign, Legacy timing/PLL changes, Axent ownership changes, a new rung above 16 or Verification threshold changes, fail closed rather than redesigning Authority.
