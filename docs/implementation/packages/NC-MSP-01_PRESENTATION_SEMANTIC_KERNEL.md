# NC-MSP-01 — Presentation Semantic Kernel

Status: P31 MATERIALIZED EXECUTION PACKAGE / READY_FOR_P32
Last updated: 2026-09-15
Process profile: Aegis Standard
Stage owner: `aegis-implementation`
Execution surface after P31: `CODE_EXECUTION`
Preferred executor: Codex
Execution authority mode: `remote`

---

## 1. Package identity

```yaml
task_id: NC-MSP-01
name: Presentation Semantic Kernel
repository:
  provider: github
  full_name: Mostorm-Labs/NearCast
source_control_branch_at_packaging: codex/nc-msp-01-presentation-semantic-kernel
execution_ref: codex/nc-msp-01-presentation-semantic-kernel
package_path: docs/implementation/packages/NC-MSP-01_PRESENTATION_SEMANTIC_KERNEL.md
process_profile: Standard
stage: P31
status: READY_FOR_P32
execution_authority_mode: remote
```

The exact `package_ref` / `package_materialization_ref` is the immutable GitHub commit that materializes this P31 file. The control-plane handoff MUST carry that exact commit. P32 must not infer package identity from a floating branch HEAD.

---

## 2. Repository task anchor and predecessor Gate

```yaml
task_anchor:
  revision: d82d77ed7846c372a178487e9a97a083ee57e83b
  relation: ancestor
resume_cursor: null
```

`d82d77ed7846c372a178487e9a97a083ee57e83b` is the accepted NC-MSP-00 repaired result revision and the HEAD of `codex/nc-msp-00-verification-foundation` at P31 packaging time.

The governing predecessor state accepted by the control plane is:

```yaml
predecessor_gate:
  task: NC-MSP-00
  name: Presentation Verification Foundation
  p34: PASS
  result_revision: d82d77ed7846c372a178487e9a97a083ee57e83b
  hosted_run:
    run_id: 34986190487
    job_id: 104438775251
    artifact_id: 10404341520
    artifact_name: NearCast-presentation-verification-d82d77ed7846c372a178487e9a97a083ee57e83b
    artifact_digest: sha256:c568f4264d1c32fe3098a68333c0963b44343100320d1bdc1b1007392fb3a414
```

The task anchor is a trusted ancestry baseline, not a historical-HEAD equality requirement. A valid descendant is acceptable after reconciliation.

Fresh physical W0/Q0 is **not** an entry dependency for NC-MSP-01. It remains a separate qualification milestone and is required before Q1/W1 comparative qualification, not before this deterministic semantic-kernel implementation.

---

## 3. Exact Current Authority / Trusted Basis

All implementation Authority below is read against the accepted task anchor revision:

```text
Mostorm-Labs/NearCast@d82d77ed7846c372a178487e9a97a083ee57e83b
```

### 3.1 Architecture Authority

| Stage | Path | Blob SHA |
| --- | --- | --- |
| P14 | `docs/architecture/MULTI_SESSION_PRESENTATION_ARCHITECTURE.md` | `a28d0531d0f5843307843d16d84f9e0c3c2248ee` |
| P15 | `docs/architecture/MULTI_SESSION_PRESENTATION_MODULE_DESIGN.md` | `4081aaa1e1c4a58d82a0b327a809adf6a4143f26` |
| P16 | `docs/architecture/MULTI_SESSION_PRESENTATION_RUNTIME_DATA_FLOW.md` | `869a733d6b1a17db4285308084ff973cae13e0bf` |
| P17 | `docs/architecture/MULTI_SESSION_PRESENTATION_PLATFORM_CONTRACT.md` | `e75602be4d78afea3ab61256551062274dd0aa18` |
| P18 | `docs/architecture/MULTI_SESSION_PRESENTATION_ENGINEERING_OPTIMIZATION.md` | `1485d8b5c824e6c82d860169db14d54475908f90` |

### 3.2 Verification Authority

