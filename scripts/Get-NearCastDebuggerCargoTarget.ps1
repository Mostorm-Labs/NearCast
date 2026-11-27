[CmdletBinding()]
param([string]$CacheRoot = (Join-Path $env:LOCALAPPDATA 'NearCastReleaseCI/debugger-target'))

$ErrorActionPreference = 'Stop'
$rust = @(rustc -vV)
if ($LASTEXITCODE -ne 0 -or $rust -notcontains 'host: x86_64-pc-windows-msvc') {
    throw 'Install the x64 MSVC Rust toolchain for the Windows release runner.'
}
$cargo = cargo --version
if ($LASTEXITCODE -ne 0) { throw 'Cargo is unavailable on the Windows release runner.' }
$compiler = Get-Item -LiteralPath (Get-Command cl.exe -CommandType Application).Source
$linker = Get-Item -LiteralPath (Get-Command link.exe -CommandType Application).Source
if (!$env:WindowsSDKVersion) { throw 'The Windows SDK version is unavailable.' }

$configurationVariables = @(
    Get-ChildItem Env: | Where-Object {
        $_.Name -like 'CARGO_PROFILE_RELEASE_*' -or $_.Name -in @(
            'CARGO_BUILD_TARGET', 'CARGO_ENCODED_RUSTFLAGS', 'CARGO_INCREMENTAL',
            'CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_LINKER', 'CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_RUSTFLAGS',
            'RUSTFLAGS', 'CL', '_CL_', 'CFLAGS', 'CXXFLAGS', 'LDFLAGS'
        )
    } | Sort-Object Name | ForEach-Object { "$($_.Name)=$($_.Value)" }
)
$identity = @(
    'debugger release'
    $rust
    $cargo
    "$($compiler.FullName) $($compiler.VersionInfo.FileVersion)"
    "$($linker.FullName) $($linker.VersionInfo.FileVersion)"
    "$env:WindowsSdkDir $env:WindowsSDKVersion $env:UCRTVersion"
    $configurationVariables
) -join "`n"
$digest = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($identity)))
$target = Join-Path $CacheRoot $digest.Substring(0, 24).ToLowerInvariant()
$state = if (Test-Path -LiteralPath $target -PathType Container) { 'hit' } else { 'miss' }
Write-Host "$($rust[0]); $cargo; MSVC $($compiler.VersionInfo.FileVersion); Windows SDK $env:WindowsSDKVersion"
Write-Host "Debugger Cargo target cache ${state}: $target"
return $target
