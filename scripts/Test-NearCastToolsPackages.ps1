[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$tempRoot = (Get-Item -LiteralPath ([IO.Path]::GetTempPath())).FullName.TrimEnd([IO.Path]::DirectorySeparatorChar)
$stage = [IO.Path]::GetFullPath((Join-Path $tempRoot ('nearcast-tools-test-' + [guid]::NewGuid().ToString('N'))))
if ([IO.Path]::GetDirectoryName($stage) -ne $tempRoot) { throw 'Invalid fixture staging directory.' }
$null = New-Item -ItemType Directory -Path $stage

function Read-PackageEntries([string]$Path) {
    $archive = [IO.Compression.ZipFile]::OpenRead($Path)
    try { @($archive.Entries | Where-Object Name | ForEach-Object { $_.FullName.Replace('\','/') }) }
    finally { $archive.Dispose() }
}

function Write-FixtureArchive([string]$Directory) {
    $zip = "$Directory.zip"
    [IO.Compression.ZipFile]::CreateFromDirectory($Directory, $zip)
    $hash = (Get-FileHash -LiteralPath $zip).Hash
    [IO.File]::WriteAllText("$zip.sha256", "$hash  $([IO.Path]::GetFileName($zip))`n", [Text.Encoding]::ASCII)
}

try {
    $tag = 'v1.2.3.4'
    $legacyName = "NearCast-$tag-script-tools"
    $toolsName = "NearCast-Tools-$tag-windows-x64"
    $legacyZip = Join-Path $stage "$legacyName.zip"
    $toolsZip = Join-Path $stage "$toolsName.zip"
    $scriptOptions = @{OutputRoot=$stage; ReleaseVersion=$tag.Substring(1); PackageName=$legacyName}
    & (Join-Path $PSScriptRoot 'Package-NearCast-ScriptTools.ps1') @scriptOptions
    $initialScripts = @(Read-PackageEntries $legacyZip)
    foreach ($entry in @('Run-NearCast.bat','Run-NearCast.ps1','Run-nearcast-Diagnostics.ps1',
            'Install-NearCast.bat','Stop-NearCast.bat','nearcast-launch-package.json',
            'nearcast-launch-contract.json','automation/Install-LatestNearCast.ps1')) {
        if ($entry -cnotin $initialScripts) { throw "Launcher package is missing $entry." }
    }
    if ($initialScripts -match '(?i)[.](exe|dll|msi)$') { throw 'Launcher script archive contains a binary.' }

    $fakeExe = Join-Path $stage 'packaging-fixture.exe'
    Set-Content -LiteralPath $fakeExe -Value 'Packaging test data. This file is never executed.' -Encoding ASCII
    $toolOptions = @{OutputRoot=$stage; PackageName=$toolsName; ControlPlaneDebuggerExePath=$fakeExe;
        AxtpctlExePath=$fakeExe; PairingToolExePath=$fakeExe}
    & (Join-Path $PSScriptRoot 'Package-NearCast-Tools.ps1') @toolOptions
    $expectedTools = @('NearHub Cast Debugger.exe','axtpctl.exe','axdptool.exe','axdp.dll','NA20-NT10-Tail-Tool.exe','Invoke-NearCastMdnsDiagnostics.ps1','README.txt')
    if (Compare-Object $expectedTools @(Read-PackageEntries $toolsZip) -CaseSensitive) {
        throw 'The independent package does not contain the exact tools and AXDP runtime.'
    }

    $archiveTool = Join-Path $PSScriptRoot 'Update-NearCastToolsSigningArchive.ps1'
    & $archiveTool -Tag $tag -ArtifactRoot $stage -Stage Prepare
    $combined = @(Read-PackageEntries $legacyZip)
    foreach ($entry in $expectedTools) {
        if ("_nearcast-tools/$entry" -cnotin $combined) { throw "Missing signer input: $entry." }
    }
    # Run the release staging and launch validation with simulated Authenticode and WiX output.
    $launcherRoot = Join-Path $stage $legacyName
    $source = (Get-Content -LiteralPath (Join-Path $launcherRoot 'nearcast-launch-package.json') -Raw | ConvertFrom-Json).sourceRevision
    $runtime = Join-Path $stage "NearCast-$tag-windows-x64"
    Copy-Item -LiteralPath $launcherRoot -Destination $runtime -Recurse
    Copy-Item -LiteralPath $fakeExe -Destination (Join-Path $runtime 'nearcast.exe')
    & (Join-Path $PSScriptRoot 'Write-NearCastLaunchPackage.ps1') -PackageRoot $runtime -Version $tag.Substring(1) -SourceRevision $source
    @{sourceCommit=$source; sourceDirty=$false} | ConvertTo-Json |
        Set-Content -LiteralPath (Join-Path $runtime 'build-provenance.json') -Encoding ASCII
    $symbols = "$runtime-symbols"
    $null = New-Item -ItemType Directory -Path $symbols
    $manifest = "executableSha256=$((Get-FileHash -LiteralPath $fakeExe).Hash)"
    Set-Content -LiteralPath (Join-Path $runtime 'VERSION.txt') -Value $manifest -Encoding ASCII
    foreach ($name in 'VERSION.txt', 'SYMBOLS_MANIFEST.txt') {
        Set-Content -LiteralPath (Join-Path $symbols $name) -Value $manifest -Encoding ASCII
    }
    Write-FixtureArchive $runtime
    Write-FixtureArchive $symbols
    Copy-Item -LiteralPath $fakeExe -Destination (Join-Path $stage 'nearcast-app.ico')
    Set-Content -LiteralPath (Join-Path $stage 'release-notes.md') -Value 'Fixture release' -Encoding ASCII

    $fixtureScripts = Join-Path $stage 'signing-fixture'
    $null = New-Item -ItemType Directory -Path $fixtureScripts
    foreach ($name in 'Sign-NearCastRelease.ps1', 'Test-NearCastLaunchPackage.ps1', 'Update-NearCastToolsSigningArchive.ps1') {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination $fixtureScripts
    }
    @'
param([string[]]$Path)
foreach ($file in $Path) {
    Add-Content -LiteralPath $file -Value 'Simulated signature fixture' -Encoding ASCII
}
'@ | Set-Content -LiteralPath (Join-Path $fixtureScripts 'Invoke-NearCastAuthenticode.ps1') -Encoding ASCII
    @'
param([string]$PackageRoot, [string]$OutputRoot, [string]$Version, [string]$IconPath)
Set-Content -LiteralPath (Join-Path $OutputRoot "NearCast-$($Version.Substring(1))-windows-x64.msi") -Value 'Fixture MSI'
'@ | Set-Content -LiteralPath (Join-Path $fixtureScripts 'Build-NearCastMsi.ps1') -Encoding ASCII
    $signedArtifacts = Join-Path $stage 'signed-artifacts'
    $previousRunnerTemp = $env:RUNNER_TEMP
    try {
        $env:RUNNER_TEMP = $stage
        & (Join-Path $fixtureScripts 'Sign-NearCastRelease.ps1') -Tag $tag -SourceCommit $source -InputRoot $stage -OutputRoot $signedArtifacts
    } finally {
        $env:RUNNER_TEMP = $previousRunnerTemp
    }

    $legacyZip = Join-Path $signedArtifacts "$legacyName.zip"
    $toolsZip = Join-Path $signedArtifacts "$toolsName.zip"
    $signedStage = Join-Path $stage 'simulated-signer'
    Expand-Archive -LiteralPath $legacyZip -DestinationPath $signedStage
    $toolSourceRoot = Join-Path $signedStage '_nearcast-tools'
    if (!(Select-String -LiteralPath (Join-Path $toolSourceRoot 'NearHub Cast Debugger.exe') -Pattern 'Simulated signature fixture' -Quiet)) {
        throw 'The release signer did not visit the nested Debugger executable.'
    }
    & $archiveTool -Tag $tag -ArtifactRoot $signedArtifacts -Stage Publish
    if (Compare-Object $initialScripts @(Read-PackageEntries $legacyZip) -CaseSensitive) {
        throw 'Final script bundle changed the legacy archive entries.'
    }
    $expanded = Join-Path $stage 'verified-tools'
    Expand-Archive -LiteralPath $toolsZip -DestinationPath $expanded
    foreach ($entry in $expectedTools) {
        if ((Get-FileHash -LiteralPath (Join-Path $toolSourceRoot $entry)).Hash -ne
            (Get-FileHash -LiteralPath (Join-Path $expanded $entry)).Hash) {
            throw "Splitting the signer artifact changed $entry."
        }
    }
    foreach ($zip in $legacyZip, $toolsZip) {
        $sidecar = [IO.File]::ReadAllText("$zip.sha256")
        if ($sidecar.Contains([char]13) -or !$sidecar.EndsWith([string][char]10)) {
            throw "Release checksum must use LF for Git Bash: $zip."
        }
        $checksum = $sidecar.TrimEnd([char]10)
        if ($checksum -ine "$((Get-FileHash -LiteralPath $zip).Hash)  $([IO.Path]::GetFileName($zip))") {
            throw "Release checksum differs for $zip."
        }
    }
    & (Join-Path $PSScriptRoot 'Test-NearCastLaunchPackage.ps1') -PackageRoot (Join-Path $stage $legacyName) -ToolsArchive $legacyZip

    $destination = Join-Path $stage 'verified-download'
    $fixtureRequests = [Collections.Generic.List[string]]::new()
    $fixtureToolsZip = $toolsZip
    $fixtureCorruptDownload = $false
    function Invoke-WebRequest {
        param([string]$Uri,[string]$OutFile,[switch]$UseBasicParsing,[string]$ErrorAction)
        $fixtureRequests.Add($Uri)
        $base = 'https://github.com/Mostorm-Labs/NearCast/releases/download/v1.2.3.4/NearCast-Tools-v1.2.3.4-windows-x64.zip'
        if ($Uri -ceq "$base.sha256") {
            Copy-Item -LiteralPath "$fixtureToolsZip.sha256" -Destination $OutFile
        } elseif ($Uri -ceq $base) {
            if ($fixtureCorruptDownload) { Set-Content -LiteralPath $OutFile -Value 'Corrupted ZIP' }
            else { Copy-Item -LiteralPath $fixtureToolsZip -Destination $OutFile }
        } else {
            throw "Unexpected download URL $Uri."
        }
    }
    $getTools = Join-Path $PSScriptRoot 'Download-NearCastScriptTools.ps1'
    $downloadOptions = @{Version=$tag; DownloadDir=$destination; GitHubTools=$true; JsonOnly=$true; NoProgress=$true}
    $download = & $getTools @downloadOptions | ConvertFrom-Json
    if (!$download.success -or $download.source -ne 'GitHub' -or
        (Get-FileHash -LiteralPath $download.zipPath).Hash -ne (Get-FileHash -LiteralPath $toolsZip).Hash -or
        $fixtureRequests.Count -ne 2) { throw 'Exact GitHub tool archive download did not verify.' }
    $fixtureCorruptDownload = $true
    try {
        & $getTools @downloadOptions -Force | Out-Null
        throw 'A corrupted tool ZIP was accepted.'
    } catch {
        if ($_.Exception.Message -notmatch 'SHA256 mismatch') { throw }
    }
    if ((Get-FileHash -LiteralPath $download.zipPath).Hash -ne $download.sha256) {
        throw 'A failed download overwrote the previous verified ZIP.'
    }
    Write-Host 'Verified separate Launcher scripts, signer staging, tool bytes and GitHub download checksums.'
} finally {
    Remove-Item -LiteralPath $stage -Recurse -Force
}
