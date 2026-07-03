[CmdletBinding()]
param(
    [string]$OutputRoot = "dist",
    [string]$PackageName = "NearCast-installer-tools"
)

$ErrorActionPreference = "Stop"

function Resolve-FullPath {
    param([string]$PathValue)
    return [System.IO.Path]::GetFullPath($PathValue)
}

function Copy-RequiredFile {
    param(
        [string]$Source,
        [string]$Destination
    )

    if (-not (Test-Path -LiteralPath $Source -PathType Leaf)) {
        throw "Required installer tool file was not found: $Source"
    }
    Copy-Item -LiteralPath $Source -Destination $Destination -Force
}

$repoRoot = Resolve-FullPath (Join-Path $PSScriptRoot "..")
$outputRootFull = Resolve-FullPath $OutputRoot
$toolsRoot = Join-Path $outputRootFull $PackageName
$zipPath = Join-Path $outputRootFull ("{0}.zip" -f $PackageName)

if (Test-Path -LiteralPath $toolsRoot) {
    Remove-Item -LiteralPath $toolsRoot -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $toolsRoot | Out-Null
New-Item -ItemType Directory -Force -Path $outputRootFull | Out-Null

foreach ($file in @(
    "Install-NearCast.bat",
    "Install-NearCast.ps1",
    "Install-NearCastMsi.ps1",
    "Install-LatestNearCast.ps1"
)) {
    Copy-RequiredFile -Source (Join-Path $repoRoot "scripts\$file") -Destination (Join-Path $toolsRoot $file)
}

$readme = @'
NearCast installer tools

Extract this zip to a working directory outside the NearCast installation
directory, then run:

  Install-NearCast.bat -list
  Install-NearCast.bat -latest
  Install-NearCast.bat -version 0.1.52
  Install-NearCast.bat -default 0.1.52

`-latest` and `-version` download the MSI, log, and result JSON to the current
working directory. `-default` installs a matching MSI already present in the
current directory.

If the installed NearCast version is newer than the target version, the scripts
quietly uninstall the installed copy first, then install the requested MSI.
'@
Set-Content -LiteralPath (Join-Path $toolsRoot "README.txt") -Value $readme -Encoding ASCII

if (Test-Path -LiteralPath $zipPath) {
    Remove-Item -LiteralPath $zipPath -Force
}
Compress-Archive -Path (Join-Path $toolsRoot "*") -DestinationPath $zipPath -Force
$hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath).Hash
Set-Content -LiteralPath ($zipPath + ".sha256") -Value ("{0}  {1}" -f $hash, (Split-Path -Leaf $zipPath)) -Encoding ASCII

Write-Host "Created $zipPath"
Write-Host "SHA256 $hash"
