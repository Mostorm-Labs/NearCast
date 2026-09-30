[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

$modulePath = Join-Path $PSScriptRoot 'NearCastPresentationVerification.psm1'
Import-Module $modulePath -Force

$script:assertions = 0

function Assert-Equal {
    param(
        [Parameter(Mandatory = $true)][AllowNull()]$Actual,
        [Parameter(Mandatory = $true)][AllowNull()]$Expected,
        [Parameter(Mandatory = $true)][string]$Because
    )

    $script:assertions++
    if ($Actual -ne $Expected) {
        throw "$Because. Expected '$Expected', got '$Actual'."
    }
}

function Assert-True {
    param(
        [Parameter(Mandatory = $true)][bool]$Condition,
        [Parameter(Mandatory = $true)][string]$Because
    )

    $script:assertions++
    if (-not $Condition) {
        throw $Because
    }
}

# A percentile implementation that changes rank selection or sorts lexically must fail.
$knownVector = 1..100
Assert-Equal (Get-NearCastPercentile -Samples $knownVector -Percentile 0.50) 50 'p50 must use the deterministic nearest-rank value'
Assert-Equal (Get-NearCastPercentile -Samples $knownVector -Percentile 0.95) 95 'p95 must use the deterministic nearest-rank value'
Assert-Equal (Get-NearCastPercentile -Samples $knownVector -Percentile 0.99) 99 'p99 must use the deterministic nearest-rank value'
Assert-Equal (Get-NearCastPercentile -Samples @(42) -Percentile 0.99) 42 'a single sample must remain stable at every percentile'
$emptyPercentileRejected = $false
try { Get-NearCastPercentile -Samples @() -Percentile 0.95 | Out-Null } catch { $emptyPercentileRejected = $true }
Assert-True $emptyPercentileRejected 'an empty percentile sample set must not produce a false numeric result'

# Removing either the generation fence or recovery exclusion must admit events that can create a false PASS.
$events = @(
    [pscustomobject]@{ id = 'healthy'; generation = 7; inRecoveryWindow = $false },
    [pscustomobject]@{ id = 'stale'; generation = 6; inRecoveryWindow = $false },
    [pscustomobject]@{ id = 'recovery'; generation = 7; inRecoveryWindow = $true }
)
$eligible = @(Select-NearCastEligibleEvents -Events $events -Generation 7)
Assert-Equal $eligible.Count 1 'only current-generation healthy events may enter Gate calculations'
Assert-Equal $eligible[0].id 'healthy' 'the current-generation non-recovery event must survive filtering'

# Reusing one pipeline base time for both media domains must fail these literal reconstructions.
$video = [pscustomobject]@{ pipelineBaseTimeUs = 1000000; pipelinePtsUs = 310000 }
$audio = [pscustomobject]@{ pipelineBaseTimeUs = 1050000; pipelinePtsUs = 250000 }
Assert-Equal (Get-NearCastAbsolutePresentationUs -Sample $video) 1310000 'video absolute target must use its own base time'
Assert-Equal (Get-NearCastAbsoluteAvDeltaUs -VideoSample $video -AudioSample $audio) 10000 'A/V delta must compare reconstructed absolute targets'
$capturedTarget = [pscustomobject]@{ absoluteTargetUs = 9876543; pipelineBaseTimeUs = 1; pipelinePtsUs = 2 }
Assert-Equal (Get-NearCastAbsolutePresentationUs -Sample $capturedTarget) 9876543 'captured absolute target must take precedence over reconstruction'

# Sign reversal or comparing only endpoints instead of steady-state medians must fail.
Assert-Equal (Get-NearCastAvDriftUs -EarlyDeltasUs @(1000, 2000, 3000) -LateDeltasUs @(4000, 5000, 6000)) 3000 'drift must be late median minus early median'

# Cutover timing must be measured from commit to the candidate first present and reject impossible ordering.
Assert-Equal (Get-NearCastCutoverIntervalUs -CommitUs 2000000 -FirstPresentUs 2033333) 33333 'cutover interval must preserve microsecond precision'
$negativeCutoverRejected = $false
try { Get-NearCastCutoverIntervalUs -CommitUs 10 -FirstPresentUs 9 | Out-Null } catch { $negativeCutoverRejected = $true }
Assert-True $negativeCutoverRejected 'a first-present before commit must not produce a passing interval'

# Threshold equality passes, while one over-budget or under-headroom resource blocks the result.
$resourcePass = Test-NearCastResourceHeadroom -CpuUtilization 0.80 -GpuUtilization 0.75 -DxgiUsageBytes 800 -DxgiBudgetBytes 1000
Assert-True $resourcePass.pass 'the frozen 20 percent CPU and 80 percent DXGI boundaries must pass at equality'
$resourceFail = Test-NearCastResourceHeadroom -CpuUtilization 0.81 -GpuUtilization 0.50 -DxgiUsageBytes 801 -DxgiBudgetBytes 1000
Assert-True (-not $resourceFail.pass) 'insufficient CPU headroom and excess DXGI usage must fail'
Assert-Equal @($resourceFail.failedChecks).Count 2 'each failed resource boundary must remain independently visible'

# Required failures dominate; an otherwise clean environment blocker must remain explicit instead of becoming PASS.
$gatePass = Get-NearCastGateResult -Checks @(
    [pscustomobject]@{ id = 'latency'; required = $true; result = 'PASS' },
    [pscustomobject]@{ id = 'note'; required = $false; result = 'FAIL' }
)
Assert-Equal $gatePass.result 'PASS' 'corroborative findings must not fail a qualification Gate'
Assert-Equal @($gatePass.corroborativeFindings).Count 1 'non-blocking findings must be retained'

$gateFail = Get-NearCastGateResult -Checks @(
    [pscustomobject]@{ id = 'latency'; required = $true; result = 'FAIL' },
    [pscustomobject]@{ id = 'environment'; required = $true; result = 'BLOCKED_ENVIRONMENT' }
)
Assert-Equal $gateFail.result 'FAIL' 'an observed required failure must dominate an environment blocker'
Assert-Equal @($gateFail.failedChecks).Count 1 'failed required checks must be enumerated'

$gateBlocked = Get-NearCastGateResult -Checks @(
    [pscustomobject]@{ id = 'source'; required = $true; result = 'BLOCKED_ENVIRONMENT' }
)
Assert-Equal $gateBlocked.result 'BLOCKED_ENVIRONMENT' 'missing physical/runtime input must never become PASS'

# The canonical entry point must materialize a complete, explicitly non-promotional synthetic bundle.
$harnessPath = Join-Path $PSScriptRoot 'Invoke-NearCastPresentationVerification.ps1'
$testRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("nearcast-presentation-verification-test-" + [guid]::NewGuid().ToString('N'))
try {
    & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
        -Scenario W0 `
        -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
        -OutputRoot $testRoot `
        -SyntheticFixture KnownPass
    Assert-Equal $LASTEXITCODE 0 'the known-PASS synthetic harness fixture must succeed'

    $runDirectories = @(Get-ChildItem -Path $testRoot -Directory)
    Assert-Equal $runDirectories.Count 1 'one harness invocation must create exactly one run directory'
    $runDirectory = $runDirectories[0].FullName
    foreach ($requiredArtifact in @('manifest.json', 'metrics.json', 'events.jsonl', 'gate.json', 'nearcast.log')) {
        Assert-True (Test-Path (Join-Path $runDirectory $requiredArtifact) -PathType Leaf) "the bundle must contain $requiredArtifact"
    }

    $manifest = Get-Content -Raw (Join-Path $runDirectory 'manifest.json') | ConvertFrom-Json
    $metrics = Get-Content -Raw (Join-Path $runDirectory 'metrics.json') | ConvertFrom-Json
    $gate = Get-Content -Raw (Join-Path $runDirectory 'gate.json') | ConvertFrom-Json
    $eventLines = @(Get-Content (Join-Path $runDirectory 'events.jsonl') | Where-Object { $_.Trim() })

    Assert-Equal $manifest.schema 'nearcast.presentation.manifest/v1' 'manifest schema identity must be versioned'
    Assert-Equal $manifest.version 1 'manifest must expose its numeric schema version'
    Assert-Equal $manifest.syntheticOrPhysical 'synthetic' 'synthetic evidence must be marked non-physical'
    Assert-True (-not [bool]$manifest.promotional) 'synthetic evidence must never be promotional'
    Assert-Equal $metrics.schema 'nearcast.presentation.metrics/v1' 'metrics schema identity must be versioned'
    Assert-Equal $metrics.version 1 'metrics must expose its numeric schema version'
    Assert-Equal $gate.schema 'nearcast.presentation.gate/v1' 'gate schema identity must be versioned'
    Assert-Equal $gate.version 1 'gate must expose its numeric schema version'
    Assert-Equal $gate.result 'PASS' 'the known-PASS fixture must exercise a machine-derived PASS'
    Assert-True (-not [bool]$gate.promotional) 'a synthetic PASS must remain non-promotional'
    Assert-True ($eventLines.Count -ge 2) 'the synthetic bundle must contain independently parseable event lines'
    Assert-Equal $metrics.sourceToPresentUs.count 4 'synthetic recorder-shaped latency must enter canonical metrics'
    Assert-Equal $manifest.gstreamerVersion 'GStreamer synthetic-recorder-fixture' 'synthetic runtime fingerprint must use the recorder normalization path'
    Assert-Equal $manifest.gpuVendorOrName 'Synthetic Media GPU' 'synthetic runtime GPU identity must use the recorder normalization path'
    Assert-Equal $manifest.adapterLuid 4242 'synthetic runtime adapter LUID must use the recorder normalization path'
    Assert-Equal $manifest.dxgiBudgetBytes 4294967296 'synthetic runtime budget must use the recorder normalization path'
    foreach ($unavailableField in @('displayResolution', 'displayRefreshHz', 'powerMode')) {
        Assert-True ($null -ne $manifest.unavailableReasons.PSObject.Properties[$unavailableField]) "a null $unavailableField fingerprint must carry an explicit reason"
    }
    foreach ($eventLine in $eventLines) {
        $event = $eventLine | ConvertFrom-Json
        Assert-Equal $event.schema 'nearcast.presentation.event/v1' 'each JSONL event must carry the event schema identity'
        Assert-Equal $event.version 1 'each JSONL event must expose its numeric schema version'
    }

    & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
        -Scenario W0 `
        -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
        -OutputRoot (Join-Path $testRoot 'known-fail') `
        -SyntheticFixture KnownFail
    Assert-True ($LASTEXITCODE -ne 0) 'the known-FAIL fixture must return non-zero instead of emitting a false PASS'
    $failedRun = @(Get-ChildItem -Path (Join-Path $testRoot 'known-fail') -Directory)[0]
    $failedGate = Get-Content -Raw (Join-Path $failedRun.FullName 'gate.json') | ConvertFrom-Json
    Assert-True (@($failedGate.failedChecks.id) -contains 'nonnegative-source-to-present') 'the known-FAIL Gate must be derived from structurally invalid latency evidence'

    # Removing recorder-event normalization must turn valid runtime latency into an
    # environment blocker and hide the fingerprint of the media execution path.
    $recorderInputPath = Join-Path $testRoot 'real-recorder-shaped-events.jsonl'
    $recorderEvents = @(
        [ordered]@{
            schema = 'nearcast.presentation.event/v1'
            version = 1
            type = 'legacy-runtime-snapshot'
            monotonicObservationUs = 1000000
            sourceEpoch = 9
            sessionId = 'runtime-session'
            deviceId = 'runtime-device'
            sourceToSubmitMs = 1
            submitToDecodeMs = 2
            decodeToPresentMs = 3
            gstreamerVersion = 'GStreamer 1.26.2 (runtime recorder)'
            pipelineGpuAdapter = 'Runtime Media GPU'
            pipelineGpuAdapterLuid = 123456789
            gpuMemoryBudgetBytes = 8589934592
        },
        [ordered]@{
            schema = 'nearcast.presentation.event/v1'
            version = 1
            type = 'legacy-runtime-snapshot'
            monotonicObservationUs = 1033333
            sourceEpoch = 9
            sessionId = 'runtime-session'
            deviceId = 'runtime-device'
            sourceToSubmitMs = 2.0
            submitToDecodeMs = 3.0
            decodeToPresentMs = 4.0
            gstreamerVersion = 'GStreamer 1.26.2 (runtime recorder)'
            pipelineGpuAdapter = 'Runtime Media GPU'
            pipelineGpuAdapterLuid = 123456789
            gpuMemoryBudgetBytes = 8589934592
        }
    )
    $recorderJsonl = (($recorderEvents | ForEach-Object { $_ | ConvertTo-Json -Compress -Depth 20 }) -join "`n") + "`n"
    [System.IO.File]::WriteAllText($recorderInputPath, $recorderJsonl, [System.Text.UTF8Encoding]::new($false))

    $recorderOutputRoot = Join-Path $testRoot 'recorder-shaped'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
        -Scenario W0 `
        -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
        -OutputRoot $recorderOutputRoot `
        -InputEventsPath $recorderInputPath
    Assert-Equal $LASTEXITCODE 0 'real-recorder-shaped W0 evidence must produce a valid non-promotional result'

    $recorderRun = @(Get-ChildItem -Path $recorderOutputRoot -Directory)[0]
    $recorderManifest = Get-Content -Raw (Join-Path $recorderRun.FullName 'manifest.json') | ConvertFrom-Json
    $recorderMetrics = Get-Content -Raw (Join-Path $recorderRun.FullName 'metrics.json') | ConvertFrom-Json
    $recorderGate = Get-Content -Raw (Join-Path $recorderRun.FullName 'gate.json') | ConvertFrom-Json

    Assert-Equal $recorderMetrics.sourceToPresentUs.count 2 'both recorder-shaped latency samples must enter canonical metrics'
    Assert-Equal $recorderMetrics.sourceToPresentUs.p50 6000 'recorder millisecond segments must normalize to canonical microseconds'
    Assert-Equal $recorderMetrics.sourceToPresentUs.p95 9000 'normalized recorder latency must drive percentile calculation'
    Assert-Equal $recorderGate.result 'PASS' 'producer/consumer schema compatibility must not become BLOCKED_ENVIRONMENT'
    Assert-True (-not [bool]$recorderGate.promotional) 'runtime-input analysis remains non-promotional without physical qualification'
    Assert-Equal $recorderManifest.gstreamerVersion 'GStreamer 1.26.2 (runtime recorder)' 'runtime GStreamer identity must override a host probe'
    Assert-Equal $recorderManifest.gpuVendorOrName 'Runtime Media GPU' 'runtime pipeline GPU must identify the actual media execution path'
    Assert-Equal $recorderManifest.adapterLuid 123456789 'runtime pipeline adapter LUID must enter the canonical manifest'
    Assert-Equal $recorderManifest.dxgiBudgetBytes 8589934592 'runtime DXGI budget must enter the canonical manifest'
    foreach ($availableRuntimeField in @('gstreamerVersion', 'gpuVendorOrName', 'adapterLuid', 'dxgiBudgetBytes')) {
        Assert-True ($null -eq $recorderManifest.unavailableReasons.PSObject.Properties[$availableRuntimeField]) "an available runtime $availableRuntimeField must not carry an unavailable reason"
    }

    $w1OutputRoot = Join-Path $testRoot 'w1-unified'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
        -Scenario W1 `
        -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
        -OutputRoot $w1OutputRoot `
        -SyntheticFixture KnownPass
    Assert-Equal $LASTEXITCODE 0 'the W1 Unified synthetic surface must produce a valid non-promotional result'

    $w1Run = @(Get-ChildItem -Path $w1OutputRoot -Directory)[0]
    $w1Manifest = Get-Content -Raw (Join-Path $w1Run.FullName 'manifest.json') | ConvertFrom-Json
    $w1Metrics = Get-Content -Raw (Join-Path $w1Run.FullName 'metrics.json') | ConvertFrom-Json
    $w1Gate = Get-Content -Raw (Join-Path $w1Run.FullName 'gate.json') | ConvertFrom-Json
    Assert-Equal $w1Manifest.scenario 'W1' 'the canonical manifest must retain the selected W1 scenario'
    Assert-Equal $w1Manifest.executionProfile 'UnifiedPresentation' 'W1 must identify the non-default Unified execution profile'
    Assert-Equal $w1Metrics.scenario 'W1' 'W1 metrics must remain scenario-addressable'
    Assert-Equal $w1Metrics.sourceToPresentUs.count 4 'W1 recorder-shaped samples must use the canonical normalization path'
    Assert-Equal $w1Gate.gateName 'NC-MSP-03-W1-EvidenceSurface' 'W1 output must identify the implementation evidence surface without claiming Q1'
    Assert-True (-not [bool]$w1Gate.promotional) 'a synthetic W1 result must never become a Q1 promotion claim'

    $capacityOutputRoot = Join-Path $testRoot 'capacity-one-concurrent'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
        -Scenario Capacity1Concurrent `
        -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
        -OutputRoot $capacityOutputRoot `
        -SyntheticFixture KnownPass
    Assert-Equal $LASTEXITCODE 0 'Capacity1Concurrent must materialize blocking synthetic implementation evidence'

    $capacityRun = @(Get-ChildItem -Path $capacityOutputRoot -Directory)[0]
    $capacityManifest = Get-Content -Raw (Join-Path $capacityRun.FullName 'manifest.json') | ConvertFrom-Json
    $capacityMetrics = Get-Content -Raw (Join-Path $capacityRun.FullName 'metrics.json') | ConvertFrom-Json
    $capacityGate = Get-Content -Raw (Join-Path $capacityRun.FullName 'gate.json') | ConvertFrom-Json
    $capacityEvents = @(Get-Content (Join-Path $capacityRun.FullName 'events.jsonl') |
        Where-Object { $_.Trim() } | ForEach-Object { $_ | ConvertFrom-Json })
    Assert-Equal $capacityManifest.scenario 'Capacity1Concurrent' 'capacity-one evidence must remain scenario-addressable'
    Assert-Equal $capacityManifest.executionProfile 'UnifiedPresentationCapacity1Concurrent' 'the evidence profile must identify the non-default concurrent Unified surface'
    Assert-Equal $capacityManifest.inputSessionCount 2 'two independent logical HID sessions must be represented'
    Assert-Equal $capacityManifest.presentedSessionCount 1 'presentation capacity must remain exactly one'
    Assert-Equal $capacityMetrics.capacityOne.maximumPresentedSessions 1 'metrics must expose the observed one-slot ceiling'
    Assert-Equal $capacityGate.gateName 'NC-MSP-04-Capacity1Concurrent-EvidenceSurface' 'the Gate identity must remain implementation-only'
    Assert-Equal $capacityGate.result 'PASS' 'the known capacity-one fixture must satisfy deterministic V3/V7 checks'
    Assert-True (-not [bool]$capacityGate.promotional) 'synthetic concurrent evidence must never claim physical Q2'
    $capacityKinds = @($capacityEvents | ForEach-Object { $_.type })
    foreach ($requiredKind in @('CandidateBranchesBuilding', 'CandidateTimingReady', 'CandidateMediaReady', 'CandidateAccepted', 'CutoverArmed', 'SlotBindingCommit', 'CandidateActivated', 'VictimQuiescing', 'VictimBranchesRemoved', 'VictimRetentionAction')) {
        Assert-True ($capacityKinds -contains $requiredKind) "Capacity1Concurrent evidence must include $requiredKind"
    }
    $replacementEvents = @($capacityEvents | Where-Object { $_.candidateSessionId -eq 'session-b' })
    $replacementKinds = @($replacementEvents | ForEach-Object { $_.type })
    Assert-True (($replacementKinds.IndexOf('CandidateBranchesBuilding') -lt $replacementKinds.IndexOf('CandidateTimingReady')) -and
        ($replacementKinds.IndexOf('CandidateTimingReady') -lt $replacementKinds.IndexOf('CandidateMediaReady')) -and
        ($replacementKinds.IndexOf('CandidateMediaReady') -lt $replacementKinds.IndexOf('CandidateAccepted')) -and
        ($replacementKinds.IndexOf('CandidateAccepted') -lt $replacementKinds.IndexOf('CutoverArmed')) -and
        ($replacementKinds.IndexOf('CutoverArmed') -lt $replacementKinds.IndexOf('SlotBindingCommit')) -and
        ($replacementKinds.IndexOf('CandidateAccepted') -lt $replacementKinds.IndexOf('SlotBindingCommit')) -and
        ($replacementKinds.IndexOf('SlotBindingCommit') -lt $replacementKinds.IndexOf('CandidateActivated')) -and
        ($replacementKinds.IndexOf('CandidateActivated') -lt $replacementKinds.IndexOf('VictimQuiescing')) -and
        ($replacementKinds.IndexOf('VictimQuiescing') -lt $replacementKinds.IndexOf('VictimBranchesRemoved')) -and
        ($replacementKinds.IndexOf('SlotBindingCommit') -lt $replacementKinds.IndexOf('VictimBranchesRemoved')) -and
        ($replacementKinds.IndexOf('VictimBranchesRemoved') -lt $replacementKinds.IndexOf('VictimRetentionAction'))) 'replacement ordering must prove MediaReady-only admission and post-commit teardown/retention'

    $w2OutputRoot = Join-Path $testRoot 'w2'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
        -Scenario W2 `
        -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
        -OutputRoot $w2OutputRoot `
        -SyntheticFixture KnownPass
    Assert-Equal $LASTEXITCODE 0 'W2 must materialize blocking non-promotional implementation evidence'
    $w2Run = @(Get-ChildItem -Path $w2OutputRoot -Directory)[0]
    $w2Manifest = Get-Content -Raw (Join-Path $w2Run.FullName 'manifest.json') | ConvertFrom-Json
    $w2Metrics = Get-Content -Raw (Join-Path $w2Run.FullName 'metrics.json') | ConvertFrom-Json
    $w2Gate = Get-Content -Raw (Join-Path $w2Run.FullName 'gate.json') | ConvertFrom-Json
    $w2Events = @(Get-Content (Join-Path $w2Run.FullName 'events.jsonl') |
        Where-Object { $_.Trim() } | ForEach-Object { $_ | ConvertFrom-Json })
    Assert-Equal $w2Manifest.executionProfile 'UnifiedPresentationCapacity2' 'W2 must identify the explicit non-default capacity-two profile'
    Assert-Equal $w2Manifest.configuredPresentationCapacity 2 'W2 capacity must be explicit'
    Assert-Equal $w2Manifest.presentedSessionCount 2 'W2 must observe two simultaneously presented sessions'
    Assert-Equal $w2Manifest.videoCompositor 'd3d11compositor' 'W2 must expose the frozen shared compositor path'
    Assert-Equal $w2Manifest.videoMemoryDomain 'D3D11Memory' 'W2 must not silently label system memory as the qualified path'
    Assert-Equal $w2Manifest.maximumActiveVideoBranches 2 'W2 must observe two active video branches'
    Assert-Equal $w2Manifest.maximumActiveAudioBranches 2 'W2 must observe two ready/active audio branches under SingleFocus'
    Assert-Equal $w2Metrics.w2.videoPipelineCount 1 'W2 must retain one shared video pipeline identity'
    Assert-Equal $w2Metrics.w2.audioPipelineCount 1 'W2 must retain one shared audio pipeline identity'
    Assert-Equal $w2Gate.gateName 'NC-MSP-05-W2-EvidenceSurface' 'W2 must remain an implementation evidence surface'
    Assert-Equal $w2Gate.result 'PASS' 'the deterministic W2 fixture must satisfy the frozen implementation checks'
    Assert-True (-not [bool]$w2Gate.promotional) 'synthetic W2 evidence must not claim Q2/Q3 or product promotion'
    foreach ($requiredKind in @('SlotGeometryApplied', 'AudioParticipationChanged', 'BranchWouldBlock', 'BranchService', 'VictimBranchesRemoved')) {
        Assert-True (@($w2Events.type) -contains $requiredKind) "W2 evidence must include $requiredKind"
    }

    $recoveryOutputRoot = Join-Path $testRoot 'recovery'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
        -Scenario Recovery `
        -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
        -OutputRoot $recoveryOutputRoot `
        -SyntheticFixture KnownPass
    Assert-Equal $LASTEXITCODE 0 'Recovery must materialize blocking non-promotional implementation evidence'
    $recoveryRun = @(Get-ChildItem -Path $recoveryOutputRoot -Directory)[0]
    $recoveryManifest = Get-Content -Raw (Join-Path $recoveryRun.FullName 'manifest.json') | ConvertFrom-Json
    $recoveryMetrics = Get-Content -Raw (Join-Path $recoveryRun.FullName 'metrics.json') | ConvertFrom-Json
    $recoveryGate = Get-Content -Raw (Join-Path $recoveryRun.FullName 'gate.json') | ConvertFrom-Json
    $recoveryEvents = @(Get-Content (Join-Path $recoveryRun.FullName 'events.jsonl') |
        Where-Object { $_.Trim() } | ForEach-Object { $_ | ConvertFrom-Json })
    Assert-Equal $recoveryManifest.executionProfile 'UnifiedPresentationRecovery' 'Recovery must identify the non-default resilience profile'
    Assert-Equal $recoveryManifest.configuredPresentationCapacity 2 'Recovery configured capacity must cover the two presented sessions'
    Assert-Equal $recoveryManifest.inputSessionCount 2 'Recovery input count must match recorder-shaped events'
    Assert-Equal $recoveryManifest.presentedSessionCount 2 'Recovery presented count must match recorder-shaped events'
    Assert-True ($recoveryManifest.inputSessionCount -ge $recoveryManifest.presentedSessionCount -and
        $recoveryManifest.configuredPresentationCapacity -ge $recoveryManifest.presentedSessionCount) `
        'Recovery manifest capacity and session counts must be internally consistent'
    Assert-Equal $recoveryGate.gateName 'NC-MSP-06-Recovery-EvidenceSurface' 'Recovery must remain an implementation evidence surface'
    Assert-Equal $recoveryGate.result 'PASS' 'the deterministic Recovery fixture must satisfy scoped recovery checks'
    Assert-True (-not [bool]$recoveryGate.promotional) 'synthetic Recovery evidence must not claim Q1, Q2, or Q3'
    Assert-Equal $recoveryMetrics.recovery.maximumAttempt 1 'fixture recovery attempts must stay within the bounded budget'
    Assert-True ($recoveryMetrics.recovery.staleEventDropCount -ge 1) 'Recovery evidence must contain a stale callback drop'
    foreach ($requiredKind in @('RecoveryAuthorized', 'BranchQuarantined', 'BranchReattached', 'SharedPipelineRebound', 'AudioFocusRestored', 'ClockEpochAdvanced', 'StaleEventDropped', 'RecoveryCompleted')) {
        Assert-True (@($recoveryEvents.type) -contains $requiredKind) "Recovery evidence must include $requiredKind"
    }
    $recoveryFailRoot = Join-Path $testRoot 'recovery-known-fail'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
        -Scenario Recovery `
        -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
        -OutputRoot $recoveryFailRoot `
        -SyntheticFixture KnownFail
    Assert-Equal $LASTEXITCODE 2 'Recovery must reject a missing common-clock epoch transition'
    $recoveryFailRun = @(Get-ChildItem -Path $recoveryFailRoot -Directory)[0]
    $recoveryFailGate = Get-Content -Raw (Join-Path $recoveryFailRun.FullName 'gate.json') | ConvertFrom-Json
    Assert-Equal $recoveryFailGate.result 'FAIL' 'a malformed Recovery trace must fail the implementation oracle'

    foreach ($scenario in @('W4', 'Churn')) {
        foreach ($fixture in @('KnownPass', 'KnownFail')) {
            $outputRoot = Join-Path $testRoot "$scenario-$fixture"
            & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
                -Scenario $scenario -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
                -OutputRoot $outputRoot -SyntheticFixture $fixture
            Assert-Equal $LASTEXITCODE $(if ($fixture -eq 'KnownPass') { 0 } else { 2 }) `
                "$scenario $fixture must produce the expected non-promotional result"
            $run = @(Get-ChildItem -Path $outputRoot -Directory)[0]
            $manifest = Get-Content -Raw (Join-Path $run.FullName 'manifest.json') | ConvertFrom-Json
            $gate = Get-Content -Raw (Join-Path $run.FullName 'gate.json') | ConvertFrom-Json
            Assert-True (-not [bool]$manifest.promotional -and -not [bool]$gate.promotional) `
                "$scenario must remain non-promotional"
            if ($scenario -eq 'W4' -and $fixture -eq 'KnownPass') {
                Assert-Equal $manifest.configuredPresentationCapacity 4 'W4 configured capacity must be four'
                Assert-Equal $manifest.validatedVideoPresentationCapacity 1 'W4 evidence must not publish validated capacity four'
                Assert-Equal $manifest.inputSessionCount 5 'W4 must observe fifth candidate input'
                Assert-Equal $manifest.presentedSessionCount 4 'W4 must observe four presented sessions'
            }
            if ($scenario -eq 'Churn' -and $fixture -eq 'KnownPass') {
                Assert-Equal $manifest.configuredPresentationCapacity 4 'default Churn must remain capacity four'
                Assert-Equal $manifest.inputSessionCount 5 'default Churn must retain five inputs'
                Assert-Equal $manifest.presentedSessionCount 4 'default Churn must retain four presented sessions'
            }
            if ($fixture -eq 'KnownFail') {
                $failedIds = @($gate.failedChecks | ForEach-Object { $_.id })
                $expectedFailures = if ($scenario -eq 'W4') {
                    @('w4-four-presented-one-shared-pair', 'w4-configured-versus-published-capacity',
                      'w4-2x2-stable-victim-slot',
                      'w4-bounded-fair-service-isolation')
                } else {
                    @('churn-at-least-100-transactions', 'churn-process-footprint-growth',
                      'churn-gpu-footprint-growth', 'churn-dxgi-budget-ratio',
                      'churn-bottleneck-headroom-percent')
                }
                foreach ($id in $expectedFailures) {
                    Assert-True ($failedIds -contains $id) "$scenario KnownFail must detect $id"
                }
            }
        }
    }
    foreach ($scenario in @('W4', 'Churn')) {
        $emptyRoot = Join-Path $testRoot "$scenario-no-input"
        & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
            -Scenario $scenario -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
            -OutputRoot $emptyRoot -NoLaunch
        Assert-Equal $LASTEXITCODE 2 "$scenario without telemetry must not pass"
        $emptyRun = @(Get-ChildItem -Path $emptyRoot -Directory)[0]
        $emptyGate = Get-Content -Raw (Join-Path $emptyRun.FullName 'gate.json') | ConvertFrom-Json
        Assert-Equal $emptyGate.result 'BLOCKED_ENVIRONMENT' "$scenario missing telemetry must block"
    }
    foreach ($case in @('W9', 'Churn9')) {
        $scenario = if ($case -eq 'W9') { 'W9' } else { 'Churn' }
        $targetArgs = if ($case -eq 'Churn9') { @('-TargetCapacity', '9') } else { @() }
        foreach ($fixture in @('KnownPass', 'KnownFail')) {
            $outputRoot = Join-Path $testRoot "$case-$fixture"
            & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
                -Scenario $scenario -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
                -OutputRoot $outputRoot -SyntheticFixture $fixture @targetArgs
            Assert-Equal $LASTEXITCODE $(if ($fixture -eq 'KnownPass') { 0 } else { 2 }) `
                "$case $fixture must produce the expected non-promotional result"
            $run = @(Get-ChildItem -Path $outputRoot -Directory)[0]
            $manifest = Get-Content -Raw (Join-Path $run.FullName 'manifest.json') | ConvertFrom-Json
            $gate = Get-Content -Raw (Join-Path $run.FullName 'gate.json') | ConvertFrom-Json
            Assert-True (-not [bool]$manifest.promotional -and -not [bool]$gate.promotional) `
                "$case must remain non-promotional"
            if ($fixture -eq 'KnownPass') {
                Assert-Equal $manifest.configuredPresentationCapacity 9 "$case configured capacity must be nine"
                Assert-Equal $manifest.inputSessionCount 10 "$case must observe tenth candidate input"
                Assert-Equal $manifest.presentedSessionCount 9 "$case must observe nine presented sessions"
                Assert-Equal $manifest.validatedVideoPresentationCapacity 1 `
                    "$case must not publish validated capacity nine"
            } else {
                $failedIds = @($gate.failedChecks | ForEach-Object { $_.id })
                $expectedFailures = if ($case -eq 'W9') {
                    @('w9-nine-presented-one-shared-pair',
                      'w9-configured-versus-published-capacity',
                      'w9-3x3-stable-victim-slot',
                      'w9-bounded-fair-service-isolation')
                } else {
                    @('churn-at-least-100-transactions', 'churn-process-footprint-growth',
                      'churn-gpu-footprint-growth', 'churn-dxgi-budget-ratio',
                      'churn-bottleneck-headroom-percent',
                      'churn9-published-capacity-boundary')
                }
                foreach ($id in $expectedFailures) {
                    Assert-True ($failedIds -contains $id) "$case KnownFail must detect $id"
                }
            }
        }
        $emptyRoot = Join-Path $testRoot "$case-no-input"
        & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
            -Scenario $scenario -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
            -OutputRoot $emptyRoot -NoLaunch @targetArgs
        Assert-Equal $LASTEXITCODE 2 "$case without telemetry must not pass"
        $emptyRun = @(Get-ChildItem -Path $emptyRoot -Directory)[0]
        $emptyGate = Get-Content -Raw (Join-Path $emptyRun.FullName 'gate.json') | ConvertFrom-Json
        Assert-Equal $emptyGate.result 'BLOCKED_ENVIRONMENT' "$case missing telemetry must block"
    }
    foreach ($case in @('W16', 'Churn16')) {
        $scenario = if ($case -eq 'W16') { 'W16' } else { 'Churn' }
        $targetArgs = if ($case -eq 'Churn16') { @('-TargetCapacity', '16') } else { @() }
        foreach ($fixture in @('KnownPass', 'KnownFail')) {
            $outputRoot = Join-Path $testRoot "$case-$fixture"
            & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
                -Scenario $scenario -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
                -OutputRoot $outputRoot -SyntheticFixture $fixture @targetArgs
            Assert-Equal $LASTEXITCODE $(if ($fixture -eq 'KnownPass') { 0 } else { 2 }) `
                "$case $fixture must produce the expected non-promotional result"
            $run = @(Get-ChildItem -Path $outputRoot -Directory)[0]
            $manifest = Get-Content -Raw (Join-Path $run.FullName 'manifest.json') | ConvertFrom-Json
            $gate = Get-Content -Raw (Join-Path $run.FullName 'gate.json') | ConvertFrom-Json
            Assert-True (-not [bool]$manifest.promotional -and -not [bool]$gate.promotional) `
                "$case must remain non-promotional"
            if ($fixture -eq 'KnownPass') {
                Assert-Equal $manifest.configuredPresentationCapacity 16 "$case capacity must be sixteen"
                Assert-Equal $manifest.inputSessionCount 17 "$case must observe a seventeenth input"
                Assert-Equal $manifest.presentedSessionCount 16 "$case must observe sixteen presented"
                Assert-Equal $manifest.validatedVideoPresentationCapacity 1 `
                    "$case must not publish validated capacity sixteen"
                if ($case -eq 'W16') {
                    $metrics = Get-Content -Raw (Join-Path $run.FullName 'metrics.json') | ConvertFrom-Json
                    Assert-True ($metrics.w16.maximumEligibleServiceGap -le 15) `
                        'W16 feeder bound must be at most fifteen other services'
                }
            } else {
                $failedIds = @($gate.failedChecks | ForEach-Object { $_.id })
                $expectedFailures = if ($case -eq 'W16') {
                    @('w16-sixteen-presented-one-shared-pair',
                      'w16-configured-versus-published-capacity',
                      'w16-4x4-stable-victim-slot',
                      'w16-bounded-fair-service-isolation')
                } else {
                    @('churn-at-least-100-transactions', 'churn-process-footprint-growth',
                      'churn-gpu-footprint-growth', 'churn-dxgi-budget-ratio',
                      'churn-bottleneck-headroom-percent',
                      'churn16-published-capacity-boundary')
                }
                foreach ($id in $expectedFailures) {
                    Assert-True ($failedIds -contains $id) "$case KnownFail must detect $id"
                }
            }
        }
        $emptyRoot = Join-Path $testRoot "$case-no-input"
        & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
            -Scenario $scenario -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
            -OutputRoot $emptyRoot -NoLaunch @targetArgs
        Assert-Equal $LASTEXITCODE 2 "$case without telemetry must not pass"
        $emptyRun = @(Get-ChildItem -Path $emptyRoot -Directory)[0]
        $emptyGate = Get-Content -Raw (Join-Path $emptyRun.FullName 'gate.json') | ConvertFrom-Json
        Assert-Equal $emptyGate.result 'BLOCKED_ENVIRONMENT' "$case missing telemetry must block"
    }
} finally {
    if (Test-Path $testRoot) {
        Remove-Item -LiteralPath $testRoot -Recurse -Force
    }
}

Write-Host "NearCast presentation verification tests passed ($script:assertions assertions)."
exit 0
