[CmdletBinding()]
param(
    [string]$OutputPath = ''
)

$ErrorActionPreference = 'Stop'
$OutputPath = if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    Join-Path $PSScriptRoot '..\tools\windows\NearCast-GStreamer-Diagnostics.exe'
} else {
    $OutputPath
}
$sourcePath = Join-Path $PSScriptRoot 'NearCast-GStreamer-Diagnostics.Launcher.cs'
$diagnosticScriptPath = Join-Path $PSScriptRoot 'NearCast-GStreamer-Diagnostics.ps1'
$checkScriptPath = Join-Path $PSScriptRoot 'Check-NearCastGStreamer.ps1'
if (-not (Test-Path -LiteralPath $sourcePath -PathType Leaf)) {
    throw "Launcher source was not found: $sourcePath"
}
foreach ($resourcePath in @($diagnosticScriptPath, $checkScriptPath)) {
    if (-not (Test-Path -LiteralPath $resourcePath -PathType Leaf)) {
        throw "Embedded script was not found: $resourcePath"
    }
}

$compiler = @(
    (Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'),
    (Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe')
) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
if ([string]::IsNullOrWhiteSpace($compiler)) {
    throw 'Microsoft C# compiler (csc.exe) was not found.'
}

$resolvedOutput = [System.IO.Path]::GetFullPath($OutputPath)
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $resolvedOutput) | Out-Null
$compilerArgs = @(
    '/nologo',
    '/target:winexe',
    '/platform:x64',
    '/optimize+',
    "/out:$resolvedOutput",
    '/reference:System.Windows.Forms.dll',
    '/reference:System.Drawing.dll',
    "/resource:$diagnosticScriptPath,NearCast.GStreamerDiagnostics.ps1",
    "/resource:$checkScriptPath,NearCast.CheckGStreamer.ps1",
    $sourcePath
)

& $compiler @compilerArgs
if ($LASTEXITCODE -ne 0) {
    throw "csc.exe failed with exit code $LASTEXITCODE"
}
Write-Output "Built: $resolvedOutput"