```yaml
verification_spec:
  repository: Mostorm-Labs/NearCast
  revision: d82d77ed7846c372a178487e9a97a083ee57e83b
  path: docs/verification/MULTI_SESSION_PRESENTATION_VERIFICATION_DESIGN.md
  blob_sha: d8a229b1e44be23fcea27ad76f8067a74157804e
  primary_domain:
    - V0
  qualification_domains_not_required_for_this_slice:
    - V1
    - V2
    - V3
    - V4
    - V5
```

P20 requires deterministic oracles for logic that can be proved without a GPU/GStreamer graph. Physical W0 is blocking for W1 comparative qualification, not for this V0 semantic-kernel slice.

### 3.3 P30 implementation plan

```yaml
implementation_plan:
  repository: Mostorm-Labs/NearCast
  revision: d82d77ed7846c372a178487e9a97a083ee57e83b
  path: docs/implementation/MULTI_SESSION_PRESENTATION_IMPLEMENTATION_PLAN.md
  blob_sha: 08871ce356a23a79a47a89c97c09ec3018b5e861
  slice: NC-MSP-01
```

### 3.4 Existing implementation reality consulted, not new Authority

The current HID absolute-target behavior is implemented by:

```text
src/media/gstreamer/HidGstSessionClock.h
blob: caa9161211a2dfb83c2250817ba08d749841c4cc
```

The current deterministic regression oracle includes:

```text
tests/hid_gst_split_policy_test.cpp
blob: 592482a9774ce27abad9c84acf96b193bed9152e
```

Important retained behavior includes:

- HID applies the configured 300 ms presentation lead once when establishing the session absolute target;
- audio/video may map the same absolute presentation domain through different pipeline base-times;
- numeric pipeline-local PTS need not be equal;
- stale session/lifecycle identity fails closed.

NC-MSP-01 generalizes these semantics into protocol/framework-neutral contracts. It must not mutate the existing LegacySplit HID implementation.

---

## 4. Purpose

NC-MSP-01 implements the framework-neutral product semantics that later Windows/GStreamer and receiver integrations consume.

This slice establishes independently testable contracts for:

1. presentation/session/track/fence value types;
2. session-time to absolute presentation-clock mapping;
3. pipeline-local time conversion algebra without a Gst dependency;
4. deterministic admission and committed-admission FIFO ordering;
5. stable slot reservation/commit/cancel behavior;
6. centered grid geometry;
7. pre-commit-safe cutover transaction semantics;
8. product audio participation policy;
9. capability/profile clamping that cannot exceed evidence-backed capacity;
10. fail-closed stale generation/fence acceptance.

The result must be suitable for later NC-MSP-02/03/04 consumption without redesigning these product semantics.

---

## 5. Frozen non-goals

NC-MSP-01 MUST NOT:

- create, link, configure, or mutate any Gst element;
- include GStreamer headers in `src/presentation/`;
- include Axent headers or call Axent from `src/presentation/`;
- modify `EmbeddedAxentSource.cpp`;
- modify `GStreamerSplitBackend.cpp` or the current LegacySplit renderer/output path;
- modify `HidGstSessionClock`, `HidGstAudioClockDiscipline`, or existing HID queue/recovery policy;
- add another generic 300 ms presentation delay;
- change the product default execution profile from LegacySplit;
- enable UnifiedPresentation for real HID sessions;
- enable multi-view or publish a higher capacity;
- create a temporary `RenderArbiter` authority;
- collect or claim Fresh physical W0/Q0, W1, Capacity1Concurrent, W2, W4, W9, or W16 qualification;
- change P14-P20 authority to fit implementation convenience.

If a required semantic decision cannot be resolved from the frozen Authority, P32 returns an Authority blocker instead of inventing behavior.

---

## 6. Frozen obligation set

