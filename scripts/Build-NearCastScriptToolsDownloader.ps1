<#
.SYNOPSIS
Builds the single-file NearCast Tools Manager WinForms executable.

.EXAMPLE
.\scripts\Build-NearCastScriptToolsDownloader.ps1

.EXAMPLE
.\scripts\Build-NearCastScriptToolsDownloader.ps1 -OutputPath '.\dist\NearCast Tools Manager.exe'

.EXAMPLE
.\scripts\Build-NearCastScriptToolsDownloader.ps1 -OutputPath '.\tools\windows\NearCastToolsManager.exe'
#>
[CmdletBinding()]
param(
    [string]$OutputPath = ""
)

$ErrorActionPreference = "Stop"

function Resolve-FullPath {
    param([string]$PathValue)
    return [System.IO.Path]::GetFullPath($PathValue)
}

$repoRoot = Resolve-FullPath (Join-Path $PSScriptRoot "..")
$sourcePath = Join-Path $PSScriptRoot "Download-NearCastScriptTools.Gui.cs"
$launchOptionsPath = Join-Path $PSScriptRoot "NearCast-LaunchOptions.cs"
$embeddedScriptPath = Join-Path $PSScriptRoot "Download-NearCastScriptTools.ps1"
$installScriptPath = Join-Path $PSScriptRoot "Install-LatestNearCast.ps1"
$prerequisiteModulePath = Join-Path $PSScriptRoot "NearCast-InstallPrerequisites.psm1"
$runBatchPath = Join-Path $PSScriptRoot "Run-NearCast.bat"
$diagnosticsScriptPath = Join-Path $PSScriptRoot "Run-nearcast-Diagnostics.ps1"
$stopScriptPath = Join-Path $PSScriptRoot "Stop-NearCast.ps1"
$uploadLogsScriptPath = Join-Path $PSScriptRoot "Upload-NearCastLogs.ps1"
if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    $OutputPath = Join-Path $repoRoot "build\script-tools-downloader\NearCast Tools Manager.exe"
}
$OutputPath = Resolve-FullPath $OutputPath

foreach ($required in @(
    $sourcePath,
    $launchOptionsPath,
    $embeddedScriptPath,
    $installScriptPath,
    $prerequisiteModulePath,
    $runBatchPath,
    $diagnosticsScriptPath,
    $stopScriptPath,
    $uploadLogsScriptPath
)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Required downloader source was not found: $required"
    }
}

$compilerCandidates = @(
    "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe",
    "$env:WINDIR\Microsoft.NET\Framework\v4.0.30319\csc.exe"
)
$compiler = $compilerCandidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
if ([string]::IsNullOrWhiteSpace($compiler)) {
    throw "The Windows .NET Framework C# compiler was not found."
}

$frameworkDirectory = Split-Path -Parent $compiler
$webExtensions = Join-Path $frameworkDirectory "System.Web.Extensions.dll"
if (-not (Test-Path -LiteralPath $webExtensions -PathType Leaf)) {
    throw "System.Web.Extensions.dll was not found next to the C# compiler."
}

$outputDirectory = Split-Path -Parent $OutputPath
New-Item -ItemType Directory -Force -Path $outputDirectory | Out-Null

$arguments = @(
    "/nologo",
    "/target:winexe",
    "/optimize+",
    "/platform:anycpu",
    "/out:$OutputPath",
    "/resource:$embeddedScriptPath,NearCast.DownloadScriptTools.ps1",
    "/resource:$installScriptPath,NearCast.InstallLatest.ps1",
    "/resource:$prerequisiteModulePath,NearCast.InstallPrerequisites.psm1",
    "/resource:$runBatchPath,NearCast.RunNearCast.bat",
    "/resource:$(Join-Path $PSScriptRoot 'Run-NearCast.ps1'),NearCast.RunNearCast.ps1",
    "/resource:$(Join-Path $PSScriptRoot 'nearcast-launch-contract.json'),NearCast.LaunchContract.json",
    "/resource:$diagnosticsScriptPath,NearCast.RunDiagnostics.ps1",
    "/resource:$stopScriptPath,NearCast.StopNearCast.ps1",
    "/resource:$uploadLogsScriptPath,NearCast.UploadNearCastLogs.ps1",
    "/reference:System.dll",
    "/reference:System.Core.dll",
    "/reference:System.IO.Compression.dll",
    "/reference:System.IO.Compression.FileSystem.dll",
    "/reference:System.Drawing.dll",
    "/reference:System.Windows.Forms.dll",
    "/reference:$webExtensions",
    $sourcePath,
    $launchOptionsPath
    (Join-Path $PSScriptRoot "NearCast-VersionedLaunch.cs")
)

Write-Host "Compiling NearCast Tools Manager..."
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
