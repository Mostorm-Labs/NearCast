[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('W0', 'W1', 'Capacity1Concurrent', 'W2', 'W4', 'W9', 'W16', 'Recovery', 'Cutover', 'Churn')]
    [string]$Scenario,

    [Parameter(Mandatory = $true)]
    [string]$ExePath,

    [Parameter(Mandatory = $true)]
    [string]$OutputRoot,

    [ValidateRange(0, 86400)]
    [int]$WarmupDurationSeconds = 0,

    [ValidateRange(1, 86400)]
    [int]$MeasurementDurationSeconds = 30,

    [string[]]$SourceArguments = @(),

    [ValidateSet('KnownPass', 'KnownFail')]
    [string]$SyntheticFixture,

    [string]$InputEventsPath,

    [switch]$NoLaunch
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

Import-Module (Join-Path $PSScriptRoot 'NearCastPresentationVerification.psm1') -Force

function Write-Utf8File {
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][AllowEmptyString()][string]$Content
    )

    [System.IO.File]::WriteAllText($Path, $Content, [System.Text.UTF8Encoding]::new($false))
}

function Write-JsonFile {
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][object]$Value
    )

    Write-Utf8File -Path $Path -Content ($Value | ConvertTo-Json -Depth 20)
}

function Get-CommandText {
    param([Parameter(Mandatory = $true)][scriptblock]$Command)

    try {
        $value = & $Command 2>$null
        if ($LASTEXITCODE -ne 0 -or $null -eq $value) {
            return $null
        }
        return (($value | Out-String).Trim())
    } catch {
        return $null
    }
}

function Get-CimValue {
    param(
        [Parameter(Mandatory = $true)][string]$ClassName,
        [Parameter(Mandatory = $true)][string]$PropertyName
    )

    try {
        $instance = Get-CimInstance -ClassName $ClassName -ErrorAction Stop | Select-Object -First 1
        if ($null -eq $instance) {
            return $null
        }
        return $instance.$PropertyName
    } catch {
        return $null
    }
}

if ($Scenario -notin @('W0', 'W1', 'Capacity1Concurrent')) {
    Write-Host "scenario-not-implemented: $Scenario"
    exit 3
}

if ($SyntheticFixture -and ($NoLaunch -or $InputEventsPath)) {
    Write-Error 'synthetic-fixture-cannot-be-combined-with-runtime-input'
    exit 3
}

$runId = (Get-Date).ToUniversalTime().ToString('yyyyMMddTHHmmssfffZ') + '-' + [guid]::NewGuid().ToString('N').Substring(0, 8)
$resolvedOutputRoot = [System.IO.Path]::GetFullPath($OutputRoot)
$runDirectory = Join-Path $resolvedOutputRoot $runId
New-Item -ItemType Directory -Path $runDirectory -Force | Out-Null

$manifestPath = Join-Path $runDirectory 'manifest.json'
$metricsPath = Join-Path $runDirectory 'metrics.json'
$eventsPath = Join-Path $runDirectory 'events.jsonl'
$gatePath = Join-Path $runDirectory 'gate.json'
$logPath = Join-Path $runDirectory 'nearcast.log'

$nearcastRevision = Get-CommandText { git -C (Join-Path $PSScriptRoot '..\..') rev-parse HEAD }
$axentRevision = Get-CommandText { git -C (Join-Path $PSScriptRoot '..\..\third_party\axent') rev-parse HEAD }
$gstreamerVersion = Get-CommandText { gst-launch-1.0 --version }
$cpuName = Get-CimValue -ClassName Win32_Processor -PropertyName Name
$physicalCoreCount = Get-CimValue -ClassName Win32_Processor -PropertyName NumberOfCores
$logicalCoreCount = Get-CimValue -ClassName Win32_ComputerSystem -PropertyName NumberOfLogicalProcessors
$systemMemoryBytes = Get-CimValue -ClassName Win32_ComputerSystem -PropertyName TotalPhysicalMemory
$gpuName = Get-CimValue -ClassName Win32_VideoController -PropertyName Name
$gpuPnpIdentity = Get-CimValue -ClassName Win32_VideoController -PropertyName PNPDeviceID
$gpuDriverVersion = Get-CimValue -ClassName Win32_VideoController -PropertyName DriverVersion
$dedicatedVideoBytes = Get-CimValue -ClassName Win32_VideoController -PropertyName AdapterRAM
$windowsBuild = [System.Environment]::OSVersion.Version.ToString()

