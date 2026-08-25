$script:NearCastMinimumVcRuntimeVersion = [version]'14.44.35211.0'
$script:NearCastVcRuntimeRegistryPath = 'SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64'
$script:NearCastMinimumBonjourVersion = [version]'3.0.0.0'

function ConvertTo-NearCastExecutablePath {
    param([string]$CommandLine)

    if ([string]::IsNullOrWhiteSpace($CommandLine)) {
        return ''
    }
    $trimmed = $CommandLine.Trim()
    if ($trimmed.StartsWith('"')) {
        $closingQuote = $trimmed.IndexOf('"', 1)
        if ($closingQuote -gt 1) {
            return $trimmed.Substring(1, $closingQuote - 1)
        }
    }
    return ($trimmed -split '\s+', 2)[0]
}

function Get-NearCastBonjourState {
    [CmdletBinding()]
    param(
        [version]$MinimumVersion = $script:NearCastMinimumBonjourVersion,
        [scriptblock]$ServiceProvider
    )

    $services = @()
    $errorMessage = ''
    try {
        if ($null -ne $ServiceProvider) {
            $services = @(& $ServiceProvider)
        } else {
            $services = @(Get-CimInstance Win32_Service `
                -Filter "Name='Bonjour Service' OR Name='mDNSResponder'" `
                -ErrorAction Stop)
        }
    } catch {
        $errorMessage = $_.Exception.Message
    }

    $selected = $services | Where-Object { $_.Name -eq 'Bonjour Service' } | Select-Object -First 1
    if ($null -eq $selected) {
        $selected = $services | Select-Object -First 1
    }
    $executablePath = if ($null -ne $selected) {
        ConvertTo-NearCastExecutablePath -CommandLine ([string]$selected.PathName)
    } else { '' }
    $version = [version]'0.0.0.0'
    if (-not [string]::IsNullOrWhiteSpace($executablePath) -and
            (Test-Path -LiteralPath $executablePath -PathType Leaf)) {
        $versionText = (Get-Item -LiteralPath $executablePath).VersionInfo.ProductVersion
        if ([string]::IsNullOrWhiteSpace($versionText)) {
            $versionText = (Get-Item -LiteralPath $executablePath).VersionInfo.FileVersion
        }
        $normalized = ([string]$versionText) -replace ',', '.'
        [version]$parsed = $null
        if ([version]::TryParse($normalized, [ref]$parsed)) {
            $version = $parsed
        }
    }

    $installed = $null -ne $selected
    $versionSufficient = $installed -and $version -ge $MinimumVersion
    $running = $installed -and ([string]$selected.State -eq 'Running')
    return [pscustomobject][ordered]@{
        installed = $installed
        serviceName = if ($installed) { [string]$selected.Name } else { '' }
        serviceState = if ($installed) { [string]$selected.State } else { '' }
        running = $running
        executablePath = $executablePath
        version = $version.ToString()
        minimumVersion = $MinimumVersion.ToString()
        versionSufficient = $versionSufficient
        reason = if (-not [string]::IsNullOrWhiteSpace($errorMessage)) { 'ServiceQueryFailed' }
            elseif (-not $installed) { 'Missing' }
            elseif (-not $versionSufficient) { 'VersionTooOld' }
            elseif (-not $running) { 'ServiceStopped' }
            else { 'Ready' }
        error = $errorMessage
    }
}

function ConvertTo-NearCastVcRuntimeVersion {
    param($Values)

    if ($null -eq $Values) {
        return [version]'0.0.0.0'
    }

    return [version]::new(
        [int]$Values.Major,
        [int]$Values.Minor,
        [int]$Values.Bld,
        [int]$Values.Rbld)
}

function Test-NearCastVcRuntimeVersion {
    [CmdletBinding()]
    param(
        [bool]$Installed,
        [version]$Version,
        [version]$MinimumVersion = $script:NearCastMinimumVcRuntimeVersion
    )

    return $Installed -and $null -ne $Version -and $Version -ge $MinimumVersion
}

