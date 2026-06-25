[CmdletBinding()]
param(
    [string]$BuildRoot = "build",
    [string]$Configuration = "Release",
    [string]$OutputRoot = "dist",
    [string]$PackageName = "",
    [string]$AirPlayPrebuiltRoot = "third_party\prebuilt\airplay",
    [switch]$RequireAirPlayRuntime,
    [switch]$SkipZip
)

$ErrorActionPreference = "Stop"

function Resolve-FullPath {
    param([string]$PathValue)
    return [System.IO.Path]::GetFullPath($PathValue)
}

function Copy-DirectoryIfExists {
    param(
        [string]$Source,
        [string]$Destination
    )
    if (Test-Path -LiteralPath $Source -PathType Container) {
        New-Item -ItemType Directory -Force -Path $Destination | Out-Null
        Get-ChildItem -LiteralPath $Source -Force | ForEach-Object {
            Copy-Item -LiteralPath $_.FullName -Destination $Destination -Recurse -Force
        }
    }
}

function Copy-FileIfExists {
    param(
        [string]$Source,
        [string]$Destination
    )
    if (Test-Path -LiteralPath $Source -PathType Leaf) {
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Destination) | Out-Null
        Copy-Item -LiteralPath $Source -Destination $Destination -Force
    }
}

function Get-GStreamerRoot {
    param([string]$PrebuiltRoot)
    foreach ($candidate in @(
        (Join-Path $PrebuiltRoot "gstreamer\1.0\msvc_x86_64"),
        (Join-Path $PrebuiltRoot "gstreamer\msvc_x86_64"),
        (Join-Path $PrebuiltRoot "gstreamer")
    )) {
        if (Test-Path -LiteralPath (Join-Path $candidate "bin") -PathType Container) {
            return (Resolve-Path -LiteralPath $candidate).ProviderPath
        }
    }
    return ""
}

$repoRoot = Resolve-FullPath (Join-Path $PSScriptRoot "..")
$BuildRoot = Resolve-FullPath $BuildRoot
$OutputRoot = Resolve-FullPath $OutputRoot
$AirPlayPrebuiltRoot = Resolve-FullPath $AirPlayPrebuiltRoot

if ([string]::IsNullOrWhiteSpace($PackageName)) {
    $PackageName = "NearCast-windows-x64-$Configuration"
}

$packageDir = Join-Path $OutputRoot $PackageName
$zipPath = Join-Path $OutputRoot "$PackageName.zip"

