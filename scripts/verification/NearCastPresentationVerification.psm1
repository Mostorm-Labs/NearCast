Set-StrictMode -Version Latest

function ConvertTo-NearCastCanonicalPresentationEvent {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)]
        [object]$Event
    )

    $normalized = [ordered]@{}
    foreach ($property in $Event.PSObject.Properties) {
        $normalized[$property.Name] = $property.Value
    }

    $canonicalProperty = $Event.PSObject.Properties['sourceToPresentUs']
    if ($null -ne $canonicalProperty -and $null -ne $canonicalProperty.Value) {
        $normalized['sourceToPresentUs'] = [double]$canonicalProperty.Value
        return [pscustomobject]$normalized
    }

    $segmentNames = @('sourceToSubmitMs', 'submitToDecodeMs', 'decodeToPresentMs')
    $segmentValues = [System.Collections.Generic.List[double]]::new()
    foreach ($segmentName in $segmentNames) {
        $segmentProperty = $Event.PSObject.Properties[$segmentName]
        if ($null -eq $segmentProperty -or $null -eq $segmentProperty.Value) {
            return [pscustomobject]$normalized
        }
        $segmentValues.Add([double]$segmentProperty.Value)
    }

    $normalized['sourceToPresentUs'] = [double](
        ($segmentValues[0] + $segmentValues[1] + $segmentValues[2]) * 1000.0)
    return [pscustomobject]$normalized
}

function Get-NearCastRuntimeFingerprint {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)]
        [AllowEmptyCollection()]
        [object[]]$Events
    )

    function Get-LatestReliableValue {
        param(
            [Parameter(Mandatory = $true)][string]$PropertyName,
            [Parameter(Mandatory = $true)][ValidateSet('Text', 'PositiveNumber')][string]$Kind
        )

        for ($index = $Events.Count - 1; $index -ge 0; $index--) {
            $property = $Events[$index].PSObject.Properties[$PropertyName]
            if ($null -eq $property -or $null -eq $property.Value) {
                continue
            }

            if ($Kind -eq 'Text') {
                if (-not [string]::IsNullOrWhiteSpace([string]$property.Value)) {
                    return [string]$property.Value
                }
                continue
            }

            try {
                $number = [double]$property.Value
                if ($number -gt 0) {
                    return $property.Value
                }
            } catch {
                continue
            }
        }
        return $null
    }

    return [pscustomobject]@{
        gstreamerVersion = Get-LatestReliableValue -PropertyName 'gstreamerVersion' -Kind Text
        pipelineGpuAdapter = Get-LatestReliableValue -PropertyName 'pipelineGpuAdapter' -Kind Text
        adapterLuid = Get-LatestReliableValue -PropertyName 'pipelineGpuAdapterLuid' -Kind PositiveNumber
        dxgiBudgetBytes = Get-LatestReliableValue -PropertyName 'gpuMemoryBudgetBytes' -Kind PositiveNumber
    }
}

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
    'ConvertTo-NearCastCanonicalPresentationEvent',
    'Get-NearCastRuntimeFingerprint',
    'Get-NearCastPercentile',
    'Select-NearCastEligibleEvents',
    'Get-NearCastAbsolutePresentationUs',
    'Get-NearCastAbsoluteAvDeltaUs',
    'Get-NearCastAvDriftUs',
    'Get-NearCastCutoverIntervalUs',
    'Test-NearCastResourceHeadroom',
    'Get-NearCastGateResult'
)
