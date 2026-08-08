[CmdletBinding()]
param(
    [string]$BuildRoot = "build",
    [string]$Configuration = "Release",
    [string]$OutputRoot = "dist",
    [string]$PackageName = "",
    [string]$SymbolsPackageName = "",
    [string]$AirPlayPrebuiltRoot = "third_party\prebuilt\airplay",
    [switch]$RequireAirPlayRuntime,
    [switch]$IncludeSymbols,
    [switch]$CreateSymbolsPackage,
    [switch]$IncludeDocs,
    [switch]$IncludeNotices,
    [switch]$IncludeConfig,
    [switch]$IncludePackageReadme,
    [switch]$IncludeGStreamerDevelopmentFiles,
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

function Copy-GStreamerRuntimeShare {
    param(
        [string]$GStreamerRoot,
        [string]$DestinationRoot,
        [switch]$IncludeNotices,
        [switch]$IncludeDevelopmentFiles
    )

    $sourceShare = Join-Path $GStreamerRoot "share"
    if (-not (Test-Path -LiteralPath $sourceShare -PathType Container)) {
        return
    }

    $destinationShare = Join-Path $DestinationRoot "share"
    foreach ($runtimeDirectory in @("glib-2.0", "gstreamer", "gstreamer-1.0", "fontconfig")) {
        Copy-DirectoryIfExists -Source (Join-Path $sourceShare $runtimeDirectory) -Destination (Join-Path $destinationShare $runtimeDirectory)
    }
    Copy-FileIfExists -Source (Join-Path $sourceShare "versions.txt") -Destination (Join-Path $destinationShare "versions.txt")

    if ($IncludeNotices) {
        Copy-DirectoryIfExists -Source (Join-Path $sourceShare "licenses") -Destination (Join-Path $destinationShare "licenses")
    }

    if ($IncludeDevelopmentFiles) {
        foreach ($developmentDirectory in @("aclocal", "cmake", "gir-1.0", "gobject-introspection-1.0", "vs")) {
            Copy-DirectoryIfExists -Source (Join-Path $sourceShare $developmentDirectory) -Destination (Join-Path $destinationShare $developmentDirectory)
        }
    }
}

function Find-BuildOutputFile {
    param(
        [string]$BuildRoot,
        [string]$Configuration,
        [string]$FileName
    )

    $escapedConfiguration = [regex]::Escape($Configuration)
    $escapedFileName = [regex]::Escape($FileName)
    $file = Get-ChildItem -Path $BuildRoot -Recurse -Filter $FileName -File |
        Where-Object { $_.FullName -match "\\$escapedConfiguration\\$escapedFileName$" } |
        Select-Object -First 1
    if (-not $file) {
        $file = Get-ChildItem -Path $BuildRoot -Recurse -Filter $FileName -File | Select-Object -First 1
    }
    return $file
}

function Get-GitValue {
    param(
        [string]$RepoRoot,
        [string[]]$Arguments,
        [string]$Fallback = "unknown"
    )

    try {
        $value = & git -C $RepoRoot @Arguments 2>$null
        if ($LASTEXITCODE -eq 0 -and -not [string]::IsNullOrWhiteSpace($value)) {
            return ($value | Select-Object -First 1).Trim()
        }
    } catch {
    }
    return $Fallback
}

function New-VersionFileContent {
    param(
        [string]$PackageName,
        [string]$PackageType,
        [string]$Configuration,
        [string]$Version,
        [string]$GitSha,
        [string]$PackagedAtUtc,
        [string]$ExecutableSha256,
        [string]$SymbolsSha256 = ""
    )

    $lines = @(
        "name=NearCast",
        "packageName=$PackageName",
        "packageType=$PackageType",
        "configuration=$Configuration",
        "version=$Version",
        "git=$GitSha",
        "packagedAtUtc=$PackagedAtUtc",
        "executable=nearcast.exe",
        "executableSha256=$ExecutableSha256"
    )
    if (-not [string]::IsNullOrWhiteSpace($SymbolsSha256)) {
        $lines += "symbols=nearcast.pdb"
        $lines += "symbolsSha256=$SymbolsSha256"
    }
    return $lines
}

$repoRoot = Resolve-FullPath (Join-Path $PSScriptRoot "..")
$BuildRoot = Resolve-FullPath $BuildRoot
$OutputRoot = Resolve-FullPath $OutputRoot
$AirPlayPrebuiltRoot = Resolve-FullPath $AirPlayPrebuiltRoot

if ([string]::IsNullOrWhiteSpace($PackageName)) {
    $PackageName = "NearCast-windows-x64-$Configuration"
}
if ([string]::IsNullOrWhiteSpace($SymbolsPackageName)) {
    $SymbolsPackageName = "$PackageName-symbols"
}
if ($CreateSymbolsPackage -and
    [string]::Equals($PackageName, $SymbolsPackageName, [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "SymbolsPackageName must differ from PackageName."
}

$packageDir = Join-Path $OutputRoot $PackageName
$zipPath = Join-Path $OutputRoot "$PackageName.zip"
$symbolsPackageDir = Join-Path $OutputRoot $SymbolsPackageName
$symbolsZipPath = Join-Path $OutputRoot "$SymbolsPackageName.zip"

if (Test-Path -LiteralPath $packageDir) {
    Remove-Item -LiteralPath $packageDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $packageDir | Out-Null

$exe = Find-BuildOutputFile -BuildRoot $BuildRoot -Configuration $Configuration -FileName "nearcast.exe"
if (-not $exe) {
    throw "nearcast.exe was not found under $BuildRoot"
}
Copy-Item -LiteralPath $exe.FullName -Destination $packageDir -Force
$exeHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $exe.FullName).Hash
$gitSha = Get-GitValue -RepoRoot $repoRoot -Arguments @("rev-parse", "--short", "HEAD")
$version = Get-GitValue -RepoRoot $repoRoot -Arguments @("describe", "--tags", "--always", "--dirty") -Fallback $gitSha
$packagedAtUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")

$pdb = $null
$pdbHash = ""
if ($IncludeSymbols -or $CreateSymbolsPackage) {
    $pdb = Find-BuildOutputFile -BuildRoot $BuildRoot -Configuration $Configuration -FileName "nearcast.pdb"
    if (-not $pdb) {
        throw "nearcast.pdb was not found under $BuildRoot"
    }
    $pdbHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $pdb.FullName).Hash
    if ($IncludeSymbols) {
        Copy-Item -LiteralPath $pdb.FullName -Destination $packageDir -Force
    }
}

Set-Content `
    -LiteralPath (Join-Path $packageDir "VERSION.txt") `
    -Value (New-VersionFileContent `
        -PackageName $PackageName `
        -PackageType "main" `
        -Configuration $Configuration `
        -Version $version `
        -GitSha $gitSha `
        -PackagedAtUtc $packagedAtUtc `
        -ExecutableSha256 $exeHash `
        -SymbolsSha256 $(if ($IncludeSymbols) { $pdbHash } else { "" })) `
    -Encoding ASCII

Copy-FileIfExists -Source (Join-Path $repoRoot "scripts\Run-nearcast-Diagnostics.ps1") -Destination (Join-Path $packageDir "Run-nearcast-Diagnostics.ps1")
Copy-FileIfExists -Source (Join-Path $repoRoot "scripts\Check-NearCastGStreamer.ps1") -Destination (Join-Path $packageDir "Check-NearCastGStreamer.ps1")
Copy-FileIfExists -Source (Join-Path $repoRoot "scripts\Check-NearCastGStreamer.bat") -Destination (Join-Path $packageDir "Check-NearCastGStreamer.bat")
Copy-FileIfExists -Source (Join-Path $repoRoot "scripts\NearCast-GStreamer-Diagnostics.ps1") -Destination (Join-Path $packageDir "NearCast-GStreamer-Diagnostics.ps1")
Copy-FileIfExists -Source (Join-Path $repoRoot "scripts\NearCast-GStreamer-Diagnostics.bat") -Destination (Join-Path $packageDir "NearCast-GStreamer-Diagnostics.bat")
Copy-FileIfExists -Source (Join-Path $repoRoot "tools\windows\NearCast-GStreamer-Diagnostics.exe") -Destination (Join-Path $packageDir "NearCast-GStreamer-Diagnostics.exe")
Copy-FileIfExists -Source (Join-Path $repoRoot "docs\RELEASE_OPT_IN_OPTIONS.md") -Destination (Join-Path $packageDir "OPT_IN_OPTIONS.md")
if ($IncludeNotices) {
    foreach ($file in @("LICENSE", "THIRD_PARTY_NOTICES.md")) {
        Copy-FileIfExists -Source (Join-Path $repoRoot $file) -Destination (Join-Path $packageDir $file)
    }
}
if ($IncludeDocs) {
    foreach ($file in @("README.md")) {
        Copy-FileIfExists -Source (Join-Path $repoRoot $file) -Destination (Join-Path $packageDir $file)
    }
    $docsDestination = Join-Path $packageDir "docs"
    foreach ($file in @(
        "CONTROL_PLANE_PROTOCOL.md",
        "HID_TRANSPORT_RENDERING_CAPABILITIES.md",
        "RELEASE_OPT_IN_OPTIONS.md",
        "ROADMAP.MD",
        "TEST_CASES_SMOKE.md"
    )) {
        Copy-FileIfExists -Source (Join-Path $repoRoot "docs\$file") -Destination (Join-Path $docsDestination $file)
    }
}
if ($IncludeConfig) {
    Copy-DirectoryIfExists -Source (Join-Path $repoRoot "config") -Destination (Join-Path $packageDir "config")
}

$runtimeRoot = Join-Path $packageDir "runtime"
$gstRoot = Get-GStreamerRoot -PrebuiltRoot $AirPlayPrebuiltRoot
if ($RequireAirPlayRuntime -and [string]::IsNullOrWhiteSpace($gstRoot)) {
    throw "AirPlay runtime packaging requires a GStreamer root under $AirPlayPrebuiltRoot."
}
if ($gstRoot) {
    Copy-DirectoryIfExists -Source (Join-Path $gstRoot "bin") -Destination (Join-Path $runtimeRoot "gstreamer\bin")
    Copy-DirectoryIfExists -Source (Join-Path $gstRoot "lib\gstreamer-1.0") -Destination (Join-Path $runtimeRoot "gstreamer\lib\gstreamer-1.0")
    Copy-DirectoryIfExists -Source (Join-Path $gstRoot "libexec\gstreamer-1.0") -Destination (Join-Path $runtimeRoot "gstreamer\libexec\gstreamer-1.0")
    Copy-GStreamerRuntimeShare -GStreamerRoot $gstRoot -DestinationRoot (Join-Path $runtimeRoot "gstreamer") -IncludeNotices:$IncludeNotices -IncludeDevelopmentFiles:$IncludeGStreamerDevelopmentFiles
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

if ($IncludePackageReadme) {
$packageReadme = @'
NearCast Windows x64 package

Run:
  nearcast.exe --log
  Check-NearCastGStreamer.bat
  NearCast-GStreamer-Diagnostics.bat
  NearCast-GStreamer-Diagnostics.exe
  powershell -NoProfile -ExecutionPolicy Bypass -File .\Run-nearcast-Diagnostics.ps1 --log --airplay-debug

AirPlay runtime dependencies are bundled under runtime\ and are added by
nearcast.exe at startup. Run-nearcast-Diagnostics.ps1 can be used for
dependency probing and crash dump setup.

Install, run, stop, and ControlPlane WebSocket debugger tools are distributed
separately in NearCast-<version>-script-tools.zip. Extract that zip to a normal
working directory outside C:\Program Files\NearCast.

Bonjour/DNS-SD note:
  This package includes dnssd.dll when the AirPlay dependency bundle provides it.
  If runtime\bonjour contains a Bonjour MSI, nearcast.exe checks the local
  Bonjour/mDNSResponder service before starting AirPlay, starts it when stopped,
  and installs it once when missing. Existing Bonjour installations are reused
  across NearCast updates.
'@
    Set-Content -LiteralPath (Join-Path $packageDir "PACKAGE_README.txt") -Value $packageReadme -Encoding ASCII
}

if ($CreateSymbolsPackage) {
    if (Test-Path -LiteralPath $symbolsPackageDir) {
        Remove-Item -LiteralPath $symbolsPackageDir -Recurse -Force
    }
    New-Item -ItemType Directory -Force -Path $symbolsPackageDir | Out-Null

    Copy-Item -LiteralPath $pdb.FullName -Destination $symbolsPackageDir -Force
    Set-Content `
        -LiteralPath (Join-Path $symbolsPackageDir "VERSION.txt") `
        -Value (New-VersionFileContent `
            -PackageName $SymbolsPackageName `
            -PackageType "symbols" `
            -Configuration $Configuration `
            -Version $version `
            -GitSha $gitSha `
            -PackagedAtUtc $packagedAtUtc `
            -ExecutableSha256 $exeHash `
            -SymbolsSha256 $pdbHash) `
        -Encoding ASCII

    $manifest = @(
        "NearCast Windows x64 symbols",
        "",
        "PackageName=$PackageName",
        "SymbolsPackageName=$SymbolsPackageName",
        "Configuration=$Configuration",
        "Version=$version",
        "Git=$gitSha",
        "PackagedAtUtc=$packagedAtUtc",
        "Executable=nearcast.exe",
        "ExecutableSha256=$exeHash",
        "Symbols=nearcast.pdb",
        "SymbolsSha256=$pdbHash"
    )
    Set-Content -LiteralPath (Join-Path $symbolsPackageDir "SYMBOLS_MANIFEST.txt") -Value $manifest -Encoding ASCII
}

if (-not $SkipZip) {
    if (Test-Path -LiteralPath $zipPath) {
        Remove-Item -LiteralPath $zipPath -Force
    }
    Compress-Archive -Path (Join-Path $packageDir "*") -DestinationPath $zipPath -Force
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath).Hash
    Set-Content -LiteralPath ($zipPath + ".sha256") -Value ("{0}  {1}" -f $hash, (Split-Path -Leaf $zipPath)) -Encoding ASCII
    Write-Host "Created $zipPath"
    Write-Host "SHA256 $hash"

    if ($CreateSymbolsPackage) {
        if (Test-Path -LiteralPath $symbolsZipPath) {
            Remove-Item -LiteralPath $symbolsZipPath -Force
        }
        Compress-Archive -Path (Join-Path $symbolsPackageDir "*") -DestinationPath $symbolsZipPath -Force
        $symbolsHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $symbolsZipPath).Hash
        Set-Content -LiteralPath ($symbolsZipPath + ".sha256") -Value ("{0}  {1}" -f $symbolsHash, (Split-Path -Leaf $symbolsZipPath)) -Encoding ASCII
        Write-Host "Created $symbolsZipPath"
        Write-Host "SHA256 $symbolsHash"
    }
}

Write-Host "PackageRoot=$packageDir"
if ($CreateSymbolsPackage) {
    Write-Host "SymbolsPackageRoot=$symbolsPackageDir"
}
