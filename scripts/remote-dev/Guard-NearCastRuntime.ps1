[CmdletBinding()]
param(
    [Parameter(Mandatory)][int]$ProcessId,
    [Parameter(Mandatory)][string]$RuntimePath,
    [Parameter(Mandatory)][int]$SessionId,
    [Parameter(Mandatory)][string]$Operation
)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'NearCastRuntimeChecks.psm1')
try { Assert-NearCastRuntimeIdle $ProcessId $RuntimePath $SessionId }
catch { throw "NearCast could not confirm an idle receiver for $Operation. $($_.Exception.Message)" }
