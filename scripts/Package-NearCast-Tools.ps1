[CmdletBinding()]
param(
    [string]$OutputRoot = 'dist',
    [string]$PackageName = 'NearCast-Tools',
    [Parameter(Mandatory)][string]$ControlPlaneDebuggerExePath,
    [Parameter(Mandatory)][string]$AxtpctlExePath,
    [Parameter(Mandatory)][string]$PairingToolExePath
)

$ErrorActionPreference = 'Stop'
if (!$PackageName -or $PackageName -in '.', '..' -or [IO.Path]::GetFileName($PackageName) -cne $PackageName -or
    $PackageName.IndexOfAny([IO.Path]::GetInvalidFileNameChars()) -ge 0) {
    throw 'PackageName must be a directory name.'
}
$repo = Split-Path -Parent $PSScriptRoot
$axdpTools = Join-Path $repo 'tools/windows/na20-nt10-tail-tool/outputs/tools'
$files = [ordered]@{
    'NearHub Cast Debugger.exe' = $ControlPlaneDebuggerExePath
    'axtpctl.exe' = $AxtpctlExePath
    'axdptool.exe' = Join-Path $axdpTools 'axdptool.exe'
    'axdp.dll' = Join-Path $axdpTools 'axdp.dll'
    'NA20-NT10-Tail-Tool.exe' = $PairingToolExePath
    'Invoke-NearCastMdnsDiagnostics.ps1' = Join-Path $PSScriptRoot 'Invoke-NearCastMdnsDiagnostics.ps1'
}
foreach ($source in $files.Values) {
    if (!(Test-Path -LiteralPath $source -PathType Leaf) -or !(Get-Item -LiteralPath $source).Length) {
        throw "Required tool input is missing or empty: $source"
    }
}

$output = [IO.Directory]::CreateDirectory([IO.Path]::GetFullPath($OutputRoot)).FullName
$package = Join-Path $output $PackageName
if (Test-Path -LiteralPath $package) {
    $existing = Get-Item -LiteralPath $package -Force
    if (!$existing.PSIsContainer -or ($existing.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
        $existing.Parent.FullName -ine $output.TrimEnd([IO.Path]::DirectorySeparatorChar)) {
        throw 'Refusing to replace a directory outside the selected output location.'
    }
    Remove-Item -LiteralPath $existing.FullName -Recurse -Force
}
$null = New-Item -ItemType Directory -Path $package
foreach ($entry in $files.GetEnumerator()) {
    Copy-Item -LiteralPath $entry.Value -Destination (Join-Path $package $entry.Key)
}
$readme = @'
NearCast Tools for Windows x64

NearHub Cast Debugger.exe opens Receiver, Protocol Lab, Tools, and Diagnostics.
It uses the Windows WebView2 Runtime.
axtpctl.exe is the AXTP command-line tool.
axdptool.exe is the AXDP command-line tool. Keep axdp.dll next to it.
NA20-NT10-Tail-Tool.exe configures the connection between NA20 and NT10.
Invoke-NearCastMdnsDiagnostics.ps1 collects Windows discovery diagnostics.

The separate script-tools archive provides the Launcher install and startup
scripts.
'@
[IO.File]::WriteAllText((Join-Path $package 'README.txt'), $readme, [Text.UTF8Encoding]::new($false))
$zipPath = Join-Path $output "$PackageName.zip"
Compress-Archive -LiteralPath @((Get-ChildItem -LiteralPath $package -File).FullName) -DestinationPath $zipPath -Force
$hash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash
Set-Content -LiteralPath "$zipPath.sha256" -Value "$hash  $PackageName.zip" -Encoding ASCII
Write-Host "Created $zipPath"
