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

## NearCast mDNS Diagnostics

`NearCastMdnsDiagnostics.exe` is a read-only Windows operator utility for the
现场 mDNS/AirPlay discovery workflow. Run it immediately when the problem
appears; it keeps NearCast and the advertised name untouched. Each stage shows
its live status, evidence, and an explanation of likely causes:

- Bonjour Service/mDNSResponder status and recent Service Control Manager events
- UDP 5353 endpoints and owning processes
- active adapters, IP configuration, network category, and connectivity
- firewall profiles/rules plus VPN or virtual adapters
- NearCast listening sockets and mDNS-related log lines
- packet-capture readiness and the exact Wireshark/pktmon follow-up filter

The `导出报告` button saves a JSON report suitable for attaching to an issue.
The GUI defaults to English; use the language selector in the header and run
the check again to collect Chinese stage names and explanations. The collector
also accepts `-Language en` (default) or `-Language zh`.
The GUI is built from `scripts/NearCastMdnsDiagnostics.Gui.cs` and the embedded
`scripts/Invoke-NearCastMdnsDiagnostics.ps1` collector:

```powershell
.\scripts\Build-NearCastMdnsDiagnostics.ps1
```

The collector can also be run without the GUI:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Invoke-NearCastMdnsDiagnostics.ps1 -JsonLines -OutputPath .\nearcast-mdns-report.json
```
