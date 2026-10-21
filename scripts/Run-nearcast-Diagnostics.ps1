[CmdletBinding(PositionalBinding = $false)]
param(
    [string]$ExePath = "",
    [string[]]$AppArgs = @(),
    [string]$AppArgsFile = "",
    [switch]$DebugUi,
    [switch]$HidMediaDiagnostics,
    [switch]$AirPlay,
    [string]$AirPlayPrebuiltRoot = "",
    [string]$GStreamerRoot = "",
    [string]$DnssdRoot = "",
    [string]$VcpkgRoot = "",
    [string]$VcpkgTriplet = "x64-windows",
    [int]$ObserveSeconds = 10,
    [string]$DumpDirectory = "",
    [switch]$NoDumpSetup,
    [switch]$Wait,
    [switch]$StopAfterObservation,
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$RemainingArgs
)

$ErrorActionPreference = "Continue"
if ($env:NEARCAST_SCRIPT_TOOLS_GUI_UTF8 -eq "1") {
    [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
}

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

function Get-ExistingFileByPattern {
    param(
        [string[]]$Patterns,
        [string[]]$Directories
    )

    foreach ($directory in $Directories) {
        if ([string]::IsNullOrWhiteSpace($directory) -or -not (Test-Path -LiteralPath $directory -PathType Container)) {
            continue
        }

        foreach ($pattern in $Patterns) {
            try {
                $match = Get-ChildItem -LiteralPath $directory -Filter $pattern -File -ErrorAction SilentlyContinue |
                    Select-Object -First 1
                if ($match) {
                    return $match.FullName
                }
            } catch {
            }
        }
    }

    return $null
}

function Get-FirstExistingDirectory {
    param([string[]]$Candidates)

    foreach ($candidate in $Candidates) {
        if ([string]::IsNullOrWhiteSpace($candidate)) {
            continue
        }

        try {
            if (Test-Path -LiteralPath $candidate -PathType Container) {
                return (Resolve-Path -LiteralPath $candidate).ProviderPath
            }
        } catch {
        }
    }

    return ""
}

function Add-UniquePathDirectory {
    param(
        [System.Collections.Generic.List[string]]$Directories,
        [string]$Directory
    )

    if ([string]::IsNullOrWhiteSpace($Directory)) {
        return
    }

    try {
        if (Test-Path -LiteralPath $Directory -PathType Container) {
            $resolved = (Resolve-Path -LiteralPath $Directory).ProviderPath
            if (-not $Directories.Contains($resolved)) {
                $Directories.Add($resolved)
            }
        }
    } catch {
    }
}

function Test-AirPlayLaunch {
    param(
        [bool]$ExplicitAirPlay,
        [string[]]$Arguments
    )

    if ($ExplicitAirPlay) {
        return $true
    }

    for ($i = 0; $i -lt $Arguments.Count; ++$i) {
        # Unified uses the same native GStreamer dependency closure even when
        # AirPlay itself is disabled. This only prepares loader paths; receiver
        # activation remains owned by --protocols in the product.
        if ($Arguments[$i] -in @('--profile','--presentation-profile') -and $i + 1 -lt $Arguments.Count -and $Arguments[$i + 1] -ieq "unified") {
            return $true
        }
        if ($Arguments[$i] -ieq "--source" -and $i + 1 -lt $Arguments.Count -and $Arguments[$i + 1] -ieq "airplay") {
            return $true
        }
        if ($Arguments[$i] -imatch '^--source=airplay$') {
            return $true
        }
    }

    return $false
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
        (Join-Path $env:LOCALAPPDATA "nearcast\logs"),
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

        $items += Get-ChildItem -LiteralPath $directory -Filter "nearcast-*.log" -File -ErrorAction SilentlyContinue |
            Where-Object { $_.LastWriteTime -ge $Since }
    }

    return $items | Sort-Object LastWriteTime -Descending
}

