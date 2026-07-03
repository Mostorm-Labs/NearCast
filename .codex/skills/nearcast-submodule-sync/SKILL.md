---
name: nearcast-submodule-sync
description: NearCast submodule remote synchronization workflow for checking and syncing third_party/uxplay across its Gitee origin and GitHub mirror remotes, verifying submodule pointers, and reporting divergence. Use when the user asks to sync UxPlay, check submodule remotes, confirm both remotes are aligned, or push missing UxPlay commits.
---

# NearCast Submodule Sync

## Overview

Use this skill to inspect and synchronize NearCast submodules, especially `third_party/uxplay`, which may have both Gitee and GitHub remotes. Default to verification; push to a remote only when the user clearly asks to sync or confirms the direction.

## Known NearCast Submodule Layout

Expected UxPlay path:

```text
third_party/uxplay
```

Known remotes may include:

```text
origin -> https://gitee.com/auditoryworks_hamedal/UxPlay.git
github -> https://github.com/Mostorm-Labs/NearCast-UxPlay.git
```

Do not assume remote names blindly; always inspect `git -C third_party/uxplay remote -v`.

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

3. Fetch all submodule remotes:

```powershell
git -C third_party/uxplay fetch --all --prune
```

If fetch-all is unreliable because of credential or mirror issues, fetch each known remote separately:

```powershell
git -C third_party/uxplay fetch origin --prune
git -C third_party/uxplay fetch github --prune
```

4. Determine the tracked branch. Prefer `.gitmodules` branch value; otherwise use current branch:

```powershell
git config -f .gitmodules --get submodule.third_party/uxplay.branch
git -C third_party/uxplay branch --show-current
```

5. Compare HEAD and remote branch tips:

```powershell
git -C third_party/uxplay rev-parse HEAD origin/<branch> github/<branch>
git -C third_party/uxplay rev-list --left-right --count origin/<branch>...github/<branch>
git -C third_party/uxplay rev-list --left-right --count HEAD...origin/<branch>
git -C third_party/uxplay rev-list --left-right --count HEAD...github/<branch>
```

6. Report exact commit IDs, branch names, and divergence counts. If all counts are `0 0`, say the remotes are synchronized.

## Sync Workflow

Use only when the user asks to synchronize or confirms the direction after divergence is reported.

1. If one remote is behind and the other is ahead, identify the source of truth.
2. If local `HEAD` is the desired commit and a remote lacks it, push current branch to that remote:

```powershell
git -C third_party/uxplay push <remote> HEAD:<branch>
```

3. If `origin/<branch>` should update `github/<branch>`:

```powershell
git -C third_party/uxplay push github origin/<branch>:<branch>
```

4. If `github/<branch>` should update `origin/<branch>`:

```powershell
git -C third_party/uxplay push origin github/<branch>:<branch>
```

5. Fetch both remotes again and repeat the comparison.

## Parent Pointer Handling

After changing the submodule commit checked out in `third_party/uxplay`, check whether the parent repository now has a submodule pointer change:

```powershell
git status --short
git diff --submodule
```

If the parent pointer changed because of the requested sync, ask before committing it unless the user explicitly requested a parent repository update.

If only remote references changed and `third_party/uxplay` stayed on the same commit, no parent commit is needed.

## Safety

- Do not force-push submodule remotes unless the user explicitly asks and confirms the exact branch.
- Do not change `.gitmodules` unless the user asks to change the canonical remote or branch.
- Do not update the parent submodule pointer merely to match a remote branch unless the user asks to advance the pinned UxPlay version.
- If `third_party/uxplay` has uncommitted changes, stop before checkout, reset, pull, or merge.
- If remotes diverged with unique commits on both sides, report the divergence and ask which remote is authoritative.

## Final Response

Include:

- Submodule path.
- Current branch and HEAD commit.
- Parent pinned commit.
- Remote URLs.
- Compared branch.
- `origin` tip and `github` tip.
- Divergence counts.
- Any push performed.
- Whether the parent repository pointer changed.
