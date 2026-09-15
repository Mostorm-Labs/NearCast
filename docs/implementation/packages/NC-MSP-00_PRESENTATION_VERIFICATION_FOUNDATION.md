# NC-MSP-00 — Presentation Verification Foundation

Status: P31 MATERIALIZED EXECUTION PACKAGE / READY_FOR_P32
Last updated: 2026-09-15
Process profile: Aegis Standard
Stage owner: `aegis-implementation`
Execution surface after P31: `CODE_EXECUTION`
Preferred executor: Codex

---

## 1. Package identity

```yaml
task_id: NC-MSP-00
name: Presentation Verification Foundation
repository:
  provider: github
  full_name: Mostorm-Labs/NearCast
source_control_branch_at_packaging: codex/nearcast-multi-device-endpoint-relay
execution_ref: codex/nc-msp-00-verification-foundation
package_path: docs/implementation/packages/NC-MSP-00_PRESENTATION_VERIFICATION_FOUNDATION.md
process_profile: Standard
stage: P31
status: READY_FOR_P32
```

The exact `package_ref` / `package_materialization_ref` is the immutable GitHub commit that materializes this P31 file. The control-plane handoff MUST carry that exact commit; the executor must not infer package identity from a floating branch HEAD.

## 2. Repository task anchor

```yaml
task_anchor:
  revision: 65a8f6c6532f5ca653c18ae0223577e9c1604013
  relation: ancestor
resume_cursor: null
```

The anchor is the trusted P30 baseline. P32 may start from the package materialization commit or another valid descendant, but MUST prove `task_anchor.revision` is an ancestor of the accepted starting revision.

A historical HEAD equality check is not sufficient and is not required.

---

## 3. Exact Current Authority / Trusted Basis

All Authority references below are immutable reads at:

```text
Mostorm-Labs/NearCast@65a8f6c6532f5ca653c18ae0223577e9c1604013
```

### 3.1 Architecture Authority

| Stage | Path | Blob SHA |
| --- | --- | --- |
| P14 | `docs/architecture/MULTI_SESSION_PRESENTATION_ARCHITECTURE.md` | `a28d0531d0f5843307843d16d84f9e0c3c2248ee` |
| P15 | `docs/architecture/MULTI_SESSION_PRESENTATION_MODULE_DESIGN.md` | `4081aaa1e1c4a58d82a0b327a809adf6a4143f26` |
| P16 | `docs/architecture/MULTI_SESSION_PRESENTATION_RUNTIME_DATA_FLOW.md` | `869a733d6b1a17db4285308084ff973cae13e0bf` |
| P17 | `docs/architecture/MULTI_SESSION_PRESENTATION_PLATFORM_CONTRACT.md` | `e75602be4d78afea3ab61256551062274dd0aa18` |
| P18 | `docs/architecture/MULTI_SESSION_PRESENTATION_ENGINEERING_OPTIMIZATION.md` | `1485d8b5c824e6c82d860169db14d54475908f90` |

### 3.2 VerificationSpec

```yaml
verification_spec:
  repository: Mostorm-Labs/NearCast
  revision: 65a8f6c6532f5ca653c18ae0223577e9c1604013
  path: docs/verification/MULTI_SESSION_PRESENTATION_VERIFICATION_DESIGN.md
  blob_sha: d8a229b1e44be23fcea27ad76f8067a74157804e
  primary_domains:
    - V0
    - V1-capture-capability
  gate_layer:
    - Gate-A-Implementation-Change
```

Physical Q0/W0 hardware qualification is NOT part of NC-MSP-00 terminal success. NC-MSP-00 must make Q0 reproducibly executable; the later qualification run remains a separate evidence milestone.

### 3.3 P30 implementation plan

```yaml
implementation_plan:
  repository: Mostorm-Labs/NearCast
  revision: 65a8f6c6532f5ca653c18ae0223577e9c1604013
  path: docs/implementation/MULTI_SESSION_PRESENTATION_IMPLEMENTATION_PLAN.md
  blob_sha: 08871ce356a23a79a47a89c97c09ec3018b5e861
  slice: NC-MSP-00
```

### 3.4 Implementation reality consulted, not Authority

At the task anchor, important observed files include:

