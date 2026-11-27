[CmdletBinding()]
param(
    [string]$Url = $env:NEARCAST_AIRPLAY_DEPS_URL,
    [string]$Sha256 = $env:NEARCAST_AIRPLAY_DEPS_SHA256,
    [string]$ArchivePath = "",
    [string]$ArchiveCacheRoot = "",
    [string]$DestinationRoot = "",
    [switch]$Force,
    [switch]$RequireSha256,
    [string]$GitHubToken = $(
        if (-not [string]::IsNullOrWhiteSpace($env:NEARCAST_AIRPLAY_DEPS_TOKEN)) {
            $env:NEARCAST_AIRPLAY_DEPS_TOKEN
        } else {
            $env:GITHUB_TOKEN
        }
    )
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "Unified-DependencyPolicy.ps1")

function Resolve-FullPath {
    param([string]$PathValue)
    return [System.IO.Path]::GetFullPath($PathValue)
}

function Assert-ChildPath {
    param(
        [string]$Parent,
        [string]$Child
    )

    $parentFull = (Resolve-FullPath $Parent).TrimEnd('\', '/')
    $childFull = Resolve-FullPath $Child
    $prefix = $parentFull + [System.IO.Path]::DirectorySeparatorChar
    if ($childFull -ne $parentFull -and !$childFull.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "Refusing to operate outside expected root. Parent=$parentFull Child=$childFull"
    }
}

function Release-ComObject {
    param([object]$ComObject)

    if ($null -ne $ComObject -and
        [System.Runtime.InteropServices.Marshal]::IsComObject($ComObject)) {
        [void][System.Runtime.InteropServices.Marshal]::FinalReleaseComObject($ComObject)
    }
}

function Test-AirPlayDepsReady {
    param([string]$Root)

    $gstPc = Join-Path $Root "gstreamer\1.0\msvc_x86_64\lib\pkgconfig\gstreamer-1.0.pc"
    $gstRoot = Join-Path $Root "gstreamer\1.0\msvc_x86_64"
    if (-not (Test-Path -LiteralPath $gstPc -PathType Leaf)) {
        $gstPc = Join-Path $Root "gstreamer\lib\pkgconfig\gstreamer-1.0.pc"
        $gstRoot = Join-Path $Root "gstreamer"
    }

    $bonjour64 = Join-Path $Root "bonjour\Bonjour64.msi"
    $bonjourReady = $false
    if (Test-Path -LiteralPath $bonjour64 -PathType Leaf) {
        $windowsInstaller = $null
        $database = $null
        $view = $null
        $record = $null
        try {
            $windowsInstaller = New-Object -ComObject WindowsInstaller.Installer
            $database = $windowsInstaller.OpenDatabase($bonjour64, 0)
            $view = $database.OpenView("SELECT ``Value`` FROM ``Property`` WHERE ``Property``='ProductVersion'")
            $view.Execute() | Out-Null
            $record = $view.Fetch()
            $bonjourReady = $null -ne $record -and [version]$record.StringData(1) -ge [version]'3.0.0.0'
        } catch {
            $bonjourReady = $false
        } finally {
            # Close the query and release the database before dependency restore.
            if ($null -ne $view) {
                try {
                    $view.Close() | Out-Null
                } catch {
                }
            }
            foreach ($comObject in @($record, $view, $database, $windowsInstaller)) {
                Release-ComObject -ComObject $comObject
            }
            $record = $null
            $view = $null
            $database = $null
            $windowsInstaller = $null
        }
    }

    $ready = (
        (Test-Path -LiteralPath $gstPc -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $Root "vcpkg\installed\x64-windows") -PathType Container) -and
        (Test-Path -LiteralPath (Join-Path $Root "dnssd\Include\dns_sd.h") -PathType Leaf) -and
        $bonjourReady -and
        (Test-Path -LiteralPath (Join-Path $Root "webview2\build\native\include\WebView2.h") -PathType Leaf) -and
        (Test-GStreamerFeatureRegistered -Root $gstRoot -Feature "aacparse")
    )
    return [bool]$ready
}