```yaml
obligation_set:
  id: NC-MSP-01-P20-V0-v1
  obligations:
    - id: MSP01-O01
      requirement: framework-neutral-presentation-value-contracts
      authority_binding: P15-sections-5-7-8-9-10-17-19
      oracle: deterministic compile/runtime tests
      evidence_required: blocking

    - id: MSP01-O02
      requirement: absolute-target-to-independent-pipeline-time-algebra
      authority_binding: P15-sections-9-10; P16-sections-6-and-11; P18-sections-3-and-11
      oracle: same absolute target mapped against distinct base-times reconstructs the intended target
      evidence_required: blocking

    - id: MSP01-O03
      requirement: no-duplicated-generic-hid-presentation-lead
      authority_binding: P15-SessionTimeMapper-invariant-7; P18-sections-3-and-11
      oracle: generic mapper/adapter adds no hidden fixed 300ms offset and preserves explicit caller-provided anchor semantics
      evidence_required: blocking

    - id: MSP01-O04
      requirement: stale-generation-and-fence-fail-closed
      authority_binding: P15-section-17
      oracle: stale applicable session/track/pipeline/slot generations are rejected independently
      evidence_required: blocking

    - id: MSP01-O05
      requirement: committed-admission-fifo-and-exact-victim-slot-reuse
      authority_binding: P15-sections-18-19; P16-sections-7-9
      oracle: FIFO victim uses committed presentation admission order, replacement reserves victim exact slot, unaffected slots retain identity
      evidence_required: blocking

    - id: MSP01-O06
      requirement: centered-incomplete-final-grid-row
      authority_binding: P15-section-20; P30-NC-MSP-01
      oracle: deterministic layout tests across representative 1-16 counts including centered incomplete rows
      evidence_required: blocking

    - id: MSP01-O07
      requirement: cutover-precommit-safety-and-token-validation
      authority_binding: P15-section-21; P16-sections-3-7-8-9
      oracle: victim remains logically presented until commit; cancel/failure before commit preserves occupant; stale expected slot generation cannot commit
      evidence_required: blocking

    - id: MSP01-O08
      requirement: single-focus-at-most-one-audible-session
      authority_binding: P15-section-15
      oracle: deterministic AudioMixPolicy evaluation never emits more than one audible session in SingleFocus
      evidence_required: blocking

    - id: MSP01-O09
      requirement: capability-clamp-never-exceeds-validated-evidence
      authority_binding: P18-section-2.3; P30-NC-MSP-01
      oracle: effective capacity is explicitly bounded by software hard limit and validated capacity and reports clamp/unavailable state
      evidence_required: blocking

    - id: MSP01-O10
      requirement: existing-v0-regression-contracts-remain-valid
      authority_binding: P20-V0
      oracle: Release build, full applicable CTest, HID split timing regression, verification-foundation deterministic tests, git diff check
      evidence_required: blocking
```

---

## 7. Authorized implementation shape

### 7.1 New production-neutral module root

Create:

```text
src/presentation/
```

This directory is framework-neutral. It may depend on the C++ standard library and other equally platform-neutral NearCast value utilities only when dependency direction remains clean. It must not depend on GStreamer, Win32/COM/D3D11, or Axent implementation types.

### 7.2 Required source contracts

P32 may refine internal helper/private spelling, but the implementation MUST materialize the following ownership surfaces as independently testable C++17 code under `src/presentation/`:

```text
PresentationTypes.h
SessionTimeMapper.h
SessionTimeMapper.cpp
PipelineTimeAdapter.h
PipelineTimeAdapter.cpp
PresentationAdmissionPolicy.h
PresentationAdmissionPolicy.cpp
PresentationSlotManager.h
PresentationSlotManager.cpp
GridLayoutEngine.h
GridLayoutEngine.cpp
PresentationCutoverCoordinator.h
PresentationCutoverCoordinator.cpp
AudioMixPolicy.h
AudioMixPolicy.cpp
PresentationCapability.h
PresentationCapability.cpp
PresentationFence.h
```

Internal private helpers may be added under `src/presentation/` when necessary, but they may not expand product semantics beyond P14-P20.

### 7.3 Value-contract requirements

The semantic kernel must represent, at minimum, the concepts needed by frozen Authority:

