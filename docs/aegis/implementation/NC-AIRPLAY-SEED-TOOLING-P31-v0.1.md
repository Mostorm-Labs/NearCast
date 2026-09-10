# NC-AIRPLAY-SEED-TOOLING — P31 Task Package v0.1

**Stage Owner:** `aegis-implementation`

**Stage:** `P31 Task Packaging`

**Package ID:** `NC-AIRPLAY-SEED-TOOLING-P31-01`

**Status:** `AUTHORIZED_FOR_P32`

**Execution Branch:** `codex/nearcast-airplay-seed-release`

## Purpose

Implement the first evidence-gated NearCast dependency-supply vertical: install the project-owned tooling, provider, tests and manual GitHub Actions producer needed to adopt the existing Windows x64 AirPlay dependency closure as an AxBuild-compatible **internal-only seed release** in the successor slice.

This package intentionally stops before actual release materialization. That boundary is required because the new `workflow_dispatch` producer must first exist on the default branch before it can be dispatched as the authoritative seed-release producer.

## Repository Identity

```yaml
repository:
  provider: github
  full_name: Mostorm-Labs/NearCast
execution_ref: codex/nearcast-airplay-seed-release
task_anchor:
  revision: f57e1c66efe7e641ef1acada9df44581ce8e9f5f
  relation: ancestor
resume_cursor: null
```

## Current Authority

```yaml
current_authority:
  - repository: Mostorm-Labs/axbuild
    revision: 863238a718045f320ceb5715d235ccc895fa6e57
    path: docs/dependencies/2026-09-10-dependency-inventory-seed-releases-v0.1.md
    authority: dependency_inventory_and_seed_release_decision
  - repository: Mostorm-Labs/axbuild
    revision: 863238a718045f320ceb5715d235ccc895fa6e57
    path: docs/superpowers/specs/2026-09-10-axbuild-phase1-design.md
    authority: build_platform_architecture
```

Authority decisions carried into this package:

- `Axiom Skia` and `Axiom Semantic` are existing-release adoption cases, not inputs to this NearCast package.
- `NearCast AirPlay/GStreamer Windows x64 dependency closure` is the first **CREATE SEED RELEASE** family.
- Project-specific dependency bytes remain in the owning project release namespace; this package therefore targets `Mostorm-Labs/NearCast`, not `Mostorm-Labs/axbuild`.
- Family is `nearcast-airplay`; kind is `runtime`; key is `windows-x64-release`; logical target is `windows-x64`; variant is `release`.
- The current complete AirPlay closure remains one family in this phase; do not split GStreamer or support components yet.
- Store/cache/mirror are not Authority.
- Consumers must not auto-upgrade to latest.
- AxBuild itself is pinned by exact revision, never floating `main`.

## Implementation Reality Inputs

```yaml
implementation_reality:
  nearcast:
    repository: Mostorm-Labs/NearCast
    revision: f57e1c66efe7e641ef1acada9df44581ce8e9f5f
    files:
      - scripts/Restore-AirPlayDependencies.ps1
      - scripts/New-AirPlayDependencyPackage.ps1
      - scripts/Test-NearCastScriptTools.ps1
      - .github/workflows/windows-build.yml
      - THIRD_PARTY_NOTICES.md
      - AGENTS.md
      - docs/architecture/LAYER_BOUNDARIES.md
  axbuild:
    repository: Mostorm-Labs/axbuild
    revision: 863238a718045f320ceb5715d235ccc895fa6e57
    files:
      - src/axbuild/contracts.py
      - src/axbuild/model.py
      - src/axbuild/provider.py
      - src/axbuild/resolver.py
      - src/axbuild/store.py
      - src/axbuild/transport.py
      - src/axbuild/archive.py
      - examples/providers/nearcast_like.py
```

Known NearCast reality that must be preserved:

