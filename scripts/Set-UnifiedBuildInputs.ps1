$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$lock = Get-Content (Join-Path $repo 'resources/dependencies/windows-unified.lock.json') -Raw | ConvertFrom-Json
if ($lock.sha256 -notmatch '^[a-f0-9]{64}$' -or $lock.patchedAudioSha256 -notmatch '^[a-f0-9]{64}$') { throw 'Invalid dependency lock digest' }
$env:NEARCAST_AIRPLAY_DEPS_URL = $lock.url
$env:NEARCAST_AIRPLAY_DEPS_SHA256 = $lock.sha256
$env:NEARCAST_TEST_PATCHED_AUDIO_SHA256 = $lock.patchedAudioSha256.ToUpperInvariant()
if ($env:GITHUB_ENV) {
    "NEARCAST_AIRPLAY_DEPS_URL=$($lock.url)" | Out-File $env:GITHUB_ENV -Append -Encoding utf8
    "NEARCAST_AIRPLAY_DEPS_SHA256=$($lock.sha256)" | Out-File $env:GITHUB_ENV -Append -Encoding utf8
    "NEARCAST_TEST_PATCHED_AUDIO_SHA256=$env:NEARCAST_TEST_PATCHED_AUDIO_SHA256" | Out-File $env:GITHUB_ENV -Append -Encoding utf8
}
& (Join-Path $PSScriptRoot 'Restore-DevelopmentProtocol.ps1')