```text
CMakeLists.txt
.github/workflows/windows-build.yml
src/sources/EmbeddedAxentSource.cpp
src/media/MediaCore.h
src/media/gstreamer/GStreamerAvBackend.h
src/media/gstreamer/GStreamerSplitBackend.cpp
src/media/render/win32/MediaRenderHost.h
```

The current `EmbeddedAxentSource::LogRuntimeStats()` already snapshots stable object pointers, collects `MediaCoreStats` outside the source mutex, revalidates identity, and performs log/UI I/O only after releasing `mutex_`. NC-MSP-00 must attach structured W0 evidence at that post-lock diagnostic seam rather than moving evidence I/O into media callbacks or renderer streaming threads.

---

## 4. Purpose

NC-MSP-00 materializes the canonical proof surface required by P20 before renderer ownership migration starts.

It must provide:

1. one stable verification entry point;
2. versioned structured evidence artifacts;
3. independently testable Gate calculations;
4. an opt-in structured snapshot seam for the current Legacy split HID path;
5. an exact environment/revision fingerprint;
6. deterministic known-PASS and known-FAIL synthetic evidence;
7. a W0 capture path that does not change Legacy timing/render ownership.

This task does NOT implement UnifiedPresentation, multi-session presentation, compositor/mixer, P15 semantic kernel, or product capability promotion.

---

## 5. Frozen obligation set

```yaml
obligation_set:
  id: NC-MSP-00-P20-V0V1-v1
  obligations:
    - id: MSP00-O01
      requirement: canonical-verification-entry-point
      verification_binding: P20-section-5
    - id: MSP00-O02
      requirement: versioned-evidence-bundle
      verification_binding: P20-sections-5.1-through-5.4
    - id: MSP00-O03
      requirement: deterministic-gate-calculators
      verification_binding: P20-section-2.3-and-V0
    - id: MSP00-O04
      requirement: legacy-w0-structured-capture-seam
      verification_binding: P20-V1
    - id: MSP00-O05
      requirement: legacy-path-non-perturbation
      verification_binding: P20-V0-V1-and-P30-fresh-W0-invalidation-rule
    - id: MSP00-O06
      requirement: exact-environment-and-revision-fingerprint
      verification_binding: P20-section-5.1
    - id: MSP00-O07
      requirement: deterministic-regression-build-evidence
      verification_binding: P20-Gate-A
    - id: MSP00-O08
      requirement: durable-reviewer-accessible-result
      verification_binding: Aegis-Standard-materialization-boundary
```

---

## 6. Required implementation shape

### 6.1 Canonical PowerShell entry point

Required path:

```text
scripts/verification/Invoke-NearCastPresentationVerification.ps1
```

It must support at least the stable canonical arguments:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass `
  -File .\scripts\verification\Invoke-NearCastPresentationVerification.ps1 `
  -Scenario W0 `
  -ExePath .\build\Release\nearcast.exe `
  -OutputRoot .\artifacts\presentation-verification
```

The script may add optional parameters such as measurement duration, source arguments, input-fixture path, or no-launch analysis mode, but it MUST preserve the canonical argument names `Scenario`, `ExePath`, and `OutputRoot`.

The public scenario vocabulary must reserve these P20 names without claiming future scenarios are already implemented:

```text
W0
W1
Capacity1Concurrent
W2
W4
W9
W16
Recovery
Cutover
Churn
```

For scenarios not implemented by NC-MSP-00, the script must terminate non-zero with an explicit `scenario-not-implemented` diagnostic. It must not emit a qualification PASS.

A private/synthetic self-test fixture mode is allowed, but synthetic evidence MUST be marked non-promotional and must never masquerade as physical W0 evidence.

### 6.2 Verification calculation module

Required path:

```text
scripts/verification/NearCastPresentationVerification.psm1
```

It owns deterministic, side-effect-free calculation helpers for at least:

- p50/p95/p99 from a known sample vector;
- stale-generation event filtering;
- explicit recovery-window exclusion;
- absolute A/V relationship reconstruction when sufficient clock/base-time/absolute-target evidence is supplied;
- early-versus-late A/V drift calculation;
- cutover interval calculation;
- resource headroom threshold evaluation;
- Gate check aggregation into `PASS | FAIL | BLOCKED_ENVIRONMENT`.

The module must not parse human prose as the primary proof mechanism when structured evidence is available.

### 6.3 Deterministic script tests

Required path:

```text
scripts/verification/Test-NearCastPresentationVerification.ps1
```

The test must include known-PASS and known-FAIL fixtures for each calculator class above, including boundary cases that could create a false PASS.

The script exits non-zero on any failed assertion and is suitable for GitHub Actions.

### 6.4 Versioned evidence bundle

Every successful harness run creates:

```text
<OutputRoot>/<runId>/
  manifest.json
  metrics.json
  events.jsonl
  gate.json
  nearcast.log
  [gpu-or-etw.csv]
  [external-physical-evidence.*]
  [summary.md]
