# Windows development prereleases

`Windows Release` uses the Windows signing host by default. Dispatch from
`codex-develop` to build its current tip as a GitHub prerelease and Mosapi alpha.
Dispatch from `main` for a formal release with published AXTP inputs.

```powershell
gh workflow run windows-release.yml --ref codex-develop -f version=1.0.12
```

To publish a separate development branch, specify its exact source commit.

```powershell
$sourceCommit = (git rev-parse origin/codex/touchback-rx-joint-debug).Trim()
gh workflow run windows-release.yml --ref codex-develop `
  -f version=1.0.12 -f development=true `
  -f source_branch=codex/touchback-rx-joint-debug `
  -f source_commit=$sourceCommit
```

The workflow definition and product source use separate clean checkouts. The
source must match the remote branch tip during preflight and remain outside
`main` at that point. If `codex-develop` advances during a local release,
publication accepts the validated commit while it remains in the branch history.
A side-branch prerelease checks the exact remote tip again before publication.
The tag targets the validated commit. A new build reserves a fresh number.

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

The D3D11 and H.264 source controls fixtures exercise dark and light video
through hide/show, resize, maximize/restore and source rebinding. They require
at least 3:1 contrast between each rendered icon and its button face. The
static GDI fixture checks exact matte colors, and the patterned D3D11 fixture
checks for horizontal bands at each button. This keeps the playback checks
stable across valid hover states while retaining dedicated material coverage.

The runtime ZIP and MSI contain `build-provenance.json`, including exact source,
tooling, protocol identity and `development-prerelease` channel. The workflow
signs the EXEs and MSI, checks the GitHub prerelease assets and uploads the
verified MSI and script-tools pairs to Mosapi alpha. The version is
`X.Y.Z.Build`, where Build is reserved on the `build-counter` branch.

Use matching development TX/NA20 firmware. These packages do not establish a
published AXTP version. Read release notes for known issues before testing.

## Windows release assets

The version-matched NearCast script-tools archive and its SHA-256 sidecar keep
the Launcher entry points and launch receipt at their established paths.
Launcher uses these files during installation and replaces the script tree as
a unit. The MSI and script-tools pairs are also the four Mosapi alpha assets.

GitHub Releases also provides NearCast Tools as
`NearCast-Tools-vX.Y.Z.Build-windows-x64.zip` with a SHA-256 sidecar. It contains
the Debugger, `axtpctl.exe`, `axdptool.exe` with `axdp.dll`, the NA20/NT10
pairing utility, and the mDNS diagnostic script. The existing signer verifies
and signs the four tool EXEs in its private input archive. Publication splits
the files into the two public archives and writes their checksums.

## Signer touch diagnostics

Run the standalone Win32 touch probe and the two receiver touchback cases on
the configured signing host. Keep its desktop logged in, unlocked and idle
while the fixtures are running.

```powershell
gh workflow run windows-release.yml --ref codex-develop `
  -f version=1.0.12 -f self_hosted=true -f native_touch_diagnostics=true
```

The job checks out the workflow commit and compiles the test fixture. It
records native input results without reserving a build number or publishing.

## Windows runners

The default `windows-ci-01` service builds and signs in one job, then publishes
the local packages to GitHub Release and Mosapi alpha. On this host, the CTest
step runs in the dedicated `NearCastRxUi` desktop session. The service waits
for the result of the same build before it signs the package.
Set `self_hosted=false` to explicitly use GitHub-hosted build capacity.
Hosted development builds use Windows Server 2025 / Visual Studio 2026.
Hosted formal builds use Windows 2022. Hosted builds transfer packages through
Actions artifacts.
The runner account needs x64 MSVC 14.50 or newer, a Windows SDK, CMake, Ninja,
Git for Windows, GitHub CLI, PowerShell 7, Bonjour, and an interactive session for UI tests.
The workflow uses a fixed Node 22 patch release. Put the x64 MSVC Rust toolchain and Cargo under
the host's `NearCastReleaseCI\rustup` and `NearCastReleaseCI\cargo`
directories when the ControlPlane debugger needs rebuilding. If the installed
Visual Studio provides an older compiler, the runner can use an x64 MSVC toolset under
`%LOCALAPPDATA%\NearCastReleaseCI\MSVC` with the installed Windows SDK.

The self-hosted job keeps caches in the release service account's private
local application data directory. Keep write access limited to that account
and Windows administrators. The job reuses the local npm cache and pnpm store
through locked installs and stores the Debugger's Cargo intermediates by
toolchain and build configuration. The packaged Debugger is built for the
current RX release version. AirPlay uses the SHA-256 in the source
checkout's dependency lock to verify the local ZIP on each build. A missing
or corrupt ZIP is downloaded, verified, and saved under that digest. Git
reuses submodule objects and prepares clean worktrees at the recorded commits.

When the runner's working directory contains spaces, set the repository
variable `WINDOWS_RELEASE_WORKSPACE` to a space-free junction to the same
NearCast checkout. The runner uses that path for Windows build and test scripts.

## Resume a signed local batch

If publication stops after **Preserve signed packages** succeeds, dispatch from
the original release branch with the exact tag in `resume_signed_tag`. For example,
for a signed prerelease that already reserved build 226:

```powershell
gh workflow run windows-release.yml --ref codex-develop -f resume_signed_tag=v1.0.12.226
```

The signing runner keeps the staged packages and original run receipt under
`%LOCALAPPDATA%\NearCastReleaseCI\signed-releases\<tag>`. Resume verifies the
original signing job, its GitHub manifest receipt, and all local package hashes.
It publishes the original tag and version, skips exact assets already present in
a draft, and verifies GitHub Release and Mosapi alpha. Successful publication
clears the local archive. A retained archive belongs to its original signing
host and requires that build's GitHub check record.

Use `existing_tag` to backfill Mosapi from an already published GitHub Release
when the local archive has been cleared.
