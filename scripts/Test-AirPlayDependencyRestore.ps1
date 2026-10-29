[CmdletBinding()]
param(
    [string]$BonjourInstallerPath = ''
)

$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($BonjourInstallerPath)) {
    $BonjourInstallerPath = Join-Path $PSScriptRoot '../third_party/prebuilt/airplay/bonjour/Bonjour64.msi'
}
$installer = (Resolve-Path -LiteralPath $BonjourInstallerPath).ProviderPath
$restoreScript = Join-Path $PSScriptRoot 'Restore-AirPlayDependencies.ps1'
$parseErrors = $null
$tokens = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile($restoreScript, [ref]$tokens, [ref]$parseErrors)
if ($parseErrors.Count -ne 0) { throw 'Dependency restore script contains parse errors.' }
foreach ($functionName in @('Release-ComObject', 'Test-AirPlayDepsReady', 'Test-GStreamerFeatureRegistered')) {
    $functionAst = $ast.Find({
        param($node)
        $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $functionName
    }, $false)
    if ($null -eq $functionAst) { throw "Missing dependency check: $functionName" }
    . ([scriptblock]::Create($functionAst.Extent.Text))
}

$testRoot = Join-Path ([System.IO.Path]::GetTempPath()) ('nearcast-deps-lock-test-' + [guid]::NewGuid().ToString('N'))
$testRoot = [System.IO.Path]::GetFullPath($testRoot)
$bonjourRoot = Join-Path $testRoot 'bonjour'
$testMsi = Join-Path $bonjourRoot 'Bonjour64.msi'
$null = New-Item -ItemType Directory -Path $bonjourRoot -Force
try {
    Copy-Item -LiteralPath $installer -Destination $testMsi
    # A checked-out tree can contain Bonjour while the SDK is still missing.
    # The restore path must be able to replace that MSI after checking it.
    if (Test-AirPlayDepsReady -Root $testRoot) { throw 'Incomplete dependency tree was accepted.' }
    $stream = [System.IO.File]::Open($testMsi, [System.IO.FileMode]::Open,
        [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None)
    $stream.Dispose()
    Remove-Item -LiteralPath $testMsi -Force

    # Opening an invalid MSI must also release any partially created objects.
    Set-Content -LiteralPath $testMsi -Value 'invalid MSI' -Encoding ASCII
    if (Test-AirPlayDepsReady -Root $testRoot) { throw 'Invalid MSI dependency tree was accepted.' }
    $stream = [System.IO.File]::Open($testMsi, [System.IO.FileMode]::Open,
        [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None)
    $stream.Dispose()
    Remove-Item -LiteralPath $testMsi -Force
} finally {
    $tempPrefix = [System.IO.Path]::GetFullPath([System.IO.Path]::GetTempPath()).TrimEnd('\', '/') + [System.IO.Path]::DirectorySeparatorChar
    if (-not $testRoot.StartsWith($tempPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw 'Refusing to clean a test directory outside the temporary root.'
    }
    Remove-Item -LiteralPath $testRoot -Recurse -Force
}
Write-Host 'AirPlay dependency readiness checks release MSI file handles.'
