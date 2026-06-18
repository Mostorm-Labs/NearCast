[CmdletBinding(PositionalBinding = $false)]
param(
    [string]$ExePath = "",
    [string[]]$AppArgs = @(),
    [int]$ObserveSeconds = 10,
    [switch]$Wait,
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$RemainingArgs
)

$ErrorActionPreference = "Continue"

function Write-Launcher {
    param([string]$Message)
    Write-Host ("[launcher] {0}" -f $Message)
}

function ConvertTo-UnsignedExitCode {
    param([int]$ExitCode)
    return [BitConverter]::ToUInt32([BitConverter]::GetBytes($ExitCode), 0)
}

function Format-ExitCode {
    param([int]$ExitCode)
    return ("{0} (0x{1:X8})" -f $ExitCode, (ConvertTo-UnsignedExitCode -ExitCode $ExitCode))
}

function Explain-ExitCode {
    param([int]$ExitCode)

    $hex = ("0x{0:X8}" -f (ConvertTo-UnsignedExitCode -ExitCode $ExitCode))
    switch ($hex) {
        "0xC0000135" { return "STATUS_DLL_NOT_FOUND: Windows could not load a required DLL before the app logger started." }
        "0xC000007B" { return "STATUS_INVALID_IMAGE_FORMAT: a 32-bit/64-bit mismatch or invalid binary dependency is likely." }
        "0xC0000142" { return "STATUS_DLL_INIT_FAILED: a dependency DLL loaded but failed during initialization." }
        "0xC0000005" { return "STATUS_ACCESS_VIOLATION: the process crashed with an access violation." }
        default { return "" }
    }
}

function Join-WindowsArguments {
    param([string[]]$Arguments)

    $quoted = foreach ($argument in $Arguments) {
        if ($null -eq $argument) {
            '""'
        } elseif ($argument -notmatch '[\s"]') {
            $argument
        } else {
            '"' + ($argument -replace '\\(?=")', '$&$&' -replace '"', '\"') + '"'
        }
    }

    return ($quoted -join " ")
}

function Get-ExistingFile {
    param(
        [string]$FileName,
        [string[]]$Directories
    )

    foreach ($directory in $Directories) {
        if ([string]::IsNullOrWhiteSpace($directory)) {
            continue
        }

        try {
            $candidate = Join-Path $directory $FileName
            if (Test-Path -LiteralPath $candidate -PathType Leaf) {
                return (Resolve-Path -LiteralPath $candidate).ProviderPath
            }
        } catch {
        }
    }

    return $null
}

function Get-SearchDirectories {
    param([string]$ExeDirectory)

    $directories = New-Object System.Collections.Generic.List[string]
    foreach ($directory in @(
        $ExeDirectory,
        (Join-Path $env:WINDIR "System32"),
        (Join-Path $env:WINDIR "SysWOW64")
    )) {
        if (-not [string]::IsNullOrWhiteSpace($directory) -and -not $directories.Contains($directory)) {
            $directories.Add($directory)
        }
    }

    foreach ($directory in ($env:PATH -split ';')) {
        if (-not [string]::IsNullOrWhiteSpace($directory) -and -not $directories.Contains($directory)) {
            $directories.Add($directory)
        }
    }

    return $directories.ToArray()
}

function Get-LogDirectories {
    param([string]$ExeDirectory)

    $directories = New-Object System.Collections.Generic.List[string]
    foreach ($directory in @(
        $ExeDirectory,
        (Join-Path $env:LOCALAPPDATA "UsbCastReceiver\logs"),
        $env:TEMP,
        (Get-Location).ProviderPath
    )) {
        if (-not [string]::IsNullOrWhiteSpace($directory) -and -not $directories.Contains($directory)) {
            $directories.Add($directory)
        }
    }

    return $directories.ToArray()
}

function Get-NewAppLogs {
    param(
        [datetime]$Since,
        [string]$ExeDirectory
    )

    $items = @()
    foreach ($directory in (Get-LogDirectories -ExeDirectory $ExeDirectory)) {
        if (-not (Test-Path -LiteralPath $directory -PathType Container)) {
            continue
        }

        $items += Get-ChildItem -LiteralPath $directory -Filter "UsbCastReceiver-*.log" -File -ErrorAction SilentlyContinue |
            Where-Object { $_.LastWriteTime -ge $Since }
    }

    return $items | Sort-Object LastWriteTime -Descending
}

if ($ObserveSeconds -lt 1) {
    $ObserveSeconds = 1
}

if ($RemainingArgs -and $RemainingArgs.Count -gt 0) {
    $AppArgs = @($AppArgs) + @($RemainingArgs)
}