function Get-UsableDumpDirectory {
    param(
        [string]$RequestedDirectory,
        [string]$ExeDirectory
    )

    $candidates = @()
    if (-not [string]::IsNullOrWhiteSpace($RequestedDirectory)) {
        $candidates += $RequestedDirectory
    }

    $candidates += @(
        (Join-Path $ExeDirectory "dumps"),
        (Join-Path $env:LOCALAPPDATA "nearcast\dumps"),
        (Join-Path $env:TEMP "nearcastDumps")
    )

    foreach ($candidate in $candidates) {
        if ([string]::IsNullOrWhiteSpace($candidate)) {
            continue
        }

        try {
            if (-not (Test-Path -LiteralPath $candidate -PathType Container)) {
                New-Item -ItemType Directory -Path $candidate -Force -ErrorAction Stop | Out-Null
            }

            $probe = Join-Path $candidate (".write-test-{0}.tmp" -f [guid]::NewGuid().ToString("N"))
            Set-Content -LiteralPath $probe -Value "test" -Encoding ASCII -ErrorAction Stop
            Remove-Item -LiteralPath $probe -Force -ErrorAction SilentlyContinue
            return (Resolve-Path -LiteralPath $candidate).ProviderPath
        } catch {
        }
    }

    return ""
}

function Enable-LocalDumps {
    param(
        [string]$ExeName,
        [string]$Directory
    )

    if ([string]::IsNullOrWhiteSpace($Directory)) {
        Write-Launcher "WER LocalDumps were not configured because no writable dump directory was found."
        return
    }

    try {
        $keyPath = "HKCU:\Software\Microsoft\Windows\Windows Error Reporting\LocalDumps\$ExeName"
        New-Item -Path $keyPath -Force | Out-Null
        New-ItemProperty -Path $keyPath -Name DumpFolder -PropertyType ExpandString -Value $Directory -Force | Out-Null
        New-ItemProperty -Path $keyPath -Name DumpType -PropertyType DWord -Value 2 -Force | Out-Null
        New-ItemProperty -Path $keyPath -Name DumpCount -PropertyType DWord -Value 5 -Force | Out-Null
        Write-Launcher ("WER LocalDumps enabled for {0}: folder={1} type=full count=5" -f $ExeName, $Directory)
    } catch {
        Write-Launcher ("WARNING: failed to configure WER LocalDumps: {0}" -f $_.Exception.Message)
    }
}

function Get-NewDumpFiles {
    param(
        [datetime]$Since,
        [string]$Directory
    )

    if ([string]::IsNullOrWhiteSpace($Directory) -or -not (Test-Path -LiteralPath $Directory -PathType Container)) {
        return @()
    }

    return Get-ChildItem -LiteralPath $Directory -Filter "*.dmp" -File -ErrorAction SilentlyContinue |
        Where-Object { $_.LastWriteTime -ge $Since } |
        Sort-Object LastWriteTime -Descending
}

function New-LiveProcessDump {
    param(
        [int]$ProcessId,
        [string]$Directory,
        [string]$Reason
    )

    if ([string]::IsNullOrWhiteSpace($Directory)) {
        Write-Launcher "live dump skipped because no writable dump directory is available."
        return ""
    }

    if (-not (Test-Path -LiteralPath $Directory -PathType Container)) {
        try {
            New-Item -ItemType Directory -Path $Directory -Force -ErrorAction Stop | Out-Null
        } catch {
            Write-Launcher ("live dump skipped because dump directory could not be created: {0}" -f $_.Exception.Message)
            return ""
        }
    }

    $timestamp = Get-Date -Format "yyyyMMdd-HHmmss"
    $dumpPath = Join-Path $Directory ("nearcast-live-{0}-{1}.dmp" -f $timestamp, $ProcessId)
    $dumpArgumentPath = $dumpPath
    try {
        $fileSystemObject = New-Object -ComObject Scripting.FileSystemObject
        $shortDirectory = $fileSystemObject.GetFolder($Directory).ShortPath
        if (-not [string]::IsNullOrWhiteSpace($shortDirectory)) {
            $dumpArgumentPath = Join-Path $shortDirectory (Split-Path -Leaf $dumpPath)
        }
    } catch {
    }

    $rundll32 = Join-Path $env:WINDIR "System32\rundll32.exe"
    $comsvcs = Join-Path $env:WINDIR "System32\comsvcs.dll"

    if (-not (Test-Path -LiteralPath $rundll32 -PathType Leaf) -or -not (Test-Path -LiteralPath $comsvcs -PathType Leaf)) {
        Write-Launcher "live dump skipped because rundll32.exe or comsvcs.dll was not found."
        return ""
    }

    Write-Launcher ("creating live dump because {0}: pid={1} path={2}" -f $Reason, $ProcessId, $dumpPath)
    try {
        $arguments = ('{0},MiniDump {1} {2} full' -f $comsvcs, $ProcessId, $dumpArgumentPath)
        $dumpProcess = Start-Process `
            -FilePath $rundll32 `
            -ArgumentList $arguments `
            -Wait `
            -PassThru `
            -WindowStyle Hidden `
            -ErrorAction Stop
        Write-Launcher ("live dump helper exited: exitCode={0}" -f $dumpProcess.ExitCode)
    } catch {
        Write-Launcher ("live dump helper failed: {0}" -f $_.Exception.Message)
        return ""
    }

    if (Test-Path -LiteralPath $dumpPath -PathType Leaf) {
        $dumpItem = Get-Item -LiteralPath $dumpPath
        Write-Launcher ("live dump created: {0} size={1}" -f $dumpItem.FullName, $dumpItem.Length)
        return $dumpItem.FullName
    }

    Write-Launcher "live dump helper returned, but no dump file was found."
    return ""
}

