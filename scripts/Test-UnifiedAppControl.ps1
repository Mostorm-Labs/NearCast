param([Parameter(Mandatory=$true)][string]$Executable,[Parameter(Mandatory=$true)][string]$EvidenceDirectory,
  [switch]$LegacyPresentationAliases,[switch]$ExplicitStartupOverrides,[switch]$UsePackagedRunner,[switch]$SkipWindowRaise)
$ErrorActionPreference='Stop'
$Executable=[System.IO.Path]::GetFullPath($Executable).Replace([char]'/',[char]'\')
Add-Type -TypeDefinition @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class NearCastOwnedWindowClose {
  public delegate bool EnumProc(IntPtr h, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr p);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h,out uint pid);
  [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr h,StringBuilder s,int n);
  [DllImport("user32.dll")] static extern bool PostMessage(IntPtr h,uint m,IntPtr w,IntPtr l);
  [DllImport("kernel32.dll",SetLastError=true)] static extern bool GetExitCodeProcess(IntPtr handle,out uint code);
  public static uint ExitCode(IntPtr handle) {uint code;if(!GetExitCodeProcess(handle,out code))throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());return code;}
  // WM_CLOSE hides the new background receiver. The native Exit command
  // (PresentationExitCommand) is the explicit, coordinated shutdown path.
  public static bool Close(int ownedPid) {bool posted=false;EnumWindows((h,p)=>{uint id;GetWindowThreadProcessId(h,out id);if(id==(uint)ownedPid){var s=new StringBuilder(256);GetClassName(h,s,256);if(s.ToString()=="NearCastUnifiedPresentationHost")posted=PostMessage(h,0x111,new IntPtr(0xC002),IntPtr.Zero);}return true;},IntPtr.Zero);return posted;}
}
"@
$directory=Join-Path $EvidenceDirectory ('formal-app-'+[guid]::NewGuid().ToString())
New-Item -ItemType Directory -Path $directory | Out-Null
$listener=[System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback,0);$listener.Start();$port=$listener.LocalEndpoint.Port;$listener.Stop()
$start=[System.Diagnostics.ProcessStartInfo]::new($Executable)
$start.UseShellExecute=$false;$start.CreateNoWindow=$true;$start.WindowStyle=[System.Diagnostics.ProcessWindowStyle]::Normal
$start.WorkingDirectory=$directory
$settingsFile=Join-Path $directory 'receiver-settings.json'
$start.Environment['NEARCAST_RX_SETTINGS_FILE']=$settingsFile
$prefix=if($LegacyPresentationAliases){'--presentation-'}else{'--'}
foreach($argument in @(($prefix+'profile'),'unified',($prefix+'protocols'),'none',($prefix+'settings-file'),(Join-Path $directory 'settings.json'),'--control-port',[string]$port)){$start.ArgumentList.Add($argument)}
if($ExplicitStartupOverrides){
  foreach($argument in @(($prefix+'capacity'),'2',($prefix+'layout'),'fixed',($prefix+'audio-control'),'automatic',($prefix+'audio-mix'),'mix',
      '--airplay-name','Settings test room','--airplay-password')){$start.ArgumentList.Add($argument)}
}
$start.Environment['GST_REGISTRY_1_0']=Join-Path $directory 'registry.bin'
$start.Environment['GST_REGISTRY']=Join-Path $directory 'registry.bin'
$start.Environment['WEBVIEW2_USER_DATA_FOLDER']=Join-Path $directory 'webview'
$start.Environment['NEARCAST_WEBVIEW_PROFILE_ROOT']=Join-Path $directory 'webview'
if($UsePackagedRunner){
  $argumentsFile=Join-Path $directory 'launcher-input.txt';[IO.File]::WriteAllLines($argumentsFile,@($start.ArgumentList),[Text.UTF8Encoding]::new($false))
  $resultFile=Join-Path $directory 'launcher-result.json'
  $start.FileName=(Get-Command powershell.exe).Source;$start.ArgumentList.Clear()
  foreach($argument in @('-NoProfile','-ExecutionPolicy','Bypass','-File',(Join-Path (Split-Path -Parent $Executable) 'Run-NearCast.ps1'),'-r')){$start.ArgumentList.Add($argument)}
  $start.Environment['NEARCAST_GUI_TARGET_PATH']=$Executable;$start.Environment['NEARCAST_GUI_USER_ARGS_FILE']=$argumentsFile;$start.Environment['NEARCAST_LAUNCH_RESULT_PATH']=$resultFile
  $start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true;$start.StandardOutputEncoding=[Text.Encoding]::UTF8
  $launcher=[Diagnostics.Process]::Start($start);$outTask=$launcher.StandardOutput.ReadToEndAsync();$errTask=$launcher.StandardError.ReadToEndAsync()
  if(!$launcher.WaitForExit(35000)){throw 'Packaged runner did not finish within its startup deadline'}
  if(!$outTask.Wait(2000) -or !$errTask.Wait(2000)){throw 'Receiver inherited Launcher pipes; EOF must not depend on receiver exit'}
  $stdout=$outTask.Result;$stderr=$errTask.Result
  if($launcher.ExitCode -ne 0){throw "Packaged runner failed: $stdout $stderr"}
  $launchResult=Get-Content -LiteralPath $resultFile -Raw -Encoding UTF8|ConvertFrom-Json -AsHashtable
  if($launchResult.status -ne 'controlReady' -or !$launchResult.configurationVerified -or $launchResult.servicesReady){throw 'Packaged runner must distinguish control startup from media readiness'}
  $process=[Diagnostics.Process]::GetProcessById($launchResult.pid)
  if($process.MainModule.FileName -ne $Executable -or $process.StartTime.ToUniversalTime() -ne ([DateTime]$launchResult.birthUtc).ToUniversalTime()){throw 'Startup handshake process identity mismatch'}
}else{$process=[System.Diagnostics.Process]::Start($start)}
$ownedStart=$process.StartTime.ToUniversalTime();$ownedHandle=$process.Handle;$socket=$null
$report=[ordered]@{exe=$Executable;pid=$process.Id;birthUtc=$ownedStart.ToString('O');port=$port;dataDirectory=$directory;legacyAliases=[bool]$LegacyPresentationAliases;explicitStartupOverrides=[bool]$ExplicitStartupOverrides;tests=@()}
function Receive-Json {
  $buffer=[byte[]]::new(2097152);$memory=[System.IO.MemoryStream]::new()
  do{$token=[System.Threading.CancellationTokenSource]::new(8000);try{$chunk=$socket.ReceiveAsync([ArraySegment[byte]]::new($buffer),$token.Token).GetAwaiter().GetResult();$memory.Write($buffer,0,$chunk.Count)}finally{$token.Dispose()}}while(!$chunk.EndOfMessage)
  return [System.Text.Encoding]::UTF8.GetString($memory.ToArray()) | ConvertFrom-Json -AsHashtable
}
function Send-Json($value) {
  $bytes=[System.Text.Encoding]::UTF8.GetBytes(($value|ConvertTo-Json -Depth 50 -Compress))
  $socket.SendAsync([ArraySegment[byte]]::new($bytes),[System.Net.WebSockets.WebSocketMessageType]::Text,$true,[System.Threading.CancellationToken]::None).GetAwaiter().GetResult() | Out-Null
}
$script:request=0
function Call($method,$params,$expectFailure=$false) {
  $script:request++;$id=$script:request
  Send-Json @{sid=$script:sid;op=7;d=@{id=$id;method=$method;params=$params}}
  do{$reply=Receive-Json}while($reply.op -ne 8 -or $reply.d.id -ne $id)
  if($expectFailure){if($reply.d.status.ok){throw "$method unexpectedly succeeded"};return $reply.d}
  if(!$reply.d.status.ok){throw "$method failed: $($reply.d.status.code)"};return $reply.d.result
}
try {
  $deadline=[DateTime]::UtcNow.AddSeconds(30)
  do {
    if($process.HasExited){throw "Isolated App exited before control endpoint: $($process.ExitCode)"}
    $probe=[System.Net.Sockets.TcpClient]::new();try{$probe.Connect('127.0.0.1',$port);$ready=$true}catch{$ready=$false}finally{$probe.Dispose()}
    if(!$ready){Start-Sleep -Milliseconds 100}
  }while(!$ready -and [DateTime]::UtcNow -lt $deadline)
  if(!$ready){throw 'Isolated App control startup timeout'}
  $socket=[System.Net.WebSockets.ClientWebSocket]::new();$socket.ConnectAsync([uri]"ws://127.0.0.1:$port/",[System.Threading.CancellationToken]::None).GetAwaiter().GetResult() | Out-Null
  $hello=Receive-Json;if($hello.op -ne 0 -or $hello.d.axtpVersion -notlike '*-dev.*'){throw 'Unexpected local source version'}
  Send-Json @{sid='';op=2;d=@{randomSeed=927381;eventMasks='cast.*'}};$identified=Receive-Json;$script:sid=$identified.sid
  $caps=Call 'cast.getControlCapabilities' @{};if($caps.presentationSettings.fields.Count -ne 18 -or $caps.presentationSettings.fields -notcontains 'presentationAutoEnter'){throw 'Incomplete formal App P1 capability'}
  $initial=Call 'cast.getStatus' @{controlVersion=1;include=@('unifiedControl','presentationSettings')}
  $expected=if($ExplicitStartupOverrides){@{capacity=2;layoutMode='presentation';presentationAutoEnter=$true;contentAdaptation='fixed';audioControlMode='automatic';audioMixMode='mix'}}else{@{capacity=1;layoutMode='presentation';presentationAutoEnter=$true;contentAdaptation='auto-fit';audioControlMode='manual';audioMixMode='exclusive'}}
  foreach($field in $expected.Keys){if($initial.presentationSettings.configured[$field] -ne $expected[$field] -or $initial.presentationSettings.applied[$field] -ne $expected[$field]){throw "Unified startup setting mismatch: $field"}}
  if($initial.presentationSettings.activeStartup.enabledProtocols.Count -ne 0 -or $initial.sessions.Count -ne 0){throw 'Isolated startup unexpectedly enabled a receiver'}
  if(!$caps.webcastBackend.supportsSnapshot -or !$caps.webcastBackend.supportsEvents){throw 'Missing WebCast backend discovery'}
  $backend=Call 'cast.getWebCastBackendState' @{controlVersion=1}
  $joint=Call 'cast.getStatus' @{controlVersion=1;include=@('unifiedControl','presentationSettings','webcastBackend')}
  if($backend.state.enabled -or $backend.state.state -ne 'disabled' -or $backend.state.selectedBackend -ne 'none'){throw 'Disabled WebCast backend was not reported explicitly'}
  if($backend.backendContext.runtimeInstanceId -ne $caps.runtimeInstanceId -or ($backend|ConvertTo-Json -Depth 20 -Compress) -ne ($joint.webcastBackend|ConvertTo-Json -Depth 20 -Compress)){throw 'Backend snapshot barriers differ'}
  $report.webcastBackend=$backend
  $report.initialSnapshot=$initial
  if(!$caps.presentationSettings.supportsPersistence -or $initial.presentationSettings.storageState -ne 'saved' -or !$initial.presentationSettings.ContainsKey('persistedValues')){throw 'Shipping App did not save the explicit protocol selection'}
  if($ExplicitStartupOverrides){
    $receiver=Call 'cast.getReceiverSettings' @{}
    if($receiver.persistedOverrides.capacity -ne 2 -or $receiver.persistedOverrides.airplayName -ne 'Settings test room' -or
        !$receiver.persistedOverrides.airplayRandomPassword -or $receiver.persistedOverrides.ContainsKey('audioMixMode')){
      throw 'Explicit startup options were not persisted independently from temporary overrides'
    }
  }
  if($initial.window.visible){throw 'Unified startup unexpectedly showed the window'}
  if(!$SkipWindowRaise){
    $raised=Call 'cast.setWindowState' @{alwaysOnTop=$true}
    if(!$raised.visible -or $raised.alwaysOnTop){throw 'Formal App must show hidden UI with one-time front placement'}
    $report.windowRaise=$raised
  }
  if((Call 'cast.getControlCapabilities' @{}).runtimeInstanceId -ne $caps.runtimeInstanceId){throw 'Window raise restarted the runtime'}
  $audio=@($process.Modules|Where-Object ModuleName -eq 'gstaudio-1.0-0.dll');if($audio.Count -ne 1){throw 'Audio module identity unavailable'}
  $report.audioLibrary=$audio[0].FileName;$report.audioSha256=(Get-FileHash -LiteralPath $audio[0].FileName -Algorithm SHA256).Hash
  if($report.audioSha256 -ne '2DF776577BF00774845B25F0EA7A53773498BAB15E5DE3FAE5F0124238AA6E6B'){throw 'Formal App loaded original audio library'}
  $client=[guid]::NewGuid().ToString()
  $layout=if($ExplicitStartupOverrides){'auto-fit'}else{'fixed'}
  $audio=if($ExplicitStartupOverrides){'manual'}else{'automatic'}
  $mix=if($ExplicitStartupOverrides){'exclusive'}else{'mix'}
  foreach($change in @(@{field='contentAdaptation';value=$layout;persist=$false},@{field='audioControlMode';value=$audio;persist=$false},@{field='audioMixMode';value=$mix;persist=$false},@{field='capacity';value=4;persist=$false},@{field='enabledProtocols';value=@();persist=$false},@{field='layoutMode';value='grid';persist=$false},@{field='presentationAutoEnter';value=$true;persist=$false},@{field='presentationMode';value='automatic';persist=$false},@{field='presentationSidebar';value='left';persist=$false},@{field='presentationAudioFollow';value=$false;persist=$false},@{field='presentationFocusOnDoubleClick';value=$false;persist=$false},@{field='presentationGridOnDoubleClick';value=$true;persist=$true})){
    $snapshot=Call 'cast.getStatus' @{controlVersion=1;include=@('unifiedControl','presentationSettings')}
    if($snapshot.sessions.Count -ne 0){throw 'Isolated App unexpectedly has media sessions'}
    $command=[guid]::NewGuid().ToString();$params=@{controlVersion=1;runtimeInstanceId=$caps.runtimeInstanceId;clientInstanceId=$client;commandId=$command;expectedSettingsRevision=$snapshot.presentationSettings.settingsRevision;persist=$change.persist;patch=@{}}
    $params.patch[$change.field]=$change.value;$accepted=Call 'cast.setPresentationSettings' $params
    $operationDeadline=[DateTime]::UtcNow.AddSeconds(15)
    do{if([DateTime]::UtcNow -gt $operationDeadline){throw 'Formal App operation timeout'};$operation=Call 'cast.getControlOperation' @{controlVersion=1;runtimeInstanceId=$caps.runtimeInstanceId;clientInstanceId=$client;commandId=$command}}while($operation.state -eq 'queued')
    if($operation.state -ne 'applied'){throw "Formal App setting failed: $($change.field) / $($operation.outcomeReason)"}
    $report.tests+=@{field=$change.field;result=$operation.settingsResult}
  }
  $saved=Call 'cast.getReceiverSettings' @{}
  if(!$saved.persistedOverrides.presentationGridOnDoubleClick -or
      $saved.persistedOverrides.ContainsKey('presentationSidebar') -or
      $saved.persistedOverrides.ContainsKey('audioMixMode')){
    throw 'A field-only WS save persisted unrelated temporary settings'
  }
  $report.finalSnapshot=Call 'cast.getStatus' @{controlVersion=1;include=@('unifiedControl','presentationSettings')};$report.result='passed'
} catch {$report.result='failed';$report.error=$_.Exception.Message;throw} finally {
  if($socket){$socket.Dispose()}
  if(!$process.HasExited){
    if($process.StartTime.ToUniversalTime() -ne $ownedStart -or $process.MainModule.FileName -ne $Executable){throw 'Refuse to close an unrecognized process'}
    $report.closePosted=[NearCastOwnedWindowClose]::Close($process.Id)
    $report.exited=$process.WaitForExit(15000)
  }else{$report.exited=$true}
  if($process.HasExited){$report.exitCode=[NearCastOwnedWindowClose]::ExitCode($ownedHandle)}
  $report | ConvertTo-Json -Depth 50 | Set-Content -LiteralPath (Join-Path $directory 'result.json') -Encoding utf8
  Write-Output "Formal App evidence: $directory"
}
if(!$report.exited -or $report.exitCode -ne 0){throw 'Isolated App did not exit normally'}
if(!(Test-Path -LiteralPath $settingsFile -PathType Leaf) -or (Test-Path -LiteralPath (Join-Path $directory 'settings.json'))){
    throw 'RX did not keep its settings separate from the retired settings-file argument'
}
$disk=Get-Content -LiteralPath $settingsFile -Raw -Encoding UTF8|ConvertFrom-Json -AsHashtable
if(!$disk.overrides.presentationGridOnDoubleClick -or $disk.overrides.ContainsKey('presentationSidebar')){
    throw 'Durable preferences did not survive clean shutdown'
}
Write-Output 'Formal App saved CLI/WS settings and normal owned-process shutdown passed.'
