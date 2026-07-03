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
  Install-NearCast.bat -local .\NearCast-0.1.52-windows-x64.msi

`-latest` and `-version` download the MSI, log, and result JSON to the current
working directory. `-local` installs the MSI file you specify.

If the installed NearCast version is newer than the target version, the scripts
quietly uninstall the installed copy first, then install the requested MSI.

See Install-NearCast-USAGE.md for detailed bat examples and operational notes.
'@
Set-Content -LiteralPath (Join-Path $toolsRoot "README.txt") -Value $readme -Encoding ASCII

$usage = @'
# NearCast installer tools

Extract `NearCast-vX.Y.Z-installer-tools.zip` to a normal working directory,
for example `C:\NearCastUpgrade`. Do not extract it to
`C:\Program Files\NearCast`, because the NearCast installation directory can be
replaced during install or uninstall.

## Commands

Install a local MSI file:

```bat
Install-NearCast.bat -local .\NearCast-0.1.52-windows-x64.msi
```

List available online versions from Mosapi:

```bat
Install-NearCast.bat -list
Install-NearCast.bat -list -ListLimit 20
```

Download and install the latest online version:

```bat
Install-NearCast.bat -latest
```

Download and install a specific online version:

```bat
Install-NearCast.bat -version 0.1.52
```

## Files written to the current directory

`-latest` and `-version` download the MSI and SHA256 file to the current
directory. The install log and result JSON are also written there.

`-local` installs the MSI path you pass in. Unless you override them with
PowerShell arguments, it writes:

```text
nearcast-upgrade.log
nearcast-upgrade.result.json
```

## Extra arguments

Arguments after the main command are passed to the underlying PowerShell
installer. Common examples:

```bat
Install-NearCast.bat -local .\NearCast-0.1.52-windows-x64.msi -Elevate
Install-NearCast.bat -version 0.1.52 -Elevate
Install-NearCast.bat -latest -JsonOnly
Install-NearCast.bat -local .\NearCast-0.1.52-windows-x64.msi -LogPath .\install.log -ResultPath .\install.result.json
```

## Downgrade behavior

If the installed NearCast version is newer than the target version, the scripts
first close `nearcast.exe`, then quietly uninstall the installed copy through
MSI ProductCode, and finally install the requested MSI. If the pre-uninstall
step fails, the result reason is `DowngradeUninstallFailed` and the exit code is
`6`.

## Exit behavior

The bat file prints the PowerShell exit code and pauses before closing. This is
intended for double-click/manual operation. Automation can call the PowerShell
scripts directly when it does not want the pause.
'@
Set-Content -LiteralPath (Join-Path $toolsRoot "Install-NearCast-USAGE.md") -Value $usage -Encoding UTF8

if (Test-Path -LiteralPath $zipPath) {
    Remove-Item -LiteralPath $zipPath -Force
}
Compress-Archive -Path (Join-Path $toolsRoot "*") -DestinationPath $zipPath -Force
$hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath).Hash
Set-Content -LiteralPath ($zipPath + ".sha256") -Value ("{0}  {1}" -f $hash, (Split-Path -Leaf $zipPath)) -Encoding ASCII

Write-Host "Created $zipPath"
Write-Host "SHA256 $hash"
