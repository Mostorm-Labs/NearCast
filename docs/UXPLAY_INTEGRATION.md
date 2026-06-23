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

- The submodule is pinned to the fork commit selected by the main repository and currently tracks the `feature/native-window-overlay` branch.
- Default `nearcast` builds keep AirPlay disabled and do not require GStreamer, OpenSSL, libplist, or Bonjour.
- `nearcast --source airplay` is still a scaffold unless the app is configured with `NEARCAST_ENABLE_AIRPLAY_UXPLAY=ON`.
- The current NearCast AirPlay CMake adapter must be updated for `feature/native-window-overlay`: the previous `uxplay_runtime.cpp/.h` wrapper is not present in this branch, and the branch's `renderers/native_window.cpp` must be part of the opt-in renderer target.
- The next integration slice is to restore the opt-in MSVC build, then validate AirPlay discovery, RAOP connection, and `d3d11videosink` + `GstVideoOverlay` native-window rendering before changing NearCast UI or adding a unified control plane.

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
