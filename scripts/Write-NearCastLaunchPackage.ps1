[CmdletBinding()]
param([Parameter(Mandatory)][string]$PackageRoot,[Parameter(Mandatory)][string]$Version,[string]$SourceRevision='')
$ErrorActionPreference='Stop'
$files=[ordered]@{}
foreach($name in @('Run-NearCast.bat','Run-NearCast.ps1','Run-nearcast-Diagnostics.ps1','nearcast-launch-contract.json','STARTUP_CONTRACT.md')) {
    $path=Join-Path $PackageRoot $name
    if(!(Test-Path -LiteralPath $path -PathType Leaf)){throw "Missing startup contract file: $name"}
    $files[$name]=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
}
$receipt=[ordered]@{schemaVersion=1;packageVersion=$Version;sourceRevision=$SourceRevision;files=$files}
$contract=Get-Content -LiteralPath (Join-Path $PackageRoot 'nearcast-launch-contract.json') -Raw -Encoding UTF8 | ConvertFrom-Json
if($contract.settingsOwner -eq 'receiver'){$receipt.settingsOwner='receiver'}
if($contract.controlEndpointOwner -eq 'receiver'){$receipt.controlEndpointOwner='receiver'}
$exe=Join-Path $PackageRoot 'nearcast.exe'
if(Test-Path -LiteralPath $exe -PathType Leaf){$receipt.executableSha256=(Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant()}
[IO.File]::WriteAllText((Join-Path $PackageRoot 'nearcast-launch-package.json'),($receipt|ConvertTo-Json -Depth 8),[Text.UTF8Encoding]::new($false))
