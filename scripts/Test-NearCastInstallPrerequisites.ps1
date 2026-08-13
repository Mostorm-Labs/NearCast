[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$modulePath = Join-Path $PSScriptRoot 'NearCast-InstallPrerequisites.psm1'
Import-Module $modulePath -Force

function Assert-True {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) { throw $Message }
}

function Assert-Equal {
    param($Actual, $Expected, [string]$Message)
    if ($Actual -ne $Expected) {
        throw "$Message Expected '$Expected', got '$Actual'."
    }
}

function New-VcState {
    param([string]$Version, [bool]$Sufficient, [bool]$Installed = $true)
    return [pscustomobject]@{
        installed = $Installed
        version = $Version
        versionSufficient = $Sufficient
        minimumVersion = '14.44.35211.0'
        registryReadable = $true
        registryPath = 'HKLM\test'
        reason = if ($Sufficient) { 'Ready' } else { 'VersionTooOld' }
        error = ''
    }
}

function New-QueueRunner {
    param([int[]]$ExitCodes, $Counter)
    $queue = [System.Collections.Queue]::new()
    foreach ($exitCode in $ExitCodes) { $queue.Enqueue($exitCode) }
    return {
        param($FilePath, $Arguments)
        $Counter.Value++
        if ($queue.Count -eq 0) { throw 'Unexpected process invocation.' }
        return [pscustomobject]@{ exitCode = [int]$queue.Dequeue() }
    }.GetNewClosure()
}

Assert-True `
    (Test-NearCastVcRuntimeVersion -Installed $true -Version ([version]'14.44.35211.0')) `
    'The minimum VC Runtime version must be accepted.'
Assert-True `
    (Test-NearCastVcRuntimeVersion -Installed $true -Version ([version]'14.45.0.0')) `
    'A newer VC Runtime version must be accepted.'
Assert-True `
    (-not (Test-NearCastVcRuntimeVersion -Installed $true -Version ([version]'14.44.35210.9'))) `
    'An older VC Runtime version must be rejected.'

$installRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-prerequisite-tests-{0}" -f [guid]::NewGuid().ToString('N'))
$vcInstaller = Join-Path $installRoot 'runtime\vcredist\VC_redist.x64.exe'
$gstRoot = Join-Path $installRoot 'runtime\gstreamer'
$gstInspect = Join-Path $gstRoot 'bin\gst-inspect-1.0.exe'
$gstPlugins = Join-Path $gstRoot 'lib\gstreamer-1.0'
$gstScanner = Join-Path $gstRoot 'libexec\gstreamer-1.0\gst-plugin-scanner.exe'
$gstRegistry = Join-Path $installRoot 'test-localappdata\NearCast\gstreamer-registry\registry-x86_64.bin'

New-Item -ItemType Directory -Force -Path (Split-Path -Parent $vcInstaller) | Out-Null
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $gstInspect) | Out-Null
New-Item -ItemType Directory -Force -Path $gstPlugins | Out-Null
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $gstScanner) | Out-Null
Set-Content -LiteralPath $vcInstaller -Value 'test' -Encoding ASCII
Set-Content -LiteralPath $gstInspect -Value 'test' -Encoding ASCII
Set-Content -LiteralPath $gstScanner -Value 'test' -Encoding ASCII