- Current CI discovers the legacy archive using `NEARCAST_AIRPLAY_DEPS_URL` and verifies `NEARCAST_AIRPLAY_DEPS_SHA256`.
- `Restore-AirPlayDependencies.ps1` already validates GStreamer, vcpkg, DNSSD, Bonjour, WebView2 and the `aacparse` GStreamer feature.
- `New-AirPlayDependencyPackage.ps1` writes `manifest.json`, but its `createdAt` and `sources` fields contain nondeterministic/local-machine data and must not become seed identity Authority.
- NearCast is a private repository. The seed producer must fail closed if executed from a non-private repository.
- `THIRD_PARTY_NOTICES.md` identifies unresolved external redistribution considerations. Therefore the seed contract is `internal-ci-only`, with `externalRedistributionQualified: false`.

## P30 Plan Ref

The executor MUST implement the exact task decomposition and identity algorithm in:

```text
docs/superpowers/plans/2026-09-10-nearcast-airplay-seed-release.md
```

The exact durable `package_ref` and `package_materialization_ref` are supplied by the P32 surface handoff after this package and plan are committed together.

## Scope Contract

### Required changes

```yaml
required_changes:
  create:
    - deps/nearcast-airplay/provenance-policy-v1.json
    - tools/axbuild/__init__.py
    - tools/axbuild/nearcast_airplay_seed.py
    - tools/axbuild/nearcast_airplay_provider.py
    - tools/axbuild/resolve_nearcast_airplay.py
    - tools/axbuild/tests/__init__.py
    - tools/axbuild/tests/test_nearcast_airplay_seed.py
    - tools/axbuild/tests/test_nearcast_airplay_provider.py
    - .github/workflows/airplay-sdk-seed-release.yml
  modify:
    - scripts/Restore-AirPlayDependencies.ps1
    - scripts/Test-NearCastScriptTools.ps1
    - .github/workflows/windows-build.yml
```

### Required behavior

1. `Restore-AirPlayDependencies.ps1` exposes `VerifiedArchiveOutputPath` and preserves the exact SHA-verified input archive bytes when requested.
2. Existing restore behavior remains backward compatible when `VerifiedArchiveOutputPath` is omitted.
3. The seed metadata tool ignores legacy manifest `createdAt` and local `sources` for semantic identity.
4. The seed metadata tool derives deterministic artifact/release-set identities exactly as frozen in the P30 plan.
5. Qualification validates the existing AirPlay layout, Windows x64 target, GStreamer >= 1.22, Bonjour >= 3.0.0.0, `x64-windows` vcpkg triplet and `copiedRuntimeFeatureProbe == passed`.
6. Provenance output records exact content evidence while explicitly preserving `internal-ci-only`, `legacyAdoption: true`, and `externalRedistributionQualified: false`.
7. The real NearCast AxBuild provider uses AxBuild public contracts; it must not copy resolver/store/transport logic into NearCast.
8. A local-mirror unit test proves clean Store materialization and offline replay.
9. The manual seed producer is pinned to AxBuild commit `863238a718045f320ceb5715d235ccc895fa6e57`.
10. The producer refuses to mutate an existing release tag and publishes only a prerelease in a private repository.
11. The producer, once dispatched in the successor slice, runs AxBuild contract validation plus clean Store and offline Store resolution before declaring its run successful.
12. Ordinary NearCast Windows PR CI runs the new AxBuild integration unit tests.

### Forbidden changes

```yaml
forbidden_changes:
  - create_or_publish_actual_github_seed_release_in_this_slice
  - add_or_promote_checked_in_nearcast-airplay-sdk.lock.json_in_this_slice
  - replace_existing_NEARCAST_AIRPLAY_DEPS_URL_or_SHA_consumer
  - remove_or_change_existing_Actions_cache_behavior
  - modify_CMakeLists.txt
  - modify_src_or_include_product_code
  - modify_Axent_or_AXTP_code_or_contracts
  - modify_third_party_submodule_pins
  - change_media_timing_or_AirPlay_behavior
  - change_installer_or_product_packaging_behavior
  - split_nearcast-airplay_into_multiple_dependency_families
  - claim_external_or_public_redistribution_qualification
  - mutate_existing_GitHub_release_tags_or_assets
  - use_floating_AxBuild_main
```

