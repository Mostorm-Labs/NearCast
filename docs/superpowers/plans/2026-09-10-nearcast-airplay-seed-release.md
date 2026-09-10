# NearCast AirPlay Seed Release Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Turn NearCast's existing Windows x64 AirPlay dependency closure into a reproducible, AxBuild-compatible seed-release pipeline without changing NearCast's current dependency consumer or media behavior.

**Architecture:** Preserve the exact legacy dependency archive bytes, qualify the extracted closure for **internal CI use only**, derive deterministic AxBuild identity/index/lock metadata from the verified archive plus portable manifest facts, and provide a project-owned AxBuild provider for clean-Store/offline resolution tests. The first implementation slice adds tooling and a manual producer workflow only; the actual GitHub seed release and checked-in lock promotion are a successor slice after this tooling is merged to `main`.

**Tech Stack:** PowerShell 7 / Windows Server 2025 GitHub Actions, Python 3.12 standard library, AxBuild pinned at `Mostorm-Labs/axbuild@863238a718045f320ceb5715d235ccc895fa6e57`, GitHub Releases, Python `unittest`.

**Spec:** `Mostorm-Labs/axbuild@863238a718045f320ceb5715d235ccc895fa6e57:docs/dependencies/2026-09-10-dependency-inventory-seed-releases-v0.1.md` and `Mostorm-Labs/axbuild@863238a718045f320ceb5715d235ccc895fa6e57:docs/superpowers/specs/2026-09-10-axbuild-phase1-design.md`

## Global Constraints

- AxBuild family is exactly `nearcast-airplay`.
- Artifact kind is exactly `runtime`.
- Artifact key is exactly `windows-x64-release`.
- Logical target is exactly `windows-x64`; variant is exactly `release`.
- Package contract is exactly `nearcast-airplay-bundle-v1` and continues to represent the existing complete closure rather than prematurely splitting GStreamer/Bonjour/vcpkg/WebView2 into separate families.
- The existing archive bytes are adopted, not rebuilt or recompressed, by the seed-release path.
- Seed-release distribution scope is exactly `internal-ci-only`; external/public redistribution remains explicitly unqualified.
- The GitHub Release is allowed only in the private `Mostorm-Labs/NearCast` repository and must be a prerelease.
- AxBuild must be installed from exact commit `863238a718045f320ceb5715d235ccc895fa6e57`; never use `@main`.
- Existing `NEARCAST_AIRPLAY_DEPS_URL`, `NEARCAST_AIRPLAY_DEPS_SHA256`, and `NEARCAST_AIRPLAY_DEPS_TOKEN` remain the source-discovery mechanism until successor lock promotion. They are not rewritten in this slice.
- Do not change NearCast media behavior, AirPlay/UxPlay behavior, AXTP/Axent boundaries, CMake targets, submodule pins, installer behavior, or current Windows build dependency consumption.
- Do not create a real GitHub dependency release or check in `nearcast-airplay-sdk.lock.json` in this first slice. The producer workflow is installed now and dispatched only after merge in the successor slice.
- Existing release tags are immutable inputs. Never update an existing seed tag or upload replacement bytes under an existing identity.
- Repository guidance in `AGENTS.md` remains binding for implementation mechanics: run the affected Windows tests, AXTP boundary check, `git diff --check`, and hosted Windows CI before review return.

## File Structure

### New files

- `deps/nearcast-airplay/provenance-policy-v1.json` — machine-readable internal-only qualification policy and portable component evidence requirements.
- `tools/axbuild/__init__.py` — package marker for NearCast-owned AxBuild integration tooling.
- `tools/axbuild/nearcast_airplay_seed.py` — deterministic seed metadata/provenance generator and CLI.
- `tools/axbuild/nearcast_airplay_provider.py` — real project-owned `nearcast-airplay` AxBuild provider.
- `tools/axbuild/resolve_nearcast_airplay.py` — thin CLI wrapper used by producer/validation flows.
- `tools/axbuild/tests/__init__.py` — test package marker.
- `tools/axbuild/tests/test_nearcast_airplay_seed.py` — unit tests for manifest normalization, qualification, identity, index and lock generation.
- `tools/axbuild/tests/test_nearcast_airplay_provider.py` — clean Store + offline resolution test using a local mirror fixture.
- `.github/workflows/airplay-sdk-seed-release.yml` — manual private-repo producer used by the successor materialization slice.

