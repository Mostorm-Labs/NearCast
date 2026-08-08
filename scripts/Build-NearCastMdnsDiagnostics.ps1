<#[
.SYNOPSIS
Builds the single-file NearCast mDNS diagnostics WinForms tool.
#>
[CmdletBinding()]
param([string]$OutputPath = '')

$ErrorActionPreference = 'Stop'
$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$sourcePath = Join-Path $PSScriptRoot 'NearCastMdnsDiagnostics.Gui.cs'
$scriptPath = Join-Path $PSScriptRoot 'Invoke-NearCastMdnsDiagnostics.ps1'
if ([string]::IsNullOrWhiteSpace($OutputPath)) { $OutputPath = Join-Path $repoRoot 'tools\windows\NearCastMdnsDiagnostics.exe' }
$OutputPath = [IO.Path]::GetFullPath($OutputPath)
foreach ($required in @($sourcePath, $scriptPath)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) { throw "Required source was not found: $required" }
}
$compiler = @(
    "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe",
    "$env:WINDIR\Microsoft.NET\Framework\v4.0.30319\csc.exe"
) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
if ([string]::IsNullOrWhiteSpace($compiler)) { throw 'The Windows .NET Framework C# compiler was not found.' }
$frameworkDirectory = Split-Path -Parent $compiler
$webExtensions = Join-Path $frameworkDirectory 'System.Web.Extensions.dll'
if (-not (Test-Path -LiteralPath $webExtensions -PathType Leaf)) { throw "System.Web.Extensions.dll was not found: $webExtensions" }
$outputDirectory = Split-Path -Parent $OutputPath
New-Item -ItemType Directory -Force -Path $outputDirectory | Out-Null
$arguments = @(
    '/nologo', '/target:winexe', '/optimize+', '/platform:anycpu', "/out:$OutputPath",
    "/resource:$scriptPath,NearCast.InvokeNearCastMdnsDiagnostics.ps1",
    '/reference:System.dll', '/reference:System.Core.dll', '/reference:System.Drawing.dll',
    '/reference:System.Windows.Forms.dll', "/reference:$webExtensions", $sourcePath
)
Write-Host 'Compiling NearCast mDNS Diagnostics...'
& $compiler @arguments
if ($LASTEXITCODE -ne 0) { throw "C# compiler failed with exit code $LASTEXITCODE." }
if (-not (Test-Path -LiteralPath $OutputPath -PathType Leaf)) { throw "Compiler did not create: $OutputPath" }
$item = Get-Item -LiteralPath $OutputPath
Write-Host ("Created: {0}" -f $item.FullName)
Write-Host ("Size:    {0} bytes" -f $item.Length)
Write-Host ("SHA256:  {0}" -f (Get-FileHash -LiteralPath $OutputPath -Algorithm SHA256).Hash)
