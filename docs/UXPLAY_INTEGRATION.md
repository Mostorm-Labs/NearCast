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
- Default `nearcast` builds keep AirPlay disabled and do not require GStreamer, OpenSSL, libplist, or Bonjour.
- `nearcast --source airplay` is still a scaffold unless the app is configured with `NEARCAST_ENABLE_AIRPLAY_UXPLAY=ON`.
- The NearCast AirPlay CMake adapter now targets `feature/native-window-overlay`: the runtime wrapper lives in `src/airplay`, UxPlay exposes a minimal embedded entry point, and `renderers/native_window.cpp` is part of the opt-in renderer target.
- The opt-in MSVC build now configures, links `nearcast.exe`, passes the current tests, and enters the embedded UxPlay runtime on this machine. The next integration slice is to validate real AirPlay discovery, RAOP connection, and `d3d11videosink` + `GstVideoOverlay` native-window rendering before changing NearCast UI or adding a unified control plane.

Local opt-in dependency layout verified on the current Windows dev machine:

- GStreamer MSVC SDK: `D:\GitDeps\gstreamer\1.0\msvc_x86_64`
- vcpkg root for OpenSSL, libplist, and pkgconf: `D:\GitRepos\vcpkg`
- Bonjour/DNSSD SDK-compatible layout: `D:\GitDeps\dnssd\Include\dns_sd.h`, `D:\GitDeps\dnssd\Lib\x64\dnssd.lib`, and `D:\GitDeps\dnssd\Bin\dnssd.dll`
- WebView2 SDK header: found from `WEBVIEW2_ROOT` or the local `Microsoft.Web.WebView2` NuGet package cache.

Opt-in configure command:

```text
cmake -S . -B build-airplay -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON
```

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