### Modified files

- `scripts/Restore-AirPlayDependencies.ps1` — add a verified-archive preservation output without changing existing restore semantics.
- `scripts/Test-NearCastScriptTools.ps1` — assert the archive-preservation contract and new seed tooling/workflow invariants.
- `.github/workflows/windows-build.yml` — run the NearCast-owned AxBuild integration unit tests using the exact AxBuild commit.

### Explicitly untouched in this slice

- `CMakeLists.txt`
- `src/**`
- `include/**`
- `third_party/**`
- `scripts/Package-NearCast-Windows.ps1`
- current AirPlay dependency cache/restore steps in `.github/workflows/windows-build.yml`
- any existing GitHub Release or release tag

---

## Identity and Metadata Contract

`tools/axbuild/nearcast_airplay_seed.py` must use two JSON encodings:

```python
def canonical_bytes(value: object) -> bytes:
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode("utf-8")


def pretty_bytes(value: object) -> bytes:
    return (json.dumps(value, sort_keys=True, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
```

The legacy archive's `manifest.json` contains non-portable `createdAt` and local `sources` paths. They must never participate in semantic identity. Normalize exactly these portable fields:

```python
PORTABLE_MANIFEST_FIELDS = (
    "target",
    "layout",
    "gstreamerRoot",
    "gstreamerVersion",
    "bonjourMinimumVersion",
    "bonjourRuntimeVersion",
    "gstreamerScanner",
    "gstreamerScannerSha256",
    "requiredGstreamerFeatures",
    "optionalGstreamerFeatures",
    "resolvedGstreamerPlugins",
    "copiedRuntimeFeatureProbe",
    "vcpkgTriplet",
    "gstreamerPlugins",
)
```

The artifact identity descriptor is exactly:

```python
artifact_descriptor = {
    "format": "nearcast-airplay-artifact-identity-v1",
    "family": "nearcast-airplay",
    "kind": "runtime",
    "key": "windows-x64-release",
    "target": "windows-x64",
    "variant": "release",
    "packageContract": "nearcast-airplay-bundle-v1",
    "archiveSha256": archive_sha256,
    "archiveSize": archive_size,
    "manifest": normalized_manifest,
}
artifact_identity = hashlib.sha256(canonical_bytes(artifact_descriptor)).hexdigest()
```

The release-set identity is exactly:

```python
release_set_descriptor = {
    "format": "nearcast-airplay-release-set-v1",
    "family": "nearcast-airplay",
    "artifacts": [artifact_identity],
}
release_set_id = hashlib.sha256(canonical_bytes(release_set_descriptor)).hexdigest()
release_tag = f"nearcast-airplay-sdk-v1-{release_set_id[:16]}"
```

The fixed release asset names are:

```text
nearcast-airplay-runtime-windows-x64-release.zip
nearcast-airplay-sdk-index.json
nearcast-airplay-provenance.json
nearcast-airplay-release-notes.md
```

The generated AxBuild index must be:

```json
{
  "format": "axbuild-release-index-v1",
  "family": "nearcast-airplay",
  "releaseSetId": "<computed release_set_id>",
  "artifacts": [
    {
      "kind": "runtime",
      "key": "windows-x64-release",
      "identity": "<computed artifact_identity>",
      "asset": "nearcast-airplay-runtime-windows-x64-release.zip",
      "sha256": "<exact preserved archive SHA256>",
      "size": 0,
      "metadata": {
        "target": "windows-x64",
        "variant": "release",
        "packageContract": "nearcast-airplay-bundle-v1",
        "distributionScope": "internal-ci-only"
      }
    }
  ]
}
```

