[CmdletBinding()]
param(
    [string]$MsiPath = "",

    [string]$LogPath = "",
    [string]$ResultPath = "",
    [string]$InstallDir = "$env:ProgramFiles\NearCast",
    [string]$ExpectedVersion = "",

    [switch]$Elevate,
    [switch]$JsonOnly,
    [switch]$NoProgress,
    [switch]$SkipCloseNearCast,

    [ValidateRange(3, 120)]
    [int]$CloseTimeoutSeconds = 20,

    [ValidateRange(1, 30)]
    [int]$PollSeconds = 1
)

$ErrorActionPreference = "Stop"

$prerequisiteModulePath = Join-Path $PSScriptRoot 'NearCast-InstallPrerequisites.psm1'
$script:PrerequisiteModuleAvailable = Test-Path -LiteralPath $prerequisiteModulePath -PathType Leaf
$script:PrerequisiteMode = if ($script:PrerequisiteModuleAvailable) { 'InstalledDependencyGate' } else { 'LegacyStartupFallback' }
if ($script:PrerequisiteModuleAvailable) {
    try {
        Import-Module $prerequisiteModulePath -Force -ErrorAction Stop
        if ($null -eq (Get-Command Invoke-NearCastInstalledPrerequisites -ErrorAction SilentlyContinue)) {
            throw 'Invoke-NearCastInstalledPrerequisites was not exported by the module.'
        }
    } catch {
        throw "NearCast prerequisite module could not be loaded: $($_.Exception.Message)"
    }
}

function Join-ProcessArguments {
    param([string[]]$Arguments)

    $quoted = foreach ($argument in $Arguments) {
        if ($null -eq $argument) {
            '""'
        } elseif ($argument -notmatch '[\s"]') {
            $argument
        } else {
            '"' + ($argument -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
        }
    }
    return ($quoted -join " ")
}

function Resolve-FullPath {
    param([string]$PathValue)
    return [System.IO.Path]::GetFullPath($PathValue)
}

function Test-IsAdministrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Write-ProgressLine {
    param([string]$Message)
    if (-not $script:QuietProgress) {
        Write-Host ("[{0}] {1}" -f (Get-Date).ToString("HH:mm:ss"), $Message)
    }
}

function ConvertTo-JsonText {
    param($Value)
    return ($Value | ConvertTo-Json -Depth 8)
}

function Save-Result {
    param($Result)

    $json = ConvertTo-JsonText $Result
    if (-not [string]::IsNullOrWhiteSpace($script:ResolvedResultPath)) {
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $script:ResolvedResultPath) | Out-Null
        Set-Content -LiteralPath $script:ResolvedResultPath -Value $json -Encoding UTF8
    }
    Write-Output $json
}

function Normalize-Version {
    param([string]$Value)

    if ([string]::IsNullOrWhiteSpace($Value)) {
        return ""
    }
    $clean = $Value.Trim().TrimStart("v", "V")
    $match = [regex]::Match($clean, '(\d+\.\d+\.\d+(?:\.\d+)?)')
    if ($match.Success) {
        return $match.Groups[1].Value
    }
    return $clean
}

function Get-VersionFromMsiFileName {
    param([string]$Path)

    $name = Split-Path -Leaf $Path
    if ($name -match '^NearCast-(.+)-windows-x64\.msi$') {
        return Normalize-Version $matches[1]
    }
    return ""
}

function ConvertTo-VersionObject {
    param([string]$Value)

    $clean = Normalize-Version $Value
    if ([string]::IsNullOrWhiteSpace($clean)) {
        return $null
    }

    $match = [regex]::Match($clean, '^(\d+)\.(\d+)\.(\d+)(?:\.(\d+))?')
    if (-not $match.Success) {
        return $null
    }

    $major = [int]$match.Groups[1].Value
    $minor = [int]$match.Groups[2].Value
    $build = [int]$match.Groups[3].Value
    $revision = if ($match.Groups[4].Success) { [int]$match.Groups[4].Value } else { 0 }
    return [System.Version]::new($major, $minor, $build, $revision)
}

