$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
function Assert([bool]$condition, [string]$message) { if (-not $condition) { throw $message } }
foreach ($installer in @('scripts/Install-LatestNearCast.ps1', 'scripts/Install-NearCastMsi.ps1')) {
    $file=Join-Path $root $installer; $tokens=$null; $errors=$null
    $ast=[System.Management.Automation.Language.Parser]::ParseFile($file,[ref]$tokens,[ref]$errors)
    if($errors.Count){throw "Parse error: $installer $errors"}
    foreach($name in @('Normalize-Version','Get-VersionFromMsiFileName','ConvertTo-VersionObject','Compare-VersionValues','Test-VersionMatch')) {
        $fn=$ast.Find({param($node) $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $name},$true)
        if(!$fn){throw "Missing $name in $installer"}; . ([scriptblock]::Create($fn.Extent.Text))
    }
    Assert ((Normalize-Version 'v1.0.11.234') -eq '1.0.11.234') "$installer truncates build"
    Assert ((Get-VersionFromMsiFileName 'NearCast-1.0.11.234-windows-x64.msi') -eq '1.0.11.234') "$installer MSI filename"
    Assert ((Compare-VersionValues '1.0.11.234' '1.0.11.233') -gt 0) "$installer build ordering"
    Assert ((Compare-VersionValues '1.0.11' '1.0.11.0') -eq 0) "$installer historical ordering"
    Assert ((Compare-VersionValues '1.0.11.138' '1.0.10') -gt 0) "$installer four-part to historical downgrade ordering"
    Assert ((Compare-VersionValues '1.0.10' '1.0.11.138') -lt 0) "$installer historical to four-part upgrade ordering"
    $exe=@{exists=$true;productVersion='1.0.11.234';fileVersion='1.0.11.234';versionOutput='NearHub Cast 1.0.11.234'}
    Assert ((Test-VersionMatch $exe '1.0.11.234' '').versionMatched) "$installer exact build rejected"
    Assert (-not (Test-VersionMatch $exe '1.0.11.23' '').versionMatched) "$installer accepted a different build"
    $historical=@{exists=$true;productVersion='1.0.10';fileVersion='1.0.10.0';versionOutput='NearCast 1.0.10'}
    Assert ((Test-VersionMatch $historical '1.0.10' '').versionMatched) "$installer historical name/version rejected"
}
$file=Join-Path $root 'scripts/Download-NearCastScriptTools.ps1';$tokens=$null;$errors=$null
$ast=[System.Management.Automation.Language.Parser]::ParseFile($file,[ref]$tokens,[ref]$errors)
foreach($name in @('Normalize-Version','Get-VersionSortKey')) {
    $fn=$ast.Find({param($node) $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $name},$true)
    if(!$fn){throw "Missing downloader function $name"}; . ([scriptblock]::Create($fn.Extent.Text))
}
Assert ((Get-VersionSortKey 'v1.0.11.234') -gt (Get-VersionSortKey '1.0.11.99')) 'Downloader must sort build numerically'
Assert ((Get-VersionSortKey 'v1.0.11') -lt (Get-VersionSortKey '1.0.11.1')) 'Downloader must retain historical versions'
Write-Host 'Four-part installer and downloader version checks passed.'
& (Join-Path $PSScriptRoot 'Test-NearCastBuildCounter.ps1')
if($LASTEXITCODE -ne 0){throw 'Build counter generation checks failed'}
& node --test (Join-Path $PSScriptRoot 'build-version.test.mjs')
if($LASTEXITCODE -ne 0){throw 'Build counter allocation checks failed'}
