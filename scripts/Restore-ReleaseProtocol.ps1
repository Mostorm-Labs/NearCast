[CmdletBinding()]
param([string]$DestinationRoot = '')
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$runtime = Join-Path $repo 'third_party/axent/third_party/axtp-cpp-runtime'
$manifest = Get-Content (Join-Path $runtime 'generated/axtp_generated_manifest.json') -Raw | ConvertFrom-Json
$spec = $manifest.axtpSpec
if ($spec.sourceMode -ne 'release' -or !$spec.published -or $spec.tag -notmatch '^spec/v[0-9]+\.[0-9]+\.[0-9]+$' -or $spec.commit -notmatch '^[a-f0-9]{40}$' -or $spec.repository -ne 'https://github.com/Mostorm-Labs/axtp') { throw 'Runtime does not identify a valid released AXTP spec' }
if (!$DestinationRoot -and $env:AXTP_SPEC_PATH) { $DestinationRoot = $env:AXTP_SPEC_PATH }
if (!$DestinationRoot) { $DestinationRoot = Join-Path $repo ('build-inputs/axtp-release-' + $spec.commit.Substring(0,12)) }
if (!(Test-Path -LiteralPath $DestinationRoot)) {
    git clone --no-checkout --filter=blob:none $spec.repository $DestinationRoot
    if ($LASTEXITCODE) { throw 'Could not clone AXTP spec' }
    git -C $DestinationRoot fetch --depth 1 origin "refs/tags/$($spec.tag):refs/tags/$($spec.tag)"
    if ($LASTEXITCODE) { throw 'Could not fetch locked AXTP tag' }
    git -C $DestinationRoot checkout --detach $spec.tag
    if ($LASTEXITCODE) { throw 'Could not check out locked AXTP tag' }
}
$env:AXTP_SPEC_PATH = (Resolve-Path -LiteralPath $DestinationRoot).Path
$env:AXTP_SPEC_SOURCE_MODE = 'release'
node (Join-Path $runtime 'devtools/scripts/axtp-spec-input.mjs') --release-only
if ($LASTEXITCODE) { throw 'Released AXTP spec lock verification failed' }
if ($env:GITHUB_ENV) {
    "AXTP_SPEC_PATH=$env:AXTP_SPEC_PATH" | Out-File $env:GITHUB_ENV -Append -Encoding utf8
    'AXTP_SPEC_SOURCE_MODE=release' | Out-File $env:GITHUB_ENV -Append -Encoding utf8
}
Write-Host "Verified released AXTP input $($spec.tag) at $($spec.commit)."
