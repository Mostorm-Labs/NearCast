[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$restoreScript = Join-Path $PSScriptRoot 'Restore-AirPlayDependencies.ps1'
$tokens = $null
$parseErrors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile($restoreScript, [ref]$tokens, [ref]$parseErrors)
if ($parseErrors.Count) { throw 'Dependency restore script contains parse errors.' }
foreach ($functionName in @('Get-CachedAirPlayArchive', 'Assert-AirPlayArchiveSha256')) {
    $definition = $ast.Find({
        param($node)
        $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $functionName
    }, $false)
    if (!$definition) { throw "Missing archive cache implementation: $functionName" }
    . ([scriptblock]::Create($definition.Extent.Text))
}

$tempRoot = (Get-Item -LiteralPath ([IO.Path]::GetTempPath())).FullName.TrimEnd('\', '/')
$testRoot = Join-Path $tempRoot ('nearcast-airplay-cache-test-' + [guid]::NewGuid().ToString('N'))
$cacheRoot = Join-Path $testRoot 'cache'
$null = New-Item -ItemType Directory -Path $cacheRoot
$fixture = Join-Path $testRoot 'download.zip'
$downloads = [Collections.Generic.List[string]]::new()
$download = {
    param($outputPath)
    $downloads.Add($outputPath)
    Copy-Item -LiteralPath $fixture -Destination $outputPath
}

try {
    [IO.File]::WriteAllText($fixture, 'first locked archive')
    $firstHash = (Get-FileHash -LiteralPath $fixture).Hash.ToLowerInvariant()
    $first = Get-CachedAirPlayArchive -CacheRoot $cacheRoot -Sha256 $firstHash -DownloadArchive $download
    if ($downloads.Count -ne 1 -or $first -ne (Join-Path $cacheRoot "$firstHash.zip")) {
        throw 'A cold restore must save the validated archive under its digest.'
    }
    $again = Get-CachedAirPlayArchive -CacheRoot $cacheRoot -Sha256 $firstHash -DownloadArchive $download
    if ($downloads.Count -ne 1 -or $again -ne $first) { throw 'A valid cached archive should skip downloading.' }

    [IO.File]::WriteAllText($first, 'corrupt cache')
    $repaired = Get-CachedAirPlayArchive -CacheRoot $cacheRoot -Sha256 $firstHash -DownloadArchive $download
    if ($downloads.Count -ne 2 -or $repaired -ne $first -or (Get-FileHash -LiteralPath $first).Hash -ne $firstHash) {
        throw 'A corrupt cached archive must be replaced by a verified download.'
    }

    [IO.File]::WriteAllText($fixture, 'next locked archive')
    $nextHash = (Get-FileHash -LiteralPath $fixture).Hash.ToLowerInvariant()
    $next = Get-CachedAirPlayArchive -CacheRoot $cacheRoot -Sha256 $nextHash -DownloadArchive $download
    if ($downloads.Count -ne 3 -or $next -eq $first -or (Get-FileHash -LiteralPath $first).Hash -ne $firstHash) {
        throw 'A change to the lock digest must fetch a separate archive.'
    }

    [IO.File]::WriteAllText($next, 'also corrupt')
    [IO.File]::WriteAllText($fixture, 'wrong download')
    try {
        $null = Get-CachedAirPlayArchive -CacheRoot $cacheRoot -Sha256 $nextHash -DownloadArchive $download
        throw 'A download with a wrong SHA256 was accepted.'
    } catch {
        if ($_.Exception.Message -notlike 'Dependency archive SHA256 mismatch.*') { throw }
    }
    if ($downloads.Count -ne 4 -or (Get-Content -LiteralPath $next -Raw) -ne 'also corrupt' -or
        (Get-ChildItem -LiteralPath $cacheRoot -Filter '*.part')) {
        throw 'A failed download must leave the existing entry untouched and remove its temporary file.'
    }
} finally {
    $fixtureDirectory = Get-Item -LiteralPath $testRoot
    if ($fixtureDirectory.Parent.FullName -ne $tempRoot -or
        ($fixtureDirectory.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'Unexpected path for the AirPlay cache test fixture.'
    }
    Remove-Item -LiteralPath $fixtureDirectory.FullName -Recurse -Force
}
Write-Host 'AirPlay archive cache passed cold, warm, lock change, corruption and invalid-download checks.'
