[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$scriptDir = $PSScriptRoot
$repoRoot = [System.IO.Path]::GetFullPath((Join-Path $scriptDir '..'))

foreach ($bat in @('Install-NearCast.bat', 'InstallRun-NearCast.bat', 'Restart-NearCast.bat', 'Run-NearCast.bat', 'Stop-NearCast.bat', 'Upload-NearCastLogs.bat')) {
    $path = Join-Path $scriptDir $bat
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing script: $bat" }
    $text = Get-Content -LiteralPath $path -Raw
    if ($text -match '(?im)^\s*pause\s*$') { throw "Interactive pause remains in $bat" }
}

$installRun = Get-Content -LiteralPath (Join-Path $scriptDir 'InstallRun-NearCast.ps1') -Raw
foreach ($needle in @("-local", "-latest", "-version", "-list is not valid", "--", "InstallDir", "Run-NearCast.bat")) {
    if ($installRun.IndexOf($needle, [System.StringComparison]::OrdinalIgnoreCase) -lt 0) {
        throw "InstallRun helper is missing required behavior: $needle"
    }
}

$latestInstaller = Get-Command (Join-Path $scriptDir 'Install-LatestNearCast.ps1')
if (-not $latestInstaller.Parameters.ContainsKey('ResultPath')) {
    throw 'Install-LatestNearCast.ps1 must accept ResultPath for InstallRun result propagation.'
}
if (-not $latestInstaller.Parameters.ContainsKey('ProgressEvents')) {
    throw 'Install-LatestNearCast.ps1 must expose the GUI progress event channel.'
}
if (-not $latestInstaller.Parameters.ContainsKey('NoSystemProxy')) {
    throw 'Install-LatestNearCast.ps1 must expose the optional system-proxy bypass.'
}
$toolsDownloader = Get-Command (Join-Path $scriptDir 'Download-NearCastScriptTools.ps1')
if (-not $toolsDownloader.Parameters.ContainsKey('NoSystemProxy')) {
    throw 'Download-NearCastScriptTools.ps1 must expose the optional system-proxy bypass.'
}
$latestInstallerText = Get-Content -LiteralPath (Join-Path $scriptDir 'Install-LatestNearCast.ps1') -Raw
foreach ($needle in @('__NEARCAST_PROGRESS__', 'download-progress', 'download-reused', 'download-ready')) {
    if ($latestInstallerText.IndexOf($needle, [System.StringComparison]::Ordinal) -lt 0) {
        throw "Install-LatestNearCast.ps1 is missing progress protocol behavior: $needle"
    }
}

$prerequisiteModule = Join-Path $scriptDir 'NearCast-InstallPrerequisites.psm1'
if (-not (Test-Path -LiteralPath $prerequisiteModule -PathType Leaf)) {
    throw 'NearCast install prerequisite module is missing.'
}

$airPlayDependencyBuilder = Get-Content -LiteralPath (Join-Path $scriptDir 'New-AirPlayDependencyPackage.ps1') -Raw
foreach ($needle in @(
    'third_party\prebuilt\airplay\bonjour\bonjoursdksetup.exe',
    'bonjourSetupExe',
    'bonjourMinimumVersion',
    'bonjourRuntimeVersion')) {
    if ($airPlayDependencyBuilder.IndexOf($needle, [System.StringComparison]::OrdinalIgnoreCase) -lt 0) {
        throw "AirPlay dependency builder is missing Bonjour build fallback behavior: $needle"
    }
}
$windowsPackager = Get-Content -LiteralPath (Join-Path $scriptDir 'Package-NearCast-Windows.ps1') -Raw
if ($windowsPackager.IndexOf('Copy-DirectoryIfExists -Source $bonjourRoot', [System.StringComparison]::OrdinalIgnoreCase) -ge 0 -or
        $windowsPackager.IndexOf('Copy-FileIfExists -Source $bonjour64Installer', [System.StringComparison]::OrdinalIgnoreCase) -lt 0) {
    throw 'NearCast product packaging must copy the Bonjour MSI files explicitly and exclude bonjoursdksetup.exe.'
}

$packagerPath = Join-Path $scriptDir 'Package-NearCast-Windows.ps1'
$packagerTokens = $null
$packagerParseErrors = $null
$packagerAst = [System.Management.Automation.Language.Parser]::ParseFile(
    $packagerPath,
    [ref]$packagerTokens,
    [ref]$packagerParseErrors)
if ($packagerParseErrors.Count -ne 0) {
    throw "Package-NearCast-Windows.ps1 has PowerShell parse errors: $($packagerParseErrors -join '; ')"
}

$profileFunction = $packagerAst.Find({
    param($node)
    $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
        $node.Name -eq 'Get-UnifiedPresentationGStreamerPackagingProfile'
}, $true)
if ($null -eq $profileFunction) {
    throw 'NearCast product packaging must expose the UnifiedPresentation GStreamer packaging profile.'
}
. ([scriptblock]::Create($profileFunction.Extent.Text))
$unifiedProfile = Get-UnifiedPresentationGStreamerPackagingProfile
$expectedUnifiedFactories = @(
    'appsrc',
    'queue',
    'capsfilter',
    'd3d11compositor',
    'd3d11videosink',
    'audiomixer',
    'audioconvert',
    'audioresample',
    'fakesink'
)
$expectedUnifiedAudioSinks = @('wasapi2sink', 'wasapisink')
if ((@($unifiedProfile.requiredFactories | Sort-Object) -join ',') -ne
        (@($expectedUnifiedFactories | Sort-Object) -join ',')) {
    throw "UnifiedPresentation packaging factories are incomplete: $($unifiedProfile.requiredFactories -join ',')."
}
if ((@($unifiedProfile.audioSinkAnyOf | Sort-Object) -join ',') -ne
        (@($expectedUnifiedAudioSinks | Sort-Object) -join ',')) {
    throw "UnifiedPresentation packaging audio sink alternatives are incomplete: $($unifiedProfile.audioSinkAnyOf -join ',')."
}

$evidenceFunction = $packagerAst.Find({
    param($node)
    $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
        $node.Name -eq 'Add-UnifiedPresentationGStreamerProfileEvidence'
}, $true)
if ($null -eq $evidenceFunction) {
    throw 'NearCast product packaging must validate and record the UnifiedPresentation GStreamer closure.'
}
. ([scriptblock]::Create($evidenceFunction.Extent.Text))
$probeFeatures = @($expectedUnifiedFactories | ForEach-Object {
    [pscustomobject]@{ factory = $_; pluginFile = "gst-$_.dll" }
}) + [pscustomobject]@{ factory = 'wasapisink'; pluginFile = 'gstwasapi.dll' }
$probeManifest = [ordered]@{ features = $probeFeatures }
Add-UnifiedPresentationGStreamerProfileEvidence `
    -Manifest $probeManifest `
    -Profile $unifiedProfile `
    -ProbeName 'script-regression'
if (($probeManifest.unifiedPresentation.requiredFactories -join ',') -ne
        ($expectedUnifiedFactories -join ',') -or
        ($probeManifest.unifiedPresentation.availableAudioSinks -join ',') -ne 'wasapisink') {
    throw 'UnifiedPresentation packaging manifest evidence did not preserve the validated closure.'
}

$missingMixerManifest = [ordered]@{
    features = @($probeFeatures | Where-Object { $_.factory -ne 'audiomixer' })
}
$missingMixerRejected = $false
try {
    Add-UnifiedPresentationGStreamerProfileEvidence `
        -Manifest $missingMixerManifest `
        -Profile $unifiedProfile `
        -ProbeName 'missing-mixer-regression'
} catch {
    $missingMixerRejected = $_.Exception.Message -match 'audiomixer'
}
if (-not $missingMixerRejected) {
    throw 'UnifiedPresentation packaging closure must reject a runtime without audiomixer.'
}

