---
name: nearcast-release-promote
description: NearCast release promotion workflow for preparing codex-develop to main releases, release PRs, release tags, and hotfix back-merges. Use when the user says to publish, release, promote develop to main, prepare a release PR, tag a version, or prepare a hotfix back-merge.
---

# NearCast Release Promote

## Overview

Use this skill to promote NearCast changes from `codex-develop` into `main` through a protected PR flow. Keep `main` release-only: never push directly to `main`, and never tag a release from a branch other than updated `main`.

## Branch Rules

- `main` is the release branch.
- `codex-develop` is the integration branch.
- Normal work enters `codex-develop` first.
- Release promotion is `codex-develop` -> PR -> `main`.
- Hotfix work starts from `main`, PRs to `main`, then must be merged back to `codex-develop`.

## Before Acting

1. Run `git status --short --branch`.
2. If there are uncommitted changes, do not switch branches or overwrite them. Ask whether to pause, stash, commit, or keep working in place.
3. Run `git fetch --all --prune`.
4. Confirm both `origin/main` and `origin/codex-develop` exist.
5. Confirm the current repository is NearCast before applying NearCast-specific rules.

## Promote codex-develop to main

Use when the user asks to prepare a release, promote the development branch, or create a release PR.

1. Check divergence:

```powershell
git fetch --all --prune
git rev-list --left-right --count origin/main...origin/codex-develop
git log --oneline origin/main..origin/codex-develop
```

2. If `codex-develop` has no commits ahead of `main`, say there is nothing to promote.
3. If `main` has commits not in `codex-develop`, warn the user and recommend back-merging `main` to `codex-develop` first unless this is an explicit hotfix release.
4. Ensure `codex-develop` has passed expected checks. If local validation is requested, prefer `git diff --check` plus the project-specific build/test command requested by the user.
5. Create or update a PR from `codex-develop` to `main`:

```powershell
gh pr list --head codex-develop --base main --json number,url,state,title
gh pr create --base main --head codex-develop --title "<release title>" --body "<summary and verification>"
```

If `gh pr create` fails because of local Git detection, use `gh api repos/<owner>/<repo>/pulls -X POST` as a fallback.

6. Final response must include the PR URL, source branch, target branch, and validation performed.

## Tag a Release

Only tag when the user explicitly asks to publish a version such as `v0.9.0`.

1. Confirm the release PR is merged.
2. Update local `main`:

```powershell
git checkout main
git pull --ff-only origin main
```

3. Confirm the requested tag does not already exist:

```powershell
git tag --list vX.Y.Z
git ls-remote --tags origin vX.Y.Z
```

4. Create and push the tag:

```powershell
git tag vX.Y.Z
git push origin vX.Y.Z
```

5. Tell the user the tag pushed and that the `Windows Release` workflow should build the release artifacts.

## Hotfix Back-Merge

After a hotfix PR merges into `main`, ensure the fix returns to `codex-develop`.

Preferred path:

```powershell
git checkout codex-develop
git pull --ff-only origin codex-develop
git merge origin/main
git push origin codex-develop
```

If branch protection requires PRs into `codex-develop`, create a PR from `main` to `codex-develop` instead of pushing directly.

## PR Body Template

Use a concise body:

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

- Never force-push `main`.
- Never delete `main` or `codex-develop`.
- Never create a release tag from `codex-develop`.
- Do not hide failed or skipped checks; report them plainly.
