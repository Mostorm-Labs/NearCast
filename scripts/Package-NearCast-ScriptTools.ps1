[CmdletBinding()]
param(
    [string]$OutputRoot = 'dist',
    [string]$ReleaseVersion = '',
    [string]$PackageName = 'NearCast-script-tools',
    [string]$ControlPlaneDebuggerExePath = '',
    [string]$AxtpctlExePath = '',
    [string]$PairingToolExePath = '',
    [string]$MdnsDiagnosticsExePath = ''
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
& (Join-Path $PSScriptRoot 'Update-NearCastLaunchAdapter.ps1') -Check

if (!$PackageName -or $PackageName -in @('.','..') -or [IO.Path]::GetFileName($PackageName) -cne $PackageName -or
    $PackageName.IndexOfAny([IO.Path]::GetInvalidFileNameChars()) -ge 0) {
    throw 'PackageName must be a directory name.'
}
$output = [IO.Directory]::CreateDirectory([IO.Path]::GetFullPath($OutputRoot)).FullName
$toolsRoot = Join-Path $output $PackageName
$zipPath = Join-Path $output "$PackageName.zip"
if (Test-Path -LiteralPath $toolsRoot) {
    $existing = Get-Item -LiteralPath $toolsRoot -Force
    if (!$existing.PSIsContainer -or ($existing.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
        $existing.Parent.FullName -ine $output) { throw 'Refusing to replace a directory outside the selected output location.' }
    Remove-Item -LiteralPath $existing.FullName -Recurse -Force
}
foreach ($folder in @($toolsRoot,(Join-Path $toolsRoot 'automation'),(Join-Path $toolsRoot 'diagnostics'),(Join-Path $toolsRoot 'device-tools'))) {
    $null = [IO.Directory]::CreateDirectory($folder)
}

function Copy-ToolFile([string]$Source, [string]$RelativePath) {
    if (!(Test-Path -LiteralPath $Source -PathType Leaf)) { throw "Required file missing: $Source" }
    Copy-Item -LiteralPath $Source -Destination (Join-Path $toolsRoot $RelativePath)
}

foreach ($name in @(
    'Run-NearCast.bat','Run-NearCast.ps1','Run-nearcast-Diagnostics.ps1','nearcast-launch-contract.json','STARTUP_CONTRACT.md',
    'Stop-NearCast.bat','Stop-NearCast.ps1','Restart-NearCast.bat','Restart-NearCast.ps1'
)) {
    Copy-ToolFile (Join-Path $PSScriptRoot $name) $name
}
foreach ($name in @(
    'Install-NearCast.bat','Install-NearCast.ps1','InstallRun-NearCast.bat','InstallRun-NearCast.ps1',
    'Install-LatestNearCast.ps1','Install-NearCastMsi.ps1','NearCast-InstallPrerequisites.psm1',
    'Provision-NearCastInstallationIdentity.ps1','Upload-NearCastLogs.bat','Upload-NearCastLogs.ps1'
)) {
    Copy-ToolFile (Join-Path $PSScriptRoot $name) "automation/$name"
}
foreach ($entry in @('Install-NearCast.bat','InstallRun-NearCast.bat','Upload-NearCastLogs.bat')) {
    # Keep the established root BAT invocation while grouping its dependencies.
    $forwarder = '@echo off' + "`r`n" + '"%~dp0automation\' + $entry + '" %*' + "`r`n"
    [IO.File]::WriteAllText((Join-Path $toolsRoot $entry),$forwarder,[Text.Encoding]::ASCII)
}

if (!$ControlPlaneDebuggerExePath) {
    $ControlPlaneDebuggerExePath = Join-Path $repo 'control-plane-ws-debugger/src-tauri/target/release/nearhub-cast-debugger.exe'
}
if (!$AxtpctlExePath) { $AxtpctlExePath = Join-Path $repo 'build/script-tools/Release/axtpctl.exe' }
if (!$PairingToolExePath) { $PairingToolExePath = Join-Path $repo 'tools/windows/na20-nt10-tail-tool/outputs/NA20-NT10-Tail-Tool.exe' }
if (!$MdnsDiagnosticsExePath) { $MdnsDiagnosticsExePath = Join-Path $repo 'tools/windows/NearCastMdnsDiagnostics.exe' }

Copy-ToolFile $ControlPlaneDebuggerExePath 'NearHub Cast Debugger.exe'
Copy-ToolFile $AxtpctlExePath 'device-tools/axtpctl.exe'
Copy-ToolFile $PairingToolExePath 'device-tools/NA20-NT10-Tail-Tool.exe'
Copy-ToolFile $MdnsDiagnosticsExePath 'diagnostics/NearCastMdnsDiagnostics.exe'

$readme = @'
NearHub Cast script tools

Extract to a working directory outside the receiver installation. Open
NearHub Cast Debugger.exe for receiver controls, Protocol Lab, Tools, and
Diagnostics. Tools can query versions, verify downloaded MSI or script tools,
and install, start or stop RX. Diagnostics can check GStreamer, save a
diagnostic ZIP, and submit feedback to Mosapi. The debugger uses WebView2.

Existing command-line entry points

  Install-NearCast.bat -latest
  Install-NearCast.bat -local <path-to-msi>
  InstallRun-NearCast.bat -latest -- --internal-debug
  Run-NearCast.bat -r --airplay-password
  Stop-NearCast.bat
  Restart-NearCast.bat
  Upload-NearCastLogs.bat -DryRun -OutputZip .\nearcast-diagnostic.zip

For this receiver version, keep the matching Run-NearCast files and their
receipt together. STARTUP_CONTRACT.md describes startup options and saved settings.

  automation\     Installer and feedback script dependencies.
  diagnostics\    mDNS and AirPlay discovery utility. Export a report from its UI.
  device-tools\   axtpctl.exe (use --help) and the NA20 to NT10 pairing utility.
'@
[IO.File]::WriteAllText((Join-Path $toolsRoot 'README.txt'),$readme,[Text.UTF8Encoding]::new($false))

$counter = Get-Content (Join-Path $repo 'build-version.json') -Raw | ConvertFrom-Json
$launchVersion = if ($ReleaseVersion) { $ReleaseVersion } else { "$($counter.logicalVersion).$($counter.build)" }
$launchRevision = (& git -C $repo rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0) { throw 'Could not determine the launch source revision.' }
& (Join-Path $PSScriptRoot 'Write-NearCastLaunchPackage.ps1') -PackageRoot $toolsRoot -Version $launchVersion -SourceRevision $launchRevision

Compress-Archive -Path (Join-Path $toolsRoot '*') -DestinationPath $zipPath -Force
$hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath).Hash
Set-Content -LiteralPath ($zipPath + '.sha256') -Value "$hash  $([IO.Path]::GetFileName($zipPath))" -Encoding ASCII
Write-Host "Created $zipPath"
Write-Host "SHA256 $hash"
Write-Host "PackageRoot=$toolsRoot"