## Non-goals

- No Axiom migration.
- No AxBuild core changes.
- No company-wide producer/classifier framework.
- No deterministic rebuild of the underlying GStreamer/AirPlay bundle.
- No consumer migration from legacy URL/SHA to the new lock.
- No public distribution of dependency assets.
- No legal conclusion beyond the explicit internal-only engineering boundary.

## Frozen Test / Oracle Contract

```yaml
tests:
  required:
    - id: PY-SEED-UNIT
      command_or_oracle: python -m unittest tools.axbuild.tests.test_nearcast_airplay_seed -v
      expected_result: exit 0; all tests PASS
      blocking_reason: seed identity and qualification semantics are part of the frozen artifact contract
    - id: PY-PROVIDER-UNIT
      command_or_oracle: python -m unittest tools.axbuild.tests.test_nearcast_airplay_provider -v
      expected_result: exit 0; clean Store and offline replay PASS
      blocking_reason: first real NearCast provider must prove AxBuild compatibility before hosted producer installation
    - id: PY-ALL
      command_or_oracle: python -m unittest discover -s tools/axbuild/tests -p "test_*.py" -v
      expected_result: exit 0; all NearCast AxBuild integration tests PASS
      blocking_reason: aggregate regression oracle
    - id: SCRIPT-TOOLS
      command_or_oracle: .\scripts\Test-NearCastScriptTools.ps1
      expected_result: exit 0
      blocking_reason: repository script/tooling contract must remain valid
    - id: AXTP-BOUNDARY
      command_or_oracle: .\scripts\Test-AxtpDependencyBoundary.ps1
      expected_result: exit 0
      blocking_reason: dependency-supply work must not cross the NearCast/Axent/AXTP ownership boundary
    - id: DIFF-CHECK
      command_or_oracle: git diff --check
      expected_result: exit 0
      blocking_reason: repository hygiene
    - id: SCOPE-DIFF
      command_or_oracle: changed paths are limited to required_changes plus this plan/package materialization
      expected_result: no product source/CMake/submodule/package behavior changes
      blocking_reason: this slice is tooling-only by Authority
```

## Hosted Verification

```yaml
hosted_verification:
  required:
    - provider: github-actions
      workflow: Windows Build
      trigger: pull_request
      binding: exact_result_revision
      expected_result: completed/success
  optional: []
```

The manual `AirPlay SDK Seed Release` workflow is **not** required to run in this package and MUST NOT be dispatched during this package. Its dispatch belongs to successor Slice B after the workflow is present on `main`.

## Evidence Boundary

```yaml
evidence:
  blocking:
    - exact PR head/result revision in Mostorm-Labs/NearCast
    - reviewer-resolvable PR/head materialized_ref
    - exact GitHub Actions Windows Build run/job refs for that result revision
  corroborative:
    - local command transcripts
    - local worktree paths
```

Local-only results do not satisfy the durable review boundary.

## EXECUTION_CLOSURE_CONTRACT

