[CmdletBinding()]
param(
    [int]$TimeoutSeconds = 5,
    [int]$StableMilliseconds = 1000,
    [switch]$DryRun
)

$ErrorActionPreference = "Continue"
if ($env:NEARCAST_SCRIPT_TOOLS_GUI_UTF8 -eq "1") {
    [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
}

function Write-StopLog {
    param([string]$Message)
    Write-Host ("[stop-nearcast] {0}" -f $Message)
}

function Get-NearCastProcessSnapshot {
    $processes = @(Get-Process -Name "nearcast" -ErrorAction SilentlyContinue)
    foreach ($process in $processes) {
        $path = ""
        try {
            $path = [string]$process.MainModule.FileName
        } catch {
        }

        [pscustomobject]@{
            id = $process.Id
            path = $path
            mainWindowHandle = $process.MainWindowHandle.ToInt64()
            mainWindowTitle = [string]$process.MainWindowTitle
            responding = $process.Responding
        }
    }
}

function Format-ProcessSnapshot {
    param([object]$Snapshot)

    return ("pid={0} responding={1} hwnd=0x{2:X} title='{3}' path='{4}'" -f `
        $Snapshot.id,
        $Snapshot.responding,
        $Snapshot.mainWindowHandle,
        $Snapshot.mainWindowTitle,
        $Snapshot.path)
}

function Wait-NearCastProcessesExit {
    param(
        [DateTime]$Deadline,
        [int]$StableMilliseconds
    )

    $emptySince = $null
    do {
        $remaining = @(Get-NearCastProcessSnapshot)
        if ($remaining.Count -eq 0) {
            if ($null -eq $emptySince) {
                $emptySince = Get-Date
            }
            if (((Get-Date) - $emptySince).TotalMilliseconds -ge $StableMilliseconds) {
                return $true
            }
        } else {
            $emptySince = $null
        }

        Start-Sleep -Milliseconds 250
    } while ((Get-Date) -lt $Deadline)

    return (@(Get-NearCastProcessSnapshot).Count -eq 0)
}

if ($TimeoutSeconds -lt 1) {
    $TimeoutSeconds = 1
}
if ($StableMilliseconds -lt 0) {
    $StableMilliseconds = 0
}

$initial = @(Get-NearCastProcessSnapshot)
if ($initial.Count -eq 0) {
    Write-StopLog "No nearcast.exe process is running."
    exit 0
}

Write-StopLog ("Found {0} nearcast.exe process(es)." -f $initial.Count)
foreach ($snapshot in $initial) {
    Write-StopLog ("  {0}" -f (Format-ProcessSnapshot -Snapshot $snapshot))
}

if ($DryRun) {
    Write-StopLog "DryRun supplied; no process was stopped."
    exit 0
}

$deadline = (Get-Date).AddSeconds($TimeoutSeconds)
$killedIds = New-Object System.Collections.Generic.List[int]
$errors = New-Object System.Collections.Generic.List[string]

do {
    $remaining = @(Get-NearCastProcessSnapshot)
    if ($remaining.Count -eq 0) {
        break
    }

    foreach ($snapshot in $remaining) {
        try {
            Write-StopLog ("Stopping {0}" -f (Format-ProcessSnapshot -Snapshot $snapshot))
            Stop-Process -Id $snapshot.id -Force -ErrorAction Stop
            if (-not $killedIds.Contains([int]$snapshot.id)) {
                $killedIds.Add([int]$snapshot.id)
            }
        } catch {
            $message = ("Stop-Process pid={0} failed: {1}" -f $snapshot.id, $_.Exception.Message)
            Write-StopLog $message
            $errors.Add($message)
        }
    }

    Start-Sleep -Milliseconds 500
} while ((Get-Date) -lt $deadline)

$stable = Wait-NearCastProcessesExit -Deadline (Get-Date).AddSeconds(2) -StableMilliseconds $StableMilliseconds
$final = @(Get-NearCastProcessSnapshot)

if ($final.Count -eq 0 -and $stable) {
    Write-StopLog ("Stopped nearcast.exe. killedPids={0}" -f ($(if ($killedIds.Count -gt 0) { $killedIds -join "," } else { "<none>" })))
    exit 0
}

Write-StopLog ("nearcast.exe is still running after stop attempts. remaining={0}" -f $final.Count)
foreach ($snapshot in $final) {
    Write-StopLog ("  remaining {0}" -f (Format-ProcessSnapshot -Snapshot $snapshot))
}
if ($errors.Count -gt 0) {
    Write-StopLog ("errors={0}" -f ($errors -join " | "))
}
exit 1