if (Test-Path -LiteralPath $packageDir) {
    Remove-Item -LiteralPath $packageDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $packageDir | Out-Null

$exe = Get-ChildItem -Path $BuildRoot -Recurse -Filter "nearcast.exe" -File |
    Where-Object { $_.FullName -match "\\$Configuration\\nearcast\.exe$" } |
    Select-Object -First 1
if (-not $exe) {
    $exe = Get-ChildItem -Path $BuildRoot -Recurse -Filter "nearcast.exe" -File | Select-Object -First 1
}
if (-not $exe) {
    throw "nearcast.exe was not found under $BuildRoot"
}
Copy-Item -LiteralPath $exe.FullName -Destination $packageDir -Force

$pdb = Get-ChildItem -Path $BuildRoot -Recurse -Filter "nearcast.pdb" -File | Select-Object -First 1
if ($pdb) {
    Copy-Item -LiteralPath $pdb.FullName -Destination $packageDir -Force
}

foreach ($file in @("README.md", "LICENSE", "THIRD_PARTY_NOTICES.md", "ROADMAP.MD", "Run-nearcast-Diagnostics.ps1")) {
    Copy-FileIfExists -Source (Join-Path $repoRoot $file) -Destination (Join-Path $packageDir $file)
}
Copy-DirectoryIfExists -Source (Join-Path $repoRoot "docs") -Destination (Join-Path $packageDir "docs")
Copy-DirectoryIfExists -Source (Join-Path $repoRoot "config") -Destination (Join-Path $packageDir "config")

$runtimeRoot = Join-Path $packageDir "runtime"
$gstRoot = Get-GStreamerRoot -PrebuiltRoot $AirPlayPrebuiltRoot
if ($RequireAirPlayRuntime -and [string]::IsNullOrWhiteSpace($gstRoot)) {
    throw "AirPlay runtime packaging requires a GStreamer root under $AirPlayPrebuiltRoot."
}
if ($gstRoot) {
    Copy-DirectoryIfExists -Source (Join-Path $gstRoot "bin") -Destination (Join-Path $runtimeRoot "gstreamer\bin")
    Copy-DirectoryIfExists -Source (Join-Path $gstRoot "lib\gstreamer-1.0") -Destination (Join-Path $runtimeRoot "gstreamer\lib\gstreamer-1.0")
    Copy-DirectoryIfExists -Source (Join-Path $gstRoot "libexec\gstreamer-1.0") -Destination (Join-Path $runtimeRoot "gstreamer\libexec\gstreamer-1.0")
    Copy-DirectoryIfExists -Source (Join-Path $gstRoot "share") -Destination (Join-Path $runtimeRoot "gstreamer\share")
}

$vcpkgBin = Join-Path $AirPlayPrebuiltRoot "vcpkg\installed\x64-windows\bin"
$dnssdBin = Join-Path $AirPlayPrebuiltRoot "dnssd\Bin"
$bonjourRoot = Join-Path $AirPlayPrebuiltRoot "bonjour"
$bonjour64Installer = Join-Path $bonjourRoot "Bonjour64.msi"
$bonjourInstaller = Join-Path $bonjourRoot "Bonjour.msi"
if ($RequireAirPlayRuntime) {
    foreach ($requiredRuntimeDir in @(
        (Join-Path $runtimeRoot "gstreamer\bin"),
        (Join-Path $runtimeRoot "gstreamer\lib\gstreamer-1.0")
    )) {
        if (-not (Test-Path -LiteralPath $requiredRuntimeDir -PathType Container)) {
            throw "AirPlay runtime packaging failed to create required directory: $requiredRuntimeDir"
        }
    }
    if (-not (Test-Path -LiteralPath $vcpkgBin -PathType Container)) {
        throw "AirPlay runtime packaging requires vcpkg runtime bin: $vcpkgBin"
    }
    if (-not (Test-Path -LiteralPath $dnssdBin -PathType Container)) {
        throw "AirPlay runtime packaging requires DNSSD runtime bin: $dnssdBin"
    }
    if (-not (Test-Path -LiteralPath $bonjour64Installer -PathType Leaf) -or
            -not (Test-Path -LiteralPath $bonjourInstaller -PathType Leaf)) {
        Write-Warning "AirPlay runtime packaging did not find both Bonjour64.msi and Bonjour.msi under $bonjourRoot. Clean machines may need Bonjour installed separately before AirPlay is discoverable."
    }
}
Copy-DirectoryIfExists -Source $vcpkgBin -Destination (Join-Path $runtimeRoot "vcpkg\bin")
Copy-DirectoryIfExists -Source $dnssdBin -Destination (Join-Path $runtimeRoot "dnssd\Bin")
Copy-DirectoryIfExists -Source $bonjourRoot -Destination (Join-Path $runtimeRoot "bonjour")
Copy-FileIfExists -Source (Join-Path $AirPlayPrebuiltRoot "webview2\runtimes\win-x64\native\WebView2Loader.dll") -Destination (Join-Path $runtimeRoot "webview2\WebView2Loader.dll")
Copy-FileIfExists -Source (Join-Path $AirPlayPrebuiltRoot "manifest.json") -Destination (Join-Path $runtimeRoot "airplay-deps-manifest.json")

$packageReadme = @'
NearCast Windows x64 package

Run:
  nearcast.exe --log --source all --airplay-name nearcast

AirPlay runtime dependencies are bundled under runtime\ and are added by
nearcast.exe at startup. Use Run-nearcast-Diagnostics.ps1 for dependency
probing and crash dump setup.

Bonjour/DNS-SD note:
  This package includes dnssd.dll when the AirPlay dependency bundle provides it.
  If runtime\bonjour contains a Bonjour MSI, nearcast.exe checks the local
  Bonjour/mDNSResponder service before starting AirPlay, starts it when stopped,
  and installs it once when missing. Existing Bonjour installations are reused
  across NearCast updates.
'@
Set-Content -LiteralPath (Join-Path $packageDir "PACKAGE_README.txt") -Value $packageReadme -Encoding ASCII

if (-not $SkipZip) {
    if (Test-Path -LiteralPath $zipPath) {
        Remove-Item -LiteralPath $zipPath -Force
    }
    Compress-Archive -Path (Join-Path $packageDir "*") -DestinationPath $zipPath -Force
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath).Hash
    Set-Content -LiteralPath ($zipPath + ".sha256") -Value ("{0}  {1}" -f $hash, (Split-Path -Leaf $zipPath)) -Encoding ASCII
    Write-Host "Created $zipPath"
    Write-Host "SHA256 $hash"
}

Write-Host "PackageRoot=$packageDir"
