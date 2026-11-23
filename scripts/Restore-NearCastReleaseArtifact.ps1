[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^nearcast-(?:un)?signed-v\d+\.\d+\.\d+\.\d+$')][string]$Name,
    [Parameter(Mandatory)][ValidatePattern('^[1-9][0-9]*$')][string]$RunId,
    [ValidatePattern('^[1-9][0-9]*$')][string]$ArtifactId,
    [Parameter(Mandatory)][string]$Destination
)

$ErrorActionPreference = 'Stop'
if ($env:GITHUB_REPOSITORY -ne 'Mostorm-Labs/NearCast' -or !$env:GH_TOKEN) {
    throw 'The release artifact requires the NearCast workflow and its read-only token.'
}

$gh = (Get-Command gh.exe -ErrorAction SilentlyContinue).Source
if (!$gh) { $gh = Join-Path $env:ProgramFiles 'GitHub CLI/gh.exe' }
function Get-ArtifactMetadata([string]$Suffix) {
    $metadata = & $gh api "repos/$env:GITHUB_REPOSITORY/actions/$Suffix"
    if ($LASTEXITCODE) { throw 'Could not read GitHub release artifact metadata.' }
    return ($metadata | ConvertFrom-Json)
}
if (!$ArtifactId) {
    $matches = @( (Get-ArtifactMetadata "runs/$RunId/artifacts?name=$Name").artifacts |
        Where-Object { $_.name -ceq $Name -and $_.expired -eq $false } )
    if ($matches.Count -ne 1) { throw "Expected one unexpired artifact named $Name." }
    $ArtifactId = [string]$matches[0].id
}
if ($ArtifactId -notmatch '^[1-9][0-9]*$') { throw 'Invalid GitHub artifact ID.' }
$artifact = Get-ArtifactMetadata "artifacts/$ArtifactId"
if ($artifact.name -cne $Name -or $artifact.expired -ne $false -or
    [string]$artifact.workflow_run.id -ne $RunId -or $artifact.digest -cnotmatch '^sha256:[0-9a-f]{64}$') {
    throw 'The artifact does not belong to the validated release run.'
}

$archiveName = "nearcast-$ArtifactId.zip"
$archive = Join-Path $env:RUNNER_TEMP $archiveName
$cache = Join-Path (Join-Path $env:LOCALAPPDATA 'NearCastReleaseCI/signing-artifacts') $archiveName
if (Test-Path -LiteralPath $cache -PathType Leaf) { $archive = $cache }
$download = @{
    ArtifactId = $ArtifactId
    Size = $artifact.size_in_bytes
    Sha256 = $artifact.digest.Substring(7)
    ArchivePath = $archive
}
& (Join-Path $PSScriptRoot 'Get-NearCastSigningArtifact.ps1') @download
Expand-Archive -LiteralPath $archive -DestinationPath $Destination
