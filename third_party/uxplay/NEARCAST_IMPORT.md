# UxPlay Import Notes

This directory stages the UxPlay source code for the planned in-process AirPlay receiver integration.

Imported from local source:

```text
/Users/qing/Desktop/sources/gitee/UxPlay
```

The import intentionally excludes generated or bulky runtime artifacts such as `.git`, `.vscode`, `dll/`, `demo/`, and `bonjoursdksetup.exe`.

Current status:

- Source is staged for audit and MSVC porting.
- UxPlay is not linked into `nearcast` yet.
- `nearcast --source airplay` currently logs the selected AirPlay options and returns `ERROR_NOT_SUPPORTED`.
- `NEARCAST_ENABLE_AIRPLAY_UXPLAY` is a reserved CMake switch and intentionally fails until the RAOP/DNSSD/GStreamer integration is ready.

Planned integration boundary:

- Keep `nearcast` as the main executable and CLI.
- Do not import UxPlay's `main()` as the product entry point.
- Wrap UxPlay RAOP, FairPlay, DNSSD, renderer callbacks, and control code behind `src/airplay/AirPlayReceiverHost`.
- Preserve original UxPlay copyright headers and third-party license files.
- Port POSIX/pthread/unistd/socket/time helpers to MSVC-compatible implementations before enabling the build.
