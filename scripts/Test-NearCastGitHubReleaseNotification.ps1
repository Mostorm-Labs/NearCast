[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$notifier = Join-Path $PSScriptRoot 'Send-NearCastGitHubReleaseNotification.ps1'
$releaseUrl = 'https://github.com/Mostorm-Labs/NearCast/releases/tag/v1.0.13.252'
$testKey = 'fake robot key&value'
$encodedKey = [uri]::EscapeDataString($testKey)
$requests = [Collections.Generic.List[object]]::new()
$robot = @{ Reply = @{ errcode = 0 }; TransportFailure = $false }
$history = @{
    Comparisons = [Collections.Generic.List[string]]::new()
    Releases = @(
        @{ tag_name = 'v1.0.13.252'; draft = $false; prerelease = $false; published_at = '2026-11-27T03:00:00Z' }
        @{ tag_name = 'v1.0.13.251'; draft = $false; prerelease = $true; published_at = '2026-11-27T02:00:00Z' }
        @{ tag_name = 'v1.0.13.250'; draft = $true; prerelease = $false; published_at = $null }
        @{ tag_name = 'v1.0.13.249'; draft = $false; prerelease = $false; published_at = $null }
        @{ tag_name = 'airplay-deps'; draft = $false; prerelease = $false; published_at = '2026-11-27T01:00:00Z' }
        @{ tag_name = 'v1.0.13.247'; draft = $false; prerelease = $false; published_at = '2026-11-26T06:00:00Z' }
        @{ tag_name = 'v1.0.13.248'; draft = $false; prerelease = $false; published_at = '2026-11-26T12:00:00Z' }
    )
    Commits = @(
        @{ message = 'Merge pull request #177'; merge = $true }
        @{ message = "Keep transport alive`n`nRelease-Note: 修复网页投屏手动踢出后仍保持连接的问题。"; merge = $false }
        @{ message = 'fix(receiver): Save the selected view (PR #177) by @fixture https://github.com/Mostorm-Labs/NearCast/pull/177'; merge = $false }
        @{ message = 'fix(receiver): Save the selected view (#178)'; merge = $false }
    )
}

function gh {
    $global:LASTEXITCODE = 0
    if ($args[0] -ne 'api' -or $args[1] -ne '--paginate') { throw 'Expected a read-only GitHub API request.' }
    $route = $args[2]
    if ($route -eq 'repos/Mostorm-Labs/NearCast/releases?per_page=100') {
        $rows = $history.Releases
    } elseif ($route -eq 'repos/Mostorm-Labs/NearCast/compare/v1.0.13.248...v1.0.13.252?per_page=100') {
        $history.Comparisons.Add($route)
        $rows = $history.Commits
    } else {
        throw "Unexpected release history request $route"
    }
    foreach ($row in $rows) { $row | ConvertTo-Json -Compress }
}

function Invoke-RestMethod {
    [CmdletBinding()]
    param([string]$Uri, [string]$Method, [string]$ContentType, [string]$Body,
          [int]$TimeoutSec, [int]$MaximumRedirection)

    $requests.Add(@{ Uri = $Uri; Method = $Method; ContentType = $ContentType; Body = $Body })
    if ($robot.TransportFailure) { throw "Mock request failed at $Uri" }
    return $robot.Reply
}

function Assert-NotificationFailure([string]$ExpectedMessage) {
    try {
        & $notifier
    } catch {
        $message = $_.Exception.Message
        if ($message -notlike $ExpectedMessage -or $message.Contains($testKey) -or $message.Contains($encodedKey)) {
            throw 'The notification failure must report its cause without revealing the robot key.'
        }
        return
    }
    throw 'The notification was reported as successful for an invalid response.'
}

$originalUrl = $env:NEARCAST_GITHUB_RELEASE_URL
$originalKey = $env:WECOM_ROBOTS_KEY
try {
    $env:NEARCAST_GITHUB_RELEASE_URL = $releaseUrl
    $env:WECOM_ROBOTS_KEY = $testKey
    & $notifier 6>$null

    $expectedUri = 'https://qyapi.weixin.qq.com/cgi-bin/webhook/send?key=' + $encodedKey
    if ($requests.Count -ne 1 -or $requests[0].Uri -ne $expectedUri -or $requests[0].Method -ne 'Post' -or
        $requests[0].ContentType -ne 'application/json; charset=utf-8') {
        throw 'Expected one UTF-8 JSON POST to the configured WeCom robot.'
    }
    $payload = $requests[0].Body | ConvertFrom-Json
    if ($payload.msgtype -ne 'markdown' -or !$payload.markdown.content.Contains('NearHub Cast RX 1.0.13.252') -or
        !$payload.markdown.content.Contains($releaseUrl)) {
        throw 'The notice must identify the release version and link to its GitHub page.'
    }
    $content = $payload.markdown.content
    $downloads = 'https://github.com/Mostorm-Labs/NearCast/releases/download/v1.0.13.252'
    foreach ($asset in @(
        'NearCast-1.0.13.252-windows-x64.msi',
        'NearCast-v1.0.13.252-windows-x64.zip',
        'NearCast-Tools-v1.0.13.252-windows-x64.zip'
    )) {
        if (!$content.Contains("$downloads/$asset")) { throw "The notice is missing the direct download for $asset." }
    }
    if ($history.Comparisons.Count -ne 1 -or !$content.Contains('1.0.13.248 → 1.0.13.252') -or
        !$content.Contains('修复网页投屏手动踢出后仍保持连接的问题。') -or
        [regex]::Matches($content, 'Save the selected view').Count -ne 1 -or
        $content -match '(?i)\bPR\b|pull request|/pull/|#\d+|@fixture|Keep transport alive') {
        throw 'Expected a deduplicated changelist for the previous formal version without PR metadata.'
    }

    $history.Commits += @{ message = 'fix: ' + ('长' * 3000); merge = $false }
    & $notifier 6>$null
    $longContent = ($requests[-1].Body | ConvertFrom-Json).markdown.content
    if ([Text.Encoding]::UTF8.GetByteCount($longContent) -gt 4096 -or !$longContent.Contains('其余更新见发布页')) {
        throw 'Long changelists must stay within the WeCom Markdown size limit.'
    }

    $robot.Reply = @{ errcode = 93000 }
    Assert-NotificationFailure '*errcode 93000*'
    $robot.Reply = @{ errmsg = 'Missing status' }
    Assert-NotificationFailure '*invalid error code*'
    $robot.TransportFailure = $true
    Assert-NotificationFailure '*request failed*'
    $requestCount = $requests.Count
    $env:WECOM_ROBOTS_KEY = ''
    Assert-NotificationFailure '*WECOM_ROBOTS_KEY*'
    if ($requests.Count -ne $requestCount) { throw 'An unconfigured robot must not receive a request.' }
} finally {
    $env:NEARCAST_GITHUB_RELEASE_URL = $originalUrl
    $env:WECOM_ROBOTS_KEY = $originalKey
}
Write-Host 'WeCom notice fixture passed download links, release range, changelist, size and response checks.'