$profileCalls = @($packagerAst.FindAll({
    param($node)
    $node -is [System.Management.Automation.Language.CommandAst] -and
        $node.GetCommandName() -eq 'Get-UnifiedPresentationGStreamerPackagingProfile'
}, $true))
$evidenceCalls = @($packagerAst.FindAll({
    param($node)
    $node -is [System.Management.Automation.Language.CommandAst] -and
        $node.GetCommandName() -eq 'Add-UnifiedPresentationGStreamerProfileEvidence'
}, $true))
if ($profileCalls.Count -lt 1 -or $evidenceCalls.Count -lt 2) {
    throw 'The canonical packager must consume the Unified profile and validate both source and packaged runtimes.'
}

$msiBuilderTestRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-msi-builder-{0}" -f [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $msiBuilderTestRoot | Out-Null
$previousPath = $env:PATH
$previousWixArgsPath = $env:NEARCAST_WIX_TEST_ARGS
try {
    $msiPackageRoot = Join-Path $msiBuilderTestRoot 'package'
    $msiOutputRoot = Join-Path $msiBuilderTestRoot 'output'
    $fakeWixPath = Join-Path $msiBuilderTestRoot 'wix.exe'
    $fakeWixSourcePath = Join-Path $msiBuilderTestRoot 'FakeWix.cs'
    $fakeWixArgsPath = Join-Path $msiBuilderTestRoot 'wix.args'
    $fakeIconPath = Join-Path $msiBuilderTestRoot 'nearcast.ico'
    New-Item -ItemType Directory -Force -Path $msiPackageRoot | Out-Null
    Set-Content -LiteralPath (Join-Path $msiPackageRoot 'nearcast.exe') -Value 'test' -Encoding ASCII
    Set-Content -LiteralPath $fakeIconPath -Value 'test' -Encoding ASCII

    $fakeWixSource = @'
using System;
using System.IO;

public static class FakeWix
{
    public static int Main(string[] args)
    {
        File.WriteAllLines(Environment.GetEnvironmentVariable("NEARCAST_WIX_TEST_ARGS"), args);
        for (int index = 0; index + 1 < args.Length; ++index)
        {
            if (string.Equals(args[index], "-out", StringComparison.OrdinalIgnoreCase))
            {
                string outputPath = Path.GetFullPath(args[index + 1]);
                Directory.CreateDirectory(Path.GetDirectoryName(outputPath));
                File.WriteAllText(outputPath, "fake msi");
                return 0;
            }
        }
        return 2;
    }
}
'@
    Set-Content -LiteralPath $fakeWixSourcePath -Value $fakeWixSource -Encoding UTF8
    $csc = Get-Item -LiteralPath (Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe')
    & $csc.FullName /nologo /nowarn:1668 /target:exe "/out:$fakeWixPath" $fakeWixSourcePath
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $fakeWixPath -PathType Leaf)) {
        throw 'Failed to compile the fake WiX command used by the MSI builder test.'
    }
    $env:PATH = "$msiBuilderTestRoot;$previousPath"
    $env:NEARCAST_WIX_TEST_ARGS = $fakeWixArgsPath

    & powershell.exe `
        -NoProfile `
        -ExecutionPolicy Bypass `
        -File (Join-Path $scriptDir 'Build-NearCastMsi.ps1') `
        -PackageRoot $msiPackageRoot `
        -OutputRoot $msiOutputRoot `
        -Version 0.1.0 `
        -IconPath $fakeIconPath *> $null
    if ($LASTEXITCODE -ne 0) {
        throw "NearCast MSI builder test returned $LASTEXITCODE."
    }

    $wxsPath = Join-Path $msiOutputRoot 'NearCast.generated.wxs'
    [xml]$wxs = Get-Content -LiteralPath $wxsPath -Raw
    $namespaces = New-Object System.Xml.XmlNamespaceManager($wxs.NameTable)
    $namespaces.AddNamespace('wix', 'http://wixtoolset.org/schemas/v4/wxs')
    $namespaces.AddNamespace('firewall', 'http://wixtoolset.org/schemas/v4/wxs/firewall')
    $firewallRules = @($wxs.SelectNodes('//firewall:FirewallException', $namespaces))
    if ($firewallRules.Count -ne 4) {
        throw "NearCast MSI must contain four program rules: TCP and WebRTC UDP for Domain and Private; found $($firewallRules.Count)."
    }
    $profiles = @($firewallRules | ForEach-Object { $_.Protocol + ':' + $_.Profile } | Sort-Object)
    if (($profiles -join ',') -ne 'tcp:domain,tcp:private,udp:domain,udp:private') {
        throw "NearCast MSI requires exactly one of each TCP/UDP Domain/Private pair; found '$($profiles -join ',')'."
    }
    foreach ($rule in $firewallRules) {
        if ($rule.Protocol -notin @('tcp','udp') -or $rule.Outbound -eq 'yes') {
            throw 'NearCast MSI firewall exceptions must be inbound TCP/UDP rules.'
        }
        if ($rule.Scope -ne 'any') {
            throw "NearCast MSI firewall exceptions must accept AirPlay clients from any remote address within the selected network profiles; found scope '$($rule.Scope)'."
        }
        $file = $rule.ParentNode
        if ($file.LocalName -ne 'File' -or [System.IO.Path]::GetFileName([string]$file.Source) -ne 'nearcast.exe') {
            throw 'NearCast MSI firewall exceptions must be owned by the installed nearcast.exe file component.'
        }
    }
    $wxsText = Get-Content -LiteralPath $wxsPath -Raw
    if ($wxsText -match 'Bonjour|mDNSResponder|5353') {
        throw 'NearCast MSI must not manage Bonjour or mDNS firewall rules.'
    }
    $wixArgs = @(Get-Content -LiteralPath $fakeWixArgsPath)
    if ($wixArgs -notcontains 'WixToolset.Firewall.wixext') {
        throw 'NearCast MSI build must load WixToolset.Firewall.wixext.'
    }
    $signingWorkflow = Get-Content -LiteralPath (Join-Path $repoRoot '.github\workflows\windows-sign-release.yml') -Raw
    if ($signingWorkflow.IndexOf('wix extension add -g WixToolset.Firewall.wixext/4.0.5', [System.StringComparison]::Ordinal) -lt 0) {
        throw 'Windows signing workflow must install WixToolset.Firewall.wixext at the pinned WiX version.'
    }
} finally {
    $env:PATH = $previousPath
    if ($null -eq $previousWixArgsPath) {
        Remove-Item Env:NEARCAST_WIX_TEST_ARGS -ErrorAction SilentlyContinue
    } else {
        $env:NEARCAST_WIX_TEST_ARGS = $previousWixArgsPath
    }
    Remove-Item -LiteralPath $msiBuilderTestRoot -Recurse -Force -ErrorAction SilentlyContinue
}

$airPlayDependencyRestore = Get-Content -LiteralPath (Join-Path $scriptDir 'Restore-AirPlayDependencies.ps1') -Raw
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $scriptDir 'Test-AirPlayDependencyRestore.ps1')
if ($LASTEXITCODE -ne 0) {
    throw 'AirPlay dependency restore file-handle regression test failed.'
}
foreach ($needle in @(
    '$view.Execute() | Out-Null',
    '$view.Close() | Out-Null',
    'FinalReleaseComObject',
    'return [bool]$ready')) {
    if ($airPlayDependencyRestore.IndexOf($needle, [System.StringComparison]::Ordinal) -lt 0) {
        throw "AirPlay dependency readiness probe is missing required behavior: $needle"
    }
}

$bonjourRestoreRoot = Join-Path $repoRoot ("build\script-tool-tests\bonjour-restore-lock-{0}" -f [guid]::NewGuid().ToString('N'))
$bonjourDestination = Join-Path $bonjourRestoreRoot 'destination'
$bonjourPayload = Join-Path $bonjourRestoreRoot 'payload'
$bonjourArchive = Join-Path $bonjourRestoreRoot 'payload.zip'
New-Item -ItemType Directory -Force -Path (Join-Path $bonjourDestination 'bonjour') | Out-Null
New-Item -ItemType Directory -Force -Path $bonjourPayload | Out-Null
try {
    $retainedSdk = Join-Path $bonjourDestination 'bonjour\bonjoursdksetup.exe'
    [System.IO.File]::WriteAllBytes($retainedSdk, [byte[]](1, 7, 21, 255))
    Copy-Item `
        -LiteralPath (Join-Path $repoRoot 'third_party\prebuilt\airplay\bonjour\Bonjour64.msi') `
        -Destination (Join-Path $bonjourDestination 'bonjour\Bonjour64.msi') `
        -Force
    Set-Content -LiteralPath (Join-Path $bonjourPayload 'manifest.json') -Value '{}' -Encoding UTF8
    Compress-Archive `
        -Path (Join-Path $bonjourPayload '*') `
        -DestinationPath $bonjourArchive `
        -Force
    $bonjourArchiveSha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $bonjourArchive).Hash

    $restoreStdout = Join-Path $bonjourRestoreRoot 'restore.stdout.txt'
    $restoreStderr = Join-Path $bonjourRestoreRoot 'restore.stderr.txt'
    $restoreHost = (Get-Process -Id $PID).Path
    $restoreProcess = Start-Process `
        -FilePath $restoreHost `
        -ArgumentList @(
            '-NoProfile',
            '-ExecutionPolicy', 'Bypass',
            '-File', (Join-Path $scriptDir 'Restore-AirPlayDependencies.ps1'),
            '-ArchivePath', $bonjourArchive,
            '-DestinationRoot', $bonjourDestination,
            '-Sha256', $bonjourArchiveSha256) `
        -RedirectStandardOutput $restoreStdout `
        -RedirectStandardError $restoreStderr `
        -Wait `
        -PassThru `
        -WindowStyle Hidden
    $restoreOutput = ((Get-Content -LiteralPath $restoreStdout -Raw -ErrorAction SilentlyContinue) +
        (Get-Content -LiteralPath $restoreStderr -Raw -ErrorAction SilentlyContinue))
    $bonjourLockError = 'because it is being used by another process'
    if ($restoreOutput.IndexOf($bonjourLockError, [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
        throw 'Restore-AirPlayDependencies.ps1 retained a Bonjour MSI COM handle while replacing the dependency root.'
    }
    if ($restoreProcess.ExitCode -eq 0 -or
            (Test-Path -LiteralPath (Join-Path $bonjourDestination 'bonjour\Bonjour64.msi') -PathType Leaf)) {
        throw "Restore-AirPlayDependencies.ps1 did not replace the existing Bonjour payload. ExitCode=$($restoreProcess.ExitCode) Output=$restoreOutput"
    }
    if (-not (Test-Path -LiteralPath $retainedSdk -PathType Leaf) -or
        [Convert]::ToBase64String([System.IO.File]::ReadAllBytes($retainedSdk)) -ne 'AQcV/w==') {
        throw 'Dependency replacement must retain the tracked build-only Bonjour SDK, including on validation failure.'
    }
} finally {
    Remove-Item -LiteralPath $bonjourRestoreRoot -Recurse -Force -ErrorAction SilentlyContinue
}
foreach ($installerName in @('Install-NearCastMsi.ps1', 'Install-LatestNearCast.ps1')) {
    $installerText = Get-Content -LiteralPath (Join-Path $scriptDir $installerName) -Raw
    foreach ($needle in @(
        'NearCast-InstallPrerequisites.psm1',
        'Invoke-NearCastInstalledPrerequisites',
        'LegacyStartupFallback',
        'dependencyCheckSkipped',
        'nearCastInstalled',
        'dependenciesReady',
        'bonjour',
        'NearCastInstalledDependencyFailed')) {
        if ($installerText.IndexOf($needle, [System.StringComparison]::Ordinal) -lt 0) {
            throw "$installerName is missing installed dependency behavior: $needle"
        }
    }
}

$compatibilityRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-installer-compatibility-{0}" -f [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $compatibilityRoot | Out-Null
try {
    foreach ($installerName in @('Install-NearCastMsi.ps1', 'Install-LatestNearCast.ps1')) {
        Copy-Item -LiteralPath (Join-Path $scriptDir $installerName) -Destination $compatibilityRoot -Force
    }
    if (Test-Path -LiteralPath (Join-Path $compatibilityRoot 'NearCast-InstallPrerequisites.psm1')) {
        throw 'Compatibility test directory must not contain the prerequisite module.'
    }

    $compatibilityResultPath = Join-Path $compatibilityRoot 'missing-msi.result.json'
    & powershell.exe `
        -NoProfile `
        -ExecutionPolicy Bypass `
        -File (Join-Path $compatibilityRoot 'Install-NearCastMsi.ps1') `
        -MsiPath (Join-Path $compatibilityRoot 'missing.msi') `
        -ResultPath $compatibilityResultPath `
        -JsonOnly *> $null
    if ($LASTEXITCODE -ne 3 -or -not (Test-Path -LiteralPath $compatibilityResultPath -PathType Leaf)) {
        throw 'Module-free local installer did not reach its legacy argument-validation flow.'
    }
    $compatibilityResult = Get-Content -LiteralPath $compatibilityResultPath -Raw | ConvertFrom-Json
    if ($compatibilityResult.reason -ne 'InvalidArguments' -or
            $compatibilityResult.prerequisiteMode -ne 'LegacyStartupFallback' -or
            $compatibilityResult.prerequisiteModuleAvailable -ne $false -or
            $compatibilityResult.dependencyCheckSkipped -ne $false) {
        throw 'Module-free local installer did not report the expected compatibility mode.'
    }
} finally {
    Remove-Item -LiteralPath $compatibilityRoot -Recurse -Force -ErrorAction SilentlyContinue
}

$brokenModuleRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-installer-broken-module-{0}" -f [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $brokenModuleRoot | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $scriptDir 'Install-NearCastMsi.ps1') -Destination $brokenModuleRoot -Force
    Set-Content `
        -LiteralPath (Join-Path $brokenModuleRoot 'NearCast-InstallPrerequisites.psm1') `
        -Value 'function Broken-Module { this is not valid PowerShell' `
        -Encoding UTF8
    $brokenStdout = Join-Path $brokenModuleRoot 'stdout.txt'
    $brokenStderr = Join-Path $brokenModuleRoot 'stderr.txt'
    $brokenProcess = Start-Process `
        -FilePath powershell.exe `
        -ArgumentList @(
            '-NoProfile',
            '-ExecutionPolicy', 'Bypass',
            '-File', (Join-Path $brokenModuleRoot 'Install-NearCastMsi.ps1'),
            '-MsiPath', (Join-Path $brokenModuleRoot 'missing.msi'),
            '-JsonOnly') `
        -RedirectStandardOutput $brokenStdout `
        -RedirectStandardError $brokenStderr `
        -Wait `
        -PassThru `
        -WindowStyle Hidden
    $brokenOutput = ((Get-Content -LiteralPath $brokenStdout -Raw -ErrorAction SilentlyContinue) +
        (Get-Content -LiteralPath $brokenStderr -Raw -ErrorAction SilentlyContinue))
    if ($brokenProcess.ExitCode -eq 0 -or
            $brokenOutput.IndexOf('prerequisite module could not be loaded', [System.StringComparison]::OrdinalIgnoreCase) -lt 0) {
        throw 'A present but invalid prerequisite module must fail instead of using compatibility fallback.'
    }
} finally {
    Remove-Item -LiteralPath $brokenModuleRoot -Recurse -Force -ErrorAction SilentlyContinue
}