function Write-ProcessSnapshot {
    param([int]$ProcessId)

    try {
        $processInfo = Get-Process -Id $ProcessId -ErrorAction Stop
        Write-Launcher ("process snapshot: pid={0} name={1} responding={2} mainWindowHandle=0x{3:X} title='{4}' startTime={5:O}" -f `
            $processInfo.Id,
            $processInfo.ProcessName,
            $processInfo.Responding,
            $processInfo.MainWindowHandle.ToInt64(),
            $processInfo.MainWindowTitle,
            $processInfo.StartTime)
    } catch {
        Write-Launcher ("process snapshot unavailable: {0}" -f $_.Exception.Message)
    }

    try {
        $escapedFilter = "ProcessId = $ProcessId"
        $cimProcess = Get-CimInstance Win32_Process -Filter $escapedFilter -ErrorAction Stop
        if ($cimProcess) {
            Write-Launcher ("process commandLine: {0}" -f $cimProcess.CommandLine)
            Write-Launcher ("process executablePath: {0}" -f $cimProcess.ExecutablePath)
        }
    } catch {
        Write-Launcher ("process command-line snapshot unavailable: {0}" -f $_.Exception.Message)
    }
}

function Write-GpuSnapshot {
    try {
        $controllers = @(Get-CimInstance Win32_VideoController -ErrorAction Stop)
        if ($controllers.Count -eq 0) {
            Write-Launcher "GPU snapshot: Win32_VideoController returned no adapters."
            return
        }

        Write-Launcher ("GPU snapshot: adapters={0}" -f $controllers.Count)
        foreach ($controller in $controllers) {
            $adapterRamBytes = if ($null -ne $controller.AdapterRAM) {
                [uint64]$controller.AdapterRAM
            } else {
                0
            }
            $driverDate = if ($null -ne $controller.DriverDate) {
                $controller.DriverDate.ToString("O")
            } else {
                "<unknown>"
            }
            Write-Launcher ("  name='{0}' vendor='{1}' status={2} driverVersion={3} driverDate={4} adapterRamBytes={5} videoProcessor='{6}'" -f `
                $controller.Name,
                $controller.AdapterCompatibility,
                $controller.Status,
                $controller.DriverVersion,
                $driverDate,
                $adapterRamBytes,
                $controller.VideoProcessor)
            Write-Launcher ("    pnpDeviceId='{0}' installedDisplayDrivers='{1}' infSection='{2}' mode='{3}'" -f `
                $controller.PNPDeviceID,
                $controller.InstalledDisplayDrivers,
                $controller.InfSection,
                $controller.VideoModeDescription)
        }
    } catch {
        Write-Launcher ("GPU snapshot unavailable: {0}" -f $_.Exception.Message)
    }
}

function Write-LogSearchSummary {
    param([string]$ExeDirectory)

    Write-Launcher "log search directories:"
    foreach ($directory in (Get-LogDirectories -ExeDirectory $ExeDirectory)) {
        if (Test-Path -LiteralPath $directory -PathType Container) {
            Write-Launcher ("  exists: {0}" -f $directory)
            $recentLogs = Get-ChildItem -LiteralPath $directory -Filter "nearcast-*.log" -File -ErrorAction SilentlyContinue |
                Sort-Object LastWriteTime -Descending |
                Select-Object -First 3
            foreach ($log in $recentLogs) {
                Write-Launcher ("    recent: {0} lastWrite={1:O} size={2}" -f $log.FullName, $log.LastWriteTime, $log.Length)
            }
        } else {
            Write-Launcher ("  missing: {0}" -f $directory)
        }
    }
}

if ($ObserveSeconds -lt 1) {
    $ObserveSeconds = 1
}

if ($RemainingArgs -and $RemainingArgs.Count -gt 0) {
    $AppArgs = @($AppArgs) + @($RemainingArgs)
}
if (-not [string]::IsNullOrWhiteSpace($AppArgsFile)) {
    try {
        $fileArgs = if ($env:NEARCAST_GUI_ARGS_UTF8 -eq '1') {
            @(Get-Content -LiteralPath $AppArgsFile -Encoding UTF8 -ErrorAction Stop)
        } else {
            @(Get-Content -LiteralPath $AppArgsFile -ErrorAction Stop)
        }
        $AppArgs = @($AppArgs) + $fileArgs
    } catch {
        Write-Launcher ("ERROR: failed to read -AppArgsFile '{0}': {1}" -f $AppArgsFile, $_.Exception.Message)
        exit 2
    }
}
if ($DebugUi) {
    $AppArgs = @($AppArgs) + @("--debug")
}
if ($HidMediaDiagnostics) {
    $AppArgs = @($AppArgs) + @("--hid-media-diagnostics")
}

$airPlayLaunch = Test-AirPlayLaunch -ExplicitAirPlay:$AirPlay.IsPresent -Arguments $AppArgs

$scriptStart = Get-Date
Write-Launcher ("diagnostic launch started at {0:O}" -f $scriptStart)
Write-Launcher ("PowerShell={0} Is64BitProcess={1} User={2}\{3}" -f $PSVersionTable.PSVersion, [Environment]::Is64BitProcess, $env:USERDOMAIN, $env:USERNAME)
Write-Launcher ("OS={0} Is64BitOS={1}" -f [Environment]::OSVersion.VersionString, [Environment]::Is64BitOperatingSystem)
Write-Launcher ("cwd={0}" -f (Get-Location).ProviderPath)
Write-Launcher ("script={0}" -f $PSCommandPath)
Write-Launcher ("airPlayMode={0}" -f $airPlayLaunch)
Write-GpuSnapshot

if ([string]::IsNullOrWhiteSpace($ExePath)) {
    $ExePath = Join-Path $PSScriptRoot "nearcast.exe"
    if (-not (Test-Path -LiteralPath $ExePath -PathType Leaf)) {
        $currentDirectory = (Get-Location).ProviderPath
        $scriptParentDirectory = Split-Path -Parent $PSScriptRoot
        $defaultBuildExe = Join-Path $currentDirectory "build\Release\nearcast.exe"
        $repoRootBuildExe = Join-Path $scriptParentDirectory "build\Release\nearcast.exe"
        $legacyAirPlayBuildExe = Join-Path $currentDirectory "build-airplay\Release\nearcast.exe"
        $repoRootLegacyAirPlayBuildExe = Join-Path $scriptParentDirectory "build-airplay\Release\nearcast.exe"
        $defaultBuildCandidates = @($defaultBuildExe, $repoRootBuildExe)
        $legacyAirPlayBuildCandidates = @($legacyAirPlayBuildExe, $repoRootLegacyAirPlayBuildExe)
        $exeCandidates = if ($airPlayLaunch) {
            @($defaultBuildCandidates + $legacyAirPlayBuildCandidates)
        } else {
            $defaultBuildCandidates
        }
        $ExePath = $defaultBuildExe
        foreach ($candidate in $exeCandidates) {
            if (Test-Path -LiteralPath $candidate -PathType Leaf) {
                $ExePath = $candidate
                break
            }
        }
    }
}

try {
    $resolvedExe = (Resolve-Path -LiteralPath $ExePath -ErrorAction Stop).ProviderPath
} catch {
    Write-Launcher ("ERROR: nearcast.exe was not found. requested='{0}'" -f $ExePath)
    exit 2
}

$exeItem = Get-Item -LiteralPath $resolvedExe
$exeDirectory = Split-Path -Parent $resolvedExe
$argumentLine = Join-WindowsArguments -Arguments $AppArgs
$dumpDirectoryPath = ""
if (-not $NoDumpSetup) {
    $dumpDirectoryPath = Get-UsableDumpDirectory -RequestedDirectory $DumpDirectory -ExeDirectory $exeDirectory
}

Write-Launcher ("exe={0}" -f $resolvedExe)
Write-Launcher ("exeSize={0} bytes lastWrite={1:O}" -f $exeItem.Length, $exeItem.LastWriteTime)
Write-Launcher ("exeSha256={0}" -f (Get-FileHash -Algorithm SHA256 -LiteralPath $resolvedExe).Hash)
Write-Launcher ("workingDirectory={0}" -f $exeDirectory)
Write-Launcher ("appArgs={0}" -f ($(if ($argumentLine.Length -gt 0) { $argumentLine } else { "<none>" })))
if ($NoDumpSetup) {
    Write-Launcher "WER LocalDumps setup skipped because -NoDumpSetup was supplied."
} else {
    Enable-LocalDumps -ExeName (Split-Path -Leaf $resolvedExe) -Directory $dumpDirectoryPath
}

if ($airPlayLaunch) {
    if ([string]::IsNullOrWhiteSpace($AirPlayPrebuiltRoot)) {
        $AirPlayPrebuiltRoot = Join-Path $PSScriptRoot "third_party\prebuilt\airplay"
    }
    $packageRuntimeRoot = Join-Path $exeDirectory "runtime"
    $packageGStreamerRoot = Join-Path $packageRuntimeRoot "gstreamer"
    $packageDnssdRoot = Join-Path $packageRuntimeRoot "dnssd"
    $packageVcpkgBin = Join-Path $packageRuntimeRoot "vcpkg\bin"

    $resolvedAirPlayPrebuiltRoot = Get-FirstExistingDirectory -Candidates @($AirPlayPrebuiltRoot)
    $resolvedGStreamerRoot = Get-FirstExistingDirectory -Candidates @(
        $GStreamerRoot,
        $packageGStreamerRoot,
        (Join-Path $AirPlayPrebuiltRoot "gstreamer\1.0\msvc_x86_64"),
        (Join-Path $AirPlayPrebuiltRoot "gstreamer\msvc_x86_64"),
        (Join-Path $AirPlayPrebuiltRoot "gstreamer"),
        $env:GSTREAMER_1_0_ROOT_MSVC_X86_64,
        "D:\GitDeps\gstreamer\1.0\msvc_x86_64",
        "C:\gstreamer\1.0\msvc_x86_64"
    )
    $resolvedDnssdRoot = Get-FirstExistingDirectory -Candidates @(
        $DnssdRoot,
        $packageDnssdRoot,
        (Join-Path $AirPlayPrebuiltRoot "dnssd"),
        (Join-Path $AirPlayPrebuiltRoot "bonjour"),
        $env:DNSSD_ROOT_DIR,
        "D:\GitDeps\dnssd",
        "C:\Program Files\Bonjour SDK"
    )
    $resolvedVcpkgRoot = Get-FirstExistingDirectory -Candidates @(
        $VcpkgRoot,
        (Join-Path $AirPlayPrebuiltRoot "vcpkg"),
        (Join-Path $AirPlayPrebuiltRoot "vcpkg-root"),
        $env:NEARCAST_VCPKG_ROOT,
        $env:VCPKG_ROOT,
        "D:\GitRepos\vcpkg",
        "C:\vcpkg",
        "D:\vcpkg"
    )

    Write-Launcher ("AirPlay PrebuiltRoot={0}" -f ($(if ($resolvedAirPlayPrebuiltRoot) { $resolvedAirPlayPrebuiltRoot } else { "<not-found>" })))
    Write-Launcher ("AirPlay GStreamerRoot={0}" -f ($(if ($resolvedGStreamerRoot) { $resolvedGStreamerRoot } else { "<not-found>" })))
    Write-Launcher ("AirPlay DnssdRoot={0}" -f ($(if ($resolvedDnssdRoot) { $resolvedDnssdRoot } else { "<not-found>" })))
    Write-Launcher ("AirPlay VcpkgRoot={0} triplet={1}" -f ($(if ($resolvedVcpkgRoot) { $resolvedVcpkgRoot } else { "<not-found>" }), $VcpkgTriplet))

    $airPlayPathDirectories = New-Object System.Collections.Generic.List[string]
    if ($resolvedGStreamerRoot) {
        Add-UniquePathDirectory -Directories $airPlayPathDirectories -Directory (Join-Path $resolvedGStreamerRoot "bin")
        $gstPluginPath = Join-Path $resolvedGStreamerRoot "lib\gstreamer-1.0"
        if (Test-Path -LiteralPath $gstPluginPath -PathType Container) {
            $env:GST_PLUGIN_PATH = (Resolve-Path -LiteralPath $gstPluginPath).ProviderPath
            $env:GST_PLUGIN_SYSTEM_PATH_1_0 = $env:GST_PLUGIN_PATH
            Write-Launcher ("AirPlay GST_PLUGIN_PATH={0}" -f $env:GST_PLUGIN_PATH)

            $gstScanner = Join-Path $resolvedGStreamerRoot "libexec\gstreamer-1.0\gst-plugin-scanner.exe"
            if (Test-Path -LiteralPath $gstScanner -PathType Leaf) {
                $env:GST_PLUGIN_SCANNER = (Resolve-Path -LiteralPath $gstScanner).ProviderPath
                Write-Launcher ("AirPlay GST_PLUGIN_SCANNER={0}" -f $env:GST_PLUGIN_SCANNER)
            }
        }
    }
    if ($resolvedDnssdRoot) {
        Add-UniquePathDirectory -Directories $airPlayPathDirectories -Directory (Join-Path $resolvedDnssdRoot "Bin")
        Add-UniquePathDirectory -Directories $airPlayPathDirectories -Directory $resolvedDnssdRoot
        $dnssdDll = Join-Path $resolvedDnssdRoot "Bin\dnssd.dll"
        if (Test-Path -LiteralPath $dnssdDll -PathType Leaf) {
            $env:NEARCAST_DNSSD_DLL = (Resolve-Path -LiteralPath $dnssdDll).ProviderPath
            Write-Launcher ("AirPlay NEARCAST_DNSSD_DLL={0}" -f $env:NEARCAST_DNSSD_DLL)
        }
    }
    if ($resolvedVcpkgRoot) {
        Add-UniquePathDirectory -Directories $airPlayPathDirectories -Directory (Join-Path $resolvedVcpkgRoot ("installed\{0}\bin" -f $VcpkgTriplet))
    }
    Add-UniquePathDirectory -Directories $airPlayPathDirectories -Directory $packageVcpkgBin

    if ($airPlayPathDirectories.Count -gt 0) {
        $env:PATH = (($airPlayPathDirectories.ToArray() + @($env:PATH)) -join ";")
        Write-Launcher "AirPlay PATH directories prepended:"
        foreach ($directory in $airPlayPathDirectories) {
            Write-Launcher ("  {0}" -f $directory)
        }
    } else {
        Write-Launcher "AirPlay PATH was not changed because no dependency bin directories were found."
    }
}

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

if ($airPlayLaunch) {
    $airPlayDependencyDirectories = New-Object System.Collections.Generic.List[string]
    if ($airPlayPathDirectories) {
        foreach ($directory in $airPlayPathDirectories) {
            Add-UniquePathDirectory -Directories $airPlayDependencyDirectories -Directory $directory
        }
    }
    foreach ($directory in $searchDirectories) {
        Add-UniquePathDirectory -Directories $airPlayDependencyDirectories -Directory $directory
    }

    $airPlayDependencyProbes = @(
        @{ Label = "GStreamer core"; Patterns = @("gstreamer-1.0-0.dll", "libgstreamer-1.0-0.dll") },
        @{ Label = "GStreamer video"; Patterns = @("gstvideo-1.0-0.dll", "libgstvideo-1.0-0.dll") },
        @{ Label = "GStreamer app"; Patterns = @("gstapp-1.0-0.dll", "libgstapp-1.0-0.dll") },
        @{ Label = "GLib"; Patterns = @("glib-2.0-0.dll", "libglib-2.0-0.dll") },
        @{ Label = "DNSSD"; Patterns = @("dnssd.dll", "dns_sd.dll") },
        @{ Label = "OpenSSL crypto"; Patterns = @("libcrypto-*.dll", "libcrypto.dll") },
        @{ Label = "OpenSSL ssl"; Patterns = @("libssl-*.dll", "libssl.dll") },
        @{ Label = "libplist"; Patterns = @("plist-*.dll", "libplist-*.dll", "plist.dll", "libplist.dll") }
    )

    foreach ($probe in $airPlayDependencyProbes) {
        $found = Get-ExistingFileByPattern -Patterns $probe.Patterns -Directories $airPlayDependencyDirectories.ToArray()
        if ($found) {
            Write-Launcher ("airplay dependency OK: {0} -> {1}" -f $probe.Label, $found)
        } else {
            Write-Launcher ("airplay dependency WARNING: {0} not found by patterns [{1}]" -f $probe.Label, ($probe.Patterns -join ", "))
        }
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
$crashLikeExit = $false
$processAliveAfterObservation = -not $process.HasExited
if ($process.HasExited) {
    Write-Launcher ("process exited: exitCode={0}" -f (Format-ExitCode -ExitCode $process.ExitCode))
    $exitHex = ("0x{0:X8}" -f (ConvertTo-UnsignedExitCode -ExitCode $process.ExitCode))
    $crashLikeExit = $exitHex.StartsWith("0xC", [System.StringComparison]::OrdinalIgnoreCase)
    $explanation = Explain-ExitCode -ExitCode $process.ExitCode
    if ($explanation.Length -gt 0) {
        Write-Launcher $explanation
    }
} else {
    Write-Launcher ("process is still running after {0}s; startup did not immediately fail. pid={1}" -f $ObserveSeconds, $process.Id)
    Write-ProcessSnapshot -ProcessId $process.Id
}

if ($processAliveAfterObservation -and $StopAfterObservation) {
    Write-Launcher ("launcher cleanup: -StopAfterObservation supplied; force-stopping pid={0}. This is a smoke cleanup, not product shutdown validation." -f $process.Id)
    try {
        Stop-Process -Id $process.Id -Force -ErrorAction Stop
        $process.WaitForExit()
        $process.Refresh()
        Write-Launcher ("launcher cleanup complete: exitCode={0}" -f (Format-ExitCode -ExitCode $process.ExitCode))
        $processAliveAfterObservation = $false
    } catch {
        Write-Launcher ("launcher cleanup failed: {0}" -f $_.Exception.Message)
    }
}

Start-Sleep -Seconds 2
$dumps = @(Get-NewDumpFiles -Since $scriptStart.AddSeconds(-2) -Directory $dumpDirectoryPath)
if ($dumps.Count -eq 0 -and $crashLikeExit) {
    Write-Launcher "process exited with a crash-like status; waiting up to 15s for WER to finish writing a dump..."
    for ($i = 0; $i -lt 15 -and $dumps.Count -eq 0; ++$i) {
        Start-Sleep -Seconds 1
        $dumps = @(Get-NewDumpFiles -Since $scriptStart.AddSeconds(-2) -Directory $dumpDirectoryPath)
    }
}

if ($dumps.Count -gt 0) {
    Write-Launcher "new crash dump candidates:"
    $dumps | Select-Object -First 5 | ForEach-Object {
        Write-Launcher ("  {0}  lastWrite={1:O}  size={2}" -f $_.FullName, $_.LastWriteTime, $_.Length)
    }
} elseif (-not [string]::IsNullOrWhiteSpace($dumpDirectoryPath)) {
    Write-Launcher ("no new crash dump was found in {0}" -f $dumpDirectoryPath)
}

$logs = @(Get-NewAppLogs -Since $scriptStart.AddSeconds(-2) -ExeDirectory $exeDirectory)
if ($logs.Count -eq 0) {
    Write-Launcher "no new nearcast app log was found in the usual locations."
    Write-LogSearchSummary -ExeDirectory $exeDirectory
    if ($processAliveAfterObservation -and -not $NoDumpSetup) {
        $process.Refresh()
        if (-not $process.HasExited) {
            New-LiveProcessDump -ProcessId $process.Id -Directory $dumpDirectoryPath -Reason "the process is still running but no app log was found" | Out-Null
        }
    }
    Write-Launcher "If the process exited with 0xC0000135/0xC000007B/0xC0000142, it likely failed before wWinMain and before app logging."
    Write-Launcher "If the process exited with 0xC0000005 and a .dmp appeared above, share that dump path for native crash analysis."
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
