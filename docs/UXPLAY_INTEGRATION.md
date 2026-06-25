# UxPlay Integration Notes

`third_party/uxplay` is a git submodule for the planned in-process AirPlay receiver integration.

Submodule source:

```text
https://gitee.com/auditoryworks_hamedal/UxPlay.git
```

The Gitee enterprise browser page for this fork is:

```text
https://e.gitee.com/auditoryworks_hamedal/projects/509399/repos/auditoryworks_hamedal/UxPlay/sources
```

Current status:

- The submodule is pinned to the fork commit selected by the main repository and currently uses the local `codex/native-window-overlay-embedded` branch based on `feature/native-window-overlay`.
- Default `nearcast` builds use `NEARCAST_ENABLE_AIRPLAY_UXPLAY=AUTO`: AirPlay is enabled when the required dependencies are found and skipped cleanly when they are not.
- `nearcast --source airplay` is available in the unified `build\Release\nearcast.exe` when AUTO or ON enables the UxPlay targets.
- The NearCast AirPlay CMake adapter now targets `feature/native-window-overlay`: the runtime wrapper lives in `src/airplay`, UxPlay exposes a minimal embedded entry point, and `renderers/native_window.cpp` is part of the AirPlay renderer target.
- The unified AUTO MSVC build now configures, links `nearcast.exe`, passes the current tests, and enters the embedded UxPlay runtime on this machine when dependencies are available.
- The 2B native-window slice adds the minimum diagnostics needed to validate real AirPlay discovery, RAOP connection, and `d3d11videosink` + `GstVideoOverlay` native-window rendering before changing NearCast UI or adding a unified control plane.
- The 2B local smoke path passes on this machine: the app stays running for the observation window, no crash dump is produced, DNSSD RAOP/AirPlay registrations report success, and the GStreamer sink binds to the UxPlay native video HWND. Real-device discovery, connection, authentication, audio, and stability results still need manual recording.

Preferred repository-local dependency layout:

- GStreamer MSVC SDK: `third_party\prebuilt\airplay\gstreamer\1.0\msvc_x86_64`
- vcpkg root for OpenSSL, libplist, and pkgconf: `third_party\prebuilt\airplay\vcpkg`
- Bonjour/DNSSD SDK-compatible layout: `third_party\prebuilt\airplay\dnssd\Include\dns_sd.h`, `third_party\prebuilt\airplay\dnssd\Lib\x64\dnssd.lib`, and `third_party\prebuilt\airplay\dnssd\Bin\dnssd.dll`
- Bonjour service installers for clean Windows machines: `third_party\prebuilt\airplay\bonjour\Bonjour64.msi` and `third_party\prebuilt\airplay\bonjour\Bonjour.msi`
- WebView2 SDK header: `third_party\prebuilt\airplay\webview2\build\native\include\WebView2.h`

CI and release packaging now restore this layout from a prebuilt archive rather
than committing large SDK/runtime payloads to the repository. The archive is
created with `scripts\New-AirPlayDependencyPackage.ps1`, restored with
`scripts\Restore-AirPlayDependencies.ps1`, and selected by GitHub repository
variables `NEARCAST_AIRPLAY_DEPS_URL` and `NEARCAST_AIRPLAY_DEPS_SHA256`.

Fallback dependency layout verified on the current Windows dev machine:

- GStreamer MSVC SDK: `D:\GitDeps\gstreamer\1.0\msvc_x86_64`
- vcpkg root for OpenSSL, libplist, and pkgconf: `D:\GitRepos\vcpkg`
- Bonjour/DNSSD SDK-compatible layout: `D:\GitDeps\dnssd\Include\dns_sd.h`, `D:\GitDeps\dnssd\Lib\x64\dnssd.lib`, and `D:\GitDeps\dnssd\Bin\dnssd.dll`
- WebView2 SDK header: found from `WEBVIEW2_ROOT` or the local `Microsoft.Web.WebView2` NuGet package cache.

Unified configure command:

```text
cmake -S . -B build -A x64
```