$installerDispatcher = Get-Content -LiteralPath (Join-Path $scriptDir 'Install-NearCast.ps1') -Raw
if ($installerDispatcher.IndexOf('$scriptArguments += "-Elevate"', [System.StringComparison]::Ordinal) -lt 0) {
    throw 'Install-NearCast.ps1 must automatically request one elevation for installation commands.'
}

foreach ($versionScriptName in @('Download-NearCastScriptTools.ps1', 'Install-LatestNearCast.ps1')) {
    $versionScript = Get-Content -LiteralPath (Join-Path $scriptDir $versionScriptName) -Raw
    if ($versionScript -match 'filters\[state\]\[\$eq\]=alpha') {
        throw "$versionScriptName must not hard-code the alpha-only Mosapi filter."
    }
    if ($versionScript.IndexOf('Set-MosapiReleaseFilterEndpoint', [System.StringComparison]::Ordinal) -lt 0) {
        throw "$versionScriptName must normalize the Mosapi state filter in the request URL."
    }
    if ($versionScript.IndexOf('ValidateSet("all", "release", "alpha", "beta")', [System.StringComparison]::Ordinal) -lt 0 -or
        $versionScript.IndexOf('ReleaseFilter = "all"', [System.StringComparison]::Ordinal) -lt 0) {
        throw "$versionScriptName must expose the all/release/alpha/beta release filter."
    }
}

