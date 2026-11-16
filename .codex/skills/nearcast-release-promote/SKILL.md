---
name: nearcast-release-promote
description: NearCast release workflow for main-line and side-branch releases, codex-develop-to-main promotion PRs, X.Y.Z.Build release versions, and hotfix back-merges. Use when the user asks to publish or tag a NearCast version, release from main or another branch, promote codex-develop to main, prepare a release PR, or back-merge a hotfix.
---

# NearCast Release Promote

## Overview

Use this skill for both protected `main` promotions and explicit side-branch releases. Never push directly to `main`. Treat the release tag's target commit, not the local checkout name, as the release source.

## Version Policy

New releases use `X.Y.Z.Build`: X.Y.Z follows SemVer and Build is incremented in the repository's `build-version.json`, independently for RX and TX. Trusted CI reserves that same file on the separate `build-counter` metadata branch with a normal fast-forward push, then reuses the exact reserved version for the batch. GitHub run numbers are not version inputs. Failed builds retain their count; never reset it when changing X.Y.Z. Local checkouts have separate copies and must synchronize before publishing. No patch parity convention applies. Existing three-part tags remain historical releases. Each release retry uses a new run and reserves a fresh count; never overwrite published assets. The workflow creates immutable `vX.Y.Z.Build` tags after checks pass. The EXE resource has a 65535 maximum for Build. See docs/VERSIONING.md.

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

## Release from Main

After the promotion PR is merged and verified, dispatch `Windows Release` on `main` with the approved logical version:

```powershell
gh workflow run windows-release.yml --ref main -f version=X.Y.Z
```

Watch the complete run, including GitHub Release and Mosapi upload. GitHub uses a formal Release; Mosapi uses alpha until a human promotes it. Do not manually predict the build number or recreate/move tags. Side-branch publishing requires a separately designed and explicitly authorized workflow.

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
- Release only the validated remote main tip.
- The workflow rechecks main and creates the tag only after validation.
- Do not hide failed or skipped checks.
