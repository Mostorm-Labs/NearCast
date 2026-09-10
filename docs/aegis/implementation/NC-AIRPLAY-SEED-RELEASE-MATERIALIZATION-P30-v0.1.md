# NC-AIRPLAY-SEED-RELEASE-MATERIALIZATION-P30-v0.1

## Stage

P30 Implementation Planning

## Owner

aegis-implementation

## Successor Slice

NearCast AirPlay Seed Release Materialization

## Purpose

Create the successor implementation package after the completed AirPlay seed tooling slice.

This slice converts the existing qualified tooling into an immutable internal seed release without changing NearCast runtime consumers.

## Repository

```yaml
repository:
  provider: github
  full_name: Mostorm-Labs/NearCast
```

## Dependency

Previous slice:

```yaml
name: NearCast AirPlay Seed Release Tooling
result_revision: c6559f9ecdb91cfa308742b7b73ab27ab9684fbb
```

## Scope

Allowed:

- Generate immutable internal GitHub Release assets.
- Generate `nearcast-airplay-sdk-index.json`.
- Generate `nearcast-airplay-sdk.lock.json`.
- Generate provenance metadata.
- Validate AxBuild resolution against the published seed release.

Forbidden:

- Change NearCast AirPlay runtime behavior.
- Change AXTP/Axent contracts.
- Replace the existing dependency consumer automatically.
- Delete or mutate previous dependency archives.
- External redistribution qualification.

## Release Identity

```yaml
family: nearcast-airplay
kind: runtime
target: windows-x64
variant: release
owner: Mostorm-Labs/NearCast
```

## Required Boundaries

Release creation and consumer promotion are separate operations.

Producer:

```text
archive
 -> index
 -> provenance
 -> immutable release
```

Promotion:

```text
sdk-lock
 -> consumer migration PR
```

They must not occur in the same change.

## Required Review Outputs

P31 package must freeze:

- release tag format
- asset naming
- releaseSetId generation
- rollback path
- AxBuild verification commands

No P32 implementation begins until P31 execution closure is frozen.