function Get-NearCastVcRuntimeState {
    [CmdletBinding()]
    param(
        [version]$MinimumVersion = $script:NearCastMinimumVcRuntimeVersion,
        [scriptblock]$RegistryReader
    )

    $values = $null
    $registryReadable = $false
    $errorMessage = ''
    try {
        if ($null -ne $RegistryReader) {
            $values = & $RegistryReader
        } else {
            $baseKey = [Microsoft.Win32.RegistryKey]::OpenBaseKey(
                [Microsoft.Win32.RegistryHive]::LocalMachine,
                [Microsoft.Win32.RegistryView]::Registry64)
            try {
                $key = $baseKey.OpenSubKey($script:NearCastVcRuntimeRegistryPath, $false)
                if ($null -ne $key) {
                    try {
                        $values = [pscustomobject]@{
                            Installed = $key.GetValue('Installed', 0)
                            Major = $key.GetValue('Major', 0)
                            Minor = $key.GetValue('Minor', 0)
                            Bld = $key.GetValue('Bld', 0)
                            Rbld = $key.GetValue('Rbld', 0)
                        }
                    } finally {
                        $key.Dispose()
                    }
                }
            } finally {
                $baseKey.Dispose()
            }
        }
        $registryReadable = $null -ne $values
    } catch {
        $errorMessage = $_.Exception.Message
    }

    $installed = $registryReadable -and [int]$values.Installed -eq 1
    $version = if ($registryReadable) {
        ConvertTo-NearCastVcRuntimeVersion -Values $values
    } else {
        [version]'0.0.0.0'
    }
    $sufficient = Test-NearCastVcRuntimeVersion `
        -Installed $installed `
        -Version $version `
        -MinimumVersion $MinimumVersion
    $reason = if ($sufficient) {
        'Ready'
    } elseif (-not $registryReadable -and -not [string]::IsNullOrWhiteSpace($errorMessage)) {
        'RegistryQueryFailed'
    } elseif (-not $installed) {
        'NotInstalled'
    } else {
        'VersionTooOld'
    }

    return [pscustomobject][ordered]@{
        installed = $installed
        version = $version.ToString()
        versionSufficient = $sufficient
        minimumVersion = $MinimumVersion.ToString()
        registryReadable = $registryReadable
        registryPath = "HKLM\$($script:NearCastVcRuntimeRegistryPath)"
        reason = $reason
        error = $errorMessage
    }
}

function Invoke-NearCastPrerequisiteProcess {
    param(
        [string]$FilePath,
        [string[]]$Arguments
    )

    $process = Start-Process `
        -FilePath $FilePath `
        -ArgumentList $Arguments `
        -WindowStyle Hidden `
        -Wait `
        -PassThru
    return [pscustomobject]@{ exitCode = [int]$process.ExitCode }
}

function Get-NearCastProcessExitCode {
    param($ProcessResult)

    if ($ProcessResult -is [int] -or $ProcessResult -is [long]) {
        return [int]$ProcessResult
    }
    if ($null -ne $ProcessResult -and $null -ne $ProcessResult.exitCode) {
        return [int]$ProcessResult.exitCode
    }
    throw 'The prerequisite process runner did not return an exit code.'
}

function Write-NearCastPrerequisiteProgress {
    param(
        [scriptblock]$StatusCallback,
        [string]$Message
    )

    if ($null -ne $StatusCallback) {
        & $StatusCallback $Message
    }
}

