# Called by Invoke-NearCastDev.ps1 while axfoundation owns the workspace lease.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$SourcePath,
    [Parameter(Mandatory)][string]$BuildPath,
    [Parameter(Mandatory)][ValidateSet('rx', 'tx')][string]$Role,
    [Parameter(Mandatory)][ValidateSet('x64', 'ARM64')][string]$Architecture,
    [Parameter(Mandatory)][ValidateSet('Debug', 'Release', 'RelWithDebInfo', 'MinSizeRel')][string]$Configuration,
    [Parameter(Mandatory)][ValidateSet('Visual Studio 17 2022', 'Visual Studio 18 2026')][string]$Generator,
    [Parameter(Mandatory)][string]$LogPath,
    [string]$Toolchain,
    [hashtable]$Definitions = @{},
    [ValidateRange(1, 32)][int]$Parallel = 2,
    [switch]$TestOnly,
    [switch]$PackageReady
)

$ErrorActionPreference = 'Stop'
$cmake = (Get-Command cmake.exe -CommandType Application -ErrorAction Stop).Source
$ctest = Join-Path (Split-Path -Parent $cmake) 'ctest.exe'
$cachePath = Join-Path $BuildPath 'CMakeCache.txt'
$inputTypes = @{
    AXENT_AXTP_SPEC_ROOT = 'PATH'
    NEARCAST_AIRPLAY_PREBUILT_ROOT = 'PATH'
    GSTREAMER_1_0_ROOT_MSVC_X86_64 = 'PATH'
    WEBVIEW2_ROOT = 'PATH'
    NEARCAST_ENABLE_AIRPLAY_UXPLAY = 'STRING'
    NEARCAST_ENABLE_HID_GSTREAMER = 'BOOL'
}

$configure = @('-S', $SourcePath, '-B', $BuildPath, '-G', $Generator, '-A', $Architecture,
    "-DCMAKE_CONFIGURATION_TYPES:STRING=$Configuration", "-DNEARCAST_REMOTE_ROLE:INTERNAL=$Role")
if ($Toolchain) { $configure += @('--toolchain', $Toolchain) }
$inputs = [ordered]@{}
foreach ($name in ($Definitions.Keys | Sort-Object)) {
    if ($name -cnotin $inputTypes.Keys) { throw "Unsupported NearCast CMake input: $name" }
    $type = $inputTypes[$name]
    $value = [string]$Definitions[$name]
    if ($type -eq 'PATH') {
        if ($value -notmatch '^[A-Za-z]:[\\/]' -or $value -match '[;\r\n]') {
            throw "Supply an absolute Windows directory for $name."
        }
        $value = (Get-Item -LiteralPath $value).FullName.Replace('\', '/')
        if (-not (Test-Path -LiteralPath $value -PathType Container)) { throw "$name must be a directory." }
    } else {
        $value = $value.ToUpperInvariant()
        $valid = if ($type -eq 'BOOL') { @('ON', 'OFF') } else { @('ON', 'OFF', 'AUTO') }
        if ($value -notin $valid) { throw "Invalid NearCast CMake setting for $name." }
    }
    $inputs[$name] = $value
    $configure += "-D${name}:${type}=$value"
}

# axfoundation checks the source, build lane, generator, architecture and toolchain.
# NearCast also binds the cache to its role, single configuration and dependency options.
$fingerprint = [Security.Cryptography.SHA256]::Create()
try {
    $inputBytes = [Text.Encoding]::UTF8.GetBytes((ConvertTo-Json -InputObject $inputs -Compress))
    $inputHash = [BitConverter]::ToString($fingerprint.ComputeHash($inputBytes)).Replace('-', '')
} finally { $fingerprint.Dispose() }
$configure += "-DNEARCAST_REMOTE_INPUTS:INTERNAL=$inputHash"

if (Test-Path -LiteralPath $cachePath) {
    $cache = @{}
    foreach ($line in (Get-Content -LiteralPath $cachePath)) {
        if ($line -match '^(?<name>[^/#][^:]*):[^=]+=(?<value>.*)$') {
            $cache[$Matches.name] = $Matches.value
        }
    }
    $expected = @{
        CMAKE_CONFIGURATION_TYPES = $Configuration
        NEARCAST_REMOTE_ROLE = $Role
        NEARCAST_REMOTE_INPUTS = $inputHash
    }
    foreach ($name in $inputs.Keys) { $expected[$name] = $inputs[$name] }
    foreach ($name in $expected.Keys) {
        if ($cache[$name] -ne $expected[$name]) {
            throw "CMake cache has a different $name at '$BuildPath'. Select a separate task or build lane and inspect the existing output before reusing it."
        }
    }
}

function Invoke-BuildCommand([string]$Executable, [string[]]$CommandArguments) {
    # Windows PowerShell wraps native stderr even when the executable succeeds.
    $ErrorActionPreference = 'Continue'
    $log = [IO.StreamWriter]::new($LogPath, $true, [Text.UTF8Encoding]::new($false))
    try {
        & $Executable @CommandArguments 2>&1 | ForEach-Object {
            $line = if ($_ -is [Management.Automation.ErrorRecord]) { $_.Exception.Message } else { [string]$_ }
            $log.WriteLine($line)
            $line
        }
    } finally { $log.Dispose() }
    if ($LASTEXITCODE -ne 0) { throw "$(Split-Path -Leaf $Executable) failed with exit code $LASTEXITCODE. See '$LogPath'." }
}

$null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $LogPath)
Invoke-BuildCommand $cmake $configure

if ($Role -eq 'tx') {
    $targets = @('WebCastSignalingProbe')
    $testPattern = '^(LocalWebCastSenderPageTest|WebCastSignalingProbeHelp)$'
} elseif ($TestOnly) {
    $targets = @('UnifiedControlServiceTest')
    $testPattern = '^UnifiedControlServiceTest$'
} else {
    $targets = @('nearcast', 'axtpctl')
    if ($PackageReady) { $targets += 'GStreamerRuntimeSmokeTest' }
    $testPattern = ''
}
Invoke-BuildCommand $cmake (@('--build', $BuildPath, '--config', $Configuration, '--parallel', $Parallel, '--target') + $targets)
if ($testPattern) {
    Invoke-BuildCommand $ctest @('--test-dir', $BuildPath, '-C', $Configuration, '--output-on-failure', '--no-tests=error', '-R', $testPattern)
}