`size` is the actual archive byte count, not zero in generated output.

The generated AxBuild lock must use the exact pretty-printed index bytes to calculate `indexSha256`:

```json
{
  "format": "axbuild-sdk-lock-v1",
  "family": "nearcast-airplay",
  "repository": "Mostorm-Labs/NearCast",
  "releaseTag": "<computed tag>",
  "releaseSetId": "<computed release_set_id>",
  "indexAsset": "nearcast-airplay-sdk-index.json",
  "indexSha256": "<SHA256 of exact emitted index file bytes>"
}
```

The provenance file must state `distributionScope: internal-ci-only`, `externalRedistributionQualified: false`, and `legacyAdoption: true`. It must include exact archive/manifest/component evidence hashes and must never convert local source paths from the legacy manifest into trusted source provenance.

---

### Task 1: Add deterministic seed metadata and qualification tooling

**Files:**
- Create: `deps/nearcast-airplay/provenance-policy-v1.json`
- Create: `tools/axbuild/__init__.py`
- Create: `tools/axbuild/nearcast_airplay_seed.py`
- Create: `tools/axbuild/tests/__init__.py`
- Create: `tools/axbuild/tests/test_nearcast_airplay_seed.py`

**Interfaces:**
- Consumes: a verified archive path and its extracted bundle root.
- Produces: `SeedDocuments`, release tag, release index, SDK lock, provenance file and release notes.

Use these public Python interfaces:

```python
@dataclass(frozen=True)
class SeedDocuments:
    release_tag: str
    artifact_identity: str
    release_set_id: str
    archive_sha256: str
    archive_size: int
    index: dict[str, object]
    lock: dict[str, object]
    provenance: dict[str, object]


def normalize_bundle_manifest(raw: Mapping[str, Any]) -> dict[str, Any]: ...
def inspect_bundle(bundle_root: Path) -> dict[str, Any]: ...
def build_seed_documents(archive: Path, bundle_root: Path, repository: str) -> SeedDocuments: ...
def write_seed_documents(documents: SeedDocuments, archive: Path, output_dir: Path) -> None: ...
```

- [ ] **Step 1: Write failing qualification and identity tests**

Create tests that build a temporary bundle tree containing:

```text
manifest.json
gstreamer/1.0/msvc_x86_64/lib/pkgconfig/gstreamer-1.0.pc
gstreamer/1.0/msvc_x86_64/bin/gst-inspect-1.0.exe
gstreamer/1.0/msvc_x86_64/libexec/gstreamer-1.0/gst-plugin-scanner.exe
dnssd/Include/dns_sd.h
bonjour/Bonjour64.msi
webview2/build/native/include/WebView2.h
vcpkg/installed/x64-windows/.axbuild-present
```

Use a manifest with `createdAt` and `sources` deliberately different between two fixtures and assert that identical portable fields plus identical archive bytes produce identical artifact/release-set identities.

Test exact failures:

```python
with self.assertRaisesRegex(ValueError, "target must be windows-x64"):
    build_seed_documents(...manifest target="windows-arm64"...)

with self.assertRaisesRegex(ValueError, "copiedRuntimeFeatureProbe must be passed"):
    build_seed_documents(...copiedRuntimeFeatureProbe="failed"...)

with self.assertRaisesRegex(ValueError, "GStreamer 1.22 or newer is required"):
    build_seed_documents(...gstreamerVersion="1.20.7"...)
```

Assert generated provenance contains:

```python
self.assertEqual(provenance["distributionScope"], "internal-ci-only")
self.assertFalse(provenance["externalRedistributionQualified"])
self.assertTrue(provenance["legacyAdoption"])
self.assertNotIn("sources", provenance["normalizedManifest"])
self.assertNotIn("createdAt", provenance["normalizedManifest"])
```

