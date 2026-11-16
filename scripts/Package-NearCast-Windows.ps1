[CmdletBinding()]
param(
    [string]$SourceRoot = "",
    [switch]$DevelopmentSnapshot,
    [string]$BuildRoot = "build",
    [string]$Configuration = "Release",
    [string]$OutputRoot = "dist",
    [string]$ReleaseVersion = "",
    [string]$PackageName = "",
    [string]$SymbolsPackageName = "",
    [string]$AirPlayPrebuiltRoot = "third_party\prebuilt\airplay",
    [string]$GStreamerRoot = "",
    [string]$VcRuntimeInstaller = "third_party\redist\VC_redist.x64.exe",
    [string]$VcRuntimeSha256 = "CC0FF0EB1DC3F5188AE6300FAEF32BF5BEEBA4BDD6E8E445A9184072096B713B",
    [switch]$RequireAirPlayRuntime,
    [switch]$RequireHidGStreamerRuntime,
    [switch]$IncludeSymbols,
    [switch]$CreateSymbolsPackage,
    [switch]$IncludeDocs,
    [switch]$IncludeNotices,
    [switch]$IncludeConfig,
    [switch]$IncludePackageReadme,
    [switch]$IncludeGStreamerDevelopmentFiles,
    [switch]$IncludeAllGStreamerPlugins,
    [switch]$SkipZip
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "Unified-DependencyPolicy.ps1")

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
    param(
        [string]$ExplicitRoot,
        [string]$PrebuiltRoot,
        [string]$CMakeCacheRoot,
        [switch]$IncludeDeveloperFallbacks
    )

    # Prefer an explicitly supplied SDK, then the effective root recorded by
    # CMake.  The latter matters for PKG_CONFIG_PATH-only configurations:
    # CMake derives and caches GSTREAMER_1_0_ROOT_MSVC_X86_64 even when no
    # environment variable or conventional developer path is available.
    $candidates = @($ExplicitRoot, $CMakeCacheRoot)
    if (-not [string]::IsNullOrWhiteSpace($PrebuiltRoot)) {
        $candidates += @(
            (Join-Path $PrebuiltRoot "gstreamer\1.0\msvc_x86_64"),
            (Join-Path $PrebuiltRoot "gstreamer\msvc_x86_64"),
            (Join-Path $PrebuiltRoot "gstreamer")
        )
    }
    if ($IncludeDeveloperFallbacks) {
        $candidates += @(
            $env:GSTREAMER_1_0_ROOT_MSVC_X86_64,
            "D:\GitDeps\gstreamer\1.0\msvc_x86_64",
            "C:\gstreamer\1.0\msvc_x86_64"
        )
    }

    foreach ($candidate in $candidates) {
        if (-not [string]::IsNullOrWhiteSpace($candidate) -and
                (Test-Path -LiteralPath (Join-Path $candidate "bin") -PathType Container) -and
                (Test-Path -LiteralPath (Join-Path $candidate "lib\gstreamer-1.0") -PathType Container)) {
            return (Resolve-Path -LiteralPath $candidate).ProviderPath
        }
    }
    return ""
}

function Test-CMakeCacheFlagEnabled {
    param(
        [string]$Root,
        [string]$Name
    )

    $cache = Join-Path $Root "CMakeCache.txt"
    if (-not (Test-Path -LiteralPath $cache -PathType Leaf)) {
        return $false
    }
    $escapedName = [regex]::Escape($Name)
    $match = Select-String -LiteralPath $cache -Pattern `
        ("^{0}:(BOOL|INTERNAL|STRING)=(ON|TRUE|1)$" -f $escapedName) |
        Select-Object -First 1
    return $null -ne $match
}

function Get-CMakeCacheFlagState {
    param(
        [string]$Root,
        [string]$Name
    )

    $cache = Join-Path $Root "CMakeCache.txt"
    if (-not (Test-Path -LiteralPath $cache -PathType Leaf)) {
        return $null
    }
    $escapedName = [regex]::Escape($Name)
    $match = Select-String -LiteralPath $cache -Pattern `
        ("^{0}:(BOOL|INTERNAL|STRING)=(ON|TRUE|1|OFF|FALSE|0)$" -f $escapedName) |
        Select-Object -First 1
    if ($null -eq $match) {
        return $null
    }
    $value = $match.Matches[0].Groups[2].Value
    return $value -in @("ON", "TRUE", "1")
}

