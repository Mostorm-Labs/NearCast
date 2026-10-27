[CmdletBinding()]
param([string]$Executable='')
$ErrorActionPreference='Stop'
$contract=Get-Content (Join-Path $PSScriptRoot 'nearcast-launch-contract.json') -Raw -Encoding UTF8|ConvertFrom-Json
function Invoke-Plan([string]$arguments,[bool]$success=$true) {
    $start=[Diagnostics.ProcessStartInfo]::new($env:ComSpec)
    $start.UseShellExecute=$false;$start.CreateNoWindow=$true;$start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true
    $start.StandardOutputEncoding=[Text.Encoding]::UTF8
    $start.Arguments='/d /s /c ""'+(Join-Path $PSScriptRoot 'Run-NearCast.bat')+'" --dry-run '+$arguments+'"'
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
