[CmdletBinding()]
param(
    [string]$Executable = '',
    [switch]$ExecutableOnly
)
$ErrorActionPreference = 'Stop'
if ($ExecutableOnly -and !$Executable) { throw '-ExecutableOnly requires -Executable.' }
$contract=Get-Content (Join-Path $PSScriptRoot 'nearcast-launch-contract.json') -Raw -Encoding UTF8|ConvertFrom-Json

if (!$ExecutableOnly) {
    & (Join-Path $PSScriptRoot 'Update-NearCastLaunchAdapter.ps1') -Check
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
    $internalDebug=Invoke-Plan '-r --internal-debug'
    if(($internalDebug.forwardedArguments -join '|') -ne '--internal-debug' -or $internalDebug.notApplied.Count){throw 'Internal debug must be an explicit supported Unified switch'}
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
    if($plan.notApplied[0].reason -ne 'legacySettingsFileIgnored' -or $plan.forwardedArguments.Count){throw 'Retired settings file was forwarded'}
    $legacyDegraded=Invoke-Plan '-legacy -r --capacity 4'
    if($legacyDegraded.notApplied[0].reason -ne 'unsupportedByProfile' -or $legacyDegraded.forwardedArguments -contains '--capacity'){throw 'Unsupported optional feature was not reported as degraded'}
    $plan=Invoke-Plan '-legacy -r --source hid'
    if($plan.profile -ne 'legacy' -or ($plan.forwardedArguments -join '|') -ne '--profile|legacy|--source|hid'){throw 'Legacy selection changed'}
    $degraded=Invoke-Plan '-r --capacity 3'
    if ($degraded.forwardedArguments.Count -or $degraded.notApplied[0].reason -ne 'invalidValue') { throw 'Invalid capacity must not override saved settings' }
    foreach($arg in @('--presentation-auto-enter perhaps','--presentation-enabled perhaps','--profile unknown','--protocols hid,bogus','--protocols hid,hid','--protocols none,hid','--layout nonsense')) {
        $degraded=Invoke-Plan "-r $arg"
        if ($degraded.notApplied[0].reason -ne 'invalidValue') { throw "Invalid optional argument was not reported: $arg" }
    }
    $degraded=Invoke-Plan '-r --control-port 0 --control-bind invalid-address'
    if (($degraded.forwardedArguments -join '|') -ne '--control-port|7020|--control-bind|local' -or $degraded.notApplied.Count -ne 2) { throw 'Invalid control address or port did not fall back safely' }
    foreach($arg in @('--capacity','--airplay-name')) {
        $missing=Invoke-Plan "-r $arg --airplay-password"
        if ($missing.notApplied[0].reason -ne 'missingValue' -or $missing.forwardedArguments -notcontains '--airplay-password') { throw "Missing value swallowed the next option: $arg" }
    }
    $debugDegraded=Invoke-Plan '-d'
    if ($debugDegraded.notApplied[0].option -ne '-d' -or $debugDegraded.notApplied[0].reason -ne 'unsupportedByProfile') { throw 'Unsupported debug mode must not prevent unified startup' }
    foreach($bad in @('-r --airplay-pin 1234','--airplay-password=false')) { Invoke-Plan $bad $false }
    $compatibilityRoot=Join-Path ([IO.Path]::GetTempPath()) ('nearcast-launch-compat-'+[guid]::NewGuid().ToString('N'))
    try {
        New-Item -ItemType Directory -Path $compatibilityRoot|Out-Null
        # Launcher v2.1.0 copies a fixed BAT/PS1 whitelist, dropping declarations.
        foreach($name in @('Run-NearCast.bat','Run-NearCast.ps1')){Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination $compatibilityRoot}
        $oldLauncher=Invoke-Plan '-r --airplay-password --airplay-name "Compat Room"' $true $compatibilityRoot
        if(($oldLauncher.forwardedArguments -join '|') -ne '--airplay-password|--airplay-name|Compat Room' -or $oldLauncher.defaults.capacity -ne 1){throw 'Old Launcher deployment without a declaration cannot adapt the stable startup arguments'}
        $degraded=Invoke-Plan '-r --capacity 3' $true $compatibilityRoot
        if ($degraded.notApplied[0].reason -ne 'invalidValue') { throw 'Old Launcher capacity fallback was not reported' }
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
    # Exercise the actual detached-process helper in Windows PowerShell 5.1 with
    # the invalid LIB environment that previously aborted Add-Type compilation.
    # The child only sleeps; no receiver, installation or persistent setting is used.
    $environmentRoot=Join-Path ([IO.Path]::GetTempPath()) ('nearcast-launch-environment-'+[guid]::NewGuid().ToString('N'))
    try {
        New-Item -ItemType Directory -Path $environmentRoot|Out-Null
        $validLib=Join-Path $environmentRoot 'existing SDK lib';New-Item -ItemType Directory -Path $validLib|Out-Null
        $ast=[Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot 'Run-NearCast.ps1'),[ref]$null,[ref]$null)
        $helper=$ast.Find({param($node)$node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Start-DetachedNearCast'},$false)
        if(!$helper){throw 'Missing detached process helper'}
        [IO.File]::WriteAllText((Join-Path $environmentRoot 'child.ps1'),
            '[IO.File]::WriteAllText((Join-Path $PSScriptRoot ''child-started.txt''),''passed''); Start-Sleep -Seconds 2',
            [Text.UTF8Encoding]::new($false))
        $testScript=Join-Path $environmentRoot 'environment-test.ps1'
        $testSource=@'
$ErrorActionPreference='Stop'
$expected=[Environment]::GetEnvironmentVariable('LIB','Process')
$start=[Diagnostics.ProcessStartInfo]::new((Join-Path $PSHOME 'powershell.exe'))
$start.UseShellExecute=$false;$start.CreateNoWindow=$true
$start.WorkingDirectory=$PSScriptRoot
$start.Arguments='-NoProfile -File "'+(Join-Path $PSScriptRoot 'child.ps1')+'"'
$child=Start-DetachedNearCast $start
if([Environment]::GetEnvironmentVariable('LIB','Process') -cne $expected){throw 'Caller LIB was changed'}
if(!$child.WaitForExit(15000) -or !(Test-Path -LiteralPath (Join-Path $PSScriptRoot 'child-started.txt'))){throw 'Detached child failed'}
'detached helper passed'
'@
        [IO.File]::WriteAllText($testScript,($helper.Extent.Text+"`n"+$testSource),[Text.UTF8Encoding]::new($false))
        $start=[Diagnostics.ProcessStartInfo]::new((Join-Path $env:WINDIR 'System32/WindowsPowerShell/v1.0/powershell.exe'))
        $start.UseShellExecute=$false;$start.CreateNoWindow=$true;$start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true
        $start.Arguments='-NoProfile -File "'+$testScript+'"'
        $start.EnvironmentVariables['LIB']=(Join-Path $environmentRoot 'missing SDK lib')+';'+$validLib
        $process=[Diagnostics.Process]::Start($start);$output=$process.StandardOutput.ReadToEnd();$errors=$process.StandardError.ReadToEnd();$process.WaitForExit()
        if($process.ExitCode -ne 0 -or !$output.Contains('detached helper passed') -or $errors){throw "Inherited compiler environment regression: $output $errors"}
    } finally {
        $resolved=[IO.Path]::GetFullPath($environmentRoot)
        if($resolved.StartsWith([IO.Path]::GetFullPath([IO.Path]::GetTempPath()),[StringComparison]::OrdinalIgnoreCase) -and [IO.Path]::GetFileName($resolved).StartsWith('nearcast-launch-environment-') -and (Test-Path -LiteralPath $resolved)){Remove-Item -LiteralPath $resolved -Recurse -Force}
    }
    Write-Output 'Launcher adapter startup and compatibility checks passed.'
}

if ($Executable) {
    $settingsRoot=Join-Path ([IO.Path]::GetTempPath()) ('nearcast-launch-preferences-'+[guid]::NewGuid().ToString('N'))
    $settingsFile=Join-Path $settingsRoot 'receiver-settings.json'
    foreach($debugEnabled in @($false,$true)) {
        $debugProbe=[Diagnostics.ProcessStartInfo]::new([IO.Path]::GetFullPath($Executable))
        $debugProbe.UseShellExecute=$false;$debugProbe.CreateNoWindow=$true;$debugProbe.RedirectStandardOutput=$true;$debugProbe.RedirectStandardError=$true
        $debugProbe.Arguments='--launch-check --protocols webcast --capacity 4'+$(if($debugEnabled){' --internal-debug'}else{''})
        $debugProbe.EnvironmentVariables['NEARCAST_RX_SETTINGS_FILE']=$settingsFile
        $debugProcess=[Diagnostics.Process]::Start($debugProbe);$debugJson=$debugProcess.StandardOutput.ReadToEnd();$debugErrors=$debugProcess.StandardError.ReadToEnd();$debugProcess.WaitForExit()
        if($debugProcess.ExitCode){throw "Internal debug launch check failed: $debugErrors"}
        $debugActual=$debugJson|ConvertFrom-Json
        if($debugActual.internalDebug -ne $debugEnabled -or $debugActual.runtimeInitialized -or $debugActual.startup.capacity -ne 4 -or ($debugActual.startup.enabledProtocols -join ',') -ne 'webcast' -or $debugActual.ignoredOptions.Count){throw 'Internal debug flag must not alter protocols/capacity or initialize the receiver'}
        if($debugActual.startup.topBarTrigger -ne 'canvas-click' -or $debugActual.startup.topBarShowDebug -ne $debugEnabled){throw 'Internal debug window defaults drifted'}
    }
    $start=[Diagnostics.ProcessStartInfo]::new([IO.Path]::GetFullPath($Executable));$start.UseShellExecute=$false;$start.CreateNoWindow=$true;$start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true
    $start.EnvironmentVariables['NEARCAST_RX_SETTINGS_FILE']=$settingsFile
    $start.Arguments='--launch-check'
    $process=[Diagnostics.Process]::Start($start);$json=$process.StandardOutput.ReadToEnd();$errors=$process.StandardError.ReadToEnd();$process.WaitForExit()
    if($process.ExitCode){throw "Non-launch EXE defaults probe failed: $errors"}
    $actual=$json|ConvertFrom-Json
    if($actual.controlPort -ne $contract.defaults.controlPort -or $actual.controlBindAddress -cne '127.0.0.1'){
        throw 'Control endpoint defaults drifted from the machine contract'
    }
    foreach($pair in @(@('layoutMode','layoutMode'),@('capacity','capacity'),@('contentAdaptation','contentAdaptation'),@('audioControlMode','audioControl'),@('audioMixMode','audioMix'),@('profileHint','profile'))) {if($actual.startup.($pair[0]) -ne $contract.defaults.($pair[1])){throw 'Machine contract drifted from EXE defaults'}}
    foreach($pair in @(@('presentationAutoEnter','autoEnter'),@('presentationMode','mode'),@('presentationSidebar','sidebar'),@('presentationAudioFollow','audioFollow'),@('presentationFocusOnDoubleClick','focusOnDoubleClick'),@('presentationGridOnDoubleClick','gridOnDoubleClick'))) {if($actual.startup.($pair[0]) -ne $contract.defaults.presentation.($pair[1])){throw 'Presentation launch contract default drift'}}
    foreach($setting in $contract.defaults.window.PSObject.Properties) {
        if($actual.startup.($setting.Name) -ne $setting.Value){throw "Window launch contract default drift: $($setting.Name)"}
    }
    if((($actual.startup.enabledProtocols|Sort-Object) -join ',') -ne (($contract.defaults.protocols|Sort-Object) -join ',') -or
        !$actual.settingsPersistence -or $actual.runtimeInitialized -or $actual.settingsStorageState -ne 'absent' -or
        $actual.airplayAuthentication -ne 'none' -or $actual.airplayName -notmatch '^nearcast-[0-9a-z]{4}$' -or
        (Test-Path -LiteralPath $settingsRoot)){throw 'Fresh default or read-only startup probe contract violated'}
    $start.Arguments='--launch-check --source all --video-backend source-reader --video-format h264 --video-fps 0 --preview-sink default --hid-vid 0x0581 --hid-pid 0x2582 --hid-flow-mode conservative --airplay-video-sink d3d11videosink --airplay-ws-port 0 --airplay-debug --capacity 3 --airplay-password'
    $process=[Diagnostics.Process]::Start($start);$json=$process.StandardOutput.ReadToEnd();$errors=$process.StandardError.ReadToEnd();$process.WaitForExit()
    if($process.ExitCode){throw "Historical unified argument probe failed: $errors"}
    $actual=$json|ConvertFrom-Json
    if (!$actual.valid -or $actual.startup.capacity -ne 1 -or $actual.airplayAuthentication -ne 'randomPerConnection' -or $actual.runtimeInitialized) { throw 'Historical argument fallback or password behavior is incorrect' }
    foreach($name in @('--source','--video-backend','--hid-vid','--airplay-video-sink','--capacity')) {
        if (@($actual.ignoredOptions | Where-Object { $_.option -eq $name }).Count -ne 1) { throw "Missing non-applied outcome for $name" }
    }
    $start.Arguments='--launch-check --video-backend source-reader --profile legacy'
    $process=[Diagnostics.Process]::Start($start);$json=$process.StandardOutput.ReadToEnd();$errors=$process.StandardError.ReadToEnd();$process.WaitForExit()
    if($process.ExitCode){throw "Legacy argument probe failed: $errors"}
    $actual=$json|ConvertFrom-Json
    if($actual.profile -ne 'legacy' -or @($actual.ignoredOptions | Where-Object { $_.option -eq '--video-backend' }).Count) { throw 'Legacy arguments were incorrectly suppressed' }
    $start.Arguments='--launch-check --capacity --airplay-password --control-port 0 --control-bind invalid-address'
    $process=[Diagnostics.Process]::Start($start);$json=$process.StandardOutput.ReadToEnd();$errors=$process.StandardError.ReadToEnd();$process.WaitForExit()
    if($process.ExitCode){throw "Missing optional value probe failed: $errors"}
    $actual=$json|ConvertFrom-Json
    if($actual.startup.capacity -ne 1 -or $actual.airplayAuthentication -ne 'randomPerConnection' -or @($actual.ignoredOptions | Where-Object { $_.option -eq '--capacity' -and $_.reason -eq 'missingValue' }).Count -ne 1 -or @($actual.ignoredOptions | Where-Object { $_.option -eq '--control-port' -and $_.reason -eq 'invalidValue' }).Count -ne 1 -or @($actual.ignoredOptions | Where-Object { $_.option -eq '--control-bind' -and $_.reason -eq 'invalidValue' -and $_.fallback -eq 'local' }).Count -ne 1) { throw 'Missing value or control fallback was not reported correctly' }
    $start.Arguments='--launch-check --settings-file --airplay-password'
    $process=[Diagnostics.Process]::Start($start);$json=$process.StandardOutput.ReadToEnd();$errors=$process.StandardError.ReadToEnd();$process.WaitForExit()
    if($process.ExitCode){throw "Missing retired setting value probe failed: $errors"}
    $actual=$json|ConvertFrom-Json
    if($actual.airplayAuthentication -ne 'randomPerConnection' -or @($actual.ignoredOptions | Where-Object { $_.option -eq '--settings-file' -and $_.reason -eq 'missingValue' }).Count -ne 1) { throw 'Missing retired setting swallowed the required password flag' }
    $start.Arguments='--launch-check --hid-video-frame-rate 0'
    $process=[Diagnostics.Process]::Start($start);$json=$process.StandardOutput.ReadToEnd();$errors=$process.StandardError.ReadToEnd();$process.WaitForExit()
    if($process.ExitCode){throw "Unified obsolete frame rate argument probe failed: $errors"}
    $actual=$json|ConvertFrom-Json
    if(!$actual.valid -or $actual.runtimeInitialized -or @($actual.ignoredOptions | Where-Object { $_.option -eq '--hid-video-frame-rate' -and $_.reason -eq 'unsupportedByUnified' }).Count -ne 1) { throw 'Unified must report the ignored legacy frame rate without starting services' }
    $start.Arguments='--launch-check --airplay-password 1234'
    $process=[Diagnostics.Process]::Start($start);$json=$process.StandardOutput.ReadToEnd();$errors=$process.StandardError.ReadToEnd();$process.WaitForExit()
    if($process.ExitCode -eq 0 -or ($json|ConvertFrom-Json).valid) { throw 'An unsupported fixed password must not silently become unauthenticated' }
    New-Item -ItemType Directory -Path $settingsRoot | Out-Null
    try {
        $seed='{"settingsSchemaVersion":4,"storeRevision":"7","overrides":{"capacity":4,"enabledProtocols":["webcast"],"airplayName":"Saved Room","airplayRandomPassword":true,"controlPort":18724,"controlListenOnLan":true}}'
        [IO.File]::WriteAllText($settingsFile,$seed,[Text.UTF8Encoding]::new($false))
        foreach($probe in @(
            @{arguments='--launch-check';capacity=4;protocols='webcast';name='Saved Room';port=18724;bind='0.0.0.0'},
            @{arguments='--launch-check --capacity 3';capacity=4;protocols='webcast';name='Saved Room';port=18724;bind='0.0.0.0'},
            @{arguments='--launch-check --presentation-capacity 2 --protocols "hid,airplay" --airplay-name "Override Room" --control-bind local --control-port 7020';capacity=2;protocols='airplay,hid';name='Override Room';port=7020;bind='127.0.0.1'}
        )){
            $start.Arguments=$probe.arguments
            $process=[Diagnostics.Process]::Start($start);$json=$process.StandardOutput.ReadToEnd();$errors=$process.StandardError.ReadToEnd();$process.WaitForExit()
            if($process.ExitCode){throw "Saved startup probe failed: $errors"}
            $actual=$json|ConvertFrom-Json
            if($actual.startup.capacity -ne $probe.capacity -or ($actual.startup.enabledProtocols -join ',') -ne $probe.protocols -or
                $actual.airplayName -ne $probe.name -or $actual.airplayAuthentication -ne 'randomPerConnection' -or
                $actual.settingsStorageState -ne 'loaded' -or $actual.controlPort -ne $probe.port -or
                $actual.controlBindAddress -cne $probe.bind){throw 'Saved/default/explicit startup priority is incorrect'}
        }
        if([IO.File]::ReadAllText($settingsFile) -cne $seed -or (Test-Path -LiteralPath ($settingsFile+'.lock'))){
            throw 'A launch probe modified the file or acquired a writer lease'
        }
    } finally {
        if(Test-Path -LiteralPath $settingsFile){Remove-Item -LiteralPath $settingsFile}
        Remove-Item -LiteralPath $settingsRoot
    }
    Write-Output 'Receiver EXE startup defaults, overrides, and read-only probes passed.'
}
