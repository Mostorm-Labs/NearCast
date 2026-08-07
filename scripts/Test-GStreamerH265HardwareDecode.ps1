[CmdletBinding()]
param(
    [Parameter()]
    [string]$InputFile,

    [Parameter()]
    [string]$GStreamerBin,

    [Parameter()]
    [ValidateRange(5, 600)]
    [int]$TimeoutSeconds = 60,

    [Parameter()]
    [switch]$Display,

    [Parameter()]
    [switch]$InspectOnly,

    [Parameter()]
    [string]$ReportPath
)

$ErrorActionPreference = 'Stop'

function Resolve-GStreamerTool {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Name
    )

    if (-not [string]::IsNullOrWhiteSpace($GStreamerBin)) {
        $candidate = Join-Path $GStreamerBin ($Name + '.exe')
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
        throw "GStreamer tool not found: $candidate"
    }

    $command = Get-Command ($Name + '.exe') -ErrorAction SilentlyContinue
    if ($null -eq $command) {
        $command = Get-Command $Name -ErrorAction SilentlyContinue
    }
    if ($null -eq $command) {
        throw "$Name was not found. Add the GStreamer bin directory to PATH or pass -GStreamerBin."
    }
    return $command.Source
}

function ConvertTo-NativeArgument {
    param([Parameter(Mandatory = $true)][string]$Value)

    if ($Value.Length -gt 0 -and $Value -notmatch '[\s"]') {
        return $Value
    }

    # Quote according to the Windows CommandLineToArgvW rules used by native
    # applications. Backslashes immediately before a quote or the closing
    # quote must be doubled.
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
        [Parameter(Mandatory = $true)][string[]]$Arguments,
        [Parameter(Mandatory = $true)][int]$Timeout
    )

    $token = [Guid]::NewGuid().ToString('N')
    $stdoutPath = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-gst-$token.out.log")
    $stderrPath = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-gst-$token.err.log")
    try {
        $argumentLine = ($Arguments | ForEach-Object { ConvertTo-NativeArgument $_ }) -join ' '
        $process = Start-Process -FilePath $FilePath `
            -ArgumentList $argumentLine `
            -RedirectStandardOutput $stdoutPath `
            -RedirectStandardError $stderrPath `
            -WindowStyle Hidden `
            -PassThru

        $completed = $process.WaitForExit($Timeout * 1000)
        if (-not $completed) {
            try { $process.Kill() } catch { }
            $process.WaitForExit()
        } else {
            # Complete asynchronous redirected-stream draining before reading
            # ExitCode. Windows PowerShell may otherwise expose it as null.
            $process.WaitForExit()
        }
        $process.Refresh()
        $nativeExitCode = if ($completed -and $process.HasExited) {
            [int]$process.ExitCode
        } else { -1 }

        $stdout = if (Test-Path -LiteralPath $stdoutPath) {
            Get-Content -LiteralPath $stdoutPath -Raw -ErrorAction SilentlyContinue
        } else { '' }
        $stderr = if (Test-Path -LiteralPath $stderrPath) {
            Get-Content -LiteralPath $stderrPath -Raw -ErrorAction SilentlyContinue
        } else { '' }
        return [pscustomobject]@{
            ExitCode = $nativeExitCode
            TimedOut = -not $completed
            Output = ($stdout + [Environment]::NewLine + $stderr).Trim()
            Command = ('"{0}" {1}' -f $FilePath, $argumentLine)
        }
    } finally {
        Remove-Item -LiteralPath $stdoutPath, $stderrPath -Force -ErrorAction SilentlyContinue
    }
}

function Get-InputPipeline {
    param([Parameter(Mandatory = $true)][string]$Path)

    $extension = [System.IO.Path]::GetExtension($Path).ToLowerInvariant()
    switch ($extension) {
        '.h265' { return @('filesrc', "location=$Path", '!', 'h265parse') }
        '.hevc' { return @('filesrc', "location=$Path", '!', 'h265parse') }
        '.265'  { return @('filesrc', "location=$Path", '!', 'h265parse') }
        '.mp4'  { return @('filesrc', "location=$Path", '!', 'qtdemux', '!', 'h265parse') }
        '.mov'  { return @('filesrc', "location=$Path", '!', 'qtdemux', '!', 'h265parse') }
        '.mkv'  { return @('filesrc', "location=$Path", '!', 'matroskademux', '!', 'h265parse') }
        '.ts'   { return @('filesrc', "location=$Path", '!', 'tsdemux', '!', 'h265parse') }
        '.m2ts' { return @('filesrc', "location=$Path", '!', 'tsdemux', '!', 'h265parse') }
        default {
            throw "Unsupported input extension '$extension'. Use raw .h265/.hevc/.265, MP4, MOV, MKV, TS, or M2TS."
        }
    }
}

$report = [System.Collections.Generic.List[string]]::new()
function Add-ReportLine {
    param([string]$Text = '')
    $report.Add($Text)
    Write-Host $Text
}

try {
    $gstInspect = Resolve-GStreamerTool 'gst-inspect-1.0'
    $gstLaunch = Resolve-GStreamerTool 'gst-launch-1.0'

    Add-ReportLine 'NearCast GStreamer H.265 hardware decode probe'
    Add-ReportLine ("Timestamp: {0:o}" -f [DateTimeOffset]::Now)
    Add-ReportLine ("gst-inspect: $gstInspect")
    Add-ReportLine ("gst-launch:  $gstLaunch")
    Add-ReportLine

    $version = Invoke-NativeTool $gstInspect @('--version') $TimeoutSeconds
    Add-ReportLine '=== GStreamer version ==='
    Add-ReportLine $version.Output
    if ($version.ExitCode -ne 0) {
        throw "gst-inspect --version failed with exit code $($version.ExitCode)."
    }

    $requiredFeatures = @('h265parse', 'd3d11h265dec', 'fakesink')
    if ($Display) {
        $requiredFeatures += 'd3d11videosink'
    }

    $featureOutputs = @{}
    foreach ($feature in $requiredFeatures) {
        $inspection = Invoke-NativeTool $gstInspect @($feature) $TimeoutSeconds
        $featureOutputs[$feature] = $inspection.Output
        Add-ReportLine
        Add-ReportLine ("=== Feature: $feature ===")
        Add-ReportLine $inspection.Output
        if ($inspection.ExitCode -ne 0 -or $inspection.TimedOut) {
            throw "Required GStreamer feature '$feature' is unavailable."
        }
    }

    $decoderInfo = [string]$featureOutputs['d3d11h265dec']
    $advertisesMain = $decoderInfo -match '(?i)main'
    $advertisesMain10 = $decoderInfo -match '(?i)main-10|main10|P010_10LE|P010'
    Add-ReportLine
    Add-ReportLine '=== Decoder capability summary ==='
    Add-ReportLine ("HEVC Main advertised:   $advertisesMain")
    Add-ReportLine ("HEVC Main10 advertised: $advertisesMain10")

    if ($InspectOnly) {
        Add-ReportLine
        Add-ReportLine 'RESULT: CANDIDATE ONLY'
        Add-ReportLine 'The D3D11 H.265 decoder is registered, but no real bitstream was decoded.'
        Add-ReportLine 'Run again with -InputFile to verify hardware decode and D3D11Memory negotiation.'
        $exitCode = 0
    } else {
        if ([string]::IsNullOrWhiteSpace($InputFile)) {
            throw 'Pass -InputFile for a definitive test, or use -InspectOnly for feature inspection.'
        }
        $resolvedInput = (Resolve-Path -LiteralPath $InputFile).Path
        $inputPipeline = Get-InputPipeline $resolvedInput
        $sinkPipeline = if ($Display) {
            @('!', 'd3d11videosink', 'sync=false')
        } else {
            @('!', 'fakesink', 'sync=false')
        }
        $pipeline = @('-e', '-m', '-v') + $inputPipeline + @(
            '!', 'd3d11h265dec',
            '!', 'video/x-raw(memory:D3D11Memory)'
        ) + $sinkPipeline

        Add-ReportLine
        Add-ReportLine '=== Real bitstream decode ==='
        Add-ReportLine ("Input: $resolvedInput")
        $decode = Invoke-NativeTool $gstLaunch $pipeline $TimeoutSeconds
        Add-ReportLine ("Command: $($decode.Command)")
        Add-ReportLine $decode.Output

        $d3d11MemoryNegotiated = $decode.Output -match '(?i)video/x-raw\(memory:D3D11Memory\)'
        $hasPipelineError = $decode.Output -match '(?im)^ERROR|not-negotiated|Internal data stream error|Device was removed'
        $success = -not $decode.TimedOut -and $decode.ExitCode -eq 0 -and
            $d3d11MemoryNegotiated -and -not $hasPipelineError

        Add-ReportLine
        Add-ReportLine '=== Verification summary ==='
        Add-ReportLine ("Process exit code:        $($decode.ExitCode)")
        Add-ReportLine ("Timed out:                $($decode.TimedOut)")
        Add-ReportLine ("D3D11Memory negotiated:   $d3d11MemoryNegotiated")
        Add-ReportLine ("Pipeline error detected:  $hasPipelineError")
        if ($success) {
            Add-ReportLine 'RESULT: PASS - d3d11h265dec decoded the sample and preserved D3D11Memory.'
            $exitCode = 0
        } else {
            Add-ReportLine 'RESULT: FAIL - hardware HEVC decode was not proven.'
            $exitCode = 1
        }
    }
} catch {
    Add-ReportLine
    Add-ReportLine ("RESULT: FAIL - {0}" -f $_.Exception.Message)
    $exitCode = 1
} finally {
    if ([string]::IsNullOrWhiteSpace($ReportPath)) {
        $ReportPath = Join-Path (Get-Location) (
            'gstreamer-h265-probe-{0}.log' -f (Get-Date -Format 'yyyyMMdd-HHmmss'))
    }
    $reportDirectory = Split-Path -Parent $ReportPath
    if (-not [string]::IsNullOrWhiteSpace($reportDirectory) -and
        -not (Test-Path -LiteralPath $reportDirectory)) {
        New-Item -ItemType Directory -Path $reportDirectory -Force | Out-Null
    }
    $report | Set-Content -LiteralPath $ReportPath -Encoding UTF8
    Write-Host
    Write-Host "Report: $ReportPath"
}

exit $exitCode