```yaml
EXECUTION_CLOSURE_CONTRACT:
  implementation:
    required_changes:
      - add deterministic internal-only seed metadata/provenance generator
      - preserve exact verified legacy archive bytes on demand
      - add real NearCast nearcast-airplay AxBuild provider
      - add clean Store and offline replay tests
      - add manual private prerelease producer workflow pinned to AxBuild 863238a718045f320ceb5715d235ccc895fa6e57
      - add new tests to ordinary Windows PR CI
    forbidden_changes:
      - actual seed release publication
      - checked-in nearcast-airplay-sdk.lock.json promotion
      - current consumer migration
      - AxBuild core changes
      - product/CMake/Axent/AXTP/submodule changes
      - external redistribution claim
      - existing release mutation

  tests:
    required:
      - id: PY-ALL
        command_or_oracle: python -m unittest discover -s tools/axbuild/tests -p "test_*.py" -v
        expected_result: PASS
        blocking_reason: validates seed identity, qualification, provider, Store and offline replay
      - id: SCRIPT-TOOLS
        command_or_oracle: .\scripts\Test-NearCastScriptTools.ps1
        expected_result: PASS
        blocking_reason: validates repository tooling contracts
      - id: AXTP-BOUNDARY
        command_or_oracle: .\scripts\Test-AxtpDependencyBoundary.ps1
        expected_result: PASS
        blocking_reason: prevents ownership boundary regression
      - id: DIFF-CHECK
        command_or_oracle: git diff --check
        expected_result: PASS
        blocking_reason: repository hygiene
      - id: SCOPE-DIFF
        command_or_oracle: inspect diff against f57e1c66efe7e641ef1acada9df44581ce8e9f5f
        expected_result: only frozen tooling/docs/workflow scope changed
        blocking_reason: package scope is fixed

  hosted_verification:
    required:
      - workflow: Windows Build
        provider: github-actions
        result_binding: exact PR head
        expected_result: success
    optional: []

  evidence:
    blocking:
      - exact result_revision
      - reviewer-accessible materialized_ref
      - exact Windows Build provider run/job refs
    corroborative:
      - local unit-test output
      - local script-test output

  terminal_success:
    all_of:
      - all required implementation changes are present
      - no forbidden changes are present
      - all frozen local oracles pass
      - execution branch is pushed and a reviewer-resolvable PR/head exists
      - required Windows Build hosted verification succeeds at exact result revision
      - no seed release was published and no lock was promoted in this slice

  terminal_blockers:
    explicit_classes:
      - AUTHORITY_CONFLICT
      - MISSING_REQUIRED_INPUT
      - ENVIRONMENT_BLOCKER
      - FROZEN_VERIFICATION_FAILURE
      - NEW_HIGH_IMPACT_FAILURE_MODE
      - BLOCKED_REPOSITORY_IDENTITY
      - BLOCKED_EVIDENCE
      - BLOCKED_EXECUTION_DIVERGENCE

  return_policy:
    continue_until_terminal_state: true
```

## Blocked Return Behavior

- If repository identity or anchor ancestry cannot be established, return `BLOCKED_REPOSITORY_IDENTITY` or `BLOCKED_EXECUTION_DIVERGENCE`; do not edit.
- If implementing the frozen identity/provenance contract requires a semantic choice not present in this package/plan, return `AUTHORITY_CONFLICT`; do not redesign the seed contract.
- If exact AxBuild `863238a718045f320ceb5715d235ccc895fa6e57` cannot be installed or GitHub-hosted verification cannot execute, return `ENVIRONMENT_BLOCKER` with the exact failing dependency.
- If a frozen local or hosted oracle fails because of the implementation, repair within this package and continue until terminal success or another explicit blocker.
- If work reveals a high-impact dependency-supply failure mode not covered by the frozen qualification, return `NEW_HIGH_IMPACT_FAILURE_MODE`; do not silently weaken or extend the gate.
- If a reviewer-accessible PR/head or required hosted run refs cannot be materialized, return `BLOCKED_EVIDENCE`; local commits are insufficient.

## P32 Return Contract

A successful P32 return MUST carry:

```yaml
stage: P32
stage_owner: aegis-implementation
status: READY_FOR_CONTROL_REVIEW
repository:
  provider: github
  full_name: Mostorm-Labs/NearCast
result_revision: <exact PR head revision>
materialized_ref: <reviewer-resolvable exact PR/head ref>
evidence_input_refs: []
provider_run_refs:
  - <exact GitHub Actions Windows Build run/job identity>
```

The executor MUST NOT emit or imply P34 PASS.

## Successor Boundary

Successful completion of this package does not authorize automatic Slice B execution. After review/integration of Slice A, `aegis-implementation` must issue a new P31 package for actual seed release materialization and lock promotion. Direct substantive chaining is forbidden.