$restart = Get-Content -LiteralPath (Join-Path $scriptDir 'Restart-NearCast.ps1') -Raw
if ($restart.IndexOf('Stop-NearCast.ps1', [System.StringComparison]::OrdinalIgnoreCase) -lt 0 -or
    $restart.IndexOf('Run-NearCast.bat', [System.StringComparison]::OrdinalIgnoreCase) -lt 0) {
    throw 'Restart helper does not compose Stop and Run.'
}

function Assert-LinesEqual {
    param([string[]]$Actual, [string[]]$Expected, [string]$Name)
    if (($Actual -join "`n") -ne ($Expected -join "`n")) {
        throw "$Name mismatch. Expected '$($Expected -join '|')', got '$($Actual -join '|')'."
    }
}

$dispatcherRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-installer-dispatcher-{0}" -f [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $dispatcherRoot | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $scriptDir 'Install-NearCast.ps1') -Destination $dispatcherRoot -Force
    foreach ($installerName in @('Install-NearCastMsi.ps1', 'Install-LatestNearCast.ps1')) {
        @'
[CmdletBinding()]
param([Parameter(ValueFromRemainingArguments = $true)][string[]]$Arguments)
Set-Content -LiteralPath $env:NEARCAST_SCRIPT_TEST_DISPATCH_LOG -Value $Arguments -Encoding UTF8
exit 0
'@ | Set-Content -LiteralPath (Join-Path $dispatcherRoot $installerName) -Encoding UTF8
    }
    Set-Content -LiteralPath (Join-Path $dispatcherRoot 'test.msi') -Value 'test' -Encoding ASCII
    $env:NEARCAST_SCRIPT_TEST_DISPATCH_LOG = Join-Path $dispatcherRoot 'dispatch.args'

    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $dispatcherRoot 'Install-NearCast.ps1') -latest *> $null
    if ($LASTEXITCODE -ne 0 -or (Get-Content $env:NEARCAST_SCRIPT_TEST_DISPATCH_LOG) -notcontains '-Elevate') {
        throw 'Latest install did not automatically request elevation.'
    }
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $dispatcherRoot 'Install-NearCast.ps1') -local (Join-Path $dispatcherRoot 'test.msi') *> $null
    if ($LASTEXITCODE -ne 0 -or (Get-Content $env:NEARCAST_SCRIPT_TEST_DISPATCH_LOG) -notcontains '-Elevate') {
        throw 'Local MSI install did not automatically request elevation.'
    }
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $dispatcherRoot 'Install-NearCast.ps1') -latest -DownloadOnly *> $null
    if ($LASTEXITCODE -ne 0 -or (Get-Content $env:NEARCAST_SCRIPT_TEST_DISPATCH_LOG) -contains '-Elevate') {
        throw 'Download-only operation must not request elevation.'
    }
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $dispatcherRoot 'Install-NearCast.ps1') -list *> $null
    if ($LASTEXITCODE -ne 0 -or (Get-Content $env:NEARCAST_SCRIPT_TEST_DISPATCH_LOG) -contains '-Elevate') {
        throw 'Release listing must not request elevation.'
    }
} finally {
    Remove-Item Env:NEARCAST_SCRIPT_TEST_DISPATCH_LOG -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $dispatcherRoot -Recurse -Force -ErrorAction SilentlyContinue
}

$testRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-script-tools-{0}" -f [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $testRoot | Out-Null
try {
    foreach ($file in @('InstallRun-NearCast.bat', 'InstallRun-NearCast.ps1', 'Restart-NearCast.bat', 'Restart-NearCast.ps1')) {
        Copy-Item -LiteralPath (Join-Path $scriptDir $file) -Destination $testRoot -Force
    }

    @'
[CmdletBinding()]
param([Parameter(ValueFromRemainingArguments = $true)][string[]]$Arguments)
Set-Content -LiteralPath $env:NEARCAST_SCRIPT_TEST_INSTALL_LOG -Value $Arguments -Encoding UTF8
exit [int]$env:NEARCAST_SCRIPT_TEST_INSTALL_EXIT
'@ | Set-Content -LiteralPath (Join-Path $testRoot 'Install-NearCast.ps1') -Encoding UTF8

    @'
[CmdletBinding()]
param()
exit [int]$env:NEARCAST_SCRIPT_TEST_STOP_EXIT
'@ | Set-Content -LiteralPath (Join-Path $testRoot 'Stop-NearCast.ps1') -Encoding UTF8

    @'
@echo off
setlocal EnableExtensions
if exist "%NEARCAST_SCRIPT_TEST_RUN_LOG%" del /q "%NEARCAST_SCRIPT_TEST_RUN_LOG%"
:write
if "%~1"=="" goto :done
>>"%NEARCAST_SCRIPT_TEST_RUN_LOG%" echo(%~1
shift
goto :write
:done
exit /b %NEARCAST_SCRIPT_TEST_RUN_EXIT%
'@ | Set-Content -LiteralPath (Join-Path $testRoot 'Run-NearCast.bat') -Encoding ASCII

    $env:NEARCAST_SCRIPT_TEST_INSTALL_LOG = Join-Path $testRoot 'install.args'
    $env:NEARCAST_SCRIPT_TEST_RUN_LOG = Join-Path $testRoot 'run.args'
    $env:NEARCAST_SCRIPT_TEST_INSTALL_EXIT = '0'
    $env:NEARCAST_SCRIPT_TEST_RUN_EXIT = '0'
    $env:NEARCAST_SCRIPT_TEST_STOP_EXIT = '0'

    Push-Location $testRoot
    try {
        & cmd.exe /d /c 'InstallRun-NearCast.bat -latest -InstallDir "C:\NearCast Test" -Elevate -- --airplay-name "Room A"' *> $null
        if ($LASTEXITCODE -ne 0) { throw "InstallRun success case returned $LASTEXITCODE." }
        Assert-LinesEqual (Get-Content $env:NEARCAST_SCRIPT_TEST_RUN_LOG) @('-r', '-path', 'C:\NearCast Test', '--airplay-name', 'Room A') 'InstallRun mapped path'

        & cmd.exe /d /c 'InstallRun-NearCast.bat -latest -InstallDir C:\Install -- -d -path C:\Explicit --source hid' *> $null
        if ($LASTEXITCODE -ne 0) { throw "InstallRun explicit path case returned $LASTEXITCODE." }
        Assert-LinesEqual (Get-Content $env:NEARCAST_SCRIPT_TEST_RUN_LOG) @('-d', '-path', 'C:\Explicit', '--source', 'hid') 'InstallRun explicit path'

        $env:NEARCAST_SCRIPT_TEST_INSTALL_EXIT = '7'
        Remove-Item -LiteralPath $env:NEARCAST_SCRIPT_TEST_RUN_LOG -Force -ErrorAction SilentlyContinue
        & cmd.exe /d /c 'InstallRun-NearCast.bat -latest -- --airplay-name Room' *> $null
        if ($LASTEXITCODE -ne 7 -or (Test-Path -LiteralPath $env:NEARCAST_SCRIPT_TEST_RUN_LOG)) {
            throw 'InstallRun did not preserve the install failure exit code or incorrectly started NearCast.'
        }

        $env:NEARCAST_SCRIPT_TEST_INSTALL_EXIT = '0'
        & cmd.exe /d /c 'Restart-NearCast.bat' *> $null
        if ($LASTEXITCODE -ne 0) { throw "Restart success case returned $LASTEXITCODE." }
        Assert-LinesEqual (Get-Content $env:NEARCAST_SCRIPT_TEST_RUN_LOG) @('-r') 'Restart default mode'

        $env:NEARCAST_SCRIPT_TEST_STOP_EXIT = '9'
        Remove-Item -LiteralPath $env:NEARCAST_SCRIPT_TEST_RUN_LOG -Force -ErrorAction SilentlyContinue
        & cmd.exe /d /c 'Restart-NearCast.bat --airplay-name Room' *> $null
        if ($LASTEXITCODE -ne 9 -or (Test-Path -LiteralPath $env:NEARCAST_SCRIPT_TEST_RUN_LOG)) {
            throw 'Restart did not preserve the stop failure exit code or incorrectly started NearCast.'
        }
    } finally {
        Pop-Location
    }
} finally {
    foreach ($name in @(
        'NEARCAST_SCRIPT_TEST_INSTALL_LOG',
        'NEARCAST_SCRIPT_TEST_RUN_LOG',
        'NEARCAST_SCRIPT_TEST_INSTALL_EXIT',
        'NEARCAST_SCRIPT_TEST_RUN_EXIT',
        'NEARCAST_SCRIPT_TEST_STOP_EXIT'
    )) {
        Remove-Item "Env:$name" -ErrorAction SilentlyContinue
    }
    Remove-Item -LiteralPath $testRoot -Recurse -Force -ErrorAction SilentlyContinue
}

$toolsManager = Join-Path $repoRoot 'tools\windows\NearCastToolsManager.exe'
if (-not (Test-Path -LiteralPath $toolsManager -PathType Leaf)) {
    throw "Missing checked-in NearCast Tools Manager: $toolsManager"
}
$resourceTest = Start-Process `
    -FilePath $toolsManager `
    -ArgumentList '--self-test' `
    -WindowStyle Hidden `
    -Wait `
    -PassThru
if ($resourceTest.ExitCode -ne 0) {
    throw "NearCast Tools Manager embedded-resource self-test returned $($resourceTest.ExitCode)."
}
$environmentTest = Start-Process -FilePath $toolsManager `
    -ArgumentList '--self-test-run-environment' -WindowStyle Hidden -Wait -PassThru
if ($environmentTest.ExitCode -ne 0) {
    throw "NearCast Tools Manager inherited compiler environment self-test returned $($environmentTest.ExitCode)."
}
$runningStatusTest = Start-Process `
    -FilePath $toolsManager `
    -ArgumentList '--self-test-running-status' `
    -WindowStyle Hidden `
    -Wait `
    -PassThru
if ($runningStatusTest.ExitCode -ne 0) {
    throw "NearCast Tools Manager running-status self-test returned $($runningStatusTest.ExitCode)."
}
$downloadProgressTest = Start-Process `
    -FilePath $toolsManager `
    -ArgumentList '--self-test-download-progress' `
    -WindowStyle Hidden `
    -Wait `
    -PassThru
if ($downloadProgressTest.ExitCode -ne 0) {
    throw "NearCast Tools Manager download-progress self-test returned $($downloadProgressTest.ExitCode)."
}
$pairingTool = Join-Path $repoRoot 'tools\windows\na20-nt10-tail-tool\outputs\NA20-NT10-Tail-Tool.exe'
if (-not (Test-Path -LiteralPath $pairingTool -PathType Leaf)) {
    throw "Missing checked-in NA20 to NT10 pairing tool: $pairingTool"
}
$gstreamerDiagnostics = Join-Path $repoRoot 'tools\windows\NearCast-GStreamer-Diagnostics.exe'
if (-not (Test-Path -LiteralPath $gstreamerDiagnostics -PathType Leaf)) {
    throw "Missing checked-in NearCast GStreamer diagnostics tool: $gstreamerDiagnostics"
}
$mdnsDiagnostics = Join-Path $repoRoot 'tools\windows\NearCastMdnsDiagnostics.exe'
if (-not (Test-Path -LiteralPath $mdnsDiagnostics -PathType Leaf)) {
    throw "Missing checked-in NearCast mDNS diagnostics tool: $mdnsDiagnostics"
}
$versionTest = Start-Process `
    -FilePath $toolsManager `
    -ArgumentList '--self-test-installed-version' `
    -WindowStyle Hidden `
    -Wait `
    -PassThru
if ($versionTest.ExitCode -ne 0) {
    throw "NearCast Tools Manager installed-version self-test returned $($versionTest.ExitCode)."
}

Write-Host 'NearCast script tool checks passed.'
exit 0
