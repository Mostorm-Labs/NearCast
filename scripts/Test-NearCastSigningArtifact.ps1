$ErrorActionPreference = 'Stop'

$download = Join-Path $PSScriptRoot 'Get-NearCastSigningArtifact.ps1'
$root = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$fixture = Join-Path $root ('nearcast-signing-artifact-test-' + [guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $fixture
$oldToken = $env:GH_TOKEN
try {
    $env:GH_TOKEN = $null
    $archive = Join-Path $fixture 'existing.zip'
    [IO.File]::WriteAllBytes($archive, [byte[]](1,2,3,4,5))
    $digest = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash
    $parameters = @{
        ArtifactId = '123'
        Size = 5
        Sha256 = $digest
        ArchivePath = $archive
    }
    & $download @parameters
    if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $digest) {
        throw 'A verified existing archive must be reused intact.'
    }
    $parameters.Sha256 = '0' * 64
    $rejected = $false
    try {
        & $download @parameters
    } catch {
        $rejected = $_.Exception.Message -match 'read-only GitHub artifact token'
    }
    if (!$rejected) { throw 'A same-size file with a different digest must never be accepted.' }
    if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $digest) {
        throw 'An unsuccessful fetch must leave the existing file intact.'
    }
    Write-Host 'Signing artifact verified-cache and checksum rejection tests passed.'
} finally {
    $env:GH_TOKEN = $oldToken
    if ([IO.Path]::GetDirectoryName($fixture) -eq $root.TrimEnd('\','/')) {
        Remove-Item -LiteralPath $fixture -Recurse -Force
    }
}
