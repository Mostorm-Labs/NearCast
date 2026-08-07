[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Tag,

    [Parameter(Mandatory = $true)]
    [ValidateSet("main", "side")]
    [string]$Channel,

    [string]$SourceBranch = "main",

    [string]$Remote = "origin"
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

function Invoke-GitCapture {
    param(
        [Parameter(Mandatory = $true)]
        [string[]]$Arguments,

        [int[]]$AllowedExitCodes = @(0)
    )

    $previousErrorActionPreference = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $output = @(& git @Arguments 2>&1)
        $exitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previousErrorActionPreference
    }
    if ($AllowedExitCodes -notcontains $exitCode) {
        $renderedOutput = ($output | ForEach-Object { $_.ToString() }) -join [Environment]::NewLine
        throw "git $($Arguments -join ' ') failed with exit code ${exitCode}:$([Environment]::NewLine)$renderedOutput"
    }

    return [pscustomobject]@{
        ExitCode = $exitCode
        Output = $output
    }
}

$insideWorkTree = Invoke-GitCapture -Arguments @("rev-parse", "--is-inside-work-tree")
if (($insideWorkTree.Output -join "").Trim() -ne "true") {
    throw "Run this validator from a Git worktree."
}

if ($Tag -notmatch '^v(\d+)\.(\d+)\.(\d+)$') {
    throw "Release tag must use the exact vMAJOR.MINOR.PATCH form: $Tag"
}

$requestedVersion = [version]::Parse($Tag.Substring(1))
$patch = [int]$Matches[3]
$expectedParity = if ($Channel -eq "main") { 0 } else { 1 }
if (($patch % 2) -ne $expectedParity) {
    $parityName = if ($Channel -eq "main") { "even" } else { "odd" }
    throw "$Channel releases require an $parityName PATCH value, but $Tag has PATCH=$patch."
}

if ($Channel -eq "main" -and $SourceBranch -ne "main") {
    throw "A main release must use SourceBranch=main."
}
if ($Channel -eq "side" -and $SourceBranch -eq "main") {
    throw "A side release requires an explicitly named non-main SourceBranch."
}

$sourceRef = "refs/remotes/$Remote/$SourceBranch"
$sourceExists = Invoke-GitCapture -Arguments @("show-ref", "--verify", "--quiet", $sourceRef) -AllowedExitCodes @(0, 1)
if ($sourceExists.ExitCode -ne 0) {
    throw "Remote source branch does not exist locally after fetch: $sourceRef"
}

$mainRef = "refs/remotes/$Remote/main"
$mainExists = Invoke-GitCapture -Arguments @("show-ref", "--verify", "--quiet", $mainRef) -AllowedExitCodes @(0, 1)
if ($mainExists.ExitCode -ne 0) {
    throw "Remote main branch does not exist locally after fetch: $mainRef"
}

$targetResult = Invoke-GitCapture -Arguments @("rev-parse", $sourceRef)
$targetCommit = ($targetResult.Output -join "").Trim()
$mainResult = Invoke-GitCapture -Arguments @("rev-parse", $mainRef)
$mainCommit = ($mainResult.Output -join "").Trim()

if ($Channel -eq "side") {
    $ancestry = Invoke-GitCapture -Arguments @("merge-base", "--is-ancestor", $targetCommit, $mainCommit) -AllowedExitCodes @(0, 1)
    if ($ancestry.ExitCode -eq 0) {
        throw "Side-branch target $targetCommit is already contained in $mainRef; release it from main with an even PATCH instead."
    }
}

$localTag = Invoke-GitCapture -Arguments @("show-ref", "--verify", "--quiet", "refs/tags/$Tag") -AllowedExitCodes @(0, 1)
if ($localTag.ExitCode -eq 0) {
    throw "Tag already exists locally: $Tag"
}

$remoteTag = Invoke-GitCapture -Arguments @("ls-remote", "--exit-code", "--tags", $Remote, "refs/tags/$Tag", "refs/tags/$Tag^{}") -AllowedExitCodes @(0, 2)
if ($remoteTag.ExitCode -eq 0) {
    throw "Tag already exists on ${Remote}: $Tag"
}

$remoteTags = Invoke-GitCapture -Arguments @("ls-remote", "--tags", "--refs", $Remote, "refs/tags/v*")
$publishedVersions = @(
    foreach ($line in $remoteTags.Output) {
        $tagName = ($line.ToString() -split "`t")[-1] -replace '^refs/tags/', ''
        if ($tagName -match '^v\d+\.\d+\.\d+$') {
            [pscustomobject]@{
                Tag = $tagName
                Version = [version]::Parse($tagName.Substring(1))
            }
        }
    }
)

$latest = $publishedVersions | Sort-Object Version -Descending | Select-Object -First 1
if ($null -ne $latest -and $requestedVersion -le $latest.Version) {
    throw "Release version $Tag must be greater than the latest remote release tag $($latest.Tag)."
}

Write-Host "NearCast release tag validation passed."
Write-Host "  channel:       $Channel"
Write-Host "  tag:           $Tag"
Write-Host "  source ref:    $sourceRef"
Write-Host "  target commit: $targetCommit"
if ($null -ne $latest) {
    Write-Host "  previous tag:  $($latest.Tag)"
}
