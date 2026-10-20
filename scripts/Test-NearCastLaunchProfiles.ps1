[CmdletBinding()]
param()
$ErrorActionPreference='Stop'
$parseTokens=$null;$parseErrors=$null
$ast=[System.Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot 'Run-nearcast-Diagnostics.ps1'),[ref]$parseTokens,[ref]$parseErrors)
if($parseErrors.Count){throw 'Diagnostics launcher has parse errors'}
$function=$ast.Find({param($node) $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Test-AirPlayLaunch'},$true)
if(!$function){throw 'Native dependency mode detector is missing'}
. ([scriptblock]::Create($function.Extent.Text))
foreach($protocols in @('hid','airplay','webcast','airplay,webcast','hid,airplay,webcast','none')) {
    foreach($prefix in @('--','--presentation-')) {
        if(!(Test-AirPlayLaunch -ExplicitAirPlay $false -Arguments @(($prefix+'profile'),'unified',($prefix+'protocols'),$protocols))){throw "Unified dependency paths omitted for $prefix / $protocols"}
    }
}
if(!(Test-AirPlayLaunch -ExplicitAirPlay $false -Arguments @('--source','airplay')) -or
    (Test-AirPlayLaunch -ExplicitAirPlay $false -Arguments @('--profile','legacy','--source','hid'))){throw 'Legacy dependency mode changed'}
$testRoot=Join-Path ([System.IO.Path]::GetTempPath()) ('NearCast-launch-profile-test-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testRoot | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Run-NearCast.bat') -Destination $testRoot
    [System.IO.File]::WriteAllBytes((Join-Path $testRoot 'nearcast.exe'),[byte[]]@())
    @'
param([string]$ExePath,[string]$AppArgsFile)
Copy-Item -LiteralPath $AppArgsFile -Destination (Join-Path $PSScriptRoot 'captured-args.txt') -Force
'@ | Set-Content -LiteralPath (Join-Path $testRoot 'Run-nearcast-Diagnostics.ps1') -Encoding ASCII
    Push-Location $testRoot
    try {
        foreach($protocols in @('hid','airplay','webcast','airplay,webcast','hid,airplay,webcast','none')) {
            & cmd.exe /d /c ('Run-NearCast.bat -r -path "'+$testRoot+'" -protocols '+$protocols+' --airplay-password') *> $null
            if($LASTEXITCODE -ne 0){throw "Unified launcher failed for $protocols"}
            $tokens=Get-Content -LiteralPath (Join-Path $testRoot 'captured-args.txt')
            foreach($entry in @(@('--profile','unified'),@('--protocols',$protocols))) {
                $index=[Array]::IndexOf($tokens,$entry[0]);if($index -lt 0 -or $tokens[$index+1] -ne $entry[1]){throw "Missing startup selection: $($entry[0]); captured: $($tokens -join '|')"}
            }
            if($tokens -contains '--source' -or $tokens -contains '--hid-vid' -or $tokens -contains '--video-backend' -or $tokens -contains '--airplay-debug'){
                throw 'Unified launcher leaked incompatible legacy defaults'
            }
            foreach($field in @('--capacity','--layout','--audio-control','--audio-mix')) {
                if($tokens -contains $field){throw 'Protocol selection must not override other persisted settings'}
            }
            if($tokens[-1] -ne '--airplay-password'){throw 'Explicit extra arguments were not kept last'}
            Write-Output "Unified launch selection passed: $protocols"
        }
        foreach($prefix in @('--','--presentation-')) {
            & cmd.exe /d /c ('Run-NearCast.bat -r -path "'+$testRoot+'" '+$prefix+'profile unified '+$prefix+'protocols webcast '+$prefix+'capacity 4 '+$prefix+'layout fixed-ratio '+$prefix+'audio-control automatic '+$prefix+'audio-mix mix') *> $null
            if($LASTEXITCODE -ne 0){throw 'Direct startup argument forwarding failed'}
            $tokens=Get-Content -LiteralPath (Join-Path $testRoot 'captured-args.txt')
            if($tokens -contains '--source' -or $tokens -notcontains ($prefix+'capacity')){throw 'Direct Unified flags lost overrides or retained legacy defaults'}
        }
        & cmd.exe /d /c ('Run-NearCast.bat -r -path "'+$testRoot+'" -protocols "airplay,webcast"') *> $null
        if($LASTEXITCODE -ne 0){throw 'Quoted protocol selection failed'}
        $tokens=Get-Content -LiteralPath (Join-Path $testRoot 'captured-args.txt');$index=[Array]::IndexOf($tokens,'--protocols')
        if($index -lt 0 -or $tokens[$index+1] -ne 'airplay,webcast' -or $tokens -contains 'webcast'){throw 'Quoted protocol list split'}
        $originalTarget=$env:NEARCAST_GUI_TARGET_PATH
        try {
            $env:NEARCAST_GUI_TARGET_PATH=$testRoot
            & cmd.exe /d /c 'Run-NearCast.bat' *> $null
            if($LASTEXITCODE -ne 0){throw 'No-argument launch failed'}
            $tokens=Get-Content -LiteralPath (Join-Path $testRoot 'captured-args.txt');$profile=[Array]::IndexOf($tokens,'--profile')
            if($profile -lt 0 -or $tokens[$profile+1] -ne 'unified' -or $tokens -contains '--source' -or $tokens -contains '--protocols' -or $tokens -contains '--capacity' -or $tokens -contains '--layout' -or $tokens -contains '--audio-control' -or $tokens -contains '--audio-mix'){throw 'No-argument launch must explicitly choose Unified while honoring stored fields'}
        } finally { $env:NEARCAST_GUI_TARGET_PATH=$originalTarget }
        & cmd.exe /d /c ('Run-NearCast.bat -r -path "'+$testRoot+'" -unified') *> $null
        if($LASTEXITCODE -ne 0){throw 'Unified profile-only launch failed'}
        $tokens=Get-Content -LiteralPath (Join-Path $testRoot 'captured-args.txt')
        if($tokens -contains '--protocols' -or $tokens -contains '--layout'){throw 'Profile-only launch must honor stored protocol/layout values'}
        & cmd.exe /d /c ('Run-NearCast.bat -legacy -r -path "'+$testRoot+'" --source hid') *> $null
        if($LASTEXITCODE -ne 0){throw 'Legacy launcher regression'}
        $tokens=Get-Content -LiteralPath (Join-Path $testRoot 'captured-args.txt')
        $profile=[Array]::IndexOf($tokens,'--profile')
        if($tokens -notcontains '--hid-vid' -or $tokens[-2] -ne '--source' -or $tokens[-1] -ne 'hid' -or $profile -lt 0 -or $tokens[$profile+1] -ne 'legacy'){throw 'Legacy defaults or last-argument override changed'}
        & cmd.exe /d /c ('Run-NearCast.bat -legacy -d -path "'+$testRoot+'"') *> $null
        if($LASTEXITCODE -ne 0){throw 'Explicit legacy deep diagnostics rejected'}
        & cmd.exe /d /c ('Run-NearCast.bat -d -path "'+$testRoot+'" -protocols none') *> $null
        if($LASTEXITCODE -eq 0){throw 'Incompatible Unified deep diagnostics must reject before launch'}
        & cmd.exe /d /c 'Run-NearCast.bat -protocols' *> $null
        if($LASTEXITCODE -eq 0){throw 'Missing protocol list was accepted'}
        Write-Output 'Unified/legacy launcher argument integration passed. No receiver executable was launched.'
    } finally { Pop-Location }
} finally {
    $absolute=[System.IO.Path]::GetFullPath($testRoot)
    $temp=[System.IO.Path]::GetFullPath([System.IO.Path]::GetTempPath()).TrimEnd('\','/')+[System.IO.Path]::DirectorySeparatorChar
    if(-not $absolute.StartsWith($temp,[System.StringComparison]::OrdinalIgnoreCase) -or
       -not ([System.IO.Path]::GetFileName($absolute)).StartsWith('NearCast-launch-profile-test-')) {throw 'Refuse to remove an unexpected test directory'}
    Remove-Item -LiteralPath $absolute -Recurse -Force
}
