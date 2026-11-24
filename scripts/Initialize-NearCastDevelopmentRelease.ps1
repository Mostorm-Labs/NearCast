[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$SourceBranch,
    [Parameter(Mandatory)][string]$SourceCommit,
    [Parameter(Mandatory)][string]$ToolingCommit,
    [switch]$CreateTag,
    [switch]$ValidateOnly
)
$ErrorActionPreference = 'Stop'
function Invoke-GitChecked {
    $result = if ($args[0] -in 'fetch', 'ls-remote') {
        & node (Join-Path $PSScriptRoot 'release-git-read.mjs') @args
    } else {
        & git @args
    }
    if ($LASTEXITCODE -ne 0) { throw "git failed: $($args -join ' ')" }
    return $result
}
if ($env:GITHUB_RUN_ATTEMPT -ne '1') { throw 'Start a new workflow run; do not rerun a release build' }
if ($env:GITHUB_WORKFLOW -ne 'Windows Release') { throw 'Development release requires Windows Release workflow' }
if ($Version -notmatch '^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$') { throw 'Expected X.Y.Z logical version' }
$parts = $Version.Split('.') | ForEach-Object { [uint64]$_ }
if ($parts[0] -gt 255 -or $parts[1] -gt 255 -or $parts[2] -gt 65535) { throw 'Version exceeds Windows Installer limits' }
if ($SourceCommit -notmatch '^[a-f0-9]{40}$' -or $ToolingCommit -notmatch '^[a-f0-9]{40}$') { throw 'Exact source and tooling commits required' }
if ($SourceBranch -ceq 'codex-develop') {
    if ($env:GITHUB_REF -cne 'refs/heads/codex-develop' -or $SourceCommit -cne $ToolingCommit) {
        throw 'A codex-develop prerelease requires dispatch from codex-develop at the exact source commit'
    }
} elseif ($SourceBranch -notmatch '^codex/[A-Za-z0-9][A-Za-z0-9/_-]*$') {
    throw 'Development release requires codex-develop or an explicit codex side branch'
}
Invoke-GitChecked check-ref-format "refs/heads/$SourceBranch" | Out-Null
Invoke-GitChecked fetch origin "+refs/heads/${SourceBranch}:refs/remotes/origin/${SourceBranch}" '+refs/heads/main:refs/remotes/origin/main' --tags | Out-Null
if ((Invoke-GitChecked rev-parse HEAD) -ne $SourceCommit -or (Invoke-GitChecked rev-parse "origin/$SourceBranch") -ne $SourceCommit) { throw 'Release source must be the exact current remote branch tip' }
$sourceChanges=@(Invoke-GitChecked status --porcelain --untracked-files=no -- . ':(exclude)build-version.json')
if ($sourceChanges.Count) { throw "Release source must be clean recursively: $($sourceChanges -join ', ')" }
$toolingRoot = Split-Path $PSScriptRoot -Parent
if ((Invoke-GitChecked -C $toolingRoot rev-parse HEAD) -ne $ToolingCommit -or @(Invoke-GitChecked -C $toolingRoot status --porcelain --untracked-files=no).Count) { throw 'Tooling checkout must match clean workflow commit' }
& git merge-base --is-ancestor $SourceCommit origin/main
if ($LASTEXITCODE -eq 0) { throw 'Use the formal release workflow for main-line source' }
if ($LASTEXITCODE -ne 1) { throw 'Cannot verify source branch ancestry' }
$global:LASTEXITCODE = 0
if ($ValidateOnly) { return }
if ($CreateTag) {
    $reserved = & node (Join-Path $PSScriptRoot 'build-version.mjs') current '' (Get-Location).Path | ConvertFrom-Json
    if ($LASTEXITCODE -ne 0 -or $reserved.logicalVersion -ne $Version -or $env:NEARCAST_RELEASE_VERSION -ne $reserved.display) { throw 'Release counter differs from the built version' }
} else {
    $reserved = & node (Join-Path $PSScriptRoot 'build-version.mjs') reserve $Version (Get-Location).Path | ConvertFrom-Json
    if ($LASTEXITCODE -ne 0 -or $reserved.logicalVersion -ne $Version -or !$reserved.build) {
        throw 'Could not reserve a valid file build counter'
    }
}
$tag = "v$($reserved.display)"
$existing = @(Invoke-GitChecked ls-remote --tags --refs origin 'refs/tags/v*')
$versions = @($existing | ForEach-Object {
    $name = ($_ -split "`t")[-1] -replace '^refs/tags/', ''
    if ($name -match '^v\d+\.\d+\.\d+(?:\.\d+)?$') { [version]$name.Substring(1) }
} | Sort-Object -Descending)
if ($versions.Count -and [version]$tag.Substring(1) -le $versions[0]) { throw 'Release version must exceed all existing release tags' }
if ($existing | Where-Object { $_ -match ('refs/tags/' + [regex]::Escape($tag) + '$') }) { throw "Immutable tag already exists: $tag" }
if ($CreateTag) {
    Invoke-GitChecked config user.name 'github-actions[bot]' | Out-Null
    Invoke-GitChecked config user.email '41898282+github-actions[bot]@users.noreply.github.com' | Out-Null
    Invoke-GitChecked tag -a $tag $SourceCommit -m "Development prerelease $tag; tooling $ToolingCommit; unpublished AXTP R2 snapshot" | Out-Null
    Invoke-GitChecked push origin "refs/tags/$tag" | Out-Null
} else {
    $notes = Join-Path $env:RUNNER_TEMP 'nearcast-development-release-notes.md'
    $sourceSubject = Invoke-GitChecked log -1 --format=%s $SourceCommit
    @"
NearCast $tag development test release (Windows x64).

- Product source: Mostorm-Labs/NearCast@$SourceCommit ($SourceBranch).
- Release tooling: $ToolingCommit. Product source is checked out separately without modification.
- AXTP R2 uses an unpublished, hash-verified development snapshot. This is not a formal protocol release; use matching TX/NA20 firmware.
- Source change at this revision: $sourceSubject.
- Known issue: the original Windows full-screen green-frame / stop-sharing crash has not been proven fixed. Subsequent user retest and automated stress tests passed; diagnostics are included for further investigation.
- For development testing only. Does not replace the latest stable release. Published to Mosapi alpha for matched-client testing.
"@ | Set-Content -LiteralPath $notes -Encoding utf8
    foreach ($line in @("tag=$tag", "notes-path=$notes", 'prerelease=true', 'make-latest=false', 'mosapi-channel=alpha')) {
        $line | Out-File $env:GITHUB_OUTPUT -Append -Encoding utf8
    }
    foreach ($line in @("NEARCAST_RELEASE_VERSION=$($tag.Substring(1))", "NEARCAST_DEVELOPMENT_SOURCE_COMMIT=$SourceCommit", "NEARCAST_RELEASE_TOOLING_COMMIT=$ToolingCommit")) {
        $line | Out-File $env:GITHUB_ENV -Append -Encoding utf8
    }
}
