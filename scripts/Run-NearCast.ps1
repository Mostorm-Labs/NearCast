# Stable BAT arguments arrive as data through PowerShell -File, never Invoke-Expression.
# Deliberately no named param binder: unknown future switches must reach our parser.
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$launchArguments = @($args)
function Get-LaunchFileHash([string]$Path) {
    $hash=[Security.Cryptography.SHA256]::Create();$stream=[IO.File]::OpenRead($Path)
    try { return [BitConverter]::ToString($hash.ComputeHash($stream)).Replace('-','').ToLowerInvariant() }
    finally { $stream.Dispose();$hash.Dispose() }
}
function Set-LaunchRuntimeEnvironment($Start,[string]$Root) {
    $paths=@('runtime/gstreamer/bin','runtime/vcpkg/bin','runtime/dnssd/Bin','runtime/webview2')|ForEach-Object{Join-Path $Root $_}|Where-Object{[IO.Directory]::Exists($_)}
    $Start.EnvironmentVariables['PATH']=(@($paths)+@($Start.EnvironmentVariables['PATH'])) -join ';'
}
function Start-DetachedNearCast($Start) {
    # Do not let the long-lived receiver inherit the caller's redirected pipes.
    # Otherwise Launcher can wait forever for EOF after PowerShell has exited.
    Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Collections;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class NearCastDetachedStart {
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] struct SI {
        public int cb; public string reserved,desktop,title;
        public int x,y,w,h,xChars,yChars,fill,flags;
        public short show,reservedBytes; public IntPtr reservedPtr,input,output,error;
    }
    [StructLayout(LayoutKind.Sequential)] struct PI { public IntPtr process,thread; public int pid,tid; }
    [DllImport("kernel32.dll",CharSet=CharSet.Unicode,SetLastError=true)]
    static extern bool CreateProcess(string app,StringBuilder cmd,IntPtr pa,IntPtr ta,bool inherit,uint flags,IntPtr env,string dir,ref SI si,out PI pi);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    public static int Start(string app,string arguments,string directory,System.Collections.Specialized.StringDictionary variables) {
        List<string> names=new List<string>();foreach(DictionaryEntry pair in variables) names.Add((string)pair.Key);
        names.Sort(StringComparer.OrdinalIgnoreCase);StringBuilder block=new StringBuilder();
        foreach(string name in names) block.Append(name).Append('=').Append(variables[name]).Append('\0');block.Append('\0');
        IntPtr environment=Marshal.StringToHGlobalUni(block.ToString());
        try {
            SI startup=new SI();startup.cb=Marshal.SizeOf(typeof(SI));startup.flags=1;startup.show=0;
            PI result;
            if(!CreateProcess(app,new StringBuilder("\""+app+"\" "+arguments),IntPtr.Zero,IntPtr.Zero,false,0x08000400,environment,directory,ref startup,out result))
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
            CloseHandle(result.thread);CloseHandle(result.process);return result.pid;
        } finally {Marshal.FreeHGlobal(environment);}
    }
}
'@
    $id=[NearCastDetachedStart]::Start($Start.FileName,$Start.Arguments,$Start.WorkingDirectory,$Start.EnvironmentVariables)
    return [Diagnostics.Process]::GetProcessById($id)
}
function Quote-NativeArgument([string]$value) {
    if ($value.Length -gt 0 -and $value -notmatch '[\s"]') { return $value }
    return '"' + ([regex]::Replace(([regex]::Replace($value, '(\\*)"', '$1$1\"')), '(\\+)$', '$1$1')) + '"'
}
function New-NearCastLaunchPlan {
    param([string[]]$Arguments, $Contract, [string]$DefaultTarget)
    $known = @{}
    foreach ($definition in $Contract.options) {
        $known[$definition.name] = $definition
        foreach ($alias in $definition.aliases) { $known[$alias] = $definition }
    }
    $forward = [Collections.Generic.List[string]]::new()
    $ignored = [Collections.Generic.List[object]]::new()
    $profile = 'unified'; $target = $DefaultTarget; $dry = $false; $help = $false; $debug = $false
    for ($i=0; $i -lt $Arguments.Count; ++$i) {
        $token = $Arguments[$i]
        if ($token.IndexOfAny([char[]]@([char]0,[char]10,[char]13)) -ge 0) { throw 'Arguments cannot contain NUL or newlines.' }
        $parts = ($token -split '=',2); $key = $parts[0].ToLowerInvariant(); $inline = $parts.Count -eq 2
        if ($key -in @('-h','--help','/?')) { $help=$true; continue }
        if ($key -eq '--dry-run') { $dry=$true; continue }
        if ($key -eq '-r') { continue }
        if ($key -eq '-d') { $debug=$true; continue }
        if ($key -in @('-legacy','-unified')) { $profile=$key.Substring(1); continue }
        if ($key -in @('-path','--path')) {
            if ($inline) { $target=$parts[1] } elseif (++$i -lt $Arguments.Count) { $target=$Arguments[$i] } else { throw 'Missing -path value.' }
            if ([string]::IsNullOrWhiteSpace($target)) { throw 'Empty -path value.' }; continue
        }
        if (!$known.ContainsKey($key)) {
            # Unknown option arity cannot be inferred; never swallow another switch.
            if ($key.StartsWith('-')) { $ignored.Add([ordered]@{option=$key;reason='unknownOption';applied=$false}) } else { $ignored.Add([ordered]@{option='<positional>';reason='unattachedArgument';applied=$false}) }
            if (!$inline -and $i+1 -lt $Arguments.Count -and !$Arguments[$i+1].StartsWith('-')) { ++$i }
            continue
        }
        $d=$known[$key]; $value=$null
        if ($d.arity -eq 1) {
            if ($inline) { $value=$parts[1] } elseif ($i+1 -lt $Arguments.Count -and !$Arguments[$i+1].StartsWith('--')) { $value=$Arguments[++$i] } else { throw "Missing value for $key." }
            if ([string]::IsNullOrWhiteSpace($value)) { throw "Empty value for $key." }
        } elseif ($d.arity -eq 'optional') {
            if ($inline) { $value=$parts[1] } elseif ($i+1 -lt $Arguments.Count -and !$Arguments[$i+1].StartsWith('-')) { $value=$Arguments[++$i] }
        } elseif ($inline) { throw "$key is a switch and does not accept a value." }
        if ($d.retired -and $d.choices -and $value -cnotin $d.choices) { throw "Invalid value for $key." }; if ($d.retired) { $ignored.Add([ordered]@{option=$d.name;reason=$(if($d.retiredReason){$d.retiredReason}else{'receiverPersistenceRemoved'});applied=$false}); continue }
        if ($d.choices -and $value -cnotin $d.choices) { throw "Invalid value for $key. Allowed: $($d.choices -join ',')." }
        if ($d.kind -eq 'protocols') {
            $list=@($value.Split(',')); $unique=@($list | Select-Object -Unique)
            if ($unique.Count -ne $list.Count -or ($list | Where-Object { $_ -cnotin @('hid','airplay','webcast','none') }) -or ($list -contains 'none' -and $list.Count -ne 1)) { throw 'Invalid --protocols list.' }
        }
        if ($d.kind -eq 'port') { $number=0; if (![int]::TryParse($value,[ref]$number) -or $number -lt 1 -or $number -gt 65535) { throw 'Invalid --control-port (1-65535).' } }
        if ($d.kind -eq 'bind') { $address=$null; if ($value -notin @('local','localhost','loopback','lan','any','all') -and ![Net.IPAddress]::TryParse($value,[ref]$address)) { throw 'Invalid --control-bind address.' } }
        if ($d.name -eq '--airplay-password' -and $i+1 -lt $Arguments.Count -and !$Arguments[$i+1].StartsWith('-')) { throw '--airplay-password requests a random password and takes no value.' }
        if ($d.name -eq '--profile') { $profile=$value; continue }
        $forward.Add($d.name); if ($null -ne $value) { $forward.Add($value) }
    }
    if ($debug -and $profile -ne 'legacy') { throw '-d requires -legacy.' }
    foreach ($d in $Contract.options) {
        if ($d.profiles -and $profile -notin $d.profiles -and $forward.Contains($d.name)) {
            if($d.requiredBehavior){throw "$($d.name) is unsupported by $profile; required behavior cannot be applied."}
            while(($index=$forward.IndexOf($d.name)) -ge 0){$forward.RemoveAt($index);if($d.arity -eq 1){$forward.RemoveAt($index)}}
            $ignored.Add([ordered]@{option=$d.name;reason='unsupportedByProfile';applied=$false})
        }
    }
    if ($profile -eq 'legacy') { $forward.Insert(0,'legacy'); $forward.Insert(0,'--profile') }
    if ($debug) { $forward.Add('--debug'); $forward.Add('--hid-media-diagnostics'); if(!$forward.Contains('--log')){$forward.Add('--log')} }
    return [pscustomobject]@{target=$target;profile=$profile;arguments=$forward.ToArray();notApplied=$ignored.ToArray();dryRun=$dry;help=$help}
}

