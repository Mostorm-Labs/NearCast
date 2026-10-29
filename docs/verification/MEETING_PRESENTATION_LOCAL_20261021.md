# Meeting Presentation local verification — 2026-10-21

This is local engineering evidence for approved r5, not a release, official Gate verdict or physical source acceptance. Behavior and ownership are described in [the implementation record](../implementation/MEETING_PRESENTATION_IMPLEMENTATION.md).

## Exact inputs

| Repository | Local branch | Verified code commit |
| --- | --- | --- |
| NearCast | `codex/local-cast-control-p0-p1` | `de6c49f25186b0a2795cb3698de4b26512209d24` |
| Axent | `codex/meeting-presentation` | `8b4d5e4640c2c5eeaa21842eea4625703c8e6cc1` |
| cpp-runtime | `codex/meeting-presentation` | `ff1324005b1f1e75b4913aaabe2b4eed7e3c49e3` |
| AXTP development amendment | `codex/meeting-presentation` | `fb50e5936604d54a35370173b07e57b2bc6a3df3` |

The accepted design anchor is `9d0bec4556b452a5a5f4b0710eb6074f98b044ed`; the execution package is checkpoint `5dff91f`. A later documentation-only receipt commit does not change these verified code inputs.

Evidence root: `C:/Users/NearHub/.codex/local-dev/nearcast-meeting-presentation-20261021`. `evidence/verification-summary.json` records source identities, artifact hashes, test results and 69 content-addressed evidence files. `.aegis/results/NC-MEETING-01/result.json` binds that summary to the local result.

The immutable input is `spec-snapshot-r2`, version `0.18.0-dev.75d935beac27`, fingerprint:

```text
75d935beac274a4e161e798d491741410b561d16165a02d34107f8b33e97dda8
```

Its manifest lists all 504 files and hashes. Archive `artifacts/axtp-local-dev-75d935beac27.zip` SHA256 is `574127725e81d710f264cbb7657cd8899211abdfc4843c9da7b9eeedd340b6a4`. Generation, build, codecs and conformance consume that same snapshot with `AXTP_SPEC_PATH` and `AXTP_SPEC_SOURCE_MODE=local-development`. `AXTP_SPEC.local.json` binds runtime to it. Release-only mode correctly rejects the development input; no new formal release lock was validated or published. The old published release lock remains unchanged.

## Results

| Check | Observed result | Evidence |
| --- | --- | --- |
| Independent clean recursive Release build | All Windows targets built | `configure-clean.log`, `build-clean.log`, `clean-checkout.json` |
| Clean NearCast full CTest | 85 passed, zero failed | `ctest-clean.log` |
| Final affected CTest | 9 passed, zero failed | `ctest-regressions-r3.log` |
| runtime CTest | 12 passed | `runtime-ctest-r2.log` |
| Generator tests without snapshot update | 44 passed | `runtime-generator-final.log` |
| Independent generated C++ comparison | 10 files match exact bytes | `generated-drift.json` |
| Runtime provenance | Exact unpublished snapshot verified | `runtime-version-r2.log` |
| Declared runtime conformance profile | 16 passed; 20 explicitly unsupported; zero failed | `runtime-conformance-r3/result.json` |
| Axent contract and boundary tests | 2 passed | `axent-ctest-final.log` |
| NearCast layer boundary | Passed | `nearcast-boundary-final.log` |
| Debugger templates, request preparation, UI layout, TypeScript and Vite | Passed | `debugger-*.log` |
| Tauri Release executable and owned frontend smoke | Built; Connect control found; normal close without connecting | `debugger-tauri-build.log`, `desktop-debugger-smoke.json` |
| Whitespace and recursive working state | Clean | Final `git diff --check` in all changed repositories; clean driver post-build checks |

The clean driver used an independent Git checkout and independent build/output/profile directories. Unpublished dependency objects were fetched from their local repositories, then checked out at exact parent pins. All recursive submodules were clean before and after build/testing. UxPlay remains `57734eb0e91261ee506d370c75c35b300fb20dab`.

During the later documentation fetch, that old verification directory's automatic Git maintenance reported missing historical objects. All objects reachable from the tested inputs were present. The directory and diagnostics were preserved, and a second recursive checkout at `clean-source-r2` was made with `--no-local --no-hardlinks`. All seven repository object databases pass connectivity checks; all 3,919 tracked files match the full-test checkout byte for byte, including nested dependencies. See `fresh-source-verification.json` and `fresh-byte-comparison.log`. Windows long paths are enabled only in the fresh verification repositories; the comparison uses extended Win32 paths. This adds object-storage verification without changing the compiled product inputs or erasing the original diagnostics.

