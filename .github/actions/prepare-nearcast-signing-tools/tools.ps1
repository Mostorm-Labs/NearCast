[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Probe', 'Prepare')][string]$Phase,
    [string]$DotnetRoot
)

$ErrorActionPreference = 'Stop'
$cache = Join-Path $env:LOCALAPPDATA 'NearCastReleaseCI/SigningTools'
$sdkInstallRoot = Join-Path $cache 'dotnet'
$wixVersion = '4.0.5'
$wixInstallRoot = Join-Path $cache "wix-$wixVersion"

function Get-Dotnet8Version([string]$Path) {
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { return }

    $language = $env:DOTNET_CLI_UI_LANGUAGE
    try {
        $env:DOTNET_CLI_UI_LANGUAGE = 'en-US'
        $info = @(& $Path --info 2>$null)
        if ($LASTEXITCODE -ne 0 -or !($info -match '^\s*Architecture:\s*x64\s*$') -or
            !($info -match '^\s*Microsoft\.NETCore\.App\s+8\.0\.\d+\s+\[')) { return }
    } finally {
        $env:DOTNET_CLI_UI_LANGUAGE = $language
    }

    $sdkDirectory = Join-Path (Split-Path $Path -Parent) 'sdk'
    foreach ($line in $info) {
        if ($line -match '^\s*(8\.0\.\d+)\s+\[([^\]]+)\]\s*$' -and $Matches[2] -ieq $sdkDirectory) {
            return $Matches[1]
        }
    }
}

if ($Phase -eq 'Probe') {
    $DotnetRoot = ''
    $programFiles = if ($env:ProgramW6432) { $env:ProgramW6432 } else { $env:ProgramFiles }
    $dotnetCandidates = @(
        Join-Path $programFiles 'dotnet/dotnet.exe'
        Join-Path $sdkInstallRoot 'dotnet.exe'
        (Get-Command dotnet.exe -All -CommandType Application -ErrorAction SilentlyContinue).Source
    )
    foreach ($candidate in ($dotnetCandidates | Where-Object { $_ } | Select-Object -Unique)) {
        $version = Get-Dotnet8Version $candidate
        if ($version) {
            $DotnetRoot = Split-Path $candidate -Parent
            Write-Host "Found x64 .NET SDK $version at $DotnetRoot."
            break
        }
    }
    [pscustomobject]@{ DotnetRoot = $DotnetRoot; SdkInstallRoot = $sdkInstallRoot }
    return
}

if (!$DotnetRoot) { throw 'The .NET signing SDK root is required.' }
$dotnet = Join-Path $DotnetRoot 'dotnet.exe'
if (!(Get-Dotnet8Version $dotnet)) { throw "The selected signing toolchain needs an x64 .NET 8 SDK at $DotnetRoot." }

function Test-RequiredWix([string]$Path) {
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { return $false }
    $version = (& $Path --version 2>$null | Out-String).Trim()
    return ($LASTEXITCODE -eq 0 -and $version -match "^$([regex]::Escape($wixVersion))(?:\+[0-9a-z.]+)?$")
}

$originalDotnetRoot = $env:DOTNET_ROOT
$originalDotnetRootX64 = $env:DOTNET_ROOT_X64
$originalRollForward = $env:DOTNET_ROLL_FORWARD
try {
    $env:DOTNET_ROOT = $DotnetRoot
    $env:DOTNET_ROOT_X64 = $DotnetRoot
    $env:DOTNET_ROLL_FORWARD = 'Major'

    $wix = $null
    $wixCandidates = @(
        Join-Path $env:USERPROFILE '.dotnet/tools/wix.exe'
        Join-Path $wixInstallRoot 'wix.exe'
        (Get-Command wix.exe -All -CommandType Application -ErrorAction SilentlyContinue).Source
    )
    foreach ($candidate in ($wixCandidates | Where-Object { $_ } | Select-Object -Unique)) {
        if (Test-RequiredWix $candidate) {
            $wix = $candidate
            Write-Host "Reusing WiX $wixVersion at $wix."
            break
        }
    }
    if (!$wix) {
        & $dotnet tool install --tool-path $wixInstallRoot wix --version $wixVersion | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "WiX $wixVersion installation failed." }
        $wix = Join-Path $wixInstallRoot 'wix.exe'
        if (!(Test-RequiredWix $wix)) { throw "WiX $wixVersion did not start from $wix." }
    }

    $installed = @(& $wix extension list -g)
    # WiX returns 2 for an empty extension cache.
    if ($LASTEXITCODE -notin 0, 2) { throw 'Could not inspect the WiX extension cache.' }
    foreach ($extension in 'WixToolset.Util.wixext', 'WixToolset.Firewall.wixext') {
        if ($installed -contains "$extension $wixVersion") { continue }
        & $wix extension add -g "$extension/$wixVersion" | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "WiX extension installation failed: $extension/$wixVersion" }
    }

    [pscustomobject]@{ DotnetRoot = $DotnetRoot; WixRoot = Split-Path $wix -Parent }
} finally {
    $env:DOTNET_ROOT = $originalDotnetRoot
    $env:DOTNET_ROOT_X64 = $originalDotnetRootX64
    $env:DOTNET_ROLL_FORWARD = $originalRollForward
}
