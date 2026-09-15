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
    foreach ($unavailableField in @('adapterLuid', 'dxgiBudgetBytes', 'displayResolution', 'displayRefreshHz', 'powerMode')) {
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

    & powershell -NoProfile -ExecutionPolicy Bypass -File $harnessPath `
        -Scenario W2 `
        -ExePath (Join-Path $testRoot 'unused-nearcast.exe') `
        -OutputRoot (Join-Path $testRoot 'unsupported') `
        -SyntheticFixture KnownPass 2>$null
    Assert-True ($LASTEXITCODE -ne 0) 'reserved future scenarios must fail explicitly until implemented'
} finally {
    if (Test-Path $testRoot) {
        Remove-Item -LiteralPath $testRoot -Recurse -Force
    }
}

Write-Host "NearCast presentation verification tests passed ($script:assertions assertions)."
exit 0
