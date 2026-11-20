[CmdletBinding()]
param(
    [string[]]$Arguments = @()
)

$ErrorActionPreference = "Stop"

function Show-Usage {
    Write-Host "NearCast install-and-run helper"
    Write-Host ""
    Write-Host "Usage:"
    Write-Host "  InstallRun-NearCast.bat -local <msi> [install args] -- [NearCast args]"
    Write-Host "  InstallRun-NearCast.bat -latest [install args] -- [NearCast args]"
    Write-Host "  InstallRun-NearCast.bat -version <version> [install args] -- [NearCast args]"
    Write-Host ""
    Write-Host "The separator is optional. The first --xxx, -r, -d, or -path starts NearCast arguments."
    Write-Host "InstallRun-NearCast.bat -latest -Elevate -- --airplay-name Room"
}

function ConvertFrom-RawArguments {
    param([string]$Raw)
    if ([string]::IsNullOrWhiteSpace($Raw)) { return @() }
    $tokens = New-Object System.Collections.Generic.List[string]
    foreach ($match in [regex]::Matches($Raw, '"[^"]*"|[^\s]+')) {
        $token = $match.Value
        if ($token.Length -ge 2 -and $token.StartsWith('"') -and $token.EndsWith('"')) {
            $token = $token.Substring(1, $token.Length - 2)
        }
        $tokens.Add($token)
    }
    return $tokens.ToArray()
}

if ($Arguments.Count -eq 0 -and $env:NEARCAST_INSTALLRUN_ARGUMENTS) {
    $Arguments = ConvertFrom-RawArguments $env:NEARCAST_INSTALLRUN_ARGUMENTS
}

function Test-Name {
    param([string]$Value, [string[]]$Names)
    $normalized = $Value.TrimStart('-', '/')
    foreach ($name in $Names) {
        if ($normalized -ieq $name) { return $true }
    }
    return $false
}

function Find-OptionValue {
    param([string[]]$Values, [string[]]$Names, [string]$Default)
    for ($i = 0; $i -lt $Values.Count; ++$i) {
        if (Test-Name $Values[$i] $Names) {
            if ($i + 1 -ge $Values.Count) { throw "Missing value for $($Values[$i])." }
            return $Values[$i + 1]
        }
    }
    return $Default
}

function Test-HasOption {
    param([string[]]$Values, [string[]]$Names)
    foreach ($value in $Values) {
        if (Test-Name $value $Names) { return $true }
    }
    return $false
}

if ($Arguments.Count -eq 0 -or (Test-Name $Arguments[0] @('h', 'help', '?'))) {
    Show-Usage
    exit $(if ($Arguments.Count -eq 0) { 1 } else { 0 })
}

$command = $Arguments[0]
if (-not (Test-Name $command @('local', 'latest', 'version'))) {
    throw "InstallRun requires -local, -latest, or -version; -list is not valid because there is nothing to run."
}

$installValues = New-Object System.Collections.Generic.List[string]
$runValues = New-Object System.Collections.Generic.List[string]
$runStarted = $false
for ($i = 1; $i -lt $Arguments.Count; ++$i) {
    $value = $Arguments[$i]
    if (-not $runStarted -and $value -eq '--') {
        $runStarted = $true
        continue
    }
    if (-not $runStarted) {
        $startsRun = $value.StartsWith('--') -or
            (Test-Name $value @('r', 'd', 'path'))
        if ($startsRun) { $runStarted = $true }
    }
    if ($runStarted) { $runValues.Add($value) } else { $installValues.Add($value) }
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$installer = Join-Path $scriptDir 'Install-NearCast.ps1'
$runner = Join-Path $scriptDir 'Run-NearCast.bat'
if ([IO.Path]::GetFileName($scriptDir) -eq 'automation' -and !(Test-Path -LiteralPath $runner -PathType Leaf)) {
    $runner = Join-Path (Split-Path -Parent $scriptDir) 'Run-NearCast.bat'
}
if (-not (Test-Path -LiteralPath $installer -PathType Leaf)) { throw "Installer helper was not found: $installer" }
if (-not (Test-Path -LiteralPath $runner -PathType Leaf)) { throw "Run-NearCast.bat was not found: $runner" }

$installArgs = New-Object System.Collections.Generic.List[string]
$installArgs.Add($command)
foreach ($value in $installValues) { $installArgs.Add($value) }

$installDir = Find-OptionValue -Values $installArgs.ToArray() -Names @('InstallDir') -Default (Join-Path $env:ProgramFiles 'NearCast')
$resultPath = Find-OptionValue -Values $installArgs.ToArray() -Names @('ResultPath') -Default (Join-Path (Get-Location).ProviderPath 'nearcast-install-run.result.json')
if (-not (Test-HasOption -Values $installArgs.ToArray() -Names @('ResultPath'))) {
    $installArgs.Add('-ResultPath')
    $installArgs.Add($resultPath)
}

Write-Host "[install-run] Installing NearCast ($command)."
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File $installer @($installArgs.ToArray())
$installExit = $LASTEXITCODE
if ($installExit -ne 0) {
    Write-Host "[install-run] Installation failed with exit code $installExit; NearCast was not started."
    exit $installExit
}

$resolvedInstallDir = [System.IO.Path]::GetFullPath($installDir)
$explicitPath = $false
for ($i = 0; $i -lt $runValues.Count; ++$i) {
    if (Test-Name $runValues[$i] @('path')) { $explicitPath = $true; break }
}

$runArgs = New-Object System.Collections.Generic.List[string]
$mode = '-r'
if ($runValues.Count -gt 0 -and (Test-Name $runValues[0] @('r', 'd'))) {
    $mode = $runValues[0]
    $runValues.RemoveAt(0)
}
$runArgs.Add($mode)
if (-not $explicitPath) {
    $runArgs.Add('-path')
    $runArgs.Add($resolvedInstallDir)
}
foreach ($value in $runValues) { $runArgs.Add($value) }

Write-Host "[install-run] Installation succeeded; starting NearCast."
& $runner @($runArgs.ToArray())
$runExit = $LASTEXITCODE
exit $runExit