function Get-CMakeCachePathValue {
    param(
        [string]$Root,
        [string]$Name
    )

    $cache = Join-Path $Root "CMakeCache.txt"
    if (-not (Test-Path -LiteralPath $cache -PathType Leaf)) {
        return ""
    }
    $escapedName = [regex]::Escape($Name)
    $match = Select-String -LiteralPath $cache -Pattern `
        ("^{0}:PATH=(.*)$" -f $escapedName) |
        Select-Object -First 1
    if ($null -eq $match) {
        return ""
    }
    return $match.Matches[0].Groups[1].Value.Trim()
}

function Test-PathWithinDirectory {
    param(
        [string]$Path,
        [string]$Directory
    )

    $resolvedPath = (Resolve-Path -LiteralPath $Path).ProviderPath
    $resolvedDirectory = (Resolve-Path -LiteralPath $Directory).ProviderPath.TrimEnd('\', '/')
    $prefix = $resolvedDirectory + [System.IO.Path]::DirectorySeparatorChar
    return $resolvedPath.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)
}

function Get-PeMachine {
    param([string]$Path)

    $stream = [System.IO.File]::OpenRead($Path)
    $reader = New-Object System.IO.BinaryReader($stream)
    try {
        if ($reader.ReadUInt16() -ne 0x5A4D) {
            return 0
        }
        $stream.Position = 0x3C
        $peOffset = $reader.ReadInt32()
        if ($peOffset -le 0 -or $peOffset -gt ($stream.Length - 6)) {
            return 0
        }
        $stream.Position = $peOffset
        if ($reader.ReadUInt32() -ne 0x00004550) {
            return 0
        }
        return $reader.ReadUInt16()
    } finally {
        $reader.Dispose()
        $stream.Dispose()
    }
}

function Assert-X64PeFile {
    param(
        [string]$Path,
        [string]$Description
    )

    $machine = Get-PeMachine -Path $Path
    if ($machine -ne 0x8664) {
        throw ("{0} is not an x64 PE file (machine=0x{1:X4}): {2}" -f `
            $Description, $machine, $Path)
    }
    return $machine
}

function Invoke-CapturedProcess {
    param(
        [string]$FilePath,
        [string[]]$Arguments
    )

    $startInfo = New-Object System.Diagnostics.ProcessStartInfo
    $startInfo.FileName = $FilePath
    $startInfo.Arguments = (@($Arguments | ForEach-Object {
        '"' + $_.Replace('"', '\"') + '"'
    }) -join ' ')
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $startInfo
    try {
        if (-not $process.Start()) {
            throw "Failed to start process: $FilePath"
        }
        $stdout = $process.StandardOutput.ReadToEnd()
        $stderr = $process.StandardError.ReadToEnd()
        $process.WaitForExit()
        return [pscustomobject]@{
            ExitCode = $process.ExitCode
            Output = @($stdout -split "`r?`n")
            ErrorOutput = $stderr.Trim()
        }
    } finally {
        $process.Dispose()
    }
}

function Get-UnifiedPresentationGStreamerPackagingProfile {
    return [ordered]@{
        requiredFactories = @(
            "appsrc",
            "queue",
            "capsfilter",
            "d3d11compositor",
            "d3d11videosink",
            "audiomixer",
            "audioconvert",
            "audioresample",
            "fakesink"
        )
        audioSinkAnyOf = @(
            "wasapi2sink",
            "wasapisink"
        )
    }
}

