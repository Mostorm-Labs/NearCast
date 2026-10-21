[CmdletBinding()]
param(
    [string]$OutputRoot = "dist",
    [string]$PackageName = "NearCast-script-tools",
    [string]$ControlPlaneDebuggerExePath = "",
    [string]$AxtpctlExePath = "",
    [string]$FeedbackUploaderExePath = "",
    [string]$ToolsManagerExePath = "",
    [string]$PairingToolExePath = "",
    [string]$GStreamerDiagnosticsExePath = "",
    [string]$MdnsDiagnosticsExePath = ""
)

$ErrorActionPreference = "Stop"

function Resolve-FullPath {
    param([string]$PathValue)
    return [System.IO.Path]::GetFullPath($PathValue)
}

function Copy-RequiredFile {
    param(
        [string]$Source,
        [string]$Destination,
        [string]$DisplayName = ""
    )

    if (-not (Test-Path -LiteralPath $Source -PathType Leaf)) {
        if ([string]::IsNullOrWhiteSpace($DisplayName)) {
            $DisplayName = $Source
        }
        throw "Required script tool file was not found: $DisplayName ($Source)"
    }

    Copy-Item -LiteralPath $Source -Destination $Destination -Force
}

function Write-ToolFile {
    param(
        [string]$Path,
        [string]$Value,
        [System.Text.Encoding]$Encoding = [System.Text.Encoding]::UTF8
    )

    [System.IO.File]::WriteAllText($Path, $Value, $Encoding)
}

$repoRoot = Resolve-FullPath (Join-Path $PSScriptRoot "..")
$outputRootFull = Resolve-FullPath $OutputRoot
$toolsRoot = Join-Path $outputRootFull $PackageName
$zipPath = Join-Path $outputRootFull ("{0}.zip" -f $PackageName)

if ([string]::IsNullOrWhiteSpace($ControlPlaneDebuggerExePath)) {
    $ControlPlaneDebuggerExePath = Join-Path $repoRoot "control-plane-ws-debugger\src-tauri\target\release\nearcast-control-plane-ws-debugger.exe"
}
$ControlPlaneDebuggerExePath = Resolve-FullPath $ControlPlaneDebuggerExePath

if ([string]::IsNullOrWhiteSpace($AxtpctlExePath)) {
    $AxtpctlExePath = Join-Path $repoRoot "build\script-tools\Release\axtpctl.exe"
}
$AxtpctlExePath = Resolve-FullPath $AxtpctlExePath

if ([string]::IsNullOrWhiteSpace($FeedbackUploaderExePath)) {
    $FeedbackUploaderExePath = Join-Path $repoRoot "build\script-tools\Release\NearCastFeedbackUploader.exe"
}
$FeedbackUploaderExePath = Resolve-FullPath $FeedbackUploaderExePath

if ([string]::IsNullOrWhiteSpace($ToolsManagerExePath)) {
    $ToolsManagerExePath = Join-Path $repoRoot "tools\windows\NearCastToolsManager.exe"
}
$ToolsManagerExePath = Resolve-FullPath $ToolsManagerExePath

if ([string]::IsNullOrWhiteSpace($PairingToolExePath)) {
    $PairingToolExePath = Join-Path $repoRoot "tools\windows\na20-nt10-tail-tool\outputs\NA20-NT10-Tail-Tool.exe"
}
$PairingToolExePath = Resolve-FullPath $PairingToolExePath

if ([string]::IsNullOrWhiteSpace($GStreamerDiagnosticsExePath)) {
    $GStreamerDiagnosticsExePath = Join-Path $repoRoot "tools\windows\NearCast-GStreamer-Diagnostics.exe"
}
$GStreamerDiagnosticsExePath = Resolve-FullPath $GStreamerDiagnosticsExePath

if ([string]::IsNullOrWhiteSpace($MdnsDiagnosticsExePath)) {
    $MdnsDiagnosticsExePath = Join-Path $repoRoot "tools\windows\NearCastMdnsDiagnostics.exe"
}
$MdnsDiagnosticsExePath = Resolve-FullPath $MdnsDiagnosticsExePath