```text
SessionKey
TrackKey
PresentationClockSnapshot
RecoveredMediaTime
PresentationClockTarget
PipelineTimeSnapshot
PipelineTimestamp
MapResult
PresentationSlot / stable slot identity
AdmissionDecision
CutoverToken / cutover transaction state
AudioPolicy / EffectiveAudioSet
validated/configured/effective capacity result
scoped generation/fence evidence
```

Protocol/provider-local identifiers remain opaque and are not Axent types.

### 7.4 SessionTimeMapper

Required behavior:

- owned by one logical `SessionKey` generation;
- maps recovered session/track time into absolute `PresentationClockTarget` semantics;
- preserves meaningful same-session timing deltas in one sync domain;
- supports explicit re-anchor/new-segment semantics without inventing fake continuity;
- stale session or track generation fails closed;
- does not read pipeline base-time;
- does not decode, reorder network packets, or own jitter buffering;
- does not add a hidden protocol-specific 300 ms delay;
- permits HID later to supply/adapt its existing absolute-target anchor semantics rather than duplicating them.

This package does **not** authorize rewriting `HidGstSessionClock`; compatibility is proved by deterministic behavior, not by moving Legacy code in this slice.

### 7.5 PipelineTimeAdapter algebra

Required framework-neutral relation:

```text
pipelineRunningTimeTarget = targetClockTimeNs - pipelineBaseTimeNs
```

with safe/fail-closed handling for stale pipeline epoch or impossible/underflowing target relations according to the frozen value contract.

Two pipelines with different base-times may produce different numeric PTS while reconstructing the intended absolute target. No equal-PTS invariant may be introduced.

### 7.6 PresentationAdmissionPolicy

Required behavior:

- free capacity admits without a victim when policy permits;
- full capacity chooses the oldest **committed presentation admission** as FIFO victim;
- receiver discovery/hotplug order is not admission order;
- policy returns a decision and does not mutate slots or disconnect receivers.

Tie behavior must be deterministic and must not depend on unordered-container iteration or callback race. P32 may use a monotonic admission sequence as the canonical ordering key.

### 7.7 PresentationSlotManager

Required behavior:

- stable slot IDs;
- reservation distinct from logical commit;
- replacement reserves the victim's exact slot;
- commit advances only the target slot binding generation;
- unaffected slots preserve occupant identity, slot identity, and binding generation;
- cancel/failed pre-commit releases reservation without changing current occupant;
- stale expected binding generation cannot commit;
- no Axent/Gst/receiver teardown side effects.

### 7.8 GridLayoutEngine

Required behavior:

- pure deterministic geometry from active slot count + surface extent;
- supports the software design envelope through 16 slots;
- incomplete final row is centered;
- full-capacity replacement does not reorder unaffected slot identity;
- output is stable for identical inputs.

Exact pixel rounding may be implementation-defined only if deterministic, bounded to the surface, and covered by tests. The semantic result must visibly center incomplete final rows rather than left-aligning them.

### 7.9 PresentationCutoverCoordinator

Freeze these legal transaction states:

```text
Reserved
  -> Preparing
  -> Ready
  -> Armed
  -> Committed
  -> VictimDetaching
  -> Complete

Reserved/Preparing/Ready/Armed
  -> Cancelled
  -> FailedPreCommit
```

Required semantics:

- candidate and optional victim are token-bound;
- token carries slot ID and expected slot binding generation;
- victim remains logically current before commit;
- pre-commit cancellation/failure preserves victim and releases candidate reservation;
- commit is rejected when expected slot generation is stale;
- post-commit logic cannot transition backward to a pre-commit state;
- coordinator owns transaction state only, not Gst graph mutation or receiver teardown.

NC-MSP-01 does not implement real media readiness or graph staging; later slices drive this pure state machine.

### 7.10 AudioMixPolicy

Required pure function behavior:

```text
evaluate(policy, presentedSet, focus, selectedSet, platformCapability)
    -> EffectiveAudioSet
```

For `SingleFocus`:

- effective audible count is at most one;
- a focused presented/ready eligible session may be audible;
- non-focused sessions may remain ready but not audible;
- the policy has no Gst objects and does not inspect protocol type.