function Add-UnifiedPresentationGStreamerProfileEvidence {
    param(
        [System.Collections.IDictionary]$Manifest,
        [System.Collections.IDictionary]$Profile,
        [string]$ProbeName
    )

    $availableFactories = @($Manifest.features | ForEach-Object { $_.factory })
    foreach ($factory in $Profile.requiredFactories) {
        if ($availableFactories -notcontains $factory) {
            throw "$ProbeName GStreamer runtime is missing required UnifiedPresentation factory: $factory"
        }
    }

    $availableAudioSinks = @(
        $Profile.audioSinkAnyOf |
            Where-Object { $availableFactories -contains $_ }
    )
    if ($availableAudioSinks.Count -eq 0) {
        throw ("{0} GStreamer runtime must expose at least one UnifiedPresentation audio sink: {1}" -f `
            $ProbeName, ($Profile.audioSinkAnyOf -join ", "))
    }

    $Manifest["unifiedPresentation"] = [ordered]@{
        requiredFactories = @($Profile.requiredFactories)
        audioSinkAnyOf = @($Profile.audioSinkAnyOf)
        availableAudioSinks = $availableAudioSinks
        validated = $true
    }
}

function Get-GStreamerRuntimeProbe {
    param(
        [string]$Root,
        [string[]]$RequiredFeatures,
        [string[]]$OptionalFeatures = @(),
        [string[]]$HeadlessOptionalFeatures = @()
    )

    $Root = (Resolve-Path -LiteralPath $Root).ProviderPath
    $inspect = Join-Path $Root "bin\gst-inspect-1.0.exe"
    $scanner = Join-Path $Root "libexec\gstreamer-1.0\gst-plugin-scanner.exe"
    $pluginDirectory = Join-Path $Root "lib\gstreamer-1.0"
    if (-not (Test-Path -LiteralPath $inspect -PathType Leaf)) {
        throw "GStreamer runtime probe requires gst-inspect-1.0.exe: $inspect"
    }
    if (-not (Test-Path -LiteralPath $scanner -PathType Leaf)) {
        throw "GStreamer runtime probe requires gst-plugin-scanner.exe: $scanner"
    }
    if (-not (Test-Path -LiteralPath $pluginDirectory -PathType Container)) {
        throw "GStreamer runtime probe requires a plugin directory: $pluginDirectory"
    }
    Assert-X64PeFile -Path $inspect -Description "GStreamer inspector" | Out-Null
    $scannerMachine = Assert-X64PeFile `
        -Path $scanner `
        -Description "GStreamer plugin scanner"

    $environmentNames = @(
        "PATH",
        "GST_PLUGIN_PATH",
        "GST_PLUGIN_PATH_1_0",
        "GST_PLUGIN_SYSTEM_PATH",
        "GST_PLUGIN_SYSTEM_PATH_1_0",
        "GST_PLUGIN_SCANNER",
        "GST_PLUGIN_SCANNER_1_0",
        "GST_REGISTRY",
        "GST_REGISTRY_1_0"
    )
    $oldEnvironment = @{}
    foreach ($name in $environmentNames) {
        $oldEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, "Process")
    }
    $probeRegistry = Join-Path ([System.IO.Path]::GetTempPath()) `
        ("nearcast-gst-probe-{0}.bin" -f [guid]::NewGuid().ToString("N"))
    try {
        $isolatedPath = @(
            (Join-Path $Root "bin"),
            (Join-Path $env:SystemRoot "System32"),
            $env:SystemRoot
        ) -join ";"
        [Environment]::SetEnvironmentVariable("PATH", $isolatedPath, "Process")
        foreach ($name in @("GST_PLUGIN_PATH", "GST_PLUGIN_PATH_1_0",
                            "GST_PLUGIN_SYSTEM_PATH", "GST_PLUGIN_SYSTEM_PATH_1_0")) {
            [Environment]::SetEnvironmentVariable($name, $pluginDirectory, "Process")
        }
        foreach ($name in @("GST_PLUGIN_SCANNER", "GST_PLUGIN_SCANNER_1_0")) {
            [Environment]::SetEnvironmentVariable($name, $scanner, "Process")
        }
        foreach ($name in @("GST_REGISTRY", "GST_REGISTRY_1_0")) {
            [Environment]::SetEnvironmentVariable($name, $probeRegistry, "Process")
        }

        $versionProbe = Invoke-CapturedProcess `
            -FilePath $inspect `
            -Arguments @("--version")
        if ($versionProbe.ExitCode -ne 0) {
            throw "gst-inspect-1.0 --version failed with exit code $($versionProbe.ExitCode): $($versionProbe.ErrorOutput)"
        }
        $version = ""
        foreach ($line in $versionProbe.Output) {
            if ($line -match '^gst-inspect-1\.0 version\s+([0-9]+\.[0-9]+(?:\.[0-9]+)?)') {
                $version = $Matches[1]
                break
            }
        }
        if ([string]::IsNullOrWhiteSpace($version)) {
            throw "Could not parse the packaged GStreamer version."
        }
        if ([version]$version -lt [version]"1.22") {
            throw "GStreamer 1.22 or newer is required; packaged runtime is $version."
        }

        $featureRecords = @()
        $featureRequests = @()
        foreach ($feature in $RequiredFeatures) {
            $featureRequests += [pscustomobject]@{ name = $feature; required = $true }
        }
        foreach ($feature in $OptionalFeatures) {
            if ($RequiredFeatures -notcontains $feature) {
                $featureRequests += [pscustomobject]@{ name = $feature; required = $false }
            }
        }
        foreach ($request in $featureRequests) {
            $feature = $request.name
            $featureProbe = Invoke-CapturedProcess `
                -FilePath $inspect `
                -Arguments @($feature)
            $output = $featureProbe.Output
            $featureExitCode = $featureProbe.ExitCode
            $filename = ""
            $pluginVersion = ""
            foreach ($line in $output) {
                if ([string]::IsNullOrWhiteSpace($filename) -and
                        $line -match '^\s*Filename\s+(.+)$') {
                    $filename = $Matches[1].Trim()
                } elseif ([string]::IsNullOrWhiteSpace($pluginVersion) -and
                        $line -match '^\s*Version\s+(.+)$') {
                    $pluginVersion = $Matches[1].Trim()
                }
            }
            if ($featureExitCode -ne 0 -or [string]::IsNullOrWhiteSpace($filename)) {
                if ($HeadlessOptionalFeatures -contains $feature) {
                    Write-Warning "GStreamer hardware feature was not registered in this environment; it will be packaged by static plugin mapping: $feature"
                    continue
                }
                if ($request.required) {
                    throw "Required GStreamer feature probe failed: $feature"
                }
                continue
            }
            if (-not (Test-Path -LiteralPath $filename -PathType Leaf)) {
                throw "GStreamer feature '$feature' registered a missing plugin file: $filename"
            }
            if (-not (Test-PathWithinDirectory -Path $filename -Directory $pluginDirectory)) {
                throw "GStreamer feature '$feature' resolved outside the selected runtime: $filename"
            }
            $pluginMachine = Assert-X64PeFile `
                -Path $filename `
                -Description "GStreamer plugin for '$feature'"
            $featureRecords += [ordered]@{
                factory = $feature
                pluginFile = Split-Path -Leaf $filename
                pluginVersion = $pluginVersion
                pluginSha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $filename).Hash
                peMachine = ("0x{0:X4}" -f $pluginMachine)
            }
        }

        return [ordered]@{
            version = $version
            scanner = "libexec/gstreamer-1.0/gst-plugin-scanner.exe"
            scannerSha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $scanner).Hash
            scannerPeMachine = ("0x{0:X4}" -f $scannerMachine)
            requiredFeatures = $RequiredFeatures
            optionalFeatures = $OptionalFeatures
            headlessOptionalFeatures = $HeadlessOptionalFeatures
            features = $featureRecords
        }
    } finally {
        foreach ($name in $environmentNames) {
            [Environment]::SetEnvironmentVariable(
                $name,
                $oldEnvironment[$name],
                "Process")
        }
        if (Test-Path -LiteralPath $probeRegistry -PathType Leaf) {
            Remove-Item -LiteralPath $probeRegistry -Force
        }
    }
}

