Set-StrictMode -Version Latest

function Get-NearCastPercentile {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)]
        [AllowEmptyCollection()]
        [double[]]$Samples,

        [Parameter(Mandatory = $true)]
        [ValidateRange(0.0, 1.0)]
        [double]$Percentile
    )

    if ($Samples.Count -eq 0) {
        throw 'percentile-requires-samples'
    }

    $ordered = @($Samples | Sort-Object)
    $rank = [Math]::Ceiling($Percentile * $ordered.Count)
    if ($rank -lt 1) {
        $rank = 1
    }

    return $ordered[$rank - 1]
}

function Select-NearCastEligibleEvents {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)]
        [AllowEmptyCollection()]
        [object[]]$Events,

        [Parameter(Mandatory = $true)]
        [long]$Generation
    )

    return @($Events | Where-Object {
        $_.generation -eq $Generation -and -not [bool]$_.inRecoveryWindow
    })
}

function Get-NearCastAbsolutePresentationUs {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)]
        [object]$Sample
    )

    if ($null -ne $Sample.PSObject.Properties['absoluteTargetUs'] -and
        $null -ne $Sample.absoluteTargetUs) {
        return [long]$Sample.absoluteTargetUs
    }

    if ($null -eq $Sample.PSObject.Properties['pipelineBaseTimeUs'] -or
        $null -eq $Sample.PSObject.Properties['pipelinePtsUs'] -or
        $null -eq $Sample.pipelineBaseTimeUs -or
        $null -eq $Sample.pipelinePtsUs) {
        throw 'absolute-presentation-time-unavailable'
    }

    return [long]$Sample.pipelineBaseTimeUs + [long]$Sample.pipelinePtsUs
}

function Get-NearCastAbsoluteAvDeltaUs {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)][object]$VideoSample,
        [Parameter(Mandatory = $true)][object]$AudioSample
    )

    $videoUs = Get-NearCastAbsolutePresentationUs -Sample $VideoSample
    $audioUs = Get-NearCastAbsolutePresentationUs -Sample $AudioSample
    return [long]($videoUs - $audioUs)
}

function Get-NearCastAvDriftUs {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)][double[]]$EarlyDeltasUs,
        [Parameter(Mandatory = $true)][double[]]$LateDeltasUs
    )

    $earlyMedian = Get-NearCastPercentile -Samples $EarlyDeltasUs -Percentile 0.5
    $lateMedian = Get-NearCastPercentile -Samples $LateDeltasUs -Percentile 0.5
    return [long]($lateMedian - $earlyMedian)
}

function Get-NearCastCutoverIntervalUs {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)][long]$CommitUs,
        [Parameter(Mandatory = $true)][long]$FirstPresentUs
    )

    if ($FirstPresentUs -lt $CommitUs) {
        throw 'cutover-first-present-precedes-commit'
    }

    return $FirstPresentUs - $CommitUs
}

function Test-NearCastResourceHeadroom {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)][ValidateRange(0.0, 1.0)][double]$CpuUtilization,
        [Parameter(Mandatory = $true)][ValidateRange(0.0, 1.0)][double]$GpuUtilization,
        [Parameter(Mandatory = $true)][ValidateRange(0, [long]::MaxValue)][long]$DxgiUsageBytes,
        [Parameter(Mandatory = $true)][ValidateRange(1, [long]::MaxValue)][long]$DxgiBudgetBytes,
        [ValidateRange(0.0, 1.0)][double]$MinimumComputeHeadroom = 0.20,
        [ValidateRange(0.0, 1.0)][double]$MaximumDxgiBudgetRatio = 0.80
    )

    $failedChecks = [System.Collections.Generic.List[string]]::new()
    $maximumComputeUtilization = 1.0 - $MinimumComputeHeadroom
    if ($CpuUtilization -gt $maximumComputeUtilization) {
        $failedChecks.Add('cpu-headroom')
    }
    if ($GpuUtilization -gt $maximumComputeUtilization) {
        $failedChecks.Add('gpu-headroom')
    }
    if (($DxgiUsageBytes / [double]$DxgiBudgetBytes) -gt $MaximumDxgiBudgetRatio) {
        $failedChecks.Add('dxgi-budget')
    }

    return [pscustomobject]@{
        pass = ($failedChecks.Count -eq 0)
        failedChecks = @($failedChecks)
        cpuHeadroom = 1.0 - $CpuUtilization
        gpuHeadroom = 1.0 - $GpuUtilization
        dxgiBudgetRatio = $DxgiUsageBytes / [double]$DxgiBudgetBytes
    }
}

function Get-NearCastGateResult {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)]
        [AllowEmptyCollection()]
        [object[]]$Checks
    )

    $blockingChecks = @($Checks | Where-Object { [bool]$_.required })
    $corroborativeFindings = @($Checks | Where-Object { -not [bool]$_.required })
    $failedChecks = @($blockingChecks | Where-Object { $_.result -eq 'FAIL' })
    $blockedChecks = @($blockingChecks | Where-Object { $_.result -eq 'BLOCKED_ENVIRONMENT' })
    $invalidChecks = @($blockingChecks | Where-Object { $_.result -notin @('PASS', 'FAIL', 'BLOCKED_ENVIRONMENT') })

    if ($invalidChecks.Count -gt 0) {
        throw 'invalid-required-gate-check-result'
    }

    $result = if ($failedChecks.Count -gt 0) {
        'FAIL'
    } elseif ($blockedChecks.Count -gt 0) {
        'BLOCKED_ENVIRONMENT'
    } else {
        'PASS'
    }

    return [pscustomobject]@{
        result = $result
        blockingChecks = $blockingChecks
        corroborativeFindings = $corroborativeFindings
        failedChecks = $failedChecks
    }
}

Export-ModuleMember -Function @(
    'Get-NearCastPercentile',
    'Select-NearCastEligibleEvents',
    'Get-NearCastAbsolutePresentationUs',
    'Get-NearCastAbsoluteAvDeltaUs',
    'Get-NearCastAvDriftUs',
    'Get-NearCastCutoverIntervalUs',
    'Test-NearCastResourceHeadroom',
    'Get-NearCastGateResult'
)