This slice does not enable a new multi-audible product policy by default.

### 7.11 PresentationCapability

Freeze explicit capability bounding:

```text
softwareHardLimit = 16
```

Given configured and validated capacities, compute an explicit result where effective runtime capacity can never exceed either the software hard limit or the evidence-backed validated capacity.

Required safe behavior:

- `effective <= configured`;
- `effective <= validated`;
- `effective <= 16`;
- a configured value above the effective value is reported as an explicit clamp, not silently treated as validated;
- absence/zero of a required validated capability is represented as unavailable/fail-closed rather than promoted;
- this pure calculation does not itself change current product defaults.

### 7.12 PresentationFence

Provide pure fail-closed helpers for the applicable product fence layers:

```text
logical session generation
track/stream generation where applicable
pipeline epoch where applicable
slot binding generation where applicable
```

Receiver-local protocol fencing remains protocol-owned and opaque; this slice must not duplicate Axent's `sessionSerial/handoffEpoch` runtime ownership.

---

## 8. Authorized file mutation scope

### Required/new paths

```text
src/presentation/**
tests/presentation_semantic_kernel_test.cpp
CMakeLists.txt
```

### Read-only reference paths

```text
src/media/gstreamer/HidGstSessionClock.h
src/media/gstreamer/HidGstAudioClockDiscipline.h
src/media/gstreamer/HidGstSplitPolicy.h
tests/hid_gst_split_policy_test.cpp
docs/architecture/MULTI_SESSION_PRESENTATION_*.md
docs/verification/MULTI_SESSION_PRESENTATION_VERIFICATION_DESIGN.md
docs/implementation/MULTI_SESSION_PRESENTATION_IMPLEMENTATION_PLAN.md
```

### Forbidden mutation paths for this package

```text
src/sources/EmbeddedAxentSource.cpp
src/media/gstreamer/GStreamerSplitBackend.cpp
src/media/gstreamer/HidGstSessionClock.h
src/media/gstreamer/HidGstAudioClockDiscipline.h
src/media/gstreamer/HidGstSplitPolicy.h
src/media/render/**
third_party/**
docs/architecture/**
docs/verification/**
```

If a necessary compile integration requires a narrowly scoped file outside the required paths, P32 must first prove it is purely mechanical and semantics-preserving. Any real ownership/behavior expansion is `PACKAGE_SCOPE_CONFLICT` and returns to P31 rather than silently widening scope.

---

## 9. Build/test integration

`CMakeLists.txt` must expose the semantic kernel as a buildable, platform-neutral C++17 target suitable for deterministic tests. Preferred target name:

```text
nearcast_presentation_semantics
```

The target must not link GStreamer or Axent libraries.

Create a deterministic test executable from:

```text
tests/presentation_semantic_kernel_test.cpp
```

Preferred CTest name:

```text
PresentationSemanticKernelTest
```

P32 may split the single test file only when needed for maintainability, but the blocking oracle must remain one clearly identifiable semantic-kernel test surface and must not require physical hardware, GStreamer runtime, GPU, Axent devices, network access, or an external service.

---

## 10. Required deterministic oracle cases

The semantic-kernel test surface MUST prove at least the following.

### 10.1 Time mapping

1. one common absolute target mapped through two distinct base-times yields different local PTS when expected;
2. each local PTS + its own base-time reconstructs the intended absolute target;
3. same-session source-time delta is preserved in the absolute-target domain;
4. generic mapping does not stack an additional hard-coded 300 ms lead;
5. non-300-ms explicit anchor/lead data is preserved exactly, proving no hidden fixed HID delay;
6. stale session generation rejects mapping;
7. stale track generation rejects mapping;
8. stale pipeline epoch rejects pipeline-local mapping while another independent pipeline epoch remains unaffected;
9. discontinuity/re-anchor creates a new mapper segment/revision rather than fake continuity.

### 10.2 Fence acceptance

