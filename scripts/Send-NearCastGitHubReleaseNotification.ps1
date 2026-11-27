[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

function Read-ReleaseHistory([string]$Route, [string]$Projection) {
    $rows = & gh api --paginate $Route --jq $Projection
    if ($LASTEXITCODE -ne 0) { throw 'Could not read the GitHub release history for the WeCom notification.' }
    foreach ($row in $rows) { $row | ConvertFrom-Json }
}

function Find-PreviousRelease([version]$Current) {
    $releases = Read-ReleaseHistory 'repos/Mostorm-Labs/NearCast/releases?per_page=100' `
        '.[] | {tag_name, draft, prerelease, published_at} | @json'
    $previous = $null
    foreach ($release in $releases) {
        if ($release.draft -ne $false -or $release.prerelease -ne $false -or !$release.published_at -or
            $release.tag_name -cnotmatch '\Av[0-9]+\.[0-9]+\.[0-9]+(?:\.[0-9]+)?\z') { continue }
        [version]$candidate = $null
        if ([version]::TryParse($release.tag_name.Substring(1), [ref]$candidate) -and
            $candidate -lt $Current -and (!$previous -or $candidate -gt $previous)) {
            $previous = $candidate
        }
    }
    return $previous
}

function Format-ReleaseChange([string]$Text) {
    $text = $Text -replace '\[([^\]]+)\]\(https?://[^)]+\)', '$1'
    $text = $text -replace 'https?://\S+|<[^>]+>', ''
    $text = $text -replace '^\s*(?:feat|fix|perf|refactor|ci|build|chore|test|docs)(?:\([^)]+\))?!?:\s*', ''
    $text = $text -replace '\(\s*(?:(?:PR|pull request)\s*#?|#)\s*\d+\s*\)', ''
    $text = $text -replace '\b(?:PRs?|pull requests?)\b(?:\s*#?\d+)?|#\d+|\bcommit\s+[0-9a-f]{7,40}\b', ''
    $text = $text -replace '\s+by\s+@[A-Za-z0-9_.-]+|(?<![\w/.-])@[A-Za-z0-9_.-]+', ''
    $text = $text -replace '[\[\]*<>\p{Cc}]', ' ' -replace '\s+', ' '
    return $text.Trim()
}

function Get-ReleaseChanges([string]$PreviousTag, [string]$Tag) {
    $route = "repos/Mostorm-Labs/NearCast/compare/$PreviousTag...${Tag}?per_page=100"
    $commits = Read-ReleaseHistory $route '.commits[] | {message: .commit.message, merge: (.parents | length > 1)} | @json'
    $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($commit in $commits) {
        if ($commit.merge) { continue }
        $notes = [regex]::Matches($commit.message, '(?im)^Release-Note:[ \t]*(?<text>[^\r\n]+)')
        $descriptions = if ($notes.Count) {
            $notes | ForEach-Object { $_.Groups['text'].Value }
        } else {
            ($commit.message -split '\r?\n', 2)[0]
        }
        foreach ($description in $descriptions) {
            $change = Format-ReleaseChange $description
            if ($change -and $seen.Add($change)) { $change }
        }
    }
}

$releaseUrl = $env:NEARCAST_GITHUB_RELEASE_URL
if ($releaseUrl -cnotmatch '\Ahttps://github\.com/Mostorm-Labs/NearCast/releases/tag/v([0-9]+\.[0-9]+\.[0-9]+\.[0-9]+)\z') {
    throw 'Expected an exact NearCast GitHub Release URL.'
}
$version = $Matches[1]
$key = $env:WECOM_ROBOTS_KEY
if ([string]::IsNullOrWhiteSpace($key)) {
    throw 'WECOM_ROBOTS_KEY is missing for the GitHub release notification.'
}

$tag = "v$version"
$previous = Find-PreviousRelease ([version]$version)
$download = "https://github.com/Mostorm-Labs/NearCast/releases/download/$tag"
$changes = if ($previous) { Get-ReleaseChanges "v$previous" $tag }
if (!$changes) { $changes = if ($previous) { '本次暂无额外更新说明。' } else { '首次正式发布。' } }
$range = if ($previous) { "（$previous → $version）" } else { '' }
$content = @"
**NearHub Cast RX $version 正式发布**

[Windows x64 安装包]($download/NearCast-$version-windows-x64.msi) · [便携包]($download/NearCast-$tag-windows-x64.zip) · [Debugger 工具包]($download/NearCast-Tools-$tag-windows-x64.zip) · [发布页]($releaseUrl)

**本次更新$range**
"@
$footer = "`n- 其余更新见发布页。"
foreach ($change in $changes) {
    $line = "`n- $change"
    if ([Text.Encoding]::UTF8.GetByteCount($content + $line + $footer) -gt 4096) {
        $content += $footer
        break
    }
    $content += $line
}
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
Write-Host $content