function Install-NearCastVcRuntimePrerequisite {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)]
        [string]$InstallDir,
        [version]$MinimumVersion = $script:NearCastMinimumVcRuntimeVersion,
        [int[]]$RetryDelaysSeconds = @(5, 15, 30),
        [scriptblock]$StateProvider,
        [scriptblock]$ProcessRunner,
        [scriptblock]$SleepAction,
        [scriptblock]$FileExists,
        [scriptblock]$StatusCallback
    )

    if ($null -eq $StateProvider) {
        $StateProvider = { Get-NearCastVcRuntimeState -MinimumVersion $MinimumVersion }
    }
    if ($null -eq $ProcessRunner) {
        $ProcessRunner = { param($FilePath, $Arguments) Invoke-NearCastPrerequisiteProcess -FilePath $FilePath -Arguments $Arguments }
    }
    if ($null -eq $SleepAction) {
        $SleepAction = { param($Seconds) Start-Sleep -Seconds $Seconds }
    }
    if ($null -eq $FileExists) {
        $FileExists = { param($Path) Test-Path -LiteralPath $Path -PathType Leaf }
    }

    $installerPath = Join-Path $InstallDir 'runtime\vcredist\VC_redist.x64.exe'
    $before = & $StateProvider
    $result = [ordered]@{
        success = $false
        reason = ''
        error = ''
        minimumVersion = $MinimumVersion.ToString()
        installerPath = $installerPath
        attempted = $false
        attempts = 0
        exitCode = $null
        rebootRequired = $false
        before = $before
        after = $before
        attemptResults = @()
    }

    if ([bool]$before.versionSufficient) {
        $result.success = $true
        $result.reason = 'AlreadySatisfied'
        return [pscustomobject]$result
    }
    if (-not (& $FileExists $installerPath)) {
        $result.reason = 'VcRuntimeInstallerMissing'
        $result.error = "Bundled VC Runtime installer was not found: $installerPath"
        return [pscustomobject]$result
    }

    $result.attempted = $true
    $maximumAttempts = 1 + $RetryDelaysSeconds.Count
    for ($attempt = 1; $attempt -le $maximumAttempts; ++$attempt) {
        Write-NearCastPrerequisiteProgress `
            -StatusCallback $StatusCallback `
            -Message ("Installing VC Runtime (attempt {0}/{1})." -f $attempt, $maximumAttempts)
        $started = Get-Date
        try {
            $processResult = & $ProcessRunner $installerPath @('/install', '/quiet', '/norestart')
            $exitCode = Get-NearCastProcessExitCode -ProcessResult $processResult
        } catch {
            $result.attempts = $attempt
            $result.reason = 'VcRuntimeInstallerLaunchFailed'
            $result.error = $_.Exception.Message
            return [pscustomobject]$result
        }

        $result.attempts = $attempt
        $result.exitCode = $exitCode
        $result.attemptResults += [pscustomobject][ordered]@{
            attempt = $attempt
            exitCode = $exitCode
            durationSeconds = [Math]::Round(((Get-Date) - $started).TotalSeconds, 3)
        }

        if ($exitCode -eq 0 -or $exitCode -eq 3010 -or $exitCode -eq 1641) {
            if ($exitCode -eq 3010 -or $exitCode -eq 1641) {
                $result.rebootRequired = $true
            }
            $result.after = & $StateProvider
            if ([bool]$result.after.versionSufficient) {
                $result.success = $true
                $result.reason = if ($result.rebootRequired) { 'InstalledRebootRequired' } else { 'Installed' }
            } else {
                $result.reason = 'VcRuntimeVersionStillInsufficient'
                $result.error = "VC Runtime installer completed, but the detected version is still below $MinimumVersion."
            }
            return [pscustomobject]$result
        }

        if ($exitCode -ne 1618) {
            $result.reason = 'VcRuntimeInstallerFailed'
            $result.error = "VC Runtime installer failed with exit code $exitCode."
            return [pscustomobject]$result
        }

        if ($attempt -lt $maximumAttempts) {
            $delay = [int]$RetryDelaysSeconds[$attempt - 1]
            Write-NearCastPrerequisiteProgress `
                -StatusCallback $StatusCallback `
                -Message "Another Windows installation is running; retrying VC Runtime in $delay seconds."
            & $SleepAction $delay
        }
    }

    $result.reason = 'VcRuntimeInstallBusyRetriesExhausted'
    $result.error = "VC Runtime installer remained busy (exit code 1618) after $maximumAttempts attempts."
    return [pscustomobject]$result
}