10. current applicable generations are accepted;
11. stale session generation fails closed;
12. stale track/stream generation fails closed;
13. stale pipeline epoch fails closed when applicable;
14. stale slot binding generation fails closed when applicable;
15. changing Session A's fence does not invalidate unrelated Session B.

### 10.3 Admission / slots / FIFO

16. below-capacity candidate receives a free slot;
17. full-capacity candidate chooses oldest committed admission as FIFO victim;
18. hotplug/session-open ordering cannot override committed-admission ordering;
19. replacement reserves victim's exact slot;
20. pre-commit cancel preserves victim occupant and binding generation;
21. successful commit changes only victim slot occupant and increments only that slot binding generation;
22. unaffected slots preserve identity and generation;
23. stale expected slot generation cannot commit;
24. simultaneous/equal-ready inputs resolve deterministically through explicit sequence data rather than unordered iteration.

### 10.4 Grid layout

25. counts 1 through 16 produce deterministic in-bounds geometry;
26. representative incomplete final rows, including count 3, are centered;
27. identical slot-count/surface input gives identical output;
28. layout calculation does not encode session/protocol identity or reorder stable slot IDs.

### 10.5 Cutover transaction

29. legal happy path reaches `Complete` only through the frozen forward states;
30. `Cancelled` / `FailedPreCommit` are reachable only before `Committed`;
31. victim remains logically current until commit;
32. stale slot token cannot commit;
33. committed transaction cannot return to a pre-commit state.

### 10.6 Audio policy

34. `SingleFocus` returns zero or one audible sessions, never more than one;
35. non-focused presented/ready sessions do not become audible merely because they exist;
36. changing focus changes audio policy result without changing video slot identity.

### 10.7 Capability clamp

37. configured capacity below/equal validated capacity remains unchanged when within hard limit;
38. configured capacity above validated capacity clamps explicitly to validated capacity;
39. validated/configured values above 16 cannot raise effective capacity above 16;
40. unavailable/zero validated capability cannot produce a promoted effective capacity.

These are minimum behavioral cases, not an exact assertion count.

---

## 11. Existing regression evidence that must remain green

The implementation must preserve the established V0 baseline.

Required local/hosted regression evidence includes:

```text
PresentationSemanticKernelTest: PASS
HidGstSplitPolicyTest: PASS
all applicable CTest: PASS
Windows Release build: PASS
scripts/verification/Test-NearCastPresentationVerification.ps1: PASS
git diff --check: PASS
```

If the current workflow names differ mechanically, the executor must identify and report the exact executed target/run rather than weakening the requirement.

No physical W0 run is required for NC-MSP-01 terminal success.

---

## 12. ImplementationDesignPreflight

P32 must perform an internal `ImplementationDesignPreflight` before production mutation because this slice introduces non-trivial semantic data models and state machines.

The preflight must record, in the execution return or durable implementation notes as appropriate:

```yaml
implementation_design_preflight:
  current_flow:
    - existing HID absolute-target and branch base-time behavior remains Legacy implementation reality
  target_owner_flow:
    - SessionTimeMapper owns protocol-neutral absolute presentation targets
    - PipelineTimeAdapter owns framework-neutral base-time subtraction algebra
    - AdmissionPolicy chooses policy result only
    - SlotManager owns reservation/commit/stable slot generations
    - CutoverCoordinator owns pure transaction state
    - AudioMixPolicy owns pure audible-set decision
    - PresentationCapability owns evidence-bounded capacity calculation
  unresolved_semantic_decisions: []
  authority_conflict: false
  verification_conflict: false
  package_scope_conflict: false
```

If any unresolved semantic decision or conflict is found, P32 fails closed to the earliest owning layer. The preflight is not a human approval round trip when all fields resolve cleanly.

A separate RED-oracle precondition is not frozen for this slice; the kernel does not exist yet, and the required deterministic tests plus retained HID regression oracle are sufficient under the current Standard profile.

---

## 13. Hosted verification contract

### Required

A reviewer-accessible GitHub Actions run on the exact result revision must demonstrate the repository's standard Windows Release build/test workflow and the NC-MSP-01 deterministic oracle.

Required hosted outputs:

