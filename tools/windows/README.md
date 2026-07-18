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
- Size: `33280` bytes
- SHA-256: `442A7D03238040E59EB8DAD97B725AD37EC13DAE1ACCB3290135D85A52ABCF47`

## Checked-in binary

- File version: `1.1.0.0`
- Size: `178688` bytes
- SHA-256: `D579D907B1EA5D53D61E911278BC1B9FF5D5FC54758A64DCE03C4BBE6BEAAC9D`

After rebuilding, run the existing syntax, network, download and script-tools
tests before replacing the tracked executable.