function Install-NearCastBonjourPrerequisite {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)]
        [string]$InstallDir,
        [version]$MinimumVersion = $script:NearCastMinimumBonjourVersion,
        [int[]]$RetryDelaysSeconds = @(5, 15, 30),
        [scriptblock]$StateProvider,
        [scriptblock]$ProcessRunner,
        [scriptblock]$ServiceStarter,
        [scriptblock]$SleepAction,
        [scriptblock]$FileExists,
        [scriptblock]$StatusCallback
    )

    if ($null -eq $StateProvider) {
        $StateProvider = { Get-NearCastBonjourState -MinimumVersion $MinimumVersion }
    }
    if ($null -eq $ProcessRunner) {
        $ProcessRunner = { param($FilePath, $Arguments) Invoke-NearCastPrerequisiteProcess -FilePath $FilePath -Arguments $Arguments }
    }
    if ($null -eq $ServiceStarter) {
        $ServiceStarter = {
            param($ServiceName)
            Start-Service -Name $ServiceName -ErrorAction Stop
        }
    }
    if ($null -eq $SleepAction) {
        $SleepAction = { param($Seconds) Start-Sleep -Seconds $Seconds }
    }
    if ($null -eq $FileExists) {
        $FileExists = { param($Path) Test-Path -LiteralPath $Path -PathType Leaf }
    }

    $installerPath = Join-Path $InstallDir 'runtime\bonjour\Bonjour64.msi'
    $before = & $StateProvider
    $result = [ordered]@{
        success = $false
        reason = ''
        error = ''
        minimumVersion = $MinimumVersion.ToString()
        installerPath = $installerPath
        attempted = $false
        attempts = 0
        exitCode = $null
        rebootRequired = $false
        before = $before
        after = $before
        attemptResults = @()
    }

    if ([bool]$before.versionSufficient) {
        if (-not [bool]$before.running) {
            try {
                Write-NearCastPrerequisiteProgress -StatusCallback $StatusCallback -Message 'Starting Bonjour service.'
                & $ServiceStarter $before.serviceName
                $result.after = & $StateProvider
            } catch {
                $result.reason = 'BonjourServiceStartFailed'
                $result.error = $_.Exception.Message
                return [pscustomobject]$result
            }
        }
        if ([bool]$result.after.versionSufficient -and [bool]$result.after.running) {
            $result.success = $true
            $result.reason = if ([bool]$before.running) { 'AlreadySatisfied' } else { 'ServiceStarted' }
        } else {
            $result.reason = 'BonjourServiceNotRunning'
            $result.error = 'Bonjour is installed at a sufficient version, but its service is not running.'
        }
        return [pscustomobject]$result
    }

    if (-not (& $FileExists $installerPath)) {
        $result.reason = 'BonjourInstallerMissing'
        $result.error = "Bundled Bonjour x64 installer was not found: $installerPath"
        return [pscustomobject]$result
    }

    $result.attempted = $true
    $maximumAttempts = 1 + $RetryDelaysSeconds.Count
    for ($attempt = 1; $attempt -le $maximumAttempts; ++$attempt) {
        Write-NearCastPrerequisiteProgress `
            -StatusCallback $StatusCallback `
            -Message ("Installing Bonjour (attempt {0}/{1})." -f $attempt, $maximumAttempts)
        $started = Get-Date
        try {
            $processResult = & $ProcessRunner 'msiexec.exe' @('/i', $installerPath, '/qn', '/norestart')
            $exitCode = Get-NearCastProcessExitCode -ProcessResult $processResult
        } catch {
            $result.attempts = $attempt
            $result.reason = 'BonjourInstallerLaunchFailed'
            $result.error = $_.Exception.Message
            return [pscustomobject]$result
        }

        $result.attempts = $attempt
        $result.exitCode = $exitCode
        $result.attemptResults += [pscustomobject][ordered]@{
            attempt = $attempt
            exitCode = $exitCode
            durationSeconds = [Math]::Round(((Get-Date) - $started).TotalSeconds, 3)
        }

        if ($exitCode -eq 0 -or $exitCode -eq 3010 -or $exitCode -eq 1641) {
            if ($exitCode -eq 3010 -or $exitCode -eq 1641) {
                $result.rebootRequired = $true
            }
            $result.after = & $StateProvider
            if ([bool]$result.after.versionSufficient -and -not [bool]$result.after.running) {
                try {
                    & $ServiceStarter $result.after.serviceName
                    $result.after = & $StateProvider
                } catch {
                    $result.reason = 'BonjourServiceStartFailed'
                    $result.error = $_.Exception.Message
                    return [pscustomobject]$result
                }
            }
            if ([bool]$result.after.versionSufficient -and [bool]$result.after.running) {
                $result.success = $true
                $result.reason = if ($result.rebootRequired) { 'InstalledRebootRequired' } else { 'Installed' }
            } else {
                $result.reason = 'BonjourVersionOrServiceStillInsufficient'
                $result.error = "Bonjour installer completed, but version $($result.after.version) or service state '$($result.after.serviceState)' is still insufficient."
            }
            return [pscustomobject]$result
        }

        if ($exitCode -ne 1618) {
            $result.reason = 'BonjourInstallerFailed'
            $result.error = "Bonjour installer failed with exit code $exitCode."
            return [pscustomobject]$result
        }
        if ($attempt -lt $maximumAttempts) {
            $delay = [int]$RetryDelaysSeconds[$attempt - 1]
            Write-NearCastPrerequisiteProgress `
                -StatusCallback $StatusCallback `
                -Message "Another Windows installation is running; retrying Bonjour in $delay seconds."
            & $SleepAction $delay
        }
    }

    $result.reason = 'BonjourInstallBusyRetriesExhausted'
    $result.error = "Bonjour installer remained busy (exit code 1618) after $maximumAttempts attempts."
    return [pscustomobject]$result
}