try {
    $count = [pscustomobject]@{ Value = 0 }
    $ready = New-VcState -Version '14.44.35211.0' -Sufficient $true
    $result = Install-NearCastVcRuntimePrerequisite `
        -InstallDir $installRoot `
        -StateProvider { $ready }.GetNewClosure() `
        -ProcessRunner (New-QueueRunner -ExitCodes @(0) -Counter $count) `
        -SleepAction { param($Seconds) }
    Assert-True $result.success 'Already satisfied VC Runtime must succeed.'
    Assert-Equal $result.reason 'AlreadySatisfied' 'Already satisfied VC Runtime reason mismatch.'
    Assert-Equal $count.Value 0 'Already satisfied VC Runtime must not run the installer.'

    foreach ($successCode in @(0, 3010, 1641)) {
        $states = [System.Collections.Queue]::new()
        $states.Enqueue((New-VcState -Version '14.40.0.0' -Sufficient $false))
        $states.Enqueue((New-VcState -Version '14.44.35211.0' -Sufficient $true))
        $count = [pscustomobject]@{ Value = 0 }
        $result = Install-NearCastVcRuntimePrerequisite `
            -InstallDir $installRoot `
            -StateProvider { $states.Dequeue() }.GetNewClosure() `
            -ProcessRunner (New-QueueRunner -ExitCodes @($successCode) -Counter $count) `
            -SleepAction { param($Seconds) }
        Assert-True $result.success "VC Runtime exit code $successCode must succeed after version verification."
        Assert-Equal $result.exitCode $successCode "VC Runtime exit code $successCode was not preserved."
        Assert-Equal $result.rebootRequired ($successCode -eq 3010 -or $successCode -eq 1641) "VC Runtime reboot flag mismatch for $successCode."
    }

    $states = [System.Collections.Queue]::new()
    $states.Enqueue((New-VcState -Version '14.40.0.0' -Sufficient $false))
    $states.Enqueue((New-VcState -Version '14.44.35211.0' -Sufficient $true))
    $count = [pscustomobject]@{ Value = 0 }
    $delays = [System.Collections.Generic.List[int]]::new()
    $result = Install-NearCastVcRuntimePrerequisite `
        -InstallDir $installRoot `
        -StateProvider { $states.Dequeue() }.GetNewClosure() `
        -ProcessRunner (New-QueueRunner -ExitCodes @(1618, 1618, 0) -Counter $count) `
        -SleepAction { param($Seconds) $delays.Add([int]$Seconds) }.GetNewClosure()
    Assert-True $result.success 'VC Runtime 1618 retries must eventually succeed.'
    Assert-Equal $result.attempts 3 'VC Runtime retry attempt count mismatch.'
    Assert-Equal ($delays -join ',') '5,15' 'VC Runtime retry delays mismatch.'

    $count = [pscustomobject]@{ Value = 0 }
    $result = Install-NearCastVcRuntimePrerequisite `
        -InstallDir $installRoot `
        -StateProvider { New-VcState -Version '14.40.0.0' -Sufficient $false } `
        -ProcessRunner (New-QueueRunner -ExitCodes @(1618, 1618, 1618, 1618) -Counter $count) `
        -SleepAction { param($Seconds) }
    Assert-True (-not $result.success) 'Exhausted VC Runtime 1618 retries must fail.'
    Assert-Equal $result.attempts 4 'VC Runtime must perform one initial attempt plus three retries.'
    Assert-Equal $result.reason 'VcRuntimeInstallBusyRetriesExhausted' 'VC Runtime 1618 exhaustion reason mismatch.'

    $count = [pscustomobject]@{ Value = 0 }
    $result = Install-NearCastVcRuntimePrerequisite `
        -InstallDir $installRoot `
        -StateProvider { New-VcState -Version '14.40.0.0' -Sufficient $false } `
        -ProcessRunner (New-QueueRunner -ExitCodes @(1603) -Counter $count) `
        -SleepAction { param($Seconds) }
    Assert-True (-not $result.success) 'Unexpected VC Runtime installer exit codes must fail.'
    Assert-Equal $result.reason 'VcRuntimeInstallerFailed' 'Unexpected VC Runtime installer failure reason mismatch.'

    $states = [System.Collections.Queue]::new()
    $states.Enqueue((New-VcState -Version '14.40.0.0' -Sufficient $false))
    $states.Enqueue((New-VcState -Version '14.40.0.0' -Sufficient $false))
    $result = Install-NearCastVcRuntimePrerequisite `
        -InstallDir $installRoot `
        -StateProvider { $states.Dequeue() }.GetNewClosure() `
        -ProcessRunner (New-QueueRunner -ExitCodes @(0) -Counter ([pscustomobject]@{ Value = 0 })) `
        -SleepAction { param($Seconds) }
    Assert-True (-not $result.success) 'VC Runtime must fail when the post-install registry version remains insufficient.'
    Assert-Equal $result.reason 'VcRuntimeVersionStillInsufficient' 'Post-install VC Runtime verification reason mismatch.'

    $cache = [pscustomobject]@{ Removed = 0; Path = '' }
    $result = Test-NearCastGStreamerPrerequisite `
        -InstallDir $installRoot `
        -RegistryPath $gstRegistry `
        -ProcessRunner (New-QueueRunner -ExitCodes @(1, 0) -Counter ([pscustomobject]@{ Value = 0 })) `
        -CacheRemover { param($Path) $cache.Removed++; $cache.Path = $Path }.GetNewClosure()
    Assert-True $result.success 'GStreamer must succeed after refreshing the NearCast registry.'
    Assert-Equal $result.reason 'ReadyAfterRegistryRefresh' 'GStreamer registry refresh reason mismatch.'
    Assert-Equal $cache.Removed 1 'GStreamer must remove only one registry before the second probe.'
    Assert-Equal $cache.Path $gstRegistry 'GStreamer removed the wrong registry path.'

    $cache = [pscustomobject]@{ Removed = 0 }
    $result = Test-NearCastGStreamerPrerequisite `
        -InstallDir $installRoot `
        -RegistryPath $gstRegistry `
        -ProcessRunner (New-QueueRunner -ExitCodes @(1, 1) -Counter ([pscustomobject]@{ Value = 0 })) `
        -CacheRemover { param($Path) $cache.Removed++ }.GetNewClosure()
    Assert-True (-not $result.success) 'GStreamer must fail when both probes fail.'
    Assert-Equal $result.reason 'GStreamerProbeFailed' 'GStreamer double failure reason mismatch.'
    Assert-Equal $cache.Removed 1 'GStreamer must refresh the registry at most once.'

    $states = [System.Collections.Queue]::new()
    $states.Enqueue((New-VcState -Version '14.40.0.0' -Sufficient $false))
    $states.Enqueue((New-VcState -Version '14.44.35211.0' -Sufficient $true))
    $result = Invoke-NearCastInstalledPrerequisites `
        -InstallDir $installRoot `
        -VcStateProvider { $states.Dequeue() }.GetNewClosure() `
        -VcProcessRunner (New-QueueRunner -ExitCodes @(3010) -Counter ([pscustomobject]@{ Value = 0 })) `
        -VcSleepAction { param($Seconds) } `
        -GStreamerRegistryPath $gstRegistry `
        -GStreamerProcessRunner (New-QueueRunner -ExitCodes @(1, 1) -Counter ([pscustomobject]@{ Value = 0 })) `
        -GStreamerCacheRemover { param($Path) }
    Assert-True (-not $result.success) 'A failed GStreamer gate must fail the combined prerequisite check.'
    Assert-True $result.rebootRequired 'The combined result must preserve the VC Runtime reboot request.'
    Assert-True `
        ($result.error.IndexOf('restart Windows', [System.StringComparison]::OrdinalIgnoreCase) -ge 0) `
        'A post-3010 GStreamer failure must recommend restarting Windows.'
} finally {
    Remove-Item -LiteralPath $installRoot -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Module NearCast-InstallPrerequisites -Force -ErrorAction SilentlyContinue
}

Write-Host 'NearCast install prerequisite checks passed.'
exit 0