```yaml
hosted_verification:
  required:
    - exact GitHub Actions run bound to result_revision
    - exact job identity for Windows Release build/test
    - PresentationSemanticKernelTest PASS
    - full applicable CTest PASS
    - Windows Release build PASS
    - verification-foundation deterministic PowerShell test PASS
    - git diff --check PASS
  optional:
    - additional compiler/static-analysis observations that do not move the frozen completion target
```

If the existing workflow does not yet invoke `PresentationSemanticKernelTest` because the target is not registered with CTest, registering it is required package scope. Do not add unrelated CI architecture.

---

## 14. Evidence classification

### Blocking

```text
B1  exact result revision is reviewer-resolvable
B2  PresentationSemanticKernelTest passes all frozen semantic cases
B3  HidGstSplitPolicyTest remains passing
B4  full applicable CTest passes
B5  Windows Release build passes
B6  verification-foundation deterministic test remains passing
B7  git diff --check passes
B8  repository reality shows src/presentation remains framework-neutral and forbidden runtime paths were not mutated
B9  exact hosted Actions run/job is reviewer-accessible for the result revision
```

### Corroborative / non-blocking by default

```text
C1  extra local compiler/toolchain runs beyond the frozen hosted workflow
C2  extra fuzz/property tests beyond the minimum deterministic oracle
C3  physical W0 collected in parallel
C4  performance observations of code that has no runtime integration yet
```

A physical W0 may be useful in parallel, but it is not evidence for NC-MSP-01 completion and must not be used to move this package's finish line.

---

## 15. EXECUTION_CLOSURE_CONTRACT

```yaml
EXECUTION_CLOSURE_CONTRACT:
  implementation:
    required_changes:
      - create framework-neutral src/presentation semantic kernel
      - implement frozen value contracts and mapping algebra
      - implement deterministic admission/FIFO policy
      - implement stable slot reservation/commit/cancel behavior
      - implement centered deterministic grid layout through hard limit 16
      - implement pure cutover transaction state machine
      - implement SingleFocus audio policy
      - implement evidence-bounded presentation capability clamp
      - implement scoped fail-closed fence helpers
      - add deterministic PresentationSemanticKernelTest
      - integrate semantic target/test into CMake without Gst/Axent dependency
    forbidden_changes:
      - any Gst element/runtime integration
      - any Axent call or Axent type dependency in src/presentation
      - LegacySplit renderer/output/timing mutation
      - HidGstSessionClock or HidGstAudioClockDiscipline mutation
      - additional generic 300ms delay
      - execution-profile/default-path promotion
      - multi-view/capability promotion
      - physical qualification claims
      - architecture/verification authority rewrite

  tests:
    required:
      - id: MSP01-T1
        command_or_oracle: PresentationSemanticKernelTest
        expected_result: PASS for all frozen semantic cases
        blocking_reason: owns NC-MSP-01 V0 semantic obligations

      - id: MSP01-T2
        command_or_oracle: HidGstSplitPolicyTest
        expected_result: PASS
        blocking_reason: protects existing HID absolute-target/base-time/lead semantics used as compatibility reference

      - id: MSP01-T3
        command_or_oracle: full applicable CTest Release suite
        expected_result: 100 percent PASS
        blocking_reason: required P20 V0 repository regression coverage

      - id: MSP01-T4
        command_or_oracle: powershell -NoProfile -ExecutionPolicy Bypass -File .\\scripts\\verification\\Test-NearCastPresentationVerification.ps1
        expected_result: PASS
        blocking_reason: preserves the NC-MSP-00 deterministic verification foundation

      - id: MSP01-T5
        command_or_oracle: Windows Release configure/build
        expected_result: PASS
        blocking_reason: P20 V0 build contract

      - id: MSP01-T6
        command_or_oracle: git diff --check
        expected_result: PASS
        blocking_reason: repository hygiene required by current hosted baseline

  hosted_verification:
    required:
      - exact GitHub Actions Windows run on result_revision
      - exact job identity and reviewer-accessible logs
      - blocking tests/build above represented in hosted evidence
    optional:
      - extra non-blocking hardening jobs

  evidence:
    blocking:
      - result_revision
      - reviewer-accessible hosted run/job refs
      - PresentationSemanticKernelTest PASS
      - HidGstSplitPolicyTest PASS
      - full CTest PASS
      - Windows Release build PASS
      - verification-foundation test PASS
      - git diff --check PASS
      - authorized-scope / forbidden-path audit
    corroborative:
      - additional property/fuzz tests
      - parallel physical W0 evidence
      - non-required local toolchain runs

  terminal_success:
    all_of:
      - all required semantic modules exist under src/presentation
      - no forbidden platform/runtime dependency leaks into src/presentation
      - all MSP01-O01 through MSP01-O10 obligations are satisfied by frozen oracles
      - all required local tests/build checks pass
      - exact result_revision is committed and reviewer-resolvable
      - required hosted verification on exact result_revision passes
      - durable return includes exact result_revision and hosted run/job identities
      - execution return status is READY_FOR_CONTROL_REVIEW, not P34 PASS

  terminal_blockers:
    explicit_classes:
      - BLOCKED_REPOSITORY_IDENTITY
      - AUTHORITY_CONFLICT
      - MISSING_REQUIRED_INPUT
      - PACKAGE_SCOPE_CONFLICT
      - ENVIRONMENT_BLOCKER
      - FROZEN_VERIFICATION_FAILURE
      - NEW_HIGH_IMPACT_FAILURE_MODE

  return_policy:
    continue_until_terminal_state: true
```