function Invoke-GStreamerRuntimeSmoke {
    param(
        [string]$Root,
        [string]$Executable
    )

    if (-not (Test-Path -LiteralPath $Executable -PathType Leaf)) {
        throw "GStreamer READY-to-NULL smoke executable was not built: $Executable"
    }

    $oldRoot = $env:NEARCAST_GSTREAMER_SMOKE_ROOT
    $process = $null
    try {
        $env:NEARCAST_GSTREAMER_SMOKE_ROOT = $Root
        $startInfo = New-Object System.Diagnostics.ProcessStartInfo
        $startInfo.FileName = $Executable
        $startInfo.UseShellExecute = $false
        $startInfo.CreateNoWindow = $true
        $process = New-Object System.Diagnostics.Process
        $process.StartInfo = $startInfo
        if (-not $process.Start()) {
            throw "Failed to start GStreamerRuntimeSmokeTest.exe."
        }
        if (-not $process.WaitForExit(15000)) {
            try { $process.Kill() } catch { }
            $process.WaitForExit()
            throw "Packaged GStreamer READY-to-NULL smoke timed out after 15 seconds."
        }
        $process.WaitForExit()
        $smokeExitCode = $process.ExitCode
        if ($smokeExitCode -ne 0) {
            throw "Packaged GStreamer READY-to-NULL smoke failed with exit code $smokeExitCode"
        }
    } finally {
        if ($null -ne $process) {
            $process.Dispose()
        }
        $env:NEARCAST_GSTREAMER_SMOKE_ROOT = $oldRoot
    }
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
    # Standard CMake output locations first. Recursing through MSVC object
    # paths can exceed Windows PowerShell 5's path limit on a long worktree.
    foreach ($candidate in @((Join-Path $BuildRoot "$Configuration/$FileName"),(Join-Path $BuildRoot $FileName))) {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { return Get-Item -LiteralPath $candidate }
    }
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

$repoRoot = if ($SourceRoot) { Resolve-FullPath $SourceRoot } else { Resolve-FullPath (Join-Path $PSScriptRoot "..") }
$BuildRoot = Resolve-FullPath $BuildRoot
$OutputRoot = Resolve-FullPath $OutputRoot
$AirPlayPrebuiltRoot = Resolve-FullPath $AirPlayPrebuiltRoot
$cmakeGStreamerRoot = Get-CMakeCachePathValue `
    -Root $BuildRoot `
    -Name "GSTREAMER_1_0_ROOT_MSVC_X86_64"
$hidGStreamerEffective = Get-CMakeCacheFlagState `
    -Root $BuildRoot `
    -Name "NEARCAST_HID_GSTREAMER_EFFECTIVE"
if ($null -ne $hidGStreamerEffective) {
    $hidGStreamerBuilt = [bool]$hidGStreamerEffective
} else {
    # Backward-compatible fallback for build trees configured before the
    # effective-result cache entry was added.
    $hidGStreamerBuilt = Test-CMakeCacheFlagEnabled `
        -Root $BuildRoot `
        -Name "NEARCAST_ENABLE_HID_GSTREAMER"
}
$airPlayEffective = Get-CMakeCacheFlagState `
    -Root $BuildRoot `
    -Name "NEARCAST_AIRPLAY_UXPLAY_EFFECTIVE"
if ($null -ne $airPlayEffective) {
    $airPlayBuilt = [bool]$airPlayEffective
} else {
    $airPlayBuilt = Test-CMakeCacheFlagEnabled `
        -Root $BuildRoot `
        -Name "NEARCAST_ENABLE_AIRPLAY_UXPLAY"
}
$hidGStreamerRuntimeRequired = [bool]($RequireHidGStreamerRuntime -or $hidGStreamerBuilt)
$requireAirPlayRuntimeEffective = [bool]($RequireAirPlayRuntime -or $airPlayBuilt)
$requireGStreamerRuntime =
    $requireAirPlayRuntimeEffective -or $hidGStreamerRuntimeRequired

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
$exeVersion = $exe.VersionInfo.ProductVersion
if ($exeVersion -notmatch '^\d+\.\d+\.\d+\.\d+$') { throw 'Executable must have a file-counted X.Y.Z.Build version' }
if ($ReleaseVersion -and $ReleaseVersion.TrimStart('v','V') -ne $exeVersion) { throw 'Requested package version differs from built executable' }
$version = $exeVersion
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
& (Join-Path $PSScriptRoot 'Update-NearCastLaunchAdapter.ps1') -Check
foreach ($launchFile in @('Run-NearCast.bat','Run-NearCast.ps1','nearcast-launch-contract.json','STARTUP_CONTRACT.md')) {
    Copy-Item -LiteralPath (Join-Path $repoRoot ('scripts/' + $launchFile)) -Destination (Join-Path $packageDir $launchFile) -Force
}
$launchRevision = Get-GitValue -RepoRoot $repoRoot -Arguments @("rev-parse", "HEAD")
& (Join-Path $PSScriptRoot 'Write-NearCastLaunchPackage.ps1') -PackageRoot $packageDir -Version $version -SourceRevision $launchRevision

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
if ($requireGStreamerRuntime) {
    $resolvedVcRuntimeInstaller = Resolve-FullPath $VcRuntimeInstaller
    if (-not (Test-Path -LiteralPath $resolvedVcRuntimeInstaller -PathType Leaf)) {
        throw "GStreamer packaging requires the x64 VC Runtime installer: $resolvedVcRuntimeInstaller"
    }

    $vcRuntimeVersionInfo = (Get-Item -LiteralPath $resolvedVcRuntimeInstaller).VersionInfo
    $vcRuntimeVersion = [version]$vcRuntimeVersionInfo.ProductVersion
    $minimumVcRuntimeVersion = [version]"14.44.35211.0"
    if ($vcRuntimeVersion -lt $minimumVcRuntimeVersion) {
        throw "VC Runtime installer $vcRuntimeVersion is older than required $minimumVcRuntimeVersion."
    }

    $actualVcRuntimeSha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $resolvedVcRuntimeInstaller).Hash
    if (-not [string]::Equals(
            $actualVcRuntimeSha256,
            $VcRuntimeSha256,
            [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "VC Runtime installer SHA256 mismatch. Expected $VcRuntimeSha256, got $actualVcRuntimeSha256."
    }

    $vcRuntimeSignature = Get-AuthenticodeSignature -LiteralPath $resolvedVcRuntimeInstaller
    if ($vcRuntimeSignature.Status -ne [System.Management.Automation.SignatureStatus]::Valid -or
            $null -eq $vcRuntimeSignature.SignerCertificate -or
            $vcRuntimeSignature.SignerCertificate.Subject -notmatch '(^|,\s*)CN=Microsoft Corporation(,|$)') {
        throw "VC Runtime installer is not validly signed by Microsoft: $resolvedVcRuntimeInstaller"
    }

    $vcRuntimeDestination = Join-Path $runtimeRoot "vcredist\VC_redist.x64.exe"
    Copy-FileIfExists -Source $resolvedVcRuntimeInstaller -Destination $vcRuntimeDestination
    [ordered]@{
        product = $vcRuntimeVersionInfo.ProductName
        version = $vcRuntimeVersion.ToString()
        minimumVersion = $minimumVcRuntimeVersion.ToString()
        sha256 = $actualVcRuntimeSha256
        signer = $vcRuntimeSignature.SignerCertificate.Subject
        sourceFile = "VC_redist.x64.exe"
    } | ConvertTo-Json -Depth 4 |
        Set-Content -LiteralPath (Join-Path $runtimeRoot "vcredist\manifest.json") -Encoding UTF8
}
$gstRoot = ""
if ($requireGStreamerRuntime) {
    $gstRoot = Get-GStreamerRoot `
        -ExplicitRoot $GStreamerRoot `
        -PrebuiltRoot $AirPlayPrebuiltRoot `
        -CMakeCacheRoot $cmakeGStreamerRoot `
        -IncludeDeveloperFallbacks
}
if ($requireGStreamerRuntime -and [string]::IsNullOrWhiteSpace($gstRoot)) {
    throw "GStreamer runtime packaging requires -GStreamerRoot, GSTREAMER_1_0_ROOT_MSVC_X86_64, or a valid AirPlay prebuilt GStreamer root."
}

$requiredGStreamerFeatures = @("fakesrc", "fakesink")
$optionalGStreamerFeatures = @()
$unifiedPresentationGStreamerProfile = Get-UnifiedPresentationGStreamerPackagingProfile
if ($requireGStreamerRuntime) {
    $requiredGStreamerFeatures += $unifiedPresentationGStreamerProfile.requiredFactories
    $optionalGStreamerFeatures += $unifiedPresentationGStreamerProfile.audioSinkAnyOf
}
$hidAudioDecoderCandidates = @("fdkaacdec", "faad", "avdec_aac")
if ($hidGStreamerRuntimeRequired) {
    $requiredGStreamerFeatures += @(
        "appsrc",
        "queue",
        "capsfilter",
        "h264parse",
        "d3d11h264dec",
        "h265parse",
        "d3d11videosink",
        "d3d11convert",
        "aacparse",
        "audioconvert",
        "audioresample",
        "volume",
        "wasapisink"
    )
    # The HID backend validates actual AAC-ELD sink caps at startup and selects
    # the first compatible decoder.  Package every registered candidate and
    # require at least one instead of hard-coding avdec_aac.
    $optionalGStreamerFeatures += $hidAudioDecoderCandidates + "d3d11h265dec"
}
if ($requireAirPlayRuntimeEffective) {
    $requiredGStreamerFeatures += @(
        "appsrc",
        "queue",
        "capsfilter",
        "playbin",
        "h264parse",
        "d3d11h264dec",
        "d3d11videosink",
        "d3d11convert",
        "videoconvert",
        "videorate",
        "aacparse",
        "avdec_aac",
        "audioconvert",
        "audioresample",
        "volume",
        "level",
        "autoaudiosink",
        "wasapisink"
    )
    $optionalGStreamerFeatures += @(
        "identity",
        "videoscale",
        "avdec_alac",
        "wasapi2sink",
        "directsoundsink"
    )
}
$requiredGStreamerFeatures = @($requiredGStreamerFeatures + $script:UnifiedWebCastFactories | Sort-Object -Unique)
if ($requireGStreamerRuntime) { Assert-UnifiedAudioDependency -GStreamerRoot $gstRoot }
$optionalGStreamerFeatures = @(
    $optionalGStreamerFeatures |
        Where-Object { $requiredGStreamerFeatures -notcontains $_ } |
        Sort-Object -Unique
)
$headlessOptionalGStreamerFeatures = @(
    "d3d11h264dec",
    "d3d11h265dec",
    "d3d11videosink",
    "d3d11convert"
)
$staticRequiredGStreamerPlugins = @()
if (@($requiredGStreamerFeatures | Where-Object {
            $headlessOptionalGStreamerFeatures -contains $_
        }).Count -gt 0) {
    # The D3D11 factories share one plugin. A headless CI runner may not
    # register the factories, but the plugin must still be present for the
    # real GPU probe and HID/MF fallback decision on the target machine.
    $staticRequiredGStreamerPlugins += "gstd3d11.dll"
}

$sourceGStreamerManifest = $null
if ($requireGStreamerRuntime) {
    $sourceGStreamerManifest = Get-GStreamerRuntimeProbe `
        -Root $gstRoot `
        -RequiredFeatures $requiredGStreamerFeatures `
        -OptionalFeatures $optionalGStreamerFeatures `
        -HeadlessOptionalFeatures $headlessOptionalGStreamerFeatures
    Add-UnifiedPresentationGStreamerProfileEvidence `
        -Manifest $sourceGStreamerManifest `
        -Profile $unifiedPresentationGStreamerProfile `
        -ProbeName "Source"
    if ($hidGStreamerRuntimeRequired) {
        $availableHidDecoders = @(
            $sourceGStreamerManifest.features |
                Where-Object { $hidAudioDecoderCandidates -contains $_.factory } |
                ForEach-Object { $_.factory }
        )
        if ($availableHidDecoders.Count -eq 0) {
            throw ("HID GStreamer packaging requires at least one registered AAC decoder: {0}" -f `
                ($hidAudioDecoderCandidates -join ", "))
        }
        $sourceGStreamerManifest["hidAudioDecoderCandidates"] = $availableHidDecoders
    }
}
$sourceCommit = (& git -C $repoRoot rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0) { throw 'Cannot identify package source' }
$sourceDirty = @(& git -C $repoRoot status --porcelain --untracked-files=no).Count -ne 0
if ($env:GITHUB_ACTIONS -eq 'true') {
    $counter = Get-Content (Join-Path $repoRoot 'build-version.json') -Raw | ConvertFrom-Json
    if ("$($counter.logicalVersion).$($counter.build)" -ne $exeVersion) { throw 'Reserved build counter differs from executable' }
    # CI allocates only this metadata file; all product/dependency sources must
    # still match the exact validated commit, including recursive submodules.
    $sourceDirty = @(& git -C $repoRoot status --porcelain --untracked-files=no -- . ':(exclude)build-version.json').Count -ne 0
}
if ($env:GITHUB_ACTIONS -eq 'true' -and $sourceDirty) {
    & git -C $repoRoot status --short --untracked-files=no
    & git -C $repoRoot diff --stat
    throw 'CI release/build packaging refuses modified source'
}
$protocolManifest = Get-Content (Join-Path $repoRoot 'third_party/axent/third_party/axtp-cpp-runtime/generated/axtp_generated_manifest.json') -Raw | ConvertFrom-Json
if ($DevelopmentSnapshot) {
    if (!$env:NEARCAST_DEVELOPMENT_SOURCE_COMMIT -or $sourceCommit -ne $env:NEARCAST_DEVELOPMENT_SOURCE_COMMIT -or $sourceDirty) { throw 'Development package requires exact clean validated source' }
    & (Join-Path $PSScriptRoot 'Set-DevelopmentBuildInputs.ps1') -SourceRoot $repoRoot
} elseif ($protocolManifest.axtpSpec.sourceMode -ne 'release' -or !$protocolManifest.axtpSpec.published) { throw 'Package requires a released AXTP spec binding' }
$provenance = [ordered]@{
    sourceCommit = $sourceCommit
    sourceDirty = $sourceDirty
    protocol = $protocolManifest.axtpSpec
    dependencies = Get-Content (Join-Path $repoRoot 'resources/dependencies/windows-unified.lock.json') -Raw | ConvertFrom-Json
    releaseChannel = $(if ($DevelopmentSnapshot) { 'development-prerelease' } else { 'release' })
    toolingCommit = $(if ($DevelopmentSnapshot) { $env:NEARCAST_RELEASE_TOOLING_COMMIT } else { $sourceCommit })
    protocolReleaseValidation = $(if ($DevelopmentSnapshot) { 'unpublished local development snapshot: all manifest file hashes and generated identity verified' } else { 'release spec identity from runtime generated manifest; source verification performed separately' })
}
$provenance | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $packageDir 'build-provenance.json') -Encoding UTF8

