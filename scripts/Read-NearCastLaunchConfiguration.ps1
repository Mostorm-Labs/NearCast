function Read-NearCastLaunchConfiguration([string]$Executable, [switch]$LocalOnly) {
    # Callers verify that the selected package declares receiver-owned startup.
    $arguments = '--launch-check'
    if ($LocalOnly) { $arguments += ' --control-bind 127.0.0.1' }
    $start = [Diagnostics.ProcessStartInfo]::new($Executable, $arguments)
    $start.WorkingDirectory = Split-Path -Parent $Executable
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.StandardOutputEncoding = [Text.Encoding]::UTF8
    $probe = [Diagnostics.Process]::Start($start)
    try {
        $output = $probe.StandardOutput.ReadToEndAsync()
        $null = $probe.StandardError.ReadToEndAsync()
        if (!$probe.WaitForExit(6000)) {
            if (!$probe.HasExited) { $probe.Kill() }
            throw 'The receiver did not report its saved startup configuration in time.'
        }
        if ($probe.ExitCode -ne 0) { throw 'The receiver could not read its startup configuration.' }
        $report = $output.GetAwaiter().GetResult() | ConvertFrom-Json
    } finally {
        $probe.Dispose()
    }

    if ($report.schemaVersion -ne 1 -or $report.valid -ne $true -or $report.runtimeInitialized -ne $false -or
        $report.settingsPersistence -ne $true -or $report.controlPort -lt 1 -or $report.controlPort -gt 65535 -or
        $report.controlBindAddress -cnotin @('0.0.0.0', '127.0.0.1')) {
        throw 'The receiver returned an invalid startup configuration.'
    }
    $settingsFile = $env:NEARCAST_RX_SETTINGS_FILE
    if (!$settingsFile) {
        $settingsFile = Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) 'NearCast/Settings/receiver-settings.json'
    }
    [ordered]@{
        controlPort = [int]$report.controlPort
        controlBindAddress = [string]$report.controlBindAddress
        capacity = $report.startup.capacity
        enabledProtocols = @($report.startup.enabledProtocols)
        startupWindowMode = $report.startup.startupWindowMode
        airplayName = $report.airplayName
        airplayAuthentication = $report.airplayAuthentication
        storageState = $report.settingsStorageState
        settingsFile = $settingsFile
    }
}
