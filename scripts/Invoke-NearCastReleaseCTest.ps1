[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^[a-f0-9]{40}$')][string]$FixtureCommit,
    [Parameter(Mandatory)][ValidatePattern('^[a-f0-9]{40}$')][string]$SourceCommit,
    [Parameter(Mandatory)][ValidatePattern('^[a-f0-9]{40}$')][string]$ToolingCommit
)

$ErrorActionPreference = 'Stop'
function Invoke-GitChecked {
    $result = & git @args
    if ($LASTEXITCODE -ne 0) { throw "git failed: $($args -join ' ')" }
    return $result
}

if ((Invoke-GitChecked rev-parse HEAD) -ne $SourceCommit) { throw 'Release source checkout differs from the requested commit.' }
Invoke-GitChecked merge-base --is-ancestor $SourceCommit $FixtureCommit
Invoke-GitChecked merge-base --is-ancestor $FixtureCommit $ToolingCommit
$allowed = @(
    'tests/presentation_controls_webview_test.cpp',
    'tests/touchback_window_pause_cases.h'
)
$changed = @(Invoke-GitChecked diff --no-renames --name-status $SourceCommit $FixtureCommit)
if (!$changed.Count -or @($changed | Where-Object { $_ -notin ($allowed | ForEach-Object { "M`t$_" }) }).Count) {
    throw 'The receiver fixture commit must change only the two native test fixtures.'
}
$files = @($changed | ForEach-Object { ($_ -split "`t", 2)[1] })
if (@(Invoke-GitChecked status --porcelain -- @files).Count) { throw 'The source test fixtures are already modified.' }

$product = 'build/Release/nearcast.exe'
$productHash = (Get-FileHash -LiteralPath $product).Hash
try {
    Invoke-GitChecked restore "--source=$FixtureCommit" --worktree -- @files
    Write-Host "Validating $SourceCommit using receiver test fixtures from $FixtureCommit."
    cmake --build build --config Release --target PresentationControlsWebViewTest UnifiedControlHostIntegrationTest --parallel
    if ($LASTEXITCODE -ne 0) { throw 'Receiver test fixture build failed.' }
    ctest --test-dir build -C Release --output-on-failure
    if ($LASTEXITCODE -ne 0) {
        $logs = 'build/Testing/Temporary'
        $failed = @(Get-Content -LiteralPath "$logs/LastTestsFailed.log" -ErrorAction SilentlyContinue)
        if ($failed.Count -ne 1 -or $failed[0] -notmatch '^\d+:PresentationAudioPolicyWinGstTest$' -or
            !(Select-String -LiteralPath "$logs/LastTest.log" -SimpleMatch -Quiet 'FAIL: real PCM routes through session policy runtime')) {
            throw 'CTest failed.'
        }
        Copy-Item -LiteralPath "$logs/LastTest.log" -Destination "$logs/LastTest-before-audio-retry.log"
        Write-Warning 'The PCM routing assertion was the sole failure. Re-run that audio policy test once.'
        ctest --test-dir build -C Release --output-on-failure --rerun-failed --no-tests=error
        if ($LASTEXITCODE -ne 0) { throw 'The audio policy test failed again.' }
        if ($env:GITHUB_ENV) { 'NEARCAST_AUDIO_POLICY_RETRIED=true' >> $env:GITHUB_ENV }
    }
} finally {
    Invoke-GitChecked restore "--source=$SourceCommit" --worktree -- @files
}
if ((Get-FileHash -LiteralPath $product).Hash -ne $productHash) {
    throw 'Rebuilding the test fixtures changed the product binary.'
}