function Test-GStreamerFeatureRegistered {
    param(
        [string]$Root,
        [string]$Feature
    )

    if ([string]::IsNullOrWhiteSpace($Root) -or
        -not (Test-Path -LiteralPath $Root -PathType Container)) {
        return $false
    }

    $inspect = Join-Path $Root "bin\gst-inspect-1.0.exe"
    $scanner = Join-Path $Root "libexec\gstreamer-1.0\gst-plugin-scanner.exe"
    $pluginPath = Join-Path $Root "lib\gstreamer-1.0"
    if (-not (Test-Path -LiteralPath $inspect -PathType Leaf) -or
        -not (Test-Path -LiteralPath $scanner -PathType Leaf) -or
        -not (Test-Path -LiteralPath $pluginPath -PathType Container)) {
        return $false
    }

    $oldPath = $env:PATH
    $oldPluginPath = $env:GST_PLUGIN_PATH_1_0
    $oldSystemPluginPath = $env:GST_PLUGIN_SYSTEM_PATH_1_0
    $oldScanner = $env:GST_PLUGIN_SCANNER
    $oldRegistry = $env:GST_REGISTRY
    $oldRegistry1 = $env:GST_REGISTRY_1_0
    $probeRegistry = Join-Path ([System.IO.Path]::GetTempPath()) ('nearcast-dependency-probe-' + [guid]::NewGuid().ToString('N') + '.bin')
    try {
        $env:PATH = (Join-Path $Root "bin") + ";" + $oldPath
        $env:GST_PLUGIN_PATH_1_0 = $pluginPath
        $env:GST_PLUGIN_SYSTEM_PATH_1_0 = $pluginPath
        $env:GST_PLUGIN_SCANNER = $scanner
        $env:GST_REGISTRY = $probeRegistry
        $env:GST_REGISTRY_1_0 = $probeRegistry
        & $inspect $Feature *> $null
        return $LASTEXITCODE -eq 0
    } catch {
        return $false
    } finally {
        $env:PATH = $oldPath
        $env:GST_PLUGIN_PATH_1_0 = $oldPluginPath
        $env:GST_PLUGIN_SYSTEM_PATH_1_0 = $oldSystemPluginPath
        $env:GST_PLUGIN_SCANNER = $oldScanner
        $env:GST_REGISTRY = $oldRegistry
        $env:GST_REGISTRY_1_0 = $oldRegistry1
        if (Test-Path -LiteralPath $probeRegistry) { Remove-Item -LiteralPath $probeRegistry -Force }
    }
}

function Copy-DirectoryContents {
    param(
        [string]$Source,
        [string]$Destination
    )

    New-Item -ItemType Directory -Force -Path $Destination | Out-Null
    Get-ChildItem -LiteralPath $Source -Force | ForEach-Object {
        Copy-Item -LiteralPath $_.FullName -Destination $Destination -Recurse -Force
    }
}

function New-GitHubApiHeaders {
    param([string]$Token)

    return @{
        "Authorization" = "Bearer $Token"
        "Accept" = "application/vnd.github+json"
        "X-GitHub-Api-Version" = "2022-11-28"
        "User-Agent" = "NearCast-AirPlay-Dependency-Restore"
    }
}

function Resolve-GitHubReleaseAssetApiUrl {
    param(
        [string]$DownloadUrl,
        [string]$Token
    )

    if ([string]::IsNullOrWhiteSpace($Token)) {
        return ""
    }

    try {
        $uri = [System.Uri]::new($DownloadUrl)
    } catch {
        return ""
    }

    if ($uri.Host -ne "github.com") {
        return ""
    }

    $segments = @($uri.AbsolutePath.Trim('/').Split('/'))
    if ($segments.Count -lt 6 -or $segments[2] -ne "releases" -or $segments[3] -ne "download") {
        return ""
    }

    $owner = $segments[0]
    $repo = $segments[1]
    $tag = [System.Uri]::UnescapeDataString($segments[4])
    $assetName = [System.Uri]::UnescapeDataString(($segments[5..($segments.Length - 1)] -join "/"))
    $escapedTag = [System.Uri]::EscapeDataString($tag)
    $releaseUrl = "https://api.github.com/repos/$owner/$repo/releases/tags/$escapedTag"

    Write-Host "Resolving GitHub release asset through API: $owner/$repo tag=$tag asset=$assetName"
    $release = Invoke-RestMethod -Uri $releaseUrl -Headers (New-GitHubApiHeaders -Token $Token)
    $matches = @($release.assets | Where-Object { $_.name -eq $assetName })
    if ($matches.Count -eq 0) {
        throw "GitHub release asset was not found through API. Repo=$owner/$repo Tag=$tag Asset=$assetName"
    }

    return $matches[0].url
}