2B native-window smoke command. This intentionally enables `--airplay-debug`; production launches should omit it:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\Run-nearcast-Diagnostics.ps1 -AirPlay -ObserveSeconds 12 -StopAfterObservation --log --source all --airplay-name nearcast --airplay-video-sink d3d11videosink --airplay-debug
```

The AirPlay launcher mode first probes a release ZIP `runtime\...` directory beside `nearcast.exe`, then `third_party\prebuilt\airplay`, then local developer defaults. It prepends the GStreamer `bin`, DNSSD `Bin`, and vcpkg runtime `bin` directories to `PATH`, sets `NEARCAST_DNSSD_DLL` when a bundled `dnssd.dll` is found, and sets `GST_PLUGIN_PATH` / `GST_PLUGIN_SYSTEM_PATH_1_0` for bundled GStreamer plugins. Before starting UxPlay, NearCast checks the Windows Bonjour/mDNSResponder service, starts an existing stopped service, and, when missing, launches a bundled `runtime\bonjour` MSI once with elevation, preferring `Bonjour64.msi` before `Bonjour.msi`. Explicit `-AirPlayPrebuiltRoot`, `-GStreamerRoot`, `-DnssdRoot`, `-VcpkgRoot`, and `-VcpkgTriplet` values override environment and local defaults.

Release ZIP layout:

```text
nearcast.exe
Run-nearcast-Diagnostics.ps1
runtime/
  gstreamer/
    bin/
    lib/gstreamer-1.0/
    libexec/gstreamer-1.0/
  vcpkg/bin/
  dnssd/Bin/dnssd.dll
  bonjour/Bonjour64.msi
  bonjour/Bonjour.msi
  airplay-deps-manifest.json
```

The ZIP includes `dnssd.dll` and can include `runtime\bonjour\Bonjour64.msi`
plus `runtime\bonjour\Bonjour.msi`.
NearCast does not reinstall Bonjour on every update: an existing running service
is reused, an existing stopped service is started, and the bundled MSI is used
only when the service is missing. If the process is not elevated, Windows may
show UAC for the one-time install/start operation.

NearCast launches the embedded UxPlay runtime with these product defaults:

- `-n <airplay-name>`: sourced from `--airplay-name`, defaulting to `nearcast` until a product configuration source is wired in.
- `-pw`: UxPlay password authentication. By default NearCast passes bare `-pw`, so UxPlay generates and shows a random 4-digit password toast for each connection. `--airplay-password 1234` switches to a fixed 4-digit password, and `--airplay-pin 1234` is a compatibility alias that maps to the same fixed UxPlay `-pw 1234` path.
- `-nh`: keep the advertised AirPlay name from appending `@hostname`.
- `-fs`: open the UxPlay native window fullscreen.
- `-nohold`: allow a new AirPlay sender to replace the current sender.

Expected 2B smoke log evidence:

- `AirPlay 2B runtime mode: UxPlay native window=enabled ... auth=UxPlay password toast(random 4-digit) ... noHostNameSuffix=enabled, fullscreen=enabled, nohold=enabled ... sharedTexture=disabled ... hosted HWND=disabled`
- `created native Windows video window for d3d11videosink`
- `bound "d3d11videosink_h264" to native video window handle ...`
- `DNSSD initialized ... using ...\dnssd.dll`
- `Initialized server socket(s) on port ...`
- `dnssd: RAOP service ... registered successfully`
- `dnssd: AirPlay service ... registered successfully`

2B real-device validation matrix:

- Discovery: iPhone Control Center or macOS screen mirroring can see `nearcast`.
- Password toast playback: the sender authenticates with the random 4-digit UxPlay password shown by the native overlay and displays 1080p mirroring through the UxPlay native window.
- Fixed password compatibility: `--airplay-password 1234` and `--airplay-pin 1234` both launch UxPlay with `-pw 1234` and therefore do not show the random password toast.
- Audio: default audio plays; `--airplay-no-audio` keeps video working without audio output.
- Control: sender stop, disconnect/reconnect, and process exit are visible in the log and do not leave obvious port or thread residue.
- Stability: 1080p mirroring runs for at least 10 minutes; record first-frame time, CPU/GPU/memory, visible stutter, and audio continuity.

Adaptation policy:

- Keep nearcast-specific CMake, wrappers, and MSVC shims in the main repository, outside the submodule.
- If UxPlay source changes are required, commit them to the forked UxPlay repository first.
- Then update the `third_party/uxplay` submodule pointer in this repository.
- Do not patch files inside the submodule from the main repository unless it is a short-lived local experiment.

Planned integration boundary:

- Keep `nearcast` as the main executable and CLI.
- Do not import UxPlay's `main()` as the product entry point.
- Wrap UxPlay RAOP, FairPlay, DNSSD, renderer callbacks, and control code behind `src/airplay/AirPlayReceiverHost`.
- First preserve UxPlay/GStreamer native-window playback behavior; after that, bind GStreamer `d3d11videosink` to a NearCast hosted video HWND through `GstVideoOverlay`.
- Do not use shared texture / decoded-frame D3D11 bridging for the NearCast integration path.
- Use UxPlay's WebView2 overlay only as a UI behavior reference; NearCast's product UI should be implemented with native Win32/Direct2D/GDI controls.
- Preserve original UxPlay copyright headers and third-party license files.
- Keep POSIX/pthread/unistd/socket/time compatibility helpers in `cmake/uxplay/msvc` when they can be supplied externally through include path ordering.
