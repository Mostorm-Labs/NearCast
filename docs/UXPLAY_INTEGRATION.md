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

- The submodule is pinned to the fork commit selected by the main repository.
- UxPlay runtime is not linked into `nearcast` yet.
- `nearcast --source airplay` currently logs the selected AirPlay options and returns `ERROR_NOT_SUPPORTED`.
- `NEARCAST_ENABLE_AIRPLAY_UXPLAY=ON` checks AirPlay dependencies and adds staged MSVC build targets for `llhttp`, `playfair`, `mongoose`, and a small core compile probe.
- `NEARCAST_ENABLE_AIRPLAY_UXPLAY=ON` still does not build the RAOP/DNSSD/GStreamer runtime loop.

Adaptation policy:

- Keep nearcast-specific CMake, wrappers, and MSVC shims in the main repository, outside the submodule.
- If UxPlay source changes are required, commit them to the forked UxPlay repository first.
- Then update the `third_party/uxplay` submodule pointer in this repository.
- Do not patch files inside the submodule from the main repository unless it is a short-lived local experiment.

Planned integration boundary:

- Keep `nearcast` as the main executable and CLI.
- Do not import UxPlay's `main()` as the product entry point.
- Wrap UxPlay RAOP, FairPlay, DNSSD, renderer callbacks, and control code behind `src/airplay/AirPlayReceiverHost`.
- Preserve original UxPlay copyright headers and third-party license files.
- Keep POSIX/pthread/unistd/socket/time compatibility helpers in `cmake/uxplay/msvc` when they can be supplied externally through include path ordering.
