[CmdletBinding()]
param(
    [string]$GStreamerRoot = "",
    [string]$PatchedAudioLibrary = "",
    [string]$GStreamerBaseSourceArchive = "",
    [string]$VcpkgRoot = "",
    [string]$VcpkgTriplet = "x64-windows",
    [string]$DnssdRoot = "",
    [string]$BonjourRoot = "",
    [string]$BonjourInstaller = "",
    [string]$BonjourSetupExe = "",
    [string]$WebView2Root = "",
    [string]$OutputPath = "",
    [string]$PackageName = "nearcast-airplay-deps-windows-x64",
    [switch]$IncludeAllGStreamerPlugins,
    [switch]$MinimalGStreamerPlugins
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "Unified-DependencyPolicy.ps1")

function Resolve-FullPath {
    param([string]$PathValue)
    return [System.IO.Path]::GetFullPath($PathValue)
}

function Get-FirstExistingDirectory {
    param([string[]]$Candidates)
    foreach ($candidate in $Candidates) {
        if (-not [string]::IsNullOrWhiteSpace($candidate) -and (Test-Path -LiteralPath $candidate -PathType Container)) {
            return (Resolve-Path -LiteralPath $candidate).ProviderPath
        }
    }
    return ""
}

function Copy-DirectoryIfExists {
    param(
        [string]$Source,
        [string]$Destination
    )
    if (Test-Path -LiteralPath $Source -PathType Container) {
        New-Item -ItemType Directory -Force -Path $Destination | Out-Null
        $sourcePath = (Resolve-Path -LiteralPath $Source).ProviderPath
        $destinationPath = (Resolve-Path -LiteralPath $Destination).ProviderPath
        & robocopy $sourcePath $destinationPath /E /NFL /NDL /NJH /NJS /NP /R:1 /W:1 | Out-Null
        $robocopyExitCode = $LASTEXITCODE
        if ($robocopyExitCode -ge 8) {
            throw "Robocopy failed copying $sourcePath to $destinationPath with exit code $robocopyExitCode"
        }
    }
}

