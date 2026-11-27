[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$SourceRoot,
    [switch]$ArtifactOnly
)
$ErrorActionPreference = 'Stop'
$SourceRoot = (Resolve-Path -LiteralPath $SourceRoot).Path
$runtime = Join-Path $SourceRoot 'third_party/axent/third_party/axtp-cpp-runtime'
$manifest = Get-Content (Join-Path $runtime 'generated/axtp_generated_manifest.json') -Raw | ConvertFrom-Json
if ($ArtifactOnly -and $manifest.axtpSpec.sourceMode -ceq 'release' -and $manifest.axtpSpec.published -eq $true) {
    & (Join-Path $SourceRoot 'scripts/Set-UnifiedBuildInputs.ps1')
    return
}

$spec = Join-Path $SourceRoot 'third_party/axent/third_party/axtp'
$env:AXTP_SPEC_SOURCE_MODE = 'local-development'
$env:AXTP_SPEC_PATH = $spec
$identityText = & node (Join-Path $runtime 'devtools/scripts/axtp-spec-input.mjs')
if ($LASTEXITCODE -ne 0) { throw 'Development protocol snapshot verification failed' }
$identity = $identityText | ConvertFrom-Json
foreach ($field in @('repository','commit','tag','version','sourceMode','snapshotSha256','published')) {
    if ($null -eq $identity.$field -or $identity.$field -cne $manifest.axtpSpec.$field) { throw "Generated protocol identity mismatch: $field" }
}
if ($identity.sourceMode -ne 'local-development-snapshot' -or $identity.published -ne $false) { throw 'Development release requires an unpublished local snapshot' }
$lock = Get-Content (Join-Path $SourceRoot 'resources/dependencies/windows-unified.lock.json') -Raw | ConvertFrom-Json
if ($lock.sha256 -notmatch '^[a-f0-9]{64}$' -or $lock.patchedAudioSha256 -notmatch '^[a-f0-9]{64}$' -or $lock.url -notmatch '^https://') { throw 'Invalid dependency lock' }
$values = @{
    AXTP_SPEC_SOURCE_MODE = 'local-development'
    AXTP_SPEC_PATH = $spec
    NEARCAST_AIRPLAY_DEPS_URL = $lock.url
    NEARCAST_AIRPLAY_DEPS_SHA256 = $lock.sha256
    NEARCAST_TEST_PATCHED_AUDIO_SHA256 = $lock.patchedAudioSha256.ToUpperInvariant()
}
foreach ($key in $values.Keys) {
    [Environment]::SetEnvironmentVariable($key, $values[$key], 'Process')
    if ($env:GITHUB_ENV) { "$key=$($values[$key])" | Out-File $env:GITHUB_ENV -Append -Encoding utf8 }
}
Write-Host "Verified unpublished development snapshot $($identity.version), SHA256 $($identity.snapshotSha256)"