---

## 16. P32 entry preflight

Before mutation P32 must establish:

```yaml
repository_identity:
  provider: github
  full_name: Mostorm-Labs/NearCast
  package_materialization_ref: exact immutable commit carrying this file

task_anchor_check:
  anchor: d82d77ed7846c372a178487e9a97a083ee57e83b
  required_relation: ancestor

package_binding_preflight:
  verification_spec: exact
  obligation_set: NC-MSP-01-P20-V0-v1
  trusted_basis: exact
  scope_contract: frozen
  acceptance_oracles: frozen
  evidence_compilation_contract: frozen
  execution_closure_contract: frozen

resume_cursor: null
```

A descendant of the anchor is expected because package materialization itself creates a descendant. P32 must not reject the package merely because HEAD differs from `d82d77ed...`.

---

## 17. Return contract

Successful P32 returns to `CONTROL_REVIEW` with:

```yaml
status: READY_FOR_CONTROL_REVIEW
task_id: NC-MSP-01
repository:
  provider: github
  full_name: Mostorm-Labs/NearCast
package_ref: <exact P31 materialization commit>
task_anchor: d82d77ed7846c372a178487e9a97a083ee57e83b
result_revision: <exact committed implementation revision>
materialized_ref: <reviewer-resolvable exact result revision or stronger frozen durable ref>
evidence_input_refs:
  - <exact hosted run>
  - <exact hosted job>
  - <other exact package-required evidence refs if produced>
official_gate_verdict: null
```

P32 implementation completion is not P34 Gate PASS. Independent `aegis-gate-review` owns P34.

---

## 18. Surface handoff intent

After this package is materialized, the next execution surface is:

```yaml
surface_handoff:
  primary_owner: aegis-implementation
  stage: P32
  task_id: NC-MSP-01
  execution_surface: CODE_EXECUTION
  preferred_executor: codex
  repository:
    provider: github
    full_name: Mostorm-Labs/NearCast
  execution_ref: codex/nc-msp-01-presentation-semantic-kernel
  package_ref: <exact materialization commit for this P31 package>
  package_path: docs/implementation/packages/NC-MSP-01_PRESENTATION_SEMANTIC_KERNEL.md
  task_anchor:
    revision: d82d77ed7846c372a178487e9a97a083ee57e83b
    relation: ancestor
  resume_cursor: null
  return_surface: CONTROL_REVIEW
  continue_until_terminal_state: true
```

This P31 package authorizes P32 only after the control-plane handoff carries the exact materialization commit.