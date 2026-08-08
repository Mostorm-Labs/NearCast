[CmdletBinding()]
param(
    [Parameter()]
    [string]$InstallDir,

    [Parameter()]
    [string]$GStreamerRoot,

    [Parameter()]
    [ValidateRange(5, 120)]
    [int]$TimeoutSeconds = 20,

    [Parameter()]
    [switch]$NoSmokeTest,

    [Parameter()]
    [switch]$Json,

    [Parameter()]
    [string]$ReportPath
)

$ErrorActionPreference = 'Stop'

function ConvertTo-NativeArgument {
    param([Parameter(Mandatory = $true)][string]$Value)

    if ($Value.Length -gt 0 -and $Value -notmatch '[\s"]') {
        return $Value
    }

    $builder = [System.Text.StringBuilder]::new()
    [void]$builder.Append('"')
    $slashes = 0
    foreach ($character in $Value.ToCharArray()) {
        if ($character -eq '\') {
            ++$slashes
            continue
        }
        if ($character -eq '"') {
            [void]$builder.Append(('\' * (($slashes * 2) + 1)))
            [void]$builder.Append('"')
            $slashes = 0
            continue
        }
        if ($slashes -gt 0) {
            [void]$builder.Append(('\' * $slashes))
            $slashes = 0
        }
        [void]$builder.Append($character)
    }
    if ($slashes -gt 0) {
        [void]$builder.Append(('\' * ($slashes * 2)))
    }
    [void]$builder.Append('"')
    return $builder.ToString()
}

function Invoke-NativeTool {
    param(
        [Parameter(Mandatory = $true)][string]$FilePath,
        [string[]]$Arguments,
        [Parameter(Mandatory = $true)][int]$Timeout
    )

    $token = [Guid]::NewGuid().ToString('N')
    $stdoutPath = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-gst-check-$token.out.log")
    $stderrPath = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-gst-check-$token.err.log")
    try {
        $argumentLine = ($Arguments | ForEach-Object { ConvertTo-NativeArgument $_ }) -join ' '
        $startParameters = @{
            FilePath = $FilePath
            RedirectStandardOutput = $stdoutPath
            RedirectStandardError = $stderrPath
            WindowStyle = 'Hidden'
            PassThru = $true
        }
        if (-not [string]::IsNullOrWhiteSpace($argumentLine)) { $startParameters.ArgumentList = $argumentLine }
        $process = Start-Process @startParameters
        $completed = $process.WaitForExit($Timeout * 1000)
        if (-not $completed) {
            try { $process.Kill() } catch { }
            $process.WaitForExit()
        } else {
            $process.WaitForExit()
        }
        $process.Refresh()
        $exitCode = if ($completed -and $process.HasExited) { [int]$process.ExitCode } else { -1 }
        $stdout = if (Test-Path -LiteralPath $stdoutPath) {
            Get-Content -LiteralPath $stdoutPath -Raw -ErrorAction SilentlyContinue
        } else { '' }
        $stderr = if (Test-Path -LiteralPath $stderrPath) {
            Get-Content -LiteralPath $stderrPath -Raw -ErrorAction SilentlyContinue
        } else { '' }
        return [pscustomobject]@{
            ExitCode = $exitCode
            TimedOut = -not $completed
            Output = ($stdout + [Environment]::NewLine + $stderr).Trim()
            Command = ('"{0}" {1}' -f $FilePath, $argumentLine)
        }
    } finally {
        Remove-Item -LiteralPath $stdoutPath, $stderrPath -Force -ErrorAction SilentlyContinue
    }
}

function Resolve-ExistingDirectory {
    param([string]$Path)
    if ([string]::IsNullOrWhiteSpace($Path)) { return $null }
    if (Test-Path -LiteralPath $Path -PathType Container) {
        return (Resolve-Path -LiteralPath $Path).Path
    }
    return $null
}

function Resolve-GStreamerRoot {
    param([string]$ExplicitRoot, [string]$ExplicitInstallDir)

    $candidates = [System.Collections.Generic.List[string]]::new()
    if (-not [string]::IsNullOrWhiteSpace($ExplicitRoot)) {
        $candidates.Add($ExplicitRoot)
    }

    $scriptRoot = (Resolve-Path -LiteralPath $PSScriptRoot).Path
    $installCandidates = [System.Collections.Generic.List[string]]::new()
    if (-not [string]::IsNullOrWhiteSpace($ExplicitInstallDir)) {
        $installCandidates.Add($ExplicitInstallDir)
    }
    $cursor = $scriptRoot
    for ($level = 0; $level -lt 4 -and -not [string]::IsNullOrWhiteSpace($cursor); $level++) {
        $installCandidates.Add($cursor)
        $parent = Split-Path -Parent $cursor
        if ($parent -eq $cursor) { break }
        $cursor = $parent
    }
    $installCandidates.Add((Join-Path $env:ProgramFiles 'NearCast'))
    $installCandidates.Add((Join-Path ${env:ProgramFiles(x86)} 'NearCast'))
    $installCandidates.Add((Join-Path $env:LOCALAPPDATA 'NearCast'))
    foreach ($dir in $installCandidates) {
        if (-not [string]::IsNullOrWhiteSpace($dir)) {
            $candidates.Add((Join-Path $dir 'runtime\gstreamer'))
            $candidates.Add((Join-Path $dir 'gstreamer'))
        }
    }

    foreach ($envName in @('GSTREAMER_1_0_ROOT_MSVC_X86_64', 'GSTREAMER_ROOT')) {
        $value = [Environment]::GetEnvironmentVariable($envName, 'Process')
        if (-not [string]::IsNullOrWhiteSpace($value)) { $candidates.Add($value) }
    }

    $seen = @{}
    foreach ($candidate in $candidates) {
        $resolved = Resolve-ExistingDirectory $candidate
        if ($null -eq $resolved) { continue }
        if ($seen.ContainsKey($resolved)) { continue }
        $seen[$resolved] = $true
        $inspect = Join-Path $resolved 'bin\gst-inspect-1.0.exe'
        $pluginDir = Join-Path $resolved 'lib\gstreamer-1.0'
        if ((Test-Path -LiteralPath $inspect -PathType Leaf) -and
            (Test-Path -LiteralPath $pluginDir -PathType Container)) {
            return $resolved
        }
    }
    return $null
}

function Get-FeatureProbe {
    param(
        [Parameter(Mandatory = $true)][string]$Inspect,
        [Parameter(Mandatory = $true)][string]$Feature,
        [Parameter(Mandatory = $true)][int]$Timeout
    )

    $result = Invoke-NativeTool -FilePath $Inspect -Arguments @($Feature) -Timeout $Timeout
    $output = [string]$result.Output
    $pluginFile = ''
    $longName = ''
    $klass = ''
    if ($output -match '(?m)^\s*Filename\s*:\s*(.+)$') {
        $pluginFile = [System.IO.Path]::GetFileName($Matches[1].Trim())
    }
    if ($output -match '(?m)^\s*Long-name\s*:\s*(.+)$') { $longName = $Matches[1].Trim() }
    if ($output -match '(?m)^\s*Klass\s*:\s*(.+)$') { $klass = $Matches[1].Trim() }
    $missing = $output -match '(?i)No such element or plugin|No such plugin|could not load plugin'
    return [pscustomobject]@{
        Feature = $Feature
        Available = ($result.ExitCode -eq 0 -and -not $result.TimedOut -and -not $missing)
        ExitCode = $result.ExitCode
        TimedOut = $result.TimedOut
        PluginFile = $pluginFile
        LongName = $longName
        Klass = $klass
        Output = $output
    }
}

function Get-FeatureCatalog {
    param(
        [Parameter(Mandatory = $true)][string]$Inspect,
        [Parameter(Mandatory = $true)][int]$Timeout
    )

    # gst-inspect without a feature prints the complete registered factory
    # catalog in one process.  Probing 20 factories one by one is much slower
    # on Windows because every invocation starts a new plugin scanner.
    $result = Invoke-NativeTool -FilePath $Inspect -Arguments @() -Timeout $Timeout
    $names = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($line in ([string]$result.Output -split "`r?`n")) {
        if ($line -match '^\s*[^:\r\n]+:\s+([^:\s]+):') {
            [void]$names.Add($Matches[1])
        }
    }
    return [pscustomobject]@{
        Available = ($result.ExitCode -eq 0 -and -not $result.TimedOut)
        Names = $names
        Result = $result
    }
}

function Format-FeatureResult {
    param([object[]]$Results)
    $available = @($Results | Where-Object { $_.Available })
    if ($available.Count -eq 0) { return 'MISSING' }
    return (($available | ForEach-Object { $_.Feature }) -join ', ')
}

function Invoke-SmokePipeline {
    param(
        [Parameter(Mandatory = $true)][string]$Launch,
        [Parameter(Mandatory = $true)][string[]]$Pipeline,
        [Parameter(Mandatory = $true)][int]$Timeout
    )
    $result = Invoke-NativeTool -FilePath $Launch -Arguments (@('-e', '-m') + $Pipeline) -Timeout $Timeout
    $hasError = $result.Output -match '(?im)(ERROR:|not-negotiated|Internal data stream error|Device was removed|Could not initialize)'
    return [pscustomobject]@{
        Passed = (-not $result.TimedOut -and $result.ExitCode -eq 0 -and -not $hasError)
        ExitCode = $result.ExitCode
        TimedOut = $result.TimedOut
        Output = $result.Output
        Command = $result.Command
    }
}

function Invoke-EncoderSmoke {
    param(
        [Parameter(Mandatory = $true)][string]$Launch,
        [Parameter(Mandatory = $true)][string]$Encoder,
        [Parameter(Mandatory = $true)][int]$Timeout
    )

    $formats = if ($Encoder -match '(?i)^(qsv|mf|amf|nv)') { @('NV12', 'I420') } else { @('I420') }
    $last = $null
    foreach ($format in $formats) {
        $pipeline = @(
            'videotestsrc', 'num-buffers=4', '!',
            "video/x-raw,format=$format,width=320,height=240,framerate=30/1", '!',
            $Encoder, '!', 'fakesink', 'sync=false')
        $last = Invoke-SmokePipeline -Launch $Launch -Pipeline $pipeline -Timeout $Timeout
        if ($last.Passed) {
            return [pscustomobject]@{ Passed = $true; Encoder = $Encoder; Format = $format; Detail = "format=$format" }
        }
    }
    return [pscustomobject]@{ Passed = $false; Encoder = $Encoder; Format = $formats[-1]; Detail = ($last.Output | Select-Object -Last 1) }
}

function Invoke-DecoderSmoke {
    param(
        [Parameter(Mandatory = $true)][string]$Launch,
        [Parameter(Mandatory = $true)][string]$Encoder,
        [Parameter(Mandatory = $true)][string]$Parser,
        [Parameter(Mandatory = $true)][string]$Decoder,
        [Parameter(Mandatory = $true)][int]$Timeout
    )

    $format = if ($Encoder -match '(?i)^(qsv|mf|amf|nv)') { 'NV12' } else { 'I420' }
    $tail = @('!', 'fakesink', 'sync=false')
    if ($Decoder -match '(?i)^d3d11.*dec$') {
        $tail = @('!', 'video/x-raw(memory:D3D11Memory)', '!', 'fakesink', 'sync=false')
    }
    $pipeline = @(
        'videotestsrc', 'num-buffers=4', '!',
        "video/x-raw,format=$format,width=320,height=240,framerate=30/1", '!',
        $Encoder, '!', $Parser, '!', $Decoder) + $tail
    $smoke = Invoke-SmokePipeline -Launch $Launch -Pipeline $pipeline -Timeout $Timeout
    return [pscustomobject]@{
        Passed = $smoke.Passed
        Encoder = $Encoder
        Decoder = $Decoder
        Detail = if ($smoke.Passed) { "encoder=$Encoder decoder=$Decoder" } else { "encoder=$Encoder decoder=$Decoder; $($smoke.Output | Select-Object -Last 1)" }
    }
}

function Add-Result {
    param([Parameter(Mandatory = $true)][object]$List, [string]$Codec,
        [string]$Kind, [string]$Status, [string]$Details)
    $List.Add([pscustomobject]@{ codec = $Codec; kind = $Kind; status = $Status; details = $Details })
}

$oldEnvironment = @{}
$environmentNames = @('PATH', 'GST_PLUGIN_PATH', 'GST_PLUGIN_PATH_1_0',
    'GST_PLUGIN_SYSTEM_PATH', 'GST_PLUGIN_SYSTEM_PATH_1_0', 'GST_PLUGIN_SCANNER',
    'GST_PLUGIN_SCANNER_1_0', 'GST_REGISTRY', 'GST_REGISTRY_1_0')
$registryPath = $null
$results = [System.Collections.Generic.List[object]]::new()
$exitCode = 0

try {
    foreach ($name in $environmentNames) {
        $oldEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
    }

    $root = Resolve-GStreamerRoot -ExplicitRoot $GStreamerRoot -ExplicitInstallDir $InstallDir
    if ($null -eq $root) {
        throw 'NearCast GStreamer runtime was not found. Expected <install>\runtime\gstreamer, or pass -GStreamerRoot.'
    }
    $inspect = Join-Path $root 'bin\gst-inspect-1.0.exe'
    $launch = Join-Path $root 'bin\gst-launch-1.0.exe'
    $scanner = Join-Path $root 'libexec\gstreamer-1.0\gst-plugin-scanner.exe'
    $pluginDir = Join-Path $root 'lib\gstreamer-1.0'
    if (-not (Test-Path -LiteralPath $inspect -PathType Leaf)) { throw "gst-inspect-1.0.exe is missing: $inspect" }
    if (-not (Test-Path -LiteralPath $pluginDir -PathType Container)) { throw "GStreamer plugin directory is missing: $pluginDir" }
    # Keep a diagnostics-only registry between runs.  Creating a new registry
    # for every button click forces GStreamer to rescan every plugin and makes
    # the GUI appear stuck for 10+ seconds.  GStreamer invalidates entries when
    # plugin files change; the Repair plugin cache action removes this file.
    $registryDirectory = Join-Path $env:LOCALAPPDATA 'NearCast\gstreamer-registry'
    New-Item -ItemType Directory -Force -Path $registryDirectory | Out-Null
    $registryPath = Join-Path $registryDirectory 'registry-diagnostics.bin'
    $binDir = Join-Path $root 'bin'
    [Environment]::SetEnvironmentVariable('PATH', "$binDir;$env:SystemRoot\System32;$env:SystemRoot", 'Process')
    foreach ($name in @('GST_PLUGIN_PATH', 'GST_PLUGIN_PATH_1_0', 'GST_PLUGIN_SYSTEM_PATH', 'GST_PLUGIN_SYSTEM_PATH_1_0')) {
        [Environment]::SetEnvironmentVariable($name, $pluginDir, 'Process')
    }
    if (Test-Path -LiteralPath $scanner -PathType Leaf) {
        foreach ($name in @('GST_PLUGIN_SCANNER', 'GST_PLUGIN_SCANNER_1_0')) {
            [Environment]::SetEnvironmentVariable($name, $scanner, 'Process')
        }
    }
    foreach ($name in @('GST_REGISTRY', 'GST_REGISTRY_1_0')) {
        [Environment]::SetEnvironmentVariable($name, $registryPath, 'Process')
    }

    $versionResult = Invoke-NativeTool -FilePath $inspect -Arguments @('--version') -Timeout $TimeoutSeconds
    if ($versionResult.ExitCode -ne 0) { throw "gst-inspect --version failed: $($versionResult.Output)" }

    $definitions = @(
        [pscustomobject]@{ codec = 'H.264'; parse = @('h264parse'); hwDecode = @('d3d11h264dec', 'd3d12h264dec', 'qsvh264dec'); swDecode = @('avdec_h264', 'openh264dec'); hwEncode = @('qsvh264enc', 'mfh264enc', 'amfh264enc', 'nvh264enc'); swEncode = @('x264enc', 'openh264enc', 'avenc_h264') },
        [pscustomobject]@{ codec = 'H.265'; parse = @('h265parse'); hwDecode = @('d3d11h265dec', 'd3d12h265dec', 'qsvh265dec'); swDecode = @('avdec_h265', 'libde265dec'); hwEncode = @('qsvh265enc', 'mfh265enc', 'amfh265enc', 'nvh265enc'); swEncode = @('x265enc', 'avenc_hevc') }
    )
    $catalog = Get-FeatureCatalog -Inspect $inspect -Timeout $TimeoutSeconds
    if (-not $catalog.Available) { throw "gst-inspect factory catalog failed: $($catalog.Result.Output)" }
    $probes = @{}
    foreach ($definition in $definitions) {
        foreach ($feature in @($definition.parse + $definition.hwDecode + $definition.swDecode + $definition.hwEncode + $definition.swEncode)) {
            if (-not $probes.ContainsKey($feature)) {
                $probes[$feature] = [pscustomobject]@{
                    Feature = $feature
                    Available = $catalog.Names.Contains($feature)
                    ExitCode = $catalog.Result.ExitCode
                    TimedOut = $catalog.Result.TimedOut
                    PluginFile = ''
                    LongName = ''
                    Klass = ''
                    Output = if ($catalog.Names.Contains($feature)) { $feature } else { 'MISSING' }
                }
            }
        }
    }

    foreach ($definition in $definitions) {
        $parse = @($definition.parse | ForEach-Object { $probes[$_] })
        $hwDecode = @($definition.hwDecode | ForEach-Object { $probes[$_] })
        $swDecode = @($definition.swDecode | ForEach-Object { $probes[$_] })
        $hwEncode = @($definition.hwEncode | ForEach-Object { $probes[$_] })
        $swEncode = @($definition.swEncode | ForEach-Object { $probes[$_] })
        $codecKey = $definition.codec.Replace('.', '').ToLowerInvariant()
        Add-Result $results $codecKey 'parser' $(if (@($parse | Where-Object Available).Count -gt 0) { 'registered' } else { 'missing' }) (Format-FeatureResult $parse)
        Add-Result $results $codecKey 'hardware-decode' $(if (@($hwDecode | Where-Object Available).Count -gt 0) { 'registered' } else { 'missing' }) (Format-FeatureResult $hwDecode)
        Add-Result $results $codecKey 'software-decode' $(if (@($swDecode | Where-Object Available).Count -gt 0) { 'registered' } else { 'missing' }) (Format-FeatureResult $swDecode)
        Add-Result $results $codecKey 'hardware-encode' $(if (@($hwEncode | Where-Object Available).Count -gt 0) { 'registered' } else { 'missing' }) (Format-FeatureResult $hwEncode)
        Add-Result $results $codecKey 'software-encode' $(if (@($swEncode | Where-Object Available).Count -gt 0) { 'registered' } else { 'missing' }) (Format-FeatureResult $swEncode)
    }

    $smokePrerequisites = $true
    if (-not $NoSmokeTest -and (Test-Path -LiteralPath $launch -PathType Leaf)) {
        foreach ($feature in @('videotestsrc', 'fakesink')) {
            if (-not $probes.ContainsKey($feature)) {
                $probes[$feature] = Get-FeatureProbe -Inspect $inspect -Feature $feature -Timeout $TimeoutSeconds
            }
            if (-not $probes[$feature].Available) { $smokePrerequisites = $false }
        }
    } else {
        $smokePrerequisites = $false
    }

    if (-not $NoSmokeTest -and $smokePrerequisites) {
        foreach ($definition in $definitions) {
            $codecKey = $definition.codec.Replace('.', '').ToLowerInvariant()
            $softwareEncoders = @($definition.swEncode | Where-Object { $probes[$_].Available })
            $hardwareEncoders = @($definition.hwEncode | Where-Object { $probes[$_].Available })
            $softwareDecoders = @($definition.swDecode | Where-Object { $probes[$_].Available })
            $hardwareDecoders = @($definition.hwDecode | Where-Object { $probes[$_].Available })
            $parseFeature = $definition.parse[0]
            $softwareEncoder = if ($softwareEncoders.Count -gt 0) { $softwareEncoders[0] } else { $null }
            $decodeEncoder = if ($softwareEncoder) { $softwareEncoder } elseif ($hardwareEncoders.Count -gt 0) { $hardwareEncoders[0] } else { $null }

            if ($hardwareEncoders.Count -gt 0) {
                $encodeSmoke = Invoke-EncoderSmoke -Launch $launch -Encoder $hardwareEncoders[0] -Timeout $TimeoutSeconds
                Add-Result $results $codecKey 'hardware-encode-smoke' $(if ($encodeSmoke.Passed) { 'pass' } else { 'fail' }) ("$($encodeSmoke.Encoder) $($encodeSmoke.Detail)")
            } else {
                Add-Result $results $codecKey 'hardware-encode-smoke' 'not-tested' 'no registered hardware encoder factory'
            }
            if ($softwareEncoders.Count -gt 0) {
                $encodeSmoke = Invoke-EncoderSmoke -Launch $launch -Encoder $softwareEncoders[0] -Timeout $TimeoutSeconds
                Add-Result $results $codecKey 'software-encode-smoke' $(if ($encodeSmoke.Passed) { 'pass' } else { 'fail' }) ("$($encodeSmoke.Encoder) $($encodeSmoke.Detail)")
            } else {
                Add-Result $results $codecKey 'software-encode-smoke' 'not-tested' 'no registered software encoder factory'
            }
            if ($decodeEncoder -and $hardwareDecoders.Count -gt 0) {
                $decodeSmoke = Invoke-DecoderSmoke -Launch $launch -Encoder $decodeEncoder -Parser $parseFeature -Decoder $hardwareDecoders[0] -Timeout $TimeoutSeconds
                Add-Result $results $codecKey 'hardware-decode-smoke' $(if ($decodeSmoke.Passed) { 'pass' } else { 'fail' }) $decodeSmoke.Detail
            } else {
                Add-Result $results $codecKey 'hardware-decode-smoke' 'not-tested' 'requires a registered encoder and hardware decoder factory'
            }
            if ($decodeEncoder -and $softwareDecoders.Count -gt 0) {
                $decodeSmoke = Invoke-DecoderSmoke -Launch $launch -Encoder $decodeEncoder -Parser $parseFeature -Decoder $softwareDecoders[0] -Timeout $TimeoutSeconds
                Add-Result $results $codecKey 'software-decode-smoke' $(if ($decodeSmoke.Passed) { 'pass' } else { 'fail' }) $decodeSmoke.Detail
            } else {
                Add-Result $results $codecKey 'software-decode-smoke' 'not-tested' 'requires a registered encoder and software decoder factory'
            }
        }
    } elseif (-not $NoSmokeTest) {
        foreach ($definition in $definitions) {
            Add-Result $results ($definition.codec.Replace('.', '').ToLowerInvariant()) 'smoke' 'not-tested' 'gst-launch, videotestsrc, or fakesink is unavailable'
        }
    }

    $summary = [pscustomobject]@{
        timestamp = [DateTimeOffset]::Now.ToString('o')
        gstreamerRoot = $root
        gstInspect = $inspect
        gstLaunch = if (Test-Path -LiteralPath $launch -PathType Leaf) { $launch } else { $null }
        version = $versionResult.Output
        scannerPresent = (Test-Path -LiteralPath $scanner -PathType Leaf)
        results = @($results)
    }
    if ($Json) {
        $text = $summary | ConvertTo-Json -Depth 6
        Write-Output $text
    } else {
        Write-Host 'NearCast GStreamer capability check'
        Write-Host ("GStreamer root: {0}" -f $root)
        Write-Host ("Version: {0}" -f (($versionResult.Output -split "`r?`n" | Select-Object -First 1).Trim()))
        Write-Host ("Plugin scanner: {0}" -f $summary.scannerPresent)
        Write-Host ''
        $results | Format-Table codec, kind, status, details -AutoSize | Out-String -Width 240 | Write-Host
        Write-Host 'registered = factory exists; pass = minimal pipeline completed; not-tested = no suitable encoder/decoder pair.'
    }
    if (-not [string]::IsNullOrWhiteSpace($ReportPath)) {
        $reportDirectory = Split-Path -Parent $ReportPath
        if (-not [string]::IsNullOrWhiteSpace($reportDirectory)) { New-Item -ItemType Directory -Force -Path $reportDirectory | Out-Null }
        if ($Json) { $summary | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $ReportPath -Encoding UTF8 }
        else { $results | Format-Table codec, kind, status, details -AutoSize | Out-String -Width 240 | Set-Content -LiteralPath $ReportPath -Encoding UTF8 }
    }
} catch {
    $exitCode = 1
    if ($Json) {
        [pscustomobject]@{ status = 'error'; error = $_.Exception.Message } | ConvertTo-Json
    } else {
        Write-Error $_.Exception.Message
    }
} finally {
    foreach ($name in $environmentNames) {
        [Environment]::SetEnvironmentVariable($name, $oldEnvironment[$name], 'Process')
    }
    # The diagnostics registry is intentionally retained for the next check.
}

exit $exitCode