if (Test-Path -LiteralPath $toolsRoot) {
    Remove-Item -LiteralPath $toolsRoot -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $toolsRoot | Out-Null
New-Item -ItemType Directory -Force -Path $outputRootFull | Out-Null

foreach ($file in @(
    "Install-NearCast.bat",
    "Install-NearCast.ps1",
    "InstallRun-NearCast.bat",
    "InstallRun-NearCast.ps1",
    "Install-NearCastMsi.ps1",
    "Provision-NearCastInstallationIdentity.ps1",
    "Install-LatestNearCast.ps1",
    "NearCast-InstallPrerequisites.psm1",
    "Run-NearCast.bat",
    "Run-nearcast-Diagnostics.ps1",
    "Stop-NearCast.bat",
    "Stop-NearCast.ps1",
    "Restart-NearCast.bat",
    "Restart-NearCast.ps1",
    "Upload-NearCastLogs.bat",
    "Upload-NearCastLogs.ps1",
    "Test-NearCastScriptTools.ps1",
    "Test-NearCastInstallPrerequisites.ps1",
    "Test-NearCastLogUpload.ps1"
)) {
    Copy-RequiredFile -Source (Join-Path $repoRoot "scripts\$file") -Destination (Join-Path $toolsRoot $file)
}

Copy-RequiredFile `
    -Source $ControlPlaneDebuggerExePath `
    -Destination (Join-Path $toolsRoot "NearCast ControlPlane WS Debugger.exe") `
    -DisplayName "NearCast ControlPlane WS Debugger Tauri release exe"

Copy-RequiredFile `
    -Source $AxtpctlExePath `
    -Destination (Join-Path $toolsRoot "axtpctl.exe") `
    -DisplayName "Axent axtpctl CLI"

Copy-RequiredFile `
    -Source $FeedbackUploaderExePath `
    -Destination (Join-Path $toolsRoot "NearCastFeedbackUploader.exe") `
    -DisplayName "NearCast feedback uploader GUI"

Copy-RequiredFile `
    -Source $ToolsManagerExePath `
    -Destination (Join-Path $toolsRoot "NearCastToolsManager.exe") `
    -DisplayName "NearCast tools manager"

Copy-RequiredFile `
    -Source $PairingToolExePath `
    -Destination (Join-Path $toolsRoot "NA20-NT10-Tail-Tool.exe") `
    -DisplayName "NA20 to NT10 pairing tool"

Copy-RequiredFile `
    -Source $GStreamerDiagnosticsExePath `
    -Destination (Join-Path $toolsRoot "NearCast-GStreamer-Diagnostics.exe") `
    -DisplayName "NearCast GStreamer diagnostics tool"

Copy-RequiredFile `
    -Source $MdnsDiagnosticsExePath `
    -Destination (Join-Path $toolsRoot "NearCastMdnsDiagnostics.exe") `
    -DisplayName "NearCast mDNS diagnostics tool"

$readme = @'
NearCast script tools

Extract this zip to a normal working directory outside the NearCast
installation directory. Do not extract it to C:\Program Files\NearCast.

Everything is intentionally placed in this folder root, so the common tools can
be run directly:

  Install-NearCast.bat -list
  Install-NearCast.bat -latest
  Install-NearCast.bat -version 0.1.52
  Install-NearCast.bat -local .\NearCast-0.1.52-windows-x64.msi
  InstallRun-NearCast.bat -latest -- --airplay-name "Room"

  Run-NearCast.bat -r
  Run-NearCast.bat -legacy -d
  Run-NearCast.bat -legacy -r -path "C:\Program Files\NearCast" --source hid

  Stop-NearCast.bat
  Stop-NearCast.bat -DryRun
  Restart-NearCast.bat --airplay-name "Room"

  Upload-NearCastLogs.bat

  axtpctl.exe --help
  axtpctl.exe -t mock ping

  NearCastFeedbackUploader.exe

  NearCastToolsManager.exe

  NA20-NT10-Tail-Tool.exe

  NearCast-GStreamer-Diagnostics.exe

  NearCastMdnsDiagnostics.exe

  "NearCast ControlPlane WS Debugger.exe"

See the *-USAGE.md files for details.
'@
Write-ToolFile -Path (Join-Path $toolsRoot "README.txt") -Value $readme -Encoding ([System.Text.Encoding]::ASCII)

$installUsage = @'
# NearCast install tool

Run these commands from a normal working directory outside
`C:\Program Files\NearCast`.

## Commands

Install a local MSI file:

```bat
Install-NearCast.bat -local .\NearCast-0.1.52-windows-x64.msi
```

List available online versions from Mosapi:

```bat
Install-NearCast.bat -list
Install-NearCast.bat -list -ListLimit 20
```

Download and install the latest online version:

```bat
Install-NearCast.bat -latest
```

Download and install a specific online version:

```bat
Install-NearCast.bat -version 0.1.52
```

## Output files

`-latest` and `-version` download the MSI and SHA256 file to the current
directory. The install log and result JSON are also written there.

`-local` installs the MSI path you pass in. Unless you override paths with
PowerShell arguments, it writes:

```text
nearcast-upgrade.log
nearcast-upgrade.result.json
```

## Extra arguments

Arguments after the main command are passed to the underlying PowerShell
installer. Common examples:

```bat
Install-NearCast.bat -local .\NearCast-0.1.52-windows-x64.msi -Elevate
Install-NearCast.bat -version 0.1.52 -Elevate
Install-NearCast.bat -latest -JsonOnly
Install-NearCast.bat -local .\NearCast-0.1.52-windows-x64.msi -LogPath .\install.log -ResultPath .\install.result.json
```

## Downgrade behavior

If the installed NearCast version is newer than the target version, the scripts
first close `nearcast.exe`, then quietly uninstall the installed copy through
MSI ProductCode, and finally install the requested MSI.

## Installed dependency gate

Installation requests elevate once. After the NearCast MSI has completely
finished, the same administrator PowerShell verifies the Microsoft VC Runtime,
installs the bundled runtime only when required, and validates GStreamer D3D11.
InstallRun starts NearCast only when those checks pass. Exit code 3010 or 1641
is recorded as `rebootRequired` but is not treated as a dependency failure when
the post-install VC Runtime and GStreamer checks pass.

`NearCast-InstallPrerequisites.psm1` should be included when an external host
copies installer scripts from this archive. Older hosts whose extraction
allowlist does not include the module remain compatible: the installer records
`prerequisiteMode=LegacyStartupFallback`, skips the installed dependency gate,
and lets NearCast perform its existing first-start prerequisite checks.
'@
Write-ToolFile -Path (Join-Path $toolsRoot "Install-NearCast-USAGE.md") -Value $installUsage

$installRunUsage = @'
# NearCast install-and-run tool

`InstallRun-NearCast.bat` installs a package and starts NearCast only when the
installation and installed dependency checks succeed. It waits for the installer and the launcher's startup
diagnostics, but it does not wait for `nearcast.exe` to exit.

```bat
InstallRun-NearCast.bat -latest -- --airplay-name "Room"
InstallRun-NearCast.bat -latest -Elevate --airplay-name "Room"
InstallRun-NearCast.bat -local .\NearCast-0.1.71-windows-x64.msi -- -legacy --source hid
```

Use `--` to separate installer options from NearCast options. For convenience,
the first `--xxx`, `-r`, `-d`, or `-path` also starts the NearCast argument
section. `-InstallDir` becomes the launch `-path` unless an explicit Run
`-path` is supplied. `-list` is intentionally rejected because it does not
install a runnable version.
'@
Write-ToolFile -Path (Join-Path $toolsRoot "InstallRun-NearCast-USAGE.md") -Value $installRunUsage

$runUsage = @'
# NearCast run tool

`Run-NearCast.bat` starts NearCast through `Run-nearcast-Diagnostics.ps1`.
By default it launches:

```text
C:\Program Files\NearCast\nearcast.exe
```

## Commands

Regular Unified field run (also the no-argument default):

```bat
Run-NearCast.bat -r
```

Deep HID/media diagnostics:

```bat
Run-NearCast.bat -legacy -d
```

Run a specific installed, release, or debug build:

```bat
Run-NearCast.bat -r -path "C:\Program Files\NearCast"
Run-NearCast.bat -legacy -r -path .\build\Release --source hid
Run-NearCast.bat -legacy -d -path .\build\Debug --hid-av-sync-mode audio-master
Run-NearCast.bat -legacy -r -path .\build\Release\nearcast.exe --source airplay
```

## Argument behavior

The bat file consumes `-r`, `-d`, `-path`, `-legacy`, `-unified`, `-protocols`,
`--profile`, `--protocols` (including the old `--presentation-*` aliases), and help.
Other arguments are appended to the NearCast command line after the
explicit defaults listed near the top of the bat file, so they can override a
single option without editing the script.

`-d` requires `-legacy` and adds `--debug` and `--hid-media-diagnostics`.

## Default launch profile

The bat file explicitly selects Unified before appending extra arguments:

```text
--profile unified --control-bind 127.0.0.1 --control-port 7020
```

Fresh Unified defaults are capacity `1`, layout `auto-fit-content`, audio
`manual/exclusive`, and all three protocols enabled. Manual audio requires an
explicit per-route enable. Optional overrides stay empty: saved fields take
precedence over build defaults and startup does not implicitly save. The EXE
uses `--capacity`, `--layout`, `--audio-control`, `--audio-mix`, `--protocols`,
`--profile` and `--settings-file`; old `--presentation-*` names remain aliases.
Direct EXE startup still uses a saved profile, then legacy if none is saved.

`-legacy` selects the original host with these legacy-only defaults:

```text
--source all
--control-bind 127.0.0.1 --control-port 7020
--hid-flow-mode conservative
--hid-media-delivery push
--hid-max-video-frames 0
--hid-max-queue-latency-ms 500
--hid-catch-up-recovery-buffer-ms 20
--hid-fps-cap 0
--hid-av-sync-mode independent
--hid-h264-feed-mode stream-chunk
--hid-auto-keyframe-on-drop
--airplay-video-sink d3d11videosink
--airplay-ws-port 0
--airplay-debug
```

When `NC_AIRPLAY_NAME` is empty (the default), the launcher omits
`--airplay-name` and NearCast generates `nearcast-XXXX` from `[0-9a-z]` for that process.
Set `NC_AIRPLAY_NAME` or pass `--airplay-name` to use a fixed name.

To persistently change this profile, edit the `NC_*` variables near the top of
`Run-NearCast.bat`. To make a one-off override, append the NearCast CLI option
after `-r` or `-d`, for example:

```bat
Run-NearCast.bat -legacy -r --hid-media-delivery push-async
Run-NearCast.bat -legacy -r --hid-max-queue-latency-ms 600
```
'@
Write-ToolFile -Path (Join-Path $toolsRoot "Run-NearCast-USAGE.md") -Value $runUsage

$stopUsage = @'
# NearCast stop tool

`Stop-NearCast.bat` force-stops all running `nearcast.exe` processes and waits
until they have disappeared. This is useful before installing, rebuilding, or
testing package replacement.

## Commands

Stop NearCast:

```bat
Stop-NearCast.bat
```

Only list matching processes:

```bat
Stop-NearCast.bat -DryRun
```

Tune wait behavior:

```bat
Stop-NearCast.bat -TimeoutSeconds 10 -StableMilliseconds 1500
```
'@
Write-ToolFile -Path (Join-Path $toolsRoot "Stop-NearCast-USAGE.md") -Value $stopUsage

$restartUsage = @'
# NearCast restart tool

`Restart-NearCast.bat` stops all NearCast processes first. If stopping fails,
it returns the stop exit code and does not start a replacement process.

```bat
Restart-NearCast.bat
Restart-NearCast.bat -d --airplay-name "Room"
Restart-NearCast.bat -r -path "C:\Program Files\NearCast"
```

With no arguments it starts the release profile. All arguments are passed to
`Run-NearCast.bat`.
'@
Write-ToolFile -Path (Join-Path $toolsRoot "Restart-NearCast-USAGE.md") -Value $restartUsage

$uploadLogsUsage = @'
# NearCast log upload tool

`Upload-NearCastLogs.bat` collects `nearcast-*.log` from the default
`C:\Program Files\NearCast` installation and `%LOCALAPPDATA%\nearcast\logs`,
then submits a Mosapi diagnostic feedback. It uses
`developer@auditoryworks.tech` by default and returns the PowerShell exit code
without pausing.

Upload the logs:

```bat
Upload-NearCastLogs.bat
```

Use another installation directory or email:

```bat
Upload-NearCastLogs.bat -InstallDir "D:\NearCast" -Email developer@auditoryworks.tech
```

Create a local ZIP without network access:

```bat
Upload-NearCastLogs.bat -DryRun -OutputZip .\nearcast-diagnostic.zip
```

Force a direct connection when the machine has a stale system proxy:

```bat
Upload-NearCastLogs.bat -NoProxy
```

The upload includes only the collected log archive and a small manifest. Review
the logs before uploading if the machine may contain sensitive diagnostic data.

The same workflow is available as the single-file `NearCastFeedbackUploader.exe`.
'@
Write-ToolFile -Path (Join-Path $toolsRoot "Upload-NearCastLogs-USAGE.md") -Value $uploadLogsUsage

$axtpctlUsage = @'
# axtpctl

`axtpctl.exe` is the Axent-owned AXTP command-line tool included for device
diagnostics and firmware workflows. It is not part of the NearCast product
installation.

```bat
axtpctl.exe --help
axtpctl.exe -t mock ping
```
'@
Write-ToolFile -Path (Join-Path $toolsRoot "Axtpctl-USAGE.md") -Value $axtpctlUsage

$controlPlaneUsage = @'
# NearCast ControlPlane WS Debugger

Run the debugger directly from this folder:

```bat
"NearCast ControlPlane WS Debugger.exe"
```

It is the Tauri desktop debugger for NearCast ControlPlane WebSocket traffic.
The default local endpoint is:

```text
ws://127.0.0.1:7020/
```

For Unified P0/P1, select receivers at startup:

```bat
Run-NearCast.bat -r -protocols "airplay,webcast" --airplay-password
Run-NearCast.bat -r -protocols hid
Run-NearCast.bat -r -protocols none
```

Use -path to choose a local build. Omitted receivers do not start. The debugger
reads capabilities and an atomic combined snapshot; select an occupied exact
target for per-route stop/audio/focus. The primary console exposes all ten settings
with typed controls, current/applied/saved/startup values and explicit Save each
change. Apply sends one field; Stop requires confirmation. Advanced templates and
raw frames remain in the collapsed inspector. Query the original asynchronous result. Capacity/protocol/profile settings are next-start changes;
the debugger never restarts the receiver or replays writes on reconnect.

Control defaults to loopback in both profiles. To control Unified from another
computer, add `-lan` to Run-NearCast.bat, or pass `--control-lan` / explicit
`--control-bind 0.0.0.0 --control-port 7020` to nearcast.exe. Connect the debugger
to the receiver's actual LAN IP, never 0.0.0.0 or the other computer's localhost.

Current ControlPlane LAN mode is unauthenticated. Use it only on trusted
networks.
'@
Write-ToolFile -Path (Join-Path $toolsRoot "ControlPlane-Ws-Debugger-USAGE.md") -Value $controlPlaneUsage

$toolsManagerUsage = @'
# NearCast Tools Manager

`NearCastToolsManager.exe` is the self-contained version-management utility.
It can query Mosapi, download the latest script-tools archive or MSI, inspect
the installed version, and launch the installer. Keep it next to the other
script tools; a newly downloaded script-tools archive contains the next
manager binary, so the tooling can upgrade itself in a later cycle.

```text
NearCastToolsManager.exe
```

Use Startup configuration to select Unified/Legacy, receiver protocols, source
capacity, layout/audio overrides and local/LAN control with its port. Product
settings default to Use saved setting; choosing an override is explicit. The
argument preview is read-only. Advanced extra arguments cannot duplicate managed
options and are never saved. Only nonsecret GUI choices are remembered under
%LOCALAPPDATA%/NearCastToolsManager/launch-options.json. Editing does not operate
a running receiver. Presentation preferences are live in the ControlPlane console.

The online version query includes all Mosapi states by default. The underlying
scripts also accept `-ReleaseFilter all|release|alpha|beta` when a narrower
channel view is needed.
'@
Write-ToolFile -Path (Join-Path $toolsRoot "NearCastToolsManager-USAGE.md") -Value $toolsManagerUsage

$pairingToolUsage = @'
# NA20 to NT10 pairing tool

`NA20-NT10-Tail-Tool.exe` reads the NA20 access-point configuration and writes
the corresponding Wi-Fi and pairing information to an NT10 tail. The required
AXTP/AXDP command-line components are embedded in the single-file executable.

Run it from a Windows machine with the NA20 and NT10 devices connected:

```text
NA20-NT10-Tail-Tool.exe
```
'@
Write-ToolFile -Path (Join-Path $toolsRoot "NA20-NT10-Tail-Tool-USAGE.md") -Value $pairingToolUsage

$gstreamerDiagnosticsUsage = @'
# NearCast GStreamer diagnostics

`NearCast-GStreamer-Diagnostics.exe` checks the installed NearCast GStreamer
runtime, codec factories, D3D11 registration and plugin-cache health. It is a
read-only diagnostic tool unless you explicitly choose the cache repair action.

Run it from the script-tools directory:

```text
NearCast-GStreamer-Diagnostics.exe
```

For a non-default installation directory, pass:

```text
NearCast-GStreamer-Diagnostics.exe -InstallDir "D:\NearCast"
```
'@
Write-ToolFile `
    -Path (Join-Path $toolsRoot "NearCast-GStreamer-Diagnostics-USAGE.md") `
    -Value $gstreamerDiagnosticsUsage

$mdnsDiagnosticsUsage = @'
# NearCast mDNS diagnostics

`NearCastMdnsDiagnostics.exe` collects read-only evidence for Bonjour/mDNS and
AirPlay discovery problems, including service state, UDP 5353 endpoints,
network adapters, firewall profiles, NearCast sockets and recent log lines.

Run it as soon as the discovery problem appears:

```text
NearCastMdnsDiagnostics.exe
```

Use the language selector in the GUI to switch between English and Chinese.
The report export button writes a JSON report that can be attached to an issue.
'@
Write-ToolFile `
    -Path (Join-Path $toolsRoot "NearCastMdnsDiagnostics-USAGE.md") `
    -Value $mdnsDiagnosticsUsage

if (Test-Path -LiteralPath $zipPath) {
    Remove-Item -LiteralPath $zipPath -Force
}
Compress-Archive -Path (Join-Path $toolsRoot "*") -DestinationPath $zipPath -Force
$hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath).Hash
Set-Content -LiteralPath ($zipPath + ".sha256") -Value ("{0}  {1}" -f $hash, (Split-Path -Leaf $zipPath)) -Encoding ASCII

Write-Host "Created $zipPath"
Write-Host "SHA256 $hash"
Write-Host "PackageRoot=$toolsRoot"