- [ ] **Step 2: Run the focused test and confirm RED**

Run:

```powershell
python -m unittest tools.axbuild.tests.test_nearcast_airplay_seed -v
```

Expected: FAIL because `tools.axbuild.nearcast_airplay_seed` does not yet exist.

- [ ] **Step 3: Implement normalization, bundle inspection and exact qualification**

Qualification must verify the fixed required paths above and these semantic conditions:

```python
if normalized["target"] != "windows-x64":
    raise ValueError("target must be windows-x64")
if normalized["layout"] != "third_party/prebuilt/airplay":
    raise ValueError("layout must be third_party/prebuilt/airplay")
if normalized["copiedRuntimeFeatureProbe"] != "passed":
    raise ValueError("copiedRuntimeFeatureProbe must be passed")
if tuple(int(part) for part in normalized["gstreamerVersion"].split(".")) < (1, 22):
    raise ValueError("GStreamer 1.22 or newer is required")
if tuple(int(part) for part in normalized["bonjourRuntimeVersion"].split(".")) < (3, 0, 0, 0):
    raise ValueError("Bonjour 3.0.0.0 or newer is required")
if normalized["vcpkgTriplet"] != "x64-windows":
    raise ValueError("vcpkgTriplet must be x64-windows")
```

`inspect_bundle()` must hash at least:

```text
manifest.json
gstreamer/1.0/msvc_x86_64/bin/gst-inspect-1.0.exe
gstreamer/1.0/msvc_x86_64/libexec/gstreamer-1.0/gst-plugin-scanner.exe
dnssd/Include/dns_sd.h
bonjour/Bonjour64.msi
webview2/build/native/include/WebView2.h
```

It must record the vcpkg subtree identity as a SHA256 over sorted records of `relative/path + NUL + file_sha256 + LF` for every regular file under `vcpkg/installed/x64-windows`; do not trust absolute local paths.

- [ ] **Step 4: Implement deterministic documents and CLI**

CLI:

```powershell
python tools/axbuild/nearcast_airplay_seed.py `
  --archive dist/airplay-seed/source.zip `
  --bundle-root third_party/prebuilt/airplay `
  --repository Mostorm-Labs/NearCast `
  --out-dir dist/airplay-seed
```

It must write the four fixed release assets plus `nearcast-airplay-sdk.lock.json` as a local promotion candidate. The archive asset must be copied byte-for-byte; verify the destination digest after copying.

- [ ] **Step 5: Run focused tests and confirm GREEN**

Run:

```powershell
python -m unittest tools.axbuild.tests.test_nearcast_airplay_seed -v
```

Expected: PASS.

- [ ] **Step 6: Commit Task 1**

```bash
git add deps/nearcast-airplay tools/axbuild
git commit -m "feat: add AirPlay seed metadata tooling"
```

---

### Task 2: Preserve the exact verified legacy archive during restore

**Files:**
- Modify: `scripts/Restore-AirPlayDependencies.ps1`
- Modify: `scripts/Test-NearCastScriptTools.ps1`

**Interfaces:**
- Consumes: existing `-Url`, `-Sha256`, `-ArchivePath`, token behavior.
- Produces: optional exact verified archive copy through `-VerifiedArchiveOutputPath`.

- [ ] **Step 1: Add a failing script-contract assertion**

In `Test-NearCastScriptTools.ps1`, before changing the restore script, require:

