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
- Size: `35328` bytes
- SHA-256: `3BE49D1CFECD234F805A54665F22D3B0AF1B7FC4EDE41DB79A7BC621483734A8`

## Checked-in binary

- File version: `1.1.0.0`
- Size: `180224` bytes
- SHA-256: `43A1837FAFBE2537B298412746DB9A79BC8B6F0786AD702CCECA49673BC69B89`

After rebuilding, run the existing syntax, network, download and script-tools
tests before replacing the tracked executable.
