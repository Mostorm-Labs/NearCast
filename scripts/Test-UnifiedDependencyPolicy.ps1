$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Unified-DependencyPolicy.ps1')
$sdk = Join-Path $PSScriptRoot '../third_party/prebuilt/airplay/gstreamer/1.0/msvc_x86_64'
Assert-UnifiedAudioDependency -GStreamerRoot $sdk
$root = Join-Path ([IO.Path]::GetTempPath()) ('nearcast-dependency-policy-' + [guid]::NewGuid().ToString('N'))
try {
    New-Item -ItemType Directory -Path (Join-Path $root 'bin') -Force | Out-Null
    [IO.File]::WriteAllBytes((Join-Path $root 'bin/gstaudio-1.0-0.dll'), [byte[]]@(0,1,2))
    $rejected = $false
    try { Assert-UnifiedAudioDependency -GStreamerRoot $root } catch { $rejected = $true }
    if (!$rejected) { throw 'Unknown audio binary was accepted' }
    Write-Host 'Verified audio accepted; missing/unknown original replacement rejected.'
} finally {
    $prefix = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\','/') + [IO.Path]::DirectorySeparatorChar
    if (![IO.Path]::GetFullPath($root).StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase)) { throw 'Unsafe cleanup target' }
    if (Test-Path $root) { Remove-Item -LiteralPath $root -Recurse -Force }
}