The patched GStreamer 1.28.4 audio DLL in both test outputs remains SHA256 `2DF776577BF00774845B25F0EA7A53773498BAB15E5DE3FAE5F0124238AA6E6B`. Test output reads belong to synthetic graphs, not desktop capture or physical listening.

## Reproduction

Run from a Visual Studio amd64 developer shell. The executable tools are CMake/CTest from the local Python312 Scripts directory and the bundled Node runtime. Complete command drivers are retained at the evidence root:

```powershell
$taskRoot = 'C:/Users/NearHub/.codex/local-dev/nearcast-meeting-presentation-20261021'
$env:AXTP_SPEC_PATH = "$taskRoot/spec-snapshot-r2"
$env:AXTP_SPEC_SOURCE_MODE = 'local-development'
$env:GSTREAMER_1_0_ROOT_MSVC_X86_64 = 'C:/Users/NearHub/.codex/longrun/20261020-d80986d/sdk'
$env:NEARCAST_TEST_PATCHED_AUDIO_SHA256 = '2DF776577BF00774845B25F0EA7A53773498BAB15E5DE3FAE5F0124238AA6E6B'
$env:NEARCAST_WEBVIEW_PROFILE_ROOT = "$taskRoot/profile-reproduction"
# Put the SDK bin and CMake/CTest directories on PATH in this shell.
cmake --build "$taskRoot/build-clean" --target all -j4
ctest --test-dir "$taskRoot/build-clean" --output-on-failure
ctest --test-dir "$taskRoot/build-runtime" --output-on-failure
ctest --test-dir "$taskRoot/build-axent" --output-on-failure -R '^(control_contract_test|axent_dependency_boundary)$'
```

`verify-clean.ps1` records the full configure options, patched DLL placement and post-build cleanliness checks. `verify-deps-final.ps1` runs the generator's `node node_modules/vitest/vitest.mjs run` without updating golden snapshots. The corrected conformance invocation is:

```powershell
$env:CONFORMANCE_BUILD_DIR = "$taskRoot/build-runtime"
$env:CONFORMANCE_RESULT_DIR = "$taskRoot/evidence/runtime-conformance-r3"
$env:CONFORMANCE_SKIP_BUILD = '1'
# In third_party/axent/third_party/axtp-cpp-runtime:
node devtools/scripts/run-conformance.mjs
```

For a fresh local clone, fetch each unpublished pin from the corresponding local source repository before recursive update. Do not expect those commits on GitHub yet. The exact sequence is in `verify-clean.ps1`: parent fetch/checkout, Axent fetch/checkout, nested runtime fetch/checkout, then `git submodule update --init --recursive --no-fetch`. No private identity or generated headers are copied to make the checkout build.

## Preserved failures and limits

- The first full candidate failed audio-policy recovery ordering, the obsolete AirPlay sibling-window probe, and the known intermittent EmbeddedAxent lease-attribution assertion. Those logs remain in `ctest-full-final.log`; that filename does not designate the final accepted run.
- Audio now distinguishes a committed new binding from a recovery-ordering hint. AirPlay validation finds the actual owned controls HWND and still checks its native clip region and absence of duplicate popup. The final clean suite covers both changes.
- The EmbeddedAxent test source and source owner were unchanged. An exact old `9d0bec4` baseline passed once and then three repeat runs, and the final candidate passed targeted and clean runs. This does not establish a cause or close the historical intermittent lease issue.
- The projected-rectangle double-click regression was observed failing in `native-geometry-red3.log` before the native identity/geometry check was added. Earlier zero-output attempts lacked the SDK DLL search path and are retained. The green native run and final full suite use the correct SDK path.
- Initial generator golden drift, the deliberately rejected unbound focus TLV encoding, missing patch-test environment, fixture assumptions and a conformance-driver CLI/path mistake remain documented in earlier logs. Final generation uses the adopted JSON-only focus contract and the corrected conformance environment; there is no invented TLV enum mapping.
- Physical HID/AirPlay/WebCast layout, actual touch, audible gain/cutover, pops/distortion and conference-duration/performance acceptance remain pending. Synthetic tests, actual local WebSocket fixtures and schema conformance are different evidence classes.
- The current running receiver was not stopped, replaced, reconfigured or restarted. Automatic observation remains stopped. Local checkpoint commits do not publish a protocol release, dependency pin or product release.

Before formal publication, adopt/publish the protocol amendment, replace the development binding with its release lock, publish dependency pins, regenerate and repeat the release-mode checks. Physical acceptance must be scheduled explicitly, without silently switching the current receiver.
