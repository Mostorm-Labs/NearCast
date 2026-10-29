[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$scriptPath = Join-Path $PSScriptRoot 'Upload-NearCastLogs.ps1'
$root = Join-Path ([IO.Path]::GetTempPath()) ('nearcast-log-upload-test-' + [guid]::NewGuid().ToString('N'))
$fallbackRoot = Join-Path ([IO.Path]::GetTempPath()) ('nearcast-log-upload-fallback-test-' + [guid]::NewGuid().ToString('N'))
$archivePath = Join-Path ([IO.Path]::GetTempPath()) ('nearcast-log-upload-test-' + [guid]::NewGuid().ToString('N') + '.zip')
$originalLocalAppData = $env:LOCALAPPDATA
New-Item -ItemType Directory -Force -Path $root | Out-Null
try {
    Set-Content -LiteralPath (Join-Path $root 'nearcast-test.log') -Value 'NearCast log upload test.' -Encoding UTF8
    $env:LOCALAPPDATA = $fallbackRoot
    $fallbackLogDirectory = Join-Path $env:LOCALAPPDATA 'nearcast\logs'
    New-Item -ItemType Directory -Force -Path $fallbackLogDirectory | Out-Null
    Set-Content -LiteralPath (Join-Path $fallbackLogDirectory 'nearcast-runtime-test.log') -Value 'NearCast runtime log upload test.' -Encoding UTF8
    @(
        'name=NearCast',
        'packageName=NearCast-v9.8.7-windows-x64',
        'version=v9.8.7',
        'git=0123456'
    ) | Set-Content -LiteralPath (Join-Path $root 'VERSION.txt') -Encoding UTF8
    $json = & $scriptPath -InstallDir $root -DryRun -OutputZip $archivePath -JsonOnly -NoProgress | Out-String
    if ($LASTEXITCODE -ne 0) {
        throw "Upload script dry-run failed with exit code ${LASTEXITCODE}: $json"
    }
    $result = $json.Trim() | ConvertFrom-Json
    if (-not $result.success -or -not $result.dryRun -or $result.fileCount -ne 2 -or
        $result.applicationVersion -ne 'v9.8.7') {
        throw "Unexpected dry-run result: $json"
    }
    if (-not (Test-Path -LiteralPath $archivePath -PathType Leaf)) {
        throw 'Dry-run did not create an archive.'
    }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::OpenRead($archivePath)
    try {
        $names = @($archive.Entries | ForEach-Object { $_.FullName })
        if ($names -notcontains 'manifest.json' -or
            @($names | Where-Object { $_ -match '^\d{3}-install-nearcast-test\.log$' }).Count -ne 1 -or
            @($names | Where-Object { $_ -match '^\d{3}-fallback-nearcast-runtime-test\.log$' }).Count -ne 1) {
            throw "Archive entries are incomplete: $($names -join ', ')"
        }
        $manifestEntry = $archive.GetEntry('manifest.json')
        $reader = New-Object IO.StreamReader($manifestEntry.Open())
        try { $manifest = $reader.ReadToEnd() | ConvertFrom-Json } finally { $reader.Dispose() }
        if ($manifest.applicationVersion -ne 'v9.8.7') {
            throw "Archive manifest contains the wrong application version: $($manifest.applicationVersion)"
        }
    } finally {
        $archive.Dispose()
    }
    if ((Get-Content -LiteralPath $scriptPath -Raw) -match '(?im)^\s*pause\s*$') {
        throw 'Upload PowerShell script unexpectedly contains pause.'
    }
    $uploadScript = Get-Content -LiteralPath $scriptPath -Raw
    foreach ($marker in @(
        "MediaTypeHeaderValue('application/octet-stream')",
        "Add(`$fileContent, 'files', 'blob')",
        "StringContent(`$metadata, [Text.Encoding]::UTF8)",
        '$metadataContent.Headers.ContentType = $null',
        "Read-HttpResponse -Response `$response -Operation 'upload'",
        "Read-HttpResponse -Response `$response -Operation 'feedback'",
        'hardware = [ordered]@{',
        'graphics = @([ordered]@{',
        'displays = @([ordered]@{',
        'timestamp = [string][DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()'
    )) {
        if ($uploadScript.IndexOf($marker, [StringComparison]::Ordinal) -lt 0) {
            throw "Upload script no longer matches the Launcher multipart wire: $marker"
        }
    }
    if ((Get-Content -LiteralPath (Join-Path $PSScriptRoot 'Upload-NearCastLogs.bat') -Raw) -match '(?im)^\s*pause\s*$') {
        throw 'Upload BAT unexpectedly contains pause.'
    }
    # An interrupted launcher can leave a very large number of logs. Verify
    # that the archive includes the newest entries and reports the limit.
    for ($i = 0; $i -lt 1001; $i++) {
        $path = Join-Path $root ('nearcast-volume-{0:D4}.log' -f $i)
        [IO.File]::WriteAllText($path, 'fixture')
        [IO.File]::SetLastWriteTimeUtc($path, [DateTime]::UtcNow.AddDays(-2).AddSeconds($i))
    }
    $json = & $scriptPath -InstallDir $root -DryRun -OutputZip $archivePath -JsonOnly -NoProgress | Out-String
    if ($LASTEXITCODE -ne 0) { throw "Large log collection failed: $json" }
    $result = $json.Trim() | ConvertFrom-Json
    if ($result.fileCount -ne 1000) { throw "Expected 1000 newest logs, got $($result.fileCount)" }
    $archive = [IO.Compression.ZipFile]::OpenRead($archivePath)
    try {
        $reader = New-Object IO.StreamReader($archive.GetEntry('manifest.json').Open())
        try { $manifest = $reader.ReadToEnd() | ConvertFrom-Json } finally { $reader.Dispose() }
        if ($manifest.olderFilesOmittedByCount -ne 3 -or
            @($manifest.files | Where-Object { $_.source -like '*nearcast-volume-0000.log' }).Count -ne 0 -or
            @($manifest.files | Where-Object { $_.source -like '*nearcast-volume-1000.log' }).Count -ne 1) {
            throw 'Newest-log selection or omission count is incorrect.'
        }
    } finally { $archive.Dispose() }
    Write-Host 'NearCast log upload checks passed.'
} finally {
    $env:LOCALAPPDATA = $originalLocalAppData
    Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $fallbackRoot -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $archivePath -Force -ErrorAction SilentlyContinue
}
