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
    # A simulated signer changes bytes inside the transport. The final
    # package must come from those bytes rather than the unsigned tool ZIP.
    $signedStage = Join-Path $stage 'simulated-signer'
    Expand-Archive -LiteralPath $legacyZip -DestinationPath $signedStage
    $toolSourceRoot = Join-Path $signedStage '_nearcast-tools'
    Add-Content -LiteralPath (Join-Path $toolSourceRoot 'NearHub Cast Debugger.exe') -Value 'Simulated signature fixture'
    $signedDraft = Join-Path $stage 'signed-fixture.zip'
    [IO.Compression.ZipFile]::CreateFromDirectory($signedStage, $signedDraft)
    Move-Item -LiteralPath $signedDraft -Destination $legacyZip -Force
    $signedHash = (Get-FileHash -LiteralPath $legacyZip).Hash
    Set-Content -LiteralPath "$legacyZip.sha256" -Value "$signedHash  $legacyName.zip" -Encoding ASCII
    & $archiveTool -Tag $tag -ArtifactRoot $stage -Stage Publish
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
