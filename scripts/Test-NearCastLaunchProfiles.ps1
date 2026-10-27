[CmdletBinding()]
param([string]$Executable='')
$ErrorActionPreference='Stop'
& (Join-Path $PSScriptRoot 'Update-NearCastLaunchAdapter.ps1') -Check
$contract=Get-Content (Join-Path $PSScriptRoot 'nearcast-launch-contract.json') -Raw -Encoding UTF8|ConvertFrom-Json
function Invoke-Plan([string]$arguments,[bool]$success=$true,[string]$ScriptDirectory=$PSScriptRoot) {
    $start=[Diagnostics.ProcessStartInfo]::new($env:ComSpec)
    $start.UseShellExecute=$false;$start.CreateNoWindow=$true;$start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true
    $start.StandardOutputEncoding=[Text.Encoding]::UTF8
    $start.Arguments='/d /s /c ""'+(Join-Path $ScriptDirectory 'Run-NearCast.bat')+'" --dry-run '+$arguments+'"'
    $process=[Diagnostics.Process]::Start($start);$output=$process.StandardOutput.ReadToEnd();$errorText=$process.StandardError.ReadToEnd();$process.WaitForExit()
    if(($process.ExitCode -eq 0) -ne $success){throw "Unexpected parser exit: $arguments; $output $errorText"}
    if(!$success){return}
    $json=@($output -split '\r?\n'|Where-Object{ $_.StartsWith('{')})[-1]
    return $json|ConvertFrom-Json
}
$base=Invoke-Plan '-r'
if($base.defaults.capacity -ne 1 -or ($base.defaults.protocols -join ',') -ne 'hid,airplay' -or $base.profile -ne 'unified' -or $base.forwardedArguments.Count -ne 0){throw 'Default startup must come from EXE without BAT overrides'}
foreach($protocols in @('hid','airplay','webcast','airplay,webcast','hid,airplay,webcast','none')) {
    $plan=Invoke-Plan ('-r --protocols "'+$protocols+'" --airplay-password')
    if(($plan.forwardedArguments -join '|') -ne "--protocols|$protocols|--airplay-password"){throw 'Protocol/password argument forwarding changed'}
}
$entry=Invoke-Plan '-r --presentation-auto-enter false'
if(($entry.forwardedArguments -join '|') -ne '--presentation-auto-enter|false'){throw 'Auto-entry flag forwarding failed'}
foreach($capacity in @(1,2,4,9,16)) {
    $plan=Invoke-Plan "-r --capacity $capacity"
    if(($plan.forwardedArguments -join '|') -ne "--capacity|$capacity"){throw 'Capacity forwarding failed'}
}
$plan=Invoke-Plan '-r --airplay-password --airplay-name "Room A & 会议!" --future-option=value --capacity 4'
if($plan.forwardedArguments[2] -cne 'Room A & 会议!' -or $plan.notApplied[0].option -ne '--future-option' -or $plan.notApplied[0].applied -ne $false){throw 'Unicode/shell characters or unknown option result changed'}
$plan=Invoke-Plan '-r --future-option ignored --airplay-password --capacity 2'
if(($plan.forwardedArguments -join '|') -ne '--airplay-password|--capacity|2'){throw 'Unknown option swallowed a known switch'}
$plan=Invoke-Plan '-r --presentation-capacity 4 --presentation-layout fixed-ratio --presentation-audio-control automatic'
if(($plan.forwardedArguments -join '|') -ne '--capacity|4|--layout|fixed-ratio|--audio-control|automatic'){throw 'Legacy presentation aliases were lost'}
$plan=Invoke-Plan '-r --settings-file "C:\does-not-exist.json"'
if($plan.notApplied[0].reason -ne 'receiverPersistenceRemoved' -or $plan.forwardedArguments.Count){throw 'Retired settings file was forwarded'}
$legacyDegraded=Invoke-Plan '-legacy -r --capacity 4'
if($legacyDegraded.notApplied[0].reason -ne 'unsupportedByProfile' -or $legacyDegraded.forwardedArguments -contains '--capacity'){throw 'Unsupported optional feature was not reported as degraded'}
$plan=Invoke-Plan '-legacy -r --source hid'
if($plan.profile -ne 'legacy' -or ($plan.forwardedArguments -join '|') -ne '--profile|legacy|--source|hid'){throw 'Legacy selection changed'}
foreach($bad in @('-r --presentation-auto-enter perhaps','-r --capacity 3','-r --capacity','-r --protocols hid,bogus','-r --protocols hid,hid','-r --protocols none,hid','-r --airplay-name','-r --layout nonsense','-r --control-port 0','-r --presentation-enabled perhaps','-d','-r --airplay-pin 1234','--airplay-password=false')) { Invoke-Plan $bad $false }
$compatibilityRoot=Join-Path ([IO.Path]::GetTempPath()) ('nearcast-launch-compat-'+[guid]::NewGuid().ToString('N'))
try {
    New-Item -ItemType Directory -Path $compatibilityRoot|Out-Null
    # Launcher v2.1.0 copies a fixed BAT/PS1 whitelist, dropping declarations.
    foreach($name in @('Run-NearCast.bat','Run-NearCast.ps1')){Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination $compatibilityRoot}
    $oldLauncher=Invoke-Plan '-r --airplay-password --airplay-name "Compat Room"' $true $compatibilityRoot
    if(($oldLauncher.forwardedArguments -join '|') -ne '--airplay-password|--airplay-name|Compat Room' -or $oldLauncher.defaults.capacity -ne 1){throw 'Old Launcher deployment without a declaration cannot adapt the stable startup arguments'}
    Invoke-Plan '-r --capacity 3' $false $compatibilityRoot
    # Exercise the real receipt verifier without launching any process. This
    # fixture's nearcast.exe is inert text and must never be executed.
    foreach($name in @('Run-nearcast-Diagnostics.ps1','nearcast-launch-contract.json','STARTUP_CONTRACT.md')){Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination $compatibilityRoot}
    $fixtureExe=Join-Path $compatibilityRoot 'nearcast.exe'
    [IO.File]::WriteAllText($fixtureExe,'inert receipt fixture; never execute')
    & (Join-Path $PSScriptRoot 'Write-NearCastLaunchPackage.ps1') -PackageRoot $compatibilityRoot -Version 'compatibility-fixture'
    $ast=[Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot 'Run-NearCast.ps1'),[ref]$null,[ref]$null)
    $functions=@($ast.FindAll({param($node)$node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -in @('Get-LaunchFileHash','Assert-MatchedLaunchPackage')},$false))
    if($functions.Count -ne 2){throw 'Receipt verifier function discovery failed'}
    foreach($function in $functions){. ([scriptblock]::Create($function.Extent.Text))}
    Assert-MatchedLaunchPackage $fixtureExe (Join-Path $compatibilityRoot 'Run-NearCast.ps1')
    foreach($name in @('nearcast-launch-contract.json','Run-NearCast.ps1','nearcast.exe')){
        $file=Join-Path $compatibilityRoot $name;$original=[IO.File]::ReadAllBytes($file)
        try {
            [IO.File]::WriteAllText($file,'mismatched fixture')
            $rejected=$false;try{Assert-MatchedLaunchPackage $fixtureExe (Join-Path $compatibilityRoot 'Run-NearCast.ps1')}catch{$rejected=$true}
            if(!$rejected){throw "Package mismatch accepted: $name"}
        } finally {[IO.File]::WriteAllBytes($file,$original)}
    }
    foreach($name in @('nearcast-launch-contract.json','STARTUP_CONTRACT.md')){Remove-Item -LiteralPath (Join-Path $compatibilityRoot $name)}
    Assert-MatchedLaunchPackage $fixtureExe (Join-Path $compatibilityRoot 'Run-NearCast.ps1')
    $otherRunner=Join-Path $compatibilityRoot 'other-runner.ps1';[IO.File]::WriteAllText($otherRunner,'mismatched runner')
    $rejected=$false;try{Assert-MatchedLaunchPackage $fixtureExe $otherRunner}catch{$rejected=$true}
    if(!$rejected){throw 'A runner from another version was accepted'}
    Remove-Item -LiteralPath (Join-Path $compatibilityRoot 'Run-NearCast.bat')
    $rejected=$false;try{Assert-MatchedLaunchPackage $fixtureExe (Join-Path $compatibilityRoot 'Run-NearCast.ps1')}catch{$rejected=$true}
    if(!$rejected){throw 'Missing required executable script was accepted'}
} finally {
    $resolved=[IO.Path]::GetFullPath($compatibilityRoot)
    if($resolved.StartsWith([IO.Path]::GetFullPath([IO.Path]::GetTempPath()),[StringComparison]::OrdinalIgnoreCase) -and [IO.Path]::GetFileName($resolved).StartsWith('nearcast-launch-compat-') -and (Test-Path -LiteralPath $resolved)){Remove-Item -LiteralPath $resolved -Recurse -Force}
}
if($Executable) {
    $start=[Diagnostics.ProcessStartInfo]::new([IO.Path]::GetFullPath($Executable));$start.UseShellExecute=$false;$start.CreateNoWindow=$true;$start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true
    $start.Arguments='--launch-check'
    $process=[Diagnostics.Process]::Start($start);$json=$process.StandardOutput.ReadToEnd();$errors=$process.StandardError.ReadToEnd();$process.WaitForExit()
    if($process.ExitCode){throw "Non-launch EXE defaults probe failed: $errors"}
    $actual=$json|ConvertFrom-Json
    foreach($pair in @(@('layoutMode','layoutMode'),@('capacity','capacity'),@('contentAdaptation','contentAdaptation'),@('audioControlMode','audioControl'),@('audioMixMode','audioMix'),@('profileHint','profile'))) {if($actual.startup.($pair[0]) -ne $contract.defaults.($pair[1])){throw 'Machine contract drifted from EXE defaults'}}
    foreach($pair in @(@('presentationAutoEnter','autoEnter'),@('presentationMode','mode'),@('presentationSidebar','sidebar'),@('presentationAudioFollow','audioFollow'),@('presentationFocusOnDoubleClick','focusOnDoubleClick'),@('presentationGridOnDoubleClick','gridOnDoubleClick'))) {if($actual.startup.($pair[0]) -ne $contract.defaults.presentation.($pair[1])){throw 'Presentation launch contract default drift'}}
    if((($actual.startup.enabledProtocols|Sort-Object) -join ',') -ne (($contract.defaults.protocols|Sort-Object) -join ',') -or $actual.settingsPersistence -or $actual.runtimeInitialized){throw 'Startup defaults or non-launch probe contract violated'}
}
Write-Output 'Startup defaults, old flags, aliases, protocol/capacity selections, unknown outcomes, Unicode and validation passed; no receiver service started.'
