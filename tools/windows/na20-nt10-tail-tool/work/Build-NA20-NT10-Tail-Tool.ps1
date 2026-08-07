<#
.SYNOPSIS
Builds the single-file NA20 -> NT10 Tail Configuration Tool.

.DESCRIPTION
The source, manifest, embedded-tool inputs and output are intentionally kept
inside this tool's work/ and outputs/ directories. The build does not copy
files into the NearCast source tree or the repository-level tools directory.

.EXAMPLE
.\Build-NA20-NT10-Tail-Tool.ps1
#>
[CmdletBinding()]
param(
    [string]$OutputPath = '',
    [string]$AxtpctlPath = '',
    [string]$AxdptoolPath = '',
    [string]$AxdpDllPath = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Resolve-FullPath {
    param([Parameter(Mandatory = $true)][string]$PathValue)
    return [System.IO.Path]::GetFullPath($PathValue)
}

$workRoot = Resolve-FullPath $PSScriptRoot
$toolRoot = Resolve-FullPath (Join-Path $workRoot '..')
$sourcePath = Join-Path $workRoot 'NearCastTailGui.cs'
$manifestPath = Join-Path $workRoot 'NearCastTailGui.exe.manifest'
$embeddedToolsRoot = Join-Path $toolRoot 'outputs\tools'
if ([string]::IsNullOrWhiteSpace($AxtpctlPath)) {
    $AxtpctlPath = Join-Path $embeddedToolsRoot 'axtpctl.exe'
}
if ([string]::IsNullOrWhiteSpace($AxdptoolPath)) {
    $AxdptoolPath = Join-Path $embeddedToolsRoot 'axdptool.exe'
}
if ([string]::IsNullOrWhiteSpace($AxdpDllPath)) {
    $AxdpDllPath = Join-Path $embeddedToolsRoot 'axdp.dll'
}
$AxtpctlPath = Resolve-FullPath $AxtpctlPath
$AxdptoolPath = Resolve-FullPath $AxdptoolPath
$AxdpDllPath = Resolve-FullPath $AxdpDllPath
if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    $OutputPath = Join-Path $toolRoot 'outputs\NA20-NT10-Tail-Tool.exe'
}
$OutputPath = Resolve-FullPath $OutputPath

foreach ($required in @(
    $sourcePath,
    $manifestPath,
    $AxtpctlPath,
    $AxdptoolPath,
    $AxdpDllPath
)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Required build input was not found: $required"
    }
}

$compilerCandidates = @(
    "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe",
    "$env:WINDIR\Microsoft.NET\Framework\v4.0.30319\csc.exe"
)
$compiler = $compilerCandidates |
    Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } |
    Select-Object -First 1
if ([string]::IsNullOrWhiteSpace($compiler)) {
    throw 'The Windows .NET Framework C# compiler was not found.'
}

$frameworkDirectory = Split-Path -Parent $compiler
$webExtensions = Join-Path $frameworkDirectory 'System.Web.Extensions.dll'
if (-not (Test-Path -LiteralPath $webExtensions -PathType Leaf)) {
    throw "System.Web.Extensions.dll was not found next to the C# compiler: $webExtensions"
}

$outputDirectory = Split-Path -Parent $OutputPath
New-Item -ItemType Directory -Force -Path $outputDirectory | Out-Null

$arguments = @(
    '/nologo',
    '/target:winexe',
    '/optimize+',
    '/platform:anycpu',
    "/out:$OutputPath",
    "/win32manifest:$manifestPath",
    "/resource:$AxtpctlPath,axtpctl.exe",
    "/resource:$AxdptoolPath,axdptool.exe",
    "/resource:$AxdpDllPath,axdp.dll",
    '/reference:System.dll',
    '/reference:System.Core.dll',
    '/reference:System.Drawing.dll',
    '/reference:System.Windows.Forms.dll',
    "/reference:$webExtensions",
    $sourcePath
)

Write-Host 'Compiling NA20 -> NT10 Tail Configuration Tool...'
& $compiler @arguments
if ($LASTEXITCODE -ne 0) {
    throw "C# compiler failed with exit code $LASTEXITCODE."
}
if (-not (Test-Path -LiteralPath $OutputPath -PathType Leaf)) {
    throw "Compiler completed without creating the expected EXE: $OutputPath"
}

$item = Get-Item -LiteralPath $OutputPath
$hash = (Get-FileHash -LiteralPath $OutputPath -Algorithm SHA256).Hash
Write-Host ("Created: {0}" -f $item.FullName)
Write-Host ("Size:    {0} bytes" -f $item.Length)
Write-Host ("SHA256:  {0}" -f $hash)
