[CmdletBinding()]
param(
    [string]$ExePath = '',
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '../logs'),
    [switch]$Pin,
    [switch]$RandomPassword
)

$ErrorActionPreference = 'Stop'
if ($Pin -and $RandomPassword) {
    throw 'Choose either PIN pairing or random password authentication.'
}
if ([string]::IsNullOrWhiteSpace($ExePath)) {
    $packagedExe = Join-Path $PSScriptRoot 'nearcast.exe'
    $ExePath = if (Test-Path -LiteralPath $packagedExe -PathType Leaf) {
        $packagedExe
    } else {
        Join-Path $env:ProgramFiles 'NearCast/nearcast.exe'
    }
}
$resolvedExe = (Resolve-Path -LiteralPath $ExePath).ProviderPath
$exeDirectory = Split-Path -Parent $resolvedExe
$processName = [System.IO.Path]::GetFileNameWithoutExtension($resolvedExe)
foreach ($running in @(Get-Process -Name $processName -ErrorAction SilentlyContinue)) {
    if ($running.Path -eq $resolvedExe) {
        throw 'Please exit this NearCast instance before starting a diagnostic session.'
    }
}

$sessionDirectory = Join-Path $OutputDirectory (
    'airplay-freeze-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' +
    [guid]::NewGuid().ToString('N').Substring(0, 8))
$null = New-Item -ItemType Directory -Path $sessionDirectory -Force
$sessionDirectory = (Resolve-Path -LiteralPath $sessionDirectory).ProviderPath
$gstLog = Join-Path $sessionDirectory 'gstreamer.log'
$receiverName = if ($Pin) {
    'NearCast-AirPlay27-PIN-Test'
} elseif ($RandomPassword) {
    'NearCast-AirPlay27-RandomPassword-Test'
} else {
    'NearCast-AirPlay27-Test'
}
$arguments = "--source airplay --airplay-name $receiverName --airplay-debug --airplay-trace-packets --log"
if ($Pin) {
    $arguments += ' --airplay-pin'
} elseif ($RandomPassword) {
    $arguments += ' --airplay-password'
}

# The normal av_sync snapshot records submitted timestamps, not decoded or
# displayed frames. Packet traces plus GStreamer element logs expose both
# sides of that boundary without changing the receiver's playback policy.
$diagnosticEnvironment = @{
    GST_DEBUG = '1,appsrc:5,queue:5,h264parse:5,videodecoder:5,d3d11*:5,basesink:5'
    GST_DEBUG_FILE = $gstLog
    GST_DEBUG_NO_COLOR = '1'
}
$previousEnvironment = @{}
try {
    foreach ($name in $diagnosticEnvironment.Keys) {
        $previousEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
        [Environment]::SetEnvironmentVariable($name, $diagnosticEnvironment[$name], 'Process')
    }
    $process = Start-Process -FilePath $resolvedExe -WorkingDirectory $exeDirectory `
        -ArgumentList $arguments `
        -RedirectStandardOutput (Join-Path $sessionDirectory 'stdout.log') `
        -RedirectStandardError (Join-Path $sessionDirectory 'stderr.log') `
        -WindowStyle Hidden -PassThru
} finally {
    foreach ($name in $previousEnvironment.Keys) {
        [Environment]::SetEnvironmentVariable($name, $previousEnvironment[$name], 'Process')
    }
}

[ordered]@{
    startedAt = (Get-Date).ToString('o')
    processId = $process.Id
    executable = $resolvedExe
    arguments = $arguments
    gstreamerDebug = $diagnosticEnvironment.GST_DEBUG
} | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $sessionDirectory 'session.json') -Encoding UTF8

Write-Host "Diagnostic receiver started: PID $($process.Id)"
Write-Host "AirPlay receiver name: $receiverName"
Write-Host "GStreamer / console logs: $sessionDirectory"
Write-Host "NearCast application logs: $exeDirectory (or the fallback path reported by NearCast)."
Write-Host 'Play a moving video and record the wall-clock time when it freezes.'
Write-Host 'Keep the session for about 10 seconds after freezing, then stop mirroring.'
Write-Host 'Record a comparison after restarting the sender, then exit NearCast to finish logging.'