```

All structured files must carry a schema/version field. Version `1` is the initial package contract.

Minimum logical schema names:

```text
nearcast.presentation.manifest/v1
nearcast.presentation.metrics/v1
nearcast.presentation.event/v1
nearcast.presentation.gate/v1
```

`gate.json` contains at least:

```text
gateName
result = PASS | FAIL | BLOCKED_ENVIRONMENT
blockingChecks[]
corroborativeFindings[]
failedChecks[]
evidenceFiles[]
```

Required checks may not be silently encoded as SKIP in a qualification claim.

### 6.5 Manifest fingerprint

`manifest.json` must include, when resolvable:

```text
runId
scenario
syntheticOrPhysical
nearcastRevision
axentRevision
gstreamerVersion
windowsBuild
cpuModel
physicalCoreCount
logicalCoreCount
systemMemoryBytes
gpuVendorOrName
gpuDeviceOrPnPIdentity
adapterLuid when runtime evidence exposes it
gpuDriverVersion
dedicatedVideoBytes where available
dxgiBudgetBytes where runtime evidence exposes it
displayResolution
displayRefreshHz
powerMode or unknown-with-reason
executionProfile
configuredPresentationCapacity
configuredAudioPolicy
inputSessionCount
presentedSessionCount
codecResolutionFps per input when known
outputMode
warmupDuration
measurementDuration
fixture/content or physical-device identity
```

An unavailable fingerprint field must be explicit as unavailable/unknown with reason where practical; omission must not make a diagnostic run look qualification-complete.

### 6.6 Legacy structured evidence recorder

Required new source paths:

```text
src/verification/PresentationEvidenceRecorder.h
src/verification/PresentationEvidenceRecorder.cpp
```

The recorder is diagnostics-only and opt-in.

Frozen activation seam:

```text
NEARCAST_PRESENTATION_EVIDENCE_EVENTS=<absolute-or-resolved events.jsonl path>
```

If the environment variable is absent/empty:

- no evidence file is opened;
- no extra background thread is required;
- Legacy rendering/timing behavior is unchanged.

If enabled, the current HID Legacy stats path emits `nearcast.presentation.event/v1` JSONL snapshots from the existing `EmbeddedAxentSource::LogRuntimeStats()` post-lock diagnostic handoff.

Evidence file I/O MUST occur only after the source mutex has been released. No Gst streaming callback, Axent media callback, feeder callback, or renderer timing callback may perform blocking evidence-file I/O.

The recorder may serialize a copied snapshot containing existing diagnostic values. It must not become a synchronization mechanism or feed data back into rendering/timing decisions.

At minimum the W0 snapshot must preserve sufficient currently available identity/measurement fields to support later baseline analysis, including where available:

```text
monotonic observation time
sourceEpoch
sessionId / deviceId or opaque fixture identity
backend pipeline/session/handoff generations
configured/effective backend
video codec
GStreamer version
playout lead
pipeline state(s)
video input/submit/decode/sink/present counters and rates
video source/submission/decode/present latency observations
existing decode/present/present-interval percentile summaries and sample counts where exposed
video queue/high-water/backpressure/drop/recovery observations
last source/media/presented media timing observations
A/V delta / playout A/V delta validity and values
audio input/submit/decode/sink counters and rates
audio queue/appsrc/Gst queue residence observations
audio phase debt, phase error, PLL estimate/correction, rephase/catchup counters
audio gap/recovery action / segment id
audio sink rendered/dropped and sink timing configuration
D3D11 memory type / adapter / LUID
gpu memory budget / current usage
fallback/device-removed reason where applicable
```

NC-MSP-00 does not invent unavailable frame-level telemetry. If a later Q0/Q1 requirement cannot be satisfied from the existing Legacy diagnostic vocabulary without changing the measured path materially, execution must report the exact residual evidence gap rather than fabricate precision.

### 6.7 Legacy integration point

Authorized change:

```text
src/sources/EmbeddedAxentSource.cpp
```

The structured recorder hook must be attached to the existing stats/snapshot path after stable stats have been copied and after `mutex_` is released.

The task must NOT change:

- device selection semantics;
- lease/session ownership;
- media subscription behavior;
- `MediaCore` timing decisions;
- HID queue/recovery policy;
- GStreamer scheduling or PTS;
- the 300 ms presentation lead;
- AirPlay/HID arbitration.

### 6.8 Build/test wiring

Authorized changes:

```text
CMakeLists.txt
.github/workflows/windows-build.yml
```

Required CTest target:

```text
PresentationEvidenceRecorderTest
```

Required test source:

```text
tests/presentation_evidence_recorder_test.cpp
```

The recorder test must prove at least:

- disabled recorder performs no file output;
- enabled recorder writes valid one-event-per-line JSON;
- schema/version/type/identity fields survive serialization;
- special characters in string fields remain valid JSON;
- multiple snapshots are independently parseable;
- recorder failure is diagnostic-only and does not throw into the media path.

The Windows workflow must execute:

```powershell
.\scripts\verification\Test-NearCastPresentationVerification.ps1
```

as a blocking step for source changes.

The normal full Release build + full CTest + existing package checks remain intact.

---

## 7. Exact authorized path scope

P32 may create/modify only these paths unless a terminal package defect is returned:

```text
scripts/verification/Invoke-NearCastPresentationVerification.ps1
scripts/verification/NearCastPresentationVerification.psm1
scripts/verification/Test-NearCastPresentationVerification.ps1
src/verification/PresentationEvidenceRecorder.h
src/verification/PresentationEvidenceRecorder.cpp
tests/presentation_evidence_recorder_test.cpp
src/sources/EmbeddedAxentSource.cpp
CMakeLists.txt
.github/workflows/windows-build.yml
```

Generated local evidence under `artifacts/presentation-verification/**` is staging/runtime output and MUST NOT be committed as source.

Reading any repository file to resolve ordinary implementation uncertainty is allowed. Mutation outside the list above is not.

If implementation proves another file must change to satisfy a frozen obligation, return `TASK_PACKAGE_DEFECT` / `BLOCKED_MISSING_INPUT` to P31 instead of silently expanding scope.

---

## 8. Forbidden changes

The following are explicitly forbidden in NC-MSP-00:

- adding `src/presentation/**` product semantic modules;
- creating Unified video/audio presentation pipelines;
- adding `d3d11compositor` or `audiomixer` product topology;
- modifying `GStreamerSplitBackend.cpp` timing, queues, recovery, PTS, base-time, sink configuration, or graph topology;
- modifying `HidGstSessionClock` or `HidGstAudioClockDiscipline` semantics;
- modifying `MediaCore` scheduling/timing/recovery semantics;
- modifying Axent source ownership, selected-device policy, session/lease behavior or multi-device policy;
- changing the default 300 ms HID GStreamer playout lead;
- adding a second presentation lead;
- treating raw audio/video numeric PTS equality as a correctness oracle;
- changing AirPlay/UxPlay output ownership;
- implementing W1/W2/W4/W9/W16 runtime behavior;
- claiming Q0/Q1/Q2/Q3/Q4/Q9/Q16 PASS;
- committing physical hardware evidence or machine-specific absolute paths into source;
- using the historical August 2026 validation as fresh W0.

---

## 9. Acceptance oracles

### 9.1 New deterministic oracles

```text
O-NC-MSP-00-A  Test-NearCastPresentationVerification.ps1
O-NC-MSP-00-B  PresentationEvidenceRecorderTest
O-NC-MSP-00-C  complete synthetic evidence bundle inspection
```

`O-NC-MSP-00-A` is authoritative for the deterministic calculator boundary.

`O-NC-MSP-00-B` is authoritative for the C++ JSONL recorder contract and disabled/non-throw behavior.

`O-NC-MSP-00-C` requires the canonical harness to generate a self-contained synthetic/non-promotional bundle containing the four required structured artifacts plus log output, and requires `gate.json` to be machine-derived rather than hand-written.

### 9.2 Existing regression oracles

The full CTest run must continue to include and pass the established tests applicable to this change, particularly:

```text
HidGstSplitPolicyTest
GStreamerAudioRecoveryPolicyTest
AudioTimelineTest
GStreamerAudioCapsTest
GStreamerH264ContractTest
MediaCoreRecoveryTest
AxentDeviceInventoryTest
AxentDeviceInventoryHostTest
AxentMediaBridgeTest
EmbeddedAxentSourceTest
```

Where build configuration conditionally excludes a test, the exact condition must be recorded; required tests present in the normal Windows `AirPlay ON + HID_GST ON` workflow may not be silently skipped.

### 9.3 W0 capture oracle

NC-MSP-00 terminal success requires W0 **capture capability**, not a physical Q0 result.

The harness must be able to prepare/run/analyze the Legacy profile and, when the required physical source/runtime is absent, produce an explicit environment-blocked result rather than a false PASS.

A physical W0 capture performed later must bind to the exact NearCast revision and environment fingerprint generated by this harness.

---

## 10. Evidence compilation contract

### 10.1 Blocking evidence inputs for NC-MSP-00

```text
E00-01 exact result revision on reviewer-accessible remote ref
E00-02 deterministic PowerShell calculator/self-test result
E00-03 PresentationEvidenceRecorderTest result
E00-04 full Windows Release configure/build result
E00-05 full CTest result on the same result revision
E00-06 git diff --check result
E00-07 synthetic/local non-promotional bundle produced by canonical harness
E00-08 exact hosted Windows workflow run for result revision
```

### 10.2 Corroborative evidence

```text
historical docs/hardware/hid-gstreamer-split-validation-2026-08-04.md
manual inspection of sample JSONL
optional local W0 physical smoke run
```

These are useful but do not replace the blocking items above.

### 10.3 Hosted verification

Required hosted verification:

```yaml
workflow: .github/workflows/windows-build.yml
accepted_trigger:
  - pull_request
  - workflow_dispatch
binding:
  exact_head_revision_required: true
required_job_outcome: success
```

A successful run from a different revision is not evidence for terminal success.

If GitHub/provider access cannot trigger or resolve a qualifying run, return an environment/evidence blocker rather than claiming completion.

### 10.4 Physical hardware qualification

Not required for P32 terminal success of this package:

```text
Fresh W0 physical 10/30/60 minute qualification
W1 comparison
multiple physical HID devices
GPU capacity promotion
```

Those remain downstream qualification evidence and may be `BLOCKED_ENVIRONMENT` without invalidating a correctly implemented NC-MSP-00 foundation.

---

## 11. Required execution commands / equivalent oracles

On Windows, the frozen reference commands are:

```powershell
$ErrorActionPreference = "Stop"

.\scripts\verification\Test-NearCastPresentationVerification.ps1

cmake -S . -B build -A x64 `
  -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON `
  -DNEARCAST_ENABLE_HID_GSTREAMER=ON

cmake --build build --config Release --parallel

ctest --test-dir build -C Release --output-on-failure

git diff --check
```

The harness synthetic bundle oracle must also be executed using the canonical entry point or its explicit self-test fixture mode and must produce the required artifact structure.

Hosted CI may satisfy the Windows-only build/CTest environment when the CODE_EXECUTION host cannot build Windows binaries locally. Local inability to run the Windows build is not permission to omit hosted verification.

---

## 12. Performance / non-perturbation constraints

NC-MSP-00 instrumentation is not allowed to change the measured Legacy behavior materially.

Required constraints:

1. recorder disabled by default;
2. no recorder file I/O from Gst streaming callbacks, renderer callbacks, Axent media callbacks, or while `EmbeddedAxentSource::mutex_` is held;
3. evidence snapshot collection uses already-existing diagnostics/state copies rather than adding waits to media submission;
4. recorder errors are diagnostic-only and cannot reset/stop the media path;
5. no queue size, playout lead, timer, PLL, recovery threshold, Gst property, base-time, PTS or session lifecycle policy is changed;
6. the harness may enable current diagnostics but may not rewrite the runtime timing algorithm to make evidence easier to collect.

If the structured hook is observed to perturb W0 materially, the result is `FROZEN_VERIFICATION_FAILURE` / implementation defect, not permission to relax P20.

---

## 13. PackageBindingPreflight

P32 MUST complete this preflight before mutation:

```yaml
PackageBindingPreflight:
  repository_identity:
    provider: github
    full_name: Mostorm-Labs/NearCast
  package:
    exact_package_ref: required
    same_repository_materialization: required
  task_anchor:
    revision: 65a8f6c6532f5ca653c18ae0223577e9c1604013
    relation: ancestor
  authority:
    P14: a28d0531d0f5843307843d16d84f9e0c3c2248ee
    P15: 4081aaa1e1c4a58d82a0b327a809adf6a4143f26
    P16: 869a733d6b1a17db4285308084ff973cae13e0bf
    P17: e75602be4d78afea3ab61256551062274dd0aa18
    P18: 1485d8b5c824e6c82d860169db14d54475908f90
    P20: d8a229b1e44be23fcea27ad76f8067a74157804e
    P30: 08871ce356a23a79a47a89c97c09ec3018b5e861
  scope:
    exact_authorized_paths_only: true
  result:
    required: PASS
```

A missing/mismatched repository, package, immutable Authority ref, or ancestry relation is terminal before source mutation.

---

## 14. EvidenceContractPreflight

P32 MUST confirm before mutation:

```yaml
EvidenceContractPreflight:
  verification_spec:
    exact_blob: d8a229b1e44be23fcea27ad76f8067a74157804e
  obligation_set:
    id: NC-MSP-00-P20-V0V1-v1
  acceptance_oracles:
    - O-NC-MSP-00-A
    - O-NC-MSP-00-B
    - O-NC-MSP-00-C
  hosted_windows_build:
    required_for_terminal_success: true
  physical_W0:
    required_for_terminal_success: false
  reviewer_accessible_materialization:
    required: true
  result:
    required: PASS
```

If the evidence contract is structurally impossible in the available provider environment, return `BLOCKED_ENVIRONMENT` / `BLOCKED_EVIDENCE`; do not silently weaken it.

---

## 15. EXECUTION_CLOSURE_CONTRACT

```yaml
EXECUTION_CLOSURE_CONTRACT:
  implementation:
    required_changes:
      - create scripts/verification/Invoke-NearCastPresentationVerification.ps1
      - create scripts/verification/NearCastPresentationVerification.psm1
      - create scripts/verification/Test-NearCastPresentationVerification.ps1
      - create src/verification/PresentationEvidenceRecorder.h
      - create src/verification/PresentationEvidenceRecorder.cpp
      - create tests/presentation_evidence_recorder_test.cpp
      - wire PresentationEvidenceRecorder into nearcast and CTest through CMakeLists.txt
      - add blocking PowerShell verification self-test to windows-build.yml
      - add opt-in Legacy W0 JSONL snapshot emission at the post-lock EmbeddedAxentSource stats seam
      - generate versioned manifest/metrics/events/gate evidence artifacts
      - provide synthetic known-pass/known-fail calculator coverage
      - provide W0 capture capability with exact environment/revision fingerprint

    forbidden_changes:
      - any UnifiedPresentation runtime implementation
      - any compositor/mixer topology
      - any GStreamerSplitBackend timing/queue/recovery/topology mutation
      - any HID clock/PLL/playout-lead semantic change
      - any MediaCore scheduling/recovery semantic change
      - any Axent session/device ownership change
      - any AirPlay output ownership change
      - any product capability promotion or Gate PASS claim
      - any mutation outside the exact authorized path scope

  tests:
    required:
      - id: NC-MSP-00-T1
        command_or_oracle: powershell -NoProfile -ExecutionPolicy Bypass -File .\\scripts\\verification\\Test-NearCastPresentationVerification.ps1
        expected_result: exit 0; all known-PASS and known-FAIL synthetic assertions behave as expected
        blocking_reason: P20 anti-proof-recursion and Gate-calculator correctness
      - id: NC-MSP-00-T2
        command_or_oracle: PresentationEvidenceRecorderTest via CTest
        expected_result: PASS
        blocking_reason: structured Legacy evidence recorder contract
      - id: NC-MSP-00-T3
        command_or_oracle: full Windows Release build with AirPlay ON and HID_GST ON
        expected_result: PASS
        blocking_reason: current production feature matrix must remain buildable
      - id: NC-MSP-00-T4
        command_or_oracle: ctest --test-dir build -C Release --output-on-failure
        expected_result: all configured tests PASS
        blocking_reason: Gate A deterministic/regression baseline
      - id: NC-MSP-00-T5
        command_or_oracle: git diff --check
        expected_result: PASS
        blocking_reason: repository hygiene
      - id: NC-MSP-00-T6
        command_or_oracle: canonical harness synthetic/non-promotional evidence bundle
        expected_result: required artifact set exists; schemas v1; machine-derived gate; synthetic marking prevents promotion
        blocking_reason: P20 canonical evidence path must be materialized before renderer migration

  hosted_verification:
    required:
      - id: NC-MSP-00-H1
        provider: github-actions
        workflow: .github/workflows/windows-build.yml
        revision_binding: exact-result-revision
        expected_result: success
    optional:
      - physical W0 smoke capture on target Windows HID host

  evidence:
    blocking:
      - exact remote result revision
      - reviewer-accessible materialized_ref
      - NC-MSP-00-T1 result
      - NC-MSP-00-T2 result
      - full Release build/CTest result
      - exact GitHub Actions run ref for result revision
      - canonical synthetic evidence-bundle artifact/result
    corroborative:
      - historical 2026-08-04 HID split validation
      - optional physical W0 smoke bundle
      - manual JSONL inspection

  terminal_success:
    all_of:
      - PackageBindingPreflight PASS
      - EvidenceContractPreflight PASS
      - all required implementation changes complete inside authorized scope
      - all required local/deterministic or hosted-equivalent tests satisfied
      - full Windows Release build and CTest satisfied on exact result revision
      - exact result revision pushed to reviewer-accessible remote execution ref
      - required hosted Windows workflow successful on exact result revision
      - no forbidden Legacy timing/ownership change detected
      - result return contains exact result_revision, materialized_ref, and provider run refs without claiming P34 PASS

  terminal_blockers:
    explicit_classes:
      - AUTHORITY_CONFLICT
      - MISSING_REQUIRED_INPUT
      - ENVIRONMENT_BLOCKER
      - FROZEN_VERIFICATION_FAILURE
      - NEW_HIGH_IMPACT_FAILURE_MODE
      - BLOCKED_REPOSITORY_IDENTITY
      - BLOCKED_EVIDENCE
      - TASK_PACKAGE_DEFECT
      - VERIFICATION_DESIGN_DEFECT

  return_policy:
    continue_until_terminal_state: true
```

---

## 16. P32 return contract

On terminal success, P32 returns navigation/identity only, including:

```yaml
status: READY_FOR_CONTROL_REVIEW
repository:
  provider: github
  full_name: Mostorm-Labs/NearCast
result_revision: <exact 40-char SHA>
materialized_ref: <reviewer-resolvable remote ref/commit>
evidence_input_refs:
  - <exact synthetic evidence bundle/artifact identity where durable>
provider_run_refs:
  - <exact GitHub Actions run/attempt/job/artifact refs required by the package>
```

Do NOT duplicate test totals or issue an official Gate verdict in the execution return. Provider observations/evidence artifacts own their machine facts; P34 owns official review verdicts.

On a terminal blocker, return the exact blocker class, failed preflight/obligation, current materialized valid work if any, and `continue_execution: false` where required by the blocker contract.

---

## 17. P31 acceptance

P31 status: `READY_FOR_P32`

Rationale:

- repository identity is exact;
- task anchor is exact and ancestry-based;
- P14-P20/P30 trust inputs are immutable;
- V0/V1-capture obligations are frozen;
- source scope is bounded;
- Legacy timing/ownership non-goals are explicit;
- physical W0 is correctly separated from the coding task finish line;
- required deterministic tests and hosted Windows verification are explicit;
- blocking versus corroborative evidence is separated;
- terminal success and terminal blocker classes are finite;
- `continue_until_terminal_state: true` prevents intermediate-checkpoint returns from being mistaken for completion.
