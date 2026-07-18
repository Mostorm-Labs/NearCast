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

Rebuild the single-file uploader with:

```powershell
.\scripts\Build-NearCastFeedbackUploader.ps1 `
  -OutputPath '.\tools\windows\NearCastFeedbackUploader.exe'
```

- File version: `1.0.0.0`
- Size: `32256` bytes
- SHA-256: `811F5378F97F58677E5D32DA54399BF7E5C6A8C5D338A935DECD901EAEDC58DC`

## Checked-in binary

- File version: `1.1.0.0`
- Size: `177664` bytes
- SHA-256: `6DE0FCF3C991504D8CE881B4D2766F2E5DB9D25895C3DF5393B80A15BE7417BD`

After rebuilding, run the existing syntax, network, download and script-tools
tests before replacing the tracked executable.
