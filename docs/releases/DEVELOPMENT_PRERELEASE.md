# Windows development prereleases

`Windows Release` can explicitly publish a side-branch development prerelease.
Its default remains a current-main formal release using published protocol inputs.

```powershell
$sourceCommit = (git rev-parse origin/codex/touchback-rx-joint-debug).Trim()
gh workflow run windows-release.yml --ref codex-develop `
  -f version=1.0.12 -f development=true `
  -f source_branch=codex/touchback-rx-joint-debug `
  -f source_commit=$sourceCommit
```

The workflow definition/tooling and product source use separate clean checkouts.
The source must equal the exact remote side-branch tip at dispatch and again before
tagging. The tag targets that product source, not the tooling commit. Never move
an existing tag or rerun a build; dispatch a new run for a new build number.

Dispatch the workflow from `codex-develop`. Actions' branch column identifies
the workflow ref, and the run title and release tag identify the product source.
The signing runner uses the reviewed tooling revision pinned in
`windows-sign-release.yml` on main.

For an older snapshot, `receiver_test_fixture_commit` accepts a reviewed,
test-only descendant included in the workflow checkout. It may update the two
native receiver window and touchback test fixtures. CTest still runs the full
suite. The checkout is restored after testing, and the product EXE SHA-256
must match the build from the original source.

Development mode verifies all local AXTP snapshot files, the snapshot fingerprint,
the generated manifest identity, generated artifact byte equality and protocol
metadata. It does not restore or modify released bindings. Existing Windows native,
ControlPlane, package integration and dependency checks remain mandatory.

The runtime ZIP and MSI contain `build-provenance.json`, including exact source,
tooling, protocol identity and `development-prerelease` channel. The workflow
signs the EXEs and MSI, checks the GitHub prerelease assets and uploads the
verified MSI and script-tools pairs to Mosapi alpha. The version is
`X.Y.Z.Build`, where Build is reserved on the `build-counter` branch.

Use matching development TX/NA20 firmware. These packages do not establish a
published AXTP version. Read release notes for known issues before testing.

Development builds use the Windows Server 2025 / Visual Studio 2026 runner to
match the tested local compiler; VS 2022 rejects current embedded UI string
literals with C2026. Formal builds retain their existing Windows 2022 runner.

Set `self_hosted=true` to build, test, sign, and publish on the registered
`nearcast-windows-signing` Windows host. The workflow runs the same checks
and transfers artifacts between jobs when GitHub-hosted compute is unavailable.
The runner account needs x64 MSVC 14.50 or newer, a Windows SDK, CMake, Ninja,
Git for Windows, GitHub CLI, PowerShell 7, Bonjour, and an interactive session for UI tests.
The workflow installs Node. Put the x64 MSVC Rust toolchain and Cargo under
the host's `NearCastReleaseCI\rustup` and `NearCastReleaseCI\cargo`
directories when the ControlPlane debugger needs rebuilding. If the installed
Visual Studio provides an older compiler, the runner can use an x64 MSVC toolset under
`%LOCALAPPDATA%\NearCastReleaseCI\MSVC` with the installed Windows SDK.
A local dependency archive named `<locked-sha256>.zip` under
`%LOCALAPPDATA%\NearCastReleaseCI\dependencies` is optional. The release
checks the archive against the locked SHA-256.

When the runner's working directory contains spaces, set the repository
variable `WINDOWS_RELEASE_WORKSPACE` to a space-free junction to the same
NearCast checkout. The runner uses that path for Windows build and test scripts.