$synthetic = -not [string]::IsNullOrWhiteSpace($SyntheticFixture)
$events = [System.Collections.Generic.List[object]]::new()

if ($synthetic) {
    if ($Scenario -eq 'Capacity1Concurrent') {
        $capacitySpecs = @(
            @('ReceiverSessionOpened', 'session-a', $null, 2, 0, 0),
            @('ReceiverSessionOpened', 'session-b', $null, 2, 0, 0),
            @('SessionPriming', 'session-a', $null, 2, 0, 0),
            @('SessionPriming', 'session-b', $null, 2, 0, 0),
            @('CandidateBranchesBuilding', 'session-a', $null, 2, 0, 0),
            @('CandidateTimingReady', 'session-a', $null, 2, 0, 0),
            @('CandidateMediaReady', 'session-a', $null, 2, 0, 0),
            @('CandidateAccepted', 'session-a', $null, 2, 0, 0),
            @('CutoverArmed', 'session-a', $null, 2, 0, 0),
            @('SlotBindingCommit', 'session-a', $null, 2, 1, 1),
            @('CandidateActivated', 'session-a', $null, 2, 1, 1),
            @('CandidateBranchesBuilding', 'session-b', 'session-a', 2, 1, 1),
            @('CandidateTimingReady', 'session-b', 'session-a', 2, 1, 1),
            @('CandidateMediaReady', 'session-b', 'session-a', 2, 1, 1),
            @('CandidateAccepted', 'session-b', 'session-a', 2, 1, 1),
            @('CutoverArmed', 'session-b', 'session-a', 2, 1, 1),
            @('SlotBindingCommit', 'session-b', 'session-a', 2, 1, 2),
            @('CandidateActivated', 'session-b', 'session-a', 2, 1, 2),
            @('VictimQuiescing', 'session-b', 'session-a', 2, 1, 2),
            @('VictimBranchesRemoved', 'session-b', 'session-a', 2, 1, 2),
            @('VictimRetentionAction', 'session-b', 'session-a', 2, 1, 2)
        )
        for ($index = 0; $index -lt $capacitySpecs.Count; $index++) {
            $spec = $capacitySpecs[$index]
            $events.Add([ordered]@{
                schema = 'nearcast.presentation.event/v1'
                version = 1
                type = [string]$spec[0]
                runId = $runId
                synthetic = $true
                promotional = $false
                monotonicObservationUs = [long](1000000 + ($index * 1000))
                eventOrder = [long]($index + 1)
                sourceEpoch = 1
                sessionId = [string]$spec[1]
                candidateSessionId = [string]$spec[1]
                victimSessionId = $spec[2]
                generation = 1
                inputSessionCount = [int]$spec[3]
                presentedSessionCount = [int]$spec[4]
                slotId = 0
                slotBindingGeneration = [long]$spec[5]
                sourceToPresentUs = 20000
                inRecoveryWindow = $false
                gstreamerVersion = 'GStreamer synthetic-capacity-one-fixture'
                pipelineGpuAdapter = 'Synthetic Media GPU'
                pipelineGpuAdapterLuid = 4242
                gpuMemoryBudgetBytes = 4294967296
            })
        }
    } else {
        $latencies = if ($SyntheticFixture -eq 'KnownPass') { @(18000, 20000, 22000, 24000) } else { @(18000, 20000, -1, 24000) }
        for ($index = 0; $index -lt $latencies.Count; $index++) {
            $events.Add([ordered]@{
                schema = 'nearcast.presentation.event/v1'
                version = 1
                type = if ($Scenario -eq 'W1') { 'unified-runtime-snapshot' } else { 'legacy-runtime-snapshot' }
                runId = $runId
                synthetic = $true
                monotonicObservationUs = [long](1000000 + ($index * 33333))
                sourceEpoch = 1
                sessionId = 'synthetic-session'
                deviceId = 'synthetic-device'
                generation = 1
                inRecoveryWindow = $false
                sourceToSubmitMs = [double]$latencies[$index] / 1000.0
                submitToDecodeMs = 0.0
                decodeToPresentMs = 0.0
                presentIntervalUs = if ($index -eq 0) { 0 } else { 33333 }
                absoluteVideoTargetUs = [long](1000000 + ($index * 33333))
                absoluteAudioTargetUs = [long](999000 + ($index * 33333))
                avDeltaUs = 1000
                gstreamerVersion = 'GStreamer synthetic-recorder-fixture'
                pipelineGpuAdapter = 'Synthetic Media GPU'
                pipelineGpuAdapterLuid = 4242
                gpuMemoryBudgetBytes = 4294967296
            })
        }
    }
    $jsonLines = @($events | ForEach-Object { $_ | ConvertTo-Json -Compress -Depth 20 })
    Write-Utf8File -Path $eventsPath -Content (($jsonLines -join "`n") + "`n")
    Write-Utf8File -Path $logPath -Content "synthetic fixture: $SyntheticFixture`nnon-promotional evidence`n"
} elseif ($InputEventsPath) {
    $resolvedInputEvents = [System.IO.Path]::GetFullPath($InputEventsPath)
    if (-not (Test-Path -LiteralPath $resolvedInputEvents -PathType Leaf)) {
        Write-Error "input-events-not-found: $resolvedInputEvents"
        exit 2
    }
    [System.IO.File]::Copy($resolvedInputEvents, $eventsPath, $true)
    Write-Utf8File -Path $logPath -Content "analyzed existing events: $resolvedInputEvents`n"
} elseif ($NoLaunch) {
    Write-Utf8File -Path $eventsPath -Content ''
    Write-Utf8File -Path $logPath -Content "no-launch requested without an input event file`n"
} else {
    $resolvedExePath = [System.IO.Path]::GetFullPath($ExePath)
    if (-not (Test-Path -LiteralPath $resolvedExePath -PathType Leaf)) {
        Write-Utf8File -Path $eventsPath -Content ''
        Write-Utf8File -Path $logPath -Content "environment blocked: executable not found: $resolvedExePath`n"
    } else {
        $stderrPath = Join-Path $runDirectory 'nearcast.stderr.log'
        $previousEvidencePath = [Environment]::GetEnvironmentVariable('NEARCAST_PRESENTATION_EVIDENCE_EVENTS', 'Process')
        $previousPresentationProfile = [Environment]::GetEnvironmentVariable('NEARCAST_HID_PRESENTATION_PROFILE', 'Process')
        try {
            [Environment]::SetEnvironmentVariable('NEARCAST_PRESENTATION_EVIDENCE_EVENTS', $eventsPath, 'Process')
            if ($Scenario -eq 'W1') {
                [Environment]::SetEnvironmentVariable('NEARCAST_HID_PRESENTATION_PROFILE', 'unified', 'Process')
            }
            $process = Start-Process -FilePath $resolvedExePath -ArgumentList $SourceArguments -PassThru `
                -RedirectStandardOutput $logPath -RedirectStandardError $stderrPath
            if ($WarmupDurationSeconds -gt 0) {
                Start-Sleep -Seconds $WarmupDurationSeconds
            }
            Start-Sleep -Seconds $MeasurementDurationSeconds
            if (-not $process.HasExited) {
                Stop-Process -Id $process.Id
                $process.WaitForExit()
            }
        } finally {
            [Environment]::SetEnvironmentVariable('NEARCAST_PRESENTATION_EVIDENCE_EVENTS', $previousEvidencePath, 'Process')
            [Environment]::SetEnvironmentVariable('NEARCAST_HID_PRESENTATION_PROFILE', $previousPresentationProfile, 'Process')
            if (-not (Test-Path -LiteralPath $eventsPath)) {
                Write-Utf8File -Path $eventsPath -Content ''
            }
            if (Test-Path -LiteralPath $stderrPath) {
                $stderr = Get-Content -Raw -LiteralPath $stderrPath
                if ($stderr) {
                    [System.IO.File]::AppendAllText($logPath, $stderr, [System.Text.UTF8Encoding]::new($false))
                }
                Remove-Item -LiteralPath $stderrPath -Force
            }
        }
    }
}

$parsedEvents = [System.Collections.Generic.List[object]]::new()
if (Test-Path -LiteralPath $eventsPath) {
    foreach ($line in Get-Content -LiteralPath $eventsPath) {
        if (-not [string]::IsNullOrWhiteSpace($line)) {
            try {
                $parsedEvents.Add(($line | ConvertFrom-Json))
            } catch {
                Write-Error "invalid-events-jsonl: $($_.Exception.Message)"
                exit 2
            }
        }
    }
}

$canonicalEvents = @($parsedEvents | ForEach-Object { ConvertTo-NearCastCanonicalPresentationEvent -Event $_ })
$runtimeFingerprint = Get-NearCastRuntimeFingerprint -Events $canonicalEvents
if (-not [string]::IsNullOrWhiteSpace([string]$runtimeFingerprint.gstreamerVersion)) {
    $gstreamerVersion = $runtimeFingerprint.gstreamerVersion
}
if (-not [string]::IsNullOrWhiteSpace([string]$runtimeFingerprint.pipelineGpuAdapter)) {
    $gpuName = $runtimeFingerprint.pipelineGpuAdapter
}
$adapterLuid = $runtimeFingerprint.adapterLuid
$dxgiBudgetBytes = $runtimeFingerprint.dxgiBudgetBytes

$unavailableReasons = [ordered]@{}
foreach ($field in @(
    @('nearcastRevision', $nearcastRevision),
    @('axentRevision', $axentRevision),
    @('gstreamerVersion', $gstreamerVersion),
    @('cpuModel', $cpuName),
    @('physicalCoreCount', $physicalCoreCount),
    @('logicalCoreCount', $logicalCoreCount),
    @('systemMemoryBytes', $systemMemoryBytes),
    @('gpuVendorOrName', $gpuName),
    @('gpuDeviceOrPnPIdentity', $gpuPnpIdentity),
    @('gpuDriverVersion', $gpuDriverVersion),
    @('dedicatedVideoBytes', $dedicatedVideoBytes)
)) {
    if ($null -eq $field[1] -or [string]::IsNullOrWhiteSpace([string]$field[1])) {
        $unavailableReasons[$field[0]] = 'not-resolvable-after-runtime-and-host-resolution'
    }
}
foreach ($field in @(
    @('adapterLuid', $adapterLuid),
    @('dxgiBudgetBytes', $dxgiBudgetBytes)
)) {
    if ($null -eq $field[1]) {
        $unavailableReasons[$field[0]] = 'runtime-events-reported-no-usable-value'
    }
}
foreach ($fieldName in @('displayResolution', 'displayRefreshHz', 'powerMode')) {
    $unavailableReasons[$fieldName] = 'not-exposed-by-the-NC-MSP-00-legacy-capture-seam'
}

$latencySamples = @($canonicalEvents | Where-Object { $null -ne $_.PSObject.Properties['sourceToPresentUs'] } | ForEach-Object { [double]$_.sourceToPresentUs })
$intervalSamples = @($canonicalEvents | Where-Object { $null -ne $_.PSObject.Properties['presentIntervalUs'] -and [double]$_.presentIntervalUs -gt 0 } | ForEach-Object { [double]$_.presentIntervalUs })
$avSamples = @($canonicalEvents | Where-Object { $null -ne $_.PSObject.Properties['avDeltaUs'] } | ForEach-Object { [double]$_.avDeltaUs })

function Get-PercentileSummary {
    param([double[]]$Samples)
    if ($Samples.Count -eq 0) {
        return [ordered]@{ count = 0; p50 = $null; p95 = $null; p99 = $null }
    }
    return [ordered]@{
        count = $Samples.Count
        p50 = Get-NearCastPercentile -Samples $Samples -Percentile 0.50
        p95 = Get-NearCastPercentile -Samples $Samples -Percentile 0.95
        p99 = Get-NearCastPercentile -Samples $Samples -Percentile 0.99
    }
}

$metrics = [ordered]@{
    schema = 'nearcast.presentation.metrics/v1'
    version = 1
    runId = $runId
    scenario = $Scenario
    eventCount = $parsedEvents.Count
    sourceToPresentUs = Get-PercentileSummary -Samples $latencySamples
    presentIntervalUs = Get-PercentileSummary -Samples $intervalSamples
    absoluteAvDeltaUs = Get-PercentileSummary -Samples $avSamples
}
if ($Scenario -eq 'Capacity1Concurrent') {
    $presentedCounts = @($canonicalEvents | Where-Object {
        $null -ne $_.PSObject.Properties['presentedSessionCount']
    } | ForEach-Object { [int]$_.presentedSessionCount })
    $inputCounts = @($canonicalEvents | Where-Object {
        $null -ne $_.PSObject.Properties['inputSessionCount']
    } | ForEach-Object { [int]$_.inputSessionCount })
    $metrics['capacityOne'] = [ordered]@{
        maximumInputSessions = if ($inputCounts.Count -gt 0) { ($inputCounts | Measure-Object -Maximum).Maximum } else { 0 }
        maximumPresentedSessions = if ($presentedCounts.Count -gt 0) { ($presentedCounts | Measure-Object -Maximum).Maximum } else { 0 }
        slotCommitCount = @($canonicalEvents | Where-Object { $_.type -eq 'SlotBindingCommit' }).Count
    }
}

$checks = [System.Collections.Generic.List[object]]::new()
$checks.Add([pscustomobject]@{
    id = 'structured-events-present'
    required = $true
    result = if ($parsedEvents.Count -gt 0) { 'PASS' } else { 'BLOCKED_ENVIRONMENT' }
    detail = if ($parsedEvents.Count -gt 0) { "$($parsedEvents.Count) event(s) parsed" } else { 'no structured runtime events were captured' }
})

if ($Scenario -eq 'Capacity1Concurrent') {
    $eventTypes = @($canonicalEvents | ForEach-Object { [string]$_.type })
    $requiredTypes = @('CandidateBranchesBuilding', 'CandidateTimingReady', 'CandidateMediaReady', 'CandidateAccepted', 'CutoverArmed', 'SlotBindingCommit', 'CandidateActivated', 'VictimQuiescing', 'VictimBranchesRemoved', 'VictimRetentionAction')
    $missingTypes = @($requiredTypes | Where-Object { $eventTypes -notcontains $_ })
    $checks.Add([pscustomobject]@{
        id = 'capacity-one-v7-events'
        required = $true
        result = if ($missingTypes.Count -eq 0) { 'PASS' } else { 'FAIL' }
        detail = if ($missingTypes.Count -eq 0) { 'all required cutover events present' } else { 'missing=' + ($missingTypes -join ',') }
    })
    $maximumInput = [int]$metrics.capacityOne.maximumInputSessions
    $maximumPresented = [int]$metrics.capacityOne.maximumPresentedSessions
    $checks.Add([pscustomobject]@{
        id = 'two-sessions-capacity-one'
        required = $true
        result = if ($maximumInput -ge 2 -and $maximumPresented -eq 1) { 'PASS' } else { 'FAIL' }
        detail = "maximumInputSessions=$maximumInput maximumPresentedSessions=$maximumPresented"
    })
    $replacement = @($canonicalEvents | Where-Object { $_.candidateSessionId -eq 'session-b' } | Sort-Object eventOrder)
    $orders = @{}
    foreach ($event in $replacement) { $orders[[string]$event.type] = [long]$event.eventOrder }
    $orderedReplacement = $orders.ContainsKey('CandidateBranchesBuilding') -and
        $orders.ContainsKey('CandidateTimingReady') -and
        $orders.ContainsKey('CandidateMediaReady') -and
        $orders.ContainsKey('CandidateAccepted') -and
        $orders.ContainsKey('CutoverArmed') -and
        $orders.ContainsKey('SlotBindingCommit') -and
        $orders.ContainsKey('CandidateActivated') -and
        $orders.ContainsKey('VictimQuiescing') -and
        $orders.ContainsKey('VictimBranchesRemoved') -and
        $orders.ContainsKey('VictimRetentionAction') -and
        $orders['CandidateBranchesBuilding'] -lt $orders['CandidateTimingReady'] -and
        $orders['CandidateTimingReady'] -lt $orders['CandidateMediaReady'] -and
        $orders['CandidateMediaReady'] -lt $orders['CandidateAccepted'] -and
        $orders['CandidateAccepted'] -lt $orders['CutoverArmed'] -and
        $orders['CutoverArmed'] -lt $orders['SlotBindingCommit'] -and
        $orders['SlotBindingCommit'] -lt $orders['CandidateActivated'] -and
        $orders['CandidateActivated'] -lt $orders['VictimQuiescing'] -and
        $orders['VictimQuiescing'] -lt $orders['VictimBranchesRemoved'] -and
        $orders['VictimBranchesRemoved'] -lt $orders['VictimRetentionAction']
    $checks.Add([pscustomobject]@{
        id = 'media-ready-commit-detach-retention-order'
        required = $true
        result = if ($orderedReplacement) { 'PASS' } else { 'FAIL' }
        detail = if ($orderedReplacement) { 'build < timing < MediaReady < admission < arm < commit < activate < quiesce < detach < retention' } else { 'required replacement order was not reconstructable' }
    })
}
$sourceToPresentResult = if ($latencySamples.Count -eq 0) {
    'BLOCKED_ENVIRONMENT'
} elseif (@($latencySamples | Where-Object { $_ -lt 0 }).Count -gt 0) {
    'FAIL'
} else {
    'PASS'
}
$checks.Add([pscustomobject]@{
    id = 'nonnegative-source-to-present'
    required = $true
    result = $sourceToPresentResult
    detail = if ($latencySamples.Count -eq 0) {
        'source-to-present samples unavailable'
    } else {
        "sampleCount=$($latencySamples.Count) negativeCount=$(@($latencySamples | Where-Object { $_ -lt 0 }).Count)"
    }
})

$gateCalculation = Get-NearCastGateResult -Checks $checks
$manifest = [ordered]@{
    schema = 'nearcast.presentation.manifest/v1'
    version = 1
    runId = $runId
    scenario = $Scenario
    syntheticOrPhysical = if ($synthetic) { 'synthetic' } else { 'physical-or-runtime' }
    promotional = $false
    nearcastRevision = $nearcastRevision
    axentRevision = $axentRevision
    gstreamerVersion = $gstreamerVersion
    windowsBuild = $windowsBuild
    cpuModel = $cpuName
    physicalCoreCount = $physicalCoreCount
    logicalCoreCount = $logicalCoreCount
    systemMemoryBytes = $systemMemoryBytes
    gpuVendorOrName = $gpuName
    gpuDeviceOrPnPIdentity = $gpuPnpIdentity
    adapterLuid = $adapterLuid
    gpuDriverVersion = $gpuDriverVersion
    dedicatedVideoBytes = $dedicatedVideoBytes
    dxgiBudgetBytes = $dxgiBudgetBytes
    displayResolution = $null
    displayRefreshHz = $null
    powerMode = $null
    executionProfile = if ($Scenario -eq 'W1') { 'UnifiedPresentation' } elseif ($Scenario -eq 'Capacity1Concurrent') { 'UnifiedPresentationCapacity1Concurrent' } else { 'Legacy-HID-split' }
    configuredPresentationCapacity = 1
    configuredAudioPolicy = 'SingleFocus'
    inputSessionCount = if ($Scenario -eq 'Capacity1Concurrent') { [int]$metrics.capacityOne.maximumInputSessions } elseif ($parsedEvents.Count -gt 0) { 1 } else { 0 }
    presentedSessionCount = if ($Scenario -eq 'Capacity1Concurrent') { [int]$metrics.capacityOne.maximumPresentedSessions } elseif ($parsedEvents.Count -gt 0) { 1 } else { 0 }
    codecResolutionFps = @()
    outputMode = 'single-window'
    warmupDurationSeconds = $WarmupDurationSeconds
    measurementDurationSeconds = $MeasurementDurationSeconds
    fixtureOrPhysicalDeviceIdentity = if ($synthetic) { $SyntheticFixture } else { 'runtime-capture' }
    unavailableReasons = $unavailableReasons
}

$gate = [ordered]@{
    schema = 'nearcast.presentation.gate/v1'
    version = 1
    gateName = if ($Scenario -eq 'W1') { 'NC-MSP-03-W1-EvidenceSurface' } elseif ($Scenario -eq 'Capacity1Concurrent') { 'NC-MSP-04-Capacity1Concurrent-EvidenceSurface' } else { 'NC-MSP-00-W0-CaptureCapability' }
    result = $gateCalculation.result
    promotional = $false
    blockingChecks = @($gateCalculation.blockingChecks)
    corroborativeFindings = @($gateCalculation.corroborativeFindings)
    failedChecks = @($gateCalculation.failedChecks)
    evidenceFiles = @('manifest.json', 'metrics.json', 'events.jsonl', 'nearcast.log')
}

Write-JsonFile -Path $manifestPath -Value $manifest
Write-JsonFile -Path $metricsPath -Value $metrics
Write-JsonFile -Path $gatePath -Value $gate

Write-Host "NearCast presentation verification bundle: $runDirectory"
Write-Host "Result: $($gate.result) (promotional=false)"

if ($gate.result -eq 'PASS') {
    exit 0
}
exit 2
