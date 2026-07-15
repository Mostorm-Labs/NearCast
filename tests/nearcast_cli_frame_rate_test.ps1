param(
    [Parameter(Mandatory = $true)]
    [string]$NearCastExe
)

$ErrorActionPreference = "Stop"
$expectedInvalidArgument = -2147024809 # HRESULT 0x80070057
$cases = @(
    @{ Name = "zero"; Arguments = @("--hid-video-frame-rate", "0") },
    @{ Name = "missing"; Arguments = @("--hid-video-frame-rate") },
    @{ Name = "negative"; Arguments = @("--hid-video-frame-rate", "-1") },
    @{ Name = "text"; Arguments = @("--hid-video-frame-rate", "fifteen") },
    @{ Name = "overflow"; Arguments = @("--hid-video-frame-rate", "4294967296") }
)

foreach ($case in $cases) {
    $process = Start-Process `
        -FilePath $NearCastExe `
        -ArgumentList $case.Arguments `
        -PassThru `
        -Wait
    if ($process.ExitCode -ne $expectedInvalidArgument) {
        throw "Case '$($case.Name)' returned $($process.ExitCode); expected $expectedInvalidArgument."
    }
}