```powershell
$restoreCommand = Get-Command (Join-Path $scriptDir 'Restore-AirPlayDependencies.ps1')
if (-not $restoreCommand.Parameters.ContainsKey('VerifiedArchiveOutputPath')) {
    throw 'Restore-AirPlayDependencies.ps1 must expose VerifiedArchiveOutputPath for seed adoption.'
}
$restoreText = Get-Content -LiteralPath (Join-Path $scriptDir 'Restore-AirPlayDependencies.ps1') -Raw
foreach ($needle in @(
    'Get-FileHash -Algorithm SHA256',
    'VerifiedArchiveOutputPath',
    'Copy-Item -LiteralPath $archive')) {
    if ($restoreText.IndexOf($needle, [System.StringComparison]::Ordinal) -lt 0) {
        throw "AirPlay restore is missing verified archive preservation behavior: $needle"
    }
}
```

- [ ] **Step 2: Run the script test and confirm RED**

```powershell
.\scripts\Test-NearCastScriptTools.ps1
```

Expected: FAIL because `VerifiedArchiveOutputPath` is absent.

- [ ] **Step 3: Add archive preservation without changing restore semantics**

Add:

```powershell
[string]$VerifiedArchiveOutputPath = ""
```

to the parameter block. After SHA256 verification and before extraction:

```powershell
if (-not [string]::IsNullOrWhiteSpace($VerifiedArchiveOutputPath)) {
    $VerifiedArchiveOutputPath = Resolve-FullPath $VerifiedArchiveOutputPath
    Assert-ChildPath -Parent $repoRoot -Child $VerifiedArchiveOutputPath
    $verifiedParent = Split-Path -Parent $VerifiedArchiveOutputPath
    New-Item -ItemType Directory -Force -Path $verifiedParent | Out-Null
    if ((Resolve-FullPath $archive) -ne $VerifiedArchiveOutputPath) {
        Copy-Item -LiteralPath $archive -Destination $VerifiedArchiveOutputPath -Force
    }
    if (-not [string]::IsNullOrWhiteSpace($Sha256)) {
        $preservedHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $VerifiedArchiveOutputPath).Hash.ToLowerInvariant()
        if ($preservedHash -ne $Sha256.Trim().ToLowerInvariant()) {
            throw "Preserved dependency archive SHA256 mismatch. Expected=$($Sha256.Trim().ToLowerInvariant()) Actual=$preservedHash"
        }
    }
}
```

Do not alter the existing early-ready behavior: when `DestinationRoot` is already valid, the script may still exit early only when no verified archive output is requested. If `-VerifiedArchiveOutputPath` is supplied, it must obtain/verify the archive even if the destination is already populated.

- [ ] **Step 4: Run script tests and confirm GREEN**

```powershell
.\scripts\Test-NearCastScriptTools.ps1
```

Expected: PASS.

- [ ] **Step 5: Commit Task 2**

```bash
git add scripts/Restore-AirPlayDependencies.ps1 scripts/Test-NearCastScriptTools.ps1
git commit -m "feat: preserve verified AirPlay dependency archive"
```

---

### Task 3: Add the real NearCast AxBuild provider and clean/offline Store smoke

**Files:**
- Create: `tools/axbuild/nearcast_airplay_provider.py`
- Create: `tools/axbuild/resolve_nearcast_airplay.py`
- Create: `tools/axbuild/tests/test_nearcast_airplay_provider.py`

**Interfaces:**
- Consumes: `axbuild-sdk-lock-v1` lock and AxBuild `ResolveRequest`.
- Produces: materialized closure root and `NEARCAST_AIRPLAY_ROOT`.

Provider contract:

```python
class NearCastAirPlayProvider:
    family = "nearcast-airplay"

    def __init__(self, lock_path: Path): ...
    def index_ref(self, request: ResolveRequest) -> ReleaseIndexRef: ...
    def plan(self, request: ResolveRequest, index: ReleaseIndex) -> ProviderPlan: ...
    def install(self, ref: ArtifactRef, archive: Path, staging_root: Path) -> None: ...
    def validate(self, ref: ArtifactRef, materialized_root: Path) -> None: ...
    def environment(self, plan: ProviderPlan, materialized: tuple[MaterializedArtifact, ...]) -> dict[str, str]: ...
```