function Test-NearCastGStreamerPrerequisite {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)]
        [string]$InstallDir,
        [string]$RegistryPath = '',
        [scriptblock]$ProcessRunner,
        [scriptblock]$CacheRemover,
        [scriptblock]$StatusCallback
    )

    if ($null -eq $ProcessRunner) {
        $ProcessRunner = { param($FilePath, $Arguments) Invoke-NearCastPrerequisiteProcess -FilePath $FilePath -Arguments $Arguments }
    }
    if ($null -eq $CacheRemover) {
        $CacheRemover = { param($Path) Remove-Item -LiteralPath $Path -Force -ErrorAction SilentlyContinue }
    }

    $root = Join-Path $InstallDir 'runtime\gstreamer'
    $bin = Join-Path $root 'bin'
    $plugins = Join-Path $root 'lib\gstreamer-1.0'
    $inspect = Join-Path $bin 'gst-inspect-1.0.exe'
    $scanner = Join-Path $root 'libexec\gstreamer-1.0\gst-plugin-scanner.exe'
    if ([string]::IsNullOrWhiteSpace($RegistryPath)) {
        if ([string]::IsNullOrWhiteSpace($env:LOCALAPPDATA)) {
            return [pscustomobject][ordered]@{
                success = $false; reason = 'LocalAppDataUnavailable'; error = 'LOCALAPPDATA is not available.'
                root = $root; inspectPath = $inspect; registryPath = ''; cacheRefreshAttempted = $false; checks = @()
            }
        }
        $RegistryPath = Join-Path $env:LOCALAPPDATA 'NearCast\gstreamer-registry\registry-x86_64.bin'
    }

    if (-not (Test-Path -LiteralPath $inspect -PathType Leaf)) {
        return [pscustomobject][ordered]@{
            success = $false; reason = 'GStreamerInspectMissing'; error = "GStreamer inspect tool was not found: $inspect"
            root = $root; inspectPath = $inspect; registryPath = $RegistryPath; cacheRefreshAttempted = $false; checks = @()
        }
    }
    if (-not (Test-Path -LiteralPath $plugins -PathType Container)) {
        return [pscustomobject][ordered]@{
            success = $false; reason = 'GStreamerPluginDirectoryMissing'; error = "GStreamer plugin directory was not found: $plugins"
            root = $root; inspectPath = $inspect; registryPath = $RegistryPath; cacheRefreshAttempted = $false; checks = @()
        }
    }
    if (-not (Test-Path -LiteralPath $scanner -PathType Leaf)) {
        return [pscustomobject][ordered]@{
            success = $false; reason = 'GStreamerPluginScannerMissing'; error = "GStreamer plugin scanner was not found: $scanner"
            root = $root; inspectPath = $inspect; registryPath = $RegistryPath; cacheRefreshAttempted = $false; checks = @()
        }
    }

    $registryDirectory = Split-Path -Parent $RegistryPath
    New-Item -ItemType Directory -Force -Path $registryDirectory | Out-Null
    $environmentNames = @(
        'PATH', 'GST_PLUGIN_PATH', 'GST_PLUGIN_PATH_1_0', 'GST_PLUGIN_SYSTEM_PATH',
        'GST_PLUGIN_SYSTEM_PATH_1_0', 'GST_PLUGIN_SCANNER', 'GST_PLUGIN_SCANNER_1_0',
        'GST_REGISTRY', 'GST_REGISTRY_1_0')
    $previousEnvironment = @{}
    foreach ($name in $environmentNames) {
        $previousEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
    }

    $checks = @()
    $cacheRefreshAttempted = $false
    $success = $false
    $reason = 'GStreamerProbeFailed'
    $errorMessage = ''
    try {
        [Environment]::SetEnvironmentVariable('PATH', "$bin;$($previousEnvironment['PATH'])", 'Process')
        foreach ($name in @('GST_PLUGIN_PATH', 'GST_PLUGIN_PATH_1_0', 'GST_PLUGIN_SYSTEM_PATH', 'GST_PLUGIN_SYSTEM_PATH_1_0')) {
            [Environment]::SetEnvironmentVariable($name, $plugins, 'Process')
        }
        foreach ($name in @('GST_PLUGIN_SCANNER', 'GST_PLUGIN_SCANNER_1_0')) {
            [Environment]::SetEnvironmentVariable($name, $scanner, 'Process')
        }
        foreach ($name in @('GST_REGISTRY', 'GST_REGISTRY_1_0')) {
            [Environment]::SetEnvironmentVariable($name, $RegistryPath, 'Process')
        }

        for ($probe = 1; $probe -le 2; ++$probe) {
            Write-NearCastPrerequisiteProgress `
                -StatusCallback $StatusCallback `
                -Message ("Checking GStreamer D3D11 plugin (attempt {0}/2)." -f $probe)
            $started = Get-Date
            try {
                $processResult = & $ProcessRunner $inspect @('d3d11')
                $exitCode = Get-NearCastProcessExitCode -ProcessResult $processResult
                $checks += [pscustomobject][ordered]@{
                    attempt = $probe
                    exitCode = $exitCode
                    durationSeconds = [Math]::Round(((Get-Date) - $started).TotalSeconds, 3)
                }
            } catch {
                $exitCode = $null
                $errorMessage = $_.Exception.Message
                $checks += [pscustomobject][ordered]@{
                    attempt = $probe
                    exitCode = $null
                    durationSeconds = [Math]::Round(((Get-Date) - $started).TotalSeconds, 3)
                    error = $errorMessage
                }
            }

            if ($exitCode -eq 0) {
                $success = $true
                $reason = if ($probe -eq 1) { 'Ready' } else { 'ReadyAfterRegistryRefresh' }
                break
            }
            if ($probe -eq 1) {
                $cacheRefreshAttempted = $true
                Write-NearCastPrerequisiteProgress `
                    -StatusCallback $StatusCallback `
                    -Message 'Refreshing the NearCast GStreamer registry before retrying.'
                & $CacheRemover $RegistryPath
            }
        }
    } finally {
        foreach ($name in $environmentNames) {
            [Environment]::SetEnvironmentVariable($name, $previousEnvironment[$name], 'Process')
        }
    }

    if (-not $success -and [string]::IsNullOrWhiteSpace($errorMessage)) {
        $lastExitCode = if ($checks.Count -gt 0) { $checks[-1].exitCode } else { $null }
        $errorMessage = "GStreamer D3D11 probe failed after registry refresh with exit code $lastExitCode."
    }
    return [pscustomobject][ordered]@{
        success = $success
        reason = $reason
        error = $errorMessage
        root = $root
        inspectPath = $inspect
        registryPath = $RegistryPath
        cacheRefreshAttempted = $cacheRefreshAttempted
        checks = $checks
    }
}

