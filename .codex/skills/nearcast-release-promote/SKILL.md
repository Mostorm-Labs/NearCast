---
name: nearcast-release-promote
description: NearCast release workflow for main-line and side-branch releases, codex-develop-to-main promotion PRs, parity-based vX.Y.Z release tags, and hotfix back-merges. Use when the user asks to publish or tag a NearCast version, release from main or another branch, promote codex-develop to main, prepare a release PR, or back-merge a hotfix.
---

# NearCast Release Promote

## Overview

Use this skill for both protected `main` promotions and explicit side-branch releases. Never push directly to `main`. Treat the release tag's target commit, not the local checkout name, as the release source.

## Version Policy

Use only `vMAJOR.MINOR.PATCH` tags.

- Use an even `PATCH` for a main-line release. Tag exactly the fetched `origin/main` tip.
- Use an odd `PATCH` for a side-branch release. Tag exactly the fetched remote side-branch tip, and require that commit not to be contained in `origin/main`.
- Apply this convention to new releases only; do not reinterpret or rewrite historical tags.
- Require every new release version to be strictly greater than the highest existing remote `vMAJOR.MINOR.PATCH` tag.
- Choose the smallest suitable version when proposing one. Skip a patch value when necessary to preserve parity. After `v0.1.87`, for example, propose `v0.1.88` for `main` and `v0.1.89` for a side branch.
- Never silently change a requested version. If its parity, ordering, source, or uniqueness is invalid, stop and explain the next valid version.

Parity identifies release provenance; it does not replace SemVer compatibility rules. Increment `MAJOR` or `MINOR` when the change requires it, then select a `PATCH` with the required parity.

## Branch Rules

- Keep `main` release-only.
- Use `codex-develop` as the integration branch.
- Send normal work to `codex-develop` first.
- Promote with `codex-develop` -> PR -> `main`.
- Start hotfix work from `main`, merge it through a PR to `main`, then merge it back to `codex-develop`.
- Allow a side-branch tag only when the user explicitly requests a release from that named branch.

## Before Acting

1. Run `git status --short --branch`.
2. If tracked or staged changes exist, do not switch branches, stash, commit, or overwrite them without the user's direction. Unrelated untracked build outputs do not affect an explicit remote-ref tag, but report them.
3. Run `git fetch --all --prune --tags` immediately before validation.
4. Confirm `origin/main`, `origin/codex-develop`, and the requested source branch exist as needed.
5. Confirm the repository is NearCast.

## Promote codex-develop to main

1. Check divergence:

```powershell
git rev-list --left-right --count origin/main...origin/codex-develop
git log --oneline origin/main..origin/codex-develop
```

2. If `codex-develop` has no commits ahead of `main`, report that there is nothing to promote.
3. If `main` has commits not in `codex-develop`, recommend back-merging `main` first unless this is an explicit hotfix release.
4. Run the expected checks.
5. Create or update the protected PR:

```powershell
gh pr list --head codex-develop --base main --json number,url,state,title
gh pr create --base main --head codex-develop --title "<release title>" --body "<summary and verification>"
```

If local repository detection breaks `gh pr create`, use `gh api repos/<owner>/<repo>/pulls -X POST`.

Report the PR URL, source, target, and validation performed.

## Tag a Main-Line Release

Only tag after the user explicitly requests a version and the release PR is merged.

```powershell
git fetch --all --prune --tags
& .\.codex\skills\nearcast-release-promote\scripts\Test-NearCastReleaseTag.ps1 `
  -Tag vX.Y.Z `
  -Channel main
git tag -a vX.Y.Z origin/main -m "Release vX.Y.Z"
git push origin refs/tags/vX.Y.Z
```

The validator requires an even patch, a unique and increasing version, and the exact `origin/main` tip.

## Tag a Side-Branch Release

Require the user to explicitly name the source branch and version. Do not merge or promote the branch as part of this flow.

```powershell
$sourceBranch = "codex/example-side-branch"
$tag = "vX.Y.Z"
git fetch --all --prune --tags
& .\.codex\skills\nearcast-release-promote\scripts\Test-NearCastReleaseTag.ps1 `
  -Tag $tag `
  -Channel side `
  -SourceBranch $sourceBranch
git tag -a $tag "origin/$sourceBranch" -m "Release $tag from $sourceBranch"
git push origin "refs/tags/$tag"
```

The validator requires an odd patch, a unique and increasing version, the exact remote branch tip, and a commit not yet contained in `origin/main`.

In the handoff, label it plainly as a side-branch release and include the source branch and target commit. The existing `Windows Release` workflow treats any pushed `v*` tag alike, including GitHub Release creation and Mosapi upload; do not imply that an odd tag has been promoted to `main`.

## Hotfix Back-Merge

After a hotfix PR merges into `main`, return the fix to `codex-develop`:

```powershell
git checkout codex-develop
git pull --ff-only origin codex-develop
git merge origin/main
git push origin codex-develop
```

If branch protection requires PRs into `codex-develop`, create a `main` -> `codex-develop` PR instead.

## PR Body Template

```markdown
## Summary
- Promote codex-develop to main for release.
- Include the main user-facing changes.

## Verification
- Windows Build expected on PR.
- Local checks run: ...

## Release Notes
- Runtime/dependency notes:
- Known risks:
```

## Safety

- Never force-push or delete `main` or `codex-develop`.
- Never move, replace, or reuse an existing release tag.
- Never tag a local-only commit; tag the validated remote ref explicitly.
- Re-fetch and re-run the validator immediately before creating a tag.
- Do not hide failed or skipped checks.