try {
    $contract=Get-Content -LiteralPath (Join-Path $PSScriptRoot 'nearcast-launch-contract.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($env:NEARCAST_GUI_USER_ARGS_FILE) { $launchArguments += @(Get-Content -LiteralPath $env:NEARCAST_GUI_USER_ARGS_FILE -Encoding UTF8) }
    $programRoot=if($env:ProgramW6432){$env:ProgramW6432}else{$env:ProgramFiles}
    $defaultTarget=if($env:NEARCAST_GUI_TARGET_PATH){$env:NEARCAST_GUI_TARGET_PATH}else{Join-Path $programRoot 'NearCast'}
    $plan=New-NearCastLaunchPlan -Arguments $launchArguments -Contract $contract -DefaultTarget $defaultTarget
    if ($plan.help) {
        Write-Output 'Run-NearCast.bat -r [-path <dir|exe>] [--airplay-password] [--airplay-name <name>] [--capacity 1|2|4|9|16] [--protocols hid,airplay,webcast]'
        Write-Output 'Defaults come from EXE: Unified, HID+AirPlay, capacity 1; no receiver settings persistence. See STARTUP_CONTRACT.md. --dry-run never launches.'
        exit 0
    }
    $target=[IO.Path]::GetFullPath($plan.target)
    $exe=if([IO.Path]::GetExtension($target) -ieq '.exe'){$target}else{Join-Path $target 'nearcast.exe'}
    $report=[ordered]@{schemaVersion=1;launchApiVersion=$contract.launchApiVersion;status='prepared';executable=$exe;profile=$plan.profile;notApplied=@($plan.notApplied);configurationVerified=$false;servicesReady=$false}
    foreach($item in $plan.notApplied){ Write-Warning "Not applied: $($item.option) ($($item.reason))" }
    if ($plan.dryRun) { $report.status='dryRun';$redacted=@($plan.arguments);for($j=0;$j+1 -lt $redacted.Count;$j++){if($redacted[$j] -eq '--airplay-pin' -and !$redacted[$j+1].StartsWith('-')){$redacted[$j+1]='<redacted>'}};$report.forwardedArguments=$redacted;$report.defaults=$contract.defaults;Write-Output ($report|ConvertTo-Json -Depth 12 -Compress);exit 0 }
    if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw "nearcast.exe was not found: $exe" }
    # Do not try a new probe switch against an old binary: old binaries can
    # ignore unknown switches and start a real receiver instead.
    $exeRoot=Split-Path -Parent $exe
    $receiptPath=Join-Path $exeRoot 'nearcast-launch-package.json'
    if(!(Test-Path -LiteralPath $receiptPath)){throw 'Target has no matching launch package. Use its own versioned Run-NearCast.bat or install the complete package.'}
    $receipt=Get-Content -LiteralPath $receiptPath -Raw -Encoding UTF8|ConvertFrom-Json
    if(!$receipt.executableSha256 -or (Get-LaunchFileHash $exe) -ine $receipt.executableSha256){throw 'Target EXE differs from the launch package receipt.'}
    $receiptNames=@('Run-NearCast.bat','Run-NearCast.ps1','Run-nearcast-Diagnostics.ps1','nearcast-launch-contract.json','STARTUP_CONTRACT.md')
    if(@($receipt.files.PSObject.Properties).Count -ne $receiptNames.Count){throw 'Unexpected launch receipt file list.'}
    foreach($entry in $receipt.files.PSObject.Properties){
        if($entry.Name -cnotin $receiptNames -or (Get-LaunchFileHash (Join-Path $exeRoot $entry.Name)) -ine $entry.Value){throw 'Target launch package hash mismatch.'}
    }
    if((Get-LaunchFileHash $PSCommandPath) -ine $receipt.files.'Run-NearCast.ps1'){throw 'Use the target version matching runner, not scripts from another version.'}
    # This probe is only used by the co-versioned runner/EXE that declares it.
    $start=[Diagnostics.ProcessStartInfo]::new($exe)
    $start.UseShellExecute=$false;$start.CreateNoWindow=$true;$start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true
    Set-LaunchRuntimeEnvironment $start $exeRoot
    $start.StandardOutputEncoding=[Text.Encoding]::UTF8
    $start.Arguments=(@('--launch-check')+@($plan.arguments) | ForEach-Object { Quote-NativeArgument $_ }) -join ' '
    $probe=[Diagnostics.Process]::Start($start)
    $output=$probe.StandardOutput.ReadToEnd();$errors=$probe.StandardError.ReadToEnd();$probe.WaitForExit()
    if($probe.ExitCode -ne 0){throw "NearCast rejected startup parameters (exit $($probe.ExitCode)). $errors"}
    $checked=$output|ConvertFrom-Json
    if(!$checked.valid -or $checked.runtimeInitialized){throw 'Invalid non-launch configuration response.'}
    $report.configurationVerified=($plan.profile -eq 'unified');if($plan.profile -eq 'legacy'){Write-Warning 'Legacy activation/defaults are unverified.'};$report.startup=$checked.startup;$report.airplayAuthentication=$checked.airplayAuthentication
    $report.notApplied+=@($checked.ignoredOptions)
    foreach($item in $checked.ignoredOptions){Write-Warning "Not applied by EXE: $($item.option) ($($item.reason))"}
    $resultPath=if($env:NEARCAST_LAUNCH_RESULT_PATH){$env:NEARCAST_LAUNCH_RESULT_PATH}else{Join-Path $env:TEMP ('nearcast-launch-'+[guid]::NewGuid().ToString('N')+'.json')}
    [IO.File]::WriteAllText($resultPath,($report|ConvertTo-Json -Depth 12),[Text.UTF8Encoding]::new($false))
    if ($plan.profile -eq 'legacy' -and $launchArguments -contains '-d') {
        & (Join-Path $PSScriptRoot 'Run-nearcast-Diagnostics.ps1') -ExePath $exe -AppArgs $plan.arguments
        exit $LASTEXITCODE
    }
    $startupPath=$resultPath+'.'+[guid]::NewGuid().ToString('N')+'.startup'
    if(Test-Path -LiteralPath $startupPath){throw 'Startup result path is already occupied.'}
    $start=[Diagnostics.ProcessStartInfo]::new($exe)
    $start.UseShellExecute=$false;$start.CreateNoWindow=$true;$start.WindowStyle=[Diagnostics.ProcessWindowStyle]::Hidden
    $start.WorkingDirectory=Split-Path -Parent $exe
    Set-LaunchRuntimeEnvironment $start $exeRoot
    $start.Arguments=(@($plan.arguments)|ForEach-Object{Quote-NativeArgument $_}) -join ' '
    $start.EnvironmentVariables['NEARCAST_STARTUP_RESULT_PATH']=$startupPath
    $process=Start-DetachedNearCast $start
    Write-Output ("process created: pid={0}" -f $process.Id)
    $report.pid=$process.Id;$report.birthUtc=$process.StartTime.ToUniversalTime().ToString('O');$report.status='processStarted'
    if($plan.profile -eq 'unified') {
        $deadline=[DateTime]::UtcNow.AddSeconds(25)
        while(!(Test-Path -LiteralPath $startupPath) -and !$process.HasExited -and [DateTime]::UtcNow -lt $deadline){Start-Sleep -Milliseconds 100}
        if(Test-Path -LiteralPath $startupPath){
            $actual=Get-Content -LiteralPath $startupPath -Raw -Encoding UTF8|ConvertFrom-Json
            $report.status=$actual.status;$report.runtimeInstanceId=$actual.runtimeInstanceId;$report.controlPort=$actual.controlPort;$report.controlBindAddress=$actual.controlBindAddress
            $report.startup=$actual.configured;$report.applied=$actual.applied;$report.airplayName=$actual.airplayName
        } else {$report.status=if($process.HasExited){'processExited'}else{'startupUnconfirmed'}}
    }
    [IO.File]::WriteAllText($resultPath,($report|ConvertTo-Json -Depth 12),[Text.UTF8Encoding]::new($false))
    if($report.status -in @('processExited','startupUnconfirmed')){throw "Startup not confirmed; result: $resultPath. No recovery or restart was attempted."}
    Write-Output "NEARCAST_LAUNCH_RESULT_PATH=$resultPath"
    exit 0
} catch {
    [Console]::Error.WriteLine('NearCast launch failed: '+$_.Exception.Message)
    exit 2
}
