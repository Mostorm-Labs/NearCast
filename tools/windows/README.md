# NearCast Tools Manager

`NearCastToolsManager.exe` is the repository-tracked Windows operator utility.
It can query NearCast versions from Mosapi, download script-tools or MSI
artifacts, install an MSI, install and run NearCast, run an existing NearCast
installation with additional arguments, and stop all NearCast processes.

The executable is a self-contained .NET Framework WinForms application. It is
stored here for convenient direct use and is intentionally not included in the
NearCast MSI, release package, or script-tools archive.

## Rebuild

From the repository root on Windows:

```powershell
.\scripts\Build-NearCastScriptToolsDownloader.ps1 `
  -OutputPath '.\tools\windows\NearCastToolsManager.exe'
```

The source of truth is
[`scripts/Download-NearCastScriptTools.Gui.cs`](../../scripts/Download-NearCastScriptTools.Gui.cs)
plus the PowerShell and batch resources embedded by
[`scripts/Build-NearCastScriptToolsDownloader.ps1`](../../scripts/Build-NearCastScriptToolsDownloader.ps1).

## NearCast Feedback Uploader

[`NearCastFeedbackUploader.exe`](NearCastFeedbackUploader.exe) is a separate
single-file GUI for collecting `nearcast-*.log` files from the default
`C:\Program Files\NearCast` installation and submitting them to Mosapi. It
uses `developer@auditoryworks.tech` as the initial email, asks for confirmation
before upload, and supports a local ZIP-only dry run. The implementation and
no-pause BAT wrapper are [Upload-NearCastLogs.ps1](../../scripts/Upload-NearCastLogs.ps1)
and [Upload-NearCastLogs.bat](../../scripts/Upload-NearCastLogs.bat).
The uploader reads `HTTPS_PROXY`/`HTTP_PROXY` when present, then falls back to
the Windows system proxy.

Rebuild the single-file uploader with:

```powershell
.\scripts\Build-NearCastFeedbackUploader.ps1 `
  -OutputPath '.\tools\windows\NearCastFeedbackUploader.exe'
```

- File version: `1.0.0.0`
- Size: `37888` bytes
- SHA-256: `5CA4A5A3AF29B1F32E564AE6D44AB9B3AB7ACCCE98E7E65C017D449AEB815C47`

## Checked-in binary

- File version: `1.1.0.0`
- Size: `182784` bytes
- SHA-256: `F6918FF105FB7975F0D43AB6B68CD68536E7B8F7EACA2570000D4A278839954F`

After rebuilding, run the existing syntax, network, download and script-tools
tests before replacing the tracked executable.

## NearCast GStreamer Diagnostics

[`NearCast-GStreamer-Diagnostics.exe`](NearCast-GStreamer-Diagnostics.exe) is
the single-file GUI for checking the NearCast GStreamer runtime, H.264/H.265
codec factories, D3D11 registration and plugin cache health. The GUI and
checker scripts are embedded in the executable; the adjacent `.ps1` files are
only source/debug copies and are not required at runtime.

Build it from the repository root with:

```powershell
.\scripts\Build-NearCastGStreamerDiagnostics.ps1
```

The default output is `tools/windows/NearCast-GStreamer-Diagnostics.exe`.
The executable searches the default NearCast installation locations. For a
custom installation, pass `-InstallDir`:

```powershell
.\tools\windows\NearCast-GStreamer-Diagnostics.exe -InstallDir 'D:\NearCast'
```
