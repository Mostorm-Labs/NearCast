<#
.SYNOPSIS
Builds the single-file NearCast feedback uploader GUI.

.EXAMPLE
.\scripts\Build-NearCastFeedbackUploader.ps1

.EXAMPLE
.\scripts\Build-NearCastFeedbackUploader.ps1 -OutputPath '.\tools\windows\NearCastFeedbackUploader.exe'
#>
[CmdletBinding()]
param(
    [string]$OutputPath = ''
)

$ErrorActionPreference = 'Stop'
$repoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$sourcePath = Join-Path $PSScriptRoot 'NearCastFeedbackUploader.Gui.cs'
$uploadScriptPath = Join-Path $PSScriptRoot 'Upload-NearCastLogs.ps1'
if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    $OutputPath = Join-Path $repoRoot 'build\feedback-uploader\NearCastFeedbackUploader.exe'
}
$OutputPath = [System.IO.Path]::GetFullPath($OutputPath)

foreach ($required in @($sourcePath, $uploadScriptPath)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Required feedback uploader source was not found: $required"
    }
}

$compiler = @(
    "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe",
    "$env:WINDIR\Microsoft.NET\Framework\v4.0.30319\csc.exe"
) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
if ([string]::IsNullOrWhiteSpace($compiler)) {
    throw 'The Windows .NET Framework C# compiler was not found.'
}

$outputDirectory = Split-Path -Parent $OutputPath
New-Item -ItemType Directory -Force -Path $outputDirectory | Out-Null
$arguments = @(
    '/nologo',
    '/target:winexe',
    '/optimize+',
    '/platform:anycpu',
    "/out:$OutputPath",
    "/resource:$uploadScriptPath,NearCast.UploadNearCastLogs.ps1",
    '/reference:System.dll',
    '/reference:System.Core.dll',
    '/reference:System.Drawing.dll',
    '/reference:System.Windows.Forms.dll',
    $sourcePath
)

Write-Host 'Compiling NearCast Feedback Uploader...'
& $compiler @arguments
if ($LASTEXITCODE -ne 0) { throw "C# compiler failed with exit code $LASTEXITCODE." }
if (-not (Test-Path -LiteralPath $OutputPath -PathType Leaf)) { throw "Compiler did not create: $OutputPath" }
$item = Get-Item -LiteralPath $OutputPath
Write-Host ("Created: {0}" -f $item.FullName)
Write-Host ("Size:    {0} bytes" -f $item.Length)
Write-Host ("SHA256:  {0}" -f (Get-FileHash -LiteralPath $OutputPath -Algorithm SHA256).Hash)