if ($requireGStreamerRuntime) {
    $packageGStreamerRoot = Join-Path $runtimeRoot "gstreamer"
    Copy-DirectoryIfExists -Source (Join-Path $gstRoot "bin") -Destination (Join-Path $packageGStreamerRoot "bin")
    if ($requireGStreamerRuntime -and -not $IncludeAllGStreamerPlugins) {
        $packagePluginDirectory = Join-Path $packageGStreamerRoot "lib\gstreamer-1.0"
        New-Item -ItemType Directory -Force -Path $packagePluginDirectory | Out-Null
        $sourcePluginDirectory = Join-Path $gstRoot "lib\gstreamer-1.0"
        $pluginNames = @(
            @($sourceGStreamerManifest.features | ForEach-Object { $_.pluginFile }) +
            $staticRequiredGStreamerPlugins |
                Sort-Object -Unique
        )
        foreach ($pluginName in $pluginNames) {
            $sourcePlugin = Join-Path $sourcePluginDirectory $pluginName
            if (-not (Test-Path -LiteralPath $sourcePlugin -PathType Leaf)) {
                throw "GStreamer feature probe resolved a plugin that cannot be packaged: $sourcePlugin"
            }
            if ($staticRequiredGStreamerPlugins -contains $pluginName) {
                Assert-X64PeFile -Path $sourcePlugin `
                    -Description "Static GStreamer hardware plugin '$pluginName'" | Out-Null
            }
            Copy-Item -LiteralPath $sourcePlugin -Destination $packagePluginDirectory -Force
        }
    } else {
        Copy-DirectoryIfExists -Source (Join-Path $gstRoot "lib\gstreamer-1.0") -Destination (Join-Path $packageGStreamerRoot "lib\gstreamer-1.0")
    }
    Copy-DirectoryIfExists -Source (Join-Path $gstRoot "libexec\gstreamer-1.0") -Destination (Join-Path $runtimeRoot "gstreamer\libexec\gstreamer-1.0")
    Copy-GStreamerRuntimeShare -GStreamerRoot $gstRoot -DestinationRoot (Join-Path $runtimeRoot "gstreamer") -IncludeNotices:$IncludeNotices -IncludeDevelopmentFiles:$IncludeGStreamerDevelopmentFiles
}

$vcpkgBin = Join-Path $AirPlayPrebuiltRoot "vcpkg\installed\x64-windows\bin"
$dnssdBin = Join-Path $AirPlayPrebuiltRoot "dnssd\Bin"
$bonjourRoot = Join-Path $AirPlayPrebuiltRoot "bonjour"
$bonjour64Installer = Join-Path $bonjourRoot "Bonjour64.msi"
$bonjourInstaller = Join-Path $bonjourRoot "Bonjour.msi"
if ($requireGStreamerRuntime) {
    foreach ($requiredRuntimeDir in @(
        (Join-Path $runtimeRoot "gstreamer\bin"),
        (Join-Path $runtimeRoot "gstreamer\lib\gstreamer-1.0"),
        (Join-Path $runtimeRoot "gstreamer\libexec\gstreamer-1.0")
    )) {
        if (-not (Test-Path -LiteralPath $requiredRuntimeDir -PathType Container)) {
            throw "GStreamer runtime packaging failed to create required directory: $requiredRuntimeDir"
        }
    }
    $packagedGStreamerRoot = Join-Path $runtimeRoot "gstreamer"
    Assert-UnifiedAudioDependency -GStreamerRoot $packagedGStreamerRoot
    $gstreamerManifest = Get-GStreamerRuntimeProbe `
        -Root $packagedGStreamerRoot `
        -RequiredFeatures $requiredGStreamerFeatures `
        -OptionalFeatures $optionalGStreamerFeatures `
        -HeadlessOptionalFeatures $headlessOptionalGStreamerFeatures
    Add-UnifiedPresentationGStreamerProfileEvidence `
        -Manifest $gstreamerManifest `
        -Profile $unifiedPresentationGStreamerProfile `
        -ProbeName "Packaged"
    if ($hidGStreamerRuntimeRequired) {
        $packagedHidDecoders = @(
            $gstreamerManifest.features |
                Where-Object { $hidAudioDecoderCandidates -contains $_.factory } |
                ForEach-Object { $_.factory }
        )
        if ($packagedHidDecoders.Count -eq 0) {
            throw "Packaged GStreamer runtime lost every HID AAC decoder candidate."
        }
        $gstreamerManifest["hidAudioDecoderCandidates"] = $packagedHidDecoders
    }
    $pluginSelection = if ($IncludeAllGStreamerPlugins) { "all" } else { "feature-derived" }
    $gstreamerManifest["pluginSelection"] = $pluginSelection
    $gstreamerManifest["hidGStreamerBuilt"] = $hidGStreamerBuilt
    $gstreamerManifest["airPlayBuilt"] = $airPlayBuilt
    $gstreamerManifest["requiredByHid"] = $hidGStreamerRuntimeRequired
    $gstreamerManifest["requiredByAirPlay"] = $requireAirPlayRuntimeEffective
    $smokeExecutable = Find-BuildOutputFile `
        -BuildRoot $BuildRoot `
        -Configuration $Configuration `
        -FileName "GStreamerRuntimeSmokeTest.exe"
    if (-not $smokeExecutable) {
        throw "GStreamerRuntimeSmokeTest.exe was not found under $BuildRoot. Build ALL_BUILD before packaging."
    }
    Invoke-GStreamerRuntimeSmoke `
        -Root $packagedGStreamerRoot `
        -Executable $smokeExecutable.FullName
    $gstreamerManifest["readyToNullSmoke"] = "passed"
    $gstreamerManifest | ConvertTo-Json -Depth 8 |
        Set-Content -LiteralPath (Join-Path $packagedGStreamerRoot "manifest.json") -Encoding UTF8
}

if ($requireAirPlayRuntimeEffective) {
    if (-not (Test-Path -LiteralPath $vcpkgBin -PathType Container)) {
        throw "AirPlay runtime packaging requires vcpkg runtime bin: $vcpkgBin"
    }
    if (-not (Test-Path -LiteralPath $dnssdBin -PathType Container)) {
        throw "AirPlay runtime packaging requires DNSSD runtime bin: $dnssdBin"
    }
    if (-not (Test-Path -LiteralPath $bonjour64Installer -PathType Leaf)) {
        throw "AirPlay runtime packaging requires the Bonjour x64 installer: $bonjour64Installer"
    }
    $windowsInstaller = New-Object -ComObject WindowsInstaller.Installer
    $bonjourDatabase = $windowsInstaller.OpenDatabase($bonjour64Installer, 0)
    $bonjourVersionView = $bonjourDatabase.OpenView("SELECT ``Value`` FROM ``Property`` WHERE ``Property``='ProductVersion'")
    try {
        $bonjourVersionView.Execute()
        $bonjourVersionRecord = $bonjourVersionView.Fetch()
        if ($null -eq $bonjourVersionRecord) {
            throw "Bonjour x64 installer does not declare ProductVersion: $bonjour64Installer"
        }
        $bonjourVersion = [version]$bonjourVersionRecord.StringData(1)
    } finally {
        $bonjourVersionView.Close()
    }
    if ($bonjourVersion -lt [version]'3.0.0.0') {
        throw "Bonjour x64 installer $bonjourVersion is older than required 3.0.0.0."
    }
    if (-not (Test-Path -LiteralPath $bonjourInstaller -PathType Leaf)) {
        Write-Warning "Bonjour.msi was not found under $bonjourRoot. NearCast x64 uses Bonjour64.msi; the x86 MSI is retained only for dependency-archive compatibility."
    }
}
if ($requireAirPlayRuntimeEffective) {
    Copy-DirectoryIfExists -Source $vcpkgBin -Destination (Join-Path $runtimeRoot "vcpkg\bin")
    Copy-DirectoryIfExists -Source $dnssdBin -Destination (Join-Path $runtimeRoot "dnssd\Bin")
    Copy-FileIfExists -Source $bonjour64Installer -Destination (Join-Path $runtimeRoot "bonjour\Bonjour64.msi")
    Copy-FileIfExists -Source $bonjourInstaller -Destination (Join-Path $runtimeRoot "bonjour\Bonjour.msi")
    Copy-FileIfExists -Source (Join-Path $AirPlayPrebuiltRoot "webview2\runtimes\win-x64\native\WebView2Loader.dll") -Destination (Join-Path $runtimeRoot "webview2\WebView2Loader.dll")
    Copy-DirectoryIfExists -Source (Join-Path $AirPlayPrebuiltRoot "sources") -Destination (Join-Path $runtimeRoot "dependency-sources")
    Copy-FileIfExists -Source (Join-Path $AirPlayPrebuiltRoot "manifest.json") -Destination (Join-Path $runtimeRoot "airplay-deps-manifest.json")
}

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

GStreamer prerequisite note:
  runtime\vcredist contains the Microsoft Visual C++ 2015-2022 x64 installer.
  NearCast runs it only when the installed runtime is older than 14.44.35211.0.
  A failed D3D11 startup probe refreshes only the NearCast-owned GStreamer
  registry under the current user's LocalAppData directory.

Matching Run-NearCast.bat, PowerShell runner and startup contract are installed
with the receiver. Install, stop and ControlPlane WebSocket debugger tools are distributed
separately in NearCast-<version>-script-tools.zip. Extract that zip to a normal
working directory outside C:\Program Files\NearCast.

Bonjour/DNS-SD note:
  This package includes dnssd.dll when the AirPlay dependency bundle provides it.
  NearCast requires Bonjour 3.0.0.0 or newer for AirPlay. It reuses and starts a
  compatible local service. If the service is missing or too old, the installer
  prerequisite and nearcast.exe can repair it silently with
  runtime\bonjour\Bonjour64.msi. The x64 product never executes Bonjour.msi.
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