function Invoke-AirPlayArchiveDownload {
    param([string]$Url, [string]$GitHubToken, [string]$OutputPath)

    if ([string]::IsNullOrWhiteSpace($Url)) {
        throw "AirPlay dependency archive was not provided. Set NEARCAST_AIRPLAY_DEPS_URL or pass -Url/-ArchivePath."
    }
    Write-Host "Downloading AirPlay dependencies from $Url"
    $downloadUrl = $Url
    $headers = @{}
    if (-not [string]::IsNullOrWhiteSpace($GitHubToken)) {
        $headers["Authorization"] = "Bearer $GitHubToken"
        $headers["Accept"] = "application/octet-stream"
        $headers["User-Agent"] = "NearCast-AirPlay-Dependency-Restore"
        $githubAssetApiUrl = Resolve-GitHubReleaseAssetApiUrl -DownloadUrl $Url -Token $GitHubToken
        if (-not [string]::IsNullOrWhiteSpace($githubAssetApiUrl)) {
            $downloadUrl = $githubAssetApiUrl
            Write-Host "Downloading GitHub release asset through API."
        }
    }
    Invoke-WebRequest -Uri $downloadUrl -OutFile $OutputPath -Headers $headers
}

function Assert-AirPlayArchiveSha256 {
    param([string]$Archive, [string]$Sha256)

    if (-not (Test-Path -LiteralPath $Archive -PathType Leaf)) {
        throw "Dependency archive was not found: $Archive"
    }
    $actualHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $Archive).Hash.ToLowerInvariant()
    if ($actualHash -ne $Sha256) {
        throw "Dependency archive SHA256 mismatch. Expected=$Sha256 Actual=$actualHash Path=$Archive"
    }
    Write-Host "Dependency archive SHA256 verified: $actualHash"
}

function Get-CachedAirPlayArchive {
    param([string]$CacheRoot, [string]$Sha256, [scriptblock]$DownloadArchive)

    if ($Sha256 -notmatch '^[a-f0-9]{64}$') { throw 'The AirPlay archive cache requires a SHA256 digest.' }
    $Sha256 = $Sha256.ToLowerInvariant()
    $cacheDirectory = New-Item -ItemType Directory -Path $CacheRoot -Force
    $archive = Join-Path $cacheDirectory.FullName "$Sha256.zip"
    if (Test-Path -LiteralPath $archive -PathType Leaf) {
        if ((Get-FileHash -Algorithm SHA256 -LiteralPath $archive).Hash -eq $Sha256) {
            Write-Host "AirPlay archive cache hit, SHA256 verified: $Sha256"
            return $archive
        }
        Write-Warning "AirPlay archive cache checksum mismatch, downloading the locked package: $Sha256"
    } else {
        Write-Host "AirPlay archive cache miss: $Sha256"
    }

    $pending = "$archive.$([guid]::NewGuid().ToString('N')).part"
    try {
        & $DownloadArchive $pending
        Assert-AirPlayArchiveSha256 -Archive $pending -Sha256 $Sha256
        [IO.File]::Move($pending, $archive, $true)
        return $archive
    } finally {
        if (Test-Path -LiteralPath $pending -PathType Leaf) {
            Remove-Item -LiteralPath $pending -Force
        }
    }
}

$repoRoot = Resolve-FullPath (Join-Path $PSScriptRoot "..")
if ([string]::IsNullOrWhiteSpace($DestinationRoot)) {
    $DestinationRoot = Join-Path $repoRoot "third_party\prebuilt\airplay"
}
$DestinationRoot = Resolve-FullPath $DestinationRoot
Assert-ChildPath -Parent $repoRoot -Child $DestinationRoot

if ($ArchiveCacheRoot -and $ArchivePath) { throw 'Specify either ArchivePath or ArchiveCacheRoot.' }
if (-not $ArchiveCacheRoot -and -not $Force -and (Test-AirPlayDepsReady -Root $DestinationRoot)) {
    Assert-UnifiedAudioDependency -GStreamerRoot (Join-Path $DestinationRoot "gstreamer/1.0/msvc_x86_64")
    Assert-UnifiedDependencyFactories -GStreamerRoot (Join-Path $DestinationRoot "gstreamer/1.0/msvc_x86_64")
    Write-Host "AirPlay dependency root is already populated: $DestinationRoot"
    exit 0
}

if ($RequireSha256 -and [string]::IsNullOrWhiteSpace($Sha256)) {
    throw "A SHA256 value is required. Set NEARCAST_AIRPLAY_DEPS_SHA256 or pass -Sha256."
}

$workRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-airplay-deps-{0}" -f [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force -Path $workRoot | Out-Null

try {
    if ($ArchiveCacheRoot) {
        $archive = Get-CachedAirPlayArchive -CacheRoot $ArchiveCacheRoot -Sha256 $Sha256 -DownloadArchive {
            param($outputPath)
            $source = [uri]$Url
            $token = if ($source.Scheme -eq 'https' -and $source.Host -eq 'github.com') { $GitHubToken } else { '' }
            Invoke-AirPlayArchiveDownload -Url $Url -GitHubToken $token -OutputPath $outputPath
        }
    } else {
        if ($ArchivePath) {
            $archive = Resolve-FullPath $ArchivePath
        } else {
            $archive = Join-Path $workRoot "nearcast-airplay-deps-windows-x64.zip"
            Invoke-AirPlayArchiveDownload -Url $Url -GitHubToken $GitHubToken -OutputPath $archive
        }
        if (-not [string]::IsNullOrWhiteSpace($Sha256)) {
            Assert-AirPlayArchiveSha256 -Archive $archive -Sha256 $Sha256.Trim()
        } else {
            if (-not (Test-Path -LiteralPath $archive -PathType Leaf)) { throw "Dependency archive was not found: $archive" }
            Write-Warning "Dependency archive SHA256 was not supplied. This is acceptable for local experiments only."
        }
    }

    $extractRoot = Join-Path $workRoot "extract"
    New-Item -ItemType Directory -Force -Path $extractRoot | Out-Null
    Expand-Archive -LiteralPath $archive -DestinationPath $extractRoot -Force

    $payloadRoot = $extractRoot
    $children = @(Get-ChildItem -LiteralPath $extractRoot -Force)
    if ($children.Count -eq 1 -and $children[0].PSIsContainer) {
        $candidateRoot = $children[0].FullName
        if ((Test-Path -LiteralPath (Join-Path $candidateRoot "gstreamer") -PathType Container) -or
            (Test-Path -LiteralPath (Join-Path $candidateRoot "manifest.json") -PathType Leaf)) {
            $payloadRoot = $candidateRoot
        }
    }

    New-Item -ItemType Directory -Force -Path $DestinationRoot | Out-Null
    # The signed SDK setup is a tracked build-time fallback, not part of the
    # restored/runtime payload. Replacing Bonjour must not delete that source
    # file or make an otherwise clean recursive checkout dirty.
    $bonjourSdk = Join-Path $DestinationRoot 'bonjour/bonjoursdksetup.exe'
    $bonjourSdkBackup = Join-Path $workRoot 'retained-bonjour-sdk.exe'
    if (Test-Path -LiteralPath $bonjourSdk -PathType Leaf) {
        Copy-Item -LiteralPath $bonjourSdk -Destination $bonjourSdkBackup
    }
    try {
        foreach ($name in @("gstreamer", "vcpkg", "vcpkg-root", "dnssd", "bonjour", "webview2", "sources", "manifest.json")) {
            $target = Join-Path $DestinationRoot $name
            Assert-ChildPath -Parent $DestinationRoot -Child $target
            if (Test-Path -LiteralPath $target) {
                Remove-Item -LiteralPath $target -Recurse -Force
            }
        }
        Copy-DirectoryContents -Source $payloadRoot -Destination $DestinationRoot
    } finally {
        if (Test-Path -LiteralPath $bonjourSdkBackup -PathType Leaf) {
            New-Item -ItemType Directory -Force -Path (Split-Path $bonjourSdk -Parent) | Out-Null
            Copy-Item -LiteralPath $bonjourSdkBackup -Destination $bonjourSdk -Force
        }
    }

    if (-not (Test-AirPlayDepsReady -Root $DestinationRoot)) {
        throw "Restored dependency archive does not match the expected AirPlay layout: $DestinationRoot"
    }

    Assert-UnifiedAudioDependency -GStreamerRoot (Join-Path $DestinationRoot "gstreamer/1.0/msvc_x86_64")
    Assert-UnifiedDependencyFactories -GStreamerRoot (Join-Path $DestinationRoot "gstreamer/1.0/msvc_x86_64")
    Write-Host "AirPlay dependencies restored to $DestinationRoot"
} finally {
    if (Test-Path -LiteralPath $workRoot) {
        Remove-Item -LiteralPath $workRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
