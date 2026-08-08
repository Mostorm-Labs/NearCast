[CmdletBinding()]
param(
    [Parameter()]
    [string]$InstallDir,

    [Parameter()]
    [switch]$NoSmokeTest,

    [Parameter()]
    [ValidateSet('Gui', 'DeepD3D11', 'StopNearCast', 'ClearCache')]
    [string]$WorkerOperation = 'Gui'
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

[System.Windows.Forms.Application]::EnableVisualStyles()

$script:Language = 'en'
$script:Texts = @{
    en = @{
        WindowTitle = 'NearCast GStreamer Diagnostics'
        InstallDir = 'Install directory'
        Ready = 'Ready'
        Completed = 'Completed'
        Failed = 'Failed'
        DetectGStreamer = 'Detect GStreamer'
        DetectCodec = 'Detect codecs'
        DeepD3D11 = 'Deep D3D11 diagnostics'
        StopNearCast = 'Stop NearCast'
        ClearCache = 'Repair plugin cache'
        OpenInstall = 'Open install directory'
        Language = 'Language'
        LanguageEnglish = 'English'
        LanguageChinese = 'Chinese'
        # Keep this ASCII-only so Windows PowerShell 5.1 cannot misread the script encoding.
        ToggleLanguage = ([string][char]0x4E2D + [string][char]0x6587)
        StatusDetectGStreamer = 'Checking GStreamer plugin registration'
        StatusDetectCodec = 'Running H.264/H.265 codec smoke tests'
        StatusD3D11 = 'Checking gstd3d11.dll, D3D11 features and display drivers'
        StatusStop = 'Stopping NearCast'
        StatusCleanup = 'Backing up and clearing GStreamer registry cache'
        Confirm = 'Confirm'
        ConfirmStop = 'Stop all NearCast processes?'
        ConfirmCleanup = 'NearCast must be stopped first. Registry*.bin files will be backed up and moved; directories will not be deleted. Continue?'
        ErrorPrefix = 'ERROR'
        MissingRuntime = 'NearCast GStreamer was not found. Confirm that <install>\\runtime\\gstreamer exists.'
        NoCache = 'No GStreamer registry*.bin cache was found.'
        CleanupDone = 'Backed up and cleared {0} registry files.`r`nBackup directory: {1}`r`nGStreamer will rescan plugins on the next start.'
        NearCastRunning = 'NearCast is running. Click Stop NearCast before clearing the plugin cache.'
        NearCastStopped = 'Stopped NearCast processes: {0}'
        NearCastNotRunning = 'NearCast is not running.'
        D3D11Header = '=== NearCast D3D11 diagnostics ==='
        GStreamerHeader = '=== GStreamer ==='
        Time = 'Time'
        GStreamer = 'GStreamer'
        D3D11Plugin = '=== D3D11 plugin file ==='
        D3D11Features = '=== D3D11 features ==='
        DisplayAdapters = '=== Display adapters ==='
        D3D11Exit = 'gst-inspect exit={0}'
        Version = 'Version'
        PluginScanner = 'Plugin scanner'
        Missing = 'MISSING: {0}'
        Win32VideoControllerFailed = 'Win32_VideoController failed: {0}'
        PnpDeviceFailed = 'Get-PnpDevice failed: {0}'
        Codec = 'Codec'
        Kind = 'Check'
        Status = 'Status'
        Details = 'Details'
        RegisteredHint = 'registered = factory exists; pass = minimal pipeline completed; not-tested = required test elements are unavailable.'
    }
    zh = (ConvertFrom-Json @'
{
  "WindowTitle":"\u8fd1\u6295 GStreamer \u68c0\u6d4b\u4e0e\u4fee\u590d",
  "InstallDir":"\u5b89\u88c5\u76ee\u5f55",
  "Ready":"\u5c31\u7eea",
  "Completed":"\u5b8c\u6210",
  "Failed":"\u5931\u8d25",
  "DetectGStreamer":"\u68c0\u6d4b GStreamer",
  "DetectCodec":"\u68c0\u6d4b\u7f16\u89e3\u7801",
  "DeepD3D11":"D3D11 \u6df1\u5ea6\u8bca\u65ad",
  "StopNearCast":"\u505c\u6b62 NearCast",
  "ClearCache":"\u4fee\u590d\u63d2\u4ef6\u7f13\u5b58",
  "OpenInstall":"\u6253\u5f00\u5b89\u88c5\u76ee\u5f55",
  "Language":"\u8bed\u8a00",
  "LanguageEnglish":"English",
  "LanguageChinese":"\u4e2d\u6587",
  "ToggleLanguage":"English",
  "StatusDetectGStreamer":"\u68c0\u67e5 GStreamer \u63d2\u4ef6\u6ce8\u518c\u72b6\u6001",
  "StatusDetectCodec":"\u6267\u884c H.264/H.265 \u7f16\u89e3\u7801\u6d41\u6c34\u7ebf\u68c0\u6d4b",
  "StatusD3D11":"\u68c0\u67e5 gstd3d11.dll\u3001D3D11 feature \u548c\u663e\u5361\u9a71\u52a8",
  "StatusStop":"\u505c\u6b62 NearCast",
  "StatusCleanup":"\u5907\u4efd\u5e76\u6e05\u7406 GStreamer registry \u7f13\u5b58",
  "Confirm":"\u786e\u8ba4",
  "ConfirmStop":"\u505c\u6b62\u6240\u6709 NearCast \u8fdb\u7a0b\uff1f",
  "ConfirmCleanup":"\u8bf7\u5148\u786e\u8ba4 NearCast \u5df2\u505c\u6b62\u3002\u5c06\u5907\u4efd\u5e76\u79fb\u52a8 registry*.bin\uff0c\u4e0d\u5220\u9664\u76ee\u5f55\u3002\u7ee7\u7eed\uff1f",
  "ErrorPrefix":"\u9519\u8bef",
  "MissingRuntime":"\u672a\u627e\u5230 NearCast GStreamer\uff0c\u8bf7\u786e\u8ba4 <install>\\runtime\\gstreamer \u5b58\u5728\u3002",
  "NoCache":"\u6ca1\u6709\u627e\u5230 GStreamer registry*.bin \u7f13\u5b58\u3002",
  "CleanupDone":"\u5df2\u5907\u4efd\u5e76\u6e05\u7406 {0} \u4e2a registry \u6587\u4ef6\u3002\r\n\u5907\u4efd\u76ee\u5f55\uff1a{1}\r\nGStreamer \u4e0b\u6b21\u542f\u52a8\u65f6\u4f1a\u91cd\u65b0\u626b\u63cf\u63d2\u4ef6\u3002",
  "NearCastRunning":"NearCast \u6b63\u5728\u8fd0\u884c\uff0c\u8bf7\u5148\u70b9\u51fb\u201c\u505c\u6b62 NearCast\u201d\u518d\u6e05\u7406\u63d2\u4ef6\u7f13\u5b58\u3002",
  "NearCastStopped":"\u5df2\u505c\u6b62 NearCast \u8fdb\u7a0b\uff1a{0}",
  "NearCastNotRunning":"NearCast \u5f53\u524d\u672a\u8fd0\u884c\u3002",
  "D3D11Header":"=== NearCast D3D11 \u8bca\u65ad ===",
  "GStreamerHeader":"=== GStreamer ===",
  "Time":"\u65f6\u95f4",
  "GStreamer":"GStreamer",
  "D3D11Plugin":"=== D3D11 \u63d2\u4ef6\u6587\u4ef6 ===",
  "D3D11Features":"=== D3D11 features ===",
  "DisplayAdapters":"=== \u663e\u5361\u9002\u914d\u5668 ===",
  "D3D11Exit":"gst-inspect \u9000\u51fa\u7801={0}",
  "Version":"\u7248\u672c",
  "PluginScanner":"Plugin scanner",
  "Missing":"\u7f3a\u5931: {0}",
  "Win32VideoControllerFailed":"Win32_VideoController \u5931\u8d25: {0}",
  "PnpDeviceFailed":"Get-PnpDevice \u5931\u8d25: {0}",
  "Codec":"\u7f16\u89e3\u7801",
  "Kind":"\u68c0\u6d4b\u9879",
  "Status":"\u7ed3\u679c",
  "Details":"\u8be6\u7ec6\u4fe1\u606f",
  "RegisteredHint":"registered = \u5de5\u5382\u5df2\u6ce8\u518c\uff1bpass = \u6700\u5c0f\u6d41\u6c34\u7ebf\u901a\u8fc7\uff1bnot-tested = \u6d4b\u8bd5\u6240\u9700\u5143\u7d20\u4e0d\u53ef\u7528\u3002"
}
'@)
}

function T {
    param([Parameter(Mandatory = $true)][string]$Key)
    $set = $script:Texts[$script:Language]
    $value = $null
    if ($set -is [System.Collections.IDictionary] -and $set.Contains($Key)) {
        $value = [string]$set[$Key]
    } else {
        $property = $set.PSObject.Properties[$Key]
        if ($null -ne $property) { $value = [string]$property.Value }
    }
    if ($null -ne $value) {
        # Decode legacy double-escaped unicode values from the JSON resource.
        $decoded = [regex]::Replace($value, '\\u([0-9a-fA-F]{4})', [System.Text.RegularExpressions.MatchEvaluator]{
            param($match)
            [char]([Convert]::ToInt32($match.Groups[1].Value, 16))
        })
        return $decoded.Replace('`r`n', [Environment]::NewLine)
    }
    return $Key
}

function Test-NearCastInstallRoot {
    param([string]$Path)
    if ([string]::IsNullOrWhiteSpace($Path) -or -not (Test-Path -LiteralPath $Path -PathType Container)) {
        return $false
    }
    return (
        (Test-Path -LiteralPath (Join-Path $Path 'runtime\gstreamer\bin\gst-inspect-1.0.exe') -PathType Leaf) -or
        (Test-Path -LiteralPath (Join-Path $Path 'nearcast.exe') -PathType Leaf)
    )
}

function Resolve-InstallRoot {
    if (-not [string]::IsNullOrWhiteSpace($InstallDir)) {
        if (-not (Test-Path -LiteralPath $InstallDir -PathType Container)) {
            throw "Install directory was not found: $InstallDir"
        }
        return (Resolve-Path -LiteralPath $InstallDir).Path
    }

    $candidates = [System.Collections.Generic.List[string]]::new()
    $cursor = (Resolve-Path -LiteralPath $PSScriptRoot).Path
    for ($level = 0; $level -lt 4 -and -not [string]::IsNullOrWhiteSpace($cursor); $level++) {
        $candidates.Add($cursor)
        $parent = Split-Path -Parent $cursor
        if ($parent -eq $cursor) { break }
        $cursor = $parent
    }
    foreach ($candidate in @(
        (Join-Path $env:ProgramFiles 'NearCast'),
        (Join-Path ${env:ProgramFiles(x86)} 'NearCast'),
        (Join-Path $env:LOCALAPPDATA 'NearCast')
    )) {
        if (-not [string]::IsNullOrWhiteSpace($candidate)) { $candidates.Add($candidate) }
    }
    foreach ($candidate in $candidates) {
        if (Test-NearCastInstallRoot $candidate) { return (Resolve-Path -LiteralPath $candidate).Path }
    }
    return (Resolve-Path -LiteralPath $PSScriptRoot).Path
}

$script:InstallRoot = Resolve-InstallRoot
$script:CheckScript = Join-Path $PSScriptRoot 'Check-NearCastGStreamer.ps1'
$script:Busy = $false
$script:LastBackup = $null
$script:OldEnvironment = @{}

function Append-Output {
    param([string]$Text)
    if ($null -eq $script:OutputBox) { return }
    $action = [Action]{
        if ($script:OutputBox.TextLength -gt 0) { [void]$script:OutputBox.AppendText([Environment]::NewLine) }
        [void]$script:OutputBox.AppendText($Text)
        $script:OutputBox.SelectionStart = $script:OutputBox.TextLength
        $script:OutputBox.ScrollToCaret()
    }
    if ($script:OutputBox.InvokeRequired) { [void]$script:OutputBox.BeginInvoke($action) } else { $action.Invoke() }
}

function Set-Status {
    param([string]$Text)
    $action = [Action]{ $script:StatusLabel.Text = $Text }
    if ($script:StatusLabel.InvokeRequired) { [void]$script:StatusLabel.BeginInvoke($action) } else { $action.Invoke() }
}

function Set-Busy {
    param([bool]$Value)
    $script:Busy = $Value
    $action = [Action]{
        foreach ($button in $script:ActionButtons) { $button.Enabled = -not $Value }
        $script:Progress.Visible = $Value
        $script:Progress.Style = if ($Value) { 'Marquee' } else { 'Blocks' }
    }
    if ($script:Form.InvokeRequired) { [void]$script:Form.BeginInvoke($action) } else { $action.Invoke() }
}

function ConvertTo-NativeArgument {
    param([Parameter(Mandatory = $true)][string]$Value)
    if ($Value.Length -gt 0 -and $Value -notmatch '[\s"]') { return $Value }
    $builder = [System.Text.StringBuilder]::new()
    [void]$builder.Append('"')
    $slashes = 0
    foreach ($character in $Value.ToCharArray()) {
        if ($character -eq '\') { ++$slashes; continue }
        if ($character -eq '"') {
            [void]$builder.Append(('\' * (($slashes * 2) + 1)))
            [void]$builder.Append('"')
            $slashes = 0
            continue
        }
        if ($slashes -gt 0) { [void]$builder.Append(('\' * $slashes)); $slashes = 0 }
        [void]$builder.Append($character)
    }
    if ($slashes -gt 0) { [void]$builder.Append(('\' * ($slashes * 2))) }
    [void]$builder.Append('"')
    return $builder.ToString()
}

function Invoke-NativeTool {
    param(
        [Parameter(Mandatory = $true)][string]$FilePath,
        [Parameter(Mandatory = $true)][string[]]$Arguments,
        [Parameter(Mandatory = $true)][int]$Timeout
    )
    $token = [Guid]::NewGuid().ToString('N')
    $stdoutPath = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-gui-$token.out.log")
    $stderrPath = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-gui-$token.err.log")
    try {
        $argumentLine = ($Arguments | ForEach-Object { ConvertTo-NativeArgument $_ }) -join ' '
        $process = Start-Process -FilePath $FilePath -ArgumentList $argumentLine `
            -RedirectStandardOutput $stdoutPath -RedirectStandardError $stderrPath `
            -WindowStyle Hidden -PassThru
        $completed = $process.WaitForExit($Timeout * 1000)
        if (-not $completed) { try { $process.Kill() } catch { }; $process.WaitForExit() } else { $process.WaitForExit() }
        $process.Refresh()
        $stdout = if (Test-Path -LiteralPath $stdoutPath) { Get-Content -LiteralPath $stdoutPath -Raw -ErrorAction SilentlyContinue } else { '' }
        $stderr = if (Test-Path -LiteralPath $stderrPath) { Get-Content -LiteralPath $stderrPath -Raw -ErrorAction SilentlyContinue } else { '' }
        return [pscustomobject]@{
            ExitCode = if ($completed -and $process.HasExited) { [int]$process.ExitCode } else { -1 }
            TimedOut = -not $completed
            Output = ($stdout + [Environment]::NewLine + $stderr).Trim()
        }
    } finally {
        Remove-Item -LiteralPath $stdoutPath, $stderrPath -Force -ErrorAction SilentlyContinue
    }
}

function Resolve-GStreamerRoot {
    $candidates = @(
        (Join-Path $script:InstallRoot 'runtime\gstreamer'),
        (Join-Path $script:InstallRoot 'gstreamer'),
        [Environment]::GetEnvironmentVariable('GSTREAMER_1_0_ROOT_MSVC_X86_64', 'Process')
    ) | Where-Object { -not [string]::IsNullOrWhiteSpace($_) }
    foreach ($candidate in $candidates) {
        if ((Test-Path -LiteralPath (Join-Path $candidate 'bin\gst-inspect-1.0.exe') -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path $candidate 'lib\gstreamer-1.0') -PathType Container)) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }
    throw (T 'MissingRuntime')
}

function Invoke-WithGStreamerEnvironment {
    param([string]$Root, [scriptblock]$Action)
    $names = @('PATH', 'GST_PLUGIN_PATH', 'GST_PLUGIN_PATH_1_0', 'GST_PLUGIN_SYSTEM_PATH_1_0', 'GST_PLUGIN_SCANNER', 'GST_REGISTRY_1_0', 'GST_DEBUG', 'GST_DEBUG_FILE', 'GST_DEBUG_NO_COLOR')
    $saved = @{}
    foreach ($name in $names) { $saved[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
    $registry = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-gst-gui-{0}.bin" -f [Guid]::NewGuid().ToString('N'))
    try {
        $bin = Join-Path $Root 'bin'
        $plugins = Join-Path $Root 'lib\gstreamer-1.0'
        $scanner = Join-Path $Root 'libexec\gstreamer-1.0\gst-plugin-scanner.exe'
        [Environment]::SetEnvironmentVariable('PATH', "$bin;$env:SystemRoot\System32;$env:SystemRoot", 'Process')
        [Environment]::SetEnvironmentVariable('GST_PLUGIN_PATH', $plugins, 'Process')
        [Environment]::SetEnvironmentVariable('GST_PLUGIN_PATH_1_0', $plugins, 'Process')
        [Environment]::SetEnvironmentVariable('GST_PLUGIN_SYSTEM_PATH_1_0', $plugins, 'Process')
        [Environment]::SetEnvironmentVariable('GST_PLUGIN_SCANNER', $scanner, 'Process')
        [Environment]::SetEnvironmentVariable('GST_REGISTRY_1_0', $registry, 'Process')
        [Environment]::SetEnvironmentVariable('GST_DEBUG_NO_COLOR', '1', 'Process')
        Remove-Item -LiteralPath $registry -Force -ErrorAction SilentlyContinue
        return & $Action
    } finally {
        foreach ($name in $names) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
        Remove-Item -LiteralPath $registry -Force -ErrorAction SilentlyContinue
    }
}

function Format-CheckOutput {
    param([string]$Raw)
    try {
        $json = $Raw | ConvertFrom-Json
        $lines = [System.Collections.Generic.List[string]]::new()
        $lines.Add(("{0}: {1}" -f (T 'GStreamer'), $json.gstreamerRoot))
        $lines.Add(("{0}: {1}" -f (T 'Version'), (($json.version -split "`r?`n" | Select-Object -First 1).Trim())))
        $lines.Add(("{0}: {1}" -f (T 'PluginScanner'), $json.scannerPresent))
        foreach ($row in $json.results) { $lines.Add(("{0,-5} {1,-24} {2,-12} {3}" -f $row.codec, $row.kind, $row.status, $row.details)) }
        return ($lines -join [Environment]::NewLine)
    } catch { return $Raw }
}

function Get-D3D11Report {
    $root = Resolve-GStreamerRoot
    $inspect = Join-Path $root 'bin\gst-inspect-1.0.exe'
    $plugins = Join-Path $root 'lib\gstreamer-1.0'
    $lines = [System.Collections.Generic.List[string]]::new()
    $lines.Add((T 'D3D11Header'))
    $lines.Add(("{0}: {1:o}" -f (T 'Time'), [DateTimeOffset]::Now))
    $lines.Add(("{0}: {1}" -f (T 'GStreamer'), $root))
    $lines.Add('')
    $lines.Add((T 'GStreamerHeader'))
    $version = Invoke-NativeTool $inspect @('--version') 20
    $lines.Add($version.Output)
    $lines.Add('')
    $lines.Add((T 'D3D11Plugin'))
    $dll = Join-Path $plugins 'gstd3d11.dll'
    if (Test-Path -LiteralPath $dll -PathType Leaf) { $lines.Add((Get-Item -LiteralPath $dll | Format-List FullName,Length,LastWriteTime | Out-String).Trim()) } else { $lines.Add((T 'Missing' -f $dll)) }
    $lines.Add('')
    $lines.Add((T 'D3D11Features'))
    $feature = Invoke-NativeTool $inspect @('d3d11') 30
    $lines.Add($feature.Output)
    $lines.Add('')
    $lines.Add((T 'DisplayAdapters'))
    try { $lines.Add((Get-CimInstance Win32_VideoController | Format-List Name,Status,DriverVersion,DriverDate,PNPDeviceID | Out-String).Trim()) } catch { $lines.Add((T 'Win32VideoControllerFailed' -f $_.Exception.Message)) }
    try { $lines.Add((Get-PnpDevice -Class Display | Format-Table Status,FriendlyName,InstanceId -AutoSize | Out-String).Trim()) } catch { $lines.Add((T 'PnpDeviceFailed' -f $_.Exception.Message)) }
    $lines.Add('')
    $lines.Add(((T 'D3D11Exit') -f $feature.ExitCode))
    return ($lines -join [Environment]::NewLine)
}

function Invoke-CleanupRegistry {
    $nearcast = @(Get-Process -Name nearcast -ErrorAction SilentlyContinue)
    if ($nearcast.Count -gt 0) { throw (T 'NearCastRunning') }
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    $backup = Join-Path ([System.IO.Path]::GetTempPath()) ("gstreamer-registry-backup-$stamp")
    $cacheDirs = @(
        (Join-Path $env:LOCALAPPDATA 'gstreamer-1.0'),
        (Join-Path $env:USERPROFILE '.cache\gstreamer-1.0'),
        (Join-Path $env:LOCALAPPDATA 'nearcast\gstreamer-registry')
    )
    $files = [System.Collections.Generic.List[object]]::new()
    foreach ($dir in $cacheDirs) {
        if (Test-Path -LiteralPath $dir -PathType Container) {
            foreach ($file in @(Get-ChildItem -LiteralPath $dir -Filter 'registry*.bin' -File -Recurse -ErrorAction SilentlyContinue)) { $files.Add($file) }
        }
    }
    foreach ($path in @(
        (Join-Path $env:TEMP 'nearcast-gst-check.bin'),
        (Join-Path $env:TEMP 'nearcast-run-d3d11-registry.bin')
    )) {
        if (Test-Path -LiteralPath $path -PathType Leaf) { $files.Add((Get-Item -LiteralPath $path)) }
    }
    $files = @($files | Sort-Object FullName -Unique)
    if ($files.Count -eq 0) { return (T 'NoCache') }
    New-Item -ItemType Directory -Force -Path $backup | Out-Null
    $manifest = [System.Collections.Generic.List[object]]::new()
    $index = 0
    foreach ($file in $files) {
        $destination = Join-Path $backup ("registry-{0:D4}.bin" -f $index)
        Move-Item -LiteralPath $file.FullName -Destination $destination -Force
        $manifest.Add([pscustomobject]@{ original = $file.FullName; backup = $destination })
        $index++
    }
    $manifest | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $backup 'manifest.json') -Encoding UTF8
    $script:LastBackup = $backup
    return ((T 'CleanupDone') -f $files.Count, $backup)
}

function Stop-NearCastProcesses {
    $processes = @(Get-Process -Name nearcast -ErrorAction SilentlyContinue)
    if ($processes.Count -eq 0) { return (T 'NearCastNotRunning') }
    foreach ($process in $processes) { Stop-Process -Id $process.Id -Force }
    return (T 'NearCastStopped' -f (($processes | ForEach-Object { $_.Id }) -join ', '))
}

if ($WorkerOperation -ne 'Gui') {
    try {
        switch ($WorkerOperation) {
            'DeepD3D11' { Invoke-WithGStreamerEnvironment (Resolve-GStreamerRoot) { Get-D3D11Report } }
            'StopNearCast' { Stop-NearCastProcesses }
            'ClearCache' { Invoke-CleanupRegistry }
        }
        exit 0
    } catch {
        Write-Error $_
        exit 1
    }
}

$script:Form = New-Object System.Windows.Forms.Form
$script:Form.Text = T 'WindowTitle'
$script:Form.StartPosition = 'CenterScreen'
$script:Form.Size = New-Object System.Drawing.Size(1120, 760)
$script:Form.MinimumSize = New-Object System.Drawing.Size(900, 620)
$script:Form.Font = New-Object System.Drawing.Font('Microsoft YaHei UI', 9)

$script:Header = New-Object System.Windows.Forms.Label
$script:Header.Dock = 'Fill'
$script:Header.AutoEllipsis = $true
$script:Header.Padding = New-Object System.Windows.Forms.Padding(12, 8, 8, 4)

# Keep language selection in the upper-right corner so it does not consume
# space in the action toolbar.  The combo box displays the active language.
$headerPanel = New-Object System.Windows.Forms.Panel
$headerPanel.Dock = 'Top'
$headerPanel.Height = 42
$headerPanel.Padding = New-Object System.Windows.Forms.Padding(0, 2, 8, 2)
$script:LanguagePanel = New-Object System.Windows.Forms.FlowLayoutPanel
$script:LanguagePanel.Dock = 'Right'
$script:LanguagePanel.Width = 210
$script:LanguagePanel.Height = 38
$script:LanguagePanel.FlowDirection = 'LeftToRight'
$script:LanguagePanel.WrapContents = $false
$script:LanguagePanel.Padding = New-Object System.Windows.Forms.Padding(0, 4, 0, 0)
$script:LanguageLabel = New-Object System.Windows.Forms.Label
$script:LanguageLabel.AutoSize = $true
$script:LanguageLabel.Margin = New-Object System.Windows.Forms.Padding(0, 5, 6, 0)
$script:LanguageCombo = New-Object System.Windows.Forms.ComboBox
$script:LanguageCombo.Width = 112
$script:LanguageCombo.Height = 26
$script:LanguageCombo.DropDownStyle = 'DropDownList'
[void]$script:LanguageCombo.Items.Add('English')
[void]$script:LanguageCombo.Items.Add(([string][char]0x4E2D + [string][char]0x6587))
[void]$script:LanguagePanel.Controls.Add($script:LanguageLabel)
[void]$script:LanguagePanel.Controls.Add($script:LanguageCombo)
[void]$headerPanel.Controls.Add($script:Header)
[void]$headerPanel.Controls.Add($script:LanguagePanel)
[void]$script:Form.Controls.Add($headerPanel)

$toolbar = New-Object System.Windows.Forms.FlowLayoutPanel
$toolbar.Dock = 'Top'
$toolbar.Height = 48
$toolbar.Padding = New-Object System.Windows.Forms.Padding(8, 4, 8, 4)
$toolbar.WrapContents = $false
$script:Form.Controls.Add($toolbar)

$script:StatusLabel = New-Object System.Windows.Forms.Label
$script:StatusLabel.Dock = 'Bottom'
$script:StatusLabel.Height = 28
$script:StatusLabel.Padding = New-Object System.Windows.Forms.Padding(12, 6, 8, 4)
$script:Form.Controls.Add($script:StatusLabel)

$script:Progress = New-Object System.Windows.Forms.ProgressBar
$script:Progress.Dock = 'Bottom'
$script:Progress.Height = 8
$script:Progress.Style = 'Blocks'
$script:Progress.MarqueeAnimationSpeed = 25
$script:Progress.Visible = $false
$script:Form.Controls.Add($script:Progress)

$split = New-Object System.Windows.Forms.SplitContainer
$split.Dock = 'Fill'
$split.Orientation = 'Horizontal'
$split.SplitterDistance = 250
$script:Form.Controls.Add($split)

$script:Grid = New-Object System.Windows.Forms.DataGridView
$script:Grid.Dock = 'Fill'
$script:Grid.ReadOnly = $true
$script:Grid.AllowUserToAddRows = $false
$script:Grid.AllowUserToDeleteRows = $false
$script:Grid.AutoGenerateColumns = $false
$script:Grid.RowHeadersVisible = $false
$script:Grid.ColumnHeadersVisible = $true
$script:Grid.ColumnHeadersHeightSizeMode = 'DisableResizing'
$script:Grid.ColumnHeadersHeight = 26
$script:Grid.AutoSizeRowsMode = 'None'
$script:Grid.RowTemplate.Height = 26
$script:Grid.SelectionMode = 'FullRowSelect'
$script:Grid.MultiSelect = $false
foreach ($column in @(
    @('codec', 'Codec', 70), @('kind', 'Kind', 180), @('status', 'Status', 100), @('details', 'Details', 650)
)) {
    $gridColumn = New-Object System.Windows.Forms.DataGridViewTextBoxColumn
    $gridColumn.Name = $column[0]
    $gridColumn.Tag = $column[0]
    $gridColumn.HeaderText = $column[1]
    $gridColumn.Width = $column[2]
    $gridColumn.DataPropertyName = $column[0]
    [void]$script:Grid.Columns.Add($gridColumn)
}
$split.Panel1.Controls.Add($script:Grid)

$script:OutputBox = New-Object System.Windows.Forms.TextBox
$script:OutputBox.Dock = 'Fill'
$script:OutputBox.Multiline = $true
$script:OutputBox.ReadOnly = $true
$script:OutputBox.ScrollBars = 'Both'
$script:OutputBox.WordWrap = $false
$script:OutputBox.Font = New-Object System.Drawing.Font('Consolas', 9)
$split.Panel2.Controls.Add($script:OutputBox)

$script:ActionButtons = [System.Collections.Generic.List[object]]::new()
function Add-ActionButton {
    param([string]$Key, [scriptblock]$Action)
    $button = New-Object System.Windows.Forms.Button
    $button.Tag = $Key
    $button.Text = T $Key
    $button.AutoSize = $true
    $button.Height = 32
    $button.Add_Click(({ if (-not $script:Busy) { & $Action } }).GetNewClosure())
    $toolbar.Controls.Add($button)
    $script:ActionButtons.Add($button)
}

function Update-GridLanguage {
    foreach ($column in $script:Grid.Columns) {
        if ($column.Tag -eq 'codec') { $column.HeaderText = T 'Codec' }
        elseif ($column.Tag -eq 'kind') { $column.HeaderText = T 'Kind' }
        elseif ($column.Tag -eq 'status') { $column.HeaderText = T 'Status' }
        elseif ($column.Tag -eq 'details') { $column.HeaderText = T 'Details' }
    }
}

function Set-ResultGrid {
    param([Parameter(Mandatory = $true)]$Json)
    $script:Grid.Rows.Clear()
    foreach ($row in $Json.results) {
        [void]$script:Grid.Rows.Add($row.codec, $row.kind, $row.status, $row.details)
    }
    foreach ($row in $script:Grid.Rows) { $row.Height = 26 }
    $script:Grid.ClearSelection()
    $script:Grid.CurrentCell = $null
    if ($script:Grid.Rows.Count -gt 0) {
        $script:Grid.FirstDisplayedScrollingRowIndex = 0
    }
}

function Set-Language {
    param([string]$Language)
    $script:Language = $Language
    $script:Form.Text = T 'WindowTitle'
    $script:Header.Text = "$(T 'InstallDir'): $script:InstallRoot"
    foreach ($button in $script:ActionButtons) { $button.Text = T ([string]$button.Tag) }
    $script:LanguageLabel.Text = "$(T 'Language'):"
    if ($null -ne $script:LanguageCombo -and $script:LanguageCombo.SelectedIndex -ne $(if ($Language -eq 'zh') { 1 } else { 0 })) {
        $script:LanguageCombo.SelectedIndex = $(if ($Language -eq 'zh') { 1 } else { 0 })
    }
    Update-GridLanguage
    if (-not $script:Busy) { $script:StatusLabel.Text = T 'Ready' }
}

$script:LanguageCombo.Add_SelectedIndexChanged({
    if ($script:LanguageCombo.SelectedIndex -eq 1) { Set-Language 'zh' }
    elseif ($script:LanguageCombo.SelectedIndex -eq 0) { Set-Language 'en' }
})

function Get-PowerShellPath {
    $candidate = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    if (Test-Path -LiteralPath $candidate -PathType Leaf) { return $candidate }
    return 'powershell.exe'
}

# Use one form-owned timer for all child-process operations.  A timer created
# as a local variable inside Start-BackgroundAction can be collected after the
# function returns, even though the child process has already finished.  That
# leaves the form in Busy state with no completion callback.
$script:AsyncOperation = $null
$script:PollTimer = New-Object System.Windows.Forms.Timer
$script:PollTimer.Interval = 100

function Poll-BackgroundAction {
    $state = $script:AsyncOperation
    if ($null -eq $state) {
        $script:PollTimer.Stop()
        return
    }

    try {
        $state.Process.Refresh()
        $timedOut = (([DateTime]::UtcNow - $state.StartedAt).TotalMilliseconds -gt $state.TimeoutMs)
        if (-not $state.Process.HasExited -and -not $timedOut) { return }
        if (-not $state.Process.HasExited) { try { $state.Process.Kill() } catch { } }
        try { $state.Process.WaitForExit(2000) } catch { }
        $state.Process.Refresh()
        $stdout = if (Test-Path -LiteralPath $state.StdoutPath) { Get-Content -LiteralPath $state.StdoutPath -Raw -ErrorAction SilentlyContinue } else { '' }
        $stderr = if (Test-Path -LiteralPath $state.StderrPath) { Get-Content -LiteralPath $state.StderrPath -Raw -ErrorAction SilentlyContinue } else { '' }
        $result = [pscustomobject]@{
            ExitCode = if ($state.Process.HasExited) { [int]$state.Process.ExitCode } else { -1 }
            TimedOut = $timedOut
            Output = ($stdout + [Environment]::NewLine + $stderr).Trim()
        }
        $script:PollTimer.Stop()
        $script:AsyncOperation = $null
        Set-Busy $false
        Remove-Item -LiteralPath $state.StdoutPath, $state.StderrPath -Force -ErrorAction SilentlyContinue
        if ($result.TimedOut -or $result.ExitCode -ne 0) {
            $message = if ($result.TimedOut) { 'operation timed out' } else { "process exit=$($result.ExitCode)" }
            Append-Output ((T 'ErrorPrefix') + ": " + $message)
            if (-not [string]::IsNullOrWhiteSpace($result.Output)) { Append-Output $result.Output }
            Set-Status (T 'Failed')
        } else {
            & $state.Completed $result
            Set-Status (T 'Completed')
        }
    } catch {
        $script:PollTimer.Stop()
        $script:AsyncOperation = $null
        Set-Busy $false
        Append-Output ((T 'ErrorPrefix') + ': ' + $_.Exception.Message)
        Remove-Item -LiteralPath $state.StdoutPath, $state.StderrPath -Force -ErrorAction SilentlyContinue
        Set-Status (T 'Failed')
    }
}

$script:PollTimer.Add_Tick({ Poll-BackgroundAction })

function Start-BackgroundAction {
    param(
        [Parameter(Mandatory = $true)][string]$Title,
        [Parameter(Mandatory = $true)][ValidateSet('DetectGStreamer', 'DetectCodec', 'DeepD3D11', 'StopNearCast', 'ClearCache')][string]$Operation,
        [Parameter(Mandatory = $true)][scriptblock]$Completed
    )
    if ($script:Busy) { return }
    Set-Busy $true
    Set-Status $Title
    Append-Output ("`r`n=== $Title ===")

    $token = [Guid]::NewGuid().ToString('N')
    $stdoutPath = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-gui-$token.out.log")
    $stderrPath = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-gui-$token.err.log")
    $arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass')
    $timeoutMs = 60000
    switch ($Operation) {
        'DetectGStreamer' {
            $arguments += @('-File', $script:CheckScript, '-InstallDir', $script:InstallRoot, '-NoSmokeTest', '-Json')
            $timeoutMs = 180000
        }
        'DetectCodec' {
            $arguments += @('-File', $script:CheckScript, '-InstallDir', $script:InstallRoot, '-Json')
            if ($NoSmokeTest) { $arguments += '-NoSmokeTest' }
            $timeoutMs = 300000
        }
        default {
            $arguments += @('-File', $PSCommandPath, '-InstallDir', $script:InstallRoot, '-WorkerOperation', $Operation)
            if ($Operation -eq 'StopNearCast') { $timeoutMs = 30000 }
        }
    }

    try {
        $argumentLine = ($arguments | ForEach-Object { ConvertTo-NativeArgument $_ }) -join ' '
        $process = Start-Process -FilePath (Get-PowerShellPath) -ArgumentList $argumentLine `
            -RedirectStandardOutput $stdoutPath -RedirectStandardError $stderrPath `
            -WindowStyle Hidden -PassThru
        $script:AsyncOperation = [pscustomobject]@{
            Process = $process
            StartedAt = [DateTime]::UtcNow
            TimeoutMs = $timeoutMs
            StdoutPath = $stdoutPath
            StderrPath = $stderrPath
            Completed = $Completed
            Operation = $Operation
        }
    } catch {
        Set-Busy $false
        Append-Output ((T 'ErrorPrefix') + ': ' + $_.Exception.Message)
        Remove-Item -LiteralPath $stdoutPath, $stderrPath -Force -ErrorAction SilentlyContinue
        return
    }

    $script:PollTimer.Start()
}

Add-ActionButton 'DetectGStreamer' {
    Start-BackgroundAction (T 'StatusDetectGStreamer') 'DetectGStreamer' {
        param($result)
        Append-Output (Format-CheckOutput $result.Output)
        try { Set-ResultGrid ($result.Output | ConvertFrom-Json) } catch { }
    }
}
Add-ActionButton 'DetectCodec' {
    Start-BackgroundAction (T 'StatusDetectCodec') 'DetectCodec' {
        param($result)
        Append-Output (Format-CheckOutput $result.Output)
        try { Set-ResultGrid ($result.Output | ConvertFrom-Json) } catch { }
    }
}
Add-ActionButton 'DeepD3D11' {
    Start-BackgroundAction (T 'StatusD3D11') 'DeepD3D11' { param($result) Append-Output $result.Output }
}
Add-ActionButton 'StopNearCast' {
    if ([System.Windows.Forms.MessageBox]::Show((T 'ConfirmStop'), (T 'Confirm'), 'YesNo', 'Warning') -eq 'Yes') {
        Start-BackgroundAction (T 'StatusStop') 'StopNearCast' { param($result) Append-Output $result.Output }
    }
}
Add-ActionButton 'ClearCache' {
    if ([System.Windows.Forms.MessageBox]::Show((T 'ConfirmCleanup'), (T 'Confirm'), 'YesNo', 'Warning') -eq 'Yes') {
        Start-BackgroundAction (T 'StatusCleanup') 'ClearCache' { param($result) Append-Output $result.Output }
    }
}
Add-ActionButton 'OpenInstall' { Start-Process explorer.exe -ArgumentList (ConvertTo-NativeArgument $script:InstallRoot) }

Set-Language 'en'
$script:Form.Add_Shown({ $script:Form.Activate() })
[void]$script:Form.ShowDialog()