function Copy-FileIfExists {
    param(
        [string]$Source,
        [string]$DestinationDirectory
    )
    if (Test-Path -LiteralPath $Source -PathType Leaf) {
        New-Item -ItemType Directory -Force -Path $DestinationDirectory | Out-Null
        Copy-Item -LiteralPath $Source -Destination $DestinationDirectory -Force
    }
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

function Get-BonjourInstallerFiles {
    param(
        [string]$Root,
        [string]$ExplicitInstaller = ""
    )

    $files = New-Object System.Collections.Generic.List[string]
    $candidates = @($ExplicitInstaller)
    if ($Root) {
        $candidates += @(
            (Join-Path $Root "Bonjour64.msi"),
            (Join-Path $Root "Bonjour.msi")
        )
    }

    foreach ($candidate in $candidates) {
        if (-not [string]::IsNullOrWhiteSpace($candidate) -and (Test-Path -LiteralPath $candidate -PathType Leaf)) {
            $resolved = (Resolve-Path -LiteralPath $candidate).ProviderPath
            if (-not $files.Contains($resolved)) {
                $files.Add($resolved)
            }
        }
    }

    if ($files.Count -eq 0 -and $Root -and (Test-Path -LiteralPath $Root -PathType Container)) {
        Get-ChildItem -LiteralPath $Root -Filter "Bonjour*.msi" -File -ErrorAction SilentlyContinue |
            Sort-Object Name |
            ForEach-Object {
                if (-not $files.Contains($_.FullName)) {
                    $files.Add($_.FullName)
                }
            }
    }

    return $files.ToArray()
}

function Expand-BonjourSetupExe {
    param(
        [string]$SetupExe,
        [string]$Destination
    )

    if ([string]::IsNullOrWhiteSpace($SetupExe) -or -not (Test-Path -LiteralPath $SetupExe -PathType Leaf)) {
        return ""
    }

    New-Item -ItemType Directory -Force -Path $Destination | Out-Null
    & tar -xf $SetupExe -C $Destination
    if ($LASTEXITCODE -ne 0) {
        throw "Failed to extract Bonjour setup executable with tar: $SetupExe"
    }
    return $Destination
}

function Get-GStreamerPluginFiles {
    param(
        [string]$Root,
        [string[]]$Features,
        [switch]$AllowMissing
    )

    $Root = (Resolve-Path -LiteralPath $Root).ProviderPath
    $inspect = Join-Path $Root "bin\gst-inspect-1.0.exe"
    $pluginDirectory = Join-Path $Root "lib\gstreamer-1.0"
    if (-not (Test-Path -LiteralPath $inspect -PathType Leaf)) {
        throw "gst-inspect-1.0.exe was not found under the selected GStreamer root: $Root"
    }
    Assert-X64PeFile -Path $inspect -Description "GStreamer inspector"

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
        ("nearcast-airplay-gst-probe-{0}.bin" -f [guid]::NewGuid().ToString("N"))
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
        $scanner = Join-Path $Root "libexec\gstreamer-1.0\gst-plugin-scanner.exe"
        if (-not (Test-Path -LiteralPath $scanner -PathType Leaf)) {
            throw "GStreamer plugin scanner was not found: $scanner"
        }
        Assert-X64PeFile -Path $scanner -Description "GStreamer plugin scanner"
        foreach ($name in @("GST_PLUGIN_SCANNER", "GST_PLUGIN_SCANNER_1_0")) {
            [Environment]::SetEnvironmentVariable($name, $scanner, "Process")
        }
        foreach ($name in @("GST_REGISTRY", "GST_REGISTRY_1_0")) {
            [Environment]::SetEnvironmentVariable($name, $probeRegistry, "Process")
        }

        $files = New-Object System.Collections.Generic.List[string]
        foreach ($feature in $Features) {
            $probe = Invoke-CapturedProcess -FilePath $inspect -Arguments @($feature)
            $output = $probe.Output
            $inspectExitCode = $probe.ExitCode
            $filenameLine = $output | Where-Object { $_ -match '^\s*Filename\s+(.+)$' } | Select-Object -First 1
            if ($inspectExitCode -eq 0 -and $filenameLine -and
                    $filenameLine -match '^\s*Filename\s+(.+)$') {
                $file = $Matches[1].Trim()
                if (-not (Test-Path -LiteralPath $file -PathType Leaf)) {
                    throw "GStreamer feature '$feature' registered a missing plugin file: $file"
                }
                if (-not (Test-PathWithinDirectory -Path $file -Directory $pluginDirectory)) {
                    throw "GStreamer feature '$feature' resolved outside the selected runtime: $file"
                }
                Assert-X64PeFile -Path $file -Description "GStreamer plugin for '$feature'"
                if (-not $files.Contains($file)) {
                    $files.Add($file)
                }
            } else {
                if ($AllowMissing) {
                    Write-Warning "Optional GStreamer feature was not found by gst-inspect: $feature"
                } else {
                    throw "Required GStreamer feature was not found by gst-inspect: $feature"
                }
            }
        }
        return $files.ToArray()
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

function Get-GStreamerVersion {
    param([string]$Root)

    $inspect = Join-Path $Root "bin\gst-inspect-1.0.exe"
    Assert-X64PeFile -Path $inspect -Description "GStreamer inspector"
    $oldPath = $env:PATH
    try {
        $env:PATH = @(
            (Join-Path $Root "bin"),
            (Join-Path $env:SystemRoot "System32"),
            $env:SystemRoot
        ) -join ";"
        $probe = Invoke-CapturedProcess -FilePath $inspect -Arguments @("--version")
        if ($probe.ExitCode -ne 0) {
            throw "gst-inspect-1.0 --version failed with exit code $($probe.ExitCode): $($probe.ErrorOutput)"
        }
        foreach ($line in $probe.Output) {
            if ($line -match '^gst-inspect-1\.0 version\s+([0-9]+\.[0-9]+(?:\.[0-9]+)?)') {
                return $Matches[1]
            }
        }
        throw "Could not parse the GStreamer version from gst-inspect-1.0 --version."
    } finally {
        $env:PATH = $oldPath
    }
}

$repoRoot = Resolve-FullPath (Join-Path $PSScriptRoot "..")
if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    $OutputPath = Join-Path $repoRoot ("dist\{0}.zip" -f $PackageName)
}
$OutputPath = Resolve-FullPath $OutputPath
$outputRoot = Split-Path -Parent $OutputPath
$copyAllGStreamerPlugins = $IncludeAllGStreamerPlugins -and -not $MinimalGStreamerPlugins

$gstreamer = Get-FirstExistingDirectory -Candidates @(
    $GStreamerRoot,
    $env:GSTREAMER_1_0_ROOT_MSVC_X86_64,
    "D:\GitDeps\gstreamer\1.0\msvc_x86_64",
    "C:\gstreamer\1.0\msvc_x86_64"
)
if ([string]::IsNullOrWhiteSpace($gstreamer) -or -not (Test-Path -LiteralPath (Join-Path $gstreamer "lib\pkgconfig\gstreamer-1.0.pc") -PathType Leaf)) {
    throw "GStreamer MSVC x64 SDK root was not found or is missing lib\pkgconfig\gstreamer-1.0.pc."
}
$gstreamerScanner = Join-Path $gstreamer "libexec\gstreamer-1.0\gst-plugin-scanner.exe"
if (-not (Test-Path -LiteralPath $gstreamerScanner -PathType Leaf)) {
    throw "GStreamer plugin scanner was not found: $gstreamerScanner"
}
$gstreamerVersion = Get-GStreamerVersion -Root $gstreamer
if ([version]$gstreamerVersion -lt [version]"1.22") {
    throw "GStreamer 1.22 or newer is required; found $gstreamerVersion."
}

$requiredGStreamerFeatures = @(
    "appsrc",
    "queue",
    "capsfilter",
    "playbin",
    "h264parse",
    "h265parse",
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
    "wasapisink",
    "fakesrc",
    "fakesink"
)
$requiredGStreamerFeatures = @($requiredGStreamerFeatures + $script:UnifiedWebCastFactories | Sort-Object -Unique)
$optionalGStreamerFeatures = @(
    "d3d11h265dec",
    "identity",
    "videoscale",
    "avdec_alac",
    "wasapi2sink",
    "directsoundsink"
)
$requiredPluginFiles = @(Get-GStreamerPluginFiles `
    -Root $gstreamer `
    -Features $requiredGStreamerFeatures)
$optionalPluginFiles = @(Get-GStreamerPluginFiles `
    -Root $gstreamer `
    -Features $optionalGStreamerFeatures `
    -AllowMissing)
$resolvedPluginFiles = @($requiredPluginFiles + $optionalPluginFiles | Sort-Object -Unique)

$vcpkg = Get-FirstExistingDirectory -Candidates @(
    $VcpkgRoot,
    $env:NEARCAST_VCPKG_ROOT,
    $env:VCPKG_ROOT,
    "D:\GitRepos\vcpkg",
    "C:\vcpkg",
    "D:\vcpkg"
)
$vcpkgInstalled = if ($vcpkg) { Join-Path $vcpkg ("installed\{0}" -f $VcpkgTriplet) } else { "" }
if ([string]::IsNullOrWhiteSpace($vcpkgInstalled) -or -not (Test-Path -LiteralPath $vcpkgInstalled -PathType Container)) {
    throw "vcpkg installed triplet was not found: $vcpkgInstalled"
}

$dnssd = Get-FirstExistingDirectory -Candidates @(
    $DnssdRoot,
    $env:DNSSD_ROOT_DIR,
    "D:\GitDeps\dnssd",
    "C:\Program Files\Bonjour SDK"
)
if ([string]::IsNullOrWhiteSpace($dnssd) -or -not (Test-Path -LiteralPath (Join-Path $dnssd "Include\dns_sd.h") -PathType Leaf)) {
    throw "DNSSD/Bonjour SDK root was not found or is missing Include\dns_sd.h."
}

$bonjourRoot = Get-FirstExistingDirectory -Candidates @(
    $BonjourRoot,
    $env:NEARCAST_BONJOUR_ROOT,
    "D:\GitDeps\bonjour",
    "D:\GitDeps\dnssd",
    "C:\Program Files\Bonjour"
)
$bonjourExtractRoot = ""
$bonjourInstallerFiles = Get-BonjourInstallerFiles -Root $bonjourRoot -ExplicitInstaller $BonjourInstaller
$setupCandidates = @(
    $BonjourSetupExe,
    $env:NEARCAST_BONJOUR_SETUP_EXE,
    (Join-Path $PSScriptRoot "..\third_party\prebuilt\airplay\bonjour\bonjoursdksetup.exe"),
    "D:\GitDeps\BonjourPSSetup.exe",
    "D:\GitDeps\bonjour\BonjourPSSetup.exe",
    "D:\GitDeps\dnssd\BonjourPSSetup.exe"
)
$bonjourSetupSource = @($setupCandidates | Where-Object {
    -not [string]::IsNullOrWhiteSpace($_) -and (Test-Path -LiteralPath $_ -PathType Leaf)
} | ForEach-Object { (Resolve-Path -LiteralPath $_).ProviderPath } | Select-Object -First 1)
if ($bonjourInstallerFiles.Count -eq 0) {
    if ($bonjourSetupSource.Count -gt 0) {
        $bonjourExtractRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-bonjour-setup-{0}" -f [guid]::NewGuid().ToString("N"))
        Expand-BonjourSetupExe -SetupExe $bonjourSetupSource[0] -Destination $bonjourExtractRoot | Out-Null
        $bonjourInstallerFiles = Get-BonjourInstallerFiles -Root $bonjourExtractRoot
    }
}
if ($bonjourInstallerFiles.Count -eq 0) {
    Write-Warning "Bonjour installer was not found. Pass -BonjourInstaller, -BonjourRoot, or -BonjourSetupExe to make clean Windows machines auto-install Bonjour for AirPlay discovery."
} elseif ($bonjourInstallerFiles.Count -eq 1) {
    Write-Warning "Only one Bonjour MSI was found. Include both Bonjour64.msi and Bonjour.msi when possible so the dependency package supports both Windows architectures."
}
$bonjour64Installer = @($bonjourInstallerFiles | Where-Object { (Split-Path -Leaf $_) -eq 'Bonjour64.msi' } | Select-Object -First 1)
if ($bonjour64Installer.Count -eq 0) {
    throw "Bonjour64.msi is required for the NearCast x64 AirPlay dependency package."
}
$windowsInstaller = New-Object -ComObject WindowsInstaller.Installer
$bonjourDatabase = $windowsInstaller.OpenDatabase($bonjour64Installer[0], 0)
$bonjourVersionView = $bonjourDatabase.OpenView("SELECT ``Value`` FROM ``Property`` WHERE ``Property``='ProductVersion'")
try {
    $bonjourVersionView.Execute()
    $bonjourVersionRecord = $bonjourVersionView.Fetch()
    if ($null -eq $bonjourVersionRecord) {
        throw "Bonjour64.msi does not declare ProductVersion: $($bonjour64Installer[0])"
    }
    $bonjourVersion = [version]$bonjourVersionRecord.StringData(1)
} finally {
    $bonjourVersionView.Close()
}
if ($bonjourVersion -lt [version]'3.0.0.0') {
    throw "Bonjour64.msi $bonjourVersion is older than required 3.0.0.0."
}

$webview2Candidates = @($WebView2Root)
if ($env:USERPROFILE) {
    $webview2Candidates += @(Get-ChildItem -Path (Join-Path $env:USERPROFILE ".nuget\packages\microsoft.web.webview2") -Directory -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending |
        ForEach-Object { $_.FullName })
}
$webview2 = Get-FirstExistingDirectory -Candidates $webview2Candidates
$webview2Include = if ($webview2) { Join-Path $webview2 "build\native\include" } else { "" }
if (-not (Test-Path -LiteralPath (Join-Path $webview2Include "WebView2.h") -PathType Leaf)) {
    if (Test-Path -LiteralPath (Join-Path $webview2 "WebView2.h") -PathType Leaf) {
        $webview2Include = $webview2
    } else {
        throw "WebView2 SDK header was not found. Pass -WebView2Root or install Microsoft.Web.WebView2 NuGet."
    }
}

New-Item -ItemType Directory -Force -Path $outputRoot | Out-Null
$workRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-airplay-package-{0}" -f [guid]::NewGuid().ToString("N"))
$payloadRoot = Join-Path $workRoot $PackageName
New-Item -ItemType Directory -Force -Path $payloadRoot | Out-Null

try {
    $gstOut = Join-Path $payloadRoot "gstreamer\1.0\msvc_x86_64"
    New-Item -ItemType Directory -Force -Path $gstOut | Out-Null
    Copy-DirectoryIfExists -Source (Join-Path $gstreamer "include") -Destination (Join-Path $gstOut "include")
    Copy-DirectoryIfExists -Source (Join-Path $gstreamer "lib\pkgconfig") -Destination (Join-Path $gstOut "lib\pkgconfig")
    Copy-DirectoryIfExists -Source (Join-Path $gstreamer "lib\glib-2.0") -Destination (Join-Path $gstOut "lib\glib-2.0")
    New-Item -ItemType Directory -Force -Path (Join-Path $gstOut "lib") | Out-Null
    Get-ChildItem -LiteralPath (Join-Path $gstreamer "lib") -Filter "*.lib" -File -ErrorAction SilentlyContinue |
        ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $gstOut "lib") -Force }

    Copy-DirectoryIfExists -Source (Join-Path $gstreamer "bin") -Destination (Join-Path $gstOut "bin")
    Copy-DirectoryIfExists -Source (Join-Path $gstreamer "libexec\gstreamer-1.0") -Destination (Join-Path $gstOut "libexec\gstreamer-1.0")
    Copy-DirectoryIfExists -Source (Join-Path $gstreamer "share") -Destination (Join-Path $gstOut "share")

    $pluginOut = Join-Path $gstOut "lib\gstreamer-1.0"
    New-Item -ItemType Directory -Force -Path $pluginOut | Out-Null
    $pluginSource = Join-Path $gstreamer "lib\gstreamer-1.0"
    if ($copyAllGStreamerPlugins) {
        Copy-DirectoryIfExists -Source $pluginSource -Destination $pluginOut
    } else {
        foreach ($plugin in $resolvedPluginFiles) {
            Copy-Item -LiteralPath $plugin -Destination $pluginOut -Force
        }
    }

    if ($PatchedAudioLibrary) {
        if ((Get-FileHash $PatchedAudioLibrary -Algorithm SHA256).Hash -ne $script:UnifiedAudioSha256) { throw "Unknown audio patch binary" }
        Copy-Item -LiteralPath $PatchedAudioLibrary -Destination (Join-Path $gstOut "bin/gstaudio-1.0-0.dll") -Force
    }
    Assert-UnifiedAudioDependency -GStreamerRoot $gstOut
    if (!$GStreamerBaseSourceArchive) { throw "Corresponding gst-plugins-base source archive is required" }
    if ((Get-FileHash $GStreamerBaseSourceArchive -Algorithm SHA256).Hash -ne 'A898AFD5766172B0049E6781558E0689098BF87B9D82B846C652E571C01D60D8') { throw 'Corresponding upstream source archive hash mismatch' }
    $sourceRoot = Join-Path $payloadRoot 'sources/gstreamer'
    New-Item -ItemType Directory -Force -Path $sourceRoot | Out-Null
    Copy-Item -LiteralPath $GStreamerBaseSourceArchive -Destination $sourceRoot
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot '../third_party/patches/gstreamer/gstaudiobasesink-forward-interval-1.28.4.patch') -Destination $sourceRoot
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot '../third_party/patches/gstreamer/README.md') -Destination $sourceRoot
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot '../third_party/patches/gstreamer/verified-build.json') -Destination $sourceRoot
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot '../tests/native_audio_alignment/native_alignment.cpp') -Destination $sourceRoot

    # Re-run discovery against the copied tree with a fresh registry.  This
    # prevents a developer-machine registry or plugin path from making a
    # dependency archive look complete when its own payload is not.
    $packagedGStreamerVersion = Get-GStreamerVersion -Root $gstOut
    if ([version]$packagedGStreamerVersion -lt [version]"1.22") {
        throw "Copied GStreamer runtime is older than 1.22: $packagedGStreamerVersion"
    }
    $packagedRequiredPluginFiles = @(Get-GStreamerPluginFiles `
        -Root $gstOut `
        -Features $requiredGStreamerFeatures)
    $packagedOptionalPluginFiles = @(Get-GStreamerPluginFiles `
        -Root $gstOut `
        -Features $optionalGStreamerFeatures `
        -AllowMissing)
    $packagedResolvedPluginFiles = @(
        $packagedRequiredPluginFiles + $packagedOptionalPluginFiles |
            Sort-Object -Unique
    )

    $vcpkgOut = Join-Path $payloadRoot ("vcpkg\installed\{0}" -f $VcpkgTriplet)
    foreach ($dir in @("bin", "include", "lib", "share", "tools", "debug")) {
        Copy-DirectoryIfExists -Source (Join-Path $vcpkgInstalled $dir) -Destination (Join-Path $vcpkgOut $dir)
    }

    $dnssdOut = Join-Path $payloadRoot "dnssd"
    Copy-DirectoryIfExists -Source (Join-Path $dnssd "Include") -Destination (Join-Path $dnssdOut "Include")
    Copy-DirectoryIfExists -Source (Join-Path $dnssd "Lib") -Destination (Join-Path $dnssdOut "Lib")
    Copy-DirectoryIfExists -Source (Join-Path $dnssd "Bin") -Destination (Join-Path $dnssdOut "Bin")

    foreach ($bonjourInstaller in $bonjourInstallerFiles) {
        Copy-FileIfExists -Source $bonjourInstaller -DestinationDirectory (Join-Path $payloadRoot "bonjour")
    }
    if ($bonjourSetupSource.Count -gt 0) {
        Copy-FileIfExists -Source $bonjourSetupSource[0] -DestinationDirectory (Join-Path $payloadRoot "bonjour")
    }

    $webview2Out = Join-Path $payloadRoot "webview2\build\native\include"
    Copy-DirectoryIfExists -Source $webview2Include -Destination $webview2Out
    $webview2Loader = Join-Path $webview2 "runtimes\win-x64\native\WebView2Loader.dll"
    if (Test-Path -LiteralPath $webview2Loader -PathType Leaf) {
        Copy-FileIfExists -Source $webview2Loader -DestinationDirectory (Join-Path $payloadRoot "webview2\runtimes\win-x64\native")
    }

    $manifest = [ordered]@{
        name = $PackageName
        createdAt = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
        target = "windows-x64"
        layout = "third_party/prebuilt/airplay"
        gstreamerRoot = "gstreamer/1.0/msvc_x86_64"
        gstreamerVersion = $packagedGStreamerVersion
        bonjourMinimumVersion = "3.0.0.0"
        bonjourRuntimeVersion = $bonjourVersion.ToString()
        gstreamerScanner = "gstreamer/1.0/msvc_x86_64/libexec/gstreamer-1.0/gst-plugin-scanner.exe"
        gstreamerScannerSha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $gstOut "libexec\gstreamer-1.0\gst-plugin-scanner.exe")).Hash
        requiredGstreamerFeatures = $requiredGStreamerFeatures
        optionalGstreamerFeatures = $optionalGStreamerFeatures
        resolvedGstreamerPlugins = @($packagedResolvedPluginFiles | ForEach-Object { Split-Path -Leaf $_ })
        copiedRuntimeFeatureProbe = "passed"
        vcpkgTriplet = $VcpkgTriplet
        gstreamerPlugins = if ($copyAllGStreamerPlugins) { "all" } else { "feature-derived-minimal" }
        audioLibrarySha256 = $script:UnifiedAudioSha256
        audioPatchSourceRevision = 'b46f881eaa8126eddfd21b5ae5512f8d4ff36255'
        audioPatchSha256 = (Get-FileHash (Join-Path $sourceRoot 'gstaudiobasesink-forward-interval-1.28.4.patch') -Algorithm SHA256).Hash
        correspondingSource = [ordered]@{
            archive = 'sources/gstreamer/' + (Split-Path $GStreamerBaseSourceArchive -Leaf)
            sha256 = (Get-FileHash $GStreamerBaseSourceArchive -Algorithm SHA256).Hash
            upstream = 'https://gstreamer.freedesktop.org/src/gst-plugins-base/'
        }
    }
    $manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $payloadRoot "manifest.json") -Encoding UTF8

    if (Test-Path -LiteralPath $OutputPath) {
        Remove-Item -LiteralPath $OutputPath -Force
    }
    Compress-Archive -Path (Join-Path $payloadRoot "*") -DestinationPath $OutputPath -Force
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $OutputPath).Hash
    Set-Content -LiteralPath ($OutputPath + ".sha256") -Value ("{0}  {1}" -f $hash, (Split-Path -Leaf $OutputPath)) -Encoding ASCII

    Write-Host "Created $OutputPath"
    Write-Host "SHA256 $hash"
} finally {
    if (Test-Path -LiteralPath $workRoot) {
        Remove-Item -LiteralPath $workRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
    if (-not [string]::IsNullOrWhiteSpace($bonjourExtractRoot) -and
            (Test-Path -LiteralPath $bonjourExtractRoot)) {
        Remove-Item -LiteralPath $bonjourExtractRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
