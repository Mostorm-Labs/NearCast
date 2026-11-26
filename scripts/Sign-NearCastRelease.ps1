[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^v\d+\.\d+\.\d+\.\d+$')][string]$Tag,
    [Parameter(Mandatory)][ValidatePattern('^[a-f0-9]{40}$')][string]$SourceCommit,
    [Parameter(Mandatory)][string]$InputRoot,
    [Parameter(Mandatory)][string]$OutputRoot
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$version = $Tag.Substring(1)
$runtime = "NearCast-$Tag-windows-x64"
$symbols = "$runtime-symbols"
$tools = "NearCast-$Tag-script-tools"
$sign = Join-Path $PSScriptRoot 'Invoke-NearCastAuthenticode.ps1'
$icon = (Get-Item -LiteralPath (Join-Path $InputRoot 'nearcast-app.ico')).FullName
$temp = if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { [IO.Path]::GetTempPath() }
$tempRoot = (Get-Item -LiteralPath $temp).FullName
$stage = [IO.Path]::GetFullPath((Join-Path $tempRoot ('nearcast-release-' + [guid]::NewGuid())))
if ([IO.Path]::GetDirectoryName($stage) -ne $tempRoot) { throw 'Invalid release staging location.' }

function Write-Checksum([string]$File) {
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $File).Hash
    [IO.File]::WriteAllText("$File.sha256", "$hash  $([IO.Path]::GetFileName($File))`n", [Text.Encoding]::ASCII)
}

New-Item -ItemType Directory -Path $stage | Out-Null
try {
    foreach ($package in $runtime, $tools, $symbols) {
        $zip = Join-Path $InputRoot "$package.zip"
        $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zip).Hash
        $checksum = (Get-Content -LiteralPath "$zip.sha256" -Raw).Trim()
        if ($checksum -ine "$hash  $package.zip") { throw "Checksum mismatch for $package.zip" }
        [IO.Compression.ZipFile]::ExtractToDirectory($zip, (Join-Path $stage $package))
    }

    $packageRoot = Join-Path $stage $runtime
    $toolsRoot = Join-Path $stage $tools
    $symbolsRoot = Join-Path $stage $symbols
    $executable = Join-Path $packageRoot 'nearcast.exe'
    $provenance = Get-Content -LiteralPath (Join-Path $packageRoot 'build-provenance.json') -Raw | ConvertFrom-Json
    $receiptPath = Join-Path $packageRoot 'nearcast-launch-package.json'
    $receipt = Get-Content -LiteralPath $receiptPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $unsignedHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $executable).Hash
    if ($provenance.sourceCommit -ne $SourceCommit -or $provenance.sourceDirty -ne $false -or
        $receipt.packageVersion -ne $version -or $receipt.executableSha256 -ine $unsignedHash) {
        throw 'Package source, version or executable hash differs from the validated release.'
    }

    # The tools archive contains project-built utilities, including nested ones.
    # The runtime archive also contains vendor redistributables below its root.
    $binaries = @(
        Get-ChildItem -LiteralPath $packageRoot -Filter '*.exe' -File
        Get-ChildItem -LiteralPath $toolsRoot -Filter '*.exe' -File -Recurse
    )
    & $sign -Path $binaries.FullName

    $signedHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $executable).Hash
    foreach ($manifest in (Join-Path $packageRoot 'VERSION.txt'),
            (Join-Path $symbolsRoot 'VERSION.txt'), (Join-Path $symbolsRoot 'SYMBOLS_MANIFEST.txt')) {
        $lines = @(Get-Content -LiteralPath $manifest)
        $expected = "executableSha256=$unsignedHash"
        if (@($lines | Where-Object { $_ -ieq $expected }).Count -ne 1) {
            throw "Missing expected executable hash in $manifest"
        }
        $lines -ireplace "=$unsignedHash$", "=$signedHash" | Set-Content -LiteralPath $manifest -Encoding ASCII
    }
    $receipt.executableSha256 = $signedHash.ToLowerInvariant()
    [IO.File]::WriteAllText($receiptPath, ($receipt | ConvertTo-Json -Depth 8), [Text.UTF8Encoding]::new($false))

    New-Item -ItemType Directory -Force -Path $OutputRoot | Out-Null
    foreach ($package in $runtime, $tools, $symbols) {
        $zip = Join-Path $OutputRoot "$package.zip"
        [IO.Compression.ZipFile]::CreateFromDirectory((Join-Path $stage $package), $zip)
        Write-Checksum $zip
    }
    $launcherArchive = Join-Path $OutputRoot "$tools.zip"
    if (Test-Path -LiteralPath (Join-Path $toolsRoot '_nearcast-tools') -PathType Container) {
        # Verify the Launcher layout produced by the same split used at publication.
        Copy-Item -LiteralPath $launcherArchive, "$launcherArchive.sha256" -Destination $stage
        & (Join-Path $PSScriptRoot 'Update-NearCastToolsSigningArchive.ps1') -Tag $Tag -ArtifactRoot $stage -Stage Publish
        $launcherArchive = Join-Path $stage "$tools.zip"
    }
    & (Join-Path $PSScriptRoot 'Test-NearCastLaunchPackage.ps1') -PackageRoot $packageRoot -ToolsArchive $launcherArchive

    & (Join-Path $PSScriptRoot 'Build-NearCastMsi.ps1') -PackageRoot $packageRoot `
        -OutputRoot $OutputRoot -Version $Tag -IconPath $icon
    $msi = Join-Path $OutputRoot "NearCast-$version-windows-x64.msi"
    & $sign -Path $msi
    Write-Checksum $msi
    Copy-Item -LiteralPath (Join-Path $InputRoot 'release-notes.md') -Destination $OutputRoot
} finally {
    Remove-Item -LiteralPath $stage -Recurse -Force
}
