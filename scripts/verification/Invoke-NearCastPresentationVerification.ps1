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

    [ValidateSet(4, 9, 16)]
    [int]$TargetCapacity = 4,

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

function Get-EventPropertyValue {
    param(
        [Parameter(Mandatory = $true)][object]$Event,
        [Parameter(Mandatory = $true)][string]$Name
    )

    $property = $Event.PSObject.Properties[$Name]
    if ($null -eq $property) {
        return $null
    }
    return $property.Value
}

if ($Scenario -notin @('W0', 'W1', 'Capacity1Concurrent', 'W2', 'W4', 'W9', 'W16', 'Recovery', 'Churn')) {
    Write-Host "scenario-not-implemented: $Scenario"
    exit 3
}

if ($PSBoundParameters.ContainsKey('TargetCapacity') -and $Scenario -ne 'Churn') {
    Write-Error 'target-capacity-is-only-valid-for-churn'
    exit 3
}

$viewCapacity = if ($Scenario -eq 'W16') { 16 } elseif ($Scenario -eq 'W9') { 9 } else { 4 }
$gridColumns = if ($viewCapacity -eq 16) { 4 } elseif ($viewCapacity -eq 9) { 3 } else { 2 }
$gridCellWidth = if ($viewCapacity -eq 4) { 640 } else { 480 }
$gridCellHeight = if ($viewCapacity -eq 4) { 360 } else { 270 }
$viewPrefix = "w$viewCapacity"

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
    if ($Scenario -eq 'Recovery') {
        $recoverySpecs = @(
            @{ type='RecoveryAuthorized'; scope='SessionVideo'; owner='session-a/video'; attempt=1; clock=1; video=1; audio=1; branch=1; reattach=0; stale=$false },
            @{ type='RecoveryStarted'; scope='SessionVideo'; owner='session-a/video'; attempt=1; clock=1; video=1; audio=1; branch=1; reattach=0; stale=$false },
            @{ type='BranchQuarantined'; scope='SessionVideo'; owner='session-a/video'; attempt=1; clock=1; video=1; audio=1; branch=1; reattach=0; stale=$false },
            @{ type='BranchReattached'; scope='SessionVideo'; owner='session-a/video'; attempt=1; clock=1; video=1; audio=1; branch=2; reattach=1; stale=$false },
            @{ type='RecoveryCompleted'; scope='SessionVideo'; owner='session-a/video'; attempt=1; clock=1; video=1; audio=1; branch=2; reattach=1; stale=$false },
            @{ type='RecoveryAuthorized'; scope='SharedVideo'; owner='shared-video'; attempt=1; clock=1; video=1; audio=1; branch=0; reattach=0; stale=$false },
            @{ type='SharedPipelineRebound'; scope='SharedVideo'; owner='shared-video'; attempt=1; clock=1; video=2; audio=1; branch=0; reattach=2; stale=$false },
            @{ type='RecoveryCompleted'; scope='SharedVideo'; owner='shared-video'; attempt=1; clock=1; video=2; audio=1; branch=0; reattach=2; stale=$false },
            @{ type='RecoveryAuthorized'; scope='SharedAudio'; owner='shared-audio'; attempt=1; clock=1; video=2; audio=1; branch=0; reattach=0; stale=$false },
            @{ type='AudioFocusRestored'; scope='SharedAudio'; owner='shared-audio'; attempt=1; clock=1; video=2; audio=2; branch=0; reattach=2; stale=$false },
            @{ type='RecoveryCompleted'; scope='SharedAudio'; owner='shared-audio'; attempt=1; clock=1; video=2; audio=2; branch=0; reattach=2; stale=$false },
            @{ type='StaleEventDropped'; scope='SessionVideo'; owner='session-a/video'; attempt=1; clock=1; video=1; audio=1; branch=1; reattach=0; stale=$true },
            @{ type='RecoveryAuthorized'; scope='PresentationClock'; owner='presentation-clock'; attempt=1; clock=1; video=2; audio=2; branch=0; reattach=0; stale=$false },
            @{ type='ClockEpochAdvanced'; scope='PresentationClock'; owner='presentation-clock'; attempt=1; clock=2; video=3; audio=3; branch=0; reattach=4; stale=$false },
            @{ type='RecoveryCompleted'; scope='PresentationClock'; owner='presentation-clock'; attempt=1; clock=2; video=3; audio=3; branch=0; reattach=4; stale=$false }
        )
        if ($SyntheticFixture -eq 'KnownFail') {
            $recoverySpecs = @($recoverySpecs | Where-Object { $_.type -ne 'ClockEpochAdvanced' })
        }
        for ($index = 0; $index -lt $recoverySpecs.Count; $index++) {
            $spec = $recoverySpecs[$index]
            $events.Add([ordered]@{
                schema = 'nearcast.presentation.event/v1'
                version = 1
                type = [string]$spec.type
                runId = $runId
                synthetic = $true
                promotional = $false
                monotonicObservationUs = [long](1000000 + ($index * 1000))
                eventOrder = [long]($index + 1)
                sourceEpoch = 1
                sessionId = 'session-a'
                generation = 1
                recoveryScope = [string]$spec.scope
                recoveryOwner = [string]$spec.owner
                recoveryAttempt = [int]$spec.attempt
                lifecycleGeneration = 1
                presentationClockEpoch = [long]$spec.clock
                videoPipelineEpoch = [long]$spec.video
                audioPipelineEpoch = [long]$spec.audio
                branchGeneration = [long]$spec.branch
                slotBindingGeneration = 1
                branchReattachCount = [int]$spec.reattach
                baseTimeRebound = $spec.type -in @('SharedPipelineRebound', 'ClockEpochAdvanced')
                staleEventDropped = [bool]$spec.stale
                inputSessionCount = 2
                presentedSessionCount = 2
                sourceToPresentUs = 20000
                inRecoveryWindow = $true
                gstreamerVersion = 'GStreamer synthetic-recovery-fixture'
                pipelineGpuAdapter = 'Synthetic D3D11 Media GPU'
                pipelineGpuAdapterLuid = 4242
                gpuMemoryBudgetBytes = 4294967296
            })
        }
    } elseif ($Scenario -in @('W4', 'W9', 'W16')) {
        $w4Order = 0
        function Add-W4FixtureEvent {
            param([string]$Type, [string]$Session, [hashtable]$Values = @{})
            $script:w4Order++
            $event = [ordered]@{
                schema = 'nearcast.presentation.event/v1'; version = 1
                type = $Type; runId = $runId; synthetic = $true; promotional = $false
                eventOrder = [long]$script:w4Order
                monotonicObservationUs = [long](1000000 + $script:w4Order * 1000)
                sessionId = $Session; sourceEpoch = 1; generation = 1
                configuredPresentationCapacity = $viewCapacity
                validatedVideoPresentationCapacity = 1
                inputSessionCount = $viewCapacity + 1; presentedSessionCount = $viewCapacity
                videoPipelineId = "video-shared-$viewPrefix"; audioPipelineId = "audio-shared-$viewPrefix"
                videoPipelineEpoch = 1; audioPipelineEpoch = 1
                activeVideoBranchCount = $viewCapacity; activeAudioBranchCount = $viewCapacity
                presentationClockEpoch = 1; sourceToPresentUs = 20000
                compositorFactory = 'd3d11compositor'; videoMemoryDomain = 'D3D11Memory'
                gstreamerVersion = "GStreamer synthetic-$viewPrefix-fixture"
                pipelineGpuAdapter = 'Synthetic D3D11 Media GPU'
                pipelineGpuAdapterLuid = 4242; gpuMemoryBudgetBytes = 4294967296
            }
            foreach ($key in $Values.Keys) { $event[$key] = $Values[$key] }
            $events.Add($event)
        }
        foreach ($index in 0..$viewCapacity) {
            Add-W4FixtureEvent 'ReceiverSessionOpened' "session-$index" @{
                presentedSessionCount = [Math]::Min($index, $viewCapacity)
            }
        }
        foreach ($index in 0..($viewCapacity - 1)) {
            Add-W4FixtureEvent 'SlotBindingCommit' "session-$index" @{
                presentedSessionCount = $index + 1; slotId = $index
                slotBindingGeneration = 1; layoutRevision = $viewCapacity
            }
            Add-W4FixtureEvent 'SlotGeometryApplied' "session-$index" @{
                slotId = $index; slotBindingGeneration = 1; layoutRevision = $viewCapacity
                geometryX = [double](($index % $gridColumns) * $gridCellWidth)
                geometryY = [double]([Math]::Floor($index / $gridColumns) * $gridCellHeight)
                geometryWidth = [double]$gridCellWidth; geometryHeight = [double]$gridCellHeight
            }
            Add-W4FixtureEvent 'AudioParticipationChanged' "session-$index" @{
                audioFocusSessionId = 'session-0'; audible = ($index -eq 0)
                focusRevision = 1
            }
        }
        $serviceSequence = 0
        foreach ($media in @('Video', 'Audio')) {
            foreach ($round in 1..2) {
                foreach ($index in 0..($viewCapacity - 1)) {
                    $serviceSequence++
                    Add-W4FixtureEvent 'BranchService' "session-$index" @{
                        mediaKind = $media; serviceSequence = $serviceSequence
                        lastServiceSequence = $serviceSequence
                        maximumEligibleServiceGap = $viewCapacity - 1
                    }
                }
            }
        }
        Add-W4FixtureEvent 'BranchWouldBlock' 'session-0' @{
            mediaKind = 'Video'; skippedFullCount = 1
        }
        Add-W4FixtureEvent 'BranchService' 'session-1' @{
            mediaKind = 'Video'; serviceSequence = (4 * $viewCapacity + 1)
            lastServiceSequence = (4 * $viewCapacity + 1)
            maximumEligibleServiceGap = $viewCapacity - 1
        }
        foreach ($type in @('CandidateMediaReady', 'CutoverArmed', 'SlotBindingCommit',
                            'VictimBranchesRemoved', 'VictimRetentionAction')) {
            Add-W4FixtureEvent $type "session-$viewCapacity" @{
                candidateSessionId = "session-$viewCapacity"; victimSessionId = 'session-0'
                slotId = 0; slotBindingGeneration = 2; layoutRevision = $viewCapacity + 1
            }
        }
        foreach ($index in 1..($viewCapacity - 1)) {
            Add-W4FixtureEvent 'SlotGeometryApplied' "session-$index" @{
                slotId = $index; slotBindingGeneration = 1; layoutRevision = $viewCapacity + 1
                geometryX = [double](($index % $gridColumns) * $gridCellWidth)
                geometryY = [double]([Math]::Floor($index / $gridColumns) * $gridCellHeight)
                geometryWidth = [double]$gridCellWidth; geometryHeight = [double]$gridCellHeight
            }
        }
        Add-W4FixtureEvent 'SlotGeometryApplied' "session-$viewCapacity" @{
            slotId = 0; slotBindingGeneration = 2; layoutRevision = $viewCapacity + 1
            geometryX = 0.0; geometryY = 0.0
            geometryWidth = [double]$gridCellWidth; geometryHeight = [double]$gridCellHeight
        }
        Add-W4FixtureEvent 'BranchReattached' 'session-1' @{
            recoveryScope = 'SessionVideo'; branchGeneration = 2
            branchReattachCount = 1
        }
        Add-W4FixtureEvent 'SharedPipelineRebound' "session-$viewCapacity" @{
            recoveryScope = 'SharedVideo'; videoPipelineEpoch = 2
            branchReattachCount = $viewCapacity; presentationClockEpoch = 1
        }
        Add-W4FixtureEvent 'AudioFocusRestored' "session-$viewCapacity" @{
            recoveryScope = 'SharedAudio'; videoPipelineEpoch = 2
            audioPipelineEpoch = 2; branchReattachCount = $viewCapacity
            presentationClockEpoch = 1
        }
        if ($Scenario -in @('W9', 'W16')) {
            Add-W4FixtureEvent 'BranchService' 'session-2' @{
                mediaKind = 'Video'; serviceSequence = (4 * $viewCapacity + 2)
                lastServiceSequence = (4 * $viewCapacity + 2)
                maximumEligibleServiceGap = 8; controlUnderLoad = $true
            }
        }
        if ($SyntheticFixture -eq 'KnownFail') {
            foreach ($event in $events) { $event.configuredPresentationCapacity = $viewCapacity - 1 }
            $events[1].videoPipelineId = 'second-video-pipeline'
            @($events | Where-Object { $_.type -eq 'SlotGeometryApplied' })[0].geometryWidth = 600.0
            @($events | Where-Object { $_.type -eq 'BranchService' })[0].maximumEligibleServiceGap = $viewCapacity
        }
    } elseif ($Scenario -eq 'Churn') {
        $transactionCount = if ($SyntheticFixture -eq 'KnownPass') { 100 } else { 20 }
        $baseline = [long]1000000000
        for ($index = 0; $index -le $transactionCount + 1; ++$index) {
            $type = if ($index -eq 0) { 'ChurnBaseline' } elseif ($index -eq $transactionCount + 1) {
                'ChurnFinal'
            } else { 'ChurnTransactionCompleted' }
            $growth = if ($SyntheticFixture -eq 'KnownPass') { 0.03 } else { 0.08 }
            $events.Add([ordered]@{
                schema = 'nearcast.presentation.event/v1'; version = 1
                type = $type; runId = $runId; synthetic = $true; promotional = $false
                eventOrder = [long]($index + 1); monotonicObservationUs = [long](1000000 + $index * 1000)
                transactionId = if ($type -eq 'ChurnTransactionCompleted') { [long]$index } else { $null }
                attachedSessionId = if ($type -eq 'ChurnTransactionCompleted') { "session-$index" } else { $null }
                detachedSessionId = if ($type -eq 'ChurnTransactionCompleted') { "session-$($index - 1)" } else { $null }
                configuredPresentationCapacity = $TargetCapacity
                inputSessionCount = $TargetCapacity + 1
                validatedVideoPresentationCapacity = if ($SyntheticFixture -eq 'KnownFail' -and
                    $TargetCapacity -in @(9, 16)) { $TargetCapacity } else { 1 }
                presentedSessionCount = $TargetCapacity; sourceToPresentUs = 20000
                processFootprintBytes = [long]($baseline * (1 + $growth * $index / ($transactionCount + 1)))
                gpuFootprintBytes = [long]($baseline * (1 + $growth * $index / ($transactionCount + 1)))
                gpuCurrentUsageBytes = if ($SyntheticFixture -eq 'KnownPass') { 3000000000 } else { 4000000000 }
                gpuMemoryBudgetBytes = 4294967296
                bottleneckHeadroomPercent = if ($SyntheticFixture -eq 'KnownPass') { 25.0 } else { 10.0 }
                gstreamerVersion = 'GStreamer synthetic-churn-fixture'
                pipelineGpuAdapter = 'Synthetic D3D11 Media GPU'
                pipelineGpuAdapterLuid = 4242
            })
        }
    } elseif ($Scenario -eq 'W2') {
        $w2Specs = @(
            @{ type = 'ReceiverSessionOpened'; session = 'session-a'; inputs = 3; presented = 0 },
            @{ type = 'ReceiverSessionOpened'; session = 'session-b'; inputs = 3; presented = 0 },
            @{ type = 'ReceiverSessionOpened'; session = 'session-c'; inputs = 3; presented = 0 },
            @{ type = 'SlotBindingCommit'; session = 'session-a'; inputs = 3; presented = 1; slot = 0; binding = 1; layout = 1; x = 0; width = 1280 },
            @{ type = 'SlotGeometryApplied'; session = 'session-a'; inputs = 3; presented = 1; slot = 0; binding = 1; layout = 1; x = 0; width = 1280 },
            @{ type = 'SlotBindingCommit'; session = 'session-b'; inputs = 3; presented = 2; slot = 1; binding = 1; layout = 2; x = 640; width = 640 },
            @{ type = 'SlotGeometryApplied'; session = 'session-a'; inputs = 3; presented = 2; slot = 0; binding = 1; layout = 2; x = 0; width = 640 },
            @{ type = 'SlotGeometryApplied'; session = 'session-b'; inputs = 3; presented = 2; slot = 1; binding = 1; layout = 2; x = 640; width = 640 },
            @{ type = 'AudioParticipationChanged'; session = 'session-a'; inputs = 3; presented = 2; audible = $true; focus = 'session-a' },
            @{ type = 'AudioParticipationChanged'; session = 'session-b'; inputs = 3; presented = 2; audible = $false; focus = 'session-a' },
            @{ type = 'BranchService'; session = 'session-a'; inputs = 3; presented = 2; service = 1 },
            @{ type = 'BranchWouldBlock'; session = 'session-b'; inputs = 3; presented = 2; skipped = 1 },
            @{ type = 'BranchService'; session = 'session-a'; inputs = 3; presented = 2; service = 2 },
            @{ type = 'CandidateBranchesBuilding'; session = 'session-c'; victim = 'session-a'; inputs = 3; presented = 2; slot = 0; binding = 1 },
            @{ type = 'CandidateTimingReady'; session = 'session-c'; victim = 'session-a'; inputs = 3; presented = 2; slot = 0; binding = 1 },
            @{ type = 'CandidateMediaReady'; session = 'session-c'; victim = 'session-a'; inputs = 3; presented = 2; slot = 0; binding = 1 },
            @{ type = 'CandidateAccepted'; session = 'session-c'; victim = 'session-a'; inputs = 3; presented = 2; slot = 0; binding = 1 },
            @{ type = 'CutoverArmed'; session = 'session-c'; victim = 'session-a'; inputs = 3; presented = 2; slot = 0; binding = 1 },
            @{ type = 'SlotBindingCommit'; session = 'session-c'; victim = 'session-a'; inputs = 3; presented = 2; slot = 0; binding = 2; layout = 3; x = 0; width = 640 },
            @{ type = 'SlotGeometryApplied'; session = 'session-c'; inputs = 3; presented = 2; slot = 0; binding = 2; layout = 3; x = 0; width = 640 },
            @{ type = 'SlotGeometryApplied'; session = 'session-b'; inputs = 3; presented = 2; slot = 1; binding = 1; layout = 3; x = 640; width = 640 },
            @{ type = 'VictimQuiescing'; session = 'session-c'; victim = 'session-a'; inputs = 3; presented = 2; slot = 0; binding = 2 },
            @{ type = 'VictimBranchesRemoved'; session = 'session-c'; victim = 'session-a'; inputs = 3; presented = 2; slot = 0; binding = 2 },
            @{ type = 'VictimRetentionAction'; session = 'session-c'; victim = 'session-a'; inputs = 3; presented = 2; slot = 0; binding = 2 },
            @{ type = 'AudioParticipationChanged'; session = 'session-b'; inputs = 3; presented = 2; audible = $true; focus = 'session-b' },
            @{ type = 'AudioParticipationChanged'; session = 'session-c'; inputs = 3; presented = 2; audible = $false; focus = 'session-b' }
        )
        for ($index = 0; $index -lt $w2Specs.Count; $index++) {
            $spec = $w2Specs[$index]
            $events.Add([ordered]@{
                schema = 'nearcast.presentation.event/v1'
                version = 1
                type = [string]$spec.type
                runId = $runId
                synthetic = $true
                promotional = $false
                monotonicObservationUs = [long](1000000 + ($index * 1000))
                eventOrder = [long]($index + 1)
                sourceEpoch = 1
                sessionId = [string]$spec.session
                candidateSessionId = [string]$spec.session
                victimSessionId = if ($spec.ContainsKey('victim')) { $spec.victim } else { $null }
                generation = 1
                configuredPresentationCapacity = 2
                inputSessionCount = [int]$spec.inputs
                presentedSessionCount = [int]$spec.presented
                slotId = if ($spec.ContainsKey('slot')) { [int]$spec.slot } else { $null }
                slotBindingGeneration = if ($spec.ContainsKey('binding')) { [long]$spec.binding } else { $null }
                layoutRevision = if ($spec.ContainsKey('layout')) { [long]$spec.layout } else { $null }
                geometryX = if ($spec.ContainsKey('x')) { [double]$spec.x } else { $null }
                geometryY = if ($spec.ContainsKey('x')) { 0.0 } else { $null }
                geometryWidth = if ($spec.ContainsKey('width')) { [double]$spec.width } else { $null }
                geometryHeight = if ($spec.ContainsKey('width')) { 720.0 } else { $null }
                audioFocusSessionId = if ($spec.ContainsKey('focus')) { $spec.focus } else { $null }
                audible = if ($spec.ContainsKey('audible')) { [bool]$spec.audible } else { $null }
                serviceCount = if ($spec.ContainsKey('service')) { [long]$spec.service } else { $null }
                skippedFullCount = if ($spec.ContainsKey('skipped')) { [long]$spec.skipped } else { $null }
                videoPipelineId = 'video-shared-1'
                audioPipelineId = 'audio-shared-1'
                videoPipelineEpoch = 1
                audioPipelineEpoch = 1
                videoBranchCount = 3
                activeVideoBranchCount = [int]$spec.presented
                audioBranchCount = 3
                activeAudioBranchCount = [int]$spec.presented
                wholePipelineEosEmitted = $false
                sourceToPresentUs = 20000
                inRecoveryWindow = $false
                gstreamerVersion = 'GStreamer synthetic-w2-fixture'
                pipelineGpuAdapter = 'Synthetic D3D11 Media GPU'
                pipelineGpuAdapterLuid = 4242
                gpuMemoryBudgetBytes = 4294967296
                videoMemoryDomain = 'D3D11Memory'
                compositorFactory = 'd3d11compositor'
            })
        }
    } elseif ($Scenario -eq 'Capacity1Concurrent') {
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
        $previousPresentationCapacity = [Environment]::GetEnvironmentVariable('NEARCAST_HID_PRESENTATION_CAPACITY', 'Process')
        try {
            [Environment]::SetEnvironmentVariable('NEARCAST_PRESENTATION_EVIDENCE_EVENTS', $eventsPath, 'Process')
            if ($Scenario -in @('W1', 'W2', 'W4', 'W9', 'W16', 'Churn')) {
                [Environment]::SetEnvironmentVariable('NEARCAST_HID_PRESENTATION_PROFILE', 'unified', 'Process')
            }
            if ($Scenario -eq 'W2') {
                [Environment]::SetEnvironmentVariable('NEARCAST_HID_PRESENTATION_CAPACITY', '2', 'Process')
            }
            if ($Scenario -in @('W4', 'W9', 'W16', 'Churn')) {
                $runtimeCapacity = if ($Scenario -eq 'Churn') { $TargetCapacity } else { $viewCapacity }
                [Environment]::SetEnvironmentVariable('NEARCAST_HID_PRESENTATION_CAPACITY', [string]$runtimeCapacity, 'Process')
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
            [Environment]::SetEnvironmentVariable('NEARCAST_HID_PRESENTATION_CAPACITY', $previousPresentationCapacity, 'Process')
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
$checks = [System.Collections.Generic.List[object]]::new()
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
} elseif ($Scenario -eq 'W2') {
    $presentedCounts = @($canonicalEvents | Where-Object {
        $null -ne $_.PSObject.Properties['presentedSessionCount']
    } | ForEach-Object { [int]$_.presentedSessionCount })
    $inputCounts = @($canonicalEvents | Where-Object {
        $null -ne $_.PSObject.Properties['inputSessionCount']
    } | ForEach-Object { [int]$_.inputSessionCount })
    $metrics['w2'] = [ordered]@{
        configuredPresentationCapacity = 2
        maximumInputSessions = if ($inputCounts.Count -gt 0) { ($inputCounts | Measure-Object -Maximum).Maximum } else { 0 }
        maximumPresentedSessions = if ($presentedCounts.Count -gt 0) { ($presentedCounts | Measure-Object -Maximum).Maximum } else { 0 }
        committedSlotCount = @($canonicalEvents | Where-Object { $_.type -eq 'SlotBindingCommit' }).Count
        geometryEventCount = @($canonicalEvents | Where-Object { $_.type -eq 'SlotGeometryApplied' }).Count
        videoPipelineCount = @($canonicalEvents | ForEach-Object { Get-EventPropertyValue -Event $_ -Name 'videoPipelineId' } | Where-Object { $_ } | Sort-Object -Unique).Count
        audioPipelineCount = @($canonicalEvents | ForEach-Object { Get-EventPropertyValue -Event $_ -Name 'audioPipelineId' } | Where-Object { $_ } | Sort-Object -Unique).Count
        maximumActiveVideoBranches = ($canonicalEvents | ForEach-Object { Get-EventPropertyValue -Event $_ -Name 'activeVideoBranchCount' } | Where-Object { $null -ne $_ } | Measure-Object -Maximum).Maximum
        maximumActiveAudioBranches = ($canonicalEvents | ForEach-Object { Get-EventPropertyValue -Event $_ -Name 'activeAudioBranchCount' } | Where-Object { $null -ne $_ } | Measure-Object -Maximum).Maximum
        wouldBlockObservationCount = @($canonicalEvents | Where-Object { $_.type -eq 'BranchWouldBlock' }).Count
        serviceObservationCount = @($canonicalEvents | Where-Object { $_.type -eq 'BranchService' }).Count
    }
} elseif ($Scenario -in @('W4', 'W9', 'W16')) {
    $inputCounts = @($canonicalEvents | ForEach-Object { Get-EventPropertyValue $_ 'inputSessionCount' } | Where-Object { $null -ne $_ })
    $presentedCounts = @($canonicalEvents | ForEach-Object { Get-EventPropertyValue $_ 'presentedSessionCount' } | Where-Object { $null -ne $_ })
    $videoBranches = @($canonicalEvents | ForEach-Object { Get-EventPropertyValue $_ 'activeVideoBranchCount' } | Where-Object { $null -ne $_ })
    $audioBranches = @($canonicalEvents | ForEach-Object { Get-EventPropertyValue $_ 'activeAudioBranchCount' } | Where-Object { $null -ne $_ })
    $serviceGaps = @($canonicalEvents | Where-Object { $_.type -eq 'BranchService' } |
        ForEach-Object { Get-EventPropertyValue $_ 'maximumEligibleServiceGap' } | Where-Object { $null -ne $_ })
    $capacityObservations = @($canonicalEvents | ForEach-Object {
        Get-EventPropertyValue $_ 'configuredPresentationCapacity'
    } | Where-Object { $null -ne $_ })
    $metrics[$viewPrefix] = [ordered]@{
        configuredPresentationCapacity = if ($capacityObservations.Count) {
            ($capacityObservations | Measure-Object -Maximum).Maximum
        } else { $null }
        maximumInputSessions = if ($inputCounts.Count) { ($inputCounts | Measure-Object -Maximum).Maximum } else { 0 }
        maximumPresentedSessions = if ($presentedCounts.Count) { ($presentedCounts | Measure-Object -Maximum).Maximum } else { 0 }
        videoPipelineCount = @($canonicalEvents | ForEach-Object { Get-EventPropertyValue $_ 'videoPipelineId' } | Where-Object { $_ } | Sort-Object -Unique).Count
        audioPipelineCount = @($canonicalEvents | ForEach-Object { Get-EventPropertyValue $_ 'audioPipelineId' } | Where-Object { $_ } | Sort-Object -Unique).Count
        maximumActiveVideoBranches = if ($videoBranches.Count) { ($videoBranches | Measure-Object -Maximum).Maximum } else { 0 }
        maximumActiveAudioBranches = if ($audioBranches.Count) { ($audioBranches | Measure-Object -Maximum).Maximum } else { 0 }
        maximumEligibleServiceGap = if ($serviceGaps.Count) { ($serviceGaps | Measure-Object -Maximum).Maximum } else { $null }
        serviceObservationCount = @($canonicalEvents | Where-Object { $_.type -eq 'BranchService' }).Count
        wouldBlockObservationCount = @($canonicalEvents | Where-Object { $_.type -eq 'BranchWouldBlock' }).Count
    }
} elseif ($Scenario -eq 'Churn') {
    $baseline = @($canonicalEvents | Where-Object { $_.type -eq 'ChurnBaseline' } | Select-Object -First 1)
    $final = @($canonicalEvents | Where-Object { $_.type -eq 'ChurnFinal' } | Select-Object -Last 1)
    $processGrowth = $null
    $gpuGrowth = $null
    $dxgiRatio = $null
    $headroom = $null
    if ($baseline.Count -eq 1 -and $final.Count -eq 1) {
        $initialProcess = Get-EventPropertyValue $baseline[0] 'processFootprintBytes'
        $finalProcess = Get-EventPropertyValue $final[0] 'processFootprintBytes'
        $initialGpu = Get-EventPropertyValue $baseline[0] 'gpuFootprintBytes'
        $finalGpu = Get-EventPropertyValue $final[0] 'gpuFootprintBytes'
        $currentUsage = Get-EventPropertyValue $final[0] 'gpuCurrentUsageBytes'
        $budget = Get-EventPropertyValue $final[0] 'gpuMemoryBudgetBytes'
        $headroom = Get-EventPropertyValue $final[0] 'bottleneckHeadroomPercent'
        if ($null -ne $initialProcess -and [double]$initialProcess -gt 0 -and $null -ne $finalProcess) {
            $processGrowth = ([double]$finalProcess - [double]$initialProcess) / [double]$initialProcess
        }
        if ($null -ne $initialGpu -and [double]$initialGpu -gt 0 -and $null -ne $finalGpu) {
            $gpuGrowth = ([double]$finalGpu - [double]$initialGpu) / [double]$initialGpu
        }
        if ($null -ne $currentUsage -and $null -ne $budget -and [double]$budget -gt 0) {
            $dxgiRatio = [double]$currentUsage / [double]$budget
        }
    }
    $metrics['churn'] = [ordered]@{
        completedTransactions = @($canonicalEvents | Where-Object {
            $_.type -eq 'ChurnTransactionCompleted' -and
            $null -ne (Get-EventPropertyValue $_ 'transactionId') -and
            -not [string]::IsNullOrWhiteSpace([string](Get-EventPropertyValue $_ 'attachedSessionId')) -and
            -not [string]::IsNullOrWhiteSpace([string](Get-EventPropertyValue $_ 'detachedSessionId'))
        }).Count
        processFootprintGrowthRatio = $processGrowth
        gpuFootprintGrowthRatio = $gpuGrowth
        dxgiBudgetUsageRatio = $dxgiRatio
        bottleneckHeadroomPercent = $headroom
    }
}
if ($Scenario -in @('W4', 'W9', 'W16')) {
    $view = $metrics[$viewPrefix]
    $checks.Add([pscustomobject]@{
        id = if ($Scenario -eq 'W16') { 'w16-sixteen-presented-one-shared-pair' } elseif ($Scenario -eq 'W9') { 'w9-nine-presented-one-shared-pair' } else { 'w4-four-presented-one-shared-pair' }
        required = $true
        result = if ($canonicalEvents.Count -eq 0) { 'BLOCKED_ENVIRONMENT' } elseif (
            $view.configuredPresentationCapacity -eq $viewCapacity -and
            $view.maximumInputSessions -ge ($viewCapacity + 1) -and
            $view.maximumPresentedSessions -eq $viewCapacity -and
            $view.videoPipelineCount -eq 1 -and $view.audioPipelineCount -eq 1 -and
            $view.maximumActiveVideoBranches -eq $viewCapacity -and
            $view.maximumActiveAudioBranches -eq $viewCapacity) {
            'PASS'
        } else { 'FAIL' }
        detail = "inputs=$($view.maximumInputSessions) presented=$($view.maximumPresentedSessions) pipelines=$($view.videoPipelineCount)/$($view.audioPipelineCount) branches=$($view.maximumActiveVideoBranches)/$($view.maximumActiveAudioBranches)"
    })
    $validatedObservations = @($canonicalEvents | ForEach-Object {
        Get-EventPropertyValue $_ 'validatedVideoPresentationCapacity'
    } | Where-Object { $null -ne $_ })
    $checks.Add([pscustomobject]@{
        id = "$viewPrefix-configured-versus-published-capacity"; required = $true
        result = if ($validatedObservations.Count -eq 0) { 'BLOCKED_ENVIRONMENT' } elseif (
            @($validatedObservations | Where-Object { [int]$_ -gt 1 -or [int]$_ -lt 1 }).Count -eq 0 -and
            [int]$view.configuredPresentationCapacity -eq $viewCapacity) { 'PASS' } else { 'FAIL' }
        detail = "configured $Scenario does not raise shipped validated capacity above one"
    })
    $initialLayout = @($canonicalEvents | Where-Object { $_.type -eq 'SlotGeometryApplied' -and
        (Get-EventPropertyValue $_ 'layoutRevision') -eq $viewCapacity })
    $replacementLayout = @($canonicalEvents | Where-Object { $_.type -eq 'SlotGeometryApplied' -and
        (Get-EventPropertyValue $_ 'layoutRevision') -eq ($viewCapacity + 1) })
    $layoutValid = $initialLayout.Count -eq $viewCapacity -and
        $replacementLayout.Count -eq $viewCapacity
    for ($index = 0; $index -lt $viewCapacity; ++$index) {
        $entry = @($initialLayout | Where-Object { (Get-EventPropertyValue $_ 'slotId') -eq $index })
        if ($entry.Count -ne 1 -or
            $entry[0].geometryX -ne (($index % $gridColumns) * $gridCellWidth) -or
            $entry[0].geometryY -ne ([Math]::Floor($index / $gridColumns) * $gridCellHeight) -or
            $entry[0].geometryWidth -ne $gridCellWidth -or
            $entry[0].geometryHeight -ne $gridCellHeight) {
            $layoutValid = $false
        }
        $after = @($replacementLayout | Where-Object { (Get-EventPropertyValue $_ 'slotId') -eq $index })
        if ($after.Count -ne 1 -or $entry.Count -ne 1) { $layoutValid = $false; continue }
        if ($index -eq 0) {
            if ($after[0].sessionId -ne "session-$viewCapacity" -or
                $after[0].slotBindingGeneration -ne ($entry[0].slotBindingGeneration + 1)) {
                $layoutValid = $false
            }
        } elseif ($after[0].sessionId -ne $entry[0].sessionId -or
                  $after[0].slotBindingGeneration -ne $entry[0].slotBindingGeneration -or
                  $after[0].geometryX -ne $entry[0].geometryX -or
                  $after[0].geometryY -ne $entry[0].geometryY) {
            $layoutValid = $false
        }
    }
    $checks.Add([pscustomobject]@{
        id = if ($Scenario -eq 'W16') { 'w16-4x4-stable-victim-slot' } elseif ($Scenario -eq 'W9') { 'w9-3x3-stable-victim-slot' } else { 'w4-2x2-stable-victim-slot' }
        required = $true
        result = if ($initialLayout.Count -eq 0) { 'BLOCKED_ENVIRONMENT' } elseif ($layoutValid) { 'PASS' } else { 'FAIL' }
        detail = "$viewCapacity stable grid cells and only FIFO victim slot generation changes"
    })
    $candidate = @($canonicalEvents | Where-Object {
        (Get-EventPropertyValue $_ 'candidateSessionId') -eq "session-$viewCapacity" })
    $candidateKinds = @($candidate | ForEach-Object { $_.type })
    $orderedCutover = @('CandidateMediaReady', 'CutoverArmed', 'SlotBindingCommit',
                        'VictimBranchesRemoved', 'VictimRetentionAction')
    $lastOrder = 0
    foreach ($kind in $orderedCutover) {
        $match = @($candidate | Where-Object { $_.type -eq $kind } | Select-Object -First 1)
        if ($match.Count -ne 1 -or [long]$match[0].eventOrder -le $lastOrder) {
            $lastOrder = -1; break
        }
        $lastOrder = [long]$match[0].eventOrder
    }
    $checks.Add([pscustomobject]@{
        id = "$viewPrefix-media-ready-post-commit-retention"; required = $true
        result = if ($candidate.Count -eq 0) { 'BLOCKED_ENVIRONMENT' } elseif ($lastOrder -gt 0) { 'PASS' } else { 'FAIL' }
        detail = 'MediaReady < arm < commit < detach < retention'
    })
    $audioGroups = @($canonicalEvents | Where-Object { $_.type -eq 'AudioParticipationChanged' } |
        Group-Object { Get-EventPropertyValue $_ 'focusRevision' })
    $singleFocus = $audioGroups.Count -gt 0
    foreach ($group in $audioGroups) {
        $audible = @($group.Group | Where-Object { (Get-EventPropertyValue $_ 'audible') -eq $true })
        if ($audible.Count -gt 1 -or ($audible.Count -eq 1 -and
            $audible[0].sessionId -ne $audible[0].audioFocusSessionId)) { $singleFocus = $false }
    }
    $checks.Add([pscustomobject]@{
        id = "$viewPrefix-single-focus"; required = $true
        result = if ($audioGroups.Count -eq 0) { 'BLOCKED_ENVIRONMENT' } elseif ($singleFocus) { 'PASS' } else { 'FAIL' }
        detail = 'at most one audible session per focus revision'
    })
    $services = @($canonicalEvents | Where-Object { $_.type -eq 'BranchService' })
    $fair = $services.Count -ge (4 * $viewCapacity) -and
        $null -ne $view.maximumEligibleServiceGap -and
        [double]$view.maximumEligibleServiceGap -le ($viewCapacity - 1)
    foreach ($media in @('Video', 'Audio')) {
        $domain = @($services | Where-Object { (Get-EventPropertyValue $_ 'mediaKind') -eq $media })
        if (@($domain | Select-Object -ExpandProperty sessionId -Unique).Count -lt $viewCapacity) { $fair = $false }
        $previousSequence = 0
        foreach ($service in $domain) {
            $sequence = Get-EventPropertyValue $service 'serviceSequence'
            if ($null -eq $sequence -or [long]$sequence -le $previousSequence) { $fair = $false }
            if ($null -ne $sequence) { $previousSequence = [long]$sequence }
        }
    }
    $wouldBlock = @($canonicalEvents | Where-Object { $_.type -eq 'BranchWouldBlock' } | Select-Object -First 1)
    $healthyAfter = @($services | Where-Object { $wouldBlock.Count -eq 1 -and
        $_.eventOrder -gt $wouldBlock[0].eventOrder -and $_.sessionId -ne $wouldBlock[0].sessionId })
    $checks.Add([pscustomobject]@{
        id = "$viewPrefix-bounded-fair-service-isolation"; required = $true
        result = if ($services.Count -eq 0) { 'BLOCKED_ENVIRONMENT' } elseif (
            $fair -and $wouldBlock.Count -eq 1 -and $healthyAfter.Count -gt 0) { 'PASS' } else { 'FAIL' }
        detail = "services=$($services.Count) maximumGap=$($view.maximumEligibleServiceGap) healthyAfterWouldBlock=$($healthyAfter.Count)"
    })
    $branchRecovery = @($canonicalEvents | Where-Object { $_.type -eq 'BranchReattached' -and
        (Get-EventPropertyValue $_ 'recoveryScope') -eq 'SessionVideo' })
    $sharedVideoRecovery = @($canonicalEvents | Where-Object { $_.type -eq 'SharedPipelineRebound' -and
        (Get-EventPropertyValue $_ 'recoveryScope') -eq 'SharedVideo' })
    $sharedAudioRecovery = @($canonicalEvents | Where-Object { $_.type -eq 'AudioFocusRestored' -and
        (Get-EventPropertyValue $_ 'recoveryScope') -eq 'SharedAudio' })
    $recoveryValid = $branchRecovery.Count -gt 0 -and $sharedVideoRecovery.Count -eq 1 -and
        $sharedAudioRecovery.Count -eq 1 -and
        $sharedVideoRecovery[0].branchReattachCount -eq $viewCapacity -and
        $sharedAudioRecovery[0].branchReattachCount -eq $viewCapacity -and
        $sharedVideoRecovery[0].presentationClockEpoch -eq $sharedAudioRecovery[0].presentationClockEpoch -and
        $sharedVideoRecovery[0].audioPipelineEpoch -eq 1 -and
        $sharedAudioRecovery[0].videoPipelineEpoch -eq 2
    $checks.Add([pscustomobject]@{
        id = if ($Scenario -eq 'W16') { 'w16-scoped-recovery-sixteen-reattachments' } elseif ($Scenario -eq 'W9') { 'w9-scoped-recovery-nine-reattachments' } else { 'w4-scoped-recovery-four-reattachments' }
        required = $true
        result = if ($branchRecovery.Count -eq 0 -and $sharedVideoRecovery.Count -eq 0) {
            'BLOCKED_ENVIRONMENT'
        } elseif ($recoveryValid) { 'PASS' } else { 'FAIL' }
        detail = "branch, video, audio recovery scopes and $viewCapacity-branch reattachment"
    })
    $pathEvents = @($canonicalEvents | Where-Object {
        (Get-EventPropertyValue $_ 'compositorFactory') -eq 'd3d11compositor' -and
        (Get-EventPropertyValue $_ 'videoMemoryDomain') -eq 'D3D11Memory'
    })
    $checks.Add([pscustomobject]@{
        id = "$viewPrefix-d3d11-resource-identity"; required = $true
        result = if ($canonicalEvents.Count -eq 0 -or $null -eq $adapterLuid -or $null -eq $dxgiBudgetBytes) {
            'BLOCKED_ENVIRONMENT'
        } elseif ($pathEvents.Count -eq $canonicalEvents.Count) { 'PASS' } else { 'FAIL' }
        detail = "qualifiedPathEvents=$($pathEvents.Count) totalEvents=$($canonicalEvents.Count)"
    })
    if ($Scenario -in @('W9', 'W16')) {
        $controlService = @()
        if ($sharedAudioRecovery.Count -gt 0) {
            $controlService = @($services | Where-Object {
                (Get-EventPropertyValue $_ 'controlUnderLoad') -eq $true -and
                $_.eventOrder -gt $sharedAudioRecovery[0].eventOrder -and
                $_.sessionId -ne "session-$viewCapacity"
            })
        }
        $checks.Add([pscustomobject]@{
            id = "$viewPrefix-control-under-load-progress"; required = $true
            result = if ($services.Count -eq 0 -or $sharedAudioRecovery.Count -eq 0) {
                'BLOCKED_ENVIRONMENT'
            } elseif ($controlService.Count -gt 0) { 'PASS' } else { 'FAIL' }
            detail = "unrelatedServiceAfterRecovery=$($controlService.Count)"
        })
    }
} elseif ($Scenario -eq 'Churn') {
    $churn = $metrics.churn
    $churnCapacities = @($canonicalEvents | ForEach-Object {
        Get-EventPropertyValue $_ 'configuredPresentationCapacity'
    } | Where-Object { $null -ne $_ })
    $churnInputs = @($canonicalEvents | ForEach-Object {
        Get-EventPropertyValue $_ 'inputSessionCount'
    } | Where-Object { $null -ne $_ })
    $churnPresented = @($canonicalEvents | ForEach-Object {
        Get-EventPropertyValue $_ 'presentedSessionCount'
    } | Where-Object { $null -ne $_ })
    if ($TargetCapacity -in @(9, 16)) {
        $checks.Add([pscustomobject]@{
            id = "churn$TargetCapacity-capacity-identity"; required = $true
            result = if ($canonicalEvents.Count -eq 0) { 'BLOCKED_ENVIRONMENT' } elseif (
                $churnCapacities.Count -eq $canonicalEvents.Count -and
                @($churnCapacities | Where-Object { [int]$_ -ne $TargetCapacity }).Count -eq 0 -and
                $churnInputs.Count -gt 0 -and
                ($churnInputs | Measure-Object -Maximum).Maximum -ge ($TargetCapacity + 1) -and
                $churnPresented.Count -gt 0 -and
                ($churnPresented | Measure-Object -Maximum).Maximum -eq $TargetCapacity) {
                'PASS'
            } else { 'FAIL' }
            detail = "targetCapacity=$TargetCapacity observedCapacity=$((($churnCapacities | Measure-Object -Maximum).Maximum))"
        })
        $churnValidated = @($canonicalEvents | ForEach-Object {
            Get-EventPropertyValue $_ 'validatedVideoPresentationCapacity'
        } | Where-Object { $null -ne $_ })
        $checks.Add([pscustomobject]@{
            id = "churn$TargetCapacity-published-capacity-boundary"; required = $true
            result = if ($churnValidated.Count -eq 0) { 'BLOCKED_ENVIRONMENT' } elseif (
                $churnValidated.Count -eq $canonicalEvents.Count -and
                @($churnValidated | Where-Object { [int]$_ -ne 1 }).Count -eq 0) {
                'PASS'
            } else { 'FAIL' }
            detail = "configured capacity $TargetCapacity must not publish validated capacity $TargetCapacity"
        })
        $checks.Add([pscustomobject]@{
            id = "churn$TargetCapacity-runtime-resource-identity"; required = $true
            result = if ([string]::IsNullOrWhiteSpace([string]$runtimeFingerprint.gstreamerVersion) -or
                [string]::IsNullOrWhiteSpace([string]$runtimeFingerprint.pipelineGpuAdapter) -or
                $null -eq $adapterLuid -or $null -eq $dxgiBudgetBytes) {
                'BLOCKED_ENVIRONMENT'
            } else { 'PASS' }
            detail = 'GStreamer, media GPU, adapter LUID and DXGI budget must come from runtime evidence'
        })
    }
    foreach ($item in @(
        @('churn-at-least-100-transactions', $churn.completedTransactions, 100, 'minimum'),
        @('churn-process-footprint-growth', $churn.processFootprintGrowthRatio, 0.05, 'maximum'),
        @('churn-gpu-footprint-growth', $churn.gpuFootprintGrowthRatio, 0.05, 'maximum'),
        @('churn-dxgi-budget-ratio', $churn.dxgiBudgetUsageRatio, 0.80, 'maximum'),
        @('churn-bottleneck-headroom-percent', $churn.bottleneckHeadroomPercent, 20.0, 'minimum')
    )) {
        $value = $item[1]
        $checks.Add([pscustomobject]@{
            id = $item[0]; required = $true
            result = if ($parsedEvents.Count -eq 0 -or $null -eq $value) { 'BLOCKED_ENVIRONMENT' } elseif (
                ($item[3] -eq 'minimum' -and [double]$value -ge [double]$item[2]) -or
                ($item[3] -eq 'maximum' -and [double]$value -le [double]$item[2])) { 'PASS' } else { 'FAIL' }
            detail = "observed=$value threshold=$($item[2]) rule=$($item[3])"
        })
    }
} elseif ($Scenario -eq 'Recovery') {
    $metrics['recovery'] = [ordered]@{
        authorizedCount = @($canonicalEvents | Where-Object { $_.type -eq 'RecoveryAuthorized' }).Count
        completedCount = @($canonicalEvents | Where-Object { $_.type -eq 'RecoveryCompleted' }).Count
        staleEventDropCount = @($canonicalEvents | Where-Object { $_.type -eq 'StaleEventDropped' }).Count
        maximumAttempt = ($canonicalEvents | ForEach-Object { Get-EventPropertyValue -Event $_ -Name 'recoveryAttempt' } | Where-Object { $null -ne $_ } | Measure-Object -Maximum).Maximum
        maximumBranchGeneration = ($canonicalEvents | ForEach-Object { Get-EventPropertyValue -Event $_ -Name 'branchGeneration' } | Where-Object { $null -ne $_ } | Measure-Object -Maximum).Maximum
        maximumVideoPipelineEpoch = ($canonicalEvents | ForEach-Object { Get-EventPropertyValue -Event $_ -Name 'videoPipelineEpoch' } | Where-Object { $null -ne $_ } | Measure-Object -Maximum).Maximum
        maximumAudioPipelineEpoch = ($canonicalEvents | ForEach-Object { Get-EventPropertyValue -Event $_ -Name 'audioPipelineEpoch' } | Where-Object { $null -ne $_ } | Measure-Object -Maximum).Maximum
        maximumPresentationClockEpoch = ($canonicalEvents | ForEach-Object { Get-EventPropertyValue -Event $_ -Name 'presentationClockEpoch' } | Where-Object { $null -ne $_ } | Measure-Object -Maximum).Maximum
    }
}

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
} elseif ($Scenario -eq 'W2') {
    $eventTypes = @($canonicalEvents | ForEach-Object { [string]$_.type })
    $requiredTypes = @('SlotBindingCommit', 'SlotGeometryApplied', 'AudioParticipationChanged', 'BranchService', 'BranchWouldBlock', 'CandidateMediaReady', 'CutoverArmed', 'VictimBranchesRemoved', 'VictimRetentionAction')
    $missingTypes = @($requiredTypes | Where-Object { $eventTypes -notcontains $_ })
    $checks.Add([pscustomobject]@{
        id = 'w2-structured-evidence-surface'
        required = $true
        result = if ($missingTypes.Count -eq 0) { 'PASS' } else { 'FAIL' }
        detail = if ($missingTypes.Count -eq 0) { 'slot/layout/audio/isolation/cutover observations present' } else { 'missing=' + ($missingTypes -join ',') }
    })
    $checks.Add([pscustomobject]@{
        id = 'two-presented-one-shared-pipeline-pair'
        required = $true
        result = if ([int]$metrics.w2.maximumPresentedSessions -eq 2 -and
            [int]$metrics.w2.videoPipelineCount -eq 1 -and
            [int]$metrics.w2.audioPipelineCount -eq 1 -and
            [int]$metrics.w2.maximumActiveVideoBranches -eq 2 -and
            [int]$metrics.w2.maximumActiveAudioBranches -eq 2) { 'PASS' } else { 'FAIL' }
        detail = "maximumPresentedSessions=$($metrics.w2.maximumPresentedSessions) videoPipelines=$($metrics.w2.videoPipelineCount) audioPipelines=$($metrics.w2.audioPipelineCount) activeVideoBranches=$($metrics.w2.maximumActiveVideoBranches) activeAudioBranches=$($metrics.w2.maximumActiveAudioBranches)"
    })
    $layoutTwo = @($canonicalEvents | Where-Object { $_.type -eq 'SlotGeometryApplied' -and (Get-EventPropertyValue -Event $_ -Name 'layoutRevision') -eq 2 })
    $layoutThree = @($canonicalEvents | Where-Object { $_.type -eq 'SlotGeometryApplied' -and (Get-EventPropertyValue -Event $_ -Name 'layoutRevision') -eq 3 })
    $bBefore = @($layoutTwo | Where-Object { $_.sessionId -eq 'session-b' -and (Get-EventPropertyValue -Event $_ -Name 'slotId') -eq 1 })
    $bAfter = @($layoutThree | Where-Object { $_.sessionId -eq 'session-b' -and (Get-EventPropertyValue -Event $_ -Name 'slotId') -eq 1 })
    $cAfter = @($layoutThree | Where-Object { $_.sessionId -eq 'session-c' -and (Get-EventPropertyValue -Event $_ -Name 'slotId') -eq 0 })
    $stableReplacement = $bBefore.Count -eq 1 -and $bAfter.Count -eq 1 -and $cAfter.Count -eq 1 -and
        (Get-EventPropertyValue -Event $bBefore[0] -Name 'slotBindingGeneration') -eq (Get-EventPropertyValue -Event $bAfter[0] -Name 'slotBindingGeneration') -and
        (Get-EventPropertyValue -Event $bBefore[0] -Name 'geometryX') -eq (Get-EventPropertyValue -Event $bAfter[0] -Name 'geometryX') -and
        (Get-EventPropertyValue -Event $bBefore[0] -Name 'geometryWidth') -eq (Get-EventPropertyValue -Event $bAfter[0] -Name 'geometryWidth') -and
        (Get-EventPropertyValue -Event $cAfter[0] -Name 'slotBindingGeneration') -eq 2
    $checks.Add([pscustomobject]@{
        id = 'stable-layout-exact-victim-slot-reuse'
        required = $true
        result = if ($stableReplacement) { 'PASS' } else { 'FAIL' }
        detail = if ($stableReplacement) { 'C reused slot 0 while B retained slot 1 geometry/binding' } else { 'replacement geometry or binding was not reconstructable' }
    })
    $audioGroups = @($canonicalEvents | Where-Object { $_.type -eq 'AudioParticipationChanged' } | Group-Object { Get-EventPropertyValue -Event $_ -Name 'audioFocusSessionId' })
    $singleFocus = $audioGroups.Count -ge 1
    foreach ($group in $audioGroups) {
        $audible = @($group.Group | Where-Object { (Get-EventPropertyValue -Event $_ -Name 'audible') -eq $true })
        if ($audible.Count -gt 1 -or ($audible.Count -eq 1 -and $audible[0].sessionId -ne $group.Name)) {
            $singleFocus = $false
        }
    }
    $checks.Add([pscustomobject]@{
        id = 'single-focus-audio-only'
        required = $true
        result = if ($singleFocus) { 'PASS' } else { 'FAIL' }
        detail = if ($singleFocus) { 'every focus revision has at most one matching audible session' } else { 'audio participation violates SingleFocus' }
    })
    $wouldBlock = @($canonicalEvents | Where-Object { $_.type -eq 'BranchWouldBlock' } | Select-Object -First 1)
    $healthyAfter = @(if ($wouldBlock.Count -eq 1) {
        $wouldBlockOrder = Get-EventPropertyValue -Event $wouldBlock[0] -Name 'eventOrder'
        $canonicalEvents | Where-Object {
            $_.type -eq 'BranchService' -and $_.sessionId -eq 'session-a' -and
                $null -ne $wouldBlockOrder -and
                (Get-EventPropertyValue -Event $_ -Name 'eventOrder') -gt $wouldBlockOrder
        }
    })
    $pipelineEpochs = @($canonicalEvents | ForEach-Object { Get-EventPropertyValue -Event $_ -Name 'videoPipelineEpoch' } | Where-Object { $null -ne $_ } | ForEach-Object { [long]$_ } | Sort-Object -Unique)
    $wholeEos = @($canonicalEvents | Where-Object { (Get-EventPropertyValue -Event $_ -Name 'wholePipelineEosEmitted') -eq $true })
    $checks.Add([pscustomobject]@{
        id = 'branch-isolation-bounded-fair-service'
        required = $true
        result = if ($wouldBlock.Count -eq 1 -and $healthyAfter.Count -ge 1 -and $pipelineEpochs.Count -eq 1 -and $wholeEos.Count -eq 0) { 'PASS' } else { 'FAIL' }
        detail = "wouldBlock=$($wouldBlock.Count) healthyServiceAfter=$($healthyAfter.Count) videoPipelineEpochs=$($pipelineEpochs.Count) wholePipelineEos=$($wholeEos.Count)"
    })
    $pathEvents = @($canonicalEvents | Where-Object {
        (Get-EventPropertyValue -Event $_ -Name 'compositorFactory') -eq 'd3d11compositor' -and
            (Get-EventPropertyValue -Event $_ -Name 'videoMemoryDomain') -eq 'D3D11Memory'
    })
    $checks.Add([pscustomobject]@{
        id = 'w2-d3d11-path-identity'
        required = $true
        result = if ($pathEvents.Count -eq $canonicalEvents.Count -and $null -ne $adapterLuid -and $null -ne $dxgiBudgetBytes) { 'PASS' } else { 'FAIL' }
        detail = "qualifiedPathEvents=$($pathEvents.Count) totalEvents=$($canonicalEvents.Count)"
    })
} elseif ($Scenario -eq 'Recovery') {
    $eventTypes = @($canonicalEvents | ForEach-Object { [string]$_.type })
    $requiredTypes = @('RecoveryAuthorized', 'RecoveryStarted', 'BranchQuarantined',
        'BranchReattached', 'SharedPipelineRebound', 'AudioFocusRestored',
        'ClockEpochAdvanced', 'StaleEventDropped', 'RecoveryCompleted')
    $missingTypes = @($requiredTypes | Where-Object { $eventTypes -notcontains $_ })
    $checks.Add([pscustomobject]@{
        id = 'recovery-structured-evidence-surface'
        required = $true
        result = if ($missingTypes.Count -eq 0) { 'PASS' } else { 'FAIL' }
        detail = if ($missingTypes.Count -eq 0) { 'scoped recovery lifecycle is reconstructable' } else { 'missing=' + ($missingTypes -join ',') }
    })
    $branchEvents = @($canonicalEvents | Where-Object { (Get-EventPropertyValue -Event $_ -Name 'recoveryScope') -eq 'SessionVideo' })
    $branchEpochs = @($branchEvents | ForEach-Object { Get-EventPropertyValue -Event $_ -Name 'videoPipelineEpoch' } | Sort-Object -Unique)
    $branchGenerations = @($branchEvents | ForEach-Object { Get-EventPropertyValue -Event $_ -Name 'branchGeneration' } | Sort-Object -Unique)
    $checks.Add([pscustomobject]@{
        id = 'branch-recovery-isolation'
        required = $true
        result = if ($branchEpochs.Count -eq 1 -and $branchGenerations.Count -eq 2) { 'PASS' } else { 'FAIL' }
        detail = "videoPipelineEpochs=$($branchEpochs.Count) branchGenerations=$($branchGenerations.Count)"
    })
    $sharedVideo = @($canonicalEvents | Where-Object { $_.type -eq 'SharedPipelineRebound' -and $_.recoveryScope -eq 'SharedVideo' })
    $sharedAudio = @($canonicalEvents | Where-Object { $_.type -eq 'AudioFocusRestored' -and $_.recoveryScope -eq 'SharedAudio' })
    $clock = @($canonicalEvents | Where-Object { $_.type -eq 'ClockEpochAdvanced' })
    $checks.Add([pscustomobject]@{
        id = 'independent-shared-domain-and-clock-epochs'
        required = $true
        result = if ($sharedVideo.Count -eq 1 -and $sharedVideo[0].videoPipelineEpoch -eq 2 -and $sharedVideo[0].audioPipelineEpoch -eq 1 -and
            $sharedAudio.Count -eq 1 -and $sharedAudio[0].videoPipelineEpoch -eq 2 -and $sharedAudio[0].audioPipelineEpoch -eq 2 -and
            $clock.Count -eq 1 -and $clock[0].presentationClockEpoch -eq 2) { 'PASS' } else { 'FAIL' }
        detail = 'video/audio shared recovery is independent and only explicit clock replacement advances the common epoch'
    })
    $checks.Add([pscustomobject]@{
        id = 'bounded-fenced-recovery'
        required = $true
        result = if ([int]$metrics.recovery.maximumAttempt -le 3 -and [int]$metrics.recovery.staleEventDropCount -ge 1) { 'PASS' } else { 'FAIL' }
        detail = "maximumAttempt=$($metrics.recovery.maximumAttempt) staleDrops=$($metrics.recovery.staleEventDropCount)"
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
$observedCapacity = @($canonicalEvents | ForEach-Object {
    Get-EventPropertyValue $_ 'configuredPresentationCapacity'
} | Where-Object { $null -ne $_ } | ForEach-Object { [int]$_ })
$observedValidatedCapacity = @($canonicalEvents | ForEach-Object {
    Get-EventPropertyValue $_ 'validatedVideoPresentationCapacity'
} | Where-Object { $null -ne $_ } | ForEach-Object { [int]$_ })
$observedInputs = @($canonicalEvents | ForEach-Object {
    Get-EventPropertyValue $_ 'inputSessionCount'
} | Where-Object { $null -ne $_ } | ForEach-Object { [int]$_ })
$observedPresented = @($canonicalEvents | ForEach-Object {
    Get-EventPropertyValue $_ 'presentedSessionCount'
} | Where-Object { $null -ne $_ } | ForEach-Object { [int]$_ })
$configuredCapacity = if ($observedCapacity.Count) { ($observedCapacity | Measure-Object -Maximum).Maximum } elseif ($Scenario -eq 'W2') { 2 } elseif ($Scenario -eq 'Churn') { $TargetCapacity } elseif ($Scenario -in @('W4', 'W9', 'W16')) { $viewCapacity } elseif ($Scenario -eq 'Recovery' -and $observedPresented.Count) { ($observedPresented | Measure-Object -Maximum).Maximum } else { 1 }
$validatedCapacity = if ($observedValidatedCapacity.Count) { ($observedValidatedCapacity | Measure-Object -Maximum).Maximum } else { $null }
if ($Scenario -in @('W4', 'W9', 'W16', 'Churn') -and $null -eq $validatedCapacity) {
    $unavailableReasons['validatedVideoPresentationCapacity'] = 'not-reported-by-runtime-events'
}
$maximumInput = if ($observedInputs.Count) { ($observedInputs | Measure-Object -Maximum).Maximum } elseif ($parsedEvents.Count) { 1 } else { 0 }
$maximumPresented = if ($observedPresented.Count) { ($observedPresented | Measure-Object -Maximum).Maximum } elseif ($parsedEvents.Count) { 1 } else { 0 }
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
    executionProfile = if ($Scenario -eq 'W1') { 'UnifiedPresentation' } elseif ($Scenario -eq 'Capacity1Concurrent') { 'UnifiedPresentationCapacity1Concurrent' } elseif ($Scenario -eq 'W2') { 'UnifiedPresentationCapacity2' } elseif ($Scenario -eq 'W4') { 'UnifiedPresentationCapacity4' } elseif ($Scenario -eq 'W9') { 'UnifiedPresentationCapacity9' } elseif ($Scenario -eq 'W16') { 'UnifiedPresentationCapacity16' } elseif ($Scenario -eq 'Churn' -and $TargetCapacity -in @(9, 16)) { "UnifiedPresentationCapacity${TargetCapacity}Churn" } elseif ($Scenario -eq 'Churn') { 'UnifiedPresentationCapacity4Churn' } elseif ($Scenario -eq 'Recovery') { 'UnifiedPresentationRecovery' } else { 'Legacy-HID-split' }
    configuredPresentationCapacity = $configuredCapacity
    validatedVideoPresentationCapacity = $validatedCapacity
    configuredAudioPolicy = 'SingleFocus'
    inputSessionCount = $maximumInput
    presentedSessionCount = $maximumPresented
    codecResolutionFps = @()
    outputMode = 'single-window'
    videoCompositor = if ($Scenario -in @('W2', 'W4', 'W9', 'W16')) { 'd3d11compositor' } else { $null }
    videoMemoryDomain = if ($Scenario -in @('W2', 'W4', 'W9', 'W16')) { 'D3D11Memory' } else { $null }
    maximumActiveVideoBranches = if ($Scenario -eq 'W2') { [int]$metrics.w2.maximumActiveVideoBranches } elseif ($Scenario -in @('W4', 'W9', 'W16')) { [int]$metrics[$viewPrefix].maximumActiveVideoBranches } else { $null }
    maximumActiveAudioBranches = if ($Scenario -eq 'W2') { [int]$metrics.w2.maximumActiveAudioBranches } elseif ($Scenario -in @('W4', 'W9', 'W16')) { [int]$metrics[$viewPrefix].maximumActiveAudioBranches } else { $null }
    warmupDurationSeconds = $WarmupDurationSeconds
    measurementDurationSeconds = $MeasurementDurationSeconds
    fixtureOrPhysicalDeviceIdentity = if ($synthetic) { $SyntheticFixture } else { 'runtime-capture' }
    unavailableReasons = $unavailableReasons
}

$gate = [ordered]@{
    schema = 'nearcast.presentation.gate/v1'
    version = 1
    gateName = if ($Scenario -eq 'W1') { 'NC-MSP-03-W1-EvidenceSurface' } elseif ($Scenario -eq 'Capacity1Concurrent') { 'NC-MSP-04-Capacity1Concurrent-EvidenceSurface' } elseif ($Scenario -eq 'W2') { 'NC-MSP-05-W2-EvidenceSurface' } elseif ($Scenario -eq 'W4') { 'NC-MSP-07-W4-EvidenceSurface' } elseif ($Scenario -eq 'W9') { 'NC-MSP-08-W9-EvidenceSurface' } elseif ($Scenario -eq 'W16') { 'NC-MSP-09-W16-EvidenceSurface' } elseif ($Scenario -eq 'Churn' -and $TargetCapacity -eq 16) { 'NC-MSP-09-Churn16-EvidenceSurface' } elseif ($Scenario -eq 'Churn' -and $TargetCapacity -eq 9) { 'NC-MSP-08-Churn9-EvidenceSurface' } elseif ($Scenario -eq 'Churn') { 'NC-MSP-07-Churn-EvidenceSurface' } elseif ($Scenario -eq 'Recovery') { 'NC-MSP-06-Recovery-EvidenceSurface' } else { 'NC-MSP-00-W0-CaptureCapability' }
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