function Invoke-NearCastInstalledPrerequisites {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)]
        [string]$InstallDir,
        [scriptblock]$VcStateProvider,
        [scriptblock]$VcProcessRunner,
        [scriptblock]$VcSleepAction,
        [scriptblock]$VcFileExists,
        [scriptblock]$BonjourStateProvider,
        [scriptblock]$BonjourProcessRunner,
        [scriptblock]$BonjourServiceStarter,
        [scriptblock]$BonjourSleepAction,
        [scriptblock]$BonjourFileExists,
        [scriptblock]$GStreamerProcessRunner,
        [scriptblock]$GStreamerCacheRemover,
        [string]$GStreamerRegistryPath = '',
        [scriptblock]$StatusCallback
    )

    $vcParameters = @{
        InstallDir = $InstallDir
        StatusCallback = $StatusCallback
    }
    if ($null -ne $VcStateProvider) { $vcParameters.StateProvider = $VcStateProvider }
    if ($null -ne $VcProcessRunner) { $vcParameters.ProcessRunner = $VcProcessRunner }
    if ($null -ne $VcSleepAction) { $vcParameters.SleepAction = $VcSleepAction }
    if ($null -ne $VcFileExists) { $vcParameters.FileExists = $VcFileExists }
    $vcRuntime = Install-NearCastVcRuntimePrerequisite @vcParameters

    if (-not $vcRuntime.success) {
        return [pscustomobject][ordered]@{
            success = $false
            dependenciesReady = $false
            reason = 'VcRuntimePrerequisiteFailed'
            error = $vcRuntime.error
            rebootRequired = [bool]$vcRuntime.rebootRequired
            vcRuntime = $vcRuntime
            bonjour = [pscustomobject][ordered]@{ success = $false; reason = 'SkippedBecauseVcRuntimeFailed'; error = '' }
            gstreamer = [pscustomobject][ordered]@{ success = $false; reason = 'SkippedBecauseVcRuntimeFailed'; error = '' }
        }
    }

    $airPlayRuntimePresent = Test-Path -LiteralPath (Join-Path $InstallDir 'runtime\dnssd\Bin\dnssd.dll') -PathType Leaf
    if ($airPlayRuntimePresent) {
        $bonjourParameters = @{
            InstallDir = $InstallDir
            StatusCallback = $StatusCallback
        }
        if ($null -ne $BonjourStateProvider) { $bonjourParameters.StateProvider = $BonjourStateProvider }
        if ($null -ne $BonjourProcessRunner) { $bonjourParameters.ProcessRunner = $BonjourProcessRunner }
        if ($null -ne $BonjourServiceStarter) { $bonjourParameters.ServiceStarter = $BonjourServiceStarter }
        if ($null -ne $BonjourSleepAction) { $bonjourParameters.SleepAction = $BonjourSleepAction }
        if ($null -ne $BonjourFileExists) { $bonjourParameters.FileExists = $BonjourFileExists }
        $bonjour = Install-NearCastBonjourPrerequisite @bonjourParameters
    } else {
        $bonjour = [pscustomobject][ordered]@{
            success = $true
            reason = 'NotRequired'
            error = ''
            rebootRequired = $false
            attempted = $false
        }
    }
    if (-not $bonjour.success) {
        return [pscustomobject][ordered]@{
            success = $false
            dependenciesReady = $false
            reason = 'BonjourPrerequisiteFailed'
            error = $bonjour.error
            rebootRequired = [bool]($vcRuntime.rebootRequired -or $bonjour.rebootRequired)
            vcRuntime = $vcRuntime
            bonjour = $bonjour
            gstreamer = [pscustomobject][ordered]@{ success = $false; reason = 'SkippedBecauseBonjourFailed'; error = '' }
        }
    }

    $gstreamerParameters = @{
        InstallDir = $InstallDir
        RegistryPath = $GStreamerRegistryPath
        StatusCallback = $StatusCallback
    }
    if ($null -ne $GStreamerProcessRunner) { $gstreamerParameters.ProcessRunner = $GStreamerProcessRunner }
    if ($null -ne $GStreamerCacheRemover) { $gstreamerParameters.CacheRemover = $GStreamerCacheRemover }
    $gstreamer = Test-NearCastGStreamerPrerequisite @gstreamerParameters
    return [pscustomobject][ordered]@{
        success = [bool]$gstreamer.success
        dependenciesReady = [bool]$gstreamer.success
        reason = if ($gstreamer.success) { 'Ready' } else { 'GStreamerPrerequisiteFailed' }
        error = if (-not $gstreamer.success -and $vcRuntime.rebootRequired) {
            "$($gstreamer.error) The VC Runtime update requested a restart; restart Windows and try again."
        } else {
            $gstreamer.error
        }
        rebootRequired = [bool]($vcRuntime.rebootRequired -or $bonjour.rebootRequired)
        vcRuntime = $vcRuntime
        bonjour = $bonjour
        gstreamer = $gstreamer
    }
}

Export-ModuleMember -Function @(
    'Test-NearCastVcRuntimeVersion',
    'Get-NearCastVcRuntimeState',
    'Install-NearCastVcRuntimePrerequisite',
    'Get-NearCastBonjourState',
    'Install-NearCastBonjourPrerequisite',
    'Test-NearCastGStreamerPrerequisite',
    'Invoke-NearCastInstalledPrerequisites')
