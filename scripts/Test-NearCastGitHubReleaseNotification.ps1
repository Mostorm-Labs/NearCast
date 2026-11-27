[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$notifier = Join-Path $PSScriptRoot 'Send-NearCastGitHubReleaseNotification.ps1'
$releaseUrl = 'https://github.com/Mostorm-Labs/NearCast/releases/tag/v1.0.13.247'
$testKey = 'fake robot key&value'
$encodedKey = [uri]::EscapeDataString($testKey)
$requests = [Collections.Generic.List[object]]::new()
$robot = @{ Reply = @{ errcode = 0 }; TransportFailure = $false }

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
    if ($payload.msgtype -ne 'markdown' -or !$payload.markdown.content.Contains('NearHub Cast RX 1.0.13.247') -or
        !$payload.markdown.content.Contains($releaseUrl)) {
        throw 'The notice must identify the release version and link to its GitHub page.'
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
Write-Host 'Mock WeCom responses passed success, rejection, transport and missing-key checks.'
