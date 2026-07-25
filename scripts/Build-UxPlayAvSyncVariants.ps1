[CmdletBinding()]
param(
    [ValidateSet('LEGACY_REBASE', 'ABSOLUTE_NTP', 'SESSION_ANCHOR')]
    [string[]]$Strategy = @('LEGACY_REBASE', 'ABSOLUTE_NTP', 'SESSION_ANCHOR'),
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo', 'MinSizeRel')]
    [string]$Configuration = 'Release',
    [string]$Generator = '',
    [string]$VcpkgRoot = $env:VCPKG_ROOT,
    [ValidateRange(1, 16)]
    [int]$MaxCpuCount = 4
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

if (-not $VcpkgRoot -and (Test-Path -LiteralPath 'D:\GitRepos\vcpkg')) {
    $VcpkgRoot = 'D:\GitRepos\vcpkg'
}

$suffixByStrategy = @{
    LEGACY_REBASE = 'legacy'
    ABSOLUTE_NTP = 'absolute'
    SESSION_ANCHOR = 'session'
}

foreach ($item in $Strategy) {
    $buildDir = Join-Path $repoRoot ("build-avsync-{0}" -f $suffixByStrategy[$item])
    $configure = @(
        '-S', $repoRoot,
        '-B', $buildDir,
        '-A', 'x64',
        '-DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON',
        '-DNEARCAST_ENABLE_AXENT_EMBEDDED=ON',
        "-DNEARCAST_UXPLAY_AV_SYNC_STRATEGY=$item"
    )
    if ($Generator) {
        $configure += @('-G', $Generator)
    }
    if ($VcpkgRoot) {
        $configure += "-DNEARCAST_VCPKG_ROOT=$VcpkgRoot"
    }

    Write-Host "Configuring UxPlay A/V sync strategy $item in $buildDir"
    & cmake @configure
    if ($LASTEXITCODE -ne 0) {
        throw "CMake configure failed for $item with exit code $LASTEXITCODE."
    }

    Write-Host "Building UxPlay A/V sync strategy $item ($Configuration)"
    & cmake --build $buildDir --config $Configuration `
        --target nearcast UxPlayAudioRecoveryPolicyTest UxPlayAvSyncDiagnosticsTest `
        -- "/m:$MaxCpuCount" /nr:false
    if ($LASTEXITCODE -ne 0) {
        throw "CMake build failed for $item with exit code $LASTEXITCODE."
    }

    & ctest --test-dir $buildDir -C $Configuration `
        -R 'UxPlay(AudioRecoveryPolicy|AvSyncDiagnostics)Test' --output-on-failure
    if ($LASTEXITCODE -ne 0) {
        throw "UxPlay tests failed for $item with exit code $LASTEXITCODE."
    }

    $executable = Join-Path $buildDir "$Configuration\nearcast.exe"
    Write-Host "Built ${item}: $executable"
}
