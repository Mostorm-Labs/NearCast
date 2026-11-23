[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^[1-9][0-9]*$')][string]$ArtifactId,
    [Parameter(Mandatory)][ValidateRange(1, 10GB)][long]$Size,
    [Parameter(Mandatory)][ValidatePattern('^[0-9a-fA-F]{64}$')][string]$Sha256,
    [Parameter(Mandatory)][string]$ArchivePath
)

$ErrorActionPreference = 'Stop'
$archive = [IO.Path]::GetFullPath($ArchivePath)
function Test-Length([string]$Path, [long]$Length) {
    $file = Get-Item -LiteralPath $Path -ErrorAction SilentlyContinue
    return ($null -ne $file -and !$file.PSIsContainer -and $file.Length -eq $Length)
}
if ((Test-Length $archive $Size) -and (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ieq $Sha256) {
    Write-Host "Reused GitHub artifact $ArtifactId after verifying its SHA-256."
    return
}
if (!$env:GH_TOKEN -or $env:GH_TOKEN -match '["\\\s]') { throw 'A read-only GitHub artifact token is required.' }
if ($env:GITHUB_REPOSITORY -ne 'Mostorm-Labs/NearCast') { throw 'Unexpected signing artifact repository.' }
$curl = (Get-Command curl.exe -ErrorAction Stop).Source
$uri = "https://api.github.com/repos/$env:GITHUB_REPOSITORY/actions/artifacts/$ArtifactId/zip"
$directHosts = @($env:NO_PROXY,'blob.core.windows.net' | Where-Object { $_ }) -join ','
if ($directHosts -match '["\\\r\n]') { throw 'Invalid NO_PROXY value.' }

$parent = [IO.Path]::GetDirectoryName($archive)
$null = New-Item -ItemType Directory -Path $parent -Force
$scratch = Join-Path $parent ('nearcast-artifact-' + [guid]::NewGuid().ToString('N'))
if ([IO.Path]::GetDirectoryName($scratch) -ne $parent) { throw 'Invalid signing artifact staging directory.' }
$null = New-Item -ItemType Directory -Path $scratch
try {
    $parts = @(for ($offset = 0L; $offset -lt $Size; $offset += 2MB) {
        $length = [Math]::Min(2MB, $Size - $offset)
        [pscustomobject]@{
            Path = Join-Path $scratch "range-$offset"
            Length = $length
            Range = "$offset-$($offset + $length - 1)"
        }
    })
    $configPath = Join-Path $scratch 'curl.conf'
    $remaining = $parts
    for ($attempt = 1; $attempt -le 3 -and $remaining.Count -gt 0; $attempt++) {
        # Each range follows GitHub's expiring redirect. curl drops API authorization
        # when it follows a redirect to a different origin.
        $config = [Collections.Generic.List[string]]::new()
        $config.AddRange([string[]]@('parallel','parallel-immediate','parallel-max = 16'))
        foreach ($part in $remaining) {
            if ($config.Count -gt 3) { $config.Add('next') }
            $config.AddRange([string[]]@(
                'silent','show-error','fail','location','max-redirs = 2',
                'proto = "=https"','proto-redir = "=https"', 'http1.1',
                'connect-timeout = 12','max-time = 150',
                ('header = "Authorization: Bearer ' + $env:GH_TOKEN + '"'),
                'header = "Accept: application/vnd.github+json"',
                ('noproxy = "' + $directHosts + '"'),
                ('range = "' + $part.Range + '"'),
                ('max-filesize = ' + $part.Length),
                ('output = "' + $part.Path.Replace('\','/') + '"'),
                ('url = "' + $uri + '"')
            ))
        }
        [IO.File]::WriteAllLines($configPath,$config,[Text.UTF8Encoding]::new($false))
        $curlExit = & {
            $ErrorActionPreference = 'Continue'
            & $curl --disable --config $configPath 2>$null | Out-Null
            $LASTEXITCODE
        }
        $remaining = @($parts | Where-Object { !(Test-Length $_.Path $_.Length) })
        Write-Host "Artifact $ArtifactId transfer $attempt completed $($parts.Count - $remaining.Count)/$($parts.Count) ranges (curl $curlExit)."
    }
    if ($remaining.Count) { throw "Downloading artifact $ArtifactId left $($remaining.Count) incomplete ranges." }
    $candidate = Join-Path $scratch 'complete.zip'
    $output = [IO.File]::Create($candidate)
    try {
        foreach ($part in $parts) {
            $input = [IO.File]::OpenRead($part.Path)
            try { $input.CopyTo($output) } finally { $input.Dispose() }
        }
    } finally {
        $output.Dispose()
    }
    if (!(Test-Length $candidate $Size) -or (Get-FileHash -LiteralPath $candidate -Algorithm SHA256).Hash -ine $Sha256) {
        throw "SHA-256 verification failed for artifact $ArtifactId."
    }
    if ([IO.File]::Exists($archive)) { [IO.File]::Replace($candidate,$archive,$null) }
    else { [IO.File]::Move($candidate,$archive) }
    Write-Host "Verified GitHub artifact $ArtifactId ($Size bytes, SHA-256 $Sha256)."
} finally {
    Remove-Item -LiteralPath $scratch -Recurse -Force
}