$scriptStart = Get-Date
Write-Launcher ("diagnostic launch started at {0:O}" -f $scriptStart)
Write-Launcher ("PowerShell={0} Is64BitProcess={1} User={2}\{3}" -f $PSVersionTable.PSVersion, [Environment]::Is64BitProcess, $env:USERDOMAIN, $env:USERNAME)
Write-Launcher ("OS={0} Is64BitOS={1}" -f [Environment]::OSVersion.VersionString, [Environment]::Is64BitOperatingSystem)
Write-Launcher ("cwd={0}" -f (Get-Location).ProviderPath)
Write-Launcher ("script={0}" -f $PSCommandPath)

if ([string]::IsNullOrWhiteSpace($ExePath)) {
    $ExePath = Join-Path $PSScriptRoot "UsbCastReceiver.exe"
    if (-not (Test-Path -LiteralPath $ExePath -PathType Leaf)) {
        $ExePath = Join-Path (Get-Location).ProviderPath "build\Release\UsbCastReceiver.exe"
    }
}

try {
    $resolvedExe = (Resolve-Path -LiteralPath $ExePath -ErrorAction Stop).ProviderPath
} catch {
    Write-Launcher ("ERROR: UsbCastReceiver.exe was not found. requested='{0}'" -f $ExePath)
    exit 2
}

$exeItem = Get-Item -LiteralPath $resolvedExe
$exeDirectory = Split-Path -Parent $resolvedExe
$argumentLine = Join-WindowsArguments -Arguments $AppArgs

Write-Launcher ("exe={0}" -f $resolvedExe)
Write-Launcher ("exeSize={0} bytes lastWrite={1:O}" -f $exeItem.Length, $exeItem.LastWriteTime)
Write-Launcher ("exeSha256={0}" -f (Get-FileHash -Algorithm SHA256 -LiteralPath $resolvedExe).Hash)
Write-Launcher ("workingDirectory={0}" -f $exeDirectory)
Write-Launcher ("appArgs={0}" -f ($(if ($argumentLine.Length -gt 0) { $argumentLine } else { "<none>" })))

$searchDirectories = Get-SearchDirectories -ExeDirectory $exeDirectory
$dependencyNames = @(
    "vcruntime140.dll",
    "vcruntime140_1.dll",
    "msvcp140.dll",
    "mfplat.dll",
    "mfreadwrite.dll",
    "d3d11.dll",
    "dxgi.dll",
    "gdiplus.dll",
    "avrt.dll",
    "mmdevapi.dll"
)

foreach ($dependencyName in $dependencyNames) {
    $found = Get-ExistingFile -FileName $dependencyName -Directories $searchDirectories
    if ($found) {
        Write-Launcher ("dependency OK: {0} -> {1}" -f $dependencyName, $found)
    } else {
        Write-Launcher ("dependency MISSING: {0}" -f $dependencyName)
    }
}

Write-Launcher "starting process..."
try {
    $startProcessParameters = @{
        FilePath = $resolvedExe
        WorkingDirectory = $exeDirectory
        PassThru = $true
        ErrorAction = "Stop"
    }

    if (-not [string]::IsNullOrWhiteSpace($argumentLine)) {
        $startProcessParameters.ArgumentList = $argumentLine
    }

    $process = Start-Process @startProcessParameters
} catch {
    Write-Launcher ("ERROR: Start-Process failed: {0}" -f $_.Exception.Message)
    exit 3
}

Write-Launcher ("process created: pid={0}" -f $process.Id)

if ($Wait) {
    Write-Launcher "waiting until the process exits because -Wait was supplied..."
    $process.WaitForExit()
} else {
    $deadline = (Get-Date).AddSeconds($ObserveSeconds)
    while (-not $process.HasExited -and (Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 250
        $process.Refresh()
    }
}

$process.Refresh()
if ($process.HasExited) {
    Write-Launcher ("process exited: exitCode={0}" -f (Format-ExitCode -ExitCode $process.ExitCode))
    $explanation = Explain-ExitCode -ExitCode $process.ExitCode
    if ($explanation.Length -gt 0) {
        Write-Launcher $explanation
    }
} else {
    Write-Launcher ("process is still running after {0}s; startup did not immediately fail. pid={1}" -f $ObserveSeconds, $process.Id)
}

Start-Sleep -Milliseconds 300
$logs = @(Get-NewAppLogs -Since $scriptStart.AddSeconds(-2) -ExeDirectory $exeDirectory)
if ($logs.Count -eq 0) {
    Write-Launcher "no new UsbCastReceiver app log was found in the usual locations."
    Write-Launcher "If the process exited with 0xC0000135/0xC000007B/0xC0000142, it likely failed before wWinMain and before app logging."
    exit 4
}

Write-Launcher "new app log candidates:"
$logs | Select-Object -First 5 | ForEach-Object {
    Write-Launcher ("  {0}  lastWrite={1:O}  size={2}" -f $_.FullName, $_.LastWriteTime, $_.Length)
}

$newestLog = $logs | Select-Object -First 1
Write-Launcher ("newest app log: {0}" -f $newestLog.FullName)
Write-Launcher "last 80 app log lines:"
Get-Content -LiteralPath $newestLog.FullName -Tail 80 -ErrorAction SilentlyContinue
