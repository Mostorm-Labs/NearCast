[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$releaseUrl = $env:NEARCAST_GITHUB_RELEASE_URL
if ($releaseUrl -cnotmatch '\Ahttps://github\.com/Mostorm-Labs/NearCast/releases/tag/v([0-9]+\.[0-9]+\.[0-9]+\.[0-9]+)\z') {
    throw 'Expected an exact NearCast GitHub Release URL.'
}
$version = $Matches[1]
$key = $env:WECOM_ROBOTS_KEY
if ([string]::IsNullOrWhiteSpace($key)) {
    throw 'WECOM_ROBOTS_KEY is missing for the GitHub release notification.'
}

$content = @"
**NearHub Cast RX $version 正式发布**

[查看发布说明和 Windows 安装包]($releaseUrl)
"@
$payload = @{
    msgtype = 'markdown'
    markdown = @{ content = $content }
} | ConvertTo-Json -Compress
$endpoint = 'https://qyapi.weixin.qq.com/cgi-bin/webhook/send?key=' + [uri]::EscapeDataString($key)
try {
    $reply = Invoke-RestMethod -Uri $endpoint -Method Post -ContentType 'application/json; charset=utf-8' `
        -Body $payload -TimeoutSec 20 -MaximumRedirection 0
} catch {
    # HTTP errors can contain the request URL and its robot key.
    throw 'WeCom webhook request failed for the GitHub release notification.'
}

$errorCode = [string]$reply.errcode
if ($errorCode -notmatch '\A-?[0-9]+\z') {
    throw 'WeCom returned an invalid error code for the GitHub release notification.'
}
if ($errorCode -ne '0') {
    throw "WeCom rejected the GitHub release notification with errcode $errorCode."
}
Write-Host "WeCom accepted the GitHub release notification for v$version."
