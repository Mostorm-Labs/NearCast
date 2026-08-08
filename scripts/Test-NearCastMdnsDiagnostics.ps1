[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$scriptPath = Join-Path $PSScriptRoot 'Invoke-NearCastMdnsDiagnostics.ps1'
$tokens = $null
$errors = $null
[System.Management.Automation.Language.Parser]::ParseFile($scriptPath, [ref]$tokens, [ref]$errors) | Out-Null
if ($errors.Count -gt 0) { throw ('mDNS diagnostics PowerShell syntax is invalid: ' + (($errors | ForEach-Object { $_.Message }) -join '; ')) }

$report = Join-Path ([IO.Path]::GetTempPath()) ('nearcast-mdns-test-' + [Guid]::NewGuid().ToString('N') + '.json')
$zhReport = Join-Path ([IO.Path]::GetTempPath()) ('nearcast-mdns-test-zh-' + [Guid]::NewGuid().ToString('N') + '.json')
try {
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $scriptPath -OutputPath $report *> $null
    if ($LASTEXITCODE -ne 0) { throw "collector exited with code $LASTEXITCODE" }
    if (-not (Test-Path -LiteralPath $report -PathType Leaf)) { throw 'collector did not write a report' }
    $document = Get-Content -LiteralPath $report -Raw | ConvertFrom-Json
    if ($document.tool -ne 'NearCast mDNS Diagnostics') { throw 'unexpected report tool name' }
    if ($document.stages.Count -ne 7) { throw "expected 7 stages, got $($document.stages.Count)" }
    foreach ($stage in $document.stages) {
        if ($stage.status -notin @('Passed', 'Warning', 'Failed')) { throw "invalid status for $($stage.id): $($stage.status)" }
        if ([string]::IsNullOrWhiteSpace($stage.reason)) { throw "stage $($stage.id) has no reason" }
    }
    if ($document.stages[0].name -ne 'Preserve live evidence') { throw 'default language is not English' }
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $scriptPath -Language zh -OutputPath $zhReport *> $null
    if ($LASTEXITCODE -ne 0) { throw "Chinese collector exited with code $LASTEXITCODE" }
    $zhDocument = Get-Content -LiteralPath $zhReport -Raw | ConvertFrom-Json
    if ($zhDocument.stages[0].name -ne '现场保护') { throw 'Chinese language output is not selected' }
    Write-Output ("NearCast mDNS diagnostics bilingual test passed: stages={0} overall={1}" -f $document.stages.Count, $document.summary.status)
} finally {
    Remove-Item -LiteralPath $report -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $zhReport -Force -ErrorAction SilentlyContinue
}