`plan()` accepts only `request.target == "windows-x64"` and selects `index.artifact("runtime", "windows-x64-release")`.

`validate()` must require:

```text
manifest.json
gstreamer/1.0/msvc_x86_64/lib/pkgconfig/gstreamer-1.0.pc
gstreamer/1.0/msvc_x86_64/bin/gst-inspect-1.0.exe
gstreamer/1.0/msvc_x86_64/libexec/gstreamer-1.0/gst-plugin-scanner.exe
dnssd/Include/dns_sd.h
bonjour/Bonjour64.msi
webview2/build/native/include/WebView2.h
vcpkg/installed/x64-windows
```

- [ ] **Step 1: Write clean Store + offline replay test**

Create a local mirror fixture:

```text
<mirror>/<releaseTag>/nearcast-airplay-sdk-index.json
<mirror>/<releaseTag>/nearcast-airplay-runtime-windows-x64-release.zip
```

Generate a valid lock using the Task 1 helper. First resolve:

```python
request = ResolveRequest(
    repo_root=repo_root,
    target="windows-x64",
    store_root=store_root,
    mirror=str(mirror_root),
    offline=False,
)
result = ProviderRegistry()
registry = ProviderRegistry()
registry.register(NearCastAirPlayProvider(lock_path))
first = registry.resolve("nearcast-airplay", request)
self.assertTrue(Path(first.environment["NEARCAST_AIRPLAY_ROOT"]).is_dir())
```

Then delete the mirror and resolve with:

```python
second = registry.resolve(
    "nearcast-airplay",
    ResolveRequest(repo_root, "windows-x64", store_root, offline=True),
)
self.assertFalse(second.facts["networkUsed"])
```

- [ ] **Step 2: Run focused provider test and confirm RED**

```powershell
python -m unittest tools.axbuild.tests.test_nearcast_airplay_provider -v
```

Expected: FAIL because provider/wrapper are absent.

- [ ] **Step 3: Implement provider using AxBuild public contracts**

Use `axbuild.archive.extract_zip_safe`, `axbuild.contracts.load_sdk_lock`, `axbuild.provider.ProviderRegistry`, and `axbuild.errors.ContractError/IntegrityError`. Do not copy AxBuild resolver/store/transport implementation into NearCast.

- [ ] **Step 4: Implement resolver wrapper**

CLI:

```powershell
python tools/axbuild/resolve_nearcast_airplay.py `
  --lock nearcast-airplay-sdk.lock.json `
  --store .deps/axbuild `
  --target windows-x64 `
  --facts-out build/axbuild-nearcast-airplay.json
```

Support `--mirror` and `--offline`. Emit environment entries to stdout as `NAME=VALUE` and write `result.facts` as sorted pretty JSON when `--facts-out` is supplied.

- [ ] **Step 5: Run both AxBuild integration test modules**

```powershell
python -m unittest discover -s tools/axbuild/tests -p "test_*.py" -v
```

Expected: PASS.

- [ ] **Step 6: Commit Task 3**

```bash
git add tools/axbuild
git commit -m "feat: add NearCast AirPlay AxBuild provider"
```

---

### Task 4: Add the manual seed producer workflow, but do not dispatch it yet

**Files:**
- Create: `.github/workflows/airplay-sdk-seed-release.yml`
- Modify: `.github/workflows/windows-build.yml`
- Modify: `scripts/Test-NearCastScriptTools.ps1`

**Interfaces:**
- Consumes after merge: existing `NEARCAST_AIRPLAY_DEPS_URL`, `NEARCAST_AIRPLAY_DEPS_SHA256`, `NEARCAST_AIRPLAY_DEPS_TOKEN`.
- Produces after merge/successor dispatch: immutable private prerelease assets and a workflow artifact containing the promotion-candidate lock/facts.

- [ ] **Step 1: Add failing workflow-contract assertions**

In `Test-NearCastScriptTools.ps1`, require the new workflow file and exact safety markers:

```powershell
$seedWorkflowPath = Join-Path $repoRoot '.github\workflows\airplay-sdk-seed-release.yml'
if (-not (Test-Path -LiteralPath $seedWorkflowPath -PathType Leaf)) {
    throw 'AirPlay seed-release workflow is missing.'
}
$seedWorkflow = Get-Content -LiteralPath $seedWorkflowPath -Raw
foreach ($needle in @(
    'workflow_dispatch:',
    'contents: write',
    'github.event.repository.private',
    '863238a718045f320ceb5715d235ccc895fa6e57',
    'VerifiedArchiveOutputPath',
    'nearcast-airplay-sdk-index.json',
    'nearcast-airplay-provenance.json',
    '--prerelease',
    'gh release view',
    'gh release create')) {
    if ($seedWorkflow.IndexOf($needle, [System.StringComparison]::Ordinal) -lt 0) {
        throw "AirPlay seed-release workflow is missing required behavior: $needle"
    }
}
```

- [ ] **Step 2: Run script test and confirm RED**

```powershell
.\scripts\Test-NearCastScriptTools.ps1
```

Expected: FAIL because the workflow does not exist.

- [ ] **Step 3: Create workflow with a fail-closed private-repository guard**

The workflow must start with:

```yaml
name: AirPlay SDK Seed Release

on:
  workflow_dispatch:

permissions:
  contents: write

jobs:
  seed:
    runs-on: windows-2025
    defaults:
      run:
        shell: pwsh
```

Before touching release state:

```powershell
if ('${{ github.event.repository.private }}' -ne 'true') {
  throw 'NearCast AirPlay seed assets are internal-only and may only be published from a private repository.'
}
```

Install exact AxBuild:

```powershell
python -m pip install "git+https://github.com/Mostorm-Labs/axbuild.git@863238a718045f320ceb5715d235ccc895fa6e57"
```

Restore while preserving exact bytes:

```powershell
.\scripts\Restore-AirPlayDependencies.ps1 `
  -RequireSha256 `
  -Force `
  -DestinationRoot (Join-Path $PWD 'dist\airplay-seed\bundle') `
  -VerifiedArchiveOutputPath (Join-Path $PWD 'dist\airplay-seed\source.zip')
```

Generate and validate metadata:

```powershell
python tools/axbuild/nearcast_airplay_seed.py `
  --archive dist/airplay-seed/source.zip `
  --bundle-root dist/airplay-seed/bundle `
  --repository Mostorm-Labs/NearCast `
  --out-dir dist/airplay-seed/release
axbuild validate-index dist/airplay-seed/release/nearcast-airplay-sdk-index.json
axbuild validate-lock dist/airplay-seed/release/nearcast-airplay-sdk.lock.json
```

Read `releaseTag` from the generated lock. Before publishing:

```powershell
$lock = Get-Content dist/airplay-seed/release/nearcast-airplay-sdk.lock.json -Raw | ConvertFrom-Json
$tag = [string]$lock.releaseTag
$existing = gh release view $tag --json tagName 2>$null
if ($LASTEXITCODE -eq 0) {
    throw "Seed release tag already exists and is immutable: $tag"
}
```

Publish only as prerelease, using the exact preserved archive copy and generated sidecars:

```powershell
gh release create $tag `
  dist/airplay-seed/release/nearcast-airplay-runtime-windows-x64-release.zip `
  dist/airplay-seed/release/nearcast-airplay-sdk-index.json `
  dist/airplay-seed/release/nearcast-airplay-provenance.json `
  --prerelease `
  --title $tag `
  --notes-file dist/airplay-seed/release/nearcast-airplay-release-notes.md
```

After publication, run a real clean Store resolve and an offline replay using `GITHUB_TOKEN`, then upload the generated lock and resolution facts with `actions/upload-artifact@v4`. The workflow must fail if either resolve fails.

