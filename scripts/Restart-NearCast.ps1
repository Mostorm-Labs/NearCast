[CmdletBinding()]
param(
    [string[]]$Arguments = @()
)

$ErrorActionPreference = "Stop"

if ($Arguments.Count -eq 0 -and $env:NEARCAST_RESTART_ARGUMENTS) {
    $Arguments = @(
        foreach ($match in [regex]::Matches($env:NEARCAST_RESTART_ARGUMENTS, '"[^"]*"|[^\s]+')) {
            $token = $match.Value
            if ($token.Length -ge 2 -and $token.StartsWith('"') -and $token.EndsWith('"')) {
                $token.Substring(1, $token.Length - 2)
            } else {
                $token
            }
        }
    )
}
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$stopper = Join-Path $scriptDir 'Stop-NearCast.ps1'
$runner = Join-Path $scriptDir 'Run-NearCast.bat'
if (-not (Test-Path -LiteralPath $stopper -PathType Leaf)) { throw "Stop helper was not found: $stopper" }
if (-not (Test-Path -LiteralPath $runner -PathType Leaf)) { throw "Run-NearCast.bat was not found: $runner" }

Write-Host '[restart-nearcast] Stopping all NearCast processes.'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File $stopper
$stopExit = $LASTEXITCODE
if ($stopExit -ne 0) {
    Write-Host "[restart-nearcast] Stop failed with exit code $stopExit; NearCast was not started."
    exit $stopExit
}

$runArgs = New-Object System.Collections.Generic.List[string]
if ($Arguments.Count -eq 0) { $runArgs.Add('-r') }
foreach ($value in $Arguments) { $runArgs.Add($value) }
& $runner @($runArgs.ToArray())
exit $LASTEXITCODE
