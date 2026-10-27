[CmdletBinding()]
param([string]$DependencyRoot=(Join-Path $PSScriptRoot '../third_party/prebuilt/airplay'))
$ErrorActionPreference='Stop'
if($env:GITHUB_ACTIONS -ne 'true' -or !$env:RUNNER_TEMP){throw 'CI-only discovery setup refuses to change services on a developer machine.'}
Import-Module (Join-Path $PSScriptRoot 'NearCast-InstallPrerequisites.psm1') -Force
$before=Get-NearCastBonjourState
Write-Output ('Bonjour before CI setup: '+($before|ConvertTo-Json -Compress))
$root=Join-Path $env:RUNNER_TEMP ('nearcast-discovery-prerequisite-'+[guid]::NewGuid().ToString('N'))
if(!$before.versionSufficient){
    # The enclosing dependency restore verifies the archive's locked SHA256.
    $installer=Join-Path $DependencyRoot 'bonjour/Bonjour64.msi'
    if(!(Test-Path -LiteralPath $installer -PathType Leaf)){throw 'Verified dependency package is missing Bonjour64.msi.'}
    $destination=Join-Path $root 'runtime/bonjour'
    New-Item -ItemType Directory -Path $destination -Force|Out-Null
    Copy-Item -LiteralPath $installer -Destination (Join-Path $destination 'Bonjour64.msi')
}
$result=Install-NearCastBonjourPrerequisite -InstallDir $root
Write-Output ('Bonjour CI setup: '+($result|ConvertTo-Json -Depth 8 -Compress))
if(!$result.success -or !$result.after.running -or !$result.after.versionSufficient){throw 'Bonjour prerequisite is not ready for real DNS-SD integration tests.'}
