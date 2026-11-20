# NearCast Tools Manager

`NearCastToolsManager.exe` is the repository-tracked Windows operator utility.
It can query NearCast versions from Mosapi, download script-tools or MSI
artifacts, inspect the currently installed NearCast version, install an MSI,
install and run NearCast, run an existing NearCast installation with additional
arguments, and stop all NearCast processes. Installed-version detection first
checks an EXE-verified launch receipt, then reads the `version=` field from
`VERSION.txt` and falls back to the `nearcast.exe` file version.

The executable is a self-contained .NET Framework WinForms application. The
release `script-tools` archive includes the latest rebuilt copy so that the
manager can download the next archive and continue the upgrade cycle.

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

## Checked-in Tools Manager binary

Updated on 2026-11-20 with all nine embedded resources matching the current
sources. The embedded launch interface is version 1.3. The upload action
includes a snapshot of the saved RX settings when available.

Version 1.5.3 filters nonexistent inherited `LIB` search paths in child processes
so Windows PowerShell can compile the launch helper, including in historical
version-matched runners. It does not change user/machine environment variables
or installed launch files. Installation results refresh even when the following
launch fails. The current runner also scopes this cleanup to helper compilation
and restores its caller's process environment afterwards.
Windows PowerShell 5.1 built-in module paths take precedence over inherited
PowerShell 7 paths, so installation hash checks can resolve `Get-FileHash`.
Other inherited module paths are retained after the matching built-in path;
user/machine `PSModulePath` settings are not changed.

- File version: `1.5.3.0`
- Size: `306688` bytes
- SHA-256: `338AD24A5B3A54F40FC454A41DAFAEB965000A49069B229AC34FB0DFE5FE2D9B`

After rebuilding, run the existing syntax, network, download and script-tools
tests before replacing the tracked executable.

## NearCast Feedback Uploader

[`NearCastFeedbackUploader.exe`](NearCastFeedbackUploader.exe) is a separate
single-file GUI for submitting NearCast diagnostics to Mosapi. The archive
contains runtime logs and a snapshot of the saved RX preferences when available. It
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
- Size: `46080` bytes
- SHA-256: `E02F7B79D9113656C32100D8A941A45EC4D2DBF6FFCCFD4ACA6D9F57594683F3`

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
## NA20 -> NT10 pairing tool

[`NA20-NT10-Tail-Tool.exe`](na20-nt10-tail-tool/outputs/NA20-NT10-Tail-Tool.exe)
is the single-file pairing/provisioning GUI. It embeds the AXTP/AXDP command
line components it needs and is rebuilt in the Windows release workflow from
the checked-in tool sources. The current release `script-tools` archive carries
this latest executable alongside the log uploader and Tools Manager.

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
