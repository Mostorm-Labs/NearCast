[CmdletBinding()]
param([string]$DestinationRoot = "")
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$lock = Get-Content (Join-Path $repo 'resources/protocol/development-input.json') -Raw | ConvertFrom-Json
$archive = Join-Path $repo $lock.archive
if ((Get-FileHash $archive -Algorithm SHA256).Hash.ToLowerInvariant() -ne $lock.archiveSha256) { throw 'Protocol archive hash mismatch' }
if (!$DestinationRoot) { $DestinationRoot = Join-Path $repo ('build-inputs/axtp-' + $lock.snapshotSha256.Substring(0,12)) }
if (Test-Path $DestinationRoot) {
    # Never merge into a stale or externally edited input. Verification below is strict.
    if (!(Test-Path (Join-Path $DestinationRoot '.axtp-local-snapshot.json'))) { throw 'Protocol destination is occupied' }
} else { Expand-Archive -LiteralPath $archive -DestinationPath $DestinationRoot }
$env:AXTP_SPEC_PATH = (Resolve-Path $DestinationRoot).Path
$env:AXTP_SPEC_SOURCE_MODE = 'local-development'
node (Join-Path $repo 'third_party/axent/third_party/axtp-cpp-runtime/devtools/scripts/axtp-spec-input.mjs')
if ($LASTEXITCODE -ne 0) { throw 'Development protocol fingerprint verification failed' }
if ($env:GITHUB_ENV) {
    "AXTP_SPEC_PATH=$env:AXTP_SPEC_PATH" | Out-File $env:GITHUB_ENV -Append -Encoding utf8
    'AXTP_SPEC_SOURCE_MODE=local-development' | Out-File $env:GITHUB_ENV -Append -Encoding utf8
}
Write-Host 'Verified unpublished development protocol input. Formal release lock is unchanged; it is not a release-spec validation.'
