# Windows Verification: Axent HID Dependency Boundary

Date: 2026-07-04

System:
- OS: Windows 10.0 build 19045
- CPU: Intel(R) Core(TM) i5-10400 CPU @ 2.90GHz
- CMake: 4.3.3
- Generator: Visual Studio 18 2026, x64
- MSVC: 19.51.36246.0
- Windows SDK: 10.0.26100.0

Repository:
- Worktree: `C:\Users\Chado\.codex\worktrees\6cb6\NearCast-Axent`
- Branch: `codex/nearcast-clean-axtp-runtime-deps`
- NearCast commit: `6f24b27 chore: let axent own axtp transport deps`
- Axent submodule: `94898d5eb8efa7bdfdb9ca07b53a1659686bb13c`
- UxPlay submodule: `c91ed09cb9091267ee81d60829b1d66ae59b1d87`

Configure:
```powershell
cmake -S . -B build-win-verify -G "Visual Studio 18 2026" -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=AUTO
```

Result:
- Configure passed.
- AirPlay/UxPlay `AUTO` was disabled because OpenSSL and libplist were not found.
- GStreamer and DNSSD were detected from `D:\GitDeps`.

Build:
```powershell
cmake --build build-win-verify --config Release --parallel
```

Result:
- Release build passed.
- `build-win-verify\Release\nearcast.exe` was produced.

Automated tests:
```powershell
ctest --test-dir build-win-verify -C Release --output-on-failure
```

Result:
- 9/9 tests passed.
- Passed tests: `AxentHidBoundaryTest`, `HidAxtpProtocolTest`, `AxentBuildProofTest`, `AxentMediaBridgeTest`, `EmbeddedAxentSourceTest`, `HidAxtpWebSocketControlTest`, `LogTest`, `SourceContractCompileTest`, `ControlPlaneBrokerTest`.

Additional boundary checks:
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Test-AxtpDependencyBoundary.ps1
cmake -DNEARCAST_REPO_ROOT="C:\Users\Chado\.codex\worktrees\6cb6\NearCast-Axent" -P tests\cmake\verify_axent_hid_boundary.cmake
git diff --check
```

Result:
- All checks passed after the Windows build fix in this worktree.

Runtime smoke status:
- A short `nearcast.exe --source hid --hid-provider axent-embedded --log` launch was attempted.
- It exited immediately because another `nearcast.exe` instance was already running and held the single-instance mutex.
- A present-device query did not show the target AXTP HID VID/PID `0581:2581`.

Required follow-up:
- Close the existing `nearcast.exe` instance before runtime smoke.
- Attach a real AXTP HID device, then run the hardware smoke command and confirm Axent media frames reach `MediaCore`.
- If AirPlay package validation is required, provide OpenSSL and libplist so `NEARCAST_ENABLE_AIRPLAY_UXPLAY=AUTO` can enable UxPlay.

Roadmap:
- Continue with `docs/superpowers/plans/2026-07-04-nearcast-embedded-axent-windows-observability.md`.
- The next priority is to complete embedded Axent Windows hardware validation and restore monitoring, stats overlay, and runtime logs before adding any automatic `axentd` provider selection.

Embedded Axent observability update:
- Implemented embedded Axent status and flow snapshots for relay, bridge, MediaCore, and Axent transport diagnostics.
- Restored embedded Axent stats overlay extra text through `MediaCore::setStatsOverlayExtraText()`.
- Added periodic `Embedded Axent runtime stats:` logging with product-mode throttling and anomaly-triggered summaries.
- Added an AxentHost read-only `transport_diagnostics()` API for embedded consumers.
- Extended `EmbeddedAxentSourceTest` to cover relay counters, consumed frame counters, and rendering phase status.

Verification after observability update:
```powershell
cmake --build build-win-verify --config Release --parallel
ctest --test-dir build-win-verify -C Release --output-on-failure
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Test-AxtpDependencyBoundary.ps1
cmake -DNEARCAST_REPO_ROOT="C:\Users\Chado\.codex\worktrees\6cb6\NearCast-Axent" -P tests\cmake\verify_axent_hid_boundary.cmake
git diff --check
```

Result:
- Release build passed.
- 9/9 CTest tests passed.
- AXTP dependency boundary checks passed.
- `git diff --check` passed.
- The software-side embedded Axent observability path is verified on Windows; real-device smoke is still the remaining hardware gate.

Runtime smoke after observability update:
- Blocked by environment.
- A `nearcast` process with PID `27700` was already running and may hold the single-instance mutex.
- No present device matching `VID_0581&PID_2581` was detected.

Remaining hardware gate:
- Close or identify the existing `nearcast` process.
- Attach the AXTP HID device.
- Run `build-win-verify\Release\nearcast.exe --source hid --hid-provider axent-embedded --log`.
- Confirm logs contain `Embedded Axent runtime stats:` and that `cast.getFlowControlState` reports non-placeholder relay, bridge, MediaCore, and transport counters while media is active.
