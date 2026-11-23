[CmdletBinding()]
param([Parameter(Mandatory)][string]$PackageRoot,[string]$ToolsArchive='')
$ErrorActionPreference='Stop'
function Assert-LaunchPackage([string]$root) {
    $receipt=Get-Content -LiteralPath (Join-Path $root 'nearcast-launch-package.json') -Raw -Encoding UTF8|ConvertFrom-Json
    if($receipt.schemaVersion -ne 1){throw 'Unknown launch package schema'}
    foreach($entry in $receipt.files.PSObject.Properties) {
        if($entry.Name -cnotin @('Run-NearCast.bat','Run-NearCast.ps1','Run-nearcast-Diagnostics.ps1','nearcast-launch-contract.json','STARTUP_CONTRACT.md')){throw 'Unsafe launch file name'}
        if((Get-FileHash -LiteralPath (Join-Path $root $entry.Name) -Algorithm SHA256).Hash -ine $entry.Value){throw "Launch file drift: $($entry.Name)"}
    }
    foreach($name in @('Run-NearCast.bat','Run-NearCast.ps1','Run-nearcast-Diagnostics.ps1','nearcast-launch-contract.json','STARTUP_CONTRACT.md')) {
        if(!$receipt.files.PSObject.Properties[$name]){throw "Missing launch receipt entry: $name"}
    }
    if($receipt.executableSha256 -and (Get-FileHash -LiteralPath (Join-Path $root 'nearcast.exe') -Algorithm SHA256).Hash -ine $receipt.executableSha256){throw 'EXE/runner mismatch'}
    return $receipt
}
$native=Assert-LaunchPackage $PackageRoot
if($ToolsArchive) {
    $temp=Join-Path ([IO.Path]::GetTempPath()) ('nearcast-launch-package-'+[guid]::NewGuid().ToString('N'))
    try {
        Expand-Archive -LiteralPath $ToolsArchive -DestinationPath $temp
        $tools=Assert-LaunchPackage $temp
        if($native.packageVersion -ne $tools.packageVersion -or $native.sourceRevision -ne $tools.sourceRevision){throw 'Product and script-tools release identities differ'}
        foreach($entry in $native.files.PSObject.Properties){if($tools.files.($entry.Name) -ne $entry.Value){throw 'Product and script-tools runners differ'}}
        foreach ($name in @(
            'README.txt','Install-NearCast.bat','InstallRun-NearCast.bat',
            'Stop-NearCast.bat','Restart-NearCast.bat','Upload-NearCastLogs.bat',
            'automation/Install-NearCast.ps1','automation/Install-NearCastMsi.ps1',
            'automation/Install-LatestNearCast.ps1','automation/NearCast-InstallPrerequisites.psm1',
            'automation/Upload-NearCastLogs.ps1'
        )) {
            if (!(Test-Path -LiteralPath (Join-Path $temp $name) -PathType Leaf)) {throw "Script-tools archive is missing $name"}
        }
        $unexpected = @(Get-ChildItem -LiteralPath $temp -File -Recurse -Force |
            Where-Object { $_.Extension -in '.exe','.dll','.msi' -or $_.Name -like 'Test-*.ps1' })
        if ($unexpected.Count) {throw "Unexpected script-tools entry: $($unexpected[0].Name)"}
    } finally {
        $absolute=[IO.Path]::GetFullPath($temp)
        if($absolute.StartsWith([IO.Path]::GetFullPath([IO.Path]::GetTempPath()),[StringComparison]::OrdinalIgnoreCase) -and [IO.Path]::GetFileName($absolute).StartsWith('nearcast-launch-package-') -and (Test-Path -LiteralPath $absolute)){Remove-Item -LiteralPath $absolute -Recurse -Force}
    }
}
Write-Output 'Matched startup package, contract and script hashes verified.'