function Compare-VersionValues {
    param(
        [string]$Left,
        [string]$Right
    )

    $leftVersion = ConvertTo-VersionObject $Left
    $rightVersion = ConvertTo-VersionObject $Right
    if ($null -eq $leftVersion -or $null -eq $rightVersion) {
        return $null
    }
    return $leftVersion.CompareTo($rightVersion)
}

function Get-NearCastInstalledProducts {
    $registryPaths = @(
        "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*",
        "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*"
    )

    $products = foreach ($registryPath in $registryPaths) {
        $items = @(Get-ItemProperty -Path $registryPath -ErrorAction SilentlyContinue)
        foreach ($item in $items) {
            $displayName = [string]$item.DisplayName
            if ([string]::IsNullOrWhiteSpace($displayName) -or ($displayName -notlike "NearCast*" -and $displayName -notlike "NearHub Cast*")) {
                continue
            }

            $productCode = ""
            if ([string]$item.PSChildName -match '^\{[0-9A-Fa-f-]{36}\}$') {
                $productCode = [string]$item.PSChildName
            } elseif ([string]$item.UninstallString -match '\{[0-9A-Fa-f-]{36}\}') {
                $productCode = $matches[0]
            } elseif ([string]$item.QuietUninstallString -match '\{[0-9A-Fa-f-]{36}\}') {
                $productCode = $matches[0]
            }

            # MSI exposes only X.Y.Z. Prefer the installed executable's full
            # version when it belongs to the same logical product version.
            $installedVersion = [string]$item.DisplayVersion
            $installLocation = [string]$item.InstallLocation
            if ([string]::IsNullOrWhiteSpace($installLocation)) {
                $installLocation = Join-Path $env:ProgramFiles 'NearCast'
            }
            $installedExe = Join-Path $installLocation 'nearcast.exe'
            if (Test-Path -LiteralPath $installedExe -PathType Leaf) {
                $fileVersion = (Get-Item -LiteralPath $installedExe).VersionInfo.ProductVersion
                $logical = Normalize-Version $installedVersion
                $full = Normalize-Version $fileVersion
                if ($logical -match '^\d+\.\d+\.\d+$' -and $full -match ('^' + [regex]::Escape($logical) + '\.\d+$')) {
                    $installedVersion = $full
                }
            }
            [pscustomobject]@{
                displayName = $displayName
                displayVersion = $installedVersion
                publisher = [string]$item.Publisher
                installLocation = [string]$item.InstallLocation
                productCode = $productCode
                uninstallString = [string]$item.UninstallString
                quietUninstallString = [string]$item.QuietUninstallString
                registryKey = [string]$item.PSPath
            }
        }
    }

    return @(
        $products |
            Sort-Object -Property productCode, displayName, displayVersion -Unique |
            Sort-Object -Property `
                @{ Expression = { if ($_.displayName -eq "NearCast") { 0 } else { 1 } } },
                @{ Expression = {
                    $version = ConvertTo-VersionObject $_.displayVersion
                    if ($null -eq $version) { [System.Version]::new(0, 0, 0, 0) } else { $version }
                }; Descending = $true }
    )
}

function Invoke-PreInstallDowngradeUninstall {
    param(
        [string]$TargetVersion,
        [string]$InstallLogPath
    )

    $targetClean = Normalize-Version $TargetVersion
    $result = [ordered]@{
        attempted = $false
        needed = $false
        success = $true
        targetVersion = $targetClean
        skippedReason = ""
        installedProducts = @()
        uninstallAttempts = @()
        errors = @()
    }

    $targetVersionObject = ConvertTo-VersionObject $targetClean
    if ($null -eq $targetVersionObject) {
        $result.skippedReason = "TargetVersionUnavailable"
        return $result
    }

    $products = @(Get-NearCastInstalledProducts)
    $result.installedProducts = @($products)
    if ($products.Count -eq 0) {
        $result.skippedReason = "NoInstalledNearCast"
        return $result
    }

    $newerProducts = New-Object System.Collections.Generic.List[object]
    foreach ($product in $products) {
        $comparison = Compare-VersionValues -Left $product.displayVersion -Right $targetClean
        if ($null -ne $comparison -and $comparison -gt 0) {
            $newerProducts.Add($product)
        }
    }

    if ($newerProducts.Count -eq 0) {
        $result.skippedReason = "InstalledVersionNotNewer"
        return $result
    }

    $result.needed = $true
    $result.attempted = $true

    $logDirectory = Split-Path -Parent $InstallLogPath
    $baseName = [System.IO.Path]::GetFileNameWithoutExtension($InstallLogPath)
    foreach ($product in $newerProducts) {
        $safeVersion = Normalize-Version $product.displayVersion
        if ([string]::IsNullOrWhiteSpace($safeVersion)) {
            $safeVersion = "unknown"
        }
        $safeCode = if ([string]::IsNullOrWhiteSpace($product.productCode)) {
            "no-product-code"
        } else {
            ($product.productCode -replace '[{}]', '' -replace '[^0-9A-Za-z-]', '')
        }
        $uninstallLogPath = Join-Path $logDirectory ("{0}-downgrade-uninstall-{1}-{2}.log" -f $baseName, $safeVersion, $safeCode)
        $attempt = [ordered]@{
            displayName = $product.displayName
            installedVersion = $product.displayVersion
            targetVersion = $targetClean
            productCode = $product.productCode
            logPath = $uninstallLogPath
            exitCode = $null
            success = $false
            error = ""
        }

        if ([string]::IsNullOrWhiteSpace($product.productCode)) {
            $attempt.error = "Cannot find MSI product code for installed NearCast."
            $result.errors += $attempt.error
            $result.uninstallAttempts += $attempt
            $result.success = $false
            continue
        }

        Write-ProgressLine ("Installed NearCast {0} is newer than target {1}; uninstalling before downgrade." -f $product.displayVersion, $targetClean)
        Remove-Item -LiteralPath $uninstallLogPath -Force -ErrorAction SilentlyContinue
        $msiArgs = @("/x", $product.productCode, "/qn", "/norestart", "/L*V", $uninstallLogPath)
        try {
            $process = Start-Process -FilePath msiexec.exe -ArgumentList (Join-ProcessArguments $msiArgs) -Wait -PassThru -WindowStyle Hidden
            $attempt.exitCode = $process.ExitCode
            $attempt.success = ($process.ExitCode -eq 0 -or $process.ExitCode -eq 3010)
            if (-not $attempt.success) {
                $attempt.error = "msiexec uninstall failed with exit code $($process.ExitCode)."
                $result.errors += $attempt.error
                $result.success = $false
            }
        } catch {
            $attempt.error = $_.Exception.Message
            $result.errors += $attempt.error
            $result.success = $false
        }

        $result.uninstallAttempts += $attempt
    }

    return $result
}

function Get-ExecutableInfo {
    param([string]$ExePath)

    $info = [ordered]@{
        path = $ExePath
        exists = $false
        versionOutput = ""
        productVersion = ""
        fileVersion = ""
        fileBuildPart = $null
        sha256 = ""
    }

    if (-not (Test-Path -LiteralPath $ExePath -PathType Leaf)) {
        return $info
    }

    $info.exists = $true
    try {
        $info.versionOutput = (& $ExePath --version 2>&1 | Out-String).Trim()
    } catch {
        $info.versionOutput = $_.Exception.Message
    }

    try {
        $versionInfo = (Get-Item -LiteralPath $ExePath).VersionInfo
        $info.productVersion = $versionInfo.ProductVersion
        $info.fileVersion = $versionInfo.FileVersion
        $info.fileBuildPart = $versionInfo.FileBuildPart
    } catch {
    }

    try {
        $info.sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $ExePath).Hash
    } catch {
    }

    return $info
}

function Get-LogSummary {
    param([string]$Path)

    $summary = [ordered]@{
        exists = $false
        msiStatusCode = $null
        mainEngineExitCode = $null
        productVersion = ""
        productMessage = ""
        nearcastFileDecision = ""
        closeApplicationSeen = $false
        closeApplicationResult = ""
        removeFilesSeen = $false
        cleanupComponentSeen = $false
        removeExistingProductsSeen = $false
        insufficientPrivileges = $false
        userCancelled = $false
        anotherInstallInProgress = $false
        fileNotReplaced = $false
        returnValue3Seen = $false
        failureLines = @()
    }

    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        return $summary
    }

    $summary.exists = $true
    $lines = @(Get-Content -LiteralPath $Path -ErrorAction SilentlyContinue)
    $failures = New-Object System.Collections.Generic.List[string]

    foreach ($line in $lines) {
        if ($line -match 'Installation success or error status:\s*(\d+)') {
            $summary.msiStatusCode = [int]$matches[1]
        }
        if ($line -match 'MainEngineThread is returning\s+(-?\d+)') {
            $summary.mainEngineExitCode = [int]$matches[1]
        }
        if ($line -match 'Product Version:\s*([0-9]+\.[0-9]+\.[0-9]+)') {
            $summary.productVersion = $matches[1]
        }
        if ($line -match 'Product:\s*NearCast\s*--\s*(.+)$') {
            $summary.productMessage = $matches[1].Trim()
        }
        if ($line -match 'Wix4CloseApplications') {
            $summary.closeApplicationSeen = $true
            if ($line -match 'Return value\s+(\d+)') {
                $summary.closeApplicationResult = $matches[1]
            }
        }
        if ($line -match 'Doing action:\s*RemoveFiles|Action start .*RemoveFiles') {
            $summary.removeFilesSeen = $true
        }
        if ($line -match 'cmp_RemoveLegacyNearCastExe|RemoveLegacyNearCastExe') {
            $summary.cleanupComponentSeen = $true
        }
        if ($line -match 'RemoveExistingProducts') {
            $summary.removeExistingProductsSeen = $true
        }
        if ($line -match 'File:\s*.*\\NearCast\\nearcast\.exe;\s*(.+)$') {
            $summary.nearcastFileDecision = $matches[1].Trim()
            if ($line -match "Won't Overwrite") {
                $summary.fileNotReplaced = $true
            }
        }
        if ($line -match 'insufficient privileges|Error 1925') {
            $summary.insufficientPrivileges = $true
        }
        if ($line -match 'User cancelled|User canceled|error status:\s*1602') {
            $summary.userCancelled = $true
        }
        if ($line -match 'another installation is already in progress|error status:\s*1618') {
            $summary.anotherInstallInProgress = $true
        }
        if ($line -match 'Return value 3') {
            $summary.returnValue3Seen = $true
        }

        $isNoise = $line -match 'Note:\s*1:\s*2228'
        $looksBad = $line -match '(?i)(installation failed|error status:\s*[1-9]\d*|Return value 3|insufficient privileges|Error 1925|Won''t Overwrite.*nearcast\.exe)'
        if ($looksBad -and -not $isNoise) {
            $failures.Add($line)
        }
    }

    if ($failures.Count -gt 0) {
        $start = [Math]::Max(0, $failures.Count - 20)
        $summary.failureLines = @($failures.GetRange($start, $failures.Count - $start))
    }

    return $summary
}

function Get-FailureReason {
    param(
        [int]$ExitCode,
        $LogSummary,
        $Validation
    )

    if ($ExitCode -eq 0 -or $ExitCode -eq 3010) {
        if ($Validation.versionMatched) {
            if ($ExitCode -eq 3010) {
                return "SuccessRebootRequired"
            }
            return "Success"
        }
        return "InstallCompletedButValidationFailed"
    }

    if ($ExitCode -eq 740 -or $LogSummary.insufficientPrivileges) {
        return "ElevationRequiredOrInsufficientPrivileges"
    }
    if ($ExitCode -eq 1602 -or $LogSummary.userCancelled) {
        return "UserCancelled"
    }
    if ($ExitCode -eq 1618 -or $LogSummary.anotherInstallInProgress) {
        return "AnotherInstallInProgress"
    }
    if ($ExitCode -eq 1619) {
        return "MsiPackageCouldNotBeOpened"
    }
    if ($ExitCode -eq 1638) {
        return "AnotherVersionAlreadyInstalled"
    }
    if ($LogSummary.fileNotReplaced) {
        return "NearCastExeWasNotReplaced"
    }
    if ($LogSummary.returnValue3Seen) {
        return "MsiFatalActionFailure"
    }
    return "MsiExecFailed"
}

function Test-VersionMatch {
    param(
        $ExecutableInfo,
        [string]$Expected,
        [string]$MsiProductVersion
    )

    $expectedClean = Normalize-Version $Expected
    if ([string]::IsNullOrWhiteSpace($expectedClean)) {
        $expectedClean = Normalize-Version $MsiProductVersion
    }

    $result = [ordered]@{
        expectedVersion = $expectedClean
        versionMatched = $false
        message = ""
    }

    if (-not $ExecutableInfo.exists) {
        $result.message = "Installed nearcast.exe was not found."
        return $result
    }

    if ([string]::IsNullOrWhiteSpace($expectedClean)) {
        $hasAnyVersion = -not [string]::IsNullOrWhiteSpace($ExecutableInfo.productVersion) -or
            -not [string]::IsNullOrWhiteSpace($ExecutableInfo.fileVersion) -or
            -not [string]::IsNullOrWhiteSpace($ExecutableInfo.versionOutput)
        $result.versionMatched = $hasAnyVersion
        $result.message = if ($hasAnyVersion) { "Executable exists and exposes version data." } else { "Executable exists but exposes no version data." }
        return $result
    }

    $versionOutput = [string]$ExecutableInfo.versionOutput
    $productVersion = [string]$ExecutableInfo.productVersion
    $fileVersion = [string]$ExecutableInfo.fileVersion
    $expectedWithPrefix = "v$expectedClean"
    $match = $false

    if ($productVersion -eq $expectedClean -or $productVersion -eq $expectedWithPrefix) {
        $match = $true
    }
    if ($fileVersion -eq $expectedClean -or ($expectedClean -match '^\d+\.\d+\.\d+$' -and $fileVersion -eq "$expectedClean.0")) {
        $match = $true
    }
    if ($versionOutput -match ('(?<![0-9.])v?' + [regex]::Escape($expectedClean) + '(?![0-9.])')) {
        $match = $true
    }

    $result.versionMatched = $match
    $result.message = if ($match) {
        "Installed nearcast.exe matches expected version $expectedClean."
    } else {
        "Installed nearcast.exe does not match expected version $expectedClean."
    }
    return $result
}

function Get-LatestInstallerPhase {
    param([string]$Path)

    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        return ""
    }

    $tail = @(Get-Content -LiteralPath $Path -Tail 80 -ErrorAction SilentlyContinue)
    for ($index = $tail.Count - 1; $index -ge 0; --$index) {
        $line = $tail[$index]
        if ($line -match 'File:\s*.*\\NearCast\\nearcast\.exe;\s*(.+)$') {
            return "nearcast.exe: $($matches[1].Trim())"
        }
        if ($line -match 'Product:\s*NearCast\s*--\s*(.+)$') {
            return "NearCast: $($matches[1].Trim())"
        }
        if ($line -match 'Doing action:\s*([A-Za-z0-9_]+)') {
            return "MSI action: $($matches[1])"
        }
        if ($line -match 'Action start .*:\s*([A-Za-z0-9_]+)\.') {
            return "MSI action: $($matches[1])"
        }
    }
    return ""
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

function Wait-NearCastProcessesExit {
    param(
        [DateTime]$Deadline,
        [int]$StableMilliseconds = 1000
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

function Stop-NearCastBeforeInstall {
    param([int]$TimeoutSeconds)

    $result = [ordered]@{
        attempted = $true
        skipped = $false
        found = $false
        killAttempted = $false
        killed = $false
        stillRunning = $false
        initialProcesses = @()
        killedProcessIds = @()
        remainingProcesses = @()
        errors = @()
    }

    if ($SkipCloseNearCast) {
        $result.attempted = $false
        $result.skipped = $true
        return $result
    }

    $initial = @(Get-NearCastProcessSnapshot)
    $result.initialProcesses = @($initial)
    if ($initial.Count -eq 0) {
        return $result
    }

    $result.found = $true
    Write-ProgressLine ("Killing running NearCast before install. processes={0}" -f $initial.Count)

    $forceDeadline = (Get-Date).AddSeconds($TimeoutSeconds)
    do {
        $remaining = @(Get-NearCastProcessSnapshot)
        if ($remaining.Count -eq 0) {
            break
        }

        foreach ($snapshot in $remaining) {
            try {
                $result.killAttempted = $true
                Stop-Process -Id $snapshot.id -Force -ErrorAction Stop
                $result.killed = $true
                $result.killedProcessIds += $snapshot.id
            } catch {
                $result.errors += ("Stop-Process pid={0}: {1}" -f $snapshot.id, $_.Exception.Message)
            }
        }

        Start-Sleep -Milliseconds 500
    } while ((Get-Date) -lt $forceDeadline)

    Wait-NearCastProcessesExit -Deadline (Get-Date).AddSeconds(2) -StableMilliseconds 1000 | Out-Null
    $final = @(Get-NearCastProcessSnapshot)
    $result.remainingProcesses = @($final)
    $result.stillRunning = ($final.Count -gt 0)
    return $result
}

function Invoke-ElevatedSelf {
    $scriptPath = $PSCommandPath
    if ([string]::IsNullOrWhiteSpace($scriptPath)) {
        throw "Cannot elevate because PSCommandPath is empty."
    }

    $args = @(
        "-NoProfile",
        "-ExecutionPolicy", "Bypass",
        "-File", $scriptPath,
        "-MsiPath", $script:ResolvedMsiPath,
        "-LogPath", $script:ResolvedLogPath,
        "-ResultPath", $script:ResolvedResultPath,
        "-InstallDir", $script:ResolvedInstallDir,
        "-CloseTimeoutSeconds", [string]$CloseTimeoutSeconds,
        "-PollSeconds", [string]$PollSeconds
    )
    if (-not [string]::IsNullOrWhiteSpace($ExpectedVersion)) {
        $args += @("-ExpectedVersion", $ExpectedVersion)
    }
    if ($SkipCloseNearCast) {
        $args += "-SkipCloseNearCast"
    }
    if ($JsonOnly) {
        $args += "-JsonOnly"
    }
    if ($NoProgress) {
        $args += "-NoProgress"
    }

    Write-ProgressLine "Requesting elevation through UAC..."
    try {
        $process = Start-Process -FilePath powershell.exe -ArgumentList (Join-ProcessArguments $args) -Verb RunAs -Wait -PassThru
    } catch {
        $result = New-BaseResult
        $result.success = $false
        $result.reason = "UserCancelledOrElevationFailed"
        $result.error = $_.Exception.Message
        $result.finishedAtUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
        Save-Result $result
        exit 740
    }

    if (Test-Path -LiteralPath $script:ResolvedResultPath -PathType Leaf) {
        Get-Content -LiteralPath $script:ResolvedResultPath -Raw
    }
    exit $process.ExitCode
}

function New-BaseResult {
    return [ordered]@{
        success = $false
        reason = ""
        error = ""
        startedAtUtc = $script:StartedAtUtc
        finishedAtUtc = ""
        durationSeconds = $null
        isAdministrator = $script:IsAdmin
        elevatedRequested = [bool]$Elevate
        msiPath = $script:ResolvedMsiPath
        logPath = $script:ResolvedLogPath
        resultPath = $script:ResolvedResultPath
        installDir = $script:ResolvedInstallDir
        preInstallClose = $null
        preInstallDowngrade = $null
        msiexecExitCode = $null
        nearCastInstalled = $false
        dependenciesReady = $(if ($script:PrerequisiteModuleAvailable) { $false } else { $null })
        dependencyCheckSkipped = $false
        prerequisiteMode = $script:PrerequisiteMode
        prerequisiteModuleAvailable = $script:PrerequisiteModuleAvailable
        compatibilityWarning = ''
        vcRuntime = $null
        bonjour = $null
        gstreamer = $null
        rebootRequired = $false
        logSummary = $null
        installedExe = $null
        validation = $null
    }
}

$script:QuietProgress = [bool]($JsonOnly -or $NoProgress)
$script:Started = Get-Date
$script:StartedAtUtc = $script:Started.ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
$script:IsAdmin = Test-IsAdministrator

try {
    if ([string]::IsNullOrWhiteSpace($MsiPath)) {
        throw "-MsiPath must be supplied."
    }

    $script:ResolvedMsiPath = Resolve-FullPath $MsiPath
    if (-not (Test-Path -LiteralPath $script:ResolvedMsiPath -PathType Leaf)) {
        throw "MSI was not found: $script:ResolvedMsiPath"
    }
    if ([string]::IsNullOrWhiteSpace($ExpectedVersion)) {
        $inferredVersion = Get-VersionFromMsiFileName -Path $script:ResolvedMsiPath
        if (-not [string]::IsNullOrWhiteSpace($inferredVersion)) {
            $ExpectedVersion = "v$inferredVersion"
        }
    }

    if ([string]::IsNullOrWhiteSpace($LogPath)) {
        $directory = Split-Path -Parent $script:ResolvedMsiPath
        $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
        $LogPath = Join-Path $directory "nearcast-install-$stamp.log"
    }
    $script:ResolvedLogPath = Resolve-FullPath $LogPath

    if ([string]::IsNullOrWhiteSpace($ResultPath)) {
        $script:ResolvedResultPath = [System.IO.Path]::ChangeExtension($script:ResolvedLogPath, ".result.json")
    } else {
        $script:ResolvedResultPath = Resolve-FullPath $ResultPath
    }

    $script:ResolvedInstallDir = Resolve-FullPath $InstallDir
} catch {
    $script:ResolvedMsiPath = $MsiPath
    $script:ResolvedLogPath = $LogPath
    $script:ResolvedResultPath = $ResultPath
    $script:ResolvedInstallDir = $InstallDir
    $result = New-BaseResult
    $result.reason = "InvalidArguments"
    $result.error = $_.Exception.Message
    $result.finishedAtUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
    Save-Result $result
    exit 3
}

if (-not $script:IsAdmin) {
    if ($Elevate) {
        Invoke-ElevatedSelf
    }

    $result = New-BaseResult
    $result.reason = "ElevationRequired"
    $result.error = "NearCast MSI is per-machine and requires an elevated PowerShell session. Re-run as administrator or pass -Elevate for an interactive UAC prompt."
    $result.finishedAtUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
    Save-Result $result
    exit 740
}

$result = New-BaseResult
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $script:ResolvedLogPath) | Out-Null
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $script:ResolvedResultPath) | Out-Null
Remove-Item -LiteralPath $script:ResolvedLogPath -Force -ErrorAction SilentlyContinue

$preInstallClose = Stop-NearCastBeforeInstall -TimeoutSeconds $CloseTimeoutSeconds
$result.preInstallClose = $preInstallClose
if ($preInstallClose.stillRunning) {
    $result.reason = "NearCastStillRunning"
    $result.error = "nearcast.exe is still running after pre-install close attempts."
    $result.finishedAtUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
    $result.durationSeconds = [Math]::Round(((Get-Date) - $script:Started).TotalSeconds, 3)
    Save-Result $result
    exit 5
}

$preInstallDowngrade = Invoke-PreInstallDowngradeUninstall -TargetVersion $ExpectedVersion -InstallLogPath $script:ResolvedLogPath
$result.preInstallDowngrade = $preInstallDowngrade
if (-not $preInstallDowngrade.success) {
    $result.reason = "DowngradeUninstallFailed"
    $result.error = ($preInstallDowngrade.errors -join "; ")
    $result.finishedAtUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
    $result.durationSeconds = [Math]::Round(((Get-Date) - $script:Started).TotalSeconds, 3)
    Save-Result $result
    exit 6
}

Write-ProgressLine "Starting NearCast MSI install."
Write-ProgressLine "MSI: $script:ResolvedMsiPath"
Write-ProgressLine "Log: $script:ResolvedLogPath"

$msiArgs = @("/i", $script:ResolvedMsiPath, "/qn", "/norestart", "/L*V", $script:ResolvedLogPath)
$msiProcess = Start-Process -FilePath msiexec.exe -ArgumentList (Join-ProcessArguments $msiArgs) -PassThru -WindowStyle Hidden
$lastPhase = ""

while (-not $msiProcess.HasExited) {
    Start-Sleep -Seconds $PollSeconds
    $phase = Get-LatestInstallerPhase -Path $script:ResolvedLogPath
    if (-not [string]::IsNullOrWhiteSpace($phase) -and $phase -ne $lastPhase) {
        Write-ProgressLine $phase
        $lastPhase = $phase
    }
    try {
        $msiProcess.Refresh()
    } catch {
        break
    }
}

$msiProcess.WaitForExit()
$exitCode = $msiProcess.ExitCode
$logSummary = Get-LogSummary -Path $script:ResolvedLogPath
$exePath = Join-Path $script:ResolvedInstallDir "nearcast.exe"
$installedExe = Get-ExecutableInfo -ExePath $exePath
$validation = Test-VersionMatch -ExecutableInfo $installedExe -Expected $ExpectedVersion -MsiProductVersion $logSummary.productVersion
$reason = Get-FailureReason -ExitCode $exitCode -LogSummary $logSummary -Validation $validation

$result.msiexecExitCode = $exitCode
$result.rebootRequired = ($exitCode -eq 3010)
$result.logSummary = $logSummary
$result.installedExe = $installedExe
$result.validation = $validation
$result.reason = $reason
$msiSucceeded = ($exitCode -eq 0 -or $exitCode -eq 3010) -and $validation.versionMatched
$result.nearCastInstalled = $msiSucceeded
$result.success = $msiSucceeded

if ($msiSucceeded -and $script:PrerequisiteModuleAvailable) {
    try {
        $prerequisites = Invoke-NearCastInstalledPrerequisites `
            -InstallDir $script:ResolvedInstallDir `
            -StatusCallback { param($Message) Write-ProgressLine $Message }
        $result.dependenciesReady = [bool]$prerequisites.dependenciesReady
        $result.vcRuntime = $prerequisites.vcRuntime
        $result.bonjour = $prerequisites.bonjour
        $result.gstreamer = $prerequisites.gstreamer
        $result.rebootRequired = [bool]($result.rebootRequired -or $prerequisites.rebootRequired)
        if (-not $prerequisites.success) {
            $result.success = $false
            $result.reason = 'NearCastInstalledDependencyFailed'
            $result.error = "NearCast is installed, but dependency installation or validation failed: $($prerequisites.reason). $($prerequisites.error)"
        }
    } catch {
        $result.success = $false
        $result.dependenciesReady = $false
        $result.reason = 'NearCastInstalledDependencyFailed'
        $result.error = "NearCast is installed, but dependency installation or validation failed: $($_.Exception.Message)"
    }
} elseif ($msiSucceeded) {
    $result.dependenciesReady = $null
    $result.dependencyCheckSkipped = $true
    $result.compatibilityWarning = 'NearCast prerequisite module is unavailable; continuing the legacy install flow. NearCast will verify VC Runtime, Bonjour, and GStreamer at first startup.'
    Write-ProgressLine $result.compatibilityWarning
}

$finished = Get-Date
$result.finishedAtUtc = $finished.ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
$result.durationSeconds = [Math]::Round(($finished - $script:Started).TotalSeconds, 3)

if ($result.success) {
    Write-ProgressLine "NearCast install completed successfully."
    Save-Result $result
    exit 0
}

Write-ProgressLine ("NearCast install failed: {0}" -f $result.reason)
Save-Result $result
if ($exitCode -eq 0 -or $exitCode -eq 3010) {
    exit 2
}
exit $exitCode
