---
name: nearcast-submodule-sync
description: Verify or synchronize NearCast's UxPlay submodule across its GitHub source and Gitee mirror. Use for UxPlay remote changes, mirror checks, and publishing a new pinned UxPlay commit.
---

# NearCast Submodule Sync

## Overview

NearCast checks out `third_party/uxplay` from GitHub. When publishing a UxPlay update, publish the same commit to GitHub and Gitee before advancing the NearCast pin.

## Known NearCast Submodule Layout

Expected UxPlay path:

```text
third_party/uxplay
```

Use the following remote layout for updates.

```text
origin -> https://github.com/Mostorm-Labs/NearCast-UxPlay.git
gitee  -> https://gitee.com/auditoryworks_hamedal/UxPlay.git
```

Inspect the effective fetch and push URLs with `git -C third_party/uxplay remote -v`. Reuse an existing Gitee alias if present and use its name in the commands below.

After changing `.gitmodules` in an existing checkout, sync the local URL. Add the Gitee remote if the checkout has no Gitee alias.

```powershell
git submodule sync -- third_party/uxplay
git -C third_party/uxplay remote add gitee https://gitee.com/auditoryworks_hamedal/UxPlay.git
```

## Verification Workflow

Use when the user asks whether remotes are synchronized.

1. Check parent repository state:

```powershell
git status --short --branch
git submodule status third_party/uxplay
git config -f .gitmodules --get-regexp "submodule\.third_party/uxplay\..*"
```

2. Check submodule state:

```powershell
git -C third_party/uxplay status --short --branch
git -C third_party/uxplay remote -v
git -C third_party/uxplay branch -vv -a
```

3. Fetch the GitHub source and Gitee mirror separately. Verify that Git URL rewriting routes each request to the intended host.

```powershell
git -C third_party/uxplay fetch origin --prune
git -C third_party/uxplay fetch gitee --prune
```

4. Determine the tracked branch. Prefer `.gitmodules` branch value; otherwise use current branch:

```powershell
git config -f .gitmodules --get submodule.third_party/uxplay.branch
git -C third_party/uxplay branch --show-current
```

5. Compare HEAD and remote branch tips:

```powershell
git -C third_party/uxplay rev-parse HEAD origin/<branch> gitee/<branch>
git -C third_party/uxplay rev-list --left-right --count origin/<branch>...gitee/<branch>
git -C third_party/uxplay rev-list --left-right --count HEAD...origin/<branch>
git -C third_party/uxplay rev-list --left-right --count HEAD...gitee/<branch>
```

6. Report the pinned commit, both branch tips, and divergence counts. The mirror is synchronized when the remote tips match. The parent Git link can intentionally pin an earlier commit.

## Sync Workflow

Use when the user asks to update or synchronize UxPlay.

1. Fetch both remotes and identify the exact commit to publish. Verify that it can fast-forward both remote branches. If both branches contain unique commits, report the divergence and confirm the intended history.
2. Push the same commit to both remotes. This example publishes local `HEAD` to the branch configured in `.gitmodules`.

```powershell
$branch = git config -f .gitmodules --get submodule.third_party/uxplay.branch
$revision = git -C third_party/uxplay rev-parse HEAD
$refspec = $revision + ':refs/heads/' + $branch
git -C third_party/uxplay push origin $refspec
if ($LASTEXITCODE -ne 0) { throw 'UxPlay push to GitHub failed' }
git -C third_party/uxplay push gitee $refspec
if ($LASTEXITCODE -ne 0) { throw 'UxPlay push to Gitee failed' }
```

3. Fetch both remotes again and verify that both branch tips equal the published commit. If either push fails, report the partial update and keep the NearCast pin until the mirror is verified.

## Parent Pointer Handling

After changing the submodule commit checked out in `third_party/uxplay`, check whether the parent repository now has a submodule pointer change:

```powershell
git status --short
git diff --submodule
```

Advance the parent Git link only when the user asks to update the pinned UxPlay revision. When changing the canonical URL, update the tracked `.gitmodules` entry and preserve the existing Git link. Check the pinned commit in a fresh recursive checkout from GitHub.

## Safety

- Use fast-forward pushes. Force-pushing requires explicit authorization for the exact branch.
- Change `.gitmodules` only when changing the requested canonical URL or branch.
- If `third_party/uxplay` has uncommitted changes, stop before checkout, reset, pull, or merge.

## Final Response

Include:

- Submodule path.
- Current branch and HEAD commit.
- Parent pinned commit.
- Remote URLs.
- Compared branch.
- `origin` tip and `gitee` tip.
- Divergence counts.
- Any push performed.
- Whether the parent repository pointer changed.
