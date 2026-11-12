# Windows development prereleases

`Windows Release` can explicitly publish a side-branch development prerelease.
Its default remains a current-main formal release using published protocol inputs.

```powershell
$sourceCommit = (git rev-parse origin/codex/touchback-rx-joint-debug).Trim()
gh workflow run windows-release.yml --ref codex/touchback-rx-joint-debug `
  -f version=1.0.12 -f development=true `
  -f source_branch=codex/touchback-rx-joint-debug `
  -f source_commit=$sourceCommit
```

The workflow definition/tooling and product source use separate clean checkouts.
The source must equal the exact remote side-branch tip at dispatch and again before
tagging. The tag targets that product source, not the tooling commit. Never move
an existing tag or rerun a build; dispatch a new run for a new build number.

The development release tooling is now integrated into the product branch, so
dispatch from that branch directly. The two checkouts can use the same commit;
the provenance still records both identities. Actions' branch column identifies
the workflow ref, while its run title identifies the product source explicitly.

Development mode verifies all local AXTP snapshot files, the snapshot fingerprint,
the generated manifest identity, generated artifact byte equality and protocol
metadata. It does not restore or modify released bindings. Existing Windows native,
ControlPlane, package integration and dependency checks remain mandatory.

The runtime ZIP and MSI contain `build-provenance.json`, including exact source,
tooling, protocol identity and `development-prerelease` channel. The GitHub Release
is a prerelease with `make_latest=false`; Mosapi upload is skipped. The version is
`X.Y.Z.Build`, where Build is the unique existing Windows Release run number.

Use matching development TX/NA20 firmware. These packages do not establish a
published AXTP version. Read release notes for known issues before testing.

Development builds use the Windows Server 2025 / Visual Studio 2026 runner to
match the tested local compiler; VS 2022 rejects current embedded UI string
literals with C2026. Formal builds retain their existing Windows 2022 runner.