**Important:** This file is created in Slice A but is **not dispatched in Slice A**, because `workflow_dispatch` must exist on the default branch before the successor materialization slice uses it.

- [ ] **Step 4: Add AxBuild unit tests to ordinary Windows PR CI**

In `.github/workflows/windows-build.yml`, after script-tool checks and before CMake configure, add `actions/setup-python@v5` with Python `3.12`, install exact AxBuild commit, and run:

```powershell
python -m unittest discover -s tools/axbuild/tests -p "test_*.py" -v
```

Do not alter the existing AirPlay cache/restore steps.

- [ ] **Step 5: Run local frozen oracles**

```powershell
python -m unittest discover -s tools/axbuild/tests -p "test_*.py" -v
.\scripts\Test-NearCastScriptTools.ps1
.\scripts\Test-AxtpDependencyBoundary.ps1
git diff --check
```

Expected: all PASS / exit 0.

- [ ] **Step 6: Commit Task 4**

```bash
git add .github/workflows/airplay-sdk-seed-release.yml .github/workflows/windows-build.yml scripts/Test-NearCastScriptTools.ps1
git commit -m "ci: add AirPlay seed release producer"
```

---

### Task 5: Materialize Slice A for independent review

**Files:**
- No new implementation files beyond Tasks 1-4.

- [ ] **Step 1: Review the complete diff against repository boundaries**

Run:

```bash
git diff --stat f57e1c66efe7e641ef1acada9df44581ce8e9f5f...HEAD
git diff --check f57e1c66efe7e641ef1acada9df44581ce8e9f5f...HEAD
```

Confirm no changes exist under `src/`, `include/`, `third_party/`, or `CMakeLists.txt`.

- [ ] **Step 2: Re-run the complete local oracle set**

```powershell
python -m unittest discover -s tools/axbuild/tests -p "test_*.py" -v
.\scripts\Test-NearCastScriptTools.ps1
.\scripts\Test-AxtpDependencyBoundary.ps1
git diff --check
```

Expected: all PASS / exit 0.

- [ ] **Step 3: Push the execution branch and open/update a PR to `main`**

The PR body must state explicitly:

```text
This PR installs seed-release tooling only.
It does not create a GitHub dependency release, promote nearcast-airplay-sdk.lock.json,
or change the current NearCast AirPlay dependency consumer.
```

- [ ] **Step 4: Wait only for required hosted verification that is already executable**

Required hosted evidence for Slice A is the PR-triggered `Windows Build` run at the exact PR head. Do not dispatch `AirPlay SDK Seed Release` in this slice.

- [ ] **Step 5: Return exact execution identities**

Return only navigation/evidence refs required by Aegis:

```text
result_revision=<exact PR head SHA>
materialized_ref=<exact GitHub PR/head ref>
provider_run_refs=<exact Windows Build run/job refs>
```

Do not claim P34 PASS.

---

## Successor Slice B: Materialize the First Seed Release

Slice B begins only after Slice A is reviewed, merged, and the producer workflow exists on `main`. Its implementation owner remains `aegis-implementation`, but it requires a new P31 package rather than silently extending this one.

Slice B will:

1. dispatch `AirPlay SDK Seed Release` from the exact merged `main` revision;
2. allow the workflow to consume the existing private AirPlay URL/SHA/token;
3. publish one immutable private prerelease if qualification succeeds;
4. capture exact release tag, artifact/index/provenance digests and clean/offline resolution facts;
5. commit the generated `nearcast-airplay-sdk.lock.json` in a separate promotion PR;
6. leave the current Windows build consumer unchanged until a later consumer-migration package.

If the legacy bundle cannot satisfy the frozen internal-only qualification checks, Slice B returns a concrete `MISSING_REQUIRED_INPUT`, `FROZEN_VERIFICATION_FAILURE`, or `NEW_HIGH_IMPACT_FAILURE_MODE` blocker instead of weakening the qualification contract.
