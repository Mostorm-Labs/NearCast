[CmdletBinding()]
param(
    [string]$GStreamerRoot = "",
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
        [string[]]$Features
    )

    $inspect = Join-Path $Root "bin\gst-inspect-1.0.exe"
    if (-not (Test-Path -LiteralPath $inspect -PathType Leaf)) {
        Write-Warning "gst-inspect-1.0.exe was not found. Falling back to plugin filename heuristics."
        return @()
    }

    $oldPath = $env:PATH
    $oldPluginPath = $env:GST_PLUGIN_PATH
    $oldPluginSystemPath = $env:GST_PLUGIN_SYSTEM_PATH_1_0
    try {
        $env:PATH = "{0};{1}" -f (Join-Path $Root "bin"), $env:PATH
        $env:GST_PLUGIN_PATH = Join-Path $Root "lib\gstreamer-1.0"
        $env:GST_PLUGIN_SYSTEM_PATH_1_0 = $env:GST_PLUGIN_PATH

        $files = New-Object System.Collections.Generic.List[string]
        foreach ($feature in $Features) {
            $output = & $inspect $feature 2>$null
            $filenameLine = $output | Where-Object { $_ -match '^\s*Filename\s+(.+)$' } | Select-Object -First 1
            if ($filenameLine -and $filenameLine -match '^\s*Filename\s+(.+)$') {
                $file = $Matches[1].Trim()
                if ((Test-Path -LiteralPath $file -PathType Leaf) -and -not $files.Contains($file)) {
                    $files.Add($file)
                }
            } else {
                Write-Warning "GStreamer feature was not found by gst-inspect: $feature"
            }
        }
        return $files.ToArray()
    } finally {
        $env:PATH = $oldPath
        $env:GST_PLUGIN_PATH = $oldPluginPath
        $env:GST_PLUGIN_SYSTEM_PATH_1_0 = $oldPluginSystemPath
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
if ($bonjourInstallerFiles.Count -eq 0) {
    $setupCandidates = @(
        $BonjourSetupExe,
        $env:NEARCAST_BONJOUR_SETUP_EXE,
        "D:\GitDeps\BonjourPSSetup.exe",
        "D:\GitDeps\bonjour\BonjourPSSetup.exe",
        "D:\GitDeps\dnssd\BonjourPSSetup.exe"
    )
    foreach ($setupCandidate in $setupCandidates) {
        if (-not [string]::IsNullOrWhiteSpace($setupCandidate) -and
                (Test-Path -LiteralPath $setupCandidate -PathType Leaf)) {
            $bonjourExtractRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-bonjour-setup-{0}" -f [guid]::NewGuid().ToString("N"))
            Expand-BonjourSetupExe -SetupExe (Resolve-Path -LiteralPath $setupCandidate).ProviderPath -Destination $bonjourExtractRoot | Out-Null
            $bonjourInstallerFiles = Get-BonjourInstallerFiles -Root $bonjourExtractRoot
            break
        }
    }
}
if ($bonjourInstallerFiles.Count -eq 0) {
    Write-Warning "Bonjour installer was not found. Pass -BonjourInstaller, -BonjourRoot, or -BonjourSetupExe to make clean Windows machines auto-install Bonjour for AirPlay discovery."
} elseif ($bonjourInstallerFiles.Count -eq 1) {
    Write-Warning "Only one Bonjour MSI was found. Include both Bonjour64.msi and Bonjour.msi when possible so the dependency package supports both Windows architectures."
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
        $features = @(
            "appsrc",
            "queue",
            "capsfilter",
            "identity",
            "playbin",
            "h264parse",
            "d3d11h264dec",
            "d3d11videosink",
            "d3d11convert",
            "videoconvert",
            "videoscale",
            "avdec_aac",
            "avdec_alac",
            "audioconvert",
            "audioresample",
            "volume",
            "level",
            "autoaudiosink",
            "wasapi2sink",
            "wasapisink",
            "directsoundsink",
            "fakesink"
        )
        $pluginFiles = @(Get-GStreamerPluginFiles -Root $gstreamer -Features $features)
        if ($pluginFiles.Count -eq 0) {
            foreach ($name in @("gstapp.dll", "gstcoreelements.dll", "gstd3d11.dll", "gstvideoparsersbad.dll", "gstlibav.dll", "gstaudioconvert.dll", "gstaudioresample.dll", "gstvolume.dll", "gstautodetect.dll", "gstwasapi.dll", "gstdirectsound.dll")) {
                Copy-FileIfExists -Source (Join-Path $pluginSource $name) -DestinationDirectory $pluginOut
            }
        } else {
            foreach ($plugin in $pluginFiles) {
                Copy-Item -LiteralPath $plugin -Destination $pluginOut -Force
            }
        }
    }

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
        vcpkgTriplet = $VcpkgTriplet
        gstreamerPlugins = if ($copyAllGStreamerPlugins) { "all" } else { "feature-derived-minimal" }
        sources = [ordered]@{
            gstreamer = $gstreamer
            vcpkg = $vcpkgInstalled
            dnssd = $dnssd
            bonjourInstallers = @($bonjourInstallerFiles)
            webview2 = $webview2
        }
    }
    $manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $payloadRoot "manifest.json") -Encoding ASCII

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
