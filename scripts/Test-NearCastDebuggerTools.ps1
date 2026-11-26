[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$temp = Join-Path ([IO.Path]::GetTempPath()) ('nearcast-debugger-test-' + [guid]::NewGuid().ToString('N'))
$null = [IO.Directory]::CreateDirectory($temp)
$requestFile = Join-Path $temp 'request.json'
$tool = Join-Path $PSScriptRoot 'Invoke-NearHubCastDebuggerTool.ps1'
$windowsPowerShell = Join-Path $env:SystemRoot 'System32/WindowsPowerShell/v1.0/powershell.exe'

function Invoke-ToolTest([hashtable]$Request) {
    [IO.File]::WriteAllText($requestFile,($Request | ConvertTo-Json -Depth 8),[Text.UTF8Encoding]::new($false))
    $output = & $windowsPowerShell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $tool -RequestPath $requestFile
    if ($LASTEXITCODE -ne 0) {throw "Debugger tool did not return a structured result: $($Request.action)"}
    $output | ConvertFrom-Json
}

$oldLocal = $env:LOCALAPPDATA
$oldSettings = $env:NEARCAST_RX_SETTINGS_FILE
$oldLib = $env:LIB
try {
    $env:LOCALAPPDATA = $temp
    $env:LIB = $null
    $install = Join-Path $temp 'Receiver With Spaces'
    $null = [IO.Directory]::CreateDirectory($install)
    [IO.File]::WriteAllText((Join-Path $install 'nearcast.exe'),'fixture, never launched')
    [IO.File]::WriteAllText((Join-Path $install 'VERSION.txt'),"product=nearcast`nversion=1.2.3.4")
    [IO.File]::WriteAllText((Join-Path $install 'nearcast-fixture.log'),'fixture diagnostic line')
    $env:NEARCAST_RX_SETTINGS_FILE = Join-Path $temp 'settings.json'
    [IO.File]::WriteAllText($env:NEARCAST_RX_SETTINGS_FILE,'{"settingsSchemaVersion":3,"storeRevision":"7","overrides":{"capacity":4,"enabledProtocols":["webcast"]}}')

    $status = Invoke-ToolTest @{action='inspect';target=$install}
    if (!$status.ok -or $status.data.local.version -ne '1.2.3.4' -or $status.data.local.receiverOwnsSettings) {
        throw 'Unmanaged receiver version was not resolved from VERSION.txt.'
    }
    $options = @{Capacity=9;ControlPort=7020}
    $preview = Invoke-ToolTest @{action='planLaunch';target=$install;options=$options;extra='--internal-debug'}
    if (!$preview.ok -or $preview.output -notmatch '--capacity 9' -or $preview.output -notmatch '--internal-debug') {
        throw 'Historical receiver launch options were not retained.'
    }
    $duplicate = Invoke-ToolTest @{action='planLaunch';target=$install;options=$options;extra='--capacity 2'}
    if ($duplicate.ok) {throw 'Free-form arguments must respect the typed launch options.'}

    foreach ($name in 'Run-NearCast.bat','Run-NearCast.ps1','Run-nearcast-Diagnostics.ps1','nearcast-launch-contract.json','STARTUP_CONTRACT.md') {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination $install
    }
    $sourcePath = Join-Path $temp 'LaunchProbe.cs'
    [IO.File]::WriteAllText($sourcePath, @'
using System;
public static class LaunchProbe {
    public static int Main(string[] args) {
        if (args.Length != 1 || args[0] != "--launch-check") return 2;
        Console.WriteLine(@"{""schemaVersion"":1,""valid"":true,""runtimeInitialized"":false,""profile"":""unified"",""settingsPersistence"":true,""settingsStorageState"":""loaded"",""controlPort"":18724,""controlBindAddress"":""0.0.0.0"",""startup"":{""capacity"":4,""enabledProtocols"":[""webcast""],""startupWindowMode"":""windowed""}}");
        return 0;
    }
}
'@)
    $compiler = Join-Path $env:SystemRoot 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
    $executable = Join-Path $install 'nearcast.exe'
    & $compiler /nologo /nowarn:1668 /target:exe "/out:$executable" $sourcePath
    if ($LASTEXITCODE -ne 0) { throw 'Could not compile the read-only receiver fixture.' }
    & (Join-Path $PSScriptRoot 'Write-NearCastLaunchPackage.ps1') -PackageRoot $install -Version '1.2.3.4'
    $settingsHash = (Get-FileHash -LiteralPath $env:NEARCAST_RX_SETTINGS_FILE).Hash
    $managedState = Invoke-ToolTest @{action='inspect';target=$install}
    $startup = $managedState.data.local.launchConfiguration
    if (!$managedState.ok -or $startup.capacity -ne 4 -or $startup.controlPort -ne 18724 -or
        $startup.controlBindAddress -cne '0.0.0.0' -or ($startup.enabledProtocols -join ',') -cne 'webcast' -or
        $startup.settingsFile -ine $env:NEARCAST_RX_SETTINGS_FILE -or
        $settingsHash -cne (Get-FileHash -LiteralPath $env:NEARCAST_RX_SETTINGS_FILE).Hash) {
        throw 'Inspect must show the receiver-resolved startup values without writing its settings.'
    }
    $managed = Invoke-ToolTest @{action='planLaunch';target=$install;options=$options;extra='--internal-debug'}
    if (!$managed.ok -or $managed.output -match '--capacity|--control-' -or $managed.output -notmatch '--internal-debug') {
        throw 'Receiver-owned settings were overridden by a launcher preset.'
    }
    $override = Invoke-ToolTest @{action='planLaunch';target=$install;options=$options;overrideControlEndpoint=$true}
    if (!$override.ok -or $override.output -notmatch '--control-bind 127\.0\.0\.1 --control-port 7020') {
        throw 'The explicit one-time network override was dropped.'
    }
    $receiptPath = Join-Path $install 'nearcast-launch-package.json'
    $receipt = Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json
    $receipt.PSObject.Properties.Remove('controlEndpointOwner')
    [IO.File]::WriteAllText($receiptPath,($receipt | ConvertTo-Json -Depth 8),[Text.UTF8Encoding]::new($false))
    $historicalEndpoint = Invoke-ToolTest @{action='planLaunch';target=$install;options=$options}
    if (!$historicalEndpoint.ok -or $historicalEndpoint.output -match '--capacity' -or
        $historicalEndpoint.output -notmatch '--control-port 7020') {
        throw 'A historical managed receiver lost its launch-time endpoint options.'
    }

    $result = Invoke-ToolTest @{
        action='feedbackArchive';target=$install;directory=$temp;email='test@example.com';message='Local test fixture'
    }
    if (!$result.ok -or !$result.data.result.dryRun -or $result.data.result.fileCount -ne 1 -or $result.data.result.uploadId) {
        throw 'Diagnostic ZIP test did not complete locally.'
    }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::OpenRead($result.data.result.archivePath)
    try {
        if (!$zip.GetEntry('manifest.json') -or !$zip.GetEntry('receiver-settings.json')) {
            throw 'Diagnostic ZIP does not contain the saved receiver preferences.'
        }
    } finally { $zip.Dispose() }

    $missingVersion = Invoke-ToolTest @{action='downloadNearCastTools';target=$install;directory=$temp;version='1.2.3'}
    if ($missingVersion.ok -or $missingVersion.error -notmatch 'four-part version') {
        throw 'NearCast Tools requires an exact GitHub release version.'
    }

    $unsupported = Invoke-ToolTest @{action='arbitraryCommand';target=$install}
    if ($unsupported.ok) {throw 'Unknown operations must be rejected.'}
    Write-Output 'Debugger tool checks passed for local version detection, launch arguments and an offline diagnostic ZIP.'
} finally {
    $env:LOCALAPPDATA = $oldLocal
    $env:NEARCAST_RX_SETTINGS_FILE = $oldSettings
    $env:LIB = $oldLib
    $absolute = [IO.Path]::GetFullPath($temp)
    if ((Split-Path -Parent $absolute).TrimEnd([IO.Path]::DirectorySeparatorChar) -ieq ([IO.Path]::GetTempPath()).TrimEnd([IO.Path]::DirectorySeparatorChar) -and
        [IO.Path]::GetFileName($absolute).StartsWith('nearcast-debugger-test-') -and (Test-Path -LiteralPath $absolute)) {
        Remove-Item -LiteralPath $absolute -Recurse -Force
    }
}
