[CmdletBinding()]
param(
    [Parameter(Mandatory)][int]$ProcessId,
    [Parameter(Mandatory)][string]$RuntimePath,
    [Parameter(Mandatory)][int]$SessionId
)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'NearCastRuntimeChecks.psm1')
Assert-NearCastRuntimeHealthy $ProcessId $RuntimePath $SessionId
