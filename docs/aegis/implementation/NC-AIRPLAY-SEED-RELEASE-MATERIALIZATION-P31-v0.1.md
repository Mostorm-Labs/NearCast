# NC-AIRPLAY-SEED-RELEASE-MATERIALIZATION-P31-v0.1

## Stage

```yaml
stage: P31
stage_owner: aegis-implementation
status: AUTHORIZED_FOR_P32
package_id: NC-AIRPLAY-SEED-RELEASE-MATERIALIZATION-P31-01
execution_branch: codex/nearcast-airplay-seed-release-materialization
```

## Purpose

Create the first immutable internal NearCast AirPlay dependency seed release from the already qualified Slice A tooling.

This package performs release materialization only. It does not migrate consumers.

## Repository Identity

```yaml
repository:
  provider: github
  full_name: Mostorm-Labs/NearCast

base_anchor:
  revision: f57e1c66efe7e641ef1acada9df44581ce8e9f5f
  relation: ancestor

previous_slice:
  name: NC-AIRPLAY-SEED-TOOLING
  result_revision: c6559f9ecdb91cfa308742b7b73ab27ab9684fbb
```

## Current Authority

- AxBuild contract: `Mostorm-Labs/axbuild@863238a718045f320ceb5715d235ccc895fa6e57`
- NearCast AirPlay ownership remains in `Mostorm-Labs/NearCast`.
- Existing dependency archive remains source material, not authority.
- Release index and lock become authoritative only after qualification and promotion.

# EXECUTION_CLOSURE_CONTRACT

```yaml
implementation:
  required_changes:
    - Create immutable internal prerelease workflow for nearcast-airplay runtime.
    - Generate axbuild-compatible release index.
    - Generate nearcast-airplay-sdk.lock.json as release output.
    - Generate provenance artifact.
    - Validate published assets through AxBuild resolver.

  forbidden_changes:
    - No automatic consumer migration.
    - No replacement of current restore path.
    - No NearCast runtime behavior changes.
    - No AXTP/Axent changes.
    - No external redistribution claim.
    - No modification of existing immutable releases.

tests:
  required:
    - id: release-index-validation
      command_or_oracle: axbuild validate-index
      expected_result: release index accepted
      blocking_reason: lock consumer requires valid index

    - id: lock-validation
      command_or_oracle: axbuild validate-lock
      expected_result: lock accepted
      blocking_reason: consumer identity must be explicit

    - id: clean-store-resolution
      command_or_oracle: resolve against empty Store
      expected_result: artifact materializes and validates
      blocking_reason: release must be consumable

    - id: offline-replay
      command_or_oracle: resolve from populated Store with offline mode
      expected_result: no network required
      blocking_reason: reproducible local consumption

hosted_verification:
  required:
    - Windows Build workflow on exact PR revision

  optional:
    - Manual workflow_dispatch producer run

evidence:
  blocking:
    - exact PR head
    - hosted workflow result

  corroborative:
    - generated provenance metadata
    - release notes

terminal_success:
  all_of:
    - immutable internal seed release exists
    - release index validates
    - sdk lock validates
    - AxBuild resolver consumes published artifact
    - offline replay succeeds

terminal_blockers:
  explicit_classes:
    - AUTHORITY_CONFLICT
    - MISSING_REQUIRED_INPUT
    - ENVIRONMENT_BLOCKER
    - FROZEN_VERIFICATION_FAILURE
    - NEW_HIGH_IMPACT_FAILURE_MODE

return_policy:
  continue_until_terminal_state: true
```

## Release Contract

```yaml
family: nearcast-airplay
kind: runtime
target: windows-x64
variant: release
visibility: internal
externalRedistributionQualified: false
```

Expected assets:

```text
nearcast-airplay-runtime-windows-x64-release.zip
nearcast-airplay-sdk-index.json
nearcast-airplay-sdk.lock.json
nearcast-airplay-provenance.json
```

## P32 Exit Boundary

P32 may return only after:

- exact result revision exists;
- reviewer-accessible PR head exists;
- hosted verification references exact revision;
- no consumer migration has occurred.

P32 MUST NOT claim P34 PASS.
